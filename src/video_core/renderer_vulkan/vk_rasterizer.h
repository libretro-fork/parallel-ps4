// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>

#include "common/interval_set.h"
#include "common/published.h"
#include "common/target_addrs.h"
#include "video_core/amdgpu/depth_pick.h"
#include "video_core/amdgpu/draw_match.h"
#include "video_core/amdgpu/draw_ring.h"
#include "video_core/amdgpu/index_range.h"
#include "video_core/amdgpu/known_dispatch.h"
#include "video_core/amdgpu/occlusion_book.h"
#include "video_core/amdgpu/pending_labels.h"
#include "video_core/amdgpu/pending_writes.h"
#include "video_core/amdgpu/viewports.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/buffer_cache/const_ring.h"
#include "video_core/gpu_backend.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/vk_motion.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/image_uses.h"
#include "video_core/texture_cache/texture_cache.h"

namespace AmdGpu {
struct Liverpool;
union Regs;
union CbDbExtent;
struct ComputeProgram;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {

class GraphicsPipeline;
class Runtime;

class Rasterizer {
public:
    /// What the rest of the core holds of the rasterizer (video_core/gpu_backend.h): the entry
    /// points, and the state read without a call. First of the members, and its entry points
    /// set as it is made: the page tracker is given it before the constructor's body runs
    gpu_rasterizer_t gpu{&gpu_vk_rasterizer_ops};
    static Rasterizer* FromGpu(gpu_rasterizer_t* r);
    static const Rasterizer* FromGpu(const gpu_rasterizer_t* r);

    /// The draw pipe's, the read backs' and the occlusion queries' progress, as text for a
    /// stall report (Liverpool::Describe). Any thread; the numbers may be a moment apart.
    void DescribeProgress(char* buf, size_t size) const;

    explicit Rasterizer(const Instance& instance, Scheduler& scheduler, Runtime& runtime,
                        AmdGpu::Liverpool* liverpool);
    ~Rasterizer();

    [[nodiscard]] Scheduler& GetScheduler() noexcept {
        return scheduler;
    }

    [[nodiscard]] Runtime& GetRuntime() noexcept {
        return runtime;
    }

    [[nodiscard]] VideoCore::BufferCache& GetBufferCache() noexcept {
        return buffer_cache;
    }

    [[nodiscard]] VideoCore::TextureCache& GetTextureCache() noexcept {
        return texture_cache;
    }

    void Draw(bool is_indexed, u32 index_offset = 0);
    void DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 size, u32 max_count,
                      VAddr count_address, u16 vertex_sgpr_offset, u16 instance_sgpr_offset);

    void DispatchDirect();
    void DispatchIndirect(VAddr address, u32 offset, u32 size);

    /// A host marker's label made only when host markers are on, on the stack
    void HostMarkerBegin(const char* format, ...) SHAD_PRINTF(2, 3);

    /// @str is the label, ended by a NUL
    void ScopeMarkerBegin(const char* str, bool from_guest = false);
    static constexpr size_t MarkerBytes = 256;
    /// The label in @text, cut to its room and ended by a NUL, as Vulkan reads it
    static const char* MarkerText(char* text, size_t size) {
        size = size < MarkerBytes - 1 ? size : MarkerBytes - 1;
        text[size] = '\0';
        return text;
    }
    void ScopeMarkerEnd(bool from_guest = false);
    void ScopedMarkerInsert(const char* str, bool from_guest = false);
    void ScopedMarkerInsertColor(const char* str, const u32 color, bool from_guest = false);

    void FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds);
    void CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds);
    u32 ReadDataFromGds(u32 gsd_offset);
    bool InvalidateMemory(VAddr addr, u64 size, bool assume_locks = false);
    /// A write fault of the game at @addr: InvalidateMemory, then the other pages of the fault's
    /// window that only the buffer cache watches are given up too (BufferCache::ExtendWriteFault)
    bool OnWriteFault(VAddr addr, u64 size, bool assume_locks);
    bool ReadMemory(VAddr addr, u64 size, bool assume_locks = false);
    bool IsMapped(VAddr addr, u64 size);
    /// True when any of [addr, addr + size) is GPU mapped memory, where the pages may be protected
    bool TouchesMapped(VAddr addr, u64 size);
    void MapMemory(VAddr addr, u64 size);
    void RegisterMemory(VAddr addr, u64 size);
    void UnmapMemory(VAddr addr, u64 size);

    u64 Flush();
    void Finish();
    void OnSubmit();
    void OnFence();
    /// A frame of the game's is done
    void OnFlip();

    /// While frames are made for the frontend's temporal upscaler: the depth target that is
    /// the picture's, as of the frame the game last finished (amdgpu/depth_pick.h): its
    /// address in the game's memory, 0 for none
    u64 FrameDepthAddress() const {
        return frame_depth_address;
    }
    /// Whether its depth is 1 at the near plane and 0 at the far one
    bool FrameDepthInverted() const {
        return depth_pick.inverted != 0;
    }

    /// After OnFlip, once for each frame of the game's: how far every pixel of it moved since
    /// the frame before into @image, of @depth's size on the GPU; @depth is the frame's depth
    /// buffer (null: there is none, or no image). False when there is nothing to tell it by,
    /// and @image is then as it was. The next frame's draws are noted from here on.
    bool DrawMotion(VideoCore::Image* depth, VkImage image, VkImageView view);

    /// The draw pipe (docs/draw_pipe.md), with the Draw Pipe option: the GPU thread (stage
    /// A) decodes, keeps the registers and picks each draw's pipeline, and a thread of the
    /// rasterizer's own (stage B) records it, and does everything else the GPU thread asks
    /// of the rasterizer, in the order asked. Null without it.
    /// Whether it runs is gpu.pipe_on.
    /// Whether this thread is the draw pipe's first (the GPU thread, with the pipe on)
    /// Stage A, the draw pipe on: the label (a fence's value) the packet just sent writes;
    /// @bytes 0: a write there whose value is not known now
    void PipeNoteLabel(VAddr addr, u64 value, u32 bytes);
    /// Stage A: the value a label stage B has yet to write puts in the word at @addr, if known
    /// (pending_labels.h); false with the draw pipe off, as everything is written at once then
    [[nodiscard]] bool PipeLabel(VAddr addr, u32* value) const;
    [[nodiscard]] bool PipeOnStageA() const {
        return OnStageA();
    }
    /// @fn(@ctx, @data, @words) on the thread that records, in order with the draws before
    /// it: stage B, given a copy of @data, when called on stage A; else here and now
    using InOrderFn = void (*)(void* ctx, const u32* data, u32 words);
    /// It writes [@write_addr, @write_addr + @write_size) of the game's memory, if any (all
    /// of it with ~0: not known)
    void InOrder(InOrderFn fn, void* ctx, const void* data, u32 words, VAddr write_addr = 0,
                 u64 write_size = 0);
    /// The game dumped its depth block's pixel counters at @addr, @pairs of them (ZPASS_DONE),
    /// on the thread that records: false when the host's occlusion queries are not to be had
    /// (the counters are then made up as before). See occlusion_book.h.
    bool OcclusionDump(VAddr addr, u32 pairs);
    /// Before the GPU thread reads the game's memory where a write earlier in the stream may
    /// land (CondExec): with the draw pipe, waits until stage B has done those writes
    void BeforeMemoryRead();

    PipelineCache& GetPipelineCache() {
        return pipeline_cache;
    }

    uintptr_t GetGpuCommandProcessorThread();
#ifdef __linux__
    u32 GetGpuCommandProcessorThreadId();
#endif

private:
    /// The registers the draw or dispatch being recorded reads: Liverpool's, through pointers
    /// so that a copy of them can stand in for them (the size hints of the colour and depth
    /// targets with them; the compute program of the queue running, or a copy of it)
    const AmdGpu::Regs& Regs() const {
        return *regs_view;
    }
    const AmdGpu::CbDbExtent* CbExtent() const {
        return cb_extent_view;
    }
    const AmdGpu::CbDbExtent& DbExtent() const {
        return *db_extent_view;
    }
    const AmdGpu::ComputeProgram& CsRegs() const;

    /// The game's occlusion queries (OcclusionDump): the host's query pool, a slot a draw
    /// counted in a window, and their bookkeeping; the results read and written into the
    /// game's memory once the GPU is done (OcclusionResult, on the scheduler's thread for
    /// that), those still to come counted for the destructor
    VkQueryPool occlusion_pool{};
    occ_book_t* occlusion_book{};
    bool occlusion_precise{};
    /// (gpu.occlusion_pending and gpu.occlusion_done: read through the seam)
    retro_eventcount_t occlusion_ec{};
    /// Before and after a draw: counted in a slot if a window is open
    bool OcclusionBegin(VkCommandBuffer cmdbuf, u32* slot);
    void OcclusionEnd(VkCommandBuffer cmdbuf, bool counted, u32 slot);
    /// A draw left out while a query is open: the query's pixels are not known
    void OcclusionMissed();
    void OcclusionResult(VAddr end_addr, u32 pairs, u32 first, u32 end, u32 bound, bool overflow);
    void OcclusionStart();
    void OcclusionStop();

    /// The draw pipe's own (PipeOn)
    using PipeFn = void (*)(Rasterizer* self, const u32* payload, u32 words);
    /// Whether this is stage A (the GPU thread, with the pipe on)
    bool OnStageA() const;
    /// Stage A: room for a packet for @fn of @words words, in the ring; null once the pipe
    /// is stopping. The registers written since the packet before go first. PipeEnd sends it.
    u32* PipeBegin(PipeFn fn, u32 words);
    void PipeEnd();
    void PipeFlushRegs();
    void PipeStart();
    void PipeStop();
    static void PipeThread(void* self);
    /// Stage A: a draw or dispatch, its pipeline picked here, recorded on stage B
    enum class PipeWorkKind : u32 { Draw, DrawIndirect, Dispatch, DispatchIndirect };
    void PipeWork(PipeWorkKind kind, bool is_indexed, u32 index_offset, VAddr arg_address,
                  u32 offset, u32 stride, u32 max_count, VAddr count_address, u16 vertex_sgpr,
                  u16 instance_sgpr);
    static void PipeRunWork(Rasterizer* self, const u32* payload, u32 words);
    /// Stage A's answer to whether a draw may be left out while its pipeline is made
    static bool PipeMaySkip(void* self);
    /// Stage A: the draw's targets drawn into this frame (target_addrs.h)
    void PipeMarkTargets();
    static void PipeNote(void* ctx, const char* what, u64 a, u64 b, u64 c, u64 d);
    static void PipeDefer(void* ctx, PipelineCache::DeferFn fn, void* a, void* b);
    /// Stage A: what is read back into [@addr, @addr + @size) landed, by stage B (only when
    /// something is being read back there: else nothing is waited for)
    void PipeWaitWritebacks(VAddr addr, u64 size);
    /// Stage B has done the packet stage A numbered @seq (pipe_sent), and stage A waits for
    /// that: only before it reads the game's memory where a write sent before may land
    bool PipeReached(u32 seq) const;
    void PipeWaitReached(u32 seq);
    /// Whether picking @pipeline read the game's memory: a stage walks its resource tables or
    /// reads V#s through a pointer in its user data
    static bool PipePickReadMemory(const Pipeline& pipeline);
    void PipeWaitDone(retro_atomic_int_t* done);
    /// The compute pipeline of a dispatch: stage A's pick on stage B, else the cache's
    const ComputePipeline* DispatchPipeline();

    void PrepareRenderState(const GraphicsPipeline* pipeline);
    RenderState BeginRendering(const GraphicsPipeline* pipeline);
    /// The registers and pipeline fields PrepareRenderState and BeginRendering read, as bytes
    /// (TargetMemo)
    void BuildTargetKey(const GraphicsPipeline* pipeline);
    /// BeginRendering with the targets of TargetMemo: their state when nothing it depends on
    /// changed, false when the full BeginRendering is needed
    bool BeginRenderingFromMemo(RenderState& state);
    /// No target of target_memo is to be found again (Image::binding.needs_rebind)
    bool TargetMemoImagesCurrent();
    void Resolve();
    void DepthStencilCopy(bool is_depth, bool is_stencil);
    void DepthToColor(bool is_stencil, u32 sample);
    void EliminateFastClear();

    void UpdateDynamicState(const GraphicsPipeline* pipeline, bool is_indexed) const;
    void UpdateViewportScissorState() const;
    void UpdateDepthStencilState() const;
    void UpdatePrimitiveState(bool is_indexed) const;
    void UpdateRasterizationState() const;
    void UpdateColorBlendingState(const GraphicsPipeline* pipeline) const;

    bool FilterDraw();
    /// What a draw with @regs is instead of a draw with its pipeline (anything but None:
    /// FilterDraw does it and the draw goes no further). Reads the registers and nothing else.
    enum class SpecialDraw : u32 {
        None,
        EliminateFastClear,
        FmaskDecompress,
        Resolve,
        NoPrimitive,
        DepthToColor,
        DepthStencilCopy,
    };
    static SpecialDraw ClassifyDraw(const AmdGpu::Regs& regs);

    void BindBuffers(const Shader::Info& stage, gcn_bindings_t& binding,
                     Shader::PushData& push_data);
    /// A frame's notes (frame_notes.h): the first words of a buffer a shader is given
    void NoteBufferWords(const Shader::Info& stage, u32 index, VAddr address, u64 size,
                         const u8* words, bool from_pipe);
    /// Finds the textures of @stage and describes its bindings; SettleTextures has the rest,
    /// once those of all the stages are found
    void BindTextures(const Shader::Info& stage, gcn_bindings_t& binding);
    /// The views of the textures found, and each image made ready for all that the draw or
    /// dispatch has it for (image_uses.h)
    void SettleTextures();
    /// What the game asks for with @sharp, the @entry-th of those it is bound as
    void DescribeTexture(VideoCore::TextureCache::TextureDesc& desc, const AmdGpu::Image& sharp,
                         const Shader::ImageResource& image_desc, u32 entry);
    /// Whether what is seen of @image, a target of the draw's, is drawn into by it too
    bool MeetsTarget(VideoCore::ImageId image_id, const VideoCore::Image& image,
                     const view_shape_range_t& range) const;
    /// What the draw has @image for: with the textures settled, all of it
    image_uses_t UsesOf(const VideoCore::Image& image);
    void ReadyTarget(VideoCore::Image& image, const image_uses_t& uses,
                     const view_shape_range_t& range);

    /// The textures a stage bound at its last draw, for the next: most draws bind the same
    /// textures as the draw of the same shader before them. Kept after a draw that found
    /// them all (no T# rejected, none written to as storage, none found again), by the
    /// stage; taken while its T#s are byte for byte the same and no image was registered or
    /// unregistered since (the images, their places and their views are those found then),
    /// each still the one its T# found (a stencil still read through the same depth image),
    /// not to be found again, on the same backing with the samples its view wants. The
    /// draw then only does what each draw does: the bound flags, the update of what the CPU
    /// wrote, the layout change, the usage and the descriptor.
    struct TextureSetMemo {
        static constexpr u32 MaxResources = 16;
        static constexpr u32 MaxBindings = 16;
        struct Binding {
            VideoCore::ImageId found_id;
            VideoCore::ImageId image_id;
            VideoCore::ImageViewInfo view_info;
            VkImageView view;
            const void* backing;
            u8 resource;
            u8 entry; // of those the resource is bound as
        };
        const Shader::Info* stage;
        u64 pgm_hash;
        u64 generation;
        u32 num_resources;
        u32 num_images;
        bool valid;
        AmdGpu::Image sharps[MaxResources];
        Binding bindings[MaxBindings];
    };
    static constexpr u32 TextureSetSlots = 256;
    TextureSetMemo texture_set_memo[TextureSetSlots]{};
    static u32 TextureSetSlot(const Shader::Info* stage) {
        const u64 p = reinterpret_cast<u64>(stage);
        return static_cast<u32>((p >> 4) ^ (p >> 12) ^ (p >> 20)) & (TextureSetSlots - 1);
    }
    /// BindTextures' finding of the textures from @memo; false, with nothing done, when the
    /// memo is not this stage's or no longer holds
    bool BindTexturesFromMemo(const TextureSetMemo& memo, const Shader::Info& stage,
                              const AmdGpu::Image* sharps, u32 num_resources);
    void BindResources(const Pipeline* pipeline);

    void BindVertexBuffers(const GraphicsPipeline* pipeline);
    void CaptureDrawVertices(const GraphicsPipeline* pipeline, bool is_indexed, u32 index_offset);
    void BindIndexBuffer(u32 index_offset = 0, bool is_indirect = false);

    void ResetBindings(bool is_compute);
    void DumpCapturedTextures();

    /// Does what the compute shader @info does to an image, when that is known by what it is given
    /// (known_dispatch.h). False: it is to be run, also if some of it was done.
    bool RunKnown(const Shader::Info& info, bool is_indirect);
    /// The game's memory, unless the GPU wrote there since: then false
    bool ReadKnown(VAddr address, void* out, u32 size);
    bool CopyKnown(const amdgpu_known_buffer_t& from, const amdgpu_known_buffer_t& to);
    bool ClearKnown(const amdgpu_known_buffer_t& value, const amdgpu_known_buffer_t& to);
    bool FillKnownStencil(const amdgpu_known_buffer_t& to, const u32 fill[2], u64 threads);

private:
    friend class VideoCore::BufferCache;

    const Instance& instance;
    Scheduler& scheduler;
    Runtime& runtime;
    VideoCore::PageManager page_manager;
    VideoCore::BufferCache buffer_cache;
    VideoCore::TextureCache texture_cache;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    // sorted, merged; read on every access check, changed on a map or unmap
    Common::Published<IntervalList<>> mapped_ranges;
    PipelineCache pipeline_cache;
    const bool host_markers_enabled;
    const bool guest_markers_enabled;

    struct ImageBinding {
        VideoCore::ImageId image_id;
        VideoCore::TextureCache::ImageDesc desc;
    };
    struct TextureBinding {
        VideoCore::ImageId image_id;
        VideoCore::ImageId found_id; // before a stencil was found to be its depth buffer's
        VideoCore::TextureCache::TextureDesc desc; // no info when the memo had it
        VkDescriptorImageInfo* image_info;
        const void* backing; // the view's
        u32 unified;         // the shader's binding, ~0 when not the first of it
        u8 resource;
        u8 entry;
    };
    /// Those of all the stages, one after the other
    TextureBinding image_bindings[Shader::NUM_IMAGES];
    u32 num_image_bindings{};
    struct StageTextures {
        const Shader::Info* stage;
        TextureSetMemo* memo; // null when it is not kept
        u32 first;
        u32 count;
        bool is_from_memo;
        bool is_kept;
    };
    StageTextures stage_textures[MaxShaderStages];
    u32 num_stage_textures{};
    ImageBinding cb_descs[AmdGpu::NUM_COLOR_BUFFERS];
    ImageBinding db_desc;

    Common::StaticVector<VkDescriptorImageInfo, Shader::NUM_IMAGES> image_infos;
    Common::StaticVector<VkDescriptorBufferInfo, Shader::NUM_BUFFERS> buffer_infos;

    struct BoundBuffer {
        const VideoCore::Buffer* buffer;
        u64 offset;
        u32 size;
        VkAccessFlags2 src_access;
    };
    Common::SmallVector<BoundBuffer, 64> bound_buffers;
    Common::SmallVector<VideoCore::ImageId, 64> bound_images;

    u32 set_write_index{};
    Common::SmallVector<VkWriteDescriptorSet, 64> set_writes;
    Shader::PushData push_data;
    /// What a pipeline that KnowsScale is told: which images bound for it are made smaller
    spirv_scale_push_t scale_push{};
    void PushScale(const Pipeline* pipeline);

    /// What of the depth target the draw being put together clears, when that is not all of it
    /// (amdgpu_clear_area): done in its pass, before it is drawn. No aspect for nothing.
    struct DepthAreaClear {
        VkImageAspectFlags aspects;
        VkClearDepthStencilValue value;
        amdgpu_area_t area;
    };
    DepthAreaClear depth_area_clear{};
    void ClearDepthArea(const RenderState& state);

    /// The viewports of the registers into @out (room for AMDGPU_VIEWPORTS_MAX), for targets at
    /// that scale; returns how many
    u32 DescribeViewports(amdgpu_viewport_t* out, u32 scale_num, u32 scale_den) const;

    /// What the draw being put together samples of what it draws into (image_uses_loop)
    VkImageAspectFlags attachment_feedback_loop{};
    const AmdGpu::Regs* regs_view{};
    const AmdGpu::CbDbExtent* cb_extent_view{};
    const AmdGpu::CbDbExtent* db_extent_view{};
    // Null: the running queue's (Liverpool::GetCsRegs)
    const AmdGpu::ComputeProgram* cs_regs_view{};

    /// The draw pipe: the ring, stage B's thread, its registers; stage A's targets and frame
    /// count; stage B's pipeline for the draw or dispatch it records, picked on stage A
    draw_ring_t* pipe{};
    sthread_t* pipe_thread{};
    uintptr_t pipe_b_thread{};
    retro_atomic_int_t pipe_b_tid{};
    retro_eventcount_t pipe_done_ec{};
    /// Stage A's count of the packets it sent, the last copy into the game's memory and the
    /// last write of any kind among them; stage B's count of those it has done
    u32 pipe_sent{};
    u32 pipe_copy_seq{};
    u32 pipe_write_seq{};
    retro_atomic_int_t pipe_done{};
    u64 pipe_read_waits{};
    /// Stage A's writes into the game's memory still to be done by stage B, by range; the
    /// room it copies a draw's small read-only buffers into (step 5), the buffer that is it
    pending_writes_t* pipe_writes{};
    /// Stage A's labels still to be written by stage B, with their values (PipeLabel)
    pending_labels_t* pipe_labels{};
    const_ring_t* pipe_consts{};
    VideoCore::Buffer* pipe_consts_buffer{};
    u32 pipe_consts_retire{};
    u64 pipe_consts_bound{};
    u64 pipe_consts_left{};
    /// Stage A: a write into [@addr, @addr + @size) sent in the packet just sent
    void PipeNoteWrite(VAddr addr, u64 size);
    /// Stage A: the draw's read-only buffers of @info copied into the room, at @offsets
    /// (one per buffer, ~0u where not); @written the ranges the draw writes
    void PipeCopyConstants(const Shader::Info& info, u32* offsets, const VAddr* written,
                           u32 num_written);
    AmdGpu::Regs* pipe_regs{};
    target_addrs_t* pipe_targets{};
    /// Stage A's count of the game's frames is gpu.pipe_frame (target_addrs.h): a flip sent
    /// counts one
    /// The targets stage A marked last, and in which frame: marked again only when they change
    u64 pipe_marked[AmdGpu::NUM_COLOR_BUFFERS + 1]{};
    u32 pipe_marked_frame{};
    const Pipeline* pipe_picked{};
    bool pipe_has_picked{};

    /// The targets of the last draw, for the next: most draws go on drawing into the pass the
    /// one before opened. Remembered after a full BeginRendering that had no clear and no
    /// target also sampled; used while the target registers (key) are byte for byte the same,
    /// no image was registered or unregistered (generation), the scheduler still has that
    /// pass open, and each target is still clean, not sampled, not to be found again, on the
    /// same backing in the same layout, and not fast cleared since. Any draw that does not
    /// use it forgets it.
    struct TargetKey {
        AmdGpu::ColorBuffer color_buffers[AmdGpu::NUM_COLOR_BUFFERS];
        AmdGpu::CbDbExtent cb_extent[AmdGpu::NUM_COLOR_BUFFERS];
        AmdGpu::DepthBuffer depth_buffer;
        AmdGpu::DepthView depth_view;
        AmdGpu::DepthControl depth_control;
        AmdGpu::DepthRenderControl depth_render_control;
        AmdGpu::CbDbExtent db_extent;
        u64 htile_address;
        u32 aa_sample_locs[16];
        u32 color_control;
        u32 color_target_mask;
        u32 stencil_clear;
        u32 depth_clear;
        u32 mrt_mask;
        u8 color_samples[AmdGpu::NUM_COLOR_BUFFERS];
        u8 num_samples;
        u8 sample_locations;
    };
    struct TargetMemo {
        bool valid;
        u64 generation;
        TargetKey key;
        VideoCore::ImageId cb_ids[AmdGpu::NUM_COLOR_BUFFERS];
        VideoCore::ImageId db_id;
        const void* backings[AmdGpu::NUM_COLOR_BUFFERS + 1];
        u32 layouts[AmdGpu::NUM_COLOR_BUFFERS + 1];
        // Each target's fast clear metadata (CMASK, HTILE) and the slice drawn into
        VAddr metas[AmdGpu::NUM_COLOR_BUFFERS + 1];
        u16 slices[AmdGpu::NUM_COLOR_BUFFERS + 1];
        u32 scale_num;
        u32 scale_den;
        RenderState state;
    };
    TargetMemo target_memo{};
    TargetKey target_key{};
    /// PrepareRenderState took the targets from target_memo
    bool target_memo_hit{};
    // The frontend's temporal upscaler: the frame's depth-writing draws counted by the depth
    // target they go into, while frames are made for it (OnFlip, CountDepthDraw)
    void CountDepthDraw();
    depth_pick_t depth_pick{};
    bool depth_counting{};
    // Added to a texture's level where the hardware picks it: the picture is made smaller for
    // the upscaler than it is shown. 0 without one.
    float lod_bias{};
    // The depth target of the pass being drawn: its address, its size as the game has it,
    // kept while the pass is the same (BeginRendering)
    u64 bound_depth_address{};
    u32 bound_depth_width{};
    u32 bound_depth_height{};
    u64 frame_depth_address{};
    // Its motion vectors (docs/temporal_upscaler.md, vk_motion.h): the frame's draws into the
    // picture's depth target keep where their vertices land, two frames' worth in one buffer.
    // Made when an upscaler first takes the frames, and kept.
    static constexpr u32 MotionPositions = 2 * 1024 * 1024; // a frame: 32 MiB
    static constexpr u32 MotionDraws = 8192;
    static constexpr u32 MotionRanges = 16384;
    void MotionStart();
    /// For a pipeline that keeps positions: where this draw's go, told to its shader, and the
    /// draw noted for the motion pass. After its state is set, before it is drawn.
    void StorePositions(const GraphicsPipeline* pipeline, bool is_indexed, u32 index_offset,
                        u32 vertex_offset, u32 instance_offset);
    vk_motion_t motion{};
    draw_match_t motion_match{};
    index_range_t motion_ranges{};
    VideoCore::Buffer* motion_positions{};
    bool motion_failed{};
    /// The target the frame's draws were noted for is still the picture's
    bool motion_usable{};
    // The index buffer the draw being recorded has bound
    VkBuffer bound_index_buffer{};
    u64 bound_index_offset{};
    u32 bound_index_bytes{};
    // The scale the bound targets are made at on the GPU (Image::scale_num / scale_den),
    // which the viewports and scissors follow
    /// With precise readbacks the GPU is given what has been recorded every so many draws and
    /// dispatches, at a dispatch, where no pass is open. See FlushEarly.
    static constexpr u32 EarlyFlushCommands = 256;
    const bool early_flush;
    u64 commands_tick{};
    u32 commands_since_submit{};
    /// Counts a draw or dispatch recorded since the last submit
    u32 CountCommand();
    void FlushEarly();

    u32 target_scale_num = 1;
    u32 target_scale_den = 1;
    bool needs_barrier{};
    /// The pipeline of the draw being set up; null when the draw is not made
    const GraphicsPipeline* DrawPipeline(const DrawIndirectParams params = {});
    /// Asynchronous shader compilation: whether the game drew, the frame before, into every
    /// image the draw being set up draws into
    bool TargetsDrawnLastFrame();
    /// A vertex capture's: the vertices the draw being recorded reads, and its indices read
    /// to find them
    u32 capture_first_vertex{};
    u32 capture_num_vertices{};
    Common::SmallVector<u8, 1> capture_indices;
};

} // namespace Vulkan
