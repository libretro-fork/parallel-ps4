/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The sessions of a submission and the submission itself (vk_submit.h), with
 * a queue made up: what Vulkan is handed is looked at. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_submit.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("vk_submit_test: line %d: %s\n", __LINE__, #what);                              \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define HANDLE(type, number) ((type)(size_t)(number))

static VkCommandBuffer test_begun[8];
static int test_begun_count;
static VkCommandBufferUsageFlags test_begin_flags;
static VkCommandBuffer test_ended[8];
static int test_ended_count;
static VkCommandBuffer test_end_fails;
static VkResult test_submit_result;

static VkQueue test_queue;
static VkFence test_fence;
static uint32_t test_buffer_count;
static VkCommandBuffer test_buffers[16];
static uint32_t test_wait_count, test_signal_count;
static VkSemaphore test_waits[4], test_signals[4];
static uint64_t test_wait_ticks[4], test_signal_ticks[4];
static VkPipelineStageFlags test_wait_stages[4];

static VKAPI_ATTR VkResult VKAPI_CALL test_begin(VkCommandBuffer cmdbuf,
                                                 const VkCommandBufferBeginInfo* info) {
    CHECK(info->sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    CHECK(info->pNext == 0 && info->pInheritanceInfo == 0);
    test_begin_flags = info->flags;
    test_begun[test_begun_count++ & 7] = cmdbuf;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL test_end(VkCommandBuffer cmdbuf) {
    test_ended[test_ended_count++ & 7] = cmdbuf;
    return cmdbuf == test_end_fails ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL test_submit(VkQueue queue, uint32_t count,
                                                  const VkSubmitInfo* infos, VkFence fence) {
    const VkTimelineSemaphoreSubmitInfo* const timeline =
        (const VkTimelineSemaphoreSubmitInfo*)infos[0].pNext;
    uint32_t i;

    CHECK(count == 1);
    CHECK(infos[0].sType == VK_STRUCTURE_TYPE_SUBMIT_INFO);
    CHECK(timeline && timeline->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO);
    CHECK(timeline && timeline->pNext == 0);
    /* As many values as semaphores, which Vulkan wants where one is a timeline */
    CHECK(timeline && timeline->waitSemaphoreValueCount == infos[0].waitSemaphoreCount);
    CHECK(timeline && timeline->signalSemaphoreValueCount == infos[0].signalSemaphoreCount);
    test_queue = queue;
    test_fence = fence;
    test_buffer_count = infos[0].commandBufferCount;
    for (i = 0; i < infos[0].commandBufferCount && i < 16; i++) {
        test_buffers[i] = infos[0].pCommandBuffers[i];
    }
    test_wait_count = infos[0].waitSemaphoreCount;
    for (i = 0; i < infos[0].waitSemaphoreCount && i < 4; i++) {
        test_waits[i] = infos[0].pWaitSemaphores[i];
        test_wait_stages[i] = infos[0].pWaitDstStageMask[i];
        test_wait_ticks[i] = timeline ? timeline->pWaitSemaphoreValues[i] : 0;
    }
    test_signal_count = infos[0].signalSemaphoreCount;
    for (i = 0; i < infos[0].signalSemaphoreCount && i < 4; i++) {
        test_signals[i] = infos[0].pSignalSemaphores[i];
        test_signal_ticks[i] = timeline ? timeline->pSignalSemaphoreValues[i] : 0;
    }
    return test_submit_result;
}

static vk_submit_fns_t test_fns(void) {
    vk_submit_fns_t fns;

    fns.begin = test_begin;
    fns.end = test_end;
    fns.submit = test_submit;
    return fns;
}

static void test_semaphores(void) {
    vk_submit_t submit;
    uint32_t i;

    memset(&submit, 0, sizeof(submit));
    CHECK(vk_submit_add_wait(&submit, HANDLE(VkSemaphore, 11), 7));
    CHECK(vk_submit_add_signal(&submit, HANDLE(VkSemaphore, 12), 8));
    CHECK(submit.num_wait_semas == 1 && submit.num_signal_semas == 1);
    CHECK(submit.wait_semas[0] == HANDLE(VkSemaphore, 11) && submit.wait_ticks[0] == 7);
    CHECK(submit.signal_semas[0] == HANDLE(VkSemaphore, 12) && submit.signal_ticks[0] == 8);
    /* No more than there is room for */
    for (i = 1; i < VK_SUBMIT_SEMAPHORES; i++) {
        CHECK(vk_submit_add_wait(&submit, HANDLE(VkSemaphore, 20 + i), i));
        CHECK(vk_submit_add_signal(&submit, HANDLE(VkSemaphore, 30 + i), i));
    }
    CHECK(!vk_submit_add_wait(&submit, HANDLE(VkSemaphore, 99), 1));
    CHECK(!vk_submit_add_signal(&submit, HANDLE(VkSemaphore, 99), 1));
    CHECK(submit.num_wait_semas == VK_SUBMIT_SEMAPHORES);
    CHECK(submit.num_signal_semas == VK_SUBMIT_SEMAPHORES);
    CHECK(submit.wait_semas[VK_SUBMIT_SEMAPHORES - 1] == HANDLE(VkSemaphore, 23));
}

static void test_sessions(void) {
    vk_sessions_t sessions;
    vk_session_t* session;
    uint32_t i;

    CHECK(!vk_sessions_init(&sessions, 0));
    CHECK(vk_sessions_init(&sessions, 2));
    CHECK(vk_sessions_current(&sessions) == 0);
    CHECK(vk_sessions_gather(&sessions) == 0);

    /* A session begins with no command buffers, and is the current one */
    session = vk_sessions_add(&sessions);
    CHECK(session && session == vk_sessions_current(&sessions));
    CHECK(session->upload == VK_NULL_HANDLE && session->primary == VK_NULL_HANDLE);
    session->primary = HANDLE(VkCommandBuffer, 0x10);
    session = vk_sessions_add(&sessions);
    session->primary = HANDLE(VkCommandBuffer, 0x20);
    session->upload = HANDLE(VkCommandBuffer, 0x21);
    /* Past the room made at the start */
    for (i = 2; i < 9; i++) {
        session = vk_sessions_add(&sessions);
        CHECK(session != 0 && session->upload == VK_NULL_HANDLE);
        session->primary = HANDLE(VkCommandBuffer, 0x10 * (i + 1));
    }
    CHECK(sessions.count == 9 && sessions.capacity == 16);
    CHECK(sessions.sessions[0].primary == HANDLE(VkCommandBuffer, 0x10));
    CHECK(sessions.sessions[1].upload == HANDLE(VkCommandBuffer, 0x21));
    CHECK(vk_sessions_current(&sessions)->primary == HANDLE(VkCommandBuffer, 0x90));

    /* In the order they run: a session's uploads before it */
    CHECK(vk_sessions_gather(&sessions) == 10);
    CHECK(sessions.buffers[0] == HANDLE(VkCommandBuffer, 0x10));
    CHECK(sessions.buffers[1] == HANDLE(VkCommandBuffer, 0x21));
    CHECK(sessions.buffers[2] == HANDLE(VkCommandBuffer, 0x20));
    CHECK(sessions.buffers[3] == HANDLE(VkCommandBuffer, 0x30));
    CHECK(sessions.buffers[9] == HANDLE(VkCommandBuffer, 0x90));
    CHECK(sessions.count == 0 && vk_sessions_current(&sessions) == 0);
    /* The next session is a fresh one */
    session = vk_sessions_add(&sessions);
    CHECK(session->upload == VK_NULL_HANDLE && session->primary == VK_NULL_HANDLE);

    vk_sessions_free(&sessions);
    vk_sessions_free(&sessions);
}

static void test_calls(void) {
    const vk_submit_fns_t fns = test_fns();
    vk_session_t session;
    vk_submit_t submit;
    VkCommandBuffer buffers[3];

    CHECK(vk_submit_begin(&fns, HANDLE(VkCommandBuffer, 0x10)) == VK_SUCCESS);
    CHECK(test_begun_count == 1 && test_begun[0] == HANDLE(VkCommandBuffer, 0x10));
    CHECK(test_begin_flags == VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);

    /* A session without uploads ends one command buffer, one with them two */
    session.upload = VK_NULL_HANDLE;
    session.primary = HANDLE(VkCommandBuffer, 0x10);
    CHECK(vk_submit_end(&fns, &session) == VK_SUCCESS);
    CHECK(test_ended_count == 1 && test_ended[0] == HANDLE(VkCommandBuffer, 0x10));
    session.upload = HANDLE(VkCommandBuffer, 0x11);
    CHECK(vk_submit_end(&fns, &session) == VK_SUCCESS);
    CHECK(test_ended_count == 3);
    CHECK(test_ended[1] == HANDLE(VkCommandBuffer, 0x11));
    CHECK(test_ended[2] == HANDLE(VkCommandBuffer, 0x10));
    /* Either failing is told, and both are ended all the same */
    test_end_fails = HANDLE(VkCommandBuffer, 0x11);
    CHECK(vk_submit_end(&fns, &session) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(test_ended_count == 5);
    test_end_fails = HANDLE(VkCommandBuffer, 0x10);
    CHECK(vk_submit_end(&fns, &session) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    test_end_fails = VK_NULL_HANDLE;

    /* The submission */
    memset(&submit, 0, sizeof(submit));
    vk_submit_add_wait(&submit, HANDLE(VkSemaphore, 41), 1);
    vk_submit_add_wait(&submit, HANDLE(VkSemaphore, 42), 300);
    vk_submit_add_signal(&submit, HANDLE(VkSemaphore, 43), 301);
    submit.fence = HANDLE(VkFence, 44);
    buffers[0] = HANDLE(VkCommandBuffer, 0x11);
    buffers[1] = HANDLE(VkCommandBuffer, 0x10);
    buffers[2] = HANDLE(VkCommandBuffer, 0x20);
    CHECK(vk_submit_queue(&fns, HANDLE(VkQueue, 5), &submit, buffers, 3) == VK_SUCCESS);
    CHECK(test_queue == HANDLE(VkQueue, 5) && test_fence == HANDLE(VkFence, 44));
    CHECK(test_buffer_count == 3);
    CHECK(test_buffers[0] == buffers[0] && test_buffers[1] == buffers[1] &&
          test_buffers[2] == buffers[2]);
    CHECK(test_wait_count == 2 && test_signal_count == 1);
    CHECK(test_waits[0] == HANDLE(VkSemaphore, 41) && test_wait_ticks[0] == 1);
    CHECK(test_waits[1] == HANDLE(VkSemaphore, 42) && test_wait_ticks[1] == 300);
    CHECK(test_wait_stages[0] == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    CHECK(test_wait_stages[1] == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    CHECK(test_signals[0] == HANDLE(VkSemaphore, 43) && test_signal_ticks[0] == 301);

    /* Nothing to wait for and no fence */
    memset(&submit, 0, sizeof(submit));
    vk_submit_add_signal(&submit, HANDLE(VkSemaphore, 43), 302);
    CHECK(vk_submit_queue(&fns, HANDLE(VkQueue, 5), &submit, buffers, 1) == VK_SUCCESS);
    CHECK(test_wait_count == 0 && test_signal_count == 1 && test_fence == VK_NULL_HANDLE);
    CHECK(test_buffer_count == 1);

    /* What Vulkan says is handed back */
    test_submit_result = VK_ERROR_DEVICE_LOST;
    CHECK(vk_submit_queue(&fns, HANDLE(VkQueue, 5), &submit, buffers, 1) == VK_ERROR_DEVICE_LOST);
    test_submit_result = VK_SUCCESS;
}

int main(void) {
    test_semaphores();
    test_sessions();
    test_calls();
    if (failures) {
        printf("vk_submit_test: %d failed\n", failures);
        return 1;
    }
    printf("vk_submit_test: all passed\n");
    return 0;
}
