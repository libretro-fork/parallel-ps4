/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_COMMON_EMEVD_PATCH_H
#define SHADPS4_COMMON_EMEVD_PATCH_H

/* FromSoftware's event scripts (EMEVD, the 64-bit versions 0xCC of Bloodborne's
 * and 0xCD of Dark Souls III's and Sekiro's .emevd.dcx files of the event folder), changed as
 * the game reads them. A script waits in
 * seconds or in frames: "wait so many frames" and "true once so many frames
 * have passed" count the frames the game draws, so above 30 frames a second
 * they end sooner (at 120, in a quarter of the time the script was made for).
 * Each such instruction becomes its counterpart in seconds, the frames turned
 * into 30ths of a second: the script waits as long as at 30, at any frame
 * rate. An instruction whose value an event's parameters fill in when it runs
 * is left as it is (the value it gets is a count of frames, which the
 * seconds instruction would read as a float). The edit is made where the
 * instruction is, so nothing of the file moves. */

#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The frame waits of the EMEVD file @data (@len bytes) made waits in seconds,
 * in place. The number of instructions changed; -1 when @data is not such a
 * file or is malformed (nothing changed then). */
int emevd_frames_to_seconds(unsigned char* data, size_t len);

/* emevd_frames_to_seconds for a context-taking caller (gparam_patch_dcx_with):
 * @ctx is unused */
int emevd_frames_to_seconds_cb(unsigned char* data, size_t len, void* ctx);

RETRO_END_DECLS

#endif
