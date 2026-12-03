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

char* PS4_SYSV_ABI internal_strcpy(char* dest, const char* src);
char* PS4_SYSV_ABI internal_strrchr(const char* str, int c);
void* PS4_SYSV_ABI internal_memchr(const void* s, int c, size_t n);
void* PS4_SYSV_ABI internal_memrchr(const void* s, int c, size_t n);
size_t PS4_SYSV_ABI internal_strnlen(const char* s, size_t max);
/* 0 for a NULL @s */
size_t PS4_SYSV_ABI internal_strnlen_s(const char* s, size_t max);
size_t PS4_SYSV_ABI internal_strspn(const char* s, const char* accept);
size_t PS4_SYSV_ABI internal_strcspn(const char* s, const char* reject);
char* PS4_SYSV_ABI internal_strpbrk(const char* s, const char* accept);
/* strtok keeps where it was in one place for all threads, as the C standard has it */
char* PS4_SYSV_ABI internal_strtok(char* s, const char* delim);
char* PS4_SYSV_ABI internal_strtok_r(char* s, const char* delim, char** save);
/* On the library's heap (libc_internal_stdlib.c) */
char* PS4_SYSV_ABI internal_strdup(const char* s);
/* strcmp: the "C" locale */
s32 PS4_SYSV_ABI internal_strcoll(const char* a, const char* b);
size_t PS4_SYSV_ABI internal_strlcpy(char* dest, const char* src, size_t size);
size_t PS4_SYSV_ABI internal_strlcat(char* dest, const char* src, size_t size);
s32 PS4_SYSV_ABI internal_bcmp(const void* a, const void* b, size_t n);
void PS4_SYSV_ABI internal_bzero(void* s, size_t n);
void PS4_SYSV_ABI internal_bcopy(const void* src, void* dest, size_t n);

/* isalpha and the rest, tolower and toupper: by _Getpctype's table, so the "C" locale's
 * whatever the host's is; nonzero or 0 */
s32 PS4_SYSV_ABI internal_isalnum(s32 c);
s32 PS4_SYSV_ABI internal_isalpha(s32 c);
s32 PS4_SYSV_ABI internal_isblank(s32 c);
s32 PS4_SYSV_ABI internal_iscntrl(s32 c);
s32 PS4_SYSV_ABI internal_isdigit(s32 c);
s32 PS4_SYSV_ABI internal_isgraph(s32 c);
s32 PS4_SYSV_ABI internal_islower(s32 c);
s32 PS4_SYSV_ABI internal_isprint(s32 c);
s32 PS4_SYSV_ABI internal_ispunct(s32 c);
s32 PS4_SYSV_ABI internal_isspace(s32 c);
s32 PS4_SYSV_ABI internal_isupper(s32 c);
s32 PS4_SYSV_ABI internal_isxdigit(s32 c);
s32 PS4_SYSV_ABI internal_tolower(s32 c);
s32 PS4_SYSV_ABI internal_toupper(s32 c);
s32 PS4_SYSV_ABI internal_strcasecmp(const char* a, const char* b);
s32 PS4_SYSV_ABI internal_strncasecmp(const char* a, const char* b, size_t n);

/* strtol, strtoll, strtoul and strtoull are _Stoll and _Stoul (the caller's long is 64
 * bits); atoi, atol and atoll read base 10. strtod, strtof and atof are the host's. */
s32 PS4_SYSV_ABI internal_atoi(const char* s);
s64 PS4_SYSV_ABI internal_atoll(const char* s);
double PS4_SYSV_ABI internal_strtod(const char* s, char** end);
float PS4_SYSV_ABI internal_strtof(const char* s, char** end);
double PS4_SYSV_ABI internal_atof(const char* s);

/* The tables tolower and toupper read in the caller's own code, as _Getpctype's */
const s16* PS4_SYSV_ABI internal__Getptolower(void);
const s16* PS4_SYSV_ABI internal__Getptoupper(void);
/* The "C" locale's: the string itself; the length it has is returned */
size_t PS4_SYSV_ABI internal_strxfrm(char* dest, const char* src, size_t n);
/* Sets @n bytes, or the @smax there are and an error (EINVAL) when @n is more */
s32 PS4_SYSV_ABI internal_memset_s(void* s, size_t smax, s32 c, size_t n);

/* More of the strings: the C standard's and the ones the console's kernel's C library
 * (FreeBSD's) adds. strndup's memory is the library's heap's. */
char* PS4_SYSV_ABI internal_strndup(const char* s, size_t n);
char* PS4_SYSV_ABI internal_stpcpy(char* dest, const char* src);
char* PS4_SYSV_ABI internal_stpncpy(char* dest, const char* src, size_t n);
void* PS4_SYSV_ABI internal_memccpy(void* dest, const void* src, s32 c, size_t n);
void* PS4_SYSV_ABI internal_mempcpy(void* dest, const void* src, size_t n);
void* PS4_SYSV_ABI internal_memmem(const void* hay, size_t hay_len, const void* needle,
                                   size_t needle_len);
char* PS4_SYSV_ABI internal_strsep(char** stringp, const char* delim);
char* PS4_SYSV_ABI internal_strcasestr(const char* s, const char* find);
/* @find within the first @len characters of @s */
char* PS4_SYSV_ABI internal_strnstr(const char* s, const char* find, size_t len);
char* PS4_SYSV_ABI internal_index(const char* s, s32 c);
char* PS4_SYSV_ABI internal_rindex(const char* s, s32 c);
s32 PS4_SYSV_ABI internal_ffs(s32 value);
s32 PS4_SYSV_ABI internal_ffsll(s64 value);
s32 PS4_SYSV_ABI internal_fls(s32 value);
s32 PS4_SYSV_ABI internal_flsll(s64 value);
s32 PS4_SYSV_ABI internal_isascii(s32 c);
s32 PS4_SYSV_ABI internal_toascii(s32 c);
/* A constant string; "Unknown error" past the numbers the C standard and POSIX's oldest
 * have. strerror_r: 0, 22 for such a number, 34 when @buf is too small (it gets what fits) */
const char* PS4_SYSV_ABI internal_strerror(s32 errnum);
s32 PS4_SYSV_ABI internal_strerror_r(s32 errnum, char* buf, size_t len);

s32 PS4_SYSV_ABI internal_memmove_s(void* dest, size_t destsz, const void* src, size_t count);
s32 PS4_SYSV_ABI internal_strncat_s(char* dest, size_t destsz, const char* src, size_t count);
/* No environment (NULL), and the one locale, "C" (NULL for any other) */
char* PS4_SYSV_ABI internal_getenv(const char* name);
const char* PS4_SYSV_ABI internal_setlocale(s32 category, const char* locale);

RETRO_END_DECLS

#endif
