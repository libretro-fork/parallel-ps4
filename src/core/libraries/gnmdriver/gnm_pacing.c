/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "core/libraries/gnmdriver/gnm_pacing.h"

void gnm_pacing_init(gnm_pacing_t* p) {
    memset(p, 0, sizeof(*p));
}

int gnm_pacing_submit(gnm_pacing_t* p, int flip) {
    const int waits = p->has_prev && (flip || p->submits >= GNM_PACING_AHEAD);
    if (p->submits != 0xffffffffu)
        p->submits++;
    return waits;
}

int gnm_pacing_done_waits(const gnm_pacing_t* p) {
    return p->has_prev;
}

void gnm_pacing_frame_end(gnm_pacing_t* p, uint32_t stamp) {
    p->prev_stamp = stamp;
    p->submits = 0;
    p->has_prev = 1;
}

uint32_t gnm_pacing_stamp(const gnm_pacing_t* p) {
    return p->prev_stamp;
}
