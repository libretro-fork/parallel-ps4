/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "core/libraries/libc_internal/libc_internal_str.h"
#include "core/libraries/libc_internal/libc_internal_wchar.h"

size_t PS4_SYSV_ABI internal_wcslen(const libc_wchar_t* s) {
    size_t n = 0;
    while (s[n] != 0) {
        n++;
    }
    return n;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcscpy(libc_wchar_t* dest, const libc_wchar_t* src) {
    libc_wchar_t* d = dest;
    while ((*d++ = *src++) != 0) {
    }
    return dest;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcsncpy(libc_wchar_t* dest, const libc_wchar_t* src,
                                            size_t n) {
    size_t i = 0;
    for (; i < n && src[i] != 0; i++) {
        dest[i] = src[i];
    }
    for (; i < n; i++) {
        dest[i] = 0;
    }
    return dest;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcscat(libc_wchar_t* dest, const libc_wchar_t* src) {
    internal_wcscpy(dest + internal_wcslen(dest), src);
    return dest;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcsncat(libc_wchar_t* dest, const libc_wchar_t* src,
                                            size_t n) {
    libc_wchar_t* d = dest + internal_wcslen(dest);
    for (; n > 0 && *src != 0; n--) {
        *d++ = *src++;
    }
    *d = 0;
    return dest;
}

s32 PS4_SYSV_ABI internal_wcsncmp(const libc_wchar_t* a, const libc_wchar_t* b, size_t n) {
    for (; n > 0; a++, b++, n--) {
        if (*a != *b) {
            return *a < *b ? -1 : 1;
        }
        if (*a == 0) {
            break;
        }
    }
    return 0;
}

s32 PS4_SYSV_ABI internal_wcscmp(const libc_wchar_t* a, const libc_wchar_t* b) {
    return internal_wcsncmp(a, b, (size_t)-1);
}

libc_wchar_t* PS4_SYSV_ABI internal_wcschr(const libc_wchar_t* s, libc_wchar_t c) {
    for (;; s++) {
        if (*s == c) {
            return (libc_wchar_t*)s;
        }
        if (*s == 0) {
            return NULL;
        }
    }
}

libc_wchar_t* PS4_SYSV_ABI internal_wcsrchr(const libc_wchar_t* s, libc_wchar_t c) {
    const libc_wchar_t* last = NULL;
    for (;; s++) {
        if (*s == c) {
            last = s;
        }
        if (*s == 0) {
            return (libc_wchar_t*)last;
        }
    }
}

libc_wchar_t* PS4_SYSV_ABI internal_wcsstr(const libc_wchar_t* s, const libc_wchar_t* find) {
    const size_t n = internal_wcslen(find);
    if (n == 0) {
        return (libc_wchar_t*)s;
    }
    for (; *s != 0; s++) {
        if (*s == *find && internal_wcsncmp(s, find, n) == 0) {
            return (libc_wchar_t*)s;
        }
    }
    return NULL;
}

size_t PS4_SYSV_ABI internal_wcsspn(const libc_wchar_t* s, const libc_wchar_t* accept) {
    size_t n = 0;
    while (s[n] != 0 && internal_wcschr(accept, s[n]) != NULL) {
        n++;
    }
    return n;
}

size_t PS4_SYSV_ABI internal_wcscspn(const libc_wchar_t* s, const libc_wchar_t* reject) {
    size_t n = 0;
    while (s[n] != 0 && internal_wcschr(reject, s[n]) == NULL) {
        n++;
    }
    return n;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcspbrk(const libc_wchar_t* s, const libc_wchar_t* accept) {
    s += internal_wcscspn(s, accept);
    return *s != 0 ? (libc_wchar_t*)s : NULL;
}

libc_wchar_t* PS4_SYSV_ABI internal_wmemcpy(libc_wchar_t* dest, const libc_wchar_t* src,
                                            size_t n) {
    return (libc_wchar_t*)memcpy(dest, src, n * sizeof(libc_wchar_t));
}

libc_wchar_t* PS4_SYSV_ABI internal_wmemmove(libc_wchar_t* dest, const libc_wchar_t* src,
                                             size_t n) {
    return (libc_wchar_t*)memmove(dest, src, n * sizeof(libc_wchar_t));
}

libc_wchar_t* PS4_SYSV_ABI internal_wmemset(libc_wchar_t* dest, libc_wchar_t c, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        dest[i] = c;
    }
    return dest;
}

s32 PS4_SYSV_ABI internal_wmemcmp(const libc_wchar_t* a, const libc_wchar_t* b, size_t n) {
    for (; n > 0; a++, b++, n--) {
        if (*a != *b) {
            return *a < *b ? -1 : 1;
        }
    }
    return 0;
}

libc_wchar_t* PS4_SYSV_ABI internal_wmemchr(const libc_wchar_t* s, libc_wchar_t c, size_t n) {
    for (; n > 0; s++, n--) {
        if (*s == c) {
            return (libc_wchar_t*)s;
        }
    }
    return NULL;
}

s32 PS4_SYSV_ABI internal_iswalnum(s32 c) {
    return c >= 0 && c < 128 ? internal_isalnum(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswalpha(s32 c) {
    return c >= 0 && c < 128 ? internal_isalpha(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswdigit(s32 c) {
    return c >= 0 && c < 128 ? internal_isdigit(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswlower(s32 c) {
    return c >= 0 && c < 128 ? internal_islower(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswprint(s32 c) {
    return c >= 0 && c < 128 ? internal_isprint(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswpunct(s32 c) {
    return c >= 0 && c < 128 ? internal_ispunct(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswspace(s32 c) {
    return c >= 0 && c < 128 ? internal_isspace(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswupper(s32 c) {
    return c >= 0 && c < 128 ? internal_isupper(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswxdigit(s32 c) {
    return c >= 0 && c < 128 ? internal_isxdigit(c) : 0;
}

s32 PS4_SYSV_ABI internal_towlower(s32 c) {
    return c >= 0 && c < 128 ? internal_tolower(c) : c;
}

s32 PS4_SYSV_ABI internal_towupper(s32 c) {
    return c >= 0 && c < 128 ? internal_toupper(c) : c;
}
