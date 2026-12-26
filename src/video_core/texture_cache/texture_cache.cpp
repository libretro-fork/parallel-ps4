// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string.h>

#include <encodings/xxh3.h>

#include <retro_atomic.h>
#include <streams/file_stream.h>
#include "common/alignment.h"
#include "common/assert.h"
#include "common/div_ceil.h"
#include "common/hash.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/frame_notes.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_format_traits.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/texture_cache.h"

namespace VideoCore {

static constexpr u32 MAX_IMAGES = 0xffff;
static constexpr u32 MAX_IMAGE_VIEWS = 0xffff;
static constexpr u32 MAX_SAMPLERS = 0xffff;

static u64 HashBackingMemory(VAddr virtual_addr, u64 size) {
    static constexpr u8 zeros[Core::GUEST_PAGE_SIZE]{};
    xxh3_state_t state;
    const Core::AddressSpace::BackingPageTable& backing_pages =
        Core::Memory::Instance()->GetAddressSpace().BackingPages();
    xxh3_reset(&state, 0);
    while (size) {
        const u64 page = virtual_addr >> Core::GUEST_PAGE_BITS;
        const u64 offset_in_page = virtual_addr & (Core::GUEST_PAGE_SIZE - 1);
        const u64 hash_size = Common::Min<u64>(Core::GUEST_PAGE_SIZE - offset_in_page, size);
        if (u8* const* entry = backing_pages.find(page); entry && *entry) {
            xxh3_update(&state, *entry + offset_in_page, hash_size);
        } else {
            xxh3_update(&state, zeros, hash_size);
        }
        size -= hash_size;
        virtual_addr += hash_size;
    }
    return xxh3_digest(&state);
}

/// The image_watch.h functions, by the page manager and the texture cache
static void WatchPages(void* ctx, uint64_t address, uint64_t size, int by) {
    static_cast<TextureCache*>(ctx)->WatchPages(address, size, by);
}
static uint64_t HashPages(void*, uint64_t address, uint64_t size) {
    return HashBackingMemory(address, size);
}
static int IsGone(void* ctx, uint64_t address, uint64_t size) {
    return static_cast<const TextureCache*>(ctx)->IsUnmapped(address, size);
}

TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                           Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                           BufferCache& buffer_cache_, PageManager& page_manager_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, liverpool{liverpool_},
      buffer_cache{buffer_cache_}, page_manager{page_manager_}, slot_images{MAX_IMAGES},
      slot_image_views{MAX_IMAGE_VIEWS}, slot_samplers{MAX_SAMPLERS},
      readback_linear_images{emu_settings_get_readback_linear_images_enabled()},
      watch_host{VideoCore::WatchPages, HashPages, IsGone, this} {

    u32 max_samplers = instance.GetMaxSamplerAllocationCount();
    info_memo_init(&info_memo);
    image_asked_init(&images_asked);
    mpsc_stack_init(&unmapped);
    const bool has_places = image_places_init(&image_places) != 0;
    ASSERT_MSG(has_places, "Out of memory for the places of images");

    // Made once at the most the GPU can hold, so no frame ever grows them; the other two
    // double only past what a frame normally holds.
    static_assert(__is_trivially_copyable(MetaDataInfo));
    u64_map_init(&samplers, sizeof(SamplerId), Common::Min(max_samplers, MAX_SAMPLERS));
    u64_map_init(&download_images, 0, 256);
    u64_map_init(&surface_metas, sizeof(MetaDataInfo), 4096);
    image_budget_of_count(&sampler_budget, Common::Min(max_samplers, MAX_SAMPLERS));
    image_budget_of_count(&image_budget, MAX_IMAGES);
    image_budget_of_count(&view_budget, MAX_IMAGE_VIEWS);
    // Where the driver does not say what is taken, the images are counted alone, and buffers have
    // their share too (GarbageCollectImages asks anew where it does)
    image_budget_of_memory(&memory_budget,
                           Common::Min<u64>(instance.GetTotalMemoryBudget(), 3_GB + 512_MB));
}

TextureCache::~TextureCache() {
    u64_map_free(&samplers);
    u64_map_free(&download_images);
    u64_map_free(&surface_metas);
    image_places_free(&image_places);
    for (mpsc_stack_node_t* node = mpsc_stack_drain(&unmapped); node;) {
        mpsc_stack_node_t* const next = node->next;
        delete reinterpret_cast<UnmappedRange*>(node);
        node = next;
    }
}

void TextureCache::ProcessDownloadImages() {
    download_images_combiner.Run([&] {
        // The game reads them after this: all are recorded, and waited for once
        ImageLanding landings[16];
        u32 count = 0;
        const auto land = [&] {
            if (count != 0) {
                scheduler.Finish();
            }
            for (u32 i = 0; i < count; ++i) {
                Land(landings[i]);
            }
            count = 0;
        };
        size_t pos = 0;
        u64 index;
        while (u64_map_next(&download_images, &pos, &index)) {
            count +=
                RecordDownload(ImageId{static_cast<u32>(index)}, false, false, &landings[count]);
            if (count == sizeof(landings) / sizeof(landings[0])) {
                land();
            }
        }
        land();
        u64_map_clear(&download_images);
    });
}

bool TextureCache::DumpImagePixels(ImageId image_id, u32 seq) {
    Image& image = slot_images[image_id];
    const ImageInfo& info = image.info;
    if (!image.backing || info.num_samples != 1 || info.props.is_block || info.props.is_volume ||
        False(image.flags & ImageFlagBits::GpuModified)) {
        return false;
    }
    const bool is_depth = info.props.is_depth;
    const u32 bpp =
        is_depth ? (info.pixel_format == VK_FORMAT_D16_UNORM ? 2 : 4) : info.num_bits / 8;
    const u32 width = image.HostSize().width;
    const u32 height = image.HostSize().height;
    if (bpp == 0 || bpp > 16 || width == 0 || height == 0) {
        return false;
    }
    const u32 step = (Common::Max(width, height) + 127) / 128;
    char path[4096];
    if (!frame_notes_image_path(path, sizeof(path), seq,
                                static_cast<unsigned long>(info.guest_address >> 32),
                                static_cast<unsigned long>(info.guest_address & 0xffffffffu),
                                static_cast<unsigned>(info.pixel_format), width, height, step)) {
        return false;
    }
    // Room to spare: a depth and stencil format counts more bytes for a texel than are copied
    const Vulkan::StagingBufferRef download = runtime.GetStagingPool().Request(
        u64(width) * height * (is_depth ? 8 : bpp), MemoryType::HostCached, 16, true);
    VkBufferImageCopy copy{};
    copy.bufferOffset = download.offset;
    copy.imageSubresource.aspectMask =
        is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.mipLevel = 0;
    copy.imageSubresource.baseArrayLayer = 0;
    copy.imageSubresource.layerCount = 1;
    copy.imageOffset = {0, 0, 0};
    copy.imageExtent = {width, height, 1};
    runtime.DownloadImage(&image, download.buffer, &copy, 1);

    // Written once the GPU has done the copy, in its own time. Waiting for it here would end
    // the command buffer after every image: a frame of a hundred of them then counts as a
    // hundred frames to everything that ages by submissions, and images still in use are
    // taken for stale and dropped (Sekiro lost its picture for good after a written frame).
    // Opened now, under the name the frame has now, and written when the copy is done
    RFILE* const file =
        filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    scheduler.DeferOperation([this, download, width, height, bpp, step, file] {
        download.Invalidate();
        if (file) {
            u8 row[256 * 16];
            for (u32 y = 0; y < height; y += step) {
                u32 used = 0;
                for (u32 x = 0; x < width; x += step) {
                    memcpy(row + used, download.mapped + (u64(y) * width + x) * bpp, bpp);
                    used += bpp;
                }
                filestream_write(file, row, used);
            }
            filestream_close(file);
        }
        runtime.GetStagingPool().FreeDeferred(download);
    });
    return true;
}

bool TextureCache::RecordDownload(ImageId image_id, bool discards_buffer, bool is_deferred,
                                  ImageLanding* landing) {
    Image& image = slot_images[image_id];
    if (False(image.flags & ImageFlagBits::GpuModified) || image.IsScaled()) {
        return false;
    }
    const VAddr image_addr = image.info.guest_address;
    // Its levels are one after another in it
    const u32 image_size = image.info.guest_size;
    VkBufferImageCopy copies[MAX_MIPS];
    const u32 num_copies = image_copies_levels(&image.info, image.aspect_mask, 0, copies);
    if (num_copies == 0) {
        return false;
    }
    // What the memory changes by from here on is not the CPU's
    image_watch_land(&image.watch, &watch_host, 1);
    *landing = ImageLanding{
        .image_id = image_id,
        .discards_buffer = discards_buffer,
        .is_deferred = is_deferred,
        .writeback = is_deferred ? buffer_cache.BeginWriteback(image_addr, image_size) : -1,
    };

    // Straight into the game's memory where it is lent to the GPU (guest_import.h), at offsets a
    // texel's size divides. Landing when the GPU is done: until then the CPU waits for it there.
    if (Common::HasSingleBit(image.info.num_bits)) {
        const u64 alignment =
            image.info.props.is_tiled ? Common::Max<u64>(256, instance.StorageMinAlignment()) : 256;
        u64 target_offset = 0;
        if (const Buffer* target =
                buffer_cache.GuestTarget(image_addr, image_size, alignment, &target_offset)) {
            TileImage(image, copies, num_copies, target, target_offset);
            return true;
        }
    }
    landing->download =
        runtime.GetStagingPool().Request(image_size, MemoryType::HostCached, 16, is_deferred);
    TileImage(image, copies, num_copies, landing->download.buffer, landing->download.offset);
    return true;
}

void TextureCache::DiscardBufferUnder(VAddr image_addr, u32 copy_size) {
    const VAddr first = PageManager::GetPageAddr(image_addr);
    const VAddr end = PageManager::GetNextPageAddr(image_addr + copy_size - 1);
    if (!buffer_cache.IsRangeGpuWritten(first, end - first)) {
        buffer_cache.UnmarkRegionAsGpuModified(image_addr, copy_size, true);
    }
}

void TextureCache::Land(const ImageLanding& landing) {
    // Still there, if dropped since: it goes when the GPU is done with what was recorded after this
    Image& image = slot_images[landing.image_id];
    const VAddr image_addr = image.info.guest_address;
    const u32 image_size = image.info.guest_size;
    if (landing.download.buffer) {
        landing.download.Invalidate();
        Core::Memory::Instance()->TryWriteBacking(reinterpret_cast<u8*>(image_addr),
                                                  landing.download.mapped, image_size);
    }
    image_watch_land(&image.watch, &watch_host, -1);
    if (landing.discards_buffer) {
        DiscardBufferUnder(image_addr, image_size);
    }
    if (landing.download.buffer && landing.is_deferred) {
        runtime.GetStagingPool().FreeDeferred(landing.download);
    }
    buffer_cache.EndWriteback(landing.writeback);
}

void TextureCache::WatchPages(VAddr address, u64 size, int by) {
    page_manager.UpdatePageWatchers(address, size, static_cast<PageOp>(by));
}

void TextureCache::InvalidateMemory(VAddr addr, size_t size) {
    const VAddr pages_start = PageManager::GetPageAddr(addr);
    const VAddr pages_end = PageManager::GetNextPageAddr(addr + size - 1);
    ForEachImageInRegion(pages_start, pages_end - pages_start, [&](ImageId, Image& image) {
        image_watch_cpu_writes(&image.watch, &watch_host, addr, size);
    });
}

void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_size) {
    ForEachImageInRegion(address, max_size, [&](ImageId image_id, Image& image) {
        // Only consider images that match base address.
        // TODO: Maybe also consider subresources
        if (image.info.guest_address != address) {
            return;
        }
        // Ensure image is reuploaded when accessed again.
        image.flags |= ImageFlagBits::GpuDirty;
    });
}

void TextureCache::MarkAsMaybeGpuDirty(VAddr addr, size_t size) {
    ForEachImageInRegion(addr, size, [&](ImageId, Image& image) { image.has_buffer_over = true; });
}

void TextureCache::NoteMemoryBefore(VAddr addr, size_t size) {
    ForEachImageInRegion(addr, size, [&](ImageId, Image& image) { NoteMemory(image); });
}

void TextureCache::NoteMemory(Image& image) {
    // Read straight from what is behind it, without a fault. All of it, so only when it can matter:
    // that a buffer is over an image is most often the end of it
    if (image.has_buffer_over && image.memory_hash == 0 && image.HasGpuValidData()) {
        image.memory_hash = HashBackingMemory(image.info.guest_address, image.info.guest_size);
    }
}

void TextureCache::UnmapMemory(VAddr cpu_addr, size_t size) {
    // Left for the thread that draws, as all it has of its images is its own. First, so that it
    // does not watch the pages again (TrackImage)
    mpsc_stack_push(&unmapped, &(new UnmappedRange{{}, cpu_addr, size})->node);
    ForEachImageInRegion(
        cpu_addr, size, [&](ImageId, Image& image) { image_watch_end(&image.watch, &watch_host); });
}

void TextureCache::DropUnmappedNow() {
    for (mpsc_stack_node_t* node = mpsc_stack_drain(&unmapped); node;) {
        UnmappedRange* const range = reinterpret_cast<UnmappedRange*>(node);
        node = node->next;
        // TODO: Download image data back to host.
        ForEachImageInRegion(range->addr, range->size,
                             [&](ImageId image_id, Image&) { FreeImage(image_id); });
        delete range;
    }
}

bool TextureCache::IsUnmapped(VAddr address, u64 size) const {
    // The nodes are let go of by this thread alone
    const mpsc_stack_node_t* node =
        static_cast<const mpsc_stack_node_t*>(retro_atomic_load_acquire_ptr(&unmapped.head));
    for (; node; node = node->next) {
        const UnmappedRange* const range = reinterpret_cast<const UnmappedRange*>(node);
        if (address < range->addr + range->size && range->addr < address + size) {
            return true;
        }
    }
    return false;
}

ImageId TextureCache::RemakeDepth(const ImageInfo& requested_info, ImageId cache_image_id) {
    Image& cache_image = slot_images[cache_image_id];
    ImageInfo new_info;
    image_shape_of_both(&cache_image.info, &requested_info, &new_info);
    const ImageId new_image_id = slot_images.Insert(instance, runtime, slot_image_views, new_info);
    RegisterImage(new_image_id);

    // Inherit image usage
    Image& new_image = slot_images[new_image_id];
    new_image.usage = cache_image.usage;
    if (new_info.num_samples == 1 &&
        (new_info.resources.layers > cache_image.info.resources.layers ||
         new_info.resources.levels > cache_image.info.resources.levels)) {
        TrackImage(new_image_id);
        RefreshImage(new_image);
    }
    new_image.MarkClean();
    // When creating a depth buffer through overlap resolution don't clear it on first use.
    new_image.info.meta_info.htile_clear_mask = 0;
    runtime.CopyColorAndDepth(&cache_image, &new_image);

    // Free the cache image.
    FreeImage(cache_image_id);
    return new_image_id;
}

/// What an odd overlap is told by in the log
static void SayImage(const char* which, const ImageInfo& info) {
    LOG_ERROR(Render_Vulkan,
              "  %s: 0x%x bytes, format %d, type %u, %ux%ux%u, pitch %u, %u levels, %u layers, "
              "%u samples, tile mode %u, %u bits, block %u, pow2 %u, alt tile %u",
              which, info.guest_size, static_cast<int>(info.pixel_format), info.image_type,
              info.size.width, info.size.height, info.size.depth, info.pitch, info.resources.levels,
              info.resources.layers, info.num_samples, info.tile_mode, info.num_bits,
              +info.props.is_block, +info.props.is_pow2, info.alt_tile);
}

TextureCache::OverlapResult TextureCache::ResolveOverlap(const ImageInfo& image_info,
                                                         BindingType binding,
                                                         ImageId cache_image_id,
                                                         ImageId merged_image_id) {
    static constexpr u32 NUM_FRAMES_BEFORE_REMOVAL = 32;
    static constexpr u32 IDLE_FRAMES_BEFORE_REUSE = 2;

    // Frames, counted at the flips: the scheduler's ticks are its submissions, of which a frame
    // has as many as it has readbacks and early submits, so 32 of them could be a frame or two
    // and an image the game uses every other frame was freed with what the GPU drew into it
    Image& cache_image = slot_images[cache_image_id];
    const u32 frames_idle = draw_frame - cache_image.frame_accessed_last;
    bool safe_to_delete = frames_idle > NUM_FRAMES_BEFORE_REMOVAL;

    // Equal address
    if (image_info.guest_address == cache_image.info.guest_address) {
        // The CPU wrote an image the GPU drew, in the image's own range. It must also be out of
        // use: one the game used in the last frames is a live target, and a CPU write into it is
        // not a new texture. Read from the game's memory, which holds none of what the GPU drew
        // there, it came out as blocks of other data for a frame (Dead or Alive Xtreme 3, with read
        // backs off too).
        const bool is_drawn = True(cache_image.flags & ImageFlagBits::GpuModified);
        const bool is_rewritten = is_drawn && image_watch_is_written(&cache_image.watch) &&
                                  frames_idle > IDLE_FRAMES_BEFORE_REUSE;
        switch (image_shape_overlap(&cache_image.info, &image_info,
                                    static_cast<image_shape_use_t>(binding), is_drawn,
                                    is_rewritten)) {
        case IMAGE_SHAPE_IT:
            return {cache_image_id, -1, -1};
        case IMAGE_SHAPE_DEPTH_AGAIN:
            return {RemakeDepth(image_info, cache_image_id), -1, -1};
        case IMAGE_SHAPE_LARGER:
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        case IMAGE_SHAPE_VIEW: {
            const ImageId result_id = merged_image_id ? merged_image_id : cache_image_id;
            const bool is_compatible = host_formats_compatible(
                slot_images[result_id].info.pixel_format, image_info.pixel_format);
            return {is_compatible ? result_id : ImageId{}, -1, -1};
        }
        case IMAGE_SHAPE_REUSED: {
            // Said for the first few, so a log shows whether a game takes this way
            static retro_atomic_int_t said{0};
            if (retro_atomic_fetch_add_int(&said, 1) < 16) {
                LOG_WARNING(Render_Vulkan,
                            "Texture pool slot reused at 0x%" PRIxPTR ": %ux%u -> %ux%u%s",
                            image_info.guest_address, cache_image.info.size.width,
                            cache_image.info.size.height, image_info.size.width,
                            image_info.size.height, is_rewritten ? " (GPU image rewritten)" : "");
            }
            // (a stale descriptor may still bind what the GPU drew: kept)
            safe_to_delete = safe_to_delete && !is_rewritten;
            break;
        }
        case IMAGE_SHAPE_ODD: {
            // It stopped the core here before
            static retro_atomic_int_t said_odd{0};
            if (retro_atomic_fetch_add_int(&said_odd, 1) < 4) {
                LOG_ERROR(Render_Vulkan,
                          "A larger image at the address of another taken as a new one: 0x%" PRIxPTR
                          ", asked for as %u, the old one last used %u frames ago",
                          image_info.guest_address, static_cast<u32>(binding), frames_idle);
                SayImage("old", cache_image.info);
                SayImage("new", image_info);
            }
            break;
        }
        case IMAGE_SHAPE_OTHER:
            break;
        }
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }
        return {merged_image_id, -1, -1};
    }

    // Right overlap, the image requested is a possible subresource of the image from cache.
    if (image_info.guest_address > cache_image.info.guest_address) {
        if (const s32 mip = image_shape_level_of(&image_info, &cache_image.info); mip >= 0) {
            if (const s32 slice = image_shape_layer_of(&image_info, &cache_image.info, mip);
                slice >= 0) {
                return {cache_image_id, mip, slice};
            }
        }

        // Image isn't a subresource but a chance overlap.
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }

        return {{}, -1, -1};
    } else {
        // Left overlap, the image from cache is a possible subresource of the image requested
        if (const s32 mip = image_shape_level_of(&cache_image.info, &image_info); mip >= 0) {
            if (const s32 slice = image_shape_layer_of(&cache_image.info, &image_info, mip);
                slice >= 0) {
                // We have a larger image created and a separate one, representing a subres of it
                // bound as render target. In this case we need to rebind render target.
                if (cache_image.binding.is_target) {
                    cache_image.binding.needs_rebind = 1u;
                    if (merged_image_id) {
                        GetImage(merged_image_id).binding.is_target = 1u;
                    }

                    FreeImage(cache_image_id);
                    return {merged_image_id, -1, -1};
                }

                // If we don't have an allocated image, we create one here
                // Otherwise it's later created from guest memory and the GPU data is lost
                // And reads/writes go to different images.
                if (!merged_image_id) {
                    merged_image_id =
                        slot_images.Insert(instance, runtime, slot_image_views, image_info);
                    RegisterImage(merged_image_id);
                    TrackImage(merged_image_id);
                    RefreshImage(slot_images[merged_image_id]);
                }
                Image& merged_image = slot_images[merged_image_id];
                runtime.CopyMip(&cache_image, &merged_image, mip, slice);
                FreeImage(cache_image_id);
            }
        }
    }

    return {merged_image_id, -1, -1};
}

ImageId TextureCache::ExpandImage(const ImageInfo& info, ImageId image_id) {
    const ImageId new_image_id = slot_images.Insert(instance, runtime, slot_image_views, info);
    RegisterImage(new_image_id);

    Image& src_image = slot_images[image_id];
    Image& new_image = slot_images[new_image_id];

    // Only carry over the old contents when they hold GPU-written data that guest memory lacks.
    // A CPU-dirty source is stale (e.g. a streamed texture rewritten in a reused pool slot);
    // copying it would overwrite the fresh upload with old data.
    const bool src_has_gpu_data = src_image.HasGpuValidData();

    TrackImage(new_image_id);
    RefreshImage(new_image);

    if (src_image.binding.is_bound || src_image.binding.is_target) {
        src_image.binding.needs_rebind = 1u;
    }

    new_image.MarkClean();
    if (src_has_gpu_data) {
        runtime.CopyImage(&src_image, &new_image);
    }
    FreeImage(image_id);

    return new_image_id;
}

bool TextureCache::IsMadeSmaller(const ImageInfo& info) const {
    // As wide as the frame, and as high but for what the console rounds a height up by; of so
    // many levels as there are at the smaller size too
    const Extent3D size = info.size;
    if (!DrawsSmaller() || size.width != frame_extent.width || size.height < frame_extent.height ||
        size.height >= frame_extent.height + 64 || size.depth != 1 || info.resources.layers != 1 ||
        info.props.is_volume || info.props.is_block || info.pixel_format == VK_FORMAT_UNDEFINED) {
        return false;
    }
    const u32 longest = Common::Max<u32>(
        render_width_applied, u32(u64(size.height) * render_width_applied / frame_extent.width));
    return info.resources.levels <= Common::BitWidth(longest);
}

ImageId TextureCache::ScaleImage(ImageId image_id, u32 scale_num, u32 scale_den) {
    // What it is to hold comes from the old one, with what the CPU wrote into its memory
    if (!slot_images[image_id].IsScaled()) {
        UpdateImage(image_id);
    }
    const ImageInfo info = slot_images[image_id].info;
    const ImageId new_id =
        slot_images.Insert(instance, runtime, slot_image_views, info, scale_num, scale_den);
    RegisterImage(new_id);
    Image& old_image = slot_images[image_id];
    Image& new_image = slot_images[new_id];
    if (old_image.binding.is_bound || old_image.binding.is_target) {
        old_image.binding.needs_rebind = 1u;
    }
    new_image.usage = old_image.usage;
    new_image.drawn_frames = old_image.drawn_frames;
    new_image.tick_accessed_last = old_image.tick_accessed_last;
    TrackImage(new_id);
    if (!runtime.BlitScaled(&old_image, &new_image)) {
        ClearNewImage(new_image);
    }
    // Not to be uploaded over what it was given
    new_image.flags |= ImageFlagBits::GpuModified;
    new_image.MarkClean();
    FreeImage(image_id);
    return new_id;
}

void TextureCache::ClearNewImage(Image& image) {
    image.MarkClean();
    if (image.info.props.is_depth) {
        // The game clears its depth buffers itself
        return;
    }
    SubresourceRange range{};
    range.extent.levels = image.info.resources.levels;
    range.extent.layers = image.info.resources.layers;
    runtime.ClearImage(&image, range, VkClearValue{});
}

ImageId TextureCache::FindImage(const ImageInfo& info, ImageViewInfo& view_info,
                                view_shape_base_t& found_at, BindingType type, bool exact_fmt) {
    view_shape_base_t now{};
    const ImageId image_id = FindImageAsItIs(info, now, type, exact_fmt);
    // The levels and layers the game looks at are counted in what it asked for
    view_info.range.base.level += now.level - found_at.level;
    view_info.range.base.layer += now.layer - found_at.layer;
    found_at = now;
    // What the game draws or writes its frame into is made smaller when the frame is, wherever
    // it was first seen: all of a pass's targets are of one size then, and what a pass reads
    // of the frame is what the pass before it wrote.
    if (DrawsSmaller() && (type == BindingType::RenderTarget || type == BindingType::DepthTarget ||
                           type == BindingType::Storage)) [[unlikely]] {
        const Image& image = slot_images[image_id];
        if (!image.IsScaled() && IsMadeSmaller(image.info)) {
            return ScaleImage(image_id, render_width_applied, frame_extent.width);
        }
    }
    return image_id;
}

ImageId TextureCache::FindImageAsItIs(const ImageInfo& info, view_shape_base_t& found_at,
                                      BindingType type, bool exact_fmt) {
    ASSERT(info.guest_address != 0);

    if (type == BindingType::VideoOut) {
        frame_extent = info.size;
    }

    // The same question as one already answered, with no image registered or unregistered since,
    // has the same answer
    image_asked_question_t question;
    image_asked_question(&question, &info, static_cast<image_shape_use_t>(type), exact_fmt);
    if (const image_asked_answer_t* answer =
            image_asked_find(&images_asked, &question, image_generation)) {
        Image& image = slot_images[ImageId{answer->image}];
        if (answer->is_exact ||
            (True(image.flags & ImageFlagBits::GpuModified) == (answer->was_drawn != 0) &&
             !image_watch_is_written(&image.watch))) {
            found_at = answer->found_at;
            image.tick_accessed_last = scheduler.CurrentTick();
            TouchImage(image);
            return ImageId{answer->image};
        }
    }

    const u64 generation = image_generation;
    Common::SmallVector<ImageId, 64> image_ids;
    ForEachImageInRegion(info.guest_address, info.guest_size,
                         [&](ImageId image_id, Image& image) { image_ids.push_back(image_id); });

    ImageId image_id{};

    // Check for a perfect match first
    for (const ImageId cache_id : image_ids) {
        const Image& cache_image = slot_images[cache_id];
        if (!image_shape_is(&cache_image.info, &info, exact_fmt)) {
            continue;
        }
        image_id = cache_id;
    }
    const ImageId exact_id = image_id;

    // Try to resolve overlaps (if any)
    if (!image_id) {
        for (const ImageId cache_id : image_ids) {
            const ImageInfo& merged_info = image_id ? slot_images[image_id].info : info;
            const OverlapResult overlap = ResolveOverlap(merged_info, type, cache_id, image_id);
            if (overlap.image_id) {
                image_id = overlap.image_id;
                // What was found so far is there in it, and what is asked for is where it was in
                // that: another overlap does not change it
                found_at.level += overlap.view_mip > 0 ? overlap.view_mip : 0;
                found_at.layer += overlap.view_slice > 0 ? overlap.view_slice : 0;
            }
        }
    }

    if (image_id) {
        Image& image_resolved = slot_images[image_id];
        if (exact_fmt && info.pixel_format != image_resolved.info.pixel_format) {
            // Cannot reuse this image as we need the exact requested format.
            image_id = {};
        } else if (image_resolved.info.resources < info.resources &&
                   !image_shape_is_volume_of_layers(&image_resolved.info, &info,
                                                    static_cast<image_shape_use_t>(type))) {
            // The image was clearly picked up wrong.
            FreeImage(image_id);
            image_id = {};
            LOG_WARNING(Render_Vulkan, "Image overlap resolve failed");
        }
    }
    // Create and register a new image
    if (!image_id) {
        found_at = {};
        u32 scale_num = 1;
        u32 scale_den = 1;
        // Resolution below the game's: a target of the frame's size, which the game draws
        // into and samples back, and its depth buffer. One the game may have filled itself (a
        // video out buffer, a storage image) is made as large as it is first: FindImage.
        if ((type == BindingType::RenderTarget || type == BindingType::DepthTarget) &&
            IsMadeSmaller(info)) {
            scale_num = render_width_applied;
            scale_den = frame_extent.width;
        }
        image_id =
            slot_images.Insert(instance, runtime, slot_image_views, info, scale_num, scale_den);
        RegisterImage(image_id);
        if (scale_num != scale_den) {
            // It is not uploaded, and held whatever the GPU's memory did
            ClearNewImage(slot_images[image_id]);
        }
    }

    Image& image = slot_images[image_id];
    // Of an image that will do as it is, or one that is part of a larger, that is the only one
    // there. Others can make the answer another by what becomes of them.
    const bool is_exact = exact_id && image_id == exact_id;
    if (generation == image_generation &&
        (is_exact || (image_ids.size() == 1 && !image_watch_is_written(&image.watch)))) {
        const image_asked_answer_t answer = {
            .image = image_id.index,
            .found_at = found_at,
            .is_exact = is_exact,
            .was_drawn = True(image.flags & ImageFlagBits::GpuModified),
        };
        image_asked_keep(&images_asked, &question, generation, &answer);
    }
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);

    return image_id;
}

ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, bool ensure_valid) {
    Common::SmallVector<ImageId, 4> image_ids;
    ForEachImageWithAddress(address, [&](ImageId image_id, Image& image) {
        if (ensure_valid && !image.HasGpuValidData()) {
            return;
        }
        image_ids.push_back(image_id);
    });
    if (image_ids.size() == 1) {
        // Sometimes image size might not exactly match with requested buffer size
        // If we only found 1 candidate image use it without too many questions.
        Image& image = slot_images[image_ids[0]];
        TouchImage(image);
        return image_ids.back();
    }
    if (!image_ids.empty()) {
        for (s32 i = 0; i < image_ids.size(); ++i) {
            Image& image = slot_images[image_ids[i]];
            if (image.info.guest_size == size) {
                TouchImage(image);
                return image_ids[i];
            }
        }
        LOG_WARNING(Render_Vulkan,
                    "Failed to find exact image match for copy addr=0x%" PRIxPTR ", size=0x%zx",
                    address, size);
    }
    return {};
}

void TextureCache::MakeTextureDesc(TextureDesc& desc, const AmdGpu::Image& sharp,
                                   const Shader::ImageResource& res) {
    // What ImageInfo(sharp, res) reads: the T# and whether it is read as depth (and whether
    // the console is a Pro, the same all the way)
    static_assert(sizeof(AmdGpu::Image) == 8 * sizeof(u32));
    static_assert(INFO_MEMO_SPARES >= Shader::NUM_IMAGES);
    u32 key[INFO_MEMO_KEY_WORDS];
    memcpy(key, &sharp, sizeof(AmdGpu::Image));
    key[8] = res.is_depth ? 1u : 0u;
    unsigned slot = 0;
    if (!info_memo_find(&info_memo, key, &slot)) {
        new (&info_memo_infos[slot]) ImageInfo(sharp, res);
        info_memo_store(&info_memo, slot, key);
    }
    desc.info = &info_memo_infos[slot];
    new (&desc.view_info) ImageViewInfo(sharp, res);
    desc.type = res.is_written ? BindingType::Storage : BindingType::Texture;
    desc.found_at = {};
}

ImageView& TextureCache::FindTexture(ImageId image_id, const ImageViewInfo& view_info,
                                     BindingType type) {
    Image& image = slot_images[image_id];
    if (type == BindingType::Storage) {
        image.flags |= ImageFlagBits::GpuModified;
        if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
            image.info.guest_address != 0) {
            download_images_combiner.Run(
                [&] { u64_map_insert(&download_images, image_id.index, nullptr); });
        }
    }
    UpdateImage(image_id);
    return image.FindView(view_info);
}

void TextureCache::RegisterMeta(VAddr address, MetaDataInfo info) {
    bool inserted = false;
    MetaDataInfo* slot =
        static_cast<MetaDataInfo*>(u64_map_insert(&surface_metas, address, &inserted));
    if (inserted) {
        *slot = info;
        return;
    }

    MetaDataInfo& registered = *slot;
    if (registered.type != info.type || registered.owner_uid != info.owner_uid) {
        registered = info;
        return;
    }

    // Preserve the current clear state when the same render target is rebound.
    registered.owner_id = info.owner_id;
    registered.num_samples = info.num_samples;
}

void TextureCache::UnregisterMeta(VAddr address, u64 owner_uid) {
    const MetaDataInfo* meta = FindMeta(address);
    if (meta && meta->owner_uid == owner_uid) {
        u64_map_erase(&surface_metas, address);
    }
}

bool TextureCache::DrawnLastFrame(VAddr address) {
    bool found = false;
    bool recurring = true;
    ForEachImageInRegion(address, 1, [&](ImageId, Image& image) {
        if (image.info.guest_address != address) {
            return;
        }
        found = true;
        recurring &= target_frames_recurring(&image.drawn_frames, draw_frame) != 0;
        target_frames_draw(&image.drawn_frames, draw_frame);
    });
    // No image yet: the game has never drawn into it
    return found && recurring;
}

ImageView& TextureCache::FindRenderTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    // A few texels the game draws now and then are a result it reads with the CPU (Unreal
    // Engine's sky light: nine texels of light it computes on the GPU when a level starts
    // and reads from the target's memory, then lights everything that moves by them). Read
    // back whatever the option says: left where it was drawn, the game reads what the
    // memory held before. One it draws every frame or every few is left to the option.
    const bool result =
        image.info.guest_address != 0 && image.info.num_samples == 1 &&
        image.info.size.depth == 1 &&
        u64(image.info.size.width) * image.info.size.height <= SMALL_RESULT_TEXELS &&
        target_frames_rare(&image.drawn_frames, draw_frame, SMALL_RESULT_FRAMES) != 0;
    target_frames_draw(&image.drawn_frames, draw_frame);
    if (result ||
        (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8))) {
        download_images_combiner.Run(
            [&] { u64_map_insert(&download_images, image_id.index, nullptr); });
    }
    image.usage.render_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this color buffer
    const VAddr cmask_addr = desc.info.meta_info.cmask_addr;
    if (image.info.meta_info.cmask_addr != cmask_addr) {
        UnregisterMeta(image.info.meta_info.cmask_addr, image.image_uid);
        image.info.meta_info.cmask_addr = cmask_addr;
    }
    if (cmask_addr) {
        RegisterMeta(cmask_addr, MetaDataInfo{
                                     .type = MetaType::CMask,
                                     .owner_id = image_id,
                                     .owner_uid = image.image_uid,
                                     .num_samples = image.info.num_samples,
                                 });
    }

    const VAddr fmask_addr = desc.info.meta_info.fmask_addr;
    if (image.info.meta_info.fmask_addr != fmask_addr) {
        UnregisterMeta(image.info.meta_info.fmask_addr, image.image_uid);
        image.info.meta_info.fmask_addr = fmask_addr;
    }
    if (fmask_addr) {
        RegisterMeta(fmask_addr, MetaDataInfo{
                                     .type = MetaType::FMask,
                                     .owner_id = image_id,
                                     .owner_uid = image.image_uid,
                                     .num_samples = image.info.num_samples,
                                 });
    }

    return image.FindView(desc.view_info, false);
}

ImageView& TextureCache::FindDepthTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    target_frames_draw(&image.drawn_frames, draw_frame);
    image.usage.depth_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this depth buffer
    const VAddr htile_addr = desc.info.meta_info.htile_addr;
    if (image.info.meta_info.htile_addr != htile_addr) {
        UnregisterMeta(image.info.meta_info.htile_addr, image.image_uid);
        image.info.meta_info.htile_addr = htile_addr;
    }
    if (htile_addr) {
        RegisterMeta(htile_addr, MetaDataInfo{
                                     .type = MetaType::HTile,
                                     .owner_id = image_id,
                                     .owner_uid = image.image_uid,
                                     .num_samples = image.info.num_samples,
                                     .clear_mask = image.info.meta_info.htile_clear_mask,
                                 });
    }

    AssociateStencil(image_id, desc.info);

    return image.FindView(desc.view_info, false);
}

void TextureCache::AssociateStencil(ImageId depth_id, const ImageInfo& depth_info) {
    if (depth_info.stencil_addr == 0 || depth_info.stencil_addr == depth_info.guest_address) {
        return;
    }
    ImageId stencil_id{};
    ForEachImageInRegion(
        depth_info.stencil_addr, depth_info.stencil_size, [&](ImageId image_id, Image& image) {
            if (image.info.guest_address != depth_info.stencil_addr) {
                return;
            }
            if (image.info.pixel_format == VK_FORMAT_UNDEFINED ||
                liverpool_vk_is_like_stencil(image.info.pixel_format)) {
                stencil_id = image_id;
            }
        });
    if (!stencil_id) {
        ImageInfo info;
        info.guest_address = depth_info.stencil_addr;
        info.guest_size = depth_info.stencil_size;
        info.size = depth_info.size;
        stencil_id = slot_images.Insert(instance, runtime, slot_image_views, info);
        RegisterImage(stencil_id);
    }
    Image& stencil_image = slot_images[stencil_id];
    TouchImage(stencil_image);
    stencil_image.AssociateDepth(depth_id, slot_images[depth_id].image_uid);
}

void TextureCache::RefreshImage(Image& image) {
    if (!image.IsDirty()) {
        return;
    }
    if (image.info.num_samples > 1) {
        // A multisampled image is not read from the game's memory. One nothing has drawn into
        // yet holds whatever the GPU's memory held: zero is what a shader then reads from it
        if (!image.info.props.is_depth && image.backing &&
            False(image.flags & ImageFlagBits::GpuModified)) {
            SubresourceRange range{};
            range.extent.levels = 1;
            range.extent.layers = image.info.resources.layers;
            runtime.ClearImage(&image, range, VkClearValue{});
        }
        return;
    }
    if (image.IsScaled()) {
        // Smaller than the guest's memory of it: the game's own draws fill it
        image.MarkClean();
        return;
    }

    // Before its memory is read, and not after: what the CPU writes from here on is for the next
    // time
    image.flags &= ~ImageFlagBits::GpuDirty;
    (void)image_watch_take_written(
        &image.watch, True(image.flags & ImageFlagBits::Registered) ? &watch_host : nullptr);

    // A texture that comes in while a pass is open goes ahead of what is recorded, where it can:
    // the pass goes on, and a tile based GPU does not store and load its targets again
    const bool early =
        runtime.CanUploadEarly(&image) &&
        !buffer_cache.IsRegionGpuModified(image.info.guest_address, image.info.guest_size);
    if (!early) {
        scheduler.EndRendering();
    }

    u64 in_offset = 0;
    const Buffer* in_buffer = buffer_cache.ObtainBufferForImage(image.info.guest_address,
                                                                image.info.guest_size, &in_offset);
    // A tiled image the GPU can write as a storage image is detiled straight into it; the rest
    // are detiled into a buffer and copied in
    if (DetileIntoImage(in_buffer, in_offset, image, early)) {
        return;
    }
    u64 offset = 0;
    const Buffer* const buffer = DetileImage(in_buffer, in_offset, image.info, &offset, early);
    VkBufferImageCopy copies[MAX_MIPS];
    const u32 num_copies = image_copies_levels(&image.info, image.aspect_mask, offset, copies);
    runtime.UploadImage(&image, buffer, copies, num_copies, early);
}

vk_helpers_bytes_t TextureCache::WriteTiles(const ImageInfo& info, u32 num_mips) {
    StreamBuffer& stream = buffer_cache.GetStreamBuffer();
    vk_helpers_bytes_t where{};
    u8* const data =
        stream.Map(sizeof(vk_helpers_tiles_t), &where.offset, instance.UniformMinAlignment());
    ASSERT_MSG(data, "Failed to map the tiling parameters");
    vk_helpers_tiles_of(&info, num_mips, reinterpret_cast<vk_helpers_tiles_t*>(data));
    stream.Commit();
    where.buffer = stream.Handle();
    return where;
}

VkPipeline TextureCache::TilingPipeline(const ImageInfo& info, u32 way) {
    return runtime.HelperPipeline(
        vk_helpers_tiling_name(way, info.tile_mode, info.num_bits, info.num_samples));
}

const Buffer* TextureCache::DetileImage(const VideoCore::Buffer* in_buffer, u64 in_offset,
                                        const ImageInfo& info, u64* out_offset, bool early) {
    if (!info.props.is_tiled) {
        *out_offset = in_offset;
        return in_buffer;
    }

    const u32 num_mips = info.resources.levels;
    const vk_helpers_bytes_t tiles = WriteTiles(info, num_mips);

    const Vulkan::StagingBufferRef staging = runtime.GetStagingPool().Request(
        info.guest_size, MemoryType::DeviceLocal, 256, false, true);

    VkCommandBuffer cmdbuf;
    if (early) {
        runtime.EarlyScratchBarrier();
        cmdbuf = runtime.EarlyCommandBuffer();
    } else {
        scheduler.EndRendering();
        runtime.FlushBarriers();
        runtime.MarkUsed(in_buffer, in_offset, info.guest_size);
        cmdbuf = scheduler.CommandBuffer();
    }
    instance.Mark(cmdbuf, "detile: image at, size, mode|bits<<8|mips<<16, w|h<<16|d<<32",
                  info.guest_address, info.guest_size,
                  u64(info.tile_mode) | u64(info.num_bits) << 8 | u64(info.resources.levels) << 16,
                  u64(info.size.width) | u64(info.size.height) << 16 | u64(info.size.depth) << 32);
    const vk_helpers_bytes_t tiled = {in_buffer->Handle(), in_offset};
    const vk_helpers_bytes_t rows = {staging.buffer->Handle(), staging.offset};
    vk_helpers_tile(&runtime.Helpers(), cmdbuf, TilingPipeline(info, VK_HELPERS_UNTILE), &info,
                    &tiled, &rows, &tiles);

    if (!early) {
        runtime.AccessBuffer(staging.buffer, staging.offset, info.guest_size,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    }

    *out_offset = staging.offset;
    return staging.buffer;
}

bool TextureCache::DetileIntoImage(const VideoCore::Buffer* in_buffer, u64 in_offset, Image& image,
                                   bool early) {
    const ImageInfo& info = image.info;
    if (!info.props.is_tiled || info.props.is_block || info.props.is_depth ||
        info.props.has_stencil || info.num_samples != 1 || image.IsScaled()) {
        return false;
    }
    const bool volume = info.Type() == AmdGpu::ImageType::Color3D;
    if (!volume && info.Type() != AmdGpu::ImageType::Color2D &&
        info.Type() != AmdGpu::ImageType::Color1D) {
        return false;
    }
    // A texel is written as a uint of its whole width, into a view of the image of that width
    const VkFormat view_format = vk_helpers_texels(info.num_bits);
    if (view_format == VK_FORMAT_UNDEFINED ||
        !(runtime.Helpers().made_on.image_texels & VK_HELPERS_TEXELS(info.num_bits)) ||
        !(image.usage_flags & VK_IMAGE_USAGE_STORAGE_BIT) ||
        vk_format_block_size(info.pixel_format) * 8 != info.num_bits ||
        vk_format_block_size(image.backing->image.image_ci.format) * 8 != info.num_bits) {
        return false;
    }

    const u32 num_mips = info.resources.levels;
    const u32 num_layers = info.resources.layers;
    if (!early) {
        runtime.SetBackingSamples(&image, info.num_samples, false);
    }
    // A view of each mip, all its layers (cached on the image after the first time)
    VkImageView views[MAX_MIPS];
    for (u32 mip = 0; mip < num_mips; ++mip) {
        ImageViewInfo view_info;
        view_info.view_type = volume ? IR_IMAGE_3D : IR_IMAGE_2D_ARRAY;
        view_info.format = view_format;
        view_info.range.base.level = static_cast<u16>(mip);
        view_info.range.extent.levels = 1;
        view_info.range.extent.layers = static_cast<u16>(num_layers);
        view_info.is_storage = true;
        views[mip] = image.FindView(view_info, false).Handle();
    }

    const vk_helpers_bytes_t tiles = WriteTiles(info, num_mips);
    const VkPipeline pipeline =
        TilingPipeline(info, volume ? VK_HELPERS_UNTILE_VOLUME : VK_HELPERS_UNTILE_IMAGE);

    VkCommandBuffer cmdbuf;
    if (early) {
        runtime.EarlyTransit(&image, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
        cmdbuf = runtime.EarlyCommandBuffer();
    } else {
        scheduler.EndRendering();
        runtime.Transit(&image, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                        VK_ACCESS_2_SHADER_WRITE_BIT, nullptr);
        runtime.FlushBarriers();
        runtime.MarkUsed(in_buffer, in_offset, info.guest_size);
        cmdbuf = scheduler.CommandBuffer();
    }
    instance.Mark(cmdbuf, "detile into image: image at, size, mode|bits<<8|mips<<16, w|h<<16|d<<32",
                  info.guest_address, info.guest_size,
                  u64(info.tile_mode) | u64(info.num_bits) << 8 | u64(num_mips) << 16,
                  u64(info.size.width) | u64(info.size.height) << 16 | u64(info.size.depth) << 32);
    const vk_helpers_bytes_t tiled = {in_buffer->Handle(), in_offset};
    vk_helpers_untile_into(&runtime.Helpers(), cmdbuf, pipeline, &info, views, &tiled, &tiles);

    if (early) {
        runtime.EarlyImageDone(&image);
    }
    return true;
}

void TextureCache::TileImage(Image& in_image, VkBufferImageCopy* buffer_copies, u32 num_copies,
                             const VideoCore::Buffer* out_buffer, u64 out_offset) {
    const ImageInfo& info = in_image.info;
    if (!info.props.is_tiled) {
        for (u32 i = 0; i < num_copies; ++i) {
            buffer_copies[i].bufferOffset += out_offset;
        }
        runtime.DownloadImage(&in_image, out_buffer, buffer_copies, num_copies);
        return;
    }

    const u32 num_mips = num_copies;
    const vk_helpers_bytes_t tiles = WriteTiles(info, num_mips);

    const Vulkan::StagingBufferRef staging = runtime.GetStagingPool().Request(
        info.guest_size, MemoryType::DeviceLocal, 256, false, true);
    for (u32 i = 0; i < num_copies; ++i) {
        buffer_copies[i].bufferOffset += staging.offset;
    }

    runtime.DownloadImage(&in_image, staging.buffer, buffer_copies, num_copies);
    runtime.FlushBarriers();

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    instance.Mark(cmdbuf, "tile: image at, size, mode|bits<<8|mips<<16, w|h<<16|d<<32",
                  info.guest_address, info.guest_size,
                  u64(info.tile_mode) | u64(info.num_bits) << 8 | u64(num_mips) << 16,
                  u64(info.size.width) | u64(info.size.height) << 16 | u64(info.size.depth) << 32);
    const vk_helpers_bytes_t tiled = {out_buffer->Handle(), out_offset};
    const vk_helpers_bytes_t rows = {staging.buffer->Handle(), staging.offset};
    vk_helpers_tile(&runtime.Helpers(), cmdbuf, TilingPipeline(info, VK_HELPERS_TILE), &info,
                    &tiled, &rows, &tiles);

    runtime.AccessBuffer(staging.buffer, staging.offset, info.guest_size,
                         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    runtime.AccessBuffer(out_buffer, out_offset, info.guest_size,
                         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
}

VkSampler TextureCache::GetSampler(const AmdGpu::Sampler& sharp,
                                   AmdGpu::BorderColorBuffer border_color_base, const bool is_depth,
                                   const float more_bias) {
    // Compare and plain uses of one S# need separate samplers.
    u64 hash = HashCombine(xxh3_64(&sharp, sizeof(sharp), 0), is_depth);
    if (more_bias != 0.0f) [[unlikely]] {
        hash = HashCombine(hash, u64(Common::BitCast<u32>(more_bias)));
    }
    bool new_sampler = false;
    SamplerId* id = static_cast<SamplerId*>(u64_map_insert(&samplers, hash, &new_sampler));
    if (new_sampler) {
        *id = slot_samplers.Insert(instance, sharp, border_color_base, is_depth, more_bias);
        Sampler& sampler = slot_samplers[*id];
        sampler.hash = hash;
        sampler_lru_cache.Insert(sampler, gc_tick);
    }

    Sampler& sampler = slot_samplers[*id];
    sampler_lru_cache.Touch(sampler, gc_tick);
    return sampler.Handle();
}

void TextureCache::RegisterImage(ImageId image_id) {
    ++image_generation;
    Image& image = slot_images[image_id];
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered),
               "Trying to register an already registered image");
    image.flags |= ImageFlagBits::Registered;
    image.memory_usage_counter = &total_used_memory;
    total_used_memory += Common::AlignUp(image.SizeBytes(), 1024);
    image_lru_cache.Insert(image, gc_tick);
    const ImageInfo& info = image.info;
    ASSERT_MSG((info.guest_address & 0xff) == 0, "Trying to register an unaligned image");
    const bool has_place =
        info.guest_size == 0 ||
        image_places_add(&image_places, info.guest_address, info.guest_size, image_id.index) != 0;
    ASSERT_MSG(has_place, "No room for an image at 0x%" PRIx64 " of 0x%x bytes", info.guest_address,
               info.guest_size);
}

void TextureCache::UnregisterImage(ImageId image_id) {
    ++image_generation;
    Image& image = slot_images[image_id];
    ASSERT_MSG(True(image.flags & ImageFlagBits::Registered),
               "Trying to unregister an already unregistered image");
    image.flags &= ~ImageFlagBits::Registered;
    image.memory_usage_counter = nullptr;
    image_lru_cache.Free(image);
    total_used_memory -= Common::AlignUp(image.SizeBytes(), 1024);
    const bool had_place = image.info.guest_size == 0 ||
                           image_places_remove(&image_places, image.info.guest_address,
                                               image.info.guest_size, image_id.index) != 0;
    ASSERT_MSG(had_place, "An image dropped was not at its place: 0x%" PRIx64,
               image.info.guest_address);
}

void TextureCache::TrackImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    if (False(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    image_watch_begin(&image.watch, &watch_host);
}

void TextureCache::GarbageCollectImages() {
    u64 used = total_used_memory;
    if (instance.CanReportMemoryUsage()) {
        const Vulkan::Instance::DeviceMemory memory = instance.GetDeviceMemory();
        image_budget_of_memory(&memory_budget, memory.total);
        used = image_budget_used(memory.taken, memory.slack, leaving_memory);
    }
    ImageId begun[EVICTIONS_MAX];
    u32 num_begun = 0;
    u32 num_gone = 0;
    image_lru_cache.ForEachItemBelow(gc_tick, [&](Image& image) {
        // Those that go change what there is left
        const u32 rule =
            Common::Max(image_budget_rule(&memory_budget, evictions_memory_after(&evictions, used)),
                        Common::Max(image_budget_rule(&image_budget, slot_images.Size()),
                                    image_budget_rule(&view_budget, slot_image_views.Size())));
        const image_budget_content_t content = !image.HasGpuValidData() ? IMAGE_BUDGET_NOTHING
                                               : image.CanBeDownloaded() && !image.IsScaled()
                                                   ? IMAGE_BUDGET_READABLE
                                                   : IMAGE_BUDGET_LOST;
        const ImageId image_id = slot_images.GetSlotId(image);
        const u64 size = Common::AlignUp(image.SizeBytes(), 1024);
        switch (image_budget_next(rule, gc_tick - image.tick, num_gone, content)) {
        case IMAGE_BUDGET_STOP:
            return true;
        case IMAGE_BUDGET_KEEP:
            return false;
        case IMAGE_BUDGET_READ_BACK:
            // It stays as it is until the game's memory has it, and nothing waits for that
            if (evictions_begin(&evictions, image_id.index, image.image_uid, image.tick, size,
                                image.has_buffer_over ? EVICTION_COMPARE : EVICTION_READ_BACK)) {
                begun[num_begun++] = image_id;
                ++num_gone;
            }
            return false;
        case IMAGE_BUDGET_LET_GO:
            if (!evictions_has(&evictions, image.image_uid)) {
                // (else written since it was begun: freed once that has landed)
                FreeImage(image_id);
                used -= Common::Min(used, size);
                ++num_gone;
            }
            return false;
        }
        return false;
    });
    for (u32 i = 0; i < num_begun; ++i) {
        ReadBackEvicted(begun[i], slot_images[begun[i]].has_buffer_over);
    }
}

void TextureCache::ReadBackEvicted(ImageId image_id, bool compare) {
    Image& image = slot_images[image_id];
    const VAddr image_addr = image.info.guest_address;
    // A write of the game's to any of its memory has to be seen: it then waits for what is
    // landing there, and the image is no longer what is newest
    TrackImage(image_id);
    if (image_watch_is_written(&image.watch)) {
        // It no longer has what is newest: nothing is read back over what the CPU wrote, and it is
        // kept
    } else if (compare) {
        NoteMemory(image);
        buffer_cache.ReadMemory(image_addr, image.info.guest_size, false, true, true);
    } else if (!image.IsScaled()) {
        buffer_cache.ReadEdgeImagePages(image);
        ImageLanding landing;
        if (RecordDownload(image_id, true, true, &landing)) {
            scheduler.DeferOperation([this, landing] { Land(landing); });
        }
    }
    // After what lands it, which was deferred before this
    scheduler.DeferOperation([this, uid = image.image_uid] { evictions_landed(&evictions, uid); });
}

void TextureCache::ContinueEvictions() {
    if (evictions.num_live == 0) {
        return;
    }
    for (eviction_t& entry : evictions.entries) {
        if (entry.stage == EVICTION_FREE || !entry.is_landed) {
            continue;
        }
        const ImageId image_id{entry.image_index};
        const Image& image = slot_images[image_id];
        const VAddr image_addr = image.info.guest_address;
        const u32 image_size = image.info.guest_size;
        eviction_look_t look;
        look.used_at = image.tick;
        look.is_there =
            True(image.flags & ImageFlagBits::Registered) && image.HasGpuValidData() ? 1 : 0;
        look.has_newer_buffer = buffer_cache.IsRangeGpuWritten(image_addr, image_size) ? 1 : 0;
        switch (evictions_step(&entry, &look)) {
        case EVICTION_STEP_WAIT:
            break;
        case EVICTION_STEP_KEEP:
            evictions_end(&evictions, entry.eviction_uid);
            break;
        case EVICTION_STEP_COMPARE:
            if (image.memory_hash == HashBackingMemory(image_addr, image_size)) {
                evictions_next(&entry);
                ReadBackEvicted(image_id, false);
                break;
            }
            // What the buffer had is newer, and the memory has it now
            [[fallthrough]];
        case EVICTION_STEP_LET_GO:
            evictions_end(&evictions, entry.eviction_uid);
            FreeImage(image_id);
            break;
        }
    }
}

void TextureCache::GarbageCollectSamplers() {
    u32 num_gone = 0;
    sampler_lru_cache.ForEachItemBelow(gc_tick, [&](Sampler& sampler) {
        const u32 rule = image_budget_rule(&sampler_budget, samplers.count);
        if (rule == 0 || image_budget_next(rule, gc_tick - sampler.tick, num_gone,
                                           IMAGE_BUDGET_NOTHING) != IMAGE_BUDGET_LET_GO) {
            return true;
        }
        ++num_gone;
        sampler_lru_cache.Free(sampler);
        u64_map_erase(&samplers, sampler.hash);
        // The GPU may be drawing with it
        scheduler.DeferOperation(
            [this, id = slot_samplers.GetSlotId(sampler)] { slot_samplers.Erase(id); });
        return false;
    });
}

Image* TextureCache::DepthBufferAt(VAddr address, u32 width, u32 height) {
    Image* found = nullptr;
    ForEachImageWithAddress(address, [&](ImageId, Image& image) {
        if (image.info.guest_address != address || image.info.size.width != width ||
            image.info.size.height != height || !image.HasGpuValidData() ||
            (image.aspect_mask & VK_IMAGE_ASPECT_DEPTH_BIT) == 0) {
            return;
        }
        if (!found || image.tick_accessed_last > found->tick_accessed_last) {
            found = &image;
        }
    });
    return found;
}

void TextureCache::RescaleTargets() {
    const u32 width = static_cast<u32>(retro_atomic_load_seq_cst_int(&render_width));
    if (width != render_width_announced) {
        // At the next frame: the shaders that count in pixels are ones that know by then, which
        // do at the game's own size too
        render_width_announced = width;
        return;
    }
    if (width == render_width_applied && frame_extent.width == frame_width_applied) {
        return;
    }
    render_width_applied = width;
    frame_width_applied = frame_extent.width;
    // Those of the frame made at its own size are made smaller when the game next draws into
    // them (FindImage); of another scale none may be left, as the shaders are told of one.
    Common::SmallVector<ImageId, 32> stale;
    image_lru_cache.ForEachItemBelow(gc_tick, [&](Image& image) {
        if (image.IsScaled() &&
            (image.scale_num != width || image.scale_den != frame_extent.width ||
             !IsMadeSmaller(image.info))) {
            stale.push_back(slot_images.GetSlotId(image));
        }
    });
    for (const ImageId image_id : stale) {
        if (IsMadeSmaller(slot_images[image_id].info)) {
            ScaleImage(image_id, width, frame_extent.width);
        } else {
            ScaleImage(image_id, 1, 1);
        }
    }
    LOG_INFO(Render_Vulkan, "Render width %u: %u targets made at another scale", width,
             static_cast<u32>(stale.size()));
}

void TextureCache::RunGarbageCollector() {
    ContinueEvictions();
    // Once a frame; and where no picture is shown for long, now and then all the same
    if (collected_frame == draw_frame && ++uncollected_submits < 64) {
        return;
    }
    collected_frame = draw_frame;
    uncollected_submits = 0;
    GarbageCollectImages();
    GarbageCollectSamplers();
    ++gc_tick;
}

void TextureCache::TouchImage(Image& image) {
    image_lru_cache.Touch(image, gc_tick);
    image.frame_accessed_last = draw_frame;

    // Image is still valid
    image.has_buffer_over = false;
    image.memory_hash = 0;
}

void TextureCache::DeleteImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(!image_watch_is_on(&image.watch), "Image was not untracked");
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered), "Image was not unregistered");

    // Remove any registered meta areas.
    const image_shape_meta_t& meta_info = image.info.meta_info;
    if (meta_info.cmask_addr) {
        UnregisterMeta(meta_info.cmask_addr, image.image_uid);
    }
    if (meta_info.fmask_addr) {
        UnregisterMeta(meta_info.fmask_addr, image.image_uid);
    }
    if (meta_info.htile_addr) {
        UnregisterMeta(meta_info.htile_addr, image.image_uid);
    }

    download_images_combiner.Run([&] { u64_map_erase(&download_images, image_id.index); });

    // Reclaim image and any image views it references.
    const u64 size = Common::AlignUp(image.SizeBytes(), 1024);
    leaving_memory += size;
    scheduler.DeferOperation([this, image_id, size] {
        leaving_memory -= size;
        Image& image = slot_images[image_id];
        for (Image::BackingImage& backing : image.backing_images) {
            for (const ImageViewId image_view_id : backing.image_view_ids) {
                slot_image_views.Erase(image_view_id);
            }
        }
        evictions_end(&evictions, image.image_uid);
        slot_images.Erase(image_id);
    });
}

} // namespace VideoCore
