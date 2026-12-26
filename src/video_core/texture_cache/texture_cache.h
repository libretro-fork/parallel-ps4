// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/small_vector.h"

#include <retro_atomic.h>
#include "common/lru_cache.h"
#include "common/multi_level_page_table.h"
#include "common/slot_vector.h"
#include "common/u64_map.h"
#include "shader_recompiler/resource.h"
#include "video_core/renderer_vulkan/vk_helpers.h"
#include "video_core/texture_cache/evictions.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/info_memo.h"
#include "video_core/texture_cache/sampler.h"

namespace AmdGpu {
struct Liverpool;
}

namespace Vulkan {
class Runtime;
struct StagingBufferRef;
}

namespace VideoCore {

// The libretro core's Resolution, as a width: when it is below the game's frame size (that
// of its video out buffers), the render targets of that size are made that much smaller on
// the GPU. 0 for the game's own, as elsewhere. While the frontend's temporal upscaler takes
// the frames it is the width that is fed, and changes as the game runs: the targets made at
// another scale are made again at it once a frame (TextureCache::RescaleTargets).
inline retro_atomic_int_t render_width{0};

class Buffer;
class BufferCache;
class PageManager;

class TextureCache {
    static constexpr s64 DEFAULT_PRESSURE_GC_MEMORY = 1_GB + 512_MB;
    static constexpr s64 DEFAULT_CRITICAL_GC_MEMORY = 3_GB;
    static constexpr s64 TARGET_GC_THRESHOLD = 8_GB;

    struct BucketEntry {
        u32 key;
        u32 size;
        ImageId id;

        bool Overlaps(VAddr addr, size_t size) const noexcept {
            const VAddr base = Address();
            return base < (addr + size) && addr < (base + this->size);
        }

        VAddr Address() const noexcept {
            return VAddr(key) << 8;
        }
    };

    struct alignas(64) Bucket {
        Common::SmallVector<BucketEntry, 4, u32> entries;
    };
    static_assert(sizeof(Bucket) == 64);

    struct Traits {
        using Entry = Bucket;
        static constexpr size_t ADDRESS_SPACE_BITS = 40;
        static constexpr size_t L1_BITS = 10;
        static constexpr size_t PAGE_BITS = 18;
        static constexpr bool NULL_CHECK = true;
    };
    using PageTable = Common::MultiLevelPageTable<Traits>;

public:
    enum class BindingType : u32 {
        Texture,
        Storage,
        RenderTarget,
        DepthTarget,
        VideoOut,
    };

    enum class DownloadMemoryFlags : u32 {
        None = 0,
        Sync = 1 << 0,
        Priority = 1 << 1,
        DiscardBufferCache = 1 << 2,
    };

    struct ImageDesc {
        ImageInfo info;
        ImageViewInfo view_info;
        BindingType type{BindingType::Texture};

        ImageDesc() = default;
        ImageDesc(const AmdGpu::Image& image, const Shader::ImageResource& desc)
            : info{image, desc}, view_info{image, desc},
              type{desc.is_written ? BindingType::Storage : BindingType::Texture} {}
        ImageDesc(const AmdGpu::ColorBuffer& buffer, AmdGpu::CbDbExtent hint)
            : info{buffer, hint}, view_info{buffer}, type{BindingType::RenderTarget} {}
        ImageDesc(const AmdGpu::DepthBuffer& buffer, AmdGpu::DepthView view,
                  AmdGpu::DepthControl ctl, VAddr htile_address, AmdGpu::CbDbExtent hint,
                  bool write_buffer = false)
            : info{buffer, view.NumSlices(), htile_address, hint, write_buffer},
              view_info{buffer, view, ctl}, type{BindingType::DepthTarget} {}
        ImageDesc(const BufferAttributeGroup& group, VAddr cpu_address)
            : info{group, cpu_address}, type{BindingType::VideoOut} {}
    };
    static_assert(__is_trivially_destructible(ImageDesc));

    /// The same of a texture a draw reads: what the image is, is lent by info_memo_infos until
    /// the next BeginTextureDescs
    struct TextureDesc {
        const ImageInfo* info;
        ImageViewInfo view_info;
        BindingType type;
    };

    static_assert(u32(BindingType::Texture) == IMAGE_SHAPE_USE_TEXTURE &&
                  u32(BindingType::Storage) == IMAGE_SHAPE_USE_STORAGE &&
                  u32(BindingType::RenderTarget) == IMAGE_SHAPE_USE_COLOUR &&
                  u32(BindingType::DepthTarget) == IMAGE_SHAPE_USE_DEPTH &&
                  u32(BindingType::VideoOut) == IMAGE_SHAPE_USE_SHOWN);

public:
    TextureCache(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                 Vulkan::Runtime& runtime, AmdGpu::Liverpool* liverpool, BufferCache& buffer_cache,
                 PageManager& page_manager);
    ~TextureCache();

    /// Copies @in_image into @out_buffer at @out_offset, tiled as the guest has it. The
    /// offsets of @buffer_copies are moved by where the copy lands.
    void TileImage(Image& in_image, VkBufferImageCopy* buffer_copies, u32 num_copies,
                   const VideoCore::Buffer* out_buffer, u64 out_offset);

    /// Invalidates any image in the logical page range.
    void InvalidateMemory(VAddr addr, size_t size);

    /// Marks an image as dirty if it exists at the provided address.
    void InvalidateMemoryFromGPU(VAddr address, size_t max_size);

    /// Marks all images as maybe GPU dirty within the provided range.
    void MarkAsMaybeGpuDirty(VAddr addr, size_t size);

    /// Evicts any images that overlap the unmapped range.
    void UnmapMemory(VAddr cpu_addr, size_t size);

    /// Schedules a copy of pending images for download back to CPU memory.
    void ProcessDownloadImages();

    /// A diagnostic, for a frame being written out (frame_notes.h): the image's pixels as
    /// the GPU has them now, thinned, into a file of their own. Waits for the GPU.
    bool DumpImagePixels(ImageId image_id, u32 seq);

    /// Retrieves the image handle of the image with the provided attributes.
    [[nodiscard]] ImageId FindImage(const ImageInfo& info, ImageViewInfo& view_info,
                                    BindingType type, bool exact_fmt = false);
    [[nodiscard]] ImageId FindImage(ImageDesc& desc, bool exact_fmt = false) {
        return FindImage(desc.info, desc.view_info, desc.type, exact_fmt);
    }

    /// Retrieves image whose address matches provided
    [[nodiscard]] ImageId FindImageFromRange(VAddr address, size_t size, bool ensure_valid = true);

    /// Retrieves an image view with the properties of the specified image id.
    [[nodiscard]] ImageView& FindTexture(ImageId image_id, const ImageViewInfo& view_info,
                                         BindingType type);

    /// Retrieves the render target with specified properties
    [[nodiscard]] ImageView& FindRenderTarget(ImageId image_id, const ImageDesc& desc);

    /// A frame of the game's is done
    void NextDrawFrame() {
        ++draw_frame;
    }

    /// Whether the game drew, the frame before, into the image it has at @address: a draw
    /// into it may then be left out while its pipeline is made (common/target_frames.h).
    /// Notes this frame's draw too, which a draw left out never gets to do at its binding.
    /// Asked only for a draw whose pipeline is not made.
    [[nodiscard]] bool DrawnLastFrame(VAddr address);

    /// Retrieves the depth target with specified properties
    [[nodiscard]] ImageView& FindDepthTarget(ImageId image_id, const ImageDesc& desc);

    /// Links the stencil plane of a depth surface to its depth image.
    void AssociateStencil(ImageId depth_id, const ImageInfo& depth_info);

    /// The descriptions lent before are given back: those of another stage's textures follow
    void BeginTextureDescs() {
        info_memo_begin(&info_memo);
    }

    /// The description of a texture bound by @sharp as @res, as ImageDesc(sharp, res): its
    /// image's (ImageInfo) is the one worked out before for the same T#, when there is one
    /// (info_memo), and is lent, not copied. One thread: the GPU's.
    void MakeTextureDesc(TextureDesc& desc, const AmdGpu::Image& sharp,
                         const Shader::ImageResource& res);

    /// Changes whenever an image is registered or unregistered: the images found for a
    /// question stay the answer, and stay there, while it is the same
    /// The size of the game's video out buffers (its picture), nought until it has shown one
    Extent3D FrameExtent() const {
        return frame_extent;
    }
    u64 ImageGeneration() const {
        return image_generation;
    }

    /// Updates image contents if it was modified by CPU.
    void UpdateImage(ImageId image_id) {
        Image& image = slot_images[image_id];
        TouchImage(image);
        TrackImage(image_id);
        RefreshImage(image);
    }

    /// The image an overlap resolves to, and the mip and slice of it the requested image is
    /// (-1 when it is the whole image)
    struct OverlapResult {
        ImageId image_id;
        int view_mip;
        int view_slice;
    };

    /// Resolves overlap between existing cache image and pending merged image
    [[nodiscard]] OverlapResult ResolveOverlap(const ImageInfo& info, BindingType binding,
                                               ImageId cache_img_id, ImageId merged_image_id);

    /// Makes an image again as what is asked for, where one of the two is depth, with what it had
    [[nodiscard]] ImageId RemakeDepth(const ImageInfo& requested_info, ImageId cache_img_id);

    /// Creates a new image with provided image info and copies subresources from image_id
    [[nodiscard]] ImageId ExpandImage(const ImageInfo& info, ImageId image_id);

    /// FindImage, but for the frame's size
    [[nodiscard]] ImageId FindImageAsItIs(const ImageInfo& info, ImageViewInfo& view_info,
                                          BindingType type, bool exact_fmt);

    /// Whether an image of the game's is one its frame is drawn in, and that is drawn smaller
    bool IsMadeSmaller(const ImageInfo& info) const;

    /// Makes the image again, scale_num / scale_den of the game's size, with what it held
    ImageId ScaleImage(ImageId image_id, u32 scale_num, u32 scale_den);

    /// What an image just made holds: nothing
    void ClearNewImage(Image& image);

    /// Reuploads image contents.
    void RefreshImage(Image& image);

    /// Retrieves the sampler that matches the provided S# descriptor, @more_bias added to its
    /// own bias.
    [[nodiscard]] VkSampler GetSampler(const AmdGpu::Sampler& sampler,
                                       AmdGpu::BorderColorBuffer border_color_base, bool is_depth,
                                       float more_bias);

    /// Retrieves the image with the specified id.
    [[nodiscard]] Image& GetImage(ImageId id) {
        Image& image = slot_images[id];
        TouchImage(image);
        return image;
    }

    /// Retrieves the image view with the specified id.
    [[nodiscard]] ImageView& GetImageView(ImageId id) {
        return slot_image_views[id];
    }

    /// Get the associated depth stencil image if it is still valid.
    ImageId GetAssociatedDepth(Image& image) {
        if (!image.depth_id) {
            return {};
        }
        if (slot_images.IsAllocated(image.depth_id)) {
            Image& depth_image = slot_images[image.depth_id];
            if (depth_image.image_uid == image.depth_uid &&
                depth_image.flags & ImageFlagBits::Registered) {
                return image.depth_id;
            }
        }
        // The linked depth image is no longer valid, disassociate it.
        image.DisassociateDepth();
        return {};
    }

    enum class MetaType {
        CMask,
        FMask,
        HTile,
    };

    struct MetaDataInfo {
        MetaType type;
        ImageId owner_id{};
        u64 owner_uid{};
        u32 num_samples = 1;
        s32 clear_mask = -1;
    };

    /// Whether the specified address belongs to a live image's metadata; *@out gets it then.
    bool GetMetaInfo(VAddr address, MetaDataInfo* out) const {
        const MetaDataInfo* found = FindMeta(address);
        if (!found) {
            return false;
        }
        const MetaDataInfo& meta = *found;
        if (!meta.owner_id || !slot_images.IsAllocated(meta.owner_id)) {
            return false;
        }
        const Image& owner = slot_images[meta.owner_id];
        if (owner.image_uid != meta.owner_uid || False(owner.flags & ImageFlagBits::Registered)) {
            return false;
        }
        *out = meta;
        return true;
    }

    /// Whether the specified address is a metadata surface.
    bool IsMeta(VAddr address) const {
        return FindMeta(address) != nullptr;
    }

    /// Returns true if a slice of the specified metadata surface has been cleared.
    bool IsMetaCleared(VAddr address, u32 slice) const {
        if (const MetaDataInfo* meta = FindMeta(address)) {
            return meta->clear_mask & (1u << slice);
        }
        return false;
    }

    /// Clears all slices of the specified metadata surface.
    bool ClearMeta(VAddr address) {
        if (MetaDataInfo* meta = FindMeta(address)) {
            meta->clear_mask = u32(-1);
            return true;
        }
        return false;
    }

    /// Updates the state of a slice of the specified metadata surface.
    bool TouchMeta(VAddr address, u32 slice, bool is_clear) {
        if (MetaDataInfo* meta = FindMeta(address)) {
            if (is_clear) {
                meta->clear_mask |= 1u << slice;
            } else {
                meta->clear_mask &= ~(1u << slice);
            }
            return true;
        }
        return false;
    }

    /// Runs the garbage collector.
    void RunGarbageCollector();
    /// At the end of each frame. When render_width is other than it was, for a frame now, the
    /// targets made at another scale are made again at this one, with what they held.
    void RescaleTargets();
    /// Whether the game's frame is drawn at a smaller size than it takes it to be. Shaders
    /// that count in its pixels have to know (spirv_scale.h).
    bool DrawsSmaller() const {
        return render_width_applied != 0 && render_width_applied < frame_extent.width;
    }
    /// Or will be from the next frame on
    bool WillDrawSmaller() const {
        return DrawsSmaller() ||
               (render_width_announced != 0 && render_width_announced < frame_extent.width);
    }
    /// The size of what is made smaller for the game's
    float RenderScale() const {
        return DrawsSmaller() ? static_cast<float>(render_width_applied) /
                                    static_cast<float>(frame_extent.width)
                              : 1.0f;
    }
    /// The depth buffer of @width by @height that the game has at @address, the one used
    /// last if there are more; null when there is none that holds anything
    Image* DepthBufferAt(VAddr address, u32 width, u32 height);

    template <typename Func>
    void ForEachImageInRegion(VAddr cpu_addr, size_t size, Func&& func) {
        using FuncReturn = decltype(func(ImageId{}, *static_cast<Image*>(nullptr)));
        static constexpr bool BOOL_BREAK = Common::IsSame<FuncReturn, bool>;
        const u64 first_page = cpu_addr >> Traits::PAGE_BITS;
        ForEachPage(cpu_addr, size, [this, first_page, cpu_addr, size, func](u64 page) {
            const Bucket* it = page_table.find(page);
            if (it == nullptr) {
                if constexpr (BOOL_BREAK) {
                    return false;
                } else {
                    return;
                }
            }
            for (const BucketEntry& entry : it->entries) {
                const u64 base_page = entry.Address() >> Traits::PAGE_BITS;
                if (page != (first_page > base_page ? first_page : base_page)) {
                    continue;
                }
                if (!entry.Overlaps(cpu_addr, size)) {
                    continue;
                }
                Image& image = slot_images[entry.id];
                if constexpr (BOOL_BREAK) {
                    if (func(entry.id, image)) {
                        return true;
                    }
                } else {
                    func(entry.id, image);
                }
            }
            if constexpr (BOOL_BREAK) {
                return false;
            }
        });
    }

    template <typename Func>
    void ForEachImageWithAddress(VAddr cpu_addr, Func&& func) {
        const Bucket* it = page_table.find(cpu_addr >> Traits::PAGE_BITS);
        if (it == nullptr) {
            return;
        }
        const u32 key = u32(cpu_addr >> 8);
        for (const BucketEntry& entry : it->entries) {
            if (entry.key == key) {
                func(entry.id, slot_images[entry.id]);
            }
        }
    }

private:
    /// The buffer holding the image at @in_offset of @in_buffer untiled, with the offset at
    /// which it is in *@out_offset: @in_buffer itself for an image that is not tiled.
    /// When @early, ahead of the submission's commands (Runtime::EarlyCommandBuffer).
    const Buffer* DetileImage(const VideoCore::Buffer* in_buffer, u64 in_offset,
                              const ImageInfo& info, u64* out_offset, bool early);

    /// Detiles the image at @in_offset of @in_buffer straight into @image, each mip written by
    /// a compute shader with no linear copy in between. False, with nothing done, for an image
    /// that cannot be written so (block compressed, depth, multisampled, 96-bit, or without a
    /// storage view of its pixel width): DetileImage and an upload are for that.
    /// @early as for DetileImage.
    bool DetileIntoImage(const VideoCore::Buffer* in_buffer, u64 in_offset, Image& image,
                         bool early);

    /// What the shaders that tile have to know of an image, where they read it from
    vk_helpers_bytes_t WriteTiles(const ImageInfo& info, u32 num_mips);

    /// @way: one of vk_helpers.h's for tiling
    VkPipeline TilingPipeline(const ImageInfo& info, u32 way);

    /// Iterate over all page indices in a range
    template <typename Func>
    static void ForEachPage(PAddr addr, size_t size, Func&& func) {
        static constexpr bool RETURNS_BOOL = Common::IsSame<decltype(func(u64{})), bool>;
        const u64 page_end = (addr + size - 1) >> Traits::PAGE_BITS;
        for (u64 page = addr >> Traits::PAGE_BITS; page <= page_end; ++page) {
            if constexpr (RETURNS_BOOL) {
                if (func(page)) {
                    break;
                }
            } else {
                func(page);
            }
        }
    }

    /// Copies image memory back to CPU.
    void DownloadImageMemory(ImageId image_id,
                             DownloadMemoryFlags flags = DownloadMemoryFlags::None);

    /// Register image in the page table
    void RegisterImage(ImageId image);

    /// Unregister image from the page table
    void UnregisterImage(ImageId image);

    /// Track CPU reads and writes for image
    void TrackImage(ImageId image_id);

    /// Stop tracking CPU reads and writes for image
    void UntrackImage(ImageId image_id);
    void UntrackImageHead(ImageId image_id);
    void UntrackImageTail(ImageId image_id);

    void MarkAsMaybeDirty(ImageId image_id, Image& image);

    void RegisterMeta(VAddr address, MetaDataInfo info);
    void UnregisterMeta(VAddr address, u64 owner_uid);

    /// Removes the image and any views/surface metas that reference it.
    void DeleteImage(ImageId image_id);

    /// Touch the image in the LRU cache.
    void TouchImage(Image& image);

    /// Removes image from the cache and schedules it for deletion.
    void FreeImage(ImageId image_id) {
        slot_images[image_id].combiner.Run([&] { UntrackImage(image_id); });
        UnregisterImage(image_id);
        DeleteImage(image_id);
    }

    void GarbageCollectImages();
    /// Lets go of the images whose read back has landed, and goes on with those that were
    /// compared first (evictions.h)
    void ContinueEvictions();
    /// Reads the image back into the game's memory, or with @compare the buffer over it.
    /// evictions is told once it has landed.
    void ReadBackEvicted(ImageId image_id, bool compare);
    /// The buffer over an image that has been read back is out of date, unless the GPU has
    /// written it since the read back was recorded
    void DiscardBufferUnder(VAddr image_addr, u32 copy_size);
    void GarbageCollectSamplers();

    /// The end of DownloadImageMemory's read back straight into the game's memory, once the
    /// GPU is done with it
    void EndImageWriteback(VAddr image_addr, u32 copy_size, bool discard_buffer_cache,
                           int writeback);

    /// Writes what DownloadImageMemory read back through @download into the game's memory
    void LandImageDownload(VAddr image_addr, u32 copy_size,
                           const Vulkan::StagingBufferRef& download, bool discard_buffer_cache,
                           bool is_sync, int writeback);

private:
    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    AmdGpu::Liverpool* liverpool;
    BufferCache& buffer_cache;
    PageManager& page_manager;
    PageTable page_table;
    Common::SlotVector<Image> slot_images;
    // The size of the game's video out buffers, which render_width scales targets of
    Extent3D frame_extent{};
    // render_width as RescaleTargets last saw it
    u32 render_width_applied{};
    u32 render_width_announced{};
    u32 frame_width_applied{};
    // The images FindImage found as an exact match, by what it was asked for: valid while no
    // image has been registered or unregistered since (the generation is the same), as the
    // images in a region and their order change only then.
    struct FindMemo {
        VAddr guest_address;
        u32 guest_size;
        Extent3D size;
        VkFormat pixel_format;
        u32 image_type;
        SubresourceExtent resources;
        bool exact_fmt;
        u64 generation;
        ImageId image_id;
    };
    static constexpr size_t FIND_MEMO_SIZE = 256;
    std::array<FindMemo, FIND_MEMO_SIZE> find_memo{};
    u64 image_generation{1};
    // The ImageInfo of each T# a texture was bound by lately (MakeTextureDesc): a pure
    // function of its eight words and the resource's depth flag
    info_memo_t info_memo;
    ImageInfo info_memo_infos[INFO_MEMO_SLOTS + INFO_MEMO_SPARES];
    Common::SlotVector<ImageView> slot_image_views;
    Common::SlotVector<Sampler> slot_samplers;
    u64_map_t samplers{};        // sampler hash -> SamplerId
    u64_map_t download_images{}; // set of ImageId indices
    u64 total_used_memory = 0;
    u64 trigger_gc_memory = 0;
    u64 pressure_gc_memory = 0;
    u64 critical_gc_memory = 0;
    u64 total_used_samplers = 0;
    u64 trigger_gc_samplers = 0;
    u64 pressure_gc_samplers = 0;
    u64 critical_gc_samplers = 0;
    u64 gc_tick = 0;
    /// The game's frame being drawn, from 1: counted at its flips
    u32 draw_frame = 1;
    evictions_t evictions{};
    Common::LRUCache<Image> image_lru_cache;
    Common::LRUCache<Sampler> sampler_lru_cache;
    const bool readback_linear_images;
    /// A target of at most this many texels, last drawn into more than this many frames ago
    /// or never, is read back to the game's memory whatever the option says (FindRenderTarget)
    static constexpr u64 SMALL_RESULT_TEXELS = 64;
    static constexpr u32 SMALL_RESULT_FRAMES = 60;
    // download_images changes one at a time here
    Common::Combiner download_images_combiner;
    u64_map_t surface_metas{}; // VAddr -> MetaDataInfo

    MetaDataInfo* FindMeta(VAddr address) const {
        return static_cast<MetaDataInfo*>(u64_map_find(&surface_metas, address));
    }
};
DECLARE_ENUM_FLAG_OPERATORS(TextureCache::DownloadMemoryFlags)

} // namespace VideoCore
