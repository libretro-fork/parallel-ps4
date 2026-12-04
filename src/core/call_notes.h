/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_CORE_CALL_NOTES_H
#define SHADPS4_CORE_CALL_NOTES_H

/* Which functions of other modules the game calls in a frame, for a frame's notes.
 *
 * A game that waits (a spinner turning over a scene it keeps drawing) asks something every
 * frame and gets an answer it does not go on from. Which thread asks what is not in a log:
 * a function that answers does not log, and the game's own does not say. With Dump Shaders
 * on when the game is started, every function a module imports is reached through a few
 * bytes of the game's code that count the call and jump on (call_notes_wrap, put where the
 * import's address goes). A frame's notes then list the functions called during that frame
 * and how often (call_notes_write), and a function called every frame at the spinner and not
 * in play is what the game is waiting on.
 *
 * Off (Dump Shaders off at the start), nothing is wrapped: an import is the function itself
 * and a call costs what it did. The table is fixed; an import past its end is left as it is.
 * No lock: a slot is claimed by a compare and swap, counts are bumped by the game's code
 * with a locked increment and read here as they are. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct RFILE;

/* The address to put in an import's slot for the function at target: its counting code, or
 * target itself (off, no room, no memory). name is copied (cut to fit). */
uint64_t call_notes_wrap(uint64_t target, const char* name);

/* The end of a frame: each function's count is taken as the next frame's start. With out,
 * the functions called since the last end of frame are written to it first, one a line. */
void call_notes_flip(struct RFILE* out);

/* The functions called since this was last called (since the game started, the first time),
 * one a line, "since: name | count": what a frame's list misses, the calls made between two
 * lists (a file opened once, the reads of a load) */
void call_notes_since(struct RFILE* out);

/* How many functions are wrapped (tests) */
unsigned call_notes_count(void);

#ifdef __cplusplus
}
#endif

#endif
