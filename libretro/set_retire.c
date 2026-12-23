/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "set_retire.h"

void set_retire_begin(set_retire_t* retire) {
    retire->counting = 0;
    retire->sync_index = 0;
    retire->rounds_left = 0;
}

int set_retire_shown(set_retire_t* retire, int shown, uint32_t sync_index, uint32_t in_flight) {
    if (shown == SET_RETIRE_SHOWN_OLD) {
        retire->counting = 0;
        return 0;
    }
    if (!retire->counting) {
        if (shown == SET_RETIRE_SHOWN_NEW) {
            retire->counting = 1;
            retire->sync_index = sync_index;
            /* One more for the picture that may still be on its way to the frontend's own
             * thread, and one for the step it is in the middle of */
            retire->rounds_left = in_flight + 2;
        }
        return 0;
    }
    /* A frontend with a single frame in flight has one index: there every picture counts */
    if (sync_index == retire->sync_index && in_flight > 1) {
        return 0;
    }
    retire->sync_index = sync_index;
    if (--retire->rounds_left != 0) {
        return 0;
    }
    retire->counting = 0;
    return 1;
}
