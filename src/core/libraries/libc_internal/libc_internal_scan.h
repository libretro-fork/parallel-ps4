/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_SCAN_H
#define SHADPS4_LIBC_INTERNAL_SCAN_H

/* libSceLibcInternal's sscanf and vsscanf, written from the C standard, with the caller's
 * sizes whatever the host's are: long, size_t and the rest of the 8-byte kinds 8 bytes,
 * wchar_t 32 bits, long double the x87's 80 bits in 16 bytes. Every argument is a pointer,
 * read from the caller's va_list. Numbers with a fraction are the host's strtod's.
 * scanf, getchar and the single character writers are here too: there is no standard input,
 * and a single character to standard output is taken and not shown.
 * Defined in libc_internal_scan.c, registered in libs.cpp. */

#include <retro_common_api.h>

#include "common/types.h"
#include "common/va_ctx.h"
#include "core/libraries/libc_internal/libc_internal_io.h"

RETRO_BEGIN_DECLS

/* The engine: reads @s by @format into what @list's pointers point at (@list is read on,
 * so the caller hands a copy of a va_list it does not own). The number of conversions
 * stored, or -1 when @s ends before the first. */
int libc_vsscanf_list(const char* s, const char* format, va_ctx_list_t* list);
/* The same from a file (one opened by the library's fopen; the standard input has nothing
 * to read). What was looked at and not taken is put back. */
int libc_vfscanf_list(OrbisFILE* file, const char* format, va_ctx_list_t* list);
/* The same from a wide string by a wide format (512 characters of format at most; its
 * characters above 255 match nothing). %s stores a narrow string, a character above 255 as
 * a '?', and %ls a wide one. */
int libc_vswscanf_list(const s32* s, const s32* format, va_ctx_list_t* list);
/* The bounds-checked form (Annex K): after the pointer of each %s, %c and %[ comes the
 * number of characters it holds; a string that does not fit there with its end is not
 * stored (an empty one is) and the reading ends */
int libc_vsscanf_s_list(const char* s, const char* format, va_ctx_list_t* list);
/* @value as the x87's 80-bit number, in @out's first 10 bytes, the other 6 zeroed */
void libc_double_to_x87(double value, u8 out[16]);

s32 PS4_SYSV_ABI internal_sscanf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vsscanf(const char* s, const char* format,
                                  const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_fscanf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vfscanf(OrbisFILE* file, const char* format,
                                  const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_swscanf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vswscanf(const s32* s, const s32* format, const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_sscanf_s(VA_ARGS);
s32 PS4_SYSV_ABI internal_vsscanf_s(const char* s, const char* format,
                                    const va_ctx_list_t* list);
/* No standard input: the end of the file at once (-1) */
s32 PS4_SYSV_ABI internal_scanf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vscanf(const char* format, const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_getchar(void);
/* To stdout and stderr: the character back, nothing shown (the log is written by the line,
 * which printf, puts and fputs give). To any other FILE: -1. */
s32 PS4_SYSV_ABI internal_fputc(s32 c, OrbisFILE* file);
s32 PS4_SYSV_ABI internal_putchar(s32 c);

RETRO_END_DECLS

#endif
