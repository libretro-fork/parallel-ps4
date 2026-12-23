// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

/// The images the presenter draws each finished frame into, taken in turn. The libretro core
/// has no surface to present to: the frontend draws from these (shared with it on the GPU), or
/// the presenter reads each back for it.
class OutputImages {
public:
    /// How many there are when they are not shared with the frontend
    static constexpr u32 OffscreenCount = 3;
    /// The most there can be (as many as the frontend shares)
    static constexpr u32 MaxCount = 6;

    explicit OutputImages(const Instance& instance);
    ~OutputImages();

    OutputImages(const OutputImages&) = delete;
    OutputImages& operator=(const OutputImages&) = delete;

    /// Makes the images @width by @height. Those the frontend has are kept: it was sent them
    /// once, and draws from them. Images made before are destroyed once @scheduler's GPU work
    /// so far is done, as it is what last drew into them.
    void Create(u32 width, u32 height, Scheduler& scheduler);

    /// Whether they have been made
    bool Made() const {
        return count != 0;
    }

    /// Takes the next image to draw the frame into
    void Acquire();

    VkImage Image() const {
        return images[index];
    }

    VkImageView ImageView() const {
        return views[index];
    }

    VkFormat Format() const {
        return format;
    }

    VkExtent2D Extent() const {
        return extent;
    }

    u32 Count() const {
        return count;
    }

    /// Which of them the frame is drawn into
    u32 Index() const {
        return index;
    }

    /// What the frontend's temporal upscaler is handed beside each picture, when the images
    /// are shared and were made while frames are drawn for it: a depth image (one float a
    /// pixel) and an image of motion vectors (two half floats), of the picture's size
    static constexpr VkFormat DepthFormat = VK_FORMAT_R32_SFLOAT;
    static constexpr VkFormat MotionFormat = VK_FORMAT_R16G16_SFLOAT;
    bool HasInputs() const {
        return has_inputs;
    }
    VkImage DepthImage() const {
        return input_images[0][index];
    }
    VkImage MotionImage() const {
        return input_images[1][index];
    }

    /// Whether the images are Direct3D 12's, which another API reads: a finished one is
    /// released to it (Presenter::Present)
    bool IsDirect3D12() const {
        return is_direct3d12;
    }

    /// The frame's generation in the image shared with the frontend (Libretro::AcquireImage)
    int Generation() const {
        return generation;
    }

private:
    /// What the images were, to destroy once the GPU is done with them
    struct Set {
        VkImage images[MaxCount];
        VkImageView views[MaxCount];
        VkDeviceMemory memory[MaxCount];
        VkImage input_images[2][MaxCount];
        VkImageView input_views[2][MaxCount];
        VkDeviceMemory input_memory[2][MaxCount];
        u32 count;
        bool has_inputs;
    };

    /// Destroys the images, views and memory of @set
    static void DestroySet(VkDevice device, const Set& set);

    /// The images as a set, and none left here
    Set Take();

    /// Makes the image views and names the images
    void CreateViews();

    /// Makes images of the device's own memory
    void CreateOffscreenImages();

    /// Makes them of exportable memory and sends them to the frontend, when the picture is to
    /// be handed over on the GPU. False when that cannot be done: the images are then to be
    /// made the plain way
    bool CreateSharedImages();

    /// The same for a frontend that draws with Direct3D 12: images of its own kind, made on its
    /// adapter and opened in this device (d3d12_lent_images.h)
    bool CreateDirect3D12Images();

    /// Makes @image from @image_ci on device-local memory of its own (@image_memory), the
    /// allocation chained to @allocate_next, its size into *@out_size. False when that
    /// cannot be done.
    bool CreateImage(VkImage& image, VkDeviceMemory& image_memory,
                     const VkImageCreateInfo& image_ci, const void* allocate_next,
                     VkDeviceSize* out_size);

    const Instance& instance;
    VkDevice device;
    VkFormat format;
    VkExtent2D extent{};
    VkImage images[MaxCount]{};
    VkImageView views[MaxCount]{};
    VkDeviceMemory memory[MaxCount]{};
    /// The depth images and the images of motion vectors, when the set has them
    VkImage input_images[2][MaxCount]{};
    VkImageView input_views[2][MaxCount]{};
    VkDeviceMemory input_memory[2][MaxCount]{};
    bool has_inputs = false;
    bool is_direct3d12 = false;
    u32 count = 0;
    u32 index = 0;
    int generation = 0;
    /// The memory type the images are made in, the same for each (the frontend is told it)
    u32 memory_type = ~0u;
};

} // namespace Vulkan
