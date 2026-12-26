/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The T# description memo (video_core/texture_cache/info_memo.h): a key kept is found
 * again in its slot, a key differing in any word is not, and a set's way used longer ago
 * is the one replaced. */

#include <stdio.h>
#include <string.h>

#include "video_core/texture_cache/info_memo.h"

static int failures;

#define CHECK(c, what)                                                                             \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static info_memo_t memo;

static void make_key(uint32_t key[INFO_MEMO_KEY_WORDS], uint32_t seed) {
    unsigned i;
    for (i = 0; i < INFO_MEMO_KEY_WORDS; i++)
        key[i] = seed * 2654435761u + i * 40503u;
}

int main(void) {
    uint32_t a[INFO_MEMO_KEY_WORDS], b[INFO_MEMO_KEY_WORDS];
    unsigned slot = 0, slot_a = 0, i, found = 0, kept = 0;

    info_memo_init(&memo);
    make_key(a, 1);
    CHECK(!info_memo_find(&memo, a, &slot), "not kept at first");
    CHECK(slot < INFO_MEMO_SLOTS, "a slot to keep it in");
    info_memo_store(&memo, slot, a);
    slot_a = slot;
    CHECK(info_memo_find(&memo, a, &slot) && slot == slot_a, "found again, in its slot");

    /* A difference in any word, the caller's included, is another key */
    for (i = 0; i < INFO_MEMO_KEY_WORDS; i++) {
        memcpy(b, a, sizeof(b));
        b[i] ^= 1u << (i % 32);
        if (info_memo_find(&memo, b, &slot))
            found++;
    }
    info_memo_begin(&memo);
    CHECK(found == 0, "a key differing in one word is not found");

    /* Many keys: the ones kept last are all still found (two ways a set) */
    for (i = 0; i < 4 * INFO_MEMO_SLOTS; i++) {
        make_key(b, 100 + i);
        info_memo_begin(&memo);
        if (!info_memo_find(&memo, b, &slot))
            info_memo_store(&memo, slot, b);
    }
    for (i = 4 * INFO_MEMO_SLOTS - 64; i < 4 * INFO_MEMO_SLOTS; i++) {
        make_key(b, 100 + i);
        if (info_memo_find(&memo, b, &slot))
            kept++;
    }
    CHECK(kept >= 48, "most of the keys kept last are found");

    /* In one set: a used again, the other way is the one replaced */
    info_memo_init(&memo);
    make_key(a, 7);
    info_memo_find(&memo, a, &slot);
    info_memo_store(&memo, slot, a);
    slot_a = slot;
    for (i = 0; i < 100000; i++) {
        make_key(b, 1000 + i);
        info_memo_begin(&memo);
        info_memo_find(&memo, b, &slot);
        if (slot / 2 == slot_a / 2 && slot != slot_a)
            break;
    }
    CHECK(i < 100000, "another key of a's set");
    info_memo_store(&memo, slot, b);
    info_memo_begin(&memo);
    CHECK(info_memo_find(&memo, a, &slot) && slot == slot_a, "a found, used last");
    {
        uint32_t c[INFO_MEMO_KEY_WORDS];
        unsigned j;
        for (j = i + 1; j < 1000000; j++) {
            make_key(c, 1000 + j);
            info_memo_find(&memo, c, &slot);
            if (slot / 2 == slot_a / 2)
                break;
        }
        CHECK(j < 1000000 && slot != slot_a, "a third key of the set takes the way used longer ago");
        info_memo_store(&memo, slot, c);
        /* Both of the set are lent now: neither is given to another key until they are back */
        for (i = 0; i < INFO_MEMO_SPARES; i++) {
            CHECK(!info_memo_find(&memo, b, &slot) && slot == INFO_MEMO_SLOTS + i,
                  "a spare one while both are lent");
            info_memo_store(&memo, slot, b);
        }
        CHECK(!info_memo_find(&memo, b, &slot) && slot < INFO_MEMO_SLOTS + INFO_MEMO_SPARES,
              "never past the spare ones");
        CHECK(info_memo_find(&memo, a, &slot) && slot == slot_a, "a is where it was lent");
        CHECK(info_memo_find(&memo, c, &slot) && slot / 2 == slot_a / 2, "and so is the other");
        info_memo_begin(&memo);
        CHECK(!info_memo_find(&memo, b, &slot) && slot == slot_a,
              "the one used longer ago goes once they are back");
    }

    if (failures) {
        printf("info_memo: %d failed\n", failures);
        return 1;
    }
    printf("info_memo: all passed\n");
    return 0;
}
