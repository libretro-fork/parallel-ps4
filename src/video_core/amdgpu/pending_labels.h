/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The labels (fence values: EVENT_WRITE_EOS, EVENT_WRITE_EOP, RELEASE_MEM) the draw pipe's
 * first thread (docs/draw_pipe.md) has sent to the second and which it may not have written
 * yet, with the values they will write. A WAIT_REG_MEM on the first thread that one of them
 * meets is met: the second thread runs everything in stream order, so whatever comes after
 * the wait runs there after the write. Without this the first thread waited for the second to
 * reach the write (a game's "compute done, then wait" flush: a label written by an end of
 * shader event and waited for at once, as UE4's PS4 renderer does around its dispatches).
 *
 * Kept by the 32-bit word they write (a 64-bit value as two), the last PENDING_LABELS of them;
 * one older than those is not known, and the wait then goes as before. Packets are numbered as
 * in pending_writes.h: a write is done once the second thread's count (@done) has reached its
 * packet. A fixed table, no allocation. One thread uses it. */

#ifndef SHADPS4_AMDGPU_PENDING_LABELS_H
#define SHADPS4_AMDGPU_PENDING_LABELS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PENDING_LABELS 64u

typedef struct pending_labels {
    uint64_t addr[PENDING_LABELS];
    uint32_t value[PENDING_LABELS];
    uint32_t seq[PENDING_LABELS];
    uint8_t known[PENDING_LABELS]; /* 0: a write whose value is not known now */
    uint32_t next; /* where the next one goes; the newest is the one before */
    uint32_t count;
} pending_labels_t;

/* None */
void pending_labels_init(pending_labels_t* l);

/* Packet @seq writes @bytes (4 or 8; others are not kept) of @value at @addr */
void pending_labels_note(pending_labels_t* l, uint64_t addr, uint64_t value, uint32_t bytes,
                         uint32_t seq);

/* Packet @seq writes the word at @addr with a value not known now (a GPU clock, a GDS copy):
 * a wait on it goes as before until it is done */
void pending_labels_unknown(pending_labels_t* l, uint64_t addr, uint32_t seq);

/* The value the newest write not done by @done puts in the 32-bit word at @addr: 1 and
 * *@value, or 0 if none is known */
int pending_labels_value(const pending_labels_t* l, uint64_t addr, uint32_t done,
                         uint32_t* value);

#ifdef __cplusplus
}
#endif

#endif
