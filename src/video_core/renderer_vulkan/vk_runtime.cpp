// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <stdio.h>
#include <string.h>

#include "common/alignment.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_format_traits.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/image.h"

namespace Vulkan {

/// An image, or some aspects of it, as it is copied
static image_copies_side_t Side(const VideoCore::Image& image, VkImageAspectFlags aspect) {
    return {&image.info, image.HostSize(), image.backing->image.image_ci.format, aspect};
}

/// Its colour, or its depth
static image_copies_side_t Side(const VideoCore::Image& image) {
    return Side(image, image.aspect_mask & ~VK_IMAGE_ASPECT_STENCIL_BIT);
}

/// Width, height and depth, for a mark
static u64 MarkSize(const VideoCore::Image& image) {
    return u64(image.info.size.width) | u64(image.info.size.height) << 16 |
           u64(image.info.size.depth) << 32;
}

Runtime::Runtime(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_}, staging_pool{instance_, scheduler_} {
    vk_helpers_device_t device{};
    device.device = instance.GetDevice();
    device.has_texels_8 = instance.IsStorageBuffer8BitAccessSupported();
    device.has_texels_16 = instance.IsStorageBuffer16BitAccessSupported();
    device.identity[0] = instance.GetVendorID();
    device.identity[1] = instance.GetDeviceID();
    for (u32 bits = 8; bits <= 128; bits *= 2) {
        if (instance.IsFormatSupported(vk_helpers_texels(bits),
                                       VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) &&
            (bits == 32 || bits == 128 || instance.IsStorageImageExtendedFormatsSupported())) {
            device.image_texels |= VK_HELPERS_TEXELS(bits);
        }
    }
    const bool is_made = vk_helpers_create(&helpers, &device) != 0;
    ASSERT_MSG(is_made, "Failed to make what the renderer's own passes are made with");

    memory_barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    memory_barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;

    early_use_init(&early_use);
    buffer_uses_clear(&buffer_uses);
    scheduler.SetSessionCallback([this] { EndEarly(); });
}

Runtime::~Runtime() {
    vk_helpers_destroy(&helpers);
}

VkPipeline Runtime::HelperPipeline(u64 name) {
    int is_made;
    const VkPipeline pipeline = vk_helpers_get(&helpers, name, &is_made);
    ASSERT_MSG(pipeline, "Failed to make the pipeline %016llx",
               static_cast<unsigned long long>(name));
    if (is_made) {
        u32 note[VK_HELPERS_NOTE_WORDS];
        char file[36];
        vk_helpers_note(&helpers, name, note);
        snprintf(file, sizeof(file), "%08x%08x%08x%08x", note[3], note[2], note[1], note[0]);
        LOG_INFO(Render_Vulkan, "Made the pipeline %s", file);
        SetObjectName(instance.GetDevice(), pipeline, "Helper %s", file);
        Storage::DataBase::Instance().SaveCopy(Storage::BlobType::HelperNote, file, note,
                                               sizeof(note));
    }
    return pipeline;
}

VkFormat Runtime::DepthFormat(VkFormat format) const {
    return instance.GetSupportedFormat(format, VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT);
}

VkImageView Runtime::TransientView(VkImage image, VkFormat format, VkImageAspectFlags aspect,
                                   VkImageUsageFlags usage, u32 layer) {
    VkImageView view;
    const VkResult result = vk_helpers_view(&helpers, image, format, aspect, usage, layer, &view);
    ASSERT_MSG(result == VK_SUCCESS, "Failed to create image view: %s", ResultName(result));
    scheduler.DeferOperation(
        [device = instance.GetDevice(), view] { vkDestroyImageView(device, view, nullptr); });
    return view;
}

void Runtime::DrawHelper(const RenderState& state, VkPipeline pipeline, VkImageView from) {
    scheduler.BeginRendering(state);
    vk_helpers_draw(&helpers, scheduler.CommandBuffer(), pipeline, from, state.width, state.height);
    scheduler.EndRendering();
    scheduler.GetDynamicState().Invalidate();
}

/// One layer of @view, for a triangle over all of it
static RenderState StateOfColour(u32 width, u32 height, VkImageView view) {
    RenderState state{};
    state.width = width;
    state.height = height;
    state.num_layers = 1;
    state.num_color_attachments = 1;
    state.color_attachments[0].image_view = view;
    state.color_attachments[0].image_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    return state;
}

void Runtime::DrawPlane(u32 width, u32 height, const vk_helpers_plane_t& plane,
                        VkFormat from_format, VkImage from, u32 from_layer, VkImage to,
                        u32 to_layer) {
    const VkImageView from_view =
        TransientView(from, DepthFormat(from_format),
                      plane.is_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT,
                      VK_IMAGE_USAGE_SAMPLED_BIT, from_layer);
    const VkImageView to_view = TransientView(to, plane.format, VK_IMAGE_ASPECT_COLOR_BIT,
                                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, to_layer);
    DrawHelper(StateOfColour(width, height, to_view), HelperPipeline(vk_helpers_plane_name(&plane)),
               from_view);
}

void Runtime::TickFrame() {
    staging_pool.TickFrame();
}

void Runtime::CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                         const VkBufferCopy* copies, u32 num_copies) {
    scheduler.EndRendering();

    bool needs_flush{};
    for (u32 i = 0; i < num_copies; ++i) {
        needs_flush |= IsBufferAccessed(src, copies[i].srcOffset, copies[i].size);
        needs_flush |= IsBufferAccessed(dst, copies[i].dstOffset, copies[i].size, true);
    }
    if (needs_flush) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "buffer copy: to buffer of size, first offset, first size, copies",
                  dst->SizeBytes(), num_copies == 0 ? 0 : copies[0].dstOffset,
                  num_copies == 0 ? 0 : copies[0].size, static_cast<size_t>(num_copies));
    if (num_copies != 0) {
        vkCmdCopyBuffer(cmdbuf, static_cast<VkBuffer>(src->Handle()),
                        static_cast<VkBuffer>(dst->Handle()), num_copies, copies);
    }

    for (u32 i = 0; i < num_copies; ++i) {
        const VkBufferCopy& copy = copies[i];
        AccessBuffer(src, copy.srcOffset, copy.size, VK_PIPELINE_STAGE_2_COPY_BIT,
                     VK_ACCESS_2_TRANSFER_READ_BIT);
        AccessBuffer(dst, copy.dstOffset, copy.size, VK_PIPELINE_STAGE_2_COPY_BIT,
                     VK_ACCESS_2_TRANSFER_WRITE_BIT);
    }
}

VkCommandBuffer Runtime::EarlyCommandBuffer() {
    const VkCommandBuffer cmdbuf = scheduler.UploadCommandBuffer();
    const u64 tick = scheduler.CurrentTick();
    if (early_tick == tick) {
        return cmdbuf;
    }
    early_tick = tick;
    // What earlier submissions do with the memory written here is done first. They end with
    // such a barrier for what they tracked; this has the rest (memory read by address, the
    // staging pool's scratch) too
    VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmdbuf, &dependency);
    return cmdbuf;
}

void Runtime::EndEarly() {
    if (early_tick == 0) {
        return;
    }
    early_tick = 0;
    // All of the list for all of what follows, in one barrier
    VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    dependency.imageMemoryBarrierCount = static_cast<u32>(early_barriers.size());
    dependency.pImageMemoryBarriers = early_barriers.data();
    vkCmdPipelineBarrier2(scheduler.UploadCommandBuffer(), &dependency);
    early_barriers.clear();
}

bool Runtime::CanUploadEarly(const VideoCore::Image* image) const {
    // A target may be drawn into again without a transition (the rasterizer's target memo),
    // so it is not known to be unused; its contents are the GPU's in any case
    return image->backing && image->tick_recorded != scheduler.CurrentTick() &&
           image->info.num_samples == 1 && image->backing->num_samples == 1 &&
           image->aspect_mask == VK_IMAGE_ASPECT_COLOR_BIT && !image->usage.render_target &&
           !image->usage.depth_target && !image->usage.storage &&
           False(image->flags & VideoCore::ImageFlagBits::GpuModified);
}

void Runtime::EarlyTransit(VideoCore::Image* image, VkImageLayout layout,
                           VkPipelineStageFlags2 stage, VkAccessFlags2 access) {
    const VkCommandBuffer cmdbuf = EarlyCommandBuffer();
    image->tick_recorded = scheduler.CurrentTick();
    early_transit.clear();
    image->GetBarriers(early_transit, layout, access, stage);
    VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
    barrier.dstStageMask = stage;
    barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
    VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    dependency.imageMemoryBarrierCount = static_cast<u32>(early_transit.size());
    dependency.pImageMemoryBarriers = early_transit.data();
    vkCmdPipelineBarrier2(cmdbuf, &dependency);
}

void Runtime::EarlyScratchBarrier() {
    // The scratch may be a piece the list has used before: the staging pool hands it out
    // again when it is short of room, as it is only written and read in one go
    VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
    VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(EarlyCommandBuffer(), &dependency);
}

void Runtime::EarlyImageDone(VideoCore::Image* image) {
    // As the rasterizer binds a texture, so that binding it finds nothing to do
    image->GetBarriers(early_barriers, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_ACCESS_2_SHADER_READ_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
}

void Runtime::MarkAllUsed() {
    early_use_mark_all(&early_use, scheduler.CurrentTick());
}

void Runtime::MarkUsed(const VideoCore::Buffer* buffer, u64 offset, u64 size) {
    // By the game's address, as two arenas can have the same memory behind them; the buffers
    // that are not over the game's memory have none and are never uploaded to this way
    if (buffer->CpuAddr() != 0) {
        early_use_mark(&early_use, scheduler.CurrentTick(), buffer->CpuAddr() + offset, size);
    }
}

void Runtime::UploadBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                           const VkBufferCopy* copies, u32 num_copies, bool is_page_table) {
    const u64 tick = scheduler.CurrentTick();
    // An address nothing is at: used only when anything may have been (MarkAllUsed)
    bool is_used = num_copies == 0 || (is_page_table ? early_use_any(&early_use, tick, 0, 1) != 0
                                                     : dst->CpuAddr() == 0);
    for (u32 i = 0; i < num_copies && !is_used && !is_page_table; ++i) {
        is_used = early_use_any(&early_use, tick, dst->CpuAddr() + copies[i].dstOffset,
                                copies[i].size) != 0;
    }
    if (is_used) {
        CopyBuffer(src, dst, copies, num_copies);
        return;
    }
    const VkCommandBuffer cmdbuf = EarlyCommandBuffer();
    instance.Mark(cmdbuf, "early buffer copy: to buffer of size, first offset, first size, copies",
                  dst->SizeBytes(), copies[0].dstOffset, copies[0].size,
                  static_cast<size_t>(num_copies));
    vkCmdCopyBuffer(cmdbuf, src->Handle(), dst->Handle(), num_copies, copies);
    // One more upload to the same place comes after what is drawn with this one
    for (u32 i = 0; i < num_copies; ++i) {
        MarkUsed(dst, copies[i].dstOffset, copies[i].size);
    }
}

void Runtime::FillBuffer(const VideoCore::Buffer* dst, u64 offset, u64 size, u32 value) {
    scheduler.EndRendering();

    if (IsBufferAccessed(dst, offset, size, true)) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "buffer fill: buffer of size, offset, size, value", dst->SizeBytes(),
                  offset, size, value);
    vkCmdFillBuffer(cmdbuf, dst->Handle(), offset, size, value);

    AccessBuffer(dst, offset, size, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
}

void Runtime::InlineData(VideoCore::Buffer* dst, u64 offset, u32 value) {
    scheduler.EndRendering();

    if (IsBufferAccessed(dst, offset, sizeof(value), true)) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "buffer word: buffer of size, offset, value", dst->SizeBytes(), offset,
                  value);
    vkCmdUpdateBuffer(cmdbuf, dst->Handle(), offset, sizeof(value), &value);

    AccessBuffer(dst, offset, sizeof(value), VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT);
}

bool Runtime::Transit(VideoCore::Image* image, VkImageLayout dst_layout,
                      VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access,
                      const view_shape_range_t* subres_range) {
    image->tick_recorded = scheduler.CurrentTick();
    const size_t prev_num_barriers = static_cast<size_t>(image_barriers.size());
    image->GetBarriers(image_barriers, dst_layout, dst_access, dst_stage, subres_range);
    if (image->sample_locs_grid && image_barriers.size() != prev_num_barriers &&
        num_barrier_sample_locs < MaxBarrierSampleLocs) {
        BarrierSampleLocs& entry = barrier_sample_locs[num_barrier_sample_locs];
        const u32 grid = image->sample_locs_grid;
        const u32 count = grid * grid * image->sample_locs_samples;
        for (u32 i = 0; i < count; ++i) {
            entry.locations[i] = VkSampleLocationEXT{image->sample_locs[i * 2] / 16.0f,
                                                     image->sample_locs[i * 2 + 1] / 16.0f};
        }
        entry.info = VkSampleLocationsInfoEXT{
            .sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT,
            .sampleLocationsPerPixel =
                static_cast<VkSampleCountFlagBits>(image->sample_locs_samples),
            .sampleLocationGridSize = {grid, grid},
            .sampleLocationsCount = count,
            .pSampleLocations = entry.locations,
        };
        bool used = false;
        for (size_t i = prev_num_barriers; i < image_barriers.size(); ++i) {
            if (image_barriers[i].oldLayout != image_barriers[i].newLayout) {
                image_barriers[i].pNext = &entry.info;
                used = true;
            }
        }
        num_barrier_sample_locs += used;
    }
    return image_barriers.size() != prev_num_barriers;
}

void Runtime::UploadImage(VideoCore::Image* dst, const VideoCore::Buffer* src,
                          const VkBufferImageCopy* copies, u32 num_copies, bool early) {
    if (early) {
        EarlyTransit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                     VK_ACCESS_2_TRANSFER_WRITE_BIT);
        const VkCommandBuffer cmdbuf = EarlyCommandBuffer();
        instance.Mark(cmdbuf,
                      "early buffer to image: image at, size, w|h<<16|d<<32, copies|buffer size<<8",
                      dst->info.guest_address, dst->info.guest_size,
                      u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                          u64(dst->info.size.depth) << 32,
                      u64(num_copies) | u64(src->SizeBytes()) << 8);
        vkCmdCopyBufferToImage(cmdbuf, src->Handle(), dst->GetImage(),
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_copies, copies);
        EarlyImageDone(dst);
        dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
        return;
    }
    SetBackingSamples(dst, dst->info.num_samples, false);
    scheduler.EndRendering();

    bool needs_flush = Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    for (u32 i = 0; i < num_copies; ++i) {
        const u64 copy_size = image_copies_bytes(&copies[i], dst->backing->image.image_ci.format);
        needs_flush |= IsBufferAccessed(src, copies[i].bufferOffset, copy_size);
    }
    if (needs_flush) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "buffer to image: image at, size, w|h<<16|d<<32, copies|buffer size<<8",
                  dst->info.guest_address, dst->info.guest_size,
                  u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                      u64(dst->info.size.depth) << 32,
                  u64(num_copies) | u64(src->SizeBytes()) << 8);
    if (num_copies != 0) {
        vkCmdCopyBufferToImage(cmdbuf, src->Handle(), static_cast<VkImage>(dst->GetImage()),
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_copies, copies);
    }

    for (u32 i = 0; i < num_copies; ++i) {
        const u64 copy_size = image_copies_bytes(&copies[i], dst->backing->image.image_ci.format);
        AccessBuffer(src, copies[i].bufferOffset, copy_size, VK_PIPELINE_STAGE_2_COPY_BIT,
                     VK_ACCESS_2_TRANSFER_READ_BIT);
    }

    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::DownloadImage(VideoCore::Image* src, const VideoCore::Buffer* dst,
                            const VkBufferImageCopy* copies, u32 num_copies) {
    SetBackingSamples(src, src->info.num_samples);
    scheduler.EndRendering();

    bool needs_flush = Transit(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    for (u32 i = 0; i < num_copies; ++i) {
        const u64 copy_size = image_copies_bytes(&copies[i], src->backing->image.image_ci.format);
        needs_flush |= IsBufferAccessed(dst, copies[i].bufferOffset, copy_size, true);
    }
    if (needs_flush) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "image to buffer: image at, size, w|h<<16|d<<32, buffer of size",
                  src->info.guest_address, src->info.guest_size,
                  u64(src->info.size.width) | u64(src->info.size.height) << 16 |
                      u64(src->info.size.depth) << 32,
                  dst->SizeBytes());
    if (num_copies != 0) {
        vkCmdCopyImageToBuffer(cmdbuf, static_cast<VkImage>(src->GetImage()),
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->Handle(), num_copies,
                               copies);
    }

    for (u32 i = 0; i < num_copies; ++i) {
        const u64 copy_size = image_copies_bytes(&copies[i], src->backing->image.image_ci.format);
        AccessBuffer(dst, copies[i].bufferOffset, copy_size, VK_PIPELINE_STAGE_2_COPY_BIT,
                     VK_ACCESS_2_TRANSFER_WRITE_BIT);
    }
}

bool Runtime::BlitScaled(VideoCore::Image* src, VideoCore::Image* dst, u32 dst_mip,
                         u32 dst_layer) {
    const VkImageAspectFlags src_aspect = src->aspect_mask;
    const VkImageAspectFlags dst_aspect = dst->aspect_mask;
    const bool depth = src->info.props.is_depth || dst->info.props.is_depth;
    if (src_aspect != dst_aspect || (depth && src->info.pixel_format != dst->info.pixel_format) ||
        src->info.num_samples > 1 || dst->info.num_samples > 1 || src->info.props.is_volume ||
        dst->info.props.is_volume) {
        LOG_WARNING(Render_Vulkan, "Render Resolution: no copy from 0x%" PRIxPTR " to 0x%" PRIxPTR,
                    src->info.guest_address, dst->info.guest_address);
        return false;
    }
    const VkFormat src_format = static_cast<VkFormat>(src->info.pixel_format);
    const VkFormat dst_format = static_cast<VkFormat>(dst->info.pixel_format);
    if (!instance.IsFormatSupported(src_format, VK_FORMAT_FEATURE_2_BLIT_SRC_BIT) ||
        !instance.IsFormatSupported(dst_format, VK_FORMAT_FEATURE_2_BLIT_DST_BIT)) {
        LOG_WARNING(Render_Vulkan, "Render Resolution: no copy from format %d to %d",
                    static_cast<int>(src_format), static_cast<int>(dst_format));
        return false;
    }
    SetBackingSamples(dst, 1, false);
    SetBackingSamples(src, 1);
    const image_copies_side_t from = Side(*src, src_aspect);
    const image_copies_side_t to = Side(*dst, dst_aspect);
    VkImageBlit regions[IMAGE_LAYOUT_LEVELS];
    const u32 num_regions = image_copies_stretched(&from, &to, dst_mip, dst_layer, regions);
    if (num_regions == 0) {
        return false;
    }

    scheduler.EndRendering();
    bool needs_flush = Transit(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    needs_flush |= Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (needs_flush) {
        FlushBarriers();
    }
    instance.Mark(scheduler.CommandBuffer(), "blit: from image at, to image at, from w|h, to w|h",
                  src->info.guest_address, dst->info.guest_address,
                  u64(src->info.size.width) | u64(src->info.size.height) << 16 |
                      u64(src->info.size.depth) << 32,
                  u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                      u64(dst->info.size.depth) << 32);
    vkCmdBlitImage(scheduler.CommandBuffer(), src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_regions, regions,
                   depth || !instance.IsFormatSupported(
                                src_format, VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                       ? VK_FILTER_NEAREST
                       : VK_FILTER_LINEAR);

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
    return true;
}

void Runtime::CopyImage(VideoCore::Image* src, VideoCore::Image* dst) {
    // Of one scale, bit for bit as at the game's size
    if (src->IsScaled() != dst->IsScaled() ||
        (src->IsScaled() &&
         (src->scale_num != dst->scale_num || src->scale_den != dst->scale_den))) {
        BlitScaled(src, dst);
        return;
    }
    CopyWhole(src, dst);
}

void Runtime::CopyWhole(VideoCore::Image* src, VideoCore::Image* dst) {
    SetBackingSamples(dst, dst->info.num_samples, false);
    SetBackingSamples(src, src->info.num_samples);
    const image_copies_side_t from = Side(*src);
    const image_copies_side_t to = Side(*dst);
    VkImageCopy regions[IMAGE_LAYOUT_LEVELS];
    CopyRegions(src, from, dst, to, regions, image_copies_whole(&from, &to, regions));
    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyRegions(VideoCore::Image* src, const image_copies_side_t& from,
                          VideoCore::Image* dst, const image_copies_side_t& to,
                          const VkImageCopy* regions, u32 num_regions) {
    if (num_regions == 0) {
        return;
    }
    scheduler.EndRendering();

    // Between colour and depth, where the device does not copy so, by a buffer of the regions' size
    const bool is_direct =
        image_copies_is_direct(&from, &to, instance.IsMaintenance8Supported()) != 0;
    VkBufferImageCopy out[IMAGE_LAYOUT_LEVELS];
    VkBufferImageCopy in[IMAGE_LAYOUT_LEVELS];
    StagingBufferRef between{};
    if (!is_direct) {
        const u64 size = image_copies_through(&from, &to, regions, num_regions, 0, out, in);
        if (size == 0) {
            LOG_WARNING(Render_Vulkan, "No copy from format %d to %d",
                        static_cast<int>(from.gpu_format), static_cast<int>(to.gpu_format));
            return;
        }
        between = staging_pool.Request(size, VideoCore::MemoryType::DeviceLocal);
        for (u32 i = 0; i < num_regions; ++i) {
            out[i].bufferOffset += between.offset;
            in[i].bufferOffset += between.offset;
        }
    }

    bool needs_flush = Transit(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    needs_flush |= Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (!is_direct) {
        needs_flush |= IsBufferAccessed(between.buffer, between.offset, between.size, true);
    }
    if (needs_flush) {
        FlushBarriers();
    }

    instance.Mark(scheduler.CommandBuffer(),
                  "image copy: from image at, to image at, from w|h, to w|h",
                  src->info.guest_address, dst->info.guest_address, MarkSize(*src), MarkSize(*dst));
    if (is_direct) {
        vkCmdCopyImage(scheduler.CommandBuffer(), src->GetImage(),
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->GetImage(),
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_regions, regions);
        return;
    }
    vkCmdCopyImageToBuffer(scheduler.CommandBuffer(), src->GetImage(),
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, between.buffer->Handle(),
                           num_regions, out);
    AccessBuffer(between.buffer, between.offset, between.size, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT);
    FlushBarriers();
    vkCmdCopyBufferToImage(scheduler.CommandBuffer(), between.buffer->Handle(), dst->GetImage(),
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_regions, in);
    AccessBuffer(between.buffer, between.offset, between.size, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_READ_BIT);
}

void Runtime::CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice) {
    if (src->IsScaled() || dst->IsScaled()) {
        BlitScaled(src, dst, mip, slice);
        return;
    }
    // What else @dst has is kept
    SetBackingSamples(dst, dst->info.num_samples);
    SetBackingSamples(src, src->info.num_samples);
    const image_copies_side_t from = Side(*src);
    const image_copies_side_t to = Side(*dst);
    VkImageCopy region;
    CopyRegions(src, from, dst, to, &region,
                image_copies_level(&from, {}, &to, {u16(mip), u16(slice)}, UINT32_MAX, &region));
    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst) {
    if (src->HostSize() != dst->HostSize()) {
        BlitScaled(src, dst);
        return;
    }
    if (src->info.num_samples == 1 && dst->info.num_samples == 1) {
        CopyWhole(src, dst);
    } else if (src->info.num_samples == 1 && dst->info.num_samples > 1 &&
               dst->info.props.is_depth) {
        // Perform a rendering pass to transfer the channels of source as samples in dest.
        bool needs_flush =
            Transit(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
        needs_flush |= Transit(dst, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                               VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                   VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                               VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        if (needs_flush) {
            FlushBarriers();
        }

        const VkFormat format = DepthFormat(dst->info.pixel_format);
        const VkImageView from =
            TransientView(src->GetImage(), src->info.pixel_format, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_USAGE_SAMPLED_BIT, 0);
        RenderState state{};
        state.width = dst->HostSize().width;
        state.height = dst->HostSize().height;
        state.num_layers = 1;
        state.depth_stencil_attachment.image_view =
            TransientView(dst->GetImage(), format, VK_IMAGE_ASPECT_DEPTH_BIT,
                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0);
        state.depth_stencil_attachment.image_layout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        state.depth_stencil_attachment.has_depth = true;
        state.depth_stencil_attachment.depth_clear = true;
        DrawHelper(state, HelperPipeline(vk_helpers_to_depth_name(format, dst->info.num_samples)),
                   from);
    } else {
        LOG_WARNING(Render_Vulkan, "Unimplemented depth overlap copy");
    }
}

void Runtime::CopyDepthStencil(VideoCore::Image* src, VideoCore::Image* dst,
                               const view_shape_range_t& sub_range) {
    if (src->HostSize() != dst->HostSize()) {
        BlitScaled(src, dst);
        return;
    }
    const VkImageAspectFlags aspect = src->aspect_mask & dst->aspect_mask;
    if (!aspect) {
        return;
    }
    const image_copies_side_t from = Side(*src, aspect);
    const image_copies_side_t to = Side(*dst, aspect);
    VkImageCopy region;
    CopyRegions(src, from, dst, to, &region,
                image_copies_level(&from, sub_range.base, &to, sub_range.base,
                                   sub_range.extent.layers, &region));

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyDepthToColor(VideoCore::Image* src, VideoCore::Image* dst, bool stencil,
                               bool uint_out, VkColorComponentFlags write_mask, u32 sample,
                               u32 src_layer, u32 dst_layer) {
    const VkImageAspectFlags plane =
        stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    if (!(src->aspect_mask & plane) || !(dst->aspect_mask & VK_IMAGE_ASPECT_COLOR_BIT)) {
        return;
    }
    // Channels outside the mask keep what they hold
    SetBackingSamples(dst, dst->info.num_samples);
    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    needs_flush |=
        Transit(dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    if (needs_flush) {
        FlushBarriers();
    }

    const u32 src_samples = src->backing->num_samples;
    const u32 width = Common::Min(src->HostSize().width, dst->HostSize().width);
    const u32 height = Common::Min(src->HostSize().height, dst->HostSize().height);
    instance.Mark(scheduler.CommandBuffer(),
                  "depth to colour: from image at, to image at, stencil|sample<<8|samples<<16, "
                  "w|h<<16",
                  src->info.guest_address, dst->info.guest_address,
                  u64(stencil) | u64(sample) << 8 | u64(src_samples) << 16,
                  u64(width) | u64(height) << 16);
    const vk_helpers_plane_t copied = {
        .format = dst->info.pixel_format,
        .samples = dst->backing->num_samples,
        .write_mask = write_mask,
        .from_sample = Common::Min(sample, src_samples - 1),
        .from_several = src_samples > 1,
        .is_stencil = stencil,
        .is_whole = uint_out,
    };
    DrawPlane(width, height, copied, src->info.pixel_format, src->GetImage(), src_layer,
              dst->GetImage(), dst_layer);

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyDepthToFrame(VideoCore::Image* src, VkImage dst) {
    scheduler.EndRendering();
    if (Transit(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT)) {
        FlushBarriers();
    }
    VkImageMemoryBarrier2 barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_NONE,
        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask =
            VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = dst,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    const VkDependencyInfo dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier,
    };
    vkCmdPipelineBarrier2(scheduler.CommandBuffer(), &dependency);

    const VideoCore::Extent3D size = src->HostSize();
    const vk_helpers_plane_t copied = {
        .format = VK_FORMAT_R32_SFLOAT,
        .samples = 1,
        .write_mask = VK_COLOR_COMPONENT_R_BIT,
        .from_several = src->backing->num_samples > 1,
    };
    DrawPlane(size.width, size.height, copied, src->info.pixel_format, src->GetImage(), 0, dst, 0);

    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier2(scheduler.CommandBuffer(), &dependency);
}

void Runtime::DrawMotion(vk_motion_t* motion, VideoCore::Image* depth, VkImage motion_image,
                         VkImageView motion_view) {
    // It reads the draws' index buffers again, which are the game's
    MarkAllUsed();
    scheduler.EndRendering();
    const VkImageLayout layout = depth->info.props.has_stencil
                                     ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                     : VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    Transit(depth, layout,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
    FlushBarriers();
    const VideoCore::Extent3D size = depth->HostSize();
    const VkFormat format = DepthFormat(depth->info.pixel_format);
    const vk_motion_target_t target = {
        .depth_view = TransientView(depth->GetImage(), format, VK_IMAGE_ASPECT_DEPTH_BIT,
                                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0),
        .depth_layout = layout,
        .depth_format = format,
        .motion_image = motion_image,
        .motion_view = motion_view,
        .width = size.width,
        .height = size.height,
    };
    vk_motion_record(motion, scheduler.CommandBuffer(), &target);
    scheduler.GetDynamicState().Invalidate();
}

void Runtime::ResolveImage(VideoCore::Image* src, VideoCore::Image* dst,
                           const view_shape_range_t& src_range,
                           const view_shape_range_t& dst_range) {
    if (src->HostSize() != dst->HostSize() && src->backing->num_samples == 1) {
        BlitScaled(src, dst, dst_range.base.level, dst_range.base.layer);
        return;
    }
    SetBackingSamples(dst, 1, false);
    const image_copies_side_t from = Side(*src, VK_IMAGE_ASPECT_COLOR_BIT);
    const image_copies_side_t to = Side(*dst, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageCopy region;
    // The layers the game has set, of the level it has: more would be drawn over
    const u32 layers = Common::Min<u32>(src_range.extent.layers, dst_range.extent.layers);
    if (!image_copies_level(&from, src_range.base, &to, dst_range.base, layers, &region)) {
        return;
    }
    scheduler.EndRendering();

    const bool needs_resolve = src->backing->num_samples != 1;
    const VkPipelineStageFlags2 dst_stage =
        needs_resolve ? VK_PIPELINE_STAGE_2_RESOLVE_BIT : VK_PIPELINE_STAGE_2_COPY_BIT;

    bool needs_flush = Transit(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst_stage,
                               VK_ACCESS_2_TRANSFER_READ_BIT);
    needs_flush |= Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, dst_stage,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (needs_flush) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "resolve: from image at, to image at, from w|h, to w|h",
                  src->info.guest_address, dst->info.guest_address, MarkSize(*src), MarkSize(*dst));
    if (needs_resolve) {
        const VkImageResolve resolved = {region.srcSubresource, region.srcOffset,
                                         region.dstSubresource, region.dstOffset, region.extent};
        vkCmdResolveImage(cmdbuf, src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          dst->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &resolved);
    } else {
        vkCmdCopyImage(cmdbuf, src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::ClearImage(VideoCore::Image* dst, const view_shape_range_t& range,
                         const VkClearValue& clear_value) {
    scheduler.EndRendering();

    const bool needs_flush =
        Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT, &range);
    if (needs_flush) {
        FlushBarriers();
    }

    const VkImageSubresourceRange vk_range = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = range.base.level,
        .levelCount = range.extent.levels,
        .baseArrayLayer = range.base.layer,
        .layerCount = range.extent.layers,
    };
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "clear: image at, size, w|h<<16|d<<32", dst->info.guest_address,
                  dst->info.guest_size,
                  u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                      u64(dst->info.size.depth) << 32);
    vkCmdClearColorImage(cmdbuf, dst->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         &clear_value.color, 1, &vk_range);

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::ClearStencil(VideoCore::Image* dst, const view_shape_range_t& range, u32 stencil) {
    scheduler.EndRendering();

    const bool needs_flush =
        Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT, &range);
    if (needs_flush) {
        FlushBarriers();
    }

    const VkImageSubresourceRange vk_range = {
        .aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT,
        .baseMipLevel = range.base.level,
        .levelCount = range.extent.levels,
        .baseArrayLayer = range.base.layer,
        .layerCount = range.extent.layers,
    };
    const VkClearDepthStencilValue value = {.depth = 0.0f, .stencil = stencil};
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "clear stencil: image at, value, w|h<<16", dst->info.guest_address,
                  stencil, u64(dst->info.size.width) | u64(dst->info.size.height) << 16);
    vkCmdClearDepthStencilImage(cmdbuf, dst->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                &value, 1, &vk_range);

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
}

void Runtime::SetBackingSamples(VideoCore::Image* image, u32 num_samples, bool copy_backing) {
    VideoCore::Image::BackingImage*& backing = image->backing;
    Common::SmallVector<VideoCore::Image::BackingImage, 2>& backing_images = image->backing_images;
    const VideoCore::ImageInfo& info = image->info;
    if (!backing || backing->num_samples == num_samples) {
        return;
    }
    ASSERT_MSG(!image->info.props.is_depth, "Swapping samples is only valid for color images");
    VideoCore::Image::BackingImage* new_backing = nullptr;
    for (size_t i = 0; i < backing_images.size(); ++i) {
        if (backing_images[i].num_samples == num_samples) {
            new_backing = &backing_images[i];
            break;
        }
    }
    if (!new_backing) {
        const u64 previous_size = Common::AlignUp(image->SizeBytes(), 1024);
        VkImageCreateInfo new_image_ci = backing->image.image_ci;
        new_image_ci.samples = static_cast<VkSampleCountFlagBits>(
            liverpool_vk_samples(num_samples, VkSampleCountFlags{image->supported_samples}));

        new_backing = &backing_images.emplace_back();
        new_backing->num_samples = num_samples;
        new_backing->image = VideoCore::UniqueImage{instance.GetDevice(), instance.GetAllocator()};
        new_backing->image.Create(new_image_ci);
        if (image->memory_usage_counter) {
            *image->memory_usage_counter +=
                Common::AlignUp(image->SizeBytes(), 1024) - previous_size;
        }

        Vulkan::SetObjectName(
            instance.GetDevice(), new_backing->image.image,
            "Image %ux%ux%u %s %d 0x%" PRIx64 ":0x%x L:%u M:%u S:%u (backing)", info.size.width,
            info.size.height, info.size.depth, amdgpu_tile_mode_name(info.tile_mode),
            static_cast<int>(info.pixel_format), info.guest_address, info.guest_size,
            static_cast<unsigned>(info.resources.layers),
            static_cast<unsigned>(info.resources.levels), static_cast<unsigned>(num_samples));
    }

    if (copy_backing) {
        scheduler.EndRendering();
        ASSERT(image->info.resources.levels == 1 && image->info.resources.layers == 1);

        // Transition current backing to shader read layout
        Transit(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);

        // Transition dest backing to color attachment layout, not caring of previous contents
        constexpr VkPipelineStageFlags2 dst_stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        constexpr VkAccessFlags2 dst_access =
            VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        constexpr VkImageLayout dst_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        image_barriers.push_back(VkImageMemoryBarrier2{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = dst_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = new_backing->image,
            .subresourceRange{
                .aspectMask = image->aspect_mask,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = image->info.resources.layers,
            },
        });
        FlushBarriers();

        instance.Mark(scheduler.CommandBuffer(),
                      "samples copy: image at, from samples, to samples, w|h<<16",
                      info.guest_address, backing->num_samples, new_backing->num_samples,
                      u64(image->HostSize().width) | u64(image->HostSize().height) << 16);
        // Copy between ms and non ms backing images
        const VkImageView from =
            TransientView(backing->image, info.pixel_format, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_USAGE_SAMPLED_BIT, 0);
        const VkImageView to =
            TransientView(new_backing->image, info.pixel_format, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0);
        RenderState state = StateOfColour(image->HostSize().width, image->HostSize().height, to);
        state.color_attachments[0].is_clear = true;
        DrawHelper(state,
                   HelperPipeline(vk_helpers_samples_name(
                       info.pixel_format, new_backing->num_samples, backing->num_samples > 1)),
                   from);

        // Update current layout in tracker to new backings layout
        new_backing->states.whole.layout = dst_layout;
        new_backing->states.whole.access_mask = dst_access;
        new_backing->states.whole.pl_stage = dst_stage;
    }

    backing = new_backing;
}

/// Where @offset of @buffer is, for buffer_uses.h. The game's memory is one space, by its address:
/// an arena that is made again larger is over the same memory as the one it was
static u64 UsesPlace(const VideoCore::Buffer* buffer, u64 offset, u64* space) {
    *space = buffer->CpuAddr() != 0 ? BUFFER_USES_GAME : reinterpret_cast<uintptr_t>(buffer);
    return buffer->CpuAddr() + offset;
}

bool Runtime::IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                               bool check_read_access) {
    u64 space;
    const u64 place = UsesPlace(handle, offset, &space);
    return buffer_uses_has(&buffer_uses, space, place, size, check_read_access) != 0;
}

void Runtime::AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                           VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access) {
    MarkUsed(handle, offset, size);

    constexpr static VkAccessFlags2 READ_MASK =
        VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
        VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT |
        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
        VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_MEMORY_READ_BIT;

    constexpr static VkAccessFlags2 WRITE_MASK =
        VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT |
        VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT;

    u64 space;
    const u64 place = UsesPlace(handle, offset, &space);
    buffer_uses_add(&buffer_uses, space, place, size, (src_access & READ_MASK) != 0,
                    (src_access & WRITE_MASK) != 0);

    memory_barrier.srcStageMask |= src_stage;
    memory_barrier.srcAccessMask |= src_access & WRITE_MASK;
}

void Runtime::FlushBarriers() {
    VkDependencyInfo dep_info{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO};

    if (memory_barrier.srcStageMask) {
        dep_info.pMemoryBarriers = &memory_barrier;
        dep_info.memoryBarrierCount = 1U;
    }
    if (!image_barriers.empty()) {
        dep_info.pImageMemoryBarriers = image_barriers.data();
        dep_info.imageMemoryBarrierCount = static_cast<u32>(image_barriers.size());
    }

    if (!dep_info.memoryBarrierCount && !dep_info.imageMemoryBarrierCount) {
        return;
    }

    scheduler.EndRendering();
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    vkCmdPipelineBarrier2(cmdbuf, &dep_info);

    memory_barrier.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    memory_barrier.srcAccessMask = VK_ACCESS_2_NONE;

    image_barriers.clear();
    num_barrier_sample_locs = 0;
    buffer_uses_clear(&buffer_uses);
}

} // namespace Vulkan
