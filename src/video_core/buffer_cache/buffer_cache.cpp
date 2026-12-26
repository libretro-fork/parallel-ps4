// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <stdlib.h>
#include <string.h>

#include "common/enum_names.h"

#include "common/alignment.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/buffer_cache/guest_import.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

namespace VideoCore {

static constexpr size_t GDS_BUFFER_SIZE = 64_KB;
static constexpr size_t NULL_INDEX_BUFFER_SIZE = 16;
static constexpr size_t STREAM_BUFFER_SIZE = 128_MB;
/// Copies a list has room for before it takes more
static constexpr u32 CopiesRoom = 256;

static u64 MinU64(u64 a, u64 b) {
    return a < b ? a : b;
}
static u64 MaxU64(u64 a, u64 b) {
    return a > b ? a : b;
}
static u64 ClampU64(u64 v, u64 lo, u64 hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}
/// The number of bits @v takes (0 for 0), as Common::BitWidth
static u32 BitWidth(u64 v) {
    return v ? 64u - static_cast<u32>(__builtin_clzll(v)) : 0u;
}

/// The value a cleared CMask expands to; 0 for a sample count without one
constexpr u32 CmaskColorExpandedValue(u32 num_samples) {
    switch (num_samples) {
    case 1:
        return 0xFFFFFFFF;
    case 2:
        return 0xDDDDDDDD;
    case 4:
        return 0xEEEEEEEE;
    case 8:
        return 0xFFFFFFFF;
    default:
        return 0;
    }
}
static_assert(CmaskColorExpandedValue(1) == 0xFFFFFFFF);
static_assert(CmaskColorExpandedValue(2) == 0xDDDDDDDD);
static_assert(CmaskColorExpandedValue(4) == 0xEEEEEEEE);
static_assert(CmaskColorExpandedValue(8) == 0xFFFFFFFF);

static constexpr VkBufferUsageFlags ARENA_USAGE =
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
    VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
    VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

/// The first memory type of @memory_type_bits with all of @wanted, into *@out; false if none
static bool FindMemoryType(const VkPhysicalDeviceMemoryProperties& properties,
                           VkMemoryPropertyFlags wanted, u32 memory_type_bits, u32* out) {
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if (((memory_type_bits >> i) & 1) == 0) {
            continue;
        }
        const VkMemoryPropertyFlags flags = properties.memoryTypes[i].propertyFlags;
        if ((flags & wanted) == wanted) {
            *out = i;
            return true;
        }
    }
    return false;
}

/// What written_pages.h watches, by the page manager
static void WatchPages(void* tracker, uint64_t base, uint32_t first, uint32_t end,
                       const uint64_t* writes, int writes_by, const uint64_t* reads, int reads_by) {
    static_cast<const PageManager*>(tracker)->UpdatePageWatchersForRegion(
        base, first, end, writes, static_cast<PageOp>(writes_by), reads,
        static_cast<PageOp>(reads_by));
}

/// The uploads_page_fn over the memory manager's backing: where the page lies, or copied out only
/// where it does not lie in one run of it
static const uint8_t* GuestPage(void* ctx, uint64_t page, uint8_t* room) {
    Core::MemoryManager* const memory = static_cast<Core::MemoryManager*>(ctx);
    u64 backing_offset = 0;
    if (memory->BackingRun(page, WRITE_SNAPSHOT_PAGE, &backing_offset) == WRITE_SNAPSHOT_PAGE &&
        backing_offset != ~u64{0}) {
        return memory->BackingBase() + backing_offset;
    }
    memory->CopySparseMemory(page, room, WRITE_SNAPSHOT_PAGE);
    return room;
}

BufferCache::BufferCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                         TextureCache& texture_cache_, PageManager& tracker)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_},
      staging_pool{runtime_.GetStagingPool()}, liverpool{liverpool_},
      memory{Core::Memory::Instance()}, texture_cache{texture_cache_},
      snapshots{emu_settings_get_readbacks_mode() == EMU_READBACKS_DISABLED
                    ? write_snapshots_create()
                    : nullptr},
      stream_buffer{instance, scheduler, MemoryType::Stream, STREAM_BUFFER_SIZE},
      gds_buffer{instance, 0, GDS_BUFFER_SIZE, MemoryType::Stream, "GDS Buffer"},
      memory_semaphore{instance} {
    const written_pages_host_t host = {
        .watch = WatchPages,
        .ctx = &tracker,
        .watches_reads = emu_settings_get_readbacks_mode() == EMU_READBACKS_PRECISE,
    };
    written_pages = written_pages_create(&host);
    const bool has_set = address_set_init(&gpu_written, 1024);
    ASSERT_MSG(written_pages && has_set, "Out of memory for the pages that are written");
    bool has_lists =
        uploads_init(&uploads, written_pages, &gpu_written, snapshots, GuestPage, memory) &&
        landings_init(&landings) && copy_list_init(&arena_copies, CopiesRoom) &&
        copy_list_init(&guest_copies, CopiesRoom) && copy_list_init(&guest_rest, CopiesRoom);
    for (PendingDownload& pending : pending_downloads) {
        has_lists = has_lists && copy_list_init(&pending.copies, CopiesRoom);
    }
    ASSERT_MSG(has_lists, "Out of memory for the lists of copies");
    VkBufferCreateFlags sparse_flags =
        VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
    // An arena is a sparse buffer over 4 GiB of the guest's address space, and a game uses
    // several. A device whose sparse resources share less address space than a few of those
    // (Adreno 618 has 4 GiB in all) could not make the first one, so there the arenas are
    // smaller: a sixty-fourth of what the device has, no less than 64 MiB. And a device
    // without sparse residency is not asked for it: the ranges a draw uses are bound before
    // it (EnsureResident), only direct memory access reads outside them.
    if (!instance.IsSparseResidencyBufferSupported()) {
        sparse_flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT;
    }
    // A device without sparse buffers at all (Intel HD 615 under Mesa) has every arena backed
    // whole, so they are kept as small as with little sparse address space
    dense_arenas = !instance.IsSparseBindingSupported();
    const u64 sparse_space = instance.SparseAddressSpaceSize();
    if (dense_arenas) {
        sparse_flags = 0;
        ARENA_PAGE_BITS = MIN_ARENA_PAGE_BITS;
        ARENA_PAGE_SIZE = u64{1} << ARENA_PAGE_BITS;
        NUM_ARENA_PAGES = u64{1} << (ADDRESS_SPACE_BITS - ARENA_PAGE_BITS);
        LOG_WARNING(Render,
                    "The device has no sparse buffers: arenas of %" PRIu64 " MiB backed whole",
                    ARENA_PAGE_SIZE >> 20);
    } else if (sparse_space != 0 && sparse_space < (u64{64} << DEFAULT_ARENA_PAGE_BITS)) {
        ARENA_PAGE_BITS =
            ClampU64(BitWidth(sparse_space) - 1 - 6, MIN_ARENA_PAGE_BITS, DEFAULT_ARENA_PAGE_BITS);
        ARENA_PAGE_SIZE = u64{1} << ARENA_PAGE_BITS;
        NUM_ARENA_PAGES = u64{1} << (ADDRESS_SPACE_BITS - ARENA_PAGE_BITS);
        LOG_WARNING(Render,
                    "The device has %" PRIu64
                    " MiB of sparse address space: arena pages of %" PRIu64 " MiB, "
                    "sparse residency %s",
                    sparse_space >> 20, ARENA_PAGE_SIZE >> 20,
                    instance.IsSparseResidencyBufferSupported() ? "used" : "not available");
    }
    const bool has_table = arena_table_init(&arena_table, static_cast<u32>(NUM_ARENA_PAGES));
    ASSERT_MSG(has_table, "Out of memory for the arena table");
    VkBufferCreateInfo probe_ci{};
    probe_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    probe_ci.flags = sparse_flags;
    probe_ci.size = ARENA_PAGE_SIZE;
    probe_ci.usage = ARENA_USAGE;
    probe_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkDeviceBufferMemoryRequirements req_info{};
    req_info.sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS;
    req_info.pCreateInfo = &probe_ci;
    VkMemoryRequirements2 reqs2{};
    reqs2.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    vkGetDeviceBufferMemoryRequirements(instance.GetDevice(), &req_info, &reqs2);
    const VkMemoryRequirements& reqs = reqs2.memoryRequirements;
    block_size = Common::AlignUp(MaxU64(reqs.alignment, MIN_BLOCK_SIZE), reqs.alignment);
    ASSERT_MSG(__builtin_popcount(block_size) == 1, "Sparse block size %u is not a power of 2",
               block_size);
    block_shift = BitWidth(block_size) - 1;
    blocks_per_arena_page = ARENA_PAGE_SIZE / block_size;
    blocks_per_arena_page_shift = ARENA_PAGE_BITS - block_shift;
    const bool found_type =
        FindMemoryType(instance.GetMemoryProperties(), VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                       reqs.memoryTypeBits, &arena_memory_type_index);
    ASSERT_MSG(found_type, "No device-local memory for the buffer arenas");

    const u64 bda_pagetable_size =
        (blocks_per_arena_page * NUM_ARENA_PAGES) * sizeof(VkDeviceAddress);
    fault_manager = new FaultManager(instance, scheduler, *this, block_shift,
                                     blocks_per_arena_page * NUM_ARENA_PAGES);
    bda_pagetable_buffer = new Buffer(instance, 0, bda_pagetable_size, MemoryType::DeviceLocal,
                                      "BDA Page Table Buffer");
    runtime.FillBuffer(bda_pagetable_buffer, 0u, bda_pagetable_size, 0u);

    arena_blocks_info_t blocks_info{};
    blocks_info.device = instance.GetDevice();
    blocks_info.allocate_memory = vkAllocateMemory;
    blocks_info.free_memory = vkFreeMemory;
    blocks_info.gpu_memory = instance.GetTotalMemoryBudget();
    blocks_info.memory_type = arena_memory_type_index;
    blocks_info.block_shift = block_shift;
    blocks_info.is_dense = dense_arenas;
    arena_blocks = arena_blocks_create(&blocks_info);
    ASSERT_MSG(arena_blocks, "Out of memory for the arenas' blocks");

    if (!instance.IsMaintenance6Supported()) {
        null_index_buffer = new Buffer(instance, 0, NULL_INDEX_BUFFER_SIZE, MemoryType::DeviceLocal,
                                       "Null Index Buffer");
        runtime.FillBuffer(null_index_buffer, 0u, NULL_INDEX_BUFFER_SIZE, 0u);
    }

    // The game's memory lent to the GPU, for readbacks to land in (guest_import.h): as a
    // readback first goes into each chunk of it, or as the game maps it, where there are
    // readbacks to land (so that nothing is kept in RAM for none)
    const u32 import_mode = emu_settings_get_readback_import();
    const bool readbacks = emu_settings_get_readbacks_mode() != EMU_READBACKS_DISABLED;
    if (instance.IsExternalMemoryHostSupported() && import_mode != EMU_READBACK_IMPORT_DISABLED) {
        guest_import_info_t info;
        instance.FillHostImport(&info, memory->BackingBase(), memory->BackingBytes(),
                                VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        info.import_on_use = import_mode == EMU_READBACK_IMPORT_ON_USE;
        guest = guest_import_create(&info);
        if (guest) {
            num_guest_chunks = static_cast<u32>(
                (info.size + (u64{1} << GUEST_IMPORT_CHUNK_SHIFT) - 1) >> GUEST_IMPORT_CHUNK_SHIFT);
            guest_chunks = static_cast<Buffer**>(calloc(num_guest_chunks, sizeof(Buffer*)));
            ASSERT_MSG(guest_chunks, "Out of memory for the game memory's chunks");
            guest_at_map = import_mode == EMU_READBACK_IMPORT_AT_MAP && readbacks;
        }
    }
}

BufferCache::~BufferCache() {
    landings_free(&landings);
    uploads_free(&uploads);
    copy_list_free(&arena_copies);
    copy_list_free(&guest_copies);
    copy_list_free(&guest_rest);
    for (PendingDownload& pending : pending_downloads) {
        copy_list_free(&pending.copies);
    }
    written_pages_destroy(written_pages);
    written_pages = nullptr;
    address_set_free(&gpu_written);
    write_snapshots_destroy(snapshots);
    // The Buffers only borrow the chunks' handles
    for (u32 i = 0; i < num_guest_chunks; ++i) {
        delete guest_chunks[i];
    }
    free(guest_chunks);
    guest_import_destroy(guest);
    for (u32 i = 0; i < num_arenas; ++i) {
        delete arenas[i];
    }
    free(arenas);
    // Bound in the arenas, so after them
    arena_blocks_destroy(arena_blocks);
    arena_table_free(&arena_table);
    delete bda_pagetable_buffer;
    delete fault_manager;
    delete null_index_buffer;
}

Buffer* BufferCache::NewArena(VAddr cpu_addr, u64 size) {
    if (num_arenas == arenas_room) {
        const u32 room = arenas_room ? arenas_room * 2 : 16;
        Buffer** const grown = static_cast<Buffer**>(realloc(arenas, room * sizeof(Buffer*)));
        ASSERT_MSG(grown, "Out of memory for the arenas");
        arenas = grown;
        arenas_room = room;
    }
    Buffer* const arena = new Buffer(instance, cpu_addr, size, MemoryType::Sparse);
    arenas[num_arenas++] = arena;
    return arena;
}

/// The guest_import_run_fn over the memory manager's backing
static u64 GuestRun(void* ctx, u64 addr, u64 size, u64* backing_offset) {
    return static_cast<const Core::MemoryManager*>(ctx)->BackingRun(addr, size, backing_offset);
}

void BufferCache::MapGuestMemory(VAddr device_addr, u64 size) {
    if (!guest_at_map) {
        return;
    }
    while (size) {
        u64 offset = 0;
        const u64 run = memory->BackingRun(device_addr, size, &offset);
        if (run == 0) {
            return;
        }
        if (offset != ~u64{0}) {
            guest_import_prepare(guest, offset, run);
        }
        device_addr += run;
        size -= run;
    }
}

const Buffer* BufferCache::GuestChunk(u32 chunk, VkBuffer handle) {
    Buffer*& slot = guest_chunks[chunk];
    if (!slot) {
        constexpr u64 chunk_size = u64{1} << GUEST_IMPORT_CHUNK_SHIFT;
        const u64 start = u64{chunk} << GUEST_IMPORT_CHUNK_SHIFT;
        slot = new Buffer(instance, handle, MinU64(chunk_size, memory->BackingBytes() - start),
                          "Game memory");
    }
    return slot;
}

const Buffer* BufferCache::GuestTarget(VAddr device_addr, u64 size, u64 alignment,
                                       u64* out_offset) {
    u32 chunk = 0;
    VkDeviceSize offset = 0;
    const VkBuffer handle =
        guest_import_target(guest, GuestRun, memory, device_addr, size, alignment, &chunk, &offset);
    if (handle == VK_NULL_HANDLE) {
        *out_offset = 0;
        return nullptr;
    }
    *out_offset = offset;
    return GuestChunk(chunk, handle);
}

void BufferCache::OnGuestPiece(void* ctx, VkBuffer buffer, u32 chunk, VkDeviceSize buffer_offset,
                               u64 addr, u64 delta, u64 size) {
    BufferCache* const self = static_cast<BufferCache*>(ctx);
    const u64 src_offset = self->guest_src_offset + delta;
    if (buffer == VK_NULL_HANDLE) {
        copy_list_add(&self->guest_rest, src_offset, addr, size);
        return;
    }
    const Buffer* const target = self->GuestChunk(chunk, buffer);
    if (target != self->guest_batch) {
        self->FlushGuestCopies();
        self->guest_batch = target;
    }
    copy_list_add(&self->guest_copies, src_offset, buffer_offset, size);
}

void BufferCache::FlushGuestCopies() {
    ASSERT_MSG(!guest_copies.is_short, "Out of memory for the lists of copies");
    if (guest_batch && guest_copies.copy_count != 0) {
        runtime.CopyBuffer(guest_src, guest_batch, guest_copies.copies, guest_copies.copy_count);
    }
    copy_list_clear(&guest_copies);
}

void BufferCache::CopyToGuest(const Buffer* src, copy_list_t* copies) {
    if (!guest) {
        return;
    }
    guest_src = src;
    guest_batch = nullptr;
    copy_list_clear(&guest_rest);
    for (u32 i = 0; i < copies->copy_count; ++i) {
        const VkBufferCopy& copy = copies->copies[i];
        guest_src_offset = copy.srcOffset;
        guest_import_split(guest, GuestRun, memory, copy.dstOffset, copy.size, OnGuestPiece, this);
    }
    FlushGuestCopies();
    copy_list_swap(copies, &guest_rest);
}

int BufferCache::BeginWriteback(VAddr addr, u64 size) {
    int slot = landings_begin(&landings, addr, size, scheduler.CurrentTick());
    if (slot < 0) {
        // As many landing as there is room for: these go first
        WaitWritebacksHere(0, ~u64{0});
        slot = landings_begin(&landings, addr, size, scheduler.CurrentTick());
    }
    return slot;
}

void BufferCache::EndWriteback(int slot) {
    landings_end(&landings, slot);
}

bool BufferCache::WritebackLanding(VAddr addr, u64 size) {
    return landings_find(&landings, addr, size, 0) >= 0;
}

void BufferCache::WaitWritebacksHere(VAddr addr, u64 size) {
    for (int slot = 0; (slot = landings_find(&landings, addr, size, slot)) >= 0; ++slot) {
        // The GPU done with it, then what lands it after: the deferred operations run here,
        // the priority ones on their own thread, waited for until it is ended
        scheduler.Wait(landings.slots[slot].gpu_tick);
        scheduler.PopPendingOperations();
        if (landings_is_live(&landings, slot)) {
            // Deferred at a later tick (a submit in between): all of it, then
            scheduler.Finish();
            scheduler.PopPendingOperations();
        }
        landings_wait(&landings, slot);
    }
}

void BufferCache::WaitWritebacks(VAddr addr, u64 size, bool on_gpu_thread) {
    // From another thread only when one lands in it: the round trip to the GPU thread waited out
    // the frame it was recording, for every map and unmap the game made while anything at all was
    // being read back
    if (!WritebackLanding(addr, size)) {
        return;
    }
    if (on_gpu_thread) {
        WaitWritebacksHere(addr, size);
    } else {
        liverpool->SendCommand<true>([this, addr, size] { WaitWritebacksHere(addr, size); });
    }
}

void BufferCache::TickFrame() {
    fault_manager->ObtainMissed();
    if (fault_process_pending) {
        fault_process_pending = false;
        fault_manager->ProcessFaultBuffer();
    }
}

void BufferCache::InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks) {
    if (emu_settings_get_readbacks_mode() != EMU_READBACKS_DISABLED) {
        if (written_pages_cpu_writes(written_pages, device_addr, size)) {
            ReadMemory(device_addr, size, true, false, assume_locks);
        }
    } else if (snapshots && size <= WRITTEN_PAGES_PAGE &&
               written_pages_by_gpu(written_pages, device_addr, size)) {
        // A write the guest is about to make (a fault: a page or two), where the GPU has written
        // too: the pages are kept as they are now, so that their upload can tell what the guest
        // changed from the GPU's bytes it left alone
        written_pages_cpu_writes_over(written_pages, device_addr, size, snapshots);
    } else {
        written_pages_cpu_wrote(written_pages, device_addr, size);
    }
}

void BufferCache::ExtendWriteFault(VAddr device_addr) {
    written_pages_cpu_goes_on(written_pages, Common::AlignDown(device_addr, WriteFaultWindow),
                              WriteFaultWindow);
}

void BufferCache::UnmarkRegionAsGpuModified(VAddr device_addr, u64 size, bool is_write) {
    written_pages_gpu_landed(written_pages, device_addr, size, is_write);
    const bool done = address_set_remove(&gpu_written, device_addr, device_addr + size);
    ASSERT_MSG(done, "Out of memory for what the GPU wrote");
}

void BufferCache::FlushRegion(VAddr device_addr, u64 size, bool is_write, bool async) {
    if (!async) {
        // The CPU goes on in it after this: an earlier asynchronous read back into it lands
        // first, not on what the game writes next
        WaitWritebacksHere(device_addr, size);
    }
    const u32 first_block = device_addr >> block_shift;
    const u32 last_block = (device_addr + size - 1) >> block_shift;
    const Buffer* arena = GetArena(first_block, last_block);

    // GPU-modified ranges come as many small scattered islands,
    // so the download is widened to a window around the request
    const VAddr arena_end = arena->cpu_addr + arena->size_bytes;
    const VAddr window_start =
        MaxU64(Common::AlignDown(device_addr, ReadbackWindow), arena->cpu_addr);
    const VAddr window_end =
        MinU64(MaxU64(window_start + ReadbackWindow, device_addr + size), arena_end);
    if (async) {
        DownloadMemory(arena, window_start, window_end - window_start);
    } else {
        DownloadMemoryNow(arena, window_start, window_end - window_start);
    }
    if (is_write) {
        written_pages_cpu_wrote(written_pages, device_addr, size);
    }
}

void BufferCache::TakeGpuWritten(const Buffer* arena, VAddr device_addr, u64 size,
                                 copy_list_t* copies) {
    struct Take {
        address_set_t* gpu_written;
        copy_list_t* copies;
        VAddr base;
    } take{&gpu_written, copies, arena->cpu_addr};
    copy_list_clear(copies);
    written_pages_each_by_gpu(
        written_pages, device_addr, size,
        [](void* ctx, uint64_t address, uint64_t size) {
            const Take& to = *static_cast<const Take*>(ctx);
            address_stretch_t part;
            u64 at = address;
            size_t number = address_set_from(to.gpu_written, at);
            while (address_set_next(to.gpu_written, &at, address + size, &number, false, &part)) {
                copy_list_add(to.copies, part.begin - to.base, part.begin, part.end - part.begin);
            }
            const bool done = address_set_remove(to.gpu_written, address, address + size);
            ASSERT_MSG(done, "Out of memory for what the GPU wrote");
        },
        &take);
    ASSERT_MSG(!copies->is_short, "Out of memory for the lists of copies");
}

Vulkan::StagingBufferRef BufferCache::RecordCopies(const Buffer* arena, copy_list_t* copies,
                                                   bool deferred) {
    CopyToGuest(arena, copies);
    ASSERT_MSG(!copies->is_short, "Out of memory for the lists of copies");
    Vulkan::StagingBufferRef download{};
    // Each on cache lines of its own
    const u64 total_size = copy_list_pack(copies, 64);
    if (total_size != 0) {
        download = staging_pool.Request(total_size, MemoryType::HostCached, 16, deferred);
        copy_list_move(copies, 0, download.offset);
        runtime.CopyBuffer(arena, download.buffer, copies->copies, copies->copy_count);
    }
    return download;
}

bool BufferCache::RecordDownload(const Buffer* arena, VAddr device_addr, u64 size,
                                 PendingDownload& pending) {
    TakeGpuWritten(arena, device_addr, size, &pending.copies);
    if (pending.copies.copy_count == 0) {
        return false;
    }
    pending.arena_base = arena->cpu_addr;
    pending.addr = device_addr;
    pending.size = size;
    pending.download = RecordCopies(arena, &pending.copies, false);
    return true;
}

void BufferCache::DownloadMemoryNow(const Buffer* arena, VAddr window, u64 size) {
    u32 num = 0;
    if (!RecordDownload(arena, window, size, pending_downloads[num])) {
        return;
    }
    ++num;
    // The game waits for the GPU here. It reads the same few stretches back every frame, one
    // after another, so the others it has lately read, where the GPU has written since, come
    // along on this wait: the reads that follow find their data there and wait for nothing.
    // Their pages are still kept from the game, so what lands is what a read of its own would
    // have brought.
    hot_windows_note(&hot_windows, window);
    u64 others[MaxHotDownloads];
    const u32 num_others = hot_windows_collect(&hot_windows, window, others, MaxHotDownloads);
    for (u32 i = 0; i < num_others; ++i) {
        const VAddr other = others[i];
        // Only in an arena there already is: none is made or moved for this
        arena_table_place_t place;
        const Buffer* const other_arena = static_cast<const Buffer*>(
            arena_table_find(&arena_table, other >> ARENA_PAGE_BITS,
                             (other + ReadbackWindow - 1) >> ARENA_PAGE_BITS, &place));
        if (!other_arena) {
            continue;
        }
        const u64 other_size =
            MinU64(other + ReadbackWindow, other_arena->cpu_addr + other_arena->size_bytes) - other;
        // Not where an asynchronous read back is still to land: it was recorded earlier, and
        // landing after this one it would put older data over what this brings and then mark
        // the range as read back, so the game would keep the older data
        if (!written_pages_by_gpu(written_pages, other, other_size) ||
            WritebackLanding(other, other_size)) {
            continue;
        }
        if (RecordDownload(other_arena, other, other_size, pending_downloads[num])) {
            ++num;
        }
    }
    scheduler.Finish();
    // The window is wider than what the game waits for, and something recorded earlier can still
    // be about to land in the rest of it: it goes first, or it would put older data over this
    WaitWritebacksHere(window, size);
    for (u32 i = 0; i < num; ++i) {
        const PendingDownload& pending = pending_downloads[i];
        LandCopies(pending.arena_base, pending.download, pending.copies);
        // What the GPU wrote after it was recorded is not in the game's memory
        written_pages_gpu_landed_but(written_pages, pending.addr, pending.size, &gpu_written);
    }
}

void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_write, bool async,
                             bool assume_locks) {
    if (assume_locks) {
        FlushRegion(device_addr, size, is_write, async);
    } else {
        liverpool->SendCommand<true>([this, device_addr, size, is_write, async] {
            FlushRegion(device_addr, size, is_write, async);
        });
    }
}

void BufferCache::DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size) {
    TakeGpuWritten(arena, device_addr, size, &arena_copies);
    if (arena_copies.copy_count != 0) {
        LandLater(arena, &arena_copies, device_addr, size, true);
    }
}

void BufferCache::LandLater(const Buffer* arena, copy_list_t* copies, VAddr device_addr, u64 size,
                            bool marks) {
    const int writeback = BeginWriteback(device_addr, size);
    copy_list_swap(copies, &landings.slots[writeback].copies);
    const Vulkan::StagingBufferRef download =
        RecordCopies(arena, &landings.slots[writeback].copies, true);
    scheduler.DeferOperation(
        [this, arena_base = arena->cpu_addr, device_addr, size, download, writeback, marks] {
            LandCopies(arena_base, download, landings.slots[writeback].copies);
            if (marks) {
                // What the GPU wrote after this was recorded is not in the game's memory
                written_pages_gpu_landed_but(written_pages, device_addr, size, &gpu_written);
            }
            if (download.buffer) {
                staging_pool.FreeDeferred(download);
            }
            EndWriteback(writeback);
        });
}

void BufferCache::LandCopies(VAddr arena_base, const Vulkan::StagingBufferRef& download,
                             const copy_list_t& copies) {
    if (!download.buffer) {
        return;
    }
    download.Invalidate();
    for (u32 i = 0; i < copies.copy_count; ++i) {
        const VkBufferCopy& copy = copies.copies[i];
        memory->TryWriteBacking(reinterpret_cast<u8*>(arena_base + copy.srcOffset),
                                download.mapped + (copy.dstOffset - download.offset), copy.size);
    }
}

const Buffer* BufferCache::ObtainBuffer(VAddr device_addr, u32 size, u64* out_offset,
                                        ObtainBufferFlags flags) {
    const bool is_written = True(flags & ObtainBufferFlags::IsWritten);
    const bool is_texel_buffer = True(flags & ObtainBufferFlags::IsTexelBuffer);
    const bool skip_stream_buffer = True(flags & ObtainBufferFlags::IgnoreStreamBuffer);
    // For read-only buffers use device local stream buffer to reduce renderpass breaks.
    if (!is_written && !skip_stream_buffer && size <= STREAM_THRESHOLD &&
        !IsRegionGpuModified(device_addr, size)) {
        u64 offset = 0;
        u8* const data = stream_buffer.Map(size, &offset, instance.UniformMinAlignment());
        memory->CopySparseMemory(device_addr, data, size);
        stream_buffer.Commit();
        *out_offset = offset;
        return &stream_buffer;
    }
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const Buffer* arena = GetArena(first_block, last_block);
    EnsureResident(arena, first_block, last_block);
    if (is_written) {
        texture_cache.MarkAsMaybeGpuDirty(device_addr, size);
    }
    SynchronizeMemory(arena, device_addr, size, is_written, is_texel_buffer);
    if (is_written) {
        const bool done = address_set_add(&gpu_written, device_addr, device_addr + size);
        ASSERT_MSG(done, "Out of memory for what the GPU wrote");
    }
    *out_offset = arena->Offset(device_addr);
    return arena;
}

const Buffer* BufferCache::ObtainBufferForImage(VAddr device_addr, u32 size, u64* out_offset) {
    if (IsRegionGpuModified(device_addr, size)) {
        return ObtainBuffer(device_addr, size, out_offset);
    }
    const Vulkan::StagingBufferRef staging = staging_pool.Request(
        size, VideoCore::MemoryType::HostUncached, instance.StorageMinAlignment());
    memory->CopySparseMemory(device_addr, staging.mapped, staging.size);
    staging.Flush();
    *out_offset = staging.offset;
    return staging.buffer;
}

bool BufferCache::IsRegionGpuModified(VAddr addr, size_t size) {
    return written_pages_by_gpu(written_pages, addr, size);
}

void BufferCache::MarkRegionAsGpuModified(VAddr addr, size_t size) {
    texture_cache.MarkAsMaybeGpuDirty(addr, size);
    const bool done = written_pages_gpu_wrote(written_pages, addr, size) &&
                      address_set_add(&gpu_written, addr, addr + size);
    ASSERT_MSG(done, "Out of memory for what the GPU wrote");
}

void BufferCache::ReadEdgeImagePages(const Image& image) {
    // May happen that after downloading the image and invalidating region,
    // that there were GPU modified ranges that are lost due to CPU reuploading.
    // This doesn't change tracker state and it is spected to call DownloadImageMemory after this.
    const VAddr image_addr = image.info.guest_address;
    const u64 image_size = image.info.guest_size;
    const VAddr image_end = image_addr + image_size;
    const VAddr page_start = PageManager::GetPageAddr(image_addr);
    const VAddr page_end = PageManager::GetNextPageAddr(image_end - 1);
    const bool has_edges = address_set_has(&gpu_written, page_start, image_addr) ||
                           address_set_has(&gpu_written, image_end, page_end);
    const Buffer* arena_of_edges = nullptr;
    if (has_edges) {
        // What the CPU wrote of those pages is uploaded around what the GPU wrote while that is
        // still known. The rest of the image's memory is of no use to this.
        const u64 page_size = PageManager::GetPageSize();
        const Buffer* const arena =
            GetArena(page_start >> block_shift, (page_end - 1) >> block_shift);
        EnsureResident(arena, page_start >> block_shift, (page_end - 1) >> block_shift);
        arena_of_edges = arena;
        copy_list_clear(&arena_copies);
        const auto add_edge = [&](VAddr start, VAddr end) {
            address_stretch_t part;
            size_t number = address_set_from(&gpu_written, start);
            while (address_set_next(&gpu_written, &start, end, &number, false, &part)) {
                copy_list_add(&arena_copies, arena->Offset(part.begin), part.begin,
                              part.end - part.begin);
            }
        };
        SynchronizeMemory(arena, page_start, page_size, false, false);
        if (page_end - page_start > page_size) {
            SynchronizeMemory(arena, page_end - page_size, page_size, false, false);
        }
        add_edge(page_start, image_addr);
        add_edge(image_end, page_end);
        ASSERT_MSG(!arena_copies.is_short, "Out of memory for the lists of copies");
    }
    const bool done = address_set_remove(&gpu_written, page_start, page_end);
    ASSERT_MSG(done, "Out of memory for what the GPU wrote");
    if (has_edges) {
        LandLater(arena_of_edges, &arena_copies, page_start, page_end - page_start, false);
    }
}

void BufferCache::SynchronizeDmaBuffers() {
    fault_process_pending = true;
    fault_manager->ObtainMissed();
    // What is resident can go on from one arena into the next, and be more than is counted in 32
    // bits: arena by arena, a gigabyte at a time
    const arena_blocks_stretch_t* stretches;
    const u32 num_stretches = arena_blocks_all(arena_blocks, &stretches);
    for (u32 i = 0; i < num_stretches; ++i) {
        VAddr at = stretches[i].first_block << block_shift;
        const VAddr end = stretches[i].end_block << block_shift;
        while (at < end) {
            const Buffer* const arena = static_cast<const Buffer*>(
                arena_table_at(&arena_table, at >> ARENA_PAGE_BITS).arena);
            const u64 size = MinU64(MinU64(end, arena->cpu_addr + arena->size_bytes) - at, 1_GB);
            SynchronizeMemory(arena, at, static_cast<u32>(size), false, false);
            at += size;
        }
    }
}

const Buffer* BufferCache::GetArena(u64 first_block, u64 last_block) {
    arena_table_place_t place;
    if (const void* found =
            arena_table_find(&arena_table, first_block >> blocks_per_arena_page_shift,
                             last_block >> blocks_per_arena_page_shift, &place)) {
        return static_cast<const Buffer*>(found);
    }
    ASSERT_MSG(place.page_count != 0,
               "No arena can be over the blocks from %" PRIu64 " to %" PRIu64, first_block,
               last_block);
    const VAddr base = u64{place.first_page} << ARENA_PAGE_BITS;
    const Buffer* const new_arena = NewArena(base, u64{place.page_count} << ARENA_PAGE_BITS);

    const arena_table_place_t whole = place;
    place.arena = new_arena;

    // The arenas that are there become part of it, however many: with small pages one buffer of
    // the game's can go across several
    const arena_blocks_stretch_t* moved;
    const int num_moved = arena_blocks_move(arena_blocks, new_arena->Handle(), base >> block_shift,
                                            (base + new_arena->size_bytes) >> block_shift, &moved);
    ASSERT_MSG(num_moved >= 0, "Out of memory for the arenas' blocks");
    if (num_moved > 0) {
        LOG_WARNING(Render, "Arenas made one of %u pages", place.page_count);
        // Shaders that read by address, of what is recorded already, go by the table as it is
        runtime.AccessBuffer(bda_pagetable_buffer, 0, bda_pagetable_buffer->size_bytes,
                             VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    }
    for (u32 i = 0; i < whole.page_count;) {
        const arena_table_place_t old = arena_table_at(&arena_table, whole.first_page + i);
        i += old.arena ? old.page_count : 1;
        if (!old.arena) {
            continue;
        }
        const Buffer* const old_arena = static_cast<const Buffer*>(old.arena);
        if (dense_arenas) {
            // Memory of its own: what it holds is copied. Bound memory only goes along.
            copy_list_clear(&arena_copies);
            for (int j = 0; j < num_moved; ++j) {
                const VAddr first =
                    MaxU64(moved[j].first_block << block_shift, old_arena->cpu_addr);
                const VAddr end = MinU64(moved[j].end_block << block_shift,
                                         old_arena->cpu_addr + old_arena->size_bytes);
                if (first < end) {
                    copy_list_add(&arena_copies, old_arena->Offset(first), new_arena->Offset(first),
                                  end - first);
                }
            }
            ASSERT_MSG(!arena_copies.is_short, "Out of memory for the lists of copies");
            if (arena_copies.copy_count != 0) {
                runtime.CopyBuffer(old_arena, new_arena, arena_copies.copies,
                                   arena_copies.copy_count);
            }
        }
        DropArena(old_arena);
    }
    if (num_moved > 0) {
        WriteArenaPageTable(new_arena, moved, static_cast<u32>(num_moved), false);
    }
    arena_table_put(&arena_table, &place);
    return new_arena;
}

void BufferCache::DropArena(const Buffer* arena) {
    // Twice, as what is being put together now can still have it, and be of the next submission
    scheduler.DeferOperation([this, arena] {
        scheduler.DeferOperation([this, arena] {
            for (u32 i = 0; i < num_arenas; ++i) {
                if (arenas[i] == arena) {
                    delete arenas[i];
                    arenas[i] = arenas[--num_arenas];
                    return;
                }
            }
        });
    });
}

void BufferCache::EnsureResident(const Buffer* arena, u64 first_block, u64 last_block) {
    const arena_blocks_stretch_t* made;
    const int num_made =
        arena_blocks_ensure(arena_blocks, arena->Handle(), arena->cpu_addr >> block_shift,
                            first_block, last_block + 1, &made);
    ASSERT_MSG(num_made >= 0, "Out of device memory for the blocks from %" PRIu64 " to %" PRIu64,
               first_block, last_block);
    if (num_made != 0) {
        WriteArenaPageTable(arena, made, static_cast<u32>(num_made), true);
    }
}

bool BufferCache::SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size,
                                    bool is_written, bool is_texel_buffer) {
    const bool is_collected = uploads_collect(&uploads, device_addr, size, is_written);
    ASSERT_MSG(is_collected, "Out of memory for what has to be uploaded");
    if (uploads.copies.copy_count != 0) {
        // The pages are watched by now: a write from here on is for the next upload
        copy_list_t* const copies = &uploads.copies;
        const Vulkan::StagingBufferRef staging =
            staging_pool.Request(uploads.total_size, MemoryType::HostUncached);
        for (u32 i = 0; i < copies->copy_count; ++i) {
            const VkBufferCopy& copy = copies->copies[i];
            memory->CopySparseMemory(copy.dstOffset, staging.mapped + copy.srcOffset, copy.size);
        }
        copy_list_move(copies, staging.offset, u64{0} - arena->cpu_addr);
        staging.Flush();
        runtime.UploadBuffer(staging.buffer, arena, copies->copies, copies->copy_count);
    }
    if (is_texel_buffer && !is_written) {
        return SynchronizeMemoryFromImage(arena, device_addr, size);
    }
    return false;
}

bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size) {
    TextureCache::MetaDataInfo meta_info{};
    if (texture_cache.GetMetaInfo(device_addr, &meta_info)) {
        const TextureCache::MetaDataInfo* meta = &meta_info;
        if (meta->type == TextureCache::MetaType::HTile) {
            static constexpr u32 ZmaskUncompressed = 0xf;
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, ZmaskUncompressed);
            return true;
        } else if (meta->type == TextureCache::MetaType::CMask) {
            // An unsupported sample count expands to 0, as it always has
            const u32 expanded_value = CmaskColorExpandedValue(meta->num_samples);
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, expanded_value);
            return true;
        } else {
            LOG_WARNING(Render_Vulkan, "Unhandled metadata type %s",
                        enum_name(&enum_names_VideoCore_TextureCache_MetaType,
                                  static_cast<s64>(meta->type)));
        }
    }
    const ImageId image_id = texture_cache.FindImageFromRange(device_addr, size);
    if (!image_id) {
        return false;
    }
    Image& image = texture_cache.GetImage(image_id);
    if (image.IsScaled()) {
        // Render Resolution: smaller than the guest's memory of it, so not copied there
        return false;
    }
    ASSERT_MSG(device_addr == image.info.guest_address,
               "Texel buffer aliases image subresources %" PRIxPTR " : %" PRIxPTR, device_addr,
               image.info.guest_address);
    const u64 arena_offset = arena->Offset(device_addr);
    // The tiler writes the whole image, which may be more than the range that was asked for:
    // an image that runs past the arena is left, and all of it is backed before it is written
    if (arena_offset + image.info.guest_size > arena->size_bytes) {
        return false;
    }
    EnsureResident(arena, device_addr >> block_shift,
                   (device_addr + image.info.guest_size - 1) >> block_shift);
    Common::SmallVector<VkBufferImageCopy, 8> buffer_copies;
    for (u32 mip = 0; mip < image.info.resources.levels; mip++) {
        const MipInfo& mip_info = image.info.mips_layout[mip];
        const u32 width = static_cast<u32>(MaxU64(image.info.size.width >> mip, 1u));
        const u32 height = static_cast<u32>(MaxU64(image.info.size.height >> mip, 1u));
        const u32 depth = static_cast<u32>(MaxU64(image.info.size.depth >> mip, 1u));
        if (arena_offset + mip_info.offset + mip_info.size > arena->size_bytes) {
            break;
        }
        VkBufferImageCopy copy{};
        copy.bufferOffset = mip_info.offset;
        copy.bufferRowLength = mip_info.pitch;
        copy.bufferImageHeight = mip_info.height;
        copy.imageSubresource.aspectMask =
            static_cast<VkImageAspectFlags>(image.aspect_mask) & ~VK_IMAGE_ASPECT_STENCIL_BIT;
        copy.imageSubresource.mipLevel = mip;
        copy.imageSubresource.baseArrayLayer = 0;
        copy.imageSubresource.layerCount = image.info.resources.layers;
        copy.imageOffset = {0, 0, 0};
        copy.imageExtent = {width, height, depth};
        buffer_copies.push_back(copy);
    }
    if (buffer_copies.empty()) {
        return false;
    }
    texture_cache.TileImage(image, buffer_copies.data(), static_cast<u32>(buffer_copies.size()),
                            arena, arena_offset);
    return true;
}

void BufferCache::WriteArenaPageTable(const Buffer* arena, const arena_blocks_stretch_t* stretches,
                                      u32 num_stretches, bool is_new) {
    u64 num_blocks{};
    for (u32 i = 0; i < num_stretches; ++i) {
        num_blocks += stretches[i].end_block - stretches[i].first_block;
    }
    const Vulkan::StagingBufferRef staging =
        staging_pool.Request(num_blocks * sizeof(VkDeviceAddress), MemoryType::HostUncached);
    VkDeviceAddress* addresses = reinterpret_cast<VkDeviceAddress*>(staging.mapped);
    copy_list_clear(&arena_copies);
    u64 offset = staging.offset;
    for (u32 i = 0; i < num_stretches; ++i) {
        const u64 first = stretches[i].first_block;
        const u64 count = stretches[i].end_block - first;
        const VkDeviceAddress address =
            arena->BufferDeviceAddress() + ((first << block_shift) - arena->cpu_addr);
        for (u64 block = 0; block < count; ++block) {
            *addresses++ = address + (block << block_shift);
        }
        copy_list_add(&arena_copies, offset, first * sizeof(VkDeviceAddress),
                      count * sizeof(VkDeviceAddress));
        offset += count * sizeof(VkDeviceAddress);
    }
    ASSERT_MSG(!arena_copies.is_short, "Out of memory for the lists of copies");
    staging.Flush();
    if (is_new) {
        runtime.UploadBuffer(staging.buffer, bda_pagetable_buffer, arena_copies.copies,
                             arena_copies.copy_count, true);
    } else {
        runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer, arena_copies.copies,
                           arena_copies.copy_count);
    }
}

void BufferCache::SubmitPendingArenaBinds(Vulkan::SubmitInfo& info) {
    const VkSparseBufferMemoryBindInfo* binds;
    const u32 num_binds = arena_blocks_take_binds(arena_blocks, &binds);
    if (num_binds == 0) {
        return;
    }

    const u64 signal_tick = memory_semaphore.NextTick();
    const VkSemaphore signal_sema = static_cast<VkSemaphore>(memory_semaphore.Handle());

    VkTimelineSemaphoreSubmitInfo timeline_si{};
    timeline_si.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timeline_si.signalSemaphoreValueCount = 1u;
    timeline_si.pSignalSemaphoreValues = &signal_tick;

    VkBindSparseInfo sparse_info{};
    sparse_info.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
    sparse_info.pNext = &timeline_si;
    sparse_info.bufferBindCount = num_binds;
    sparse_info.pBufferBinds = binds;
    sparse_info.signalSemaphoreCount = 1u;
    sparse_info.pSignalSemaphores = &signal_sema;

    info.AddWait(VkSemaphore{signal_sema}, signal_tick);
    const VkResult submit_result =
        vkQueueBindSparse(instance.GetGraphicsQueue(), 1, &sparse_info, VK_NULL_HANDLE);
    if (submit_result == VK_ERROR_DEVICE_LOST) {
        instance.ReportDeviceLost();
    }
    ASSERT_MSG(submit_result != VK_ERROR_DEVICE_LOST, "Device lost during submit");
}

} // namespace VideoCore
