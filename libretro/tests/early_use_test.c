/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Uploads put ahead of a submission's commands (early_use.h), against a model: a memory where
 * draws read and the CPU writes and uploads at random. The commands are run as they were
 * recorded, uploads that may go first being run first, and every read has to see what it would
 * have seen had nothing been moved. Then that uploads do get moved. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/video_core/renderer_vulkan/early_use.h"

#define PAGES 2048 /* of the model's memory: one number stands for a page's contents */
#define COMMANDS 96

typedef struct command {
    int is_upload;
    unsigned page, count;
    unsigned value;           /* an upload's */
    unsigned expected[PAGES]; /* a read's */
} command_t;

static early_use_t use;
static unsigned gpu[PAGES], in_order[PAGES];
static command_t early[COMMANDS], late[COMMANDS];
static unsigned seed = 1;

static unsigned rnd(unsigned below) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8) % below;
}

static int fail(const char* what) {
    printf("FAIL early_use: %s\n", what);
    return 1;
}

static int run(const command_t* list, unsigned count) {
    unsigned i, p;
    for (i = 0; i < count; ++i) {
        for (p = list[i].page; p < list[i].page + list[i].count; ++p) {
            if (list[i].is_upload) {
                gpu[p] = list[i].value;
            } else if (gpu[p] != list[i].expected[p]) {
                return 0;
            }
        }
    }
    return 1;
}

int main(void) {
    const uint64_t base = (uint64_t)0x7f3 << 28;
    uint64_t tick;
    unsigned value = 0, moved = 0, uploads = 0;

    early_use_init(&use);
    for (tick = 1; tick <= 3000; ++tick) {
        unsigned num_early = 0, num_late = 0, i, p;
        const int crowded = tick % 3 == 0; /* many uses, large ones too */
        for (i = 0; i < COMMANDS; ++i) {
            const unsigned most = crowded && rnd(4) == 0 ? 400 : 12;
            const unsigned count = 1 + rnd(most);
            const unsigned page = rnd(PAGES - count);
            const uint64_t addr = base + ((uint64_t)page << 12);
            const uint64_t size = (uint64_t)count << 12;
            if (rnd(3) == 0) {
                command_t* c;
                const int is_early = !early_use_any(&use, tick, addr, size);
                c = is_early ? &early[num_early++] : &late[num_late++];
                c->is_upload = 1;
                c->page = page;
                c->count = count;
                c->value = ++value;
                for (p = page; p < page + count; ++p) {
                    in_order[p] = value;
                }
                early_use_mark(&use, tick, addr, size);
                moved += is_early;
                ++uploads;
            } else {
                command_t* c = &late[num_late++];
                c->is_upload = 0;
                c->page = page;
                c->count = count;
                memcpy(c->expected, in_order, sizeof(in_order));
                /* A part of a page is a use of it */
                early_use_mark(&use, tick, addr + 1, size - 2);
            }
        }
        if (!run(early, num_early) || !run(late, num_late)) {
            return fail("a read saw what was uploaded for a later one");
        }
        if (memcmp(gpu, in_order, sizeof(gpu)) != 0) {
            return fail("the memory is not what it would be");
        }
    }
    if (moved * 4 < uploads) {
        return fail("hardly any upload was moved");
    }

    /* A new submission forgets */
    early_use_mark_all(&use, tick);
    if (!early_use_any(&use, tick, 0, 1) || early_use_any(&use, tick + 1, 0, 1)) {
        return fail("everything used, and forgotten");
    }
    /* More large uses than there is room for: everything counts as used */
    ++tick;
    {
        unsigned i;
        for (i = 0; i < EARLY_USE_RANGES + 1; ++i) {
            if (early_use_any(&use, tick, (uint64_t)1 << 39, 4096)) {
                return fail("used before the room was out");
            }
            early_use_mark(&use, tick, (uint64_t)i << 30, 1u << 20);
        }
    }
    if (!early_use_any(&use, tick, (uint64_t)1 << 39, 4096)) {
        return fail("large uses past the room were lost");
    }
    printf("early_use: all passed (%u of %u uploads moved)\n", moved, uploads);
    return 0;
}
