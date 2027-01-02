/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_submit.h"

int vk_sessions_init(vk_sessions_t* sessions, uint32_t capacity) {
    sessions->count = 0;
    sessions->capacity = 0;
    sessions->sessions = (vk_session_t*)malloc(capacity * sizeof(vk_session_t));
    sessions->buffers = (VkCommandBuffer*)malloc(capacity * 2 * sizeof(VkCommandBuffer));
    if (!sessions->sessions || !sessions->buffers || capacity == 0) {
        vk_sessions_free(sessions);
        return 0;
    }
    sessions->capacity = capacity;
    return 1;
}

void vk_sessions_free(vk_sessions_t* sessions) {
    free(sessions->sessions);
    free(sessions->buffers);
    sessions->sessions = 0;
    sessions->buffers = 0;
    sessions->count = 0;
    sessions->capacity = 0;
}

vk_session_t* vk_sessions_add(vk_sessions_t* sessions) {
    vk_session_t* session;

    if (sessions->count == sessions->capacity) {
        const uint32_t capacity = sessions->capacity * 2;
        vk_session_t* const grown =
            (vk_session_t*)realloc(sessions->sessions, capacity * sizeof(vk_session_t));
        VkCommandBuffer* grown_buffers;

        if (!grown) {
            return 0;
        }
        sessions->sessions = grown;
        grown_buffers =
            (VkCommandBuffer*)realloc(sessions->buffers, capacity * 2 * sizeof(VkCommandBuffer));
        if (!grown_buffers) {
            return 0;
        }
        sessions->buffers = grown_buffers;
        sessions->capacity = capacity;
    }
    session = &sessions->sessions[sessions->count++];
    session->upload = VK_NULL_HANDLE;
    session->primary = VK_NULL_HANDLE;
    return session;
}

uint32_t vk_sessions_gather(vk_sessions_t* sessions) {
    uint32_t count = 0;
    uint32_t i;

    for (i = 0; i < sessions->count; i++) {
        if (sessions->sessions[i].upload != VK_NULL_HANDLE) {
            sessions->buffers[count++] = sessions->sessions[i].upload;
        }
        sessions->buffers[count++] = sessions->sessions[i].primary;
    }
    sessions->count = 0;
    return count;
}

VkResult vk_submit_begin(const vk_submit_fns_t* fns, VkCommandBuffer cmdbuf) {
    VkCommandBufferBeginInfo info;

    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return fns->begin(cmdbuf, &info);
}

VkResult vk_submit_end(const vk_submit_fns_t* fns, const vk_session_t* session) {
    VkResult result = VK_SUCCESS;
    VkResult primary_result;

    if (session->upload != VK_NULL_HANDLE) {
        result = fns->end(session->upload);
    }
    primary_result = fns->end(session->primary);
    return result != VK_SUCCESS ? result : primary_result;
}

VkResult vk_submit_queue(const vk_submit_fns_t* fns, VkQueue queue, const vk_submit_t* submit,
                         const VkCommandBuffer* buffers, uint32_t buffer_count) {
    VkPipelineStageFlags wait_stages[VK_SUBMIT_SEMAPHORES];
    VkTimelineSemaphoreSubmitInfo timeline_info;
    VkSubmitInfo info;
    uint32_t i;

    for (i = 0; i < VK_SUBMIT_SEMAPHORES; i++) {
        wait_stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    }
    memset(&timeline_info, 0, sizeof(timeline_info));
    timeline_info.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timeline_info.waitSemaphoreValueCount = submit->num_wait_semas;
    timeline_info.pWaitSemaphoreValues = submit->wait_ticks;
    timeline_info.signalSemaphoreValueCount = submit->num_signal_semas;
    timeline_info.pSignalSemaphoreValues = submit->signal_ticks;

    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    info.pNext = &timeline_info;
    info.waitSemaphoreCount = submit->num_wait_semas;
    info.pWaitSemaphores = submit->wait_semas;
    info.pWaitDstStageMask = wait_stages;
    info.commandBufferCount = buffer_count;
    info.pCommandBuffers = buffers;
    info.signalSemaphoreCount = submit->num_signal_semas;
    info.pSignalSemaphores = submit->signal_semas;
    return fns->submit(queue, 1, &info, submit->fence);
}
