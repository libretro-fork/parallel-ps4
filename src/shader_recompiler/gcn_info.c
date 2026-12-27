/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/gcn_info.h"

#include <stdlib.h>

#include "common/c_bridge.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

void gcn_info_init(gcn_info_t* info, uint32_t hw_stage, uint32_t sw_stage, uint64_t hash) {
    memset(info, 0, GCN_INFO_HEAD_SIZE);
    memset(&info->user_data, 0, sizeof(*info) - offsetof(gcn_info_t, user_data));
    info->pgm_hash = hash;
    info->hw_stage = hw_stage;
    info->sw_stage = sw_stage;
    info->tess_consts_dword_offset = -1;
    info->tess_consts_ptr_base = GCN_NO_POINTER;
    info->flat_words = GCN_USER_DATA_WORDS;
}

int gcn_info_counts_pixels(const gcn_info_t* info) {
    return (info->usage_bits & (IR_USES_TEXELS | IR_USES_IMAGE_QUERY)) != 0 ||
           (info->hw_stage == GCN_HARDWARE_PIXEL && info->loads[IR_ATTRIBUTE_PIXEL_PLACE] != 0);
}

void gcn_info_free(gcn_info_t* info) {
    free(info->flat);
    info->flat = NULL;
    info->flat_count = info->flat_room = 0;
}

void gcn_info_size_flat(gcn_info_t* info, uint32_t count) {
    if (count > info->flat_room) {
        uint32_t* const flat = (uint32_t*)realloc(info->flat, count * sizeof(uint32_t));

        C_ASSERT_MSG(flat, "gcn_info_size_flat", "No memory for a shader's flat buffer");
        info->flat = flat;
        info->flat_room = count;
    }
    if (count > info->flat_count) {
        memset(info->flat + info->flat_count, 0, (count - info->flat_count) * sizeof(uint32_t));
    }
    info->flat_count = count;
}

/* All but the flat buffer */
static void gcn_info_take(gcn_info_t* info, const gcn_info_t* from) {
    memcpy(info, from, GCN_INFO_HEAD_SIZE);
    memcpy(info->buffers, from->buffers, from->buffer_count * sizeof(info->buffers[0]));
    memcpy(info->images, from->images, from->image_count * sizeof(info->images[0]));
    memcpy(info->samplers, from->samplers, from->sampler_count * sizeof(info->samplers[0]));
    memcpy(info->fmasks, from->fmasks, from->fmask_count * sizeof(info->fmasks[0]));
    info->user_data = from->user_data;
    info->user_data_count = from->user_data_count;
    info->pgm_base = from->pgm_base;
    info->walker = from->walker;
    info->snapshot = from->snapshot;
}

void gcn_info_copy(gcn_info_t* info, const gcn_info_t* from) {
    if (info == from) {
        return;
    }
    gcn_info_take(info, from);
    info->flat_count = 0;
    gcn_info_size_flat(info, from->flat_count);
    if (from->flat_count) {
        memcpy(info->flat, from->flat, from->flat_count * sizeof(uint32_t));
    }
}

void gcn_info_move(gcn_info_t* info, gcn_info_t* from) {
    if (info == from) {
        return;
    }
    gcn_info_take(info, from);
    free(info->flat);
    info->flat = from->flat;
    info->flat_count = from->flat_count;
    info->flat_room = from->flat_room;
    from->flat = NULL;
    from->flat_count = from->flat_room = 0;
}

void gcn_info_refresh(gcn_info_t* info) {
    const gcn_snapshot_t* const snapshot = info->snapshot;

    gcn_info_size_flat(info, info->flat_words);
    C_ASSERT(info->user_data_count <= GCN_USER_DATA_WORDS, "gcn_info_refresh");
    if (info->user_data_count) {
        memcpy(info->flat, info->user_data, info->user_data_count * sizeof(uint32_t));
    }
    if (snapshot) {
        /* What the draw's walk gave; a discovery reads nothing past the user data */
        if (!snapshot->discover_only && snapshot->flat_count) {
            memcpy(info->flat, snapshot->flat,
                   (snapshot->flat_count < info->flat_count ? snapshot->flat_count
                                                            : info->flat_count) *
                       sizeof(uint32_t));
        }
    } else if (info->walker) {
        srt_walker_run(info->walker, info->user_data, info->flat);
    }
}

void gcn_info_read_tess(const gcn_info_t* info, const uint32_t* user_data,
                        gcn_tess_constants_t* constants) {
    const gcn_snapshot_t* const snapshot = info->snapshot;
    uint32_t words[4];

    /* Where its V# is was found already */
    C_ASSERT(info->tess_consts_dword_offset >= 0, "gcn_info_read_tess");
    if (snapshot && snapshot->tess) {
        *constants = *snapshot->tess;
        return;
    }
    if (snapshot && snapshot->discover_only) {
        /* A discovery (on the compiler thread, after the draw) reads nothing of the game's: the
         * constants' V# is in memory the game may have reused by then (Sekiro's read a V# of 0
         * and faulted). Without the draw's it only finds where they are and stops there
         * (gcn_snapshot_t's tess_wanted), before anything takes these: the hull and domain passes
         * assert on values that are not the shader's. */
        memset(constants, 0, sizeof(*constants));
        return;
    }
    /* Read where they are: on the drawing thread, while the draw's memory is valid */
    gcn_info_read_words(info, user_data, info->tess_consts_ptr_base,
                        (uint32_t)info->tess_consts_dword_offset, words);
    memcpy(constants, (const void*)(uintptr_t)(words[0] | (uint64_t)(words[1] & 0xFFu) << 32),
           sizeof(*constants));
}

const gcn_fetch_t* gcn_info_find_fetch(const gcn_info_t* info, const uint32_t* user_data,
                                       gcn_fetch_t* storage) {
    const char* wrong;

    if (!info->has_fetch_shader) {
        return NULL;
    }
    if (info->snapshot) {
        /* As the drawing thread parsed it at the draw; a discovery has none */
        return info->snapshot->fetch;
    }
    wrong = gcn_fetch_parse(
        storage,
        (const uint32_t*)(uintptr_t)gcn_user_address(user_data, info->fetch_shader_sgpr_base),
        GCN_FETCH_WORDS_MAX);
    if (wrong) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "gcn_info_find_fetch",
              "The fetch shader of shader 0x%llx", (unsigned long long)info->pgm_hash);
        c_assert_fail(__FILE__, __LINE__, "gcn_info_find_fetch", wrong);
    }
    return storage;
}

/* @value up to a whole number of @step (a power of two), and at least one */
static uint32_t steps_of(uint32_t value, uint32_t step) {
    return value ? (value + step - 1u) & ~(step - 1u) : step;
}

void gcn_bindings_begin_stage(gcn_bindings_t* bindings, uint32_t hw_stage, uint32_t sw_stage,
                              uint32_t buffer_count) {
    uint32_t buffer;

    if (hw_stage != GCN_HARDWARE_VERTEX || sw_stage != GCN_STAGE_VERTEX) {
        return;
    }
    bindings->unified = steps_of(bindings->unified, GCN_BINDINGS_STEP);
    buffer = steps_of(bindings->buffer, GCN_BINDINGS_BUFFER_STEP);
    if (buffer + buffer_count <= GCN_BUFFERS_MAX) {
        bindings->buffer = buffer;
    }
}
