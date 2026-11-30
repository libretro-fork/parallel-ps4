// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <chrono>
#include <cstring>
#include <mutex>

#include <queues/mpsc_stack.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include <retro_atomic.h>
#include "aio.h"
#include "common/assert.h"
#include "common/io_stats.h"
#include "common/logging/log.h"
#include "common/run_once.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/libs.h"
#include "file_system.h"

namespace Libraries::Kernel {

// Asynchronous I/O, asynchronous: a submit hands its requests to a worker thread and returns,
// as on the console, where it read or wrote them first. Each submit id is a batch slot made
// once; game threads push batches onto a lock-free stack, the worker takes them all at once,
// does them in order and wakes whoever waits. No lock and no allocation once running.
//
// A batch in flight (from its submit until the worker has done with it) counts as one of the
// game's threads running (game_clock_busy): the worker is not a game thread, and with every
// game thread waiting the game's time would skip to the earliest deadline at once, so a wait
// for the batch with a timeout ended before the read it waited for had been done. The game
// then went on, gave the buffer to something else, and the read landed in it later.
// For the same reason a request is not deleted or cancelled under the worker: those wait
// until the worker has done with the batch, after which it touches neither the game's buffer
// nor its result.
static constexpr s32 ORBIS_KERNEL_AIO_MAX_QUEUES = 512;
// The most requests one submit takes on the console
static constexpr u32 AioMaxBatch = 128;

struct AioBatch {
    mpsc_stack_node_t node; // first: the stack links batches through it
    retro_atomic_int_t state{0};
    // 1 from the submit until the worker has done with it: it writes to the game's buffers and
    // results only while this is set
    retro_atomic_int_t flight{0};
    bool write = false;
    u32 count = 0;
    // The frame its reads were asked in, for the frame notes (common/io_stats.h)
    unsigned asked_frame = 0;
    std::array<OrbisKernelAioRWRequest, AioMaxBatch> requests{};
};

static std::array<AioBatch, ORBIS_KERNEL_AIO_MAX_QUEUES> g_batches;
static retro_atomic_int_t g_next_id{0};
static mpsc_stack_t g_pending;
static retro_eventcount_t g_work;
static retro_eventcount_t g_done;
static run_once_t g_worker_once = RUN_ONCE_INIT;

static void AioDo(const OrbisKernelAioRWRequest& req, bool write, retro_atomic_int_t& state) {
    if (static_cast<s32>(retro_atomic_load_acquire_int(&state)) == ORBIS_KERNEL_AIO_STATE_ABORTED) {
        req.result->state = ORBIS_KERNEL_AIO_STATE_ABORTED;
        return;
    }
    const s64 ret = write ? sceKernelPwrite(req.fd, req.buf, req.nbyte, req.offset)
                          : sceKernelPread(req.fd, req.buf, req.nbyte, req.offset);
    req.result->returnValue = ret;
    req.result->state = ret < 0 ? ORBIS_KERNEL_AIO_STATE_ABORTED : ORBIS_KERNEL_AIO_STATE_COMPLETED;
}

static void AioWorker(void*) {
    for (;;) {
        const int key = retro_eventcount_prepare_wait(&g_work);
        mpsc_stack_node_t* node = mpsc_stack_drain(&g_pending);
        if (!node) {
            retro_eventcount_commit_wait(&g_work, key);
            continue;
        }
        retro_eventcount_cancel_wait(&g_work);
        // Pushed newest first: in submit order again
        for (node = mpsc_stack_reverse(node); node;) {
            auto* batch = reinterpret_cast<AioBatch*>(node);
            node = node->next;
            bool failed = false;
            for (u32 i = 0; i < batch->count; i++) {
                AioDo(batch->requests[i], batch->write, batch->state);
                failed |= batch->requests[i].result->state == ORBIS_KERNEL_AIO_STATE_ABORTED;
            }
            // Done, unless it was cancelled meanwhile
            s32 expected = ORBIS_KERNEL_AIO_STATE_PROCESSING;
            (retro_atomic_cas_int(&batch->state, expected,
                                  failed ? ORBIS_KERNEL_AIO_STATE_ABORTED
                                         : ORBIS_KERNEL_AIO_STATE_COMPLETED) ||
             ((expected = static_cast<s32>(retro_atomic_load_acquire_int(&batch->state))), false));
            if (!batch->write) {
                io_stats_done(batch->asked_frame, batch->count);
            }
            // Done with it: nothing of the game's is touched from here, and the time it held
            // moves on
            retro_atomic_store_release_int(&batch->flight, 0);
            game_clock_idle(GameClock());
            retro_eventcount_notify(&g_done);
        }
    }
}

static AioBatch* Batch(OrbisKernelAioSubmitId id) {
    return id > 0 && id < ORBIS_KERNEL_AIO_MAX_QUEUES ? &g_batches[id] : nullptr;
}

static s32 State(OrbisKernelAioSubmitId id) {
    const AioBatch* batch = Batch(id);
    return batch ? static_cast<s32>(retro_atomic_load_acquire_int(&batch->state)) : 0;
}

static void SetState(OrbisKernelAioSubmitId id, s32 state) {
    if (AioBatch* batch = Batch(id)) {
        retro_atomic_store_release_int(&batch->state, state);
    }
}

// Hands @count requests to the worker under one id. A batch larger than one slot takes, which
// the console refuses, is done here as before.
static OrbisKernelAioSubmitId Submit(const OrbisKernelAioRWRequest* req, u32 count, bool write) {
    run_once(
        &g_worker_once,
        [](void*) {
            mpsc_stack_init(&g_pending);
            retro_eventcount_init(&g_work);
            retro_eventcount_init(&g_done);
            sthread_t* thread = sthread_create(AioWorker, nullptr);
            ASSERT_MSG(thread, "No thread for asynchronous I/O");
            sthread_detach(thread);
        },
        nullptr);
    // Ids 1 to 511 in turn; 0 is the cancel functions' own
    const OrbisKernelAioSubmitId id = static_cast<OrbisKernelAioSubmitId>(
        1 + static_cast<u32>(retro_atomic_fetch_add_int(&g_next_id, 1)) %
                (ORBIS_KERNEL_AIO_MAX_QUEUES - 1));
    AioBatch& batch = g_batches[id];
    // An id comes round again after 511 submits; one still in flight then is waited out
    while (static_cast<s32>(retro_atomic_load_acquire_int(&batch.state)) ==
               ORBIS_KERNEL_AIO_STATE_PROCESSING ||
           retro_atomic_load_acquire_int(&batch.flight) != 0) {
        GameYield();
    }
    for (u32 i = 0; i < count; i++) {
        req[i].result->state = ORBIS_KERNEL_AIO_STATE_PROCESSING;
    }
    if (count > AioMaxBatch) {
        retro_atomic_store_relaxed_int(&batch.state, ORBIS_KERNEL_AIO_STATE_PROCESSING);
        bool failed = false;
        for (u32 i = 0; i < count; i++) {
            AioDo(req[i], write, batch.state);
            failed |= req[i].result->state == ORBIS_KERNEL_AIO_STATE_ABORTED;
        }
        retro_atomic_store_release_int(&batch.state, failed ? ORBIS_KERNEL_AIO_STATE_ABORTED
                                                            : ORBIS_KERNEL_AIO_STATE_COMPLETED);
        return id;
    }
    batch.write = write;
    batch.count = count;
    batch.asked_frame = write ? 0 : io_stats_asked(count);
    std::memcpy(batch.requests.data(), req, count * sizeof(*req));
    retro_atomic_store_relaxed_int(&batch.state, ORBIS_KERNEL_AIO_STATE_PROCESSING);
    retro_atomic_store_release_int(&batch.flight, 1);
    // In flight: it holds the game's time until the worker has done with it
    game_clock_busy(GameClock());
    mpsc_stack_push(&g_pending, &batch.node);
    retro_eventcount_notify(&g_work);
    return id;
}

// Waits until @id is no longer in flight, at most @usec microseconds when it is not 0.
// False when that ran out.
static bool WaitDone(OrbisKernelAioSubmitId id, u32 usec) {
    if (!Batch(id)) {
        return true;
    }
    // On the game's time
    return GameWait(&g_done, usec == 0 ? 0 : GameDeadlineIn(static_cast<u64>(usec) * 1000),
                    [&] { return State(id) != ORBIS_KERNEL_AIO_STATE_PROCESSING; });
}

// Waits until the worker has done with @id's batch: after that it touches neither the game's
// buffers nor its results, which the game is free to let go once a request is deleted or
// cancelled. No timeout: the worker always gets there.
static void WaitLanded(OrbisKernelAioSubmitId id) {
    AioBatch* batch = Batch(id);
    if (!batch || retro_atomic_load_acquire_int(&batch->flight) == 0) {
        return;
    }
    GameWait(&g_done, 0, [&] { return retro_atomic_load_acquire_int(&batch->flight) == 0; });
}

s32 PS4_SYSV_ABI sceKernelAioInitializeImpl(void* p, s32 size) {
    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioDeleteRequest(OrbisKernelAioSubmitId id, s32* ret) {
    if (ret == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    SetState(id, ORBIS_KERNEL_AIO_STATE_ABORTED);
    WaitLanded(id);
    *ret = 0;
    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioDeleteRequests(OrbisKernelAioSubmitId id[], s32 num, s32 ret[]) {
    if (ret == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    for (s32 i = 0; i < num; i++) {
        SetState(id[i], ORBIS_KERNEL_AIO_STATE_ABORTED);
        WaitLanded(id[i]);
        ret[i] = 0;
    }

    return 0;
}
s32 PS4_SYSV_ABI sceKernelAioPollRequest(OrbisKernelAioSubmitId id, s32* state) {
    if (state == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    *state = State(id);
    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioPollRequests(OrbisKernelAioSubmitId id[], s32 num, s32 state[]) {
    if (state == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    for (s32 i = 0; i < num; i++) {
        state[i] = State(id[i]);
    }

    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioCancelRequest(OrbisKernelAioSubmitId id, s32* state) {
    if (state == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    if (id) {
        SetState(id, ORBIS_KERNEL_AIO_STATE_ABORTED);
        WaitLanded(id);
        *state = ORBIS_KERNEL_AIO_STATE_ABORTED;
    } else {
        *state = ORBIS_KERNEL_AIO_STATE_PROCESSING;
    }
    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioCancelRequests(OrbisKernelAioSubmitId id[], s32 num, s32 state[]) {
    if (state == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    for (s32 i = 0; i < num; i++) {
        if (id[i]) {
            SetState(id[i], ORBIS_KERNEL_AIO_STATE_ABORTED);
            WaitLanded(id[i]);
            state[i] = ORBIS_KERNEL_AIO_STATE_ABORTED;
        } else {
            state[i] = ORBIS_KERNEL_AIO_STATE_PROCESSING;
        }
    }

    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioWaitRequest(OrbisKernelAioSubmitId id, s32* state, u32* usec) {
    if (state == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    const bool done = WaitDone(id, usec ? *usec : 0);
    *state = State(id);
    return done ? 0 : ORBIS_KERNEL_ERROR_ETIMEDOUT;
}

s32 PS4_SYSV_ABI sceKernelAioWaitRequests(OrbisKernelAioSubmitId id[], s32 num, s32 state[],
                                          u32 mode, u32* usec) {
    if (state == nullptr) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    // Mode 0x01 waits for all of them, 0x02 for any one
    const u32 limit = usec ? *usec : 0;
    // On the game's time
    const bool done =
        GameWait(&g_done, limit == 0 ? 0 : GameDeadlineIn(static_cast<u64>(limit) * 1000), [&] {
            s32 finished = 0;
            for (s32 i = 0; i < num; i++) {
                state[i] = State(id[i]);
                finished += state[i] != ORBIS_KERNEL_AIO_STATE_PROCESSING;
            }
            return num == 0 || (mode == 0x02 ? finished > 0 : finished == num);
        });
    return done ? 0 : ORBIS_KERNEL_ERROR_ETIMEDOUT;
}

s32 PS4_SYSV_ABI sceKernelAioSubmitReadCommands(OrbisKernelAioRWRequest req[], s32 size, s32 prio,
                                                OrbisKernelAioSubmitId* id) {
    if (req == nullptr || id == nullptr || size < 0) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    *id = Submit(req, static_cast<u32>(size), false);
    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioSubmitReadCommandsMultiple(OrbisKernelAioRWRequest req[], s32 size,
                                                        s32 prio, OrbisKernelAioSubmitId id[]) {
    if (req == nullptr || id == nullptr || size < 0) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    for (s32 i = 0; i < size; i++) {
        id[i] = Submit(&req[i], 1, false);
    }
    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioSubmitWriteCommands(OrbisKernelAioRWRequest req[], s32 size, s32 prio,
                                                 OrbisKernelAioSubmitId* id) {
    if (req == nullptr || id == nullptr || size < 0) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    *id = Submit(req, static_cast<u32>(size), true);
    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioSubmitWriteCommandsMultiple(OrbisKernelAioRWRequest req[], s32 size,
                                                         s32 prio, OrbisKernelAioSubmitId id[]) {
    if (req == nullptr || id == nullptr || size < 0) {
        return ORBIS_KERNEL_ERROR_EFAULT;
    }
    for (s32 i = 0; i < size; i++) {
        id[i] = Submit(&req[i], 1, true);
    }
    return 0;
}

s32 PS4_SYSV_ABI sceKernelAioSetParam() {
    LOG_ERROR(Kernel, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelAioInitializeParam() {
    LOG_ERROR(Kernel, "(STUBBED) called");
    return ORBIS_OK;
}

void RegisterAio(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("fR521KIGgb8", "libkernel", 1, "libkernel", sceKernelAioCancelRequest);
    LIB_FUNCTION("3Lca1XBrQdY", "libkernel", 1, "libkernel", sceKernelAioCancelRequests);
    LIB_FUNCTION("5TgME6AYty4", "libkernel", 1, "libkernel", sceKernelAioDeleteRequest);
    LIB_FUNCTION("Ft3EtsZzAoY", "libkernel", 1, "libkernel", sceKernelAioDeleteRequests);
    LIB_FUNCTION("vYU8P9Td2Zo", "libkernel", 1, "libkernel", sceKernelAioInitializeImpl);
    LIB_FUNCTION("nu4a0-arQis", "libkernel", 1, "libkernel", sceKernelAioInitializeParam);
    LIB_FUNCTION("2pOuoWoCxdk", "libkernel", 1, "libkernel", sceKernelAioPollRequest);
    LIB_FUNCTION("o7O4z3jwKzo", "libkernel", 1, "libkernel", sceKernelAioPollRequests);
    LIB_FUNCTION("9WK-vhNXimw", "libkernel", 1, "libkernel", sceKernelAioSetParam);
    LIB_FUNCTION("HgX7+AORI58", "libkernel", 1, "libkernel", sceKernelAioSubmitReadCommands);
    LIB_FUNCTION("lXT0m3P-vs4", "libkernel", 1, "libkernel",
                 sceKernelAioSubmitReadCommandsMultiple);
    LIB_FUNCTION("XQ8C8y+de+E", "libkernel", 1, "libkernel", sceKernelAioSubmitWriteCommands);
    LIB_FUNCTION("xT3Cpz0yh6Y", "libkernel", 1, "libkernel",
                 sceKernelAioSubmitWriteCommandsMultiple);
    LIB_FUNCTION("KOF-oJbQVvc", "libkernel", 1, "libkernel", sceKernelAioWaitRequest);
    LIB_FUNCTION("lgK+oIWkJyA", "libkernel", 1, "libkernel", sceKernelAioWaitRequests);
}

} // namespace Libraries::Kernel