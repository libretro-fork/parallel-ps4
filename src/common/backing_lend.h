/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project */
/* SPDX-License-Identifier: GPL-2.0-or-later */

/* The game's memory lent to a thread that must not be stopped by a page's protection. Where the
 * GPU has written, the game's own addresses are protected, and reading there waits for the GPU
 * thread to bring the page back. A thread the GPU thread may itself be waiting for would then
 * wait for ever. The memory behind the addresses is mapped a second time, for the emulator,
 * and is never protected: what is lent is a pointer to that. Nothing is copied.
 *
 * Plain C89. */

#ifndef COMMON_BACKING_LEND_H
#define COMMON_BACKING_LEND_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The run of memory [@addr, @addr + @size) starts with: its length, and where it lies in the
 * backing in *@offset, ~0 for what has none (Core::MemoryManager::BackingRun) */
typedef uint64_t (*backing_lend_run_fn)(void* ctx, uint64_t addr, uint64_t size, uint64_t* offset);

/* Where to read the @size bytes at @addr, given the backing's start @base. What has no backing
 * at all is the emulator's own, which nothing protects: it is read where it is. NULL when they
 * do not lie in one piece: they have to be put together by way of the backing. */
const void* backing_lend(backing_lend_run_fn run, void* ctx, const void* base, uint64_t addr,
                         uint64_t size);

#ifdef __cplusplus
}
#endif

#endif /* COMMON_BACKING_LEND_H */
