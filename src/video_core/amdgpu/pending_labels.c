/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/amdgpu/pending_labels.h"

void pending_labels_init(pending_labels_t* l) {
    memset(l, 0, sizeof(*l));
}

static void pending_labels_put(pending_labels_t* l, uint64_t addr, uint32_t value,
                               uint32_t seq, uint8_t known) {
    l->known[l->next] = known;
    l->addr[l->next] = addr;
    l->value[l->next] = value;
    l->seq[l->next] = seq;
    l->next = (l->next + 1u) & (PENDING_LABELS - 1u);
    if (l->count < PENDING_LABELS)
        l->count++;
}

void pending_labels_note(pending_labels_t* l, uint64_t addr, uint64_t value, uint32_t bytes,
                         uint32_t seq) {
    /* Only whole aligned words: a wait reads one */
    if ((addr & 3u) != 0)
        return;
    if (bytes == 4u) {
        pending_labels_put(l, addr, (uint32_t)value, seq, 1);
    } else if (bytes == 8u) {
        pending_labels_put(l, addr, (uint32_t)value, seq, 1);
        pending_labels_put(l, addr + 4u, (uint32_t)(value >> 32), seq, 1);
    }
}

void pending_labels_unknown(pending_labels_t* l, uint64_t addr, uint32_t seq) {
    pending_labels_put(l, addr & ~(uint64_t)3u, 0, seq, 0);
}

int pending_labels_value(const pending_labels_t* l, uint64_t addr, uint32_t done,
                         uint32_t* value) {
    uint32_t i;
    uint32_t at = l->next;
    for (i = 0; i < l->count; i++) {
        at = (at - 1u) & (PENDING_LABELS - 1u);
        if (l->addr[at] != addr)
            continue;
        /* The newest write there decides: if it is done, memory holds it (or later) */
        if ((int32_t)(done - l->seq[at]) >= 0)
            return 0;
        if (!l->known[at])
            return 0;
        *value = l->value[at];
        return 1;
    }
    return 0;
}
