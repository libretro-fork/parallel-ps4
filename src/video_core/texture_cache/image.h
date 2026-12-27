// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/combiner.h"
#include "common/enum.h"
#include "common/incremental_id.h"
#include "common/lru_cache.h"
#include "common/small_vector.h"
#include "common/target_frames.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/image_ask.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_states.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/image_watch.h"

namespace Vulkan {
class Instance;
class Runtime;
} // namespace Vulkan

struct vk_heap_span;

namespace Vulkan {
class MemoryAllocator;
}

namespace VideoCore {

/// What the thread that draws knows of an image. What the CPU writes is in its image_watch_t, as
/// any thread tells of that.
enum ImageFlagBits : u32 {
    Empty = 0,
    GpuDirty = 1 << 2,    ///< Image contents have been modified from the GPU (valid data in buffer
                          ///< cache)
    GpuModified = 1 << 3, ///< Contents have been modified from the GPU
    Registered = 1 << 6,  ///< True when the image is registered
};
DECLARE_ENUM_FLAG_OPERATORS(ImageFlagBits)

struct UniqueImage {
    explicit UniqueImage() = default;
    explicit UniqueImage(VkDevice device, Vulkan::MemoryAllocator* allocator)
        : device{device}, allocator{allocator} {}
    ~UniqueImage();

    UniqueImage(const UniqueImage&) = delete;
    UniqueImage& operator=(const UniqueImage&) = delete;

    UniqueImage(UniqueImage&& other) noexcept
        : device{other.device}, allocator{other.allocator}, allocation{other.allocation},
          image{other.image}, image_ci{other.image_ci}, size_bytes{other.size_bytes} {
        other.Release();
    }
    UniqueImage& operator=(UniqueImage&& other) noexcept {
        if (this != &other) {
            // The image this one held goes first, not left behind with its memory
            Destroy();
            device = other.device;
            image = other.image;
            allocator = other.allocator;
            allocation = other.allocation;
            image_ci = other.image_ci;
            size_bytes = other.size_bytes;
            other.Release();
        }
        return *this;
    }

    /// Forgets the image without destroying it: it has been moved elsewhere
    void Release() {
        allocator = nullptr;
        allocation = nullptr;
        image = VK_NULL_HANDLE;
        size_bytes = 0;
    }

    void Create(const VkImageCreateInfo& image_ci);

    void Destroy();

    operator VkImage() const {
        return image;
    }

    operator bool() const {
        return image != VK_NULL_HANDLE;
    }

public:
    VkDevice device{};
    Vulkan::MemoryAllocator* allocator{};
    vk_heap_span* allocation{};
    VkImage image{VK_NULL_HANDLE};
    VkImageCreateInfo image_ci{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkDeviceSize size_bytes{};
};

struct Image : public Common::LRUNode<> {
    explicit Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime,
                   Common::SlotVector<ImageView>& slot_image_views, const ImageInfo& info,
                   u32 scale_num = 1, u32 scale_den = 1);
    ~Image();

    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    Image(Image&&) = delete;
    Image& operator=(Image&&) = delete;

    bool Overlaps(VAddr addr, size_t size) const noexcept {
        return info.guest_address < (addr + size) && addr < (info.guest_address + info.guest_size);
    }

    VkImage GetImage() const {
        return backing->image.image;
    }

    // The libretro core's Resolution below the game's: a render target of the game's frame
    // size is made scale_num / scale_den of it on the GPU (HostSize), while info keeps what
    // the game sees. Such an image is never uploaded from or downloaded to guest memory.
    bool IsScaled() const {
        return scale_num != scale_den;
    }

    Extent3D HostSize() const {
        Extent3D size;
        image_ask_size(&info, scale_num, scale_den, &size);
        return size;
    }

    /// Whether its memory, or a buffer over it, has something newer
    bool IsDirty() const {
        return True(flags & ImageFlagBits::GpuDirty) || image_watch_is_written(&watch);
    }

    /// It has what is newest: what is in its memory is read after this, if at all
    void MarkClean() {
        flags &= ~ImageFlagBits::GpuDirty;
        (void)image_watch_take_written(&watch, nullptr);
    }

    bool HasGpuValidData() const {
        return True(flags & ImageFlagBits::GpuModified) && !IsDirty();
    }

    bool CanBeDownloaded() {
        return HasGpuValidData() && info.num_samples == 1 && !info.props.has_stencil &&
               host_formats_compatible(static_cast<VkFormat>(info.pixel_format),
                                       static_cast<VkFormat>(backing->image.image_ci.format));
    }

    void AssociateDepth(ImageId depth_image_id, u64 depth_image_uid) {
        depth_id = depth_image_id;
        depth_uid = depth_image_uid;
    }

    void DisassociateDepth() {
        depth_id = {};
        depth_uid = {};
    }

    VkDeviceSize SizeBytes() const {
        VkDeviceSize sum = 0;
        for (size_t i = 0; i < backing_images.size(); ++i) {
            sum += backing_images[i].image.size_bytes;
        }
        return sum;
    }

    ImageView& FindView(const ImageViewInfo& view_info, bool ensure_guest_samples = true);

    using Barriers = Common::SmallVector<VkImageMemoryBarrier2, 32>;
    void GetBarriers(Barriers& out_barriers, VkImageLayout dst_layout, VkAccessFlags2 dst_mask,
                     VkPipelineStageFlags2 dst_stage,
                     const view_shape_range_t* subres_range = nullptr);

public:
    Vulkan::Runtime* runtime;
    Common::SlotVector<ImageView>* slot_image_views;
    ImageInfo info;
    u32 scale_num = 1;
    u32 scale_den = 1;
    VkImageAspectFlags aspect_mask = VK_IMAGE_ASPECT_COLOR_BIT;
    VkSampleCountFlags supported_samples = VK_SAMPLE_COUNT_1_BIT;
    ImageFlagBits flags = ImageFlagBits::GpuDirty;
    /// Whether the CPU has written its memory
    image_watch_t watch;
    ImageId depth_id{};
    /// The sample positions a depth buffer was last drawn with, when they were the game's own:
    /// side of the pixel block (0: Vulkan's positions), samples, and x, y in sixteenths
    u8 sample_locs_grid{};
    u8 sample_locs_samples{};
    u8 sample_locs[64]{};
    u64 depth_uid{};

    VkImageUsageFlags usage_flags;
    VkFormatFeatureFlags2 format_features;
    struct BackingImage {
        BackingImage() {
            image_states_init(&states);
        }
        ~BackingImage() {
            image_states_free(&states);
        }
        BackingImage(const BackingImage&) = delete;
        BackingImage& operator=(const BackingImage&) = delete;
        BackingImage(BackingImage&& other) noexcept
            : image{static_cast<UniqueImage&&>(other.image)}, states{other.states},
              image_view_infos{
                  static_cast<Common::SmallVector<ImageViewInfo, 2>&&>(other.image_view_infos)},
              image_view_ids{
                  static_cast<Common::SmallVector<ImageViewId, 2>&&>(other.image_view_ids)},
              num_samples{other.num_samples} {
            image_states_init(&other.states);
        }
        BackingImage& operator=(BackingImage&& other) noexcept {
            if (this != &other) {
                image = static_cast<UniqueImage&&>(other.image);
                image_states_free(&states);
                states = other.states;
                image_states_init(&other.states);
                image_view_infos =
                    static_cast<Common::SmallVector<ImageViewInfo, 2>&&>(other.image_view_infos);
                image_view_ids =
                    static_cast<Common::SmallVector<ImageViewId, 2>&&>(other.image_view_ids);
                num_samples = other.num_samples;
            }
            return *this;
        }

        UniqueImage image;
        image_states_t states;
        Common::SmallVector<ImageViewInfo, 2> image_view_infos;
        Common::SmallVector<ImageViewId, 2> image_view_ids;
        u32 num_samples;
    };
    Common::SmallVector<BackingImage, 2> backing_images;
    BackingImage* backing{};
    u64* memory_usage_counter{};
    u64 image_uid{};
    u64 lru_id{};
    u64 tick_accessed_last{};
    /// The submission whose commands last used it (Runtime::Transit)
    u64 tick_recorded{};
    /// The frame (TextureCache::draw_frame) it was last used in
    u32 frame_accessed_last{};
    /// The game's frames it was last drawn into (asynchronous shader compilation)
    target_frames_t drawn_frames{};
    /// The GPU has written a buffer over its memory since it was last used, and what that memory
    /// held before any of that was read back, once something was
    bool has_buffer_over{};
    u64 memory_hash{};

    struct {
        u32 texture : 1;
        u32 storage : 1;
        u32 render_target : 1;
        u32 depth_target : 1;
        u32 vo_surface : 1;
    } usage{};

    struct {
        u32 is_bound : 1;
        u32 is_target : 1;
        u32 needs_rebind : 1;
        // For image_uses_t: of all the textures of the draw together
        u32 is_viewed : 1;
        u32 is_shared : 1;
        u32 is_stored : 1;
        u32 meets_target : 1;
        u32 reads_depth : 1;
        u32 reads_stencil : 1;
        // All of it was made ready for the draw
        u32 is_ready : 1;
    } binding{};

private:
    static Common::IncrementalIdProvider<u64> global_image_uid;
};

} // namespace VideoCore
