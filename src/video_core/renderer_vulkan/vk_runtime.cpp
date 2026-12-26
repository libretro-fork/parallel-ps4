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

static VkImageType ConvertImageType(AmdGpu::ImageType type) noexcept {
    switch (type) {
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color1DArray:
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DMsaa:
    case AmdGpu::ImageType::Color2DArray:
    case AmdGpu::ImageType::Cube:
        return VK_IMAGE_TYPE_2D;
    case AmdGpu::ImageType::Color3D:
        return VK_IMAGE_TYPE_3D;
    default:
        UNREACHABLE_MSG("Unexpected image type %u", u32(type));
    }
}

/// The layers a copy between @src_info and @dst_info can take of each, into *@out_src_layers
/// and *@out_dst_layers
static void SanitizeCopyLayers(const VideoCore::ImageInfo& src_info,
                               const VideoCore::ImageInfo& dst_info, const u32 depth,
                               u32* out_src_layers, u32* out_dst_layers) {
    const VkImageType vk_src_type = ConvertImageType(src_info.Type());
    const VkImageType vk_dst_type = ConvertImageType(dst_info.Type());

    u32 src_layers = src_info.resources.layers;
    u32 dst_layers = dst_info.resources.layers;

    // 3D images can only use 1 layer.
    if (vk_src_type == VK_IMAGE_TYPE_3D && src_layers != 1) {
        LOG_WARNING(Render_Vulkan, "Coercing copy 3D source layers %u to 1.", src_layers);
        src_layers = 1;
    }
    if (vk_dst_type == VK_IMAGE_TYPE_3D && dst_layers != 1) {
        LOG_WARNING(Render_Vulkan, "Coercing copy 3D destination layers %u to 1.", dst_layers);
        dst_layers = 1;
    }

    // If the image type is equal, layer count must match. Take the minimum of both.
    if (vk_src_type == vk_dst_type) {
        if (src_layers != dst_layers) {
            LOG_WARNING(Render_Vulkan,
                        "Coercing copy source layers %u and destination layers %u to minimum.",
                        src_layers, dst_layers);
            src_layers = dst_layers = Common::Min(src_layers, dst_layers);
        }
    } else {
        // For 2D <-> 3D copies, 2D layer count must equal 3D depth.
        if (vk_src_type == VK_IMAGE_TYPE_2D && vk_dst_type == VK_IMAGE_TYPE_3D &&
            src_layers != depth) {
            LOG_WARNING(Render_Vulkan,
                        "Coercing copy 2D source layers %u to 3D destination depth %u", src_layers,
                        depth);
            src_layers = depth;
        }
        if (vk_src_type == VK_IMAGE_TYPE_3D && vk_dst_type == VK_IMAGE_TYPE_2D &&
            dst_layers != depth) {
            LOG_WARNING(Render_Vulkan,
                        "Coercing copy 2D destination layers %u to 3D source depth %u", dst_layers,
                        depth);
            dst_layers = depth;
        }
    }

    *out_src_layers = src_layers;
    *out_dst_layers = dst_layers;
}

static u32 BufferImageCopySize(const VkBufferImageCopy& copy, const VkFormat pixel_format) {
    const u32 row_length = copy.bufferRowLength ? copy.bufferRowLength : copy.imageExtent.width;
    const u32 height = copy.bufferImageHeight ? copy.bufferImageHeight : copy.imageExtent.height;

    unsigned block[3];
    vk_format_block_extent(pixel_format, &block[0], &block[1], &block[2]);
    const u32 block_size = vk_format_block_size(pixel_format);
    const u32 row_pitch = (row_length / block[0]) * block_size;
    const u32 slice_pitch = (height / block[1]) * row_pitch;

    const u32 width_in_blocks = (copy.imageExtent.width + block[0] - 1) / block[0];
    const u32 height_in_blocks = (copy.imageExtent.height + block[1] - 1) / block[1];
    const u32 num_slices = copy.imageExtent.depth * copy.imageSubresource.layerCount;

    return (num_slices - 1) * slice_pitch + (height_in_blocks - 1) * row_pitch +
           width_in_blocks * block_size;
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
        const u32 copy_size = BufferImageCopySize(
            reinterpret_cast<const VkBufferImageCopy&>(copies[i]), dst->info.pixel_format);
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
        const u32 copy_size = BufferImageCopySize(
            reinterpret_cast<const VkBufferImageCopy&>(copies[i]), dst->info.pixel_format);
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
        const u32 copy_size = BufferImageCopySize(
            reinterpret_cast<const VkBufferImageCopy&>(copies[i]), src->info.pixel_format);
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
        const u32 copy_size = BufferImageCopySize(
            reinterpret_cast<const VkBufferImageCopy&>(copies[i]), src->info.pixel_format);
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
    const VideoCore::Extent3D src_size = src->HostSize();
    const VideoCore::Extent3D dst_size = dst->HostSize();
    const u32 layers =
        Common::Min<u32>(src->info.resources.layers, dst->info.resources.layers - dst_layer);
    const u32 levels =
        Common::Min<u32>(src->info.resources.levels, dst->info.resources.levels - dst_mip);
    Common::SmallVector<VkImageBlit, 8> regions;
    for (u32 mip = 0; mip < levels; ++mip) {
        VkImageBlit region{
            .srcSubresource{src_aspect, mip, 0, layers},
            .dstSubresource{dst_aspect, dst_mip + mip, dst_layer, layers},
        };
        region.srcOffsets[1] =
            VkOffset3D{static_cast<s32>(Common::Max(src_size.width >> mip, 1u)),
                       static_cast<s32>(Common::Max(src_size.height >> mip, 1u)), 1};
        region.dstOffsets[1] =
            VkOffset3D{static_cast<s32>(Common::Max(dst_size.width >> (dst_mip + mip), 1u)),
                       static_cast<s32>(Common::Max(dst_size.height >> (dst_mip + mip), 1u)), 1};
        regions.push_back(region);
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
                   dst->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   static_cast<u32>(regions.size()), regions.data(),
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
    const u32 num_mips = Common::Min(src->info.resources.levels, dst->info.resources.levels);

    // Format mismatch warning (safe but useful)
    if (src->info.pixel_format != dst->info.pixel_format) {
        LOG_DEBUG(Render_Vulkan,
                  "Copy between different formats: src=%d, dst=%d. "
                  "Result may be undefined.",
                  static_cast<int>(src->info.pixel_format),
                  static_cast<int>(dst->info.pixel_format));
    }

    const u32 base_width = src->HostSize().width;
    const u32 base_height = src->HostSize().height;
    const u32 base_depth = dst->info.Type() == AmdGpu::ImageType::Color3D ? dst->info.size.depth
                                                                          : src->info.size.depth;

    // Match sample count before copying
    SetBackingSamples(dst, dst->info.num_samples, false);
    SetBackingSamples(src, src->info.num_samples);

    Common::SmallVector<VkImageCopy, 8> regions;

    const VkImageAspectFlags src_aspect = src->aspect_mask & ~VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkImageAspectFlags dst_aspect = dst->aspect_mask & ~VK_IMAGE_ASPECT_STENCIL_BIT;

    const bool src_is_2d = ConvertImageType(src->info.Type()) == VK_IMAGE_TYPE_2D;
    const bool src_is_3d = ConvertImageType(src->info.Type()) == VK_IMAGE_TYPE_3D;

    const bool dst_is_2d = ConvertImageType(dst->info.Type()) == VK_IMAGE_TYPE_2D;
    const bool dst_is_3d = ConvertImageType(dst->info.Type()) == VK_IMAGE_TYPE_3D;

    const bool is_2d_to_3d = src_is_2d && dst_is_3d;
    const bool is_3d_to_2d = src_is_3d && dst_is_2d;
    const bool is_same_type = !is_2d_to_3d && !is_3d_to_2d;

    for (u32 mip = 0; mip < num_mips; ++mip) {
        const u32 mip_w = Common::Max(base_width >> mip, 1u);
        const u32 mip_h = Common::Max(base_height >> mip, 1u);
        const u32 mip_d = Common::Max(base_depth >> mip, 1u);

        u32 src_layers;
        u32 dst_layers;
        SanitizeCopyLayers(src->info, dst->info, mip_d, &src_layers, &dst_layers);

        VkImageCopy region{};
        region.srcSubresource.aspectMask = src_aspect;
        region.srcSubresource.mipLevel = mip;
        region.srcSubresource.baseArrayLayer = 0;
        region.dstSubresource.aspectMask = dst_aspect;
        region.dstSubresource.mipLevel = mip;
        region.dstSubresource.baseArrayLayer = 0;

        if (is_same_type) {
            // 2D->2D OR 3D->3D
            if (src_is_3d) {
                // 3D images must use layerCount=1
                region.srcSubresource.layerCount = 1;
                region.dstSubresource.layerCount = 1;
                region.extent = VkExtent3D{mip_w, mip_h, mip_d};
            } else {
                // Array images
                const u32 copy_layers = Common::Min(src_layers, dst_layers);
                region.srcSubresource.layerCount = copy_layers;
                region.dstSubresource.layerCount = copy_layers;
                region.extent = VkExtent3D{mip_w, mip_h, 1};
            }
        } else if (is_2d_to_3d) {
            // 2D array -> 3D volume
            region.srcSubresource.layerCount = src_layers;
            region.dstSubresource.layerCount = 1;
            region.extent = VkExtent3D{mip_w, mip_h, src_layers};
        } else if (is_3d_to_2d) {
            // 3D volume -> 2D array
            region.srcSubresource.layerCount = 1;
            region.dstSubresource.layerCount = dst_layers;
            region.extent = VkExtent3D{mip_w, mip_h, dst_layers};
        }

        regions.push_back(region);
    }

    scheduler.EndRendering();

    bool needs_flush = Transit(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    needs_flush |= Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (needs_flush) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "image copy: from image at, to image at, from w|h, to w|h",
                  src->info.guest_address, dst->info.guest_address,
                  u64(src->info.size.width) | u64(src->info.size.height) << 16 |
                      u64(src->info.size.depth) << 32,
                  u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                      u64(dst->info.size.depth) << 32);
    vkCmdCopyImage(cmdbuf, src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->GetImage(),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<u32>(regions.size()),
                   regions.data());

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst,
                                  const VideoCore::Buffer* buffer, u64 offset) {
    const u32 num_mips = Common::Min(src->info.resources.levels, dst->info.resources.levels);
    const u32 num_layers = Common::Min(src->info.resources.layers, dst->info.resources.layers);

    SetBackingSamples(dst, dst->info.num_samples, false);
    SetBackingSamples(src, src->info.num_samples);

    VkBufferImageCopy buffer_copy = {
        .bufferOffset = offset,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource{
            .aspectMask = src->aspect_mask & ~VK_IMAGE_ASPECT_STENCIL_BIT,
            .mipLevel = 0u,
            .baseArrayLayer = 0,
            .layerCount = num_layers,
        },
        .imageOffset = {0, 0, 0},
        .imageExtent = {src->HostSize().width, src->HostSize().height, src->HostSize().depth},
    };
    u64 copy_size = BufferImageCopySize(buffer_copy, src->info.pixel_format);
    Common::SmallVector<VkBufferImageCopy, 8> buffer_copies;
    buffer_copies.push_back(buffer_copy);
    for (u32 mip = 1; mip < num_mips; ++mip) {
        VkBufferImageCopy mip_copy = buffer_copy;
        mip_copy.bufferOffset = Common::AlignUp(offset + copy_size, 16);
        mip_copy.imageSubresource.mipLevel = mip;
        mip_copy.imageExtent = VkExtent3D{Common::Max(src->HostSize().width >> mip, 1u),
                                          Common::Max(src->HostSize().height >> mip, 1u),
                                          Common::Max(src->HostSize().depth >> mip, 1u)};
        copy_size =
            mip_copy.bufferOffset - offset + BufferImageCopySize(mip_copy, src->info.pixel_format);
        buffer_copies.push_back(mip_copy);
    }

    scheduler.EndRendering();

    bool needs_flush = Transit(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    needs_flush |= Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT);
    needs_flush |= IsBufferAccessed(buffer, offset, copy_size);
    if (needs_flush) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "image copy through buffer: from image at, to image at, from w|h, to w|h",
                  src->info.guest_address, dst->info.guest_address,
                  u64(src->info.size.width) | u64(src->info.size.height) << 16 |
                      u64(src->info.size.depth) << 32,
                  u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                      u64(dst->info.size.depth) << 32);
    vkCmdCopyImageToBuffer(cmdbuf, src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           buffer->Handle(), static_cast<u32>(buffer_copies.size()),
                           buffer_copies.data());

    const VkMemoryBarrier2 post_copy_barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
    };
    const VkDependencyInfo post_copy_dep{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
        .memoryBarrierCount = 1u,
        .pMemoryBarriers = &post_copy_barrier,
    };
    vkCmdPipelineBarrier2(cmdbuf, &post_copy_dep);

    for (size_t i = 0; i < buffer_copies.size(); ++i) {
        buffer_copies[i].imageSubresource.aspectMask =
            dst->aspect_mask & ~VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    vkCmdCopyBufferToImage(cmdbuf, buffer->Handle(), dst->GetImage(),
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           static_cast<u32>(buffer_copies.size()), buffer_copies.data());

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice) {
    if (src->IsScaled() || dst->IsScaled()) {
        BlitScaled(src, dst, mip, slice);
        return;
    }
    const u32 dst_dim = dst->info.props.is_block ? 2 : 0;
    const u32 mip_block_w = Common::Max(dst->info.size.width >> (mip + dst_dim), 1u);
    const u32 mip_block_h = Common::Max(dst->info.size.height >> (mip + dst_dim), 1u);
    const u32 mip_block_p = Common::Max<u32>(dst->info.mips_layout[mip].pitch >> dst_dim, 1u);

    const u32 src_dim = src->info.props.is_block ? 2 : 0;
    ASSERT(mip_block_w == (src->info.size.width >> src_dim));
    ASSERT(mip_block_h == (src->info.size.height >> src_dim));
    ASSERT(mip_block_p == (src->info.pitch >> src_dim));

    u32 src_layers;
    u32 dst_layers;
    SanitizeCopyLayers(src->info, dst->info, src->info.size.depth, &src_layers, &dst_layers);

    const VkImageCopy image_copy{
        .srcSubresource{
            .aspectMask = src->aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = src_layers,
        },
        .dstSubresource{
            .aspectMask = src->aspect_mask,
            .mipLevel = mip,
            .baseArrayLayer = slice,
            .layerCount = dst_layers,
        },
        .extent = {src->info.size.width, src->info.size.height, src->info.size.depth},
    };

    SetBackingSamples(dst, dst->info.num_samples);
    SetBackingSamples(src, src->info.num_samples);

    scheduler.EndRendering();

    bool needs_flush = Transit(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    needs_flush |= Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (needs_flush) {
        FlushBarriers();
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "mip copy: from image at, to image at, from w|h, to w|h",
                  src->info.guest_address, dst->info.guest_address,
                  u64(src->info.size.width) | u64(src->info.size.height) << 16 |
                      u64(src->info.size.depth) << 32,
                  u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                      u64(dst->info.size.depth) << 32);
    vkCmdCopyImage(cmdbuf, src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->GetImage(),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &image_copy);

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst) {
    if (src->HostSize() != dst->HostSize()) {
        BlitScaled(src, dst);
        return;
    }
    if (src->info.num_samples == 1 && dst->info.num_samples == 1) {
        if ((instance.IsMaintenance8Supported() ||
             src->info.props.is_depth == dst->info.props.is_depth) &&
            src->aspect_mask == dst->aspect_mask) {
            CopyImage(src, dst);
        } else {
            // Perform depth from/to color copy using the intermediate copy buffer.
            static constexpr size_t COPY_BUFFER_SIZE = 128_MB;
            const StagingBufferRef copy_ref =
                staging_pool.Request(COPY_BUFFER_SIZE, VideoCore::MemoryType::DeviceLocal);
            CopyImageWithBuffer(src, dst, copy_ref.buffer, copy_ref.offset);
        }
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
    scheduler.EndRendering();

    bool needs_flush = Transit(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    needs_flush |= Transit(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                           VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (needs_flush) {
        FlushBarriers();
    }

    const VkImageAspectFlags aspect_mask = src->aspect_mask & dst->aspect_mask;

    const VkImageCopy region = {
        .srcSubresource{
            .aspectMask = aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = sub_range.base.layer,
            .layerCount = sub_range.extent.layers,
        },
        .srcOffset = {0, 0, 0},
        .dstSubresource{
            .aspectMask = aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = sub_range.base.layer,
            .layerCount = sub_range.extent.layers,
        },
        .dstOffset = {0, 0, 0},
        .extent = {dst->HostSize().width, dst->HostSize().height, 1},
    };

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "depth copy: from image at, to image at, from w|h, to w|h",
                  src->info.guest_address, dst->info.guest_address,
                  u64(src->info.size.width) | u64(src->info.size.height) << 16 |
                      u64(src->info.size.depth) << 32,
                  u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                      u64(dst->info.size.depth) << 32);
    vkCmdCopyImage(cmdbuf, src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->GetImage(),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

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
    u32 src_layers;
    u32 dst_layers;
    SanitizeCopyLayers(src->info, dst->info, 1, &src_layers, &dst_layers);
    if (!needs_resolve) {
        const VkImageCopy region = {
            .srcSubresource{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .mipLevel = 0,
                .baseArrayLayer = src_range.base.layer,
                .layerCount = src_layers,
            },
            .srcOffset = {0, 0, 0},
            .dstSubresource{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .mipLevel = 0,
                .baseArrayLayer = dst_range.base.layer,
                .layerCount = dst_layers,
            },
            .dstOffset = {0, 0, 0},
            .extent = {src->HostSize().width, src->HostSize().height, 1},
        };
        instance.Mark(cmdbuf, "resolve by copy: from image at, to image at, from w|h, to w|h",
                      src->info.guest_address, dst->info.guest_address,
                      u64(src->info.size.width) | u64(src->info.size.height) << 16 |
                          u64(src->info.size.depth) << 32,
                      u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                          u64(dst->info.size.depth) << 32);
        vkCmdCopyImage(cmdbuf, src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    } else {
        const VkImageResolve region = {
            .srcSubresource{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .mipLevel = 0,
                .baseArrayLayer = src_range.base.layer,
                .layerCount = src_layers,
            },
            .srcOffset = {0, 0, 0},
            .dstSubresource{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .mipLevel = 0,
                .baseArrayLayer = dst_range.base.layer,
                .layerCount = dst_layers,
            },
            .dstOffset = {0, 0, 0},
            .extent = {src->HostSize().width, src->HostSize().height, 1},
        };
        instance.Mark(cmdbuf, "resolve: from image at, to image at, from w|h, to w|h",
                      src->info.guest_address, dst->info.guest_address,
                      u64(src->info.size.width) | u64(src->info.size.height) << 16 |
                          u64(src->info.size.depth) << 32,
                      u64(dst->info.size.width) | u64(dst->info.size.height) << 16 |
                          u64(dst->info.size.depth) << 32);
        vkCmdResolveImage(cmdbuf, src->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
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

bool Runtime::IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                               bool check_read_access) {
    MakeCurrent(handle);
    bool has_access = resource->write_ranges.Overlaps(offset, offset + size);
    if (check_read_access && !has_access) {
        has_access |= resource->read_ranges.Overlaps(offset, offset + size);
    }
    return has_access;
}

void Runtime::AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                           VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access) {
    MakeCurrent(handle);
    MarkUsed(handle, offset, size);

    const Interval range = {
        .start = offset,
        .end = offset + size,
    };

    constexpr static VkAccessFlags2 READ_MASK =
        VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
        VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT |
        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
        VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_MEMORY_READ_BIT;

    constexpr static VkAccessFlags2 WRITE_MASK =
        VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT |
        VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT;

    if (src_access & WRITE_MASK) {
        resource->write_ranges.Add(range);
    }
    if (src_access & READ_MASK) {
        resource->read_ranges.Add(range);
    }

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
    for (size_t i = 0; i < resources.size(); ++i) {
        resources[i].read_ranges.Clear();
        resources[i].write_ranges.Clear();
    }
    resources.clear();
    resource = nullptr;
}

void Runtime::MakeCurrent(const VideoCore::Buffer* handle) {
    if (resource && resource->handle == handle) {
        return;
    }
    for (size_t i = 0; i < resources.size(); ++i) {
        if (resources[i].handle == handle) {
            resource = &resources[i];
            return;
        }
    }
    resource = &resources.emplace_back();
    resource->handle = handle;
}

} // namespace Vulkan
