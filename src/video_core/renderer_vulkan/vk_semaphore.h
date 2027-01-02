// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_timeline.h"

namespace Vulkan {

class Instance;
class Scheduler;

/// The timeline the renderer's work goes by (vk_timeline.h), and what is done when the device
/// turns out to be lost
class Semaphore {
public:
    explicit Semaphore(const Instance& instance_);
    ~Semaphore();

    [[nodiscard]] u64 CurrentTick() const noexcept {
        return vk_timeline_current_tick(&timeline);
    }

    [[nodiscard]] u64 KnownGpuTick() const noexcept {
        return vk_timeline_gpu_tick(&timeline);
    }

    [[nodiscard]] bool IsFree(u64 tick) const noexcept {
        return vk_timeline_is_free(&timeline, tick) != 0;
    }

    [[nodiscard]] u64 NextTick() noexcept {
        return vk_timeline_next_tick(&timeline);
    }

    [[nodiscard]] VkSemaphore Handle() const noexcept {
        return timeline.semaphore;
    }

    /// The timeline itself, for what is written in C
    [[nodiscard]] vk_timeline_t* Timeline() noexcept {
        return &timeline;
    }

    /// Refresh the known GPU tick
    void Refresh();

    /// Waits for a tick to be hit on the GPU
    void Wait(u64 tick);

    /// Ends the core where @result says a wait or a question to the GPU failed
    void Check(VkResult result, const char* what) const;

protected:
    const Instance& instance;
    vk_timeline_t timeline;
};

} // namespace Vulkan
