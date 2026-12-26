// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string.h>

#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/texture_cache/sampler.h"
#include "video_core/texture_cache/view_shape.h"

namespace VideoCore {

Sampler::Sampler(const Vulkan::Instance& instance, const AmdGpu::Sampler& sampler,
                 const AmdGpu::BorderColorBuffer border_color_base, const bool is_depth,
                 const float more_bias) {
    const sampler_shape_limits_t limits = {
        .most_anisotropy =
            instance.IsAnisotropicFilteringSupported() ? instance.MaxSamplerAnisotropy() : 0.f,
        .most_bias = instance.MaxSamplerLodBias(),
        .has_custom_border = instance.IsCustomBorderColorSupported(),
    };
    u32 words[sizeof(sampler) / sizeof(u32)];
    memcpy(words, &sampler, sizeof(words));
    sampler_shape_ask_t ask;
    if (!sampler_shape_ask(words, border_color_base.Address<const float*>(), is_depth, more_bias,
                           &limits, &ask)) {
        LOG_WARNING(Render_Vulkan, "Custom border color is not supported, falling back to black");
    }

    device = instance.GetDevice();
    const VkResult result = vkCreateSampler(device, &ask.create, nullptr, &handle);
    ASSERT_MSG(result == VK_SUCCESS, "Failed to create sampler: %s", Vulkan::ResultName(result));
}

Sampler::~Sampler() {
    if (handle != VK_NULL_HANDLE) {
        vkDestroySampler(device, handle, nullptr);
    }
}

Sampler::Sampler(Sampler&& other) noexcept
    : Common::LRUNode<>(static_cast<Common::LRUNode<>&&>(other)), hash{other.hash},
      device{other.device}, handle{other.handle} {
    other.handle = VK_NULL_HANDLE;
}

Sampler& Sampler::operator=(Sampler&& other) noexcept {
    if (this != &other) {
        if (handle != VK_NULL_HANDLE) {
            vkDestroySampler(device, handle, nullptr);
        }
        Common::LRUNode<>::operator=(static_cast<Common::LRUNode<>&&>(other));
        hash = other.hash;
        device = other.device;
        handle = other.handle;
        other.handle = VK_NULL_HANDLE;
    }
    return *this;
}

} // namespace VideoCore
