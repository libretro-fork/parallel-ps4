/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_WCHAR_H
#define SHADPS4_LIBC_INTERNAL_WCHAR_H

/* libSceLibcInternal's wide strings. The caller's wchar_t is 32 bits whatever the host's
 * is (16 on Windows), so none of this is the host's: libc_wchar_t and loops. The character
 * functions are the "C" locale's: the narrow ones' answers up to 127, nothing above.
 * Defined in libc_internal_wchar.c, registered in libs.cpp. */

#include <stddef.h>

#include <retro_common_api.h>

#include "common/types.h"

RETRO_BEGIN_DECLS

typedef s32 libc_wchar_t;

size_t PS4_SYSV_ABI internal_wcslen(const libc_wchar_t* s);
libc_wchar_t* PS4_SYSV_ABI internal_wcscpy(libc_wchar_t* dest, const libc_wchar_t* src);
libc_wchar_t* PS4_SYSV_ABI internal_wcsncpy(libc_wchar_t* dest, const libc_wchar_t* src,
                                            size_t n);
libc_wchar_t* PS4_SYSV_ABI internal_wcscat(libc_wchar_t* dest, const libc_wchar_t* src);
libc_wchar_t* PS4_SYSV_ABI internal_wcsncat(libc_wchar_t* dest, const libc_wchar_t* src,
                                            size_t n);
s32 PS4_SYSV_ABI internal_wcscmp(const libc_wchar_t* a, const libc_wchar_t* b);
s32 PS4_SYSV_ABI internal_wcsncmp(const libc_wchar_t* a, const libc_wchar_t* b, size_t n);
libc_wchar_t* PS4_SYSV_ABI internal_wcschr(const libc_wchar_t* s, libc_wchar_t c);
libc_wchar_t* PS4_SYSV_ABI internal_wcsrchr(const libc_wchar_t* s, libc_wchar_t c);
libc_wchar_t* PS4_SYSV_ABI internal_wcsstr(const libc_wchar_t* s, const libc_wchar_t* find);
size_t PS4_SYSV_ABI internal_wcsspn(const libc_wchar_t* s, const libc_wchar_t* accept);
size_t PS4_SYSV_ABI internal_wcscspn(const libc_wchar_t* s, const libc_wchar_t* reject);
libc_wchar_t* PS4_SYSV_ABI internal_wcspbrk(const libc_wchar_t* s, const libc_wchar_t* accept);
libc_wchar_t* PS4_SYSV_ABI internal_wmemcpy(libc_wchar_t* dest, const libc_wchar_t* src,
                                            size_t n);
libc_wchar_t* PS4_SYSV_ABI internal_wmemmove(libc_wchar_t* dest, const libc_wchar_t* src,
                                             size_t n);
libc_wchar_t* PS4_SYSV_ABI internal_wmemset(libc_wchar_t* dest, libc_wchar_t c, size_t n);
s32 PS4_SYSV_ABI internal_wmemcmp(const libc_wchar_t* a, const libc_wchar_t* b, size_t n);
libc_wchar_t* PS4_SYSV_ABI internal_wmemchr(const libc_wchar_t* s, libc_wchar_t c, size_t n);

s32 PS4_SYSV_ABI internal_iswalnum(s32 c);
s32 PS4_SYSV_ABI internal_iswalpha(s32 c);
s32 PS4_SYSV_ABI internal_iswdigit(s32 c);
s32 PS4_SYSV_ABI internal_iswlower(s32 c);
s32 PS4_SYSV_ABI internal_iswprint(s32 c);
s32 PS4_SYSV_ABI internal_iswpunct(s32 c);
s32 PS4_SYSV_ABI internal_iswspace(s32 c);
s32 PS4_SYSV_ABI internal_iswupper(s32 c);
s32 PS4_SYSV_ABI internal_iswxdigit(s32 c);
s32 PS4_SYSV_ABI internal_towlower(s32 c);
s32 PS4_SYSV_ABI internal_towupper(s32 c);

/* Between the caller's strings and its wide strings, by the C standard's "C" locale: one
 * byte is one character and the character is the byte's value, so nothing has a state and
 * the mbstate_t given is not looked at. Not UTF-8. A wide character above 255 has no byte:
 * -1 (as a size_t where a size_t is returned). */
s32 PS4_SYSV_ABI internal_mblen(const char* s, size_t n);
s32 PS4_SYSV_ABI internal_mbtowc(libc_wchar_t* pwc, const char* s, size_t n);
s32 PS4_SYSV_ABI internal_wctomb(char* s, libc_wchar_t wc);
size_t PS4_SYSV_ABI internal_mbstowcs(libc_wchar_t* dest, const char* src, size_t n);
size_t PS4_SYSV_ABI internal_wcstombs(char* dest, const libc_wchar_t* src, size_t n);
s32 PS4_SYSV_ABI internal_btowc(s32 c);
s32 PS4_SYSV_ABI internal_wctob(s32 wc);
s32 PS4_SYSV_ABI internal_mbsinit(const void* state);
size_t PS4_SYSV_ABI internal_mbrlen(const char* s, size_t n, void* state);
size_t PS4_SYSV_ABI internal_mbrtowc(libc_wchar_t* pwc, const char* s, size_t n, void* state);
size_t PS4_SYSV_ABI internal_wcrtomb(char* s, libc_wchar_t wc, void* state);
size_t PS4_SYSV_ABI internal_mbsrtowcs(libc_wchar_t* dest, const char** src, size_t n,
                                       void* state);
size_t PS4_SYSV_ABI internal_wcsrtombs(char* dest, const libc_wchar_t** src, size_t n,
                                       void* state);
/* Numbers in wide strings: the narrow readers' (strtol and the rest), on the wide string's
 * characters below 128; @end, when not NULL, gets where the number ended */
s64 PS4_SYSV_ABI internal_wcstoll(const libc_wchar_t* s, libc_wchar_t** end, s32 base);
u64 PS4_SYSV_ABI internal_wcstoull(const libc_wchar_t* s, libc_wchar_t** end, s32 base);
double PS4_SYSV_ABI internal_wcstod(const libc_wchar_t* s, libc_wchar_t** end);
float PS4_SYSV_ABI internal_wcstof(const libc_wchar_t* s, libc_wchar_t** end);

/* More of the wide strings. wcsdup's memory is the library's heap's. wcscoll and wcsxfrm
 * are the "C" locale's (the characters' own order). */
size_t PS4_SYSV_ABI internal_wcsnlen(const libc_wchar_t* s, size_t max);
libc_wchar_t* PS4_SYSV_ABI internal_wcpcpy(libc_wchar_t* dest, const libc_wchar_t* src);
libc_wchar_t* PS4_SYSV_ABI internal_wcpncpy(libc_wchar_t* dest, const libc_wchar_t* src,
                                            size_t n);
libc_wchar_t* PS4_SYSV_ABI internal_wcsdup(const libc_wchar_t* s);
s32 PS4_SYSV_ABI internal_wcscasecmp(const libc_wchar_t* a, const libc_wchar_t* b);
s32 PS4_SYSV_ABI internal_wcsncasecmp(const libc_wchar_t* a, const libc_wchar_t* b, size_t n);
s32 PS4_SYSV_ABI internal_wcscoll(const libc_wchar_t* a, const libc_wchar_t* b);
size_t PS4_SYSV_ABI internal_wcsxfrm(libc_wchar_t* dest, const libc_wchar_t* src, size_t n);
libc_wchar_t* PS4_SYSV_ABI internal_wcstok(libc_wchar_t* s, const libc_wchar_t* delim,
                                           libc_wchar_t** save);
s32 PS4_SYSV_ABI internal_iswcntrl(s32 c);
s32 PS4_SYSV_ABI internal_iswgraph(s32 c);
s32 PS4_SYSV_ABI internal_iswblank(s32 c);
u64 PS4_SYSV_ABI internal_wctype(const char* name);
s32 PS4_SYSV_ABI internal_iswctype(s32 c, u64 type);
u64 PS4_SYSV_ABI internal_wctrans(const char* name);
s32 PS4_SYSV_ABI internal_towctrans(s32 c, u64 trans);

RETRO_END_DECLS

#endif
