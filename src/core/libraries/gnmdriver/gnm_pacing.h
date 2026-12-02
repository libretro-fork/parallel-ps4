/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* How far the game's submissions may run ahead of its GPU work: a frame (one sceGnmSubmitDone
 * to the next) may begin while the GPU is still on the frame before it, as on the console, not
 * only once the GPU is idle.
 *
 * Until now each sceGnmSubmitDone armed a lock that made the next submission wait for the GPU
 * to go idle, every queue drained and the draw pipe's second thread done with all of it. A game
 * whose next frame's submissions came while the GPU was busy (UE4's renderer submits from its
 * own thread, and its GPU waits on its own labels) waited for the whole of the GPU's work twice a
 * frame. The MediEvil PC port (a UE4 game on shadPS4's GPU code; Bloodborne's port before it)
 * measured the lock at 101 against 154 frames a second with the pacing below.
 *
 * Here: a frame's first GNM_PACING_AHEAD submissions go straight through; later ones, the one
 * that carries the frame's flip and the sceGnmSubmitDone that ends the frame wait until the GPU
 * has done every submission made before the previous sceGnmSubmitDone (or a GPU queue waits on
 * the game's memory: the game is then what the GPU waits for, gnm_gpu_caught_up). The flip
 * waits even among the first: a game rotates the buffers and labels it recycles right after it.
 * So the game is at most one frame ahead of the GPU's done work.
 *
 * The state only; the submissions are made one at a time (the driver's combiner), and the
 * waiting is the driver's. */

#ifndef SHADPS4_GNMDRIVER_GNM_PACING_H
#define SHADPS4_GNMDRIVER_GNM_PACING_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GNM_PACING_AHEAD 2u

typedef struct gnm_pacing {
    uint32_t prev_stamp;   /* the GPU's submissions as the previous frame ended */
    uint32_t submits;      /* the frame's submissions so far */
    unsigned has_prev : 1; /* a frame has ended */
} gnm_pacing_t;

void gnm_pacing_init(gnm_pacing_t* p);

/* Whether the submission about to be made (@flip: it carries the frame's flip) must first wait
 * until the GPU has done gnm_pacing_stamp(p); counted as made */
int gnm_pacing_submit(gnm_pacing_t* p, int flip);

/* Whether a sceGnmSubmitDone must first wait until the GPU has done gnm_pacing_stamp(p) */
int gnm_pacing_done_waits(const gnm_pacing_t* p);

/* The frame ended, the GPU's submissions then @stamp (gnm_gpu_submitted) */
void gnm_pacing_frame_end(gnm_pacing_t* p, uint32_t stamp);

/* The stamp the waits are for */
uint32_t gnm_pacing_stamp(const gnm_pacing_t* p);

#ifdef __cplusplus
}
#endif

#endif
