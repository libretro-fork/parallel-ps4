// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/small_vector.h"

#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include "common/lru_cache.h"
#include "common/node_pool.h"
#include "common/slot_vector.h"
#include "common/u64_map.h"
#include "shader_recompiler/resource.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/amdgpu/targets.h"
#include "video_core/renderer_vulkan/vk_helpers.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/texture_cache/evictions.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_asked.h"
#include "video_core/texture_cache/image_budget.h"
#include "video_core/texture_cache/image_places.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/info_memo.h"
#include "video_core/texture_cache/sampler.h"
#include "video_core/texture_cache/surface_metas.h"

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
public:
    enum class BindingType : u32 {
        Texture,
        Storage,
        RenderTarget,
        DepthTarget,
        VideoOut,
    };

    struct ImageDesc {
        ImageInfo info;
        ImageViewInfo view_info;
        BindingType type{BindingType::Texture};
        /// Where FindImage found it in a larger image, which view_info counts from
        view_shape_base_t found_at{};

        ImageDesc() = default;
        ImageDesc(const gcn_tsharp_t& image, const Shader::ImageResource& desc)
            : info{image, desc}, view_info{image, desc},
              type{desc.is_written ? BindingType::Storage : BindingType::Texture} {}
        /// The colour target @cb of the register file @regs
        ImageDesc(const u32* regs, u32 cb, u32 hint)
            : info{regs + AMDGPU_REG_COLOR_BUFFERS + cb * AMDGPU_COLOUR_WORDS, hint},
              view_info{regs + AMDGPU_REG_COLOR_BUFFERS + cb * AMDGPU_COLOUR_WORDS},
              type{BindingType::RenderTarget} {}
        /// Its depth target: what is read, or with @write_buffer what is written
        struct OfDepth {
            bool write_buffer;
        };
        ImageDesc(const u32* regs, u32 hint, OfDepth depth)
            : info{regs + AMDGPU_REG_DEPTH_BUFFER,
                   // (DB_DEPTH_VIEW's last slice, and one)
                   (regs[AMDGPU_REG_DEPTH_VIEW] >> 13 & 0x7FFu) + 1u,
                   VAddr(regs[AMDGPU_REG_DEPTH_HTILE]) << 8, hint, depth.write_buffer},
              // (DB_DEPTH_CONTROL's bit 2: depth is written)
              view_info{regs + AMDGPU_REG_DEPTH_BUFFER, regs[AMDGPU_REG_DEPTH_VIEW],
                        (regs[AMDGPU_REG_DEPTH_CONTROL] >> 2 & 1u) != 0},
              type{BindingType::DepthTarget} {}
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
        view_shape_base_t found_at;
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

    /// Something is about to be read back into the game's memory there: what it held is noted for
    /// the images that need it to tell whether that is newer than they are
    void NoteMemoryBefore(VAddr addr, size_t size);

    /// Of its own to image_watch.h
    void WatchPages(VAddr address, u64 size, int by);
    /// Whether any of it is memory that went, with its images not dropped yet. Any thread.
    bool IsUnmapped(VAddr address, u64 size) const;

    /// The game's memory there is about to go: no page of it is watched from here on, and the
    /// images in it are dropped by the thread that draws (DropUnmapped). Any thread.
    void UnmapMemory(VAddr cpu_addr, size_t size);

    /// Before anything is looked for, a draw or a picture: drops the images in memory that went
    void DropUnmapped() {
        if (retro_atomic_load_acquire_ptr(&unmapped.head)) [[unlikely]] {
            DropUnmappedNow();
        }
    }

    /// Schedules a copy of pending images for download back to CPU memory.
    void ProcessDownloadImages();

    /// A diagnostic, for a frame being written out (frame_notes.h): the image's pixels as
    /// the GPU has them now, thinned, into a file of their own. Waits for the GPU.
    bool DumpImagePixels(ImageId image_id, u32 seq);

    /// Retrieves the image handle of the image with the provided attributes. Where that is part
    /// of a larger image, the view is moved to it; asked again, it is moved from where it was.
    [[nodiscard]] ImageId FindImage(ImageDesc& desc, bool exact_fmt = false) {
        return FindImage(desc.info, desc.view_info, desc.found_at, desc.type, exact_fmt);
    }
    [[nodiscard]] ImageId FindImage(TextureDesc& desc) {
        return FindImage(*desc.info, desc.view_info, desc.found_at, desc.type, false);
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
    void MakeTextureDesc(TextureDesc& desc, const gcn_tsharp_t& sharp,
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

    /// What is done about @kept_id, in the same memory as what is asked for (image_find.h).
    /// @found_id stands for that so far, if anything, and @asked is its shape then. Returns what
    /// does after this, none for nothing, and moves @found_at to where in it what is asked for is.
    [[nodiscard]] ImageId ResolveOverlap(const ImageInfo& asked, BindingType binding,
                                         ImageId kept_id, ImageId found_id,
                                         view_shape_base_t& found_at);

    /// An image of what @info says, registered and watched, with nothing in it yet
    [[nodiscard]] ImageId NewImage(const ImageInfo& info);

    /// Drops an image another one has taken the place of. A draw that has it bound looks for what
    /// it asked for again.
    void ReplaceImage(ImageId image_id);

    /// Makes an image again as what is asked for, where one of the two is depth, with what it had
    [[nodiscard]] ImageId RemakeDepth(const ImageInfo& requested_info, ImageId cache_img_id);

    /// Creates a new image with provided image info and copies subresources from image_id
    [[nodiscard]] ImageId ExpandImage(const ImageInfo& info, ImageId image_id);

    /// FindImage, but for the frame's size
    [[nodiscard]] ImageId FindImageAsItIs(const ImageInfo& info, view_shape_base_t& found_at,
                                          BindingType type, bool exact_fmt);

    /// Whether an image of the game's is one its frame is drawn in, and that is drawn smaller
    bool IsMadeSmaller(const ImageInfo& info) const;

    /// Makes the image again, scale_num / scale_den of the game's size, with what it held
    ImageId ScaleImage(ImageId image_id, u32 scale_num, u32 scale_den);

    /// What an image just made holds: nothing
    void ClearNewImage(Image& image);

    /// Reuploads image contents.
    void RefreshImage(Image& image);

    /// Retrieves the sampler that matches the provided S# descriptor (its four words),
    /// @more_bias added to its own bias.
    [[nodiscard]] VkSampler GetSampler(const u32* sampler, VAddr border_color_base, bool is_depth,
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

    /// What a live target has beside it at the address; null when there is none
    const surface_meta_t* GetMetaInfo(VAddr address) const {
        const surface_meta_t* const meta = surface_metas_find(&surface_metas, address);
        if (!meta || !slot_images.IsAllocated(ImageId{meta->owner_image})) {
            return nullptr;
        }
        const Image& owner = slot_images[ImageId{meta->owner_image}];
        return owner.image_uid == meta->owner_uid && True(owner.flags & ImageFlagBits::Registered)
                   ? meta
                   : nullptr;
    }

    /// Whether the specified address is a metadata surface.
    bool IsMeta(VAddr address) const {
        return surface_metas_find(&surface_metas, address) != nullptr;
    }

    /// Returns true if a slice of the specified metadata surface has been cleared.
    bool IsMetaCleared(VAddr address, u32 slice) const {
        return surface_metas_is_cleared(&surface_metas, address, slice);
    }

    /// All of the specified metadata surface was filled, which clears all slices or none.
    bool FillMeta(VAddr address, bool is_clear) {
        return surface_metas_fill(&surface_metas, address, is_clear);
    }

    /// Updates the state of a slice of the specified metadata surface.
    void TouchMeta(VAddr address, u32 slice, bool is_clear) {
        surface_metas_touch(&surface_metas, address, slice, is_clear);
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

    /// The images with any of the memory there. Any thread; the one that draws can make and drop
    /// images in @func.
    template <typename Func>
    void ForEachImageInRegion(VAddr cpu_addr, size_t size, Func&& func) {
        using FuncReturn = decltype(func(ImageId{}, *static_cast<Image*>(nullptr)));
        static constexpr bool BOOL_BREAK = Common::IsSame<FuncReturn, bool>;
        image_places_look_t look;
        u32 index;
        image_places_begin(&image_places, cpu_addr, size, &look);
        while (image_places_next(&look, &index)) {
            const ImageId image_id{index};
            if constexpr (BOOL_BREAK) {
                if (func(image_id, slot_images[image_id])) {
                    return;
                }
            } else {
                func(image_id, slot_images[image_id]);
            }
        }
    }

    template <typename Func>
    void ForEachImageWithAddress(VAddr cpu_addr, Func&& func) {
        ForEachImageInRegion(cpu_addr, 1, [&](ImageId image_id, Image& image) {
            if (image.info.guest_address >> 8 == cpu_addr >> 8) {
                func(image_id, image);
            }
        });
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

    [[nodiscard]] ImageId FindImage(const ImageInfo& info, ImageViewInfo& view_info,
                                    view_shape_base_t& found_at, BindingType type, bool exact_fmt);

    void DropUnmappedNow();

    /// Has what its memory holds now to compare with, if a buffer over it makes that needed
    void NoteMemory(Image& image);

    /// A read back of an image that is recorded: what is left to do when the GPU is done with it
    struct ImageLanding {
        ImageId image_id;
        /// What it was read back through; none when straight into the game's memory
        Vulkan::StagingBufferRef download;
        /// The buffer over it is out of date then
        bool discards_buffer;
        /// @download is given back, and the pages wait for it
        bool is_deferred;
        int writeback;
    };
    /// Records it. False, with nothing done, when the GPU has nothing that can be read back.
    bool RecordDownload(ImageId image_id, bool discards_buffer, bool is_deferred,
                        ImageLanding* landing);
    void Land(const ImageLanding& landing);

    /// Register image in the page table
    void RegisterImage(ImageId image);

    /// Unregister image from the page table
    void UnregisterImage(ImageId image);

    /// Track CPU reads and writes for image
    void TrackImage(ImageId image_id);

    /// The target has its @kind beside it at @address, and no longer at @kept_address
    void PutMeta(Image& image, u64& kept_address, VAddr address, ImageId image_id,
                 surface_meta_kind_t kind, bool is_cleared);

    /// Removes the image and any views/surface metas that reference it.
    void DeleteImage(ImageId image_id);

    /// Touch the image in the LRU cache.
    void TouchImage(Image& image);

    /// Removes image from the cache and schedules it for deletion.
    void FreeImage(ImageId image_id) {
        image_watch_end(&slot_images[image_id].watch, &watch_host);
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

private:
    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    AmdGpu::Liverpool* liverpool;
    BufferCache& buffer_cache;
    PageManager& page_manager;
    image_places_t image_places;
    /// What UnmapMemory leaves for the thread that draws
    struct UnmappedRange {
        mpsc_stack_node_t node; // first
        node_pool_node_t free_link;
        VAddr addr;
        size_t size;
        bool is_kept; // one of unmapped_ranges
    };
    mpsc_stack_t unmapped;
    /// Those not in use: a game unmaps memory as it plays, and nothing is allocated for it.
    /// Should all be in use at once, one more is made, and let go when it is done with.
    static constexpr u32 UnmappedRanges = 64;
    UnmappedRange unmapped_ranges[UnmappedRanges];
    node_pool_t unmapped_free;
    void GiveUnmappedRange(UnmappedRange* range);
    Common::SlotVector<Image> slot_images;
    // The size of the game's video out buffers, which render_width scales targets of
    Extent3D frame_extent{};
    // render_width as RescaleTargets last saw it
    u32 render_width_applied{};
    u32 render_width_announced{};
    u32 frame_width_applied{};
    // The images FindImage found, by what it was asked for, while image_generation is the same
    image_asked_t images_asked;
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
    /// What DeleteImage left to go once the GPU is done with it
    u64 leaving_memory = 0;
    /// What images and samplers go by when they are not used (image_budget.h)
    image_budget_t memory_budget{};
    image_budget_t image_budget{};
    image_budget_t view_budget{};
    image_budget_t sampler_budget{};
    /// The frame and the submissions since the last pass over them
    u32 collected_frame = 0;
    u32 uncollected_submits = 0;
    /// The number of the pass, about one a frame: what ages are counted in
    u64 gc_tick = 0;
    /// The game's frame being drawn, from 1: counted at its flips
    u32 draw_frame = 1;
    evictions_t evictions{};
    Common::LRUCache<Image> image_lru_cache;
    Common::LRUCache<Sampler> sampler_lru_cache;
    const bool readback_linear_images;
    const image_watch_host_t watch_host;
    /// A target of at most this many texels, last drawn into more than this many frames ago
    /// or never, is read back to the game's memory whatever the option says (FindRenderTarget)
    static constexpr u64 SMALL_RESULT_TEXELS = 64;
    static constexpr u32 SMALL_RESULT_FRAMES = 60;
    // download_images changes one at a time here
    Common::Combiner download_images_combiner;
    surface_metas_t surface_metas{};
};

} // namespace VideoCore
