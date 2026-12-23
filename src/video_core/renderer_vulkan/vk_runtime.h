// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/interval_set.h"
#include "common/types.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/early_use.h"
#include "video_core/renderer_vulkan/vk_motion.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/types.h"

namespace VideoCore {
class BlitHelper;
} // namespace VideoCore

namespace Vulkan {

class Instance;
class Scheduler;

class Runtime {
public:
    explicit Runtime(const Instance& instance, Scheduler& scheduler);
    ~Runtime();

    const Instance& GetInstance() const {
        return instance;
    }

    StagingBufferPool& GetStagingPool() {
        return staging_pool;
    }

    void TickFrame();

    /// Copies @num_copies regions at @copies from @src to @dst
    void CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                    const VkBufferCopy* copies, u32 num_copies);

    /// CopyBuffer from a staging buffer the CPU has written into one of the game's: ahead of
    /// all that is recorded for this submission, leaving an open pass be, when none of it has
    /// used what is written. @is_page_table: @dst is not the game's memory but the table the
    /// shaders that read by address go by, written here for the first time.
    void UploadBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                      const VkBufferCopy* copies, u32 num_copies, bool is_page_table = false);

    /// The commands recorded for this submission may use any of the game's memory (a shader
    /// that reads by address): no upload goes ahead of them from here on
    void MarkAllUsed();

    /// They read [@offset, @offset + @size) of @buffer, where no barrier needs to know
    void MarkUsed(const VideoCore::Buffer* buffer, u64 offset, u64 size);

    /// Whether what the CPU wrote of @image can be uploaded ahead of all that is recorded for
    /// this submission: none of it uses the image, and the GPU has no hand in its contents
    bool CanUploadEarly(const VideoCore::Image* image) const;

    /// The list that runs before the submission's others, after all earlier submissions. What
    /// is recorded into it has its own barriers among itself; at its end all of it is seen by
    /// what follows.
    VkCommandBuffer EarlyCommandBuffer();

    /// In that list: @image goes to @layout for @stage and @access, after what the list wrote
    /// to a buffer for them
    void EarlyTransit(VideoCore::Image* image, VkImageLayout layout, VkPipelineStageFlags2 stage,
                      VkAccessFlags2 access);

    /// In that list: what it wrote to buffers is there for a compute shader
    void EarlyScratchBarrier();

    /// @image has been written in that list: at its end it is ready to be sampled
    void EarlyImageDone(VideoCore::Image* image);

    void FillBuffer(const VideoCore::Buffer* dst, u64 offset, u64 size, u32 value);

    void InlineData(VideoCore::Buffer* dst, u64 offset, u32 value);

    bool Transit(VideoCore::Image* image, VkImageLayout dst_layout, VkPipelineStageFlags2 dst_stage,
                 VkAccessFlags2 dst_access,
                 const VideoCore::SubresourceRange* subres_range = nullptr);

    /// Copies @num_copies regions at @copies of @src into @dst; when @early in
    /// EarlyCommandBuffer (CanUploadEarly)
    void UploadImage(VideoCore::Image* dst, const VideoCore::Buffer* src,
                     const VkBufferImageCopy* copies, u32 num_copies, bool early = false);
    /// Copies @num_copies regions at @copies of @src into @dst
    void DownloadImage(VideoCore::Image* src, const VideoCore::Buffer* dst,
                       const VkBufferImageCopy* copies, u32 num_copies);

    void CopyImage(VideoCore::Image* src, VideoCore::Image* dst);
    // Between images of the same layout made at different sizes on the GPU (the libretro
    // core's Render Resolution): each level of src stretched over dst's, starting at dst's
    // level dst_mip and layer dst_layer. False where a blit cannot do it.
    bool BlitScaled(VideoCore::Image* src, VideoCore::Image* dst, u32 dst_mip = 0,
                    u32 dst_layer = 0);
    void CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst,
                             const VideoCore::Buffer* buffer, u64 offset);
    void CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice);

    void CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst);

    void CopyDepthStencil(VideoCore::Image* src, VideoCore::Image* dst,
                          const VideoCore::SubresourceRange& sub_range);

    void ResolveImage(VideoCore::Image* src, VideoCore::Image* dst,
                      const VideoCore::SubresourceRange& src_range,
                      const VideoCore::SubresourceRange& dst_range);
    void ClearImage(VideoCore::Image* dst, const VideoCore::SubresourceRange& range,
                    const VkClearValue& clear_value);
    /// The stencil plane of a depth image, every pixel to one value; its depth is left as it is
    void ClearStencil(VideoCore::Image* dst, const VideoCore::SubresourceRange& range,
                      u32 stencil);

    /// One plane of a depth buffer, from one of its samples, into a colour image
    void CopyDepthToColor(VideoCore::Image* src, VideoCore::Image* dst, bool stencil, bool uint_out,
                          VkColorComponentFlags write_mask, u32 sample, u32 src_layer,
                          u32 dst_layer);

    /// The depth of @src's first layer (its first sample, if it has more) into @dst, an
    /// R32_SFLOAT image of @src's size on the GPU that is not the game's: whatever @dst held
    /// goes, and it is left to be copied from
    void CopyDepthToFrame(VideoCore::Image* src, VkImage dst);

    /// The motion pass (vk_motion.h) over @depth, the frame's depth buffer (one sample a
    /// pixel), into @motion_image, of its size on the GPU, which is left to be copied from
    void DrawMotion(vk_motion_t* motion, VideoCore::Image* depth, VkImage motion_image,
                    VkImageView motion_view);

    void SetBackingSamples(VideoCore::Image* image, u32 num_samples, bool copy_backing = true);

    void AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                      VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access);

    bool IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                          bool check_read_access = false);

    void FlushBarriers();

private:
    /// The early list, if there is one, is about to end
    void EndEarly();

    void MakeCurrent(const VideoCore::Buffer* handle);

private:
    const Instance& instance;
    Scheduler& scheduler;
    VideoCore::BlitHelper* blit_helper;
    StagingBufferPool staging_pool;
    struct BufferBarriers {
        const VideoCore::Buffer* handle;
        using AccessList = IntervalList<Interval>;
        AccessList read_ranges;
        AccessList write_ranges;
    };
    BufferBarriers* resource{};
    Common::SmallVector<BufferBarriers, 8> resources;
    VideoCore::Image::Barriers image_barriers;
    /// The sample positions that go with a pending layout change of a depth buffer last drawn
    /// with the game's own; without them the change leaves its contents undefined
    struct BarrierSampleLocs {
        VkSampleLocationsInfoEXT info;
        VkSampleLocationEXT locations[32];
    };
    static constexpr u32 MaxBarrierSampleLocs = 16;
    BarrierSampleLocs barrier_sample_locs[MaxBarrierSampleLocs];
    u32 num_barrier_sample_locs{};
    /// What this submission's commands have used of the game's memory (UploadBuffer)
    early_use_t early_use;
    /// The submission EarlyCommandBuffer was last begun for
    u64 early_tick{};
    /// To go at the end of the early list: the images written in it
    VideoCore::Image::Barriers early_barriers;
    VideoCore::Image::Barriers early_transit;
    VkMemoryBarrier2 memory_barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
};

} // namespace Vulkan
