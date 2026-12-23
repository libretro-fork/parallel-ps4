/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project */
/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "common/backing_lend.h"

#include <stddef.h>

const void* backing_lend(backing_lend_run_fn run, void* ctx, const void* base, uint64_t addr,
                         uint64_t size) {
    uint64_t offset = ~(uint64_t)0;
    if (run(ctx, addr, size, &offset) < size) {
        return NULL;
    }
    if (offset == ~(uint64_t)0) {
        return (const void*)(size_t)addr;
    }
    return (const uint8_t*)base + (size_t)offset;
}
