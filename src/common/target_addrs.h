/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which frames the game drew into the images at which addresses, kept by the address
 * (common/target_frames.h keeps it in the image itself): for the draw pipe's first
 * thread, which picks a draw's pipeline and asks whether the draw may be left out while
 * its pipeline is made, but does not own the images (the second thread does).
 *
 * TARGET_ADDRS_SETS sets of TARGET_ADDRS_WAYS addresses each; an address not kept reads as
 * never drawn into, so the draw waits for its pipeline, as for an image not made yet. A
 * full set gives up the address drawn into longest ago. A fixed table, no allocation. One
 * thread uses it. */

#ifndef SHADPS4_COMMON_TARGET_ADDRS_H
#define SHADPS4_COMMON_TARGET_ADDRS_H

#include <stdint.h>

#include "common/target_frames.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TARGET_ADDRS_SETS 256
#define TARGET_ADDRS_WAYS 4

typedef struct target_addrs {
    uint64_t addr[TARGET_ADDRS_SETS][TARGET_ADDRS_WAYS]; /* 0: free */
    target_frames_t frames[TARGET_ADDRS_SETS][TARGET_ADDRS_WAYS];
} target_addrs_t;

/* Empty */
void target_addrs_init(target_addrs_t* t);

/* The game draws into the image at @addr (not 0) in @frame */
void target_addrs_draw(target_addrs_t* t, uint64_t addr, uint32_t frame);

/* Whether the game drew into the image at @addr in the frame before @frame
 * (target_frames_recurring); then, as target_addrs_draw, drawn into in @frame */
int target_addrs_recurring_draw(target_addrs_t* t, uint64_t addr, uint32_t frame);

#ifdef __cplusplus
}
#endif

#endif
