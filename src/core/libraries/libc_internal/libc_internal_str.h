/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_STR_H
#define SHADPS4_LIBC_INTERNAL_STR_H

/* libSceLibcInternal's string functions: the host's. Defined in libc_internal_str.c,
 * registered in libs.cpp. */

#include <stddef.h>

#include <retro_common_api.h>

#include "common/types.h"

RETRO_BEGIN_DECLS

s32 PS4_SYSV_ABI internal_strcpy_s(char* dest, size_t dest_size, const char* src);
s32 PS4_SYSV_ABI internal_strcat_s(char* dest, size_t dest_size, const char* src);
s32 PS4_SYSV_ABI internal_strcmp(const char* str1, const char* str2);
s32 PS4_SYSV_ABI internal_strncmp(const char* str1, const char* str2, size_t num);
size_t PS4_SYSV_ABI internal_strlen(const char* str);
char* PS4_SYSV_ABI internal_strncpy(char* dest, const char* src, size_t count);
s32 PS4_SYSV_ABI internal_strncpy_s(char* dest, size_t destsz, const char* src, size_t count);
char* PS4_SYSV_ABI internal_strcat(char* dest, const char* src);
const char* PS4_SYSV_ABI internal_strchr(const char* str, int c);
const char* PS4_SYSV_ABI internal_strstr(const char* str, const char* find);
char* PS4_SYSV_ABI internal_strncat(char* dest, const char* src, size_t count);

/* The library's strtoul and strtoll (its _Stoul and _Stoll, which those are made of): white
 * space, a sign, "0x" or "0" when @base is 16 or 0, then digits; @endptr (when not NULL) gets
 * where the number ended, or @str when there was none or @base is not one. Too large a
 * number gives the largest (the most negative for a negative _Stoll); the library's errno is
 * not set, which the core's own library has no part in. */
u64 PS4_SYSV_ABI internal__Stoul(const char* str, char** endptr, int base);
s64 PS4_SYSV_ABI internal__Stoll(const char* str, char** endptr, int base);

/* The table isdigit, isalpha and the rest read in the caller's own code, by character from
 * -1 (EOF) to 255: the "C" locale's, in the bits the callers test */
const s16* PS4_SYSV_ABI internal__Getpctype(void);

RETRO_END_DECLS

#endif
