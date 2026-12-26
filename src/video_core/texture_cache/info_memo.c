/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/texture_cache/info_memo.h"

void info_memo_init(info_memo_t* m) {
    memset(m->valid, 0, sizeof(m->valid));
    memset(m->last, 0, sizeof(m->last));
    memset(m->lent, 0, sizeof(m->lent));
    m->round = 1;
    m->spares = 0;
}

void info_memo_begin(info_memo_t* m) {
    /* (after 2^32 rounds one that was not used since is taken for lent: a spare serves) */
    m->round++;
    m->spares = 0;
}

static unsigned info_memo_set(const uint32_t key[INFO_MEMO_KEY_WORDS]) {
    uint32_t h = 2166136261u;
    unsigned i;
    for (i = 0; i < INFO_MEMO_KEY_WORDS; i++) {
        h ^= key[i];
        h *= 16777619u;
        h ^= h >> 15;
    }
    return (unsigned)(h & (INFO_MEMO_SETS - 1));
}

int info_memo_find(info_memo_t* m, const uint32_t key[INFO_MEMO_KEY_WORDS], unsigned* slot) {
    const unsigned set = info_memo_set(key);
    unsigned way;
    for (way = 0; way < 2; way++) {
        const unsigned s = set * 2 + way;
        if (m->valid[s] && memcmp(m->keys[s], key, sizeof(m->keys[s])) == 0) {
            m->last[set] = (unsigned char)way;
            m->lent[s] = m->round;
            *slot = s;
            return 1;
        }
    }
    /* An empty way first, else the one used longer ago */
    if (!m->valid[set * 2])
        *slot = set * 2;
    else if (!m->valid[set * 2 + 1])
        *slot = set * 2 + 1;
    else
        *slot = set * 2 + (m->last[set] ^ 1u);
    if (m->valid[*slot] && m->lent[*slot] == m->round) {
        /* Used longer ago, but lent: so is the other */
        *slot = INFO_MEMO_SLOTS + (m->spares < INFO_MEMO_SPARES ? m->spares : INFO_MEMO_SPARES - 1);
        m->spares++;
        return 0;
    }
    /* What is there is on its way out */
    m->valid[*slot] = 0;
    m->lent[*slot] = m->round;
    return 0;
}

void info_memo_store(info_memo_t* m, unsigned slot, const uint32_t key[INFO_MEMO_KEY_WORDS]) {
    if (slot >= INFO_MEMO_SLOTS) {
        return;
    }
    memcpy(m->keys[slot], key, sizeof(m->keys[slot]));
    m->valid[slot] = 1;
    m->last[slot / 2] = (unsigned char)(slot & 1u);
}
