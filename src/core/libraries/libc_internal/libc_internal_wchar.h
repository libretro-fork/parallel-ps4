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

RETRO_END_DECLS

#endif
