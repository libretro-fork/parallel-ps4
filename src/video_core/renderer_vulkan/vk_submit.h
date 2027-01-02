/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_SUBMIT_H
#define VK_SUBMIT_H

/* What the scheduler hands the device's queue: the sessions recorded since
 * the last submission, each a command buffer with, in front of it, one for
 * the uploads it needs; and the submission itself, with the semaphores it
 * waits for and signals. Vulkan's functions come from the caller. */

#include <stdint.h>

#include <retro_inline.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vk_submit_fns {
    PFN_vkBeginCommandBuffer begin;
    PFN_vkEndCommandBuffer end;
    PFN_vkQueueSubmit submit;
} vk_submit_fns_t;

/* --- The semaphores and fence of a submission --- */

#define VK_SUBMIT_SEMAPHORES 4u

typedef struct vk_submit {
    VkSemaphore wait_semas[VK_SUBMIT_SEMAPHORES];
    uint64_t wait_ticks[VK_SUBMIT_SEMAPHORES];
    VkSemaphore signal_semas[VK_SUBMIT_SEMAPHORES];
    uint64_t signal_ticks[VK_SUBMIT_SEMAPHORES];
    VkFence fence;
    uint32_t num_wait_semas;
    uint32_t num_signal_semas;
} vk_submit_t;

/* The submission waits for @semaphore to reach @tick (any value for one that
 * is not a timeline). Returns 0 where there is no room for another. */
static INLINE int vk_submit_add_wait(vk_submit_t* submit, VkSemaphore semaphore, uint64_t tick) {
    if (submit->num_wait_semas >= VK_SUBMIT_SEMAPHORES) {
        return 0;
    }
    submit->wait_semas[submit->num_wait_semas] = semaphore;
    submit->wait_ticks[submit->num_wait_semas++] = tick;
    return 1;
}

/* The submission sets @semaphore to @tick when it is done */
static INLINE int vk_submit_add_signal(vk_submit_t* submit, VkSemaphore semaphore, uint64_t tick) {
    if (submit->num_signal_semas >= VK_SUBMIT_SEMAPHORES) {
        return 0;
    }
    submit->signal_semas[submit->num_signal_semas] = semaphore;
    submit->signal_ticks[submit->num_signal_semas++] = tick;
    return 1;
}

/* --- The sessions of a submission --- */

typedef struct vk_session {
    /* VK_NULL_HANDLE until an upload is wanted */
    VkCommandBuffer upload;
    VkCommandBuffer primary;
} vk_session_t;

typedef struct vk_sessions {
    /* The last is the one being recorded */
    vk_session_t* sessions;
    uint32_t count;
    uint32_t capacity;
    /* The command buffers of a submission, two a session, with the sessions' room */
    VkCommandBuffer* buffers;
} vk_sessions_t;

/* Room for @capacity sessions, doubled past it. Returns 0 without memory. */
int vk_sessions_init(vk_sessions_t* sessions, uint32_t capacity);
void vk_sessions_free(vk_sessions_t* sessions);
/* A new session, with no command buffers yet, behind the others: null without
 * memory for it */
vk_session_t* vk_sessions_add(vk_sessions_t* sessions);
/* The session being recorded; null where there is none */
static INLINE vk_session_t* vk_sessions_current(const vk_sessions_t* sessions) {
    return sessions->count ? &sessions->sessions[sessions->count - 1] : 0;
}
/* The command buffers of all the sessions in the order they run, each
 * session's uploads before it, in sessions->buffers: how many. No session is
 * left. */
uint32_t vk_sessions_gather(vk_sessions_t* sessions);

/* --- The calls --- */

/* Begins @cmdbuf for one submission */
VkResult vk_submit_begin(const vk_submit_fns_t* fns, VkCommandBuffer cmdbuf);
/* Ends the command buffers of @session. Returns the first failure. */
VkResult vk_submit_end(const vk_submit_fns_t* fns, const vk_session_t* session);
/* Hands @buffers to @queue in one submission with the semaphores and fence of
 * @submit; every semaphore is waited for at every stage */
VkResult vk_submit_queue(const vk_submit_fns_t* fns, VkQueue queue, const vk_submit_t* submit,
                         const VkCommandBuffer* buffers, uint32_t buffer_count);

#ifdef __cplusplus
}
#endif

#endif /* VK_SUBMIT_H */
