// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>

#include "common/small_vector.h"

#include "common/enum.h"
#include "common/types.h"
#include "video_core/buffer_cache/address_set.h"
#include "video_core/buffer_cache/arena_blocks.h"
#include "video_core/buffer_cache/arena_table.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/copy_list.h"
#include "video_core/buffer_cache/fault_manager.h"
#include "video_core/buffer_cache/hot_windows.h"
#include "video_core/buffer_cache/landings.h"
#include "video_core/buffer_cache/uploads.h"
#include "video_core/buffer_cache/written_pages.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/texture_cache/image.h"

struct write_snapshots;
struct guest_import;

namespace AmdGpu {
struct Liverpool;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {
class GraphicsPipeline;
struct SubmitInfo;
class Runtime;
class StagingBufferPool;
struct StagingBufferRef;
} // namespace Vulkan

namespace VideoCore {

class TextureCache;
class PageManager;

enum class ObtainBufferFlags {
    None = 0,
    IsWritten = 1 << 0,
    IsTexelBuffer = 1 << 1,
    IgnoreStreamBuffer = 1 << 2,
    InvalidateTextureCache = 1 << 3,
};
DECLARE_ENUM_FLAG_OPERATORS(ObtainBufferFlags)

class BufferCache {
    static constexpr u64 ADDRESS_SPACE_BITS = 40;
    static constexpr u64 DEFAULT_ARENA_PAGE_BITS = 32;
    // The smallest an arena page gets on a device with little sparse address space
    static constexpr u64 MIN_ARENA_PAGE_BITS = 26;
    static constexpr u64 MIN_BLOCK_SIZE = 16_KB;
    static constexpr u64 STREAM_THRESHOLD = 16_KB;

public:
    explicit BufferCache(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                         Vulkan::Runtime& runtime, AmdGpu::Liverpool* liverpool,
                         TextureCache& texture_cache, PageManager& tracker);
    ~BufferCache();

    /// Returns a pointer to GDS device local buffer.
    [[nodiscard]] const Buffer* GetGdsBuffer() const noexcept {
        return &gds_buffer;
    }

    [[nodiscard]] const Buffer* GetNullIndexBuffer() const noexcept {
        return null_index_buffer;
    }

    /// Retrieves the device local DBA page table buffer.
    [[nodiscard]] Buffer* GetBdaPageTableBuffer() noexcept {
        return bda_pagetable_buffer;
    }

    /// Retrieves the fault buffer.
    [[nodiscard]] Buffer* GetFaultBuffer() noexcept {
        return fault_manager->GetFaultBuffer();
    }

    /// Retrieves the stream buffer.
    [[nodiscard]] StreamBuffer& GetStreamBuffer() noexcept {
        return stream_buffer;
    }

    /// Returns minimum granularity of a sparse memory bind.
    u32 GetSparsePageShift() const noexcept {
        return block_shift;
    }

    void TickFrame();

    /// Invalidates any buffer in the logical page range.
    void InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks = false);

    /// The game's memory one write fault gives up the watch of: the aligned window around it
    static constexpr u64 WriteFaultWindow = 64_KB;

    /// After a write fault of the game at @device_addr (InvalidateMemory done): the other pages
    /// of its WriteFaultWindow watched for its writes that hold nothing the GPU wrote are taken
    /// as written too. A game fills its per-frame buffers page after page: one fault in place
    /// of one a page.
    void ExtendWriteFault(VAddr device_addr);

    /// Unmark a region as modified from the GPU.
    void UnmarkRegionAsGpuModified(VAddr device_addr, u64 size, bool is_write = false);

    /// Flushes any GPU modified buffer in the logical page range back to CPU memory.
    void ReadMemory(VAddr device_addr, u64 size, bool is_write = false, bool async = false,
                    bool assume_locks = false);

    /// Flushes GPU modified ranges of the uncovered part of the edge pages of an image.
    void ReadEdgeImagePages(const Image& image);

    /// An asynchronous write into the game's memory, recorded on the GPU thread: what is read
    /// back lands when the GPU is done (straight into the game's memory, or copied there by a
    /// deferred operation). Until EndWriteback, a CPU access to the range waits for it
    /// (WaitWritebacks), so that what the game writes there is not landed on afterwards.
    /// Returns the slot to end. When all are taken it waits for those.
    int BeginWriteback(VAddr addr, u64 size);
    void EndWriteback(int slot);
    /// Before the CPU goes on in @addr, @size: waits for the write-backs into it still landing.
    /// On the GPU thread when @on_gpu_thread, else it is sent there.
    void WaitWritebacks(VAddr addr, u64 size, bool on_gpu_thread);
    /// Whether an asynchronous read back still to land overlaps [@addr, @addr + @size)
    bool WritebackLanding(VAddr addr, u64 size);
    /// How many read backs are landing now
    int WritebacksLive() const {
        return landings_live(&landings);
    }

    /// Finds a buffer for the specified region; *@out_offset gets where in it the region is.
    [[nodiscard]] const Buffer* ObtainBuffer(VAddr device_addr, u32 size, u64* out_offset,
                                             ObtainBufferFlags flags = ObtainBufferFlags::None);

    /// Attempts to obtain a buffer without modifying the cache contents.
    [[nodiscard]] const Buffer* ObtainBufferForImage(VAddr device_addr, u32 size, u64* out_offset);

    /// Return true when a region is modified from the GPU
    [[nodiscard]] bool IsRegionGpuModified(VAddr addr, size_t size);

    /// True if the GPU wrote any of these very bytes (not: any byte of their pages)
    [[nodiscard]] bool IsRangeGpuWritten(VAddr addr, size_t size) const {
        return address_set_has(&gpu_written, addr, addr + size);
    }

    /// Mark region as modified from the GPU
    void MarkRegionAsGpuModified(VAddr addr, size_t size);

    /// Where the GPU writes [@device_addr, @device_addr + @size) of the game's memory itself:
    /// the imported buffer over it and the offset in that buffer, provided the range lies in one
    /// run of the backing and in one chunk (guest_import.h); null otherwise, and then the
    /// caller reads back through a staging buffer as before. @alignment is what the offset
    /// (*@out_offset) must be a multiple of.
    [[nodiscard]] const Buffer* GuestTarget(VAddr device_addr, u64 size, u64 alignment,
                                            u64* out_offset);

    /// The game has mapped [device_addr, device_addr + size): with Readbacks Into Game Memory
    /// set to When Game Maps Memory, the memory behind it is lent to the GPU now. From the
    /// thread that maps it.
    void MapGuestMemory(VAddr device_addr, u64 size);

    /// Synchronizes all buffers needed for DMA.
    void SynchronizeDmaBuffers();

    /// Commits pending sparse buffer memory binds. Must be called before every scheduler submit.
    void SubmitPendingArenaBinds(Vulkan::SubmitInfo& info);

private:
    /// A new arena over @size bytes from @cpu_addr, kept until the cache goes
    Buffer* NewArena(VAddr cpu_addr, u64 size);

    /// Downloads [@device_addr, @device_addr + @size) of the arena over it into the game's
    /// memory (ReadMemory's request, on the GPU thread)
    void FlushRegion(VAddr device_addr, u64 size, bool is_write, bool async);

    const Buffer* GetArena(u64 first_block, u64 last_block);

    void EnsureResident(const Buffer* arena, u64 first_block, u64 last_block);

    /// Has what the GPU wrote in [@device_addr, @device_addr + @size) land in the game's memory
    /// once the GPU is done with it, and waits for nothing
    void DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size);

    /// A download recorded and not yet landed
    struct PendingDownload {
        VAddr arena_base{};
        VAddr addr{};
        u64 size{};
        Vulkan::StagingBufferRef download{};
        copy_list_t copies{};
    };

    /// Takes what the GPU wrote in [@device_addr, @device_addr + @size) out of gpu_written, into
    /// @copies from @arena, each with where in the game's memory it goes as its destination
    void TakeGpuWritten(const Buffer* arena, VAddr device_addr, u64 size, copy_list_t* copies);

    /// Records @copies, as TakeGpuWritten has them: straight into the game's memory where that is
    /// lent to the GPU, and the rest into a staging buffer, which is returned, and is what
    /// @copies has afterwards
    Vulkan::StagingBufferRef RecordCopies(const Buffer* arena, copy_list_t* copies, bool deferred);

    /// Records the copies that bring what the GPU wrote in [@device_addr, @device_addr + @size)
    /// back, without waiting for them. False when there is nothing to bring.
    bool RecordDownload(const Buffer* arena, VAddr device_addr, u64 size, PendingDownload& pending);

    /// Downloads a window the game is waiting to read, and on the same wait for the GPU the
    /// other windows it has lately read (hot_windows.h)
    void DownloadMemoryNow(const Buffer* arena, VAddr window, u64 size);

    /// Writes what RecordCopies put in @download into the game's memory, the GPU done with it
    void LandCopies(VAddr arena_base, const Vulkan::StagingBufferRef& download,
                    const copy_list_t& copies);

    /// Lands @copies when the GPU is done, and ends @writeback, whose copies they become.
    /// @marks: [@device_addr, @device_addr + @size) counts as read back then.
    void LandLater(const Buffer* arena, copy_list_t* copies, VAddr device_addr, u64 size,
                   bool marks);

    bool SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size, bool is_written,
                           bool is_texel_buffer);

    bool SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size);

    /// The Buffer over imported chunk @chunk, @handle, made the first time it is wanted
    const Buffer* GuestChunk(u32 chunk, VkBuffer handle);

    /// Of @copies (each with where in the game's memory it goes as its dstOffset) records from
    /// @src what the GPU can write into the game's memory itself, and leaves in @copies what
    /// must go through a staging buffer
    void CopyToGuest(const Buffer* src, copy_list_t* copies);
    void FlushGuestCopies();
    static void OnGuestPiece(void* ctx, VkBuffer buffer, u32 chunk, VkDeviceSize buffer_offset,
                             u64 addr, u64 delta, u64 size);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    Vulkan::StagingBufferPool& staging_pool;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    TextureCache& texture_cache;
    /// Pages as they were before the guest wrote where the GPU has written too (readbacks off)
    ::write_snapshots* snapshots{};
    written_pages_t* written_pages{};
    landings_t landings{};
    void WaitWritebacksHere(VAddr addr, u64 size);

    StreamBuffer stream_buffer;
    Buffer gds_buffer;
    Buffer* null_index_buffer{};
    /// What the GPU wrote and the game's memory has not, to the byte
    address_set_t gpu_written{};

    FaultManager* fault_manager{};
    Buffer* bda_pagetable_buffer{};
    bool fault_process_pending{};

    // The size of an arena page, in bits. A constant upstream; the libretro core picks it
    // for the device (see the constructor).
    u64 ARENA_PAGE_BITS{DEFAULT_ARENA_PAGE_BITS};
    u64 ARENA_PAGE_SIZE{u64{1} << DEFAULT_ARENA_PAGE_BITS};
    u64 NUM_ARENA_PAGES{u64{1} << (ADDRESS_SPACE_BITS - DEFAULT_ARENA_PAGE_BITS)};
    /// The arena over each arena page
    arena_table_t arena_table{};

    /// The width a read back is widened to
    static constexpr u64 ReadbackWindow = 512ULL << 10;
    /// The other windows one wait for the GPU brings along at most
    static constexpr u32 MaxHotDownloads = 32;
    hot_windows_t hot_windows{};
    PendingDownload pending_downloads[MaxHotDownloads + 1];
    /// Every arena made, freed with the cache
    Buffer** arenas{};
    u32 num_arenas{};
    u32 arenas_room{};
    /// Which of their blocks have memory, and what of that is still to be bound
    arena_blocks_t* arena_blocks{};
    /// What a stretch the GPU is about to use has to have uploaded
    uploads_t uploads{};
    /// Copies being put together, of an arena's
    copy_list_t arena_copies{};
    Vulkan::Semaphore memory_semaphore;

    // The device has no sparse buffers: every arena is fully backed by memory of its own,
    // nothing is bound, and an arena that replaces others takes their contents by a copy
    bool dense_arenas{};
    /// Lets it go once the GPU is done with it
    void DropArena(const Buffer* arena);
    /// Tells shaders that read by address where in @arena the blocks of @stretches are. @is_new:
    /// nothing was there before, for no command to have used.
    void WriteArenaPageTable(const Buffer* arena, const arena_blocks_stretch_t* stretches,
                             u32 num_stretches, bool is_new);
    u32 arena_memory_type_index{};
    u32 block_size{};
    u32 block_shift{};
    u32 blocks_per_arena_page{};
    u32 blocks_per_arena_page_shift{};

    // The game's memory lent to the GPU, null without VK_EXT_external_memory_host; a Buffer
    // over each chunk of it, made the first time one is wanted (the table itself at start),
    // and the copies being gathered for one (CopyToGuest)
    ::guest_import* guest{};
    Buffer** guest_chunks{};
    u32 num_guest_chunks{};
    copy_list_t guest_copies{};
    copy_list_t guest_rest{};
    const Buffer* guest_src{};
    const Buffer* guest_batch{};
    u64 guest_src_offset{};
    bool guest_at_map{};
};

} // namespace VideoCore
