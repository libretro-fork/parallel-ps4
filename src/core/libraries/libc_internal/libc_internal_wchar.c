/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "core/libraries/libc_internal/libc_internal_stdlib.h"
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

s32 PS4_SYSV_ABI internal_mblen(const char* s, size_t n) {
    return internal_mbtowc(NULL, s, n);
}

s32 PS4_SYSV_ABI internal_mbtowc(libc_wchar_t* pwc, const char* s, size_t n) {
    if (s == NULL) {
        return 0; /* no states */
    }
    if (n == 0) {
        return -1;
    }
    if (pwc != NULL) {
        *pwc = (libc_wchar_t)(unsigned char)*s;
    }
    return *s != 0;
}

s32 PS4_SYSV_ABI internal_wctomb(char* s, libc_wchar_t wc) {
    if (s == NULL) {
        return 0;
    }
    if (wc < 0 || wc > 255) {
        return -1;
    }
    *s = (char)(unsigned char)wc;
    return 1;
}

size_t PS4_SYSV_ABI internal_mbstowcs(libc_wchar_t* dest, const char* src, size_t n) {
    size_t i;
    if (dest == NULL) {
        return strlen(src);
    }
    for (i = 0; i < n; i++) {
        dest[i] = (libc_wchar_t)(unsigned char)src[i];
        if (src[i] == 0) {
            break;
        }
    }
    return i;
}

size_t PS4_SYSV_ABI internal_wcstombs(char* dest, const libc_wchar_t* src, size_t n) {
    size_t i;
    for (i = 0; dest == NULL || i < n; i++) {
        if (src[i] < 0 || src[i] > 255) {
            return (size_t)-1;
        }
        if (dest != NULL) {
            dest[i] = (char)(unsigned char)src[i];
        }
        if (src[i] == 0) {
            break;
        }
    }
    return i;
}

s32 PS4_SYSV_ABI internal_btowc(s32 c) {
    return c == -1 ? -1 : (s32)(u8)c;
}

s32 PS4_SYSV_ABI internal_wctob(s32 wc) {
    return wc >= 0 && wc <= 255 ? wc : -1;
}

s32 PS4_SYSV_ABI internal_mbsinit(const void* state) {
    (void)state;
    return 1;
}

size_t PS4_SYSV_ABI internal_mbrlen(const char* s, size_t n, void* state) {
    return internal_mbrtowc(NULL, s, n, state);
}

size_t PS4_SYSV_ABI internal_mbrtowc(libc_wchar_t* pwc, const char* s, size_t n, void* state) {
    (void)state;
    if (s == NULL) {
        return 0;
    }
    if (n == 0) {
        return (size_t)-2;
    }
    if (pwc != NULL) {
        *pwc = (libc_wchar_t)(unsigned char)*s;
    }
    return *s != 0;
}

size_t PS4_SYSV_ABI internal_wcrtomb(char* s, libc_wchar_t wc, void* state) {
    (void)state;
    if (s == NULL) {
        return 1; /* as for the wide 0 */
    }
    if (wc < 0 || wc > 255) {
        return (size_t)-1;
    }
    *s = (char)(unsigned char)wc;
    return 1;
}

size_t PS4_SYSV_ABI internal_mbsrtowcs(libc_wchar_t* dest, const char** src, size_t n,
                                       void* state) {
    const char* s = *src;
    size_t i;
    (void)state;
    if (dest == NULL) {
        return strlen(s);
    }
    for (i = 0; i < n; i++) {
        dest[i] = (libc_wchar_t)(unsigned char)s[i];
        if (s[i] == 0) {
            *src = NULL;
            return i;
        }
    }
    *src = s + i;
    return i;
}

size_t PS4_SYSV_ABI internal_wcsrtombs(char* dest, const libc_wchar_t** src, size_t n,
                                       void* state) {
    const libc_wchar_t* s = *src;
    size_t i;
    (void)state;
    for (i = 0; dest == NULL || i < n; i++) {
        if (s[i] < 0 || s[i] > 255) {
            if (dest != NULL) {
                *src = s + i;
            }
            return (size_t)-1;
        }
        if (dest != NULL) {
            dest[i] = (char)(unsigned char)s[i];
        }
        if (s[i] == 0) {
            if (dest != NULL) {
                *src = NULL;
            }
            return i;
        }
    }
    *src = s + i;
    return i;
}

/* The longest number read from a wide string: its characters below 128 up to here are
 * handed to the narrow reader, which stops where the number does */
#define WIDE_NUMBER_MAX 127

static size_t narrow_number(const libc_wchar_t* s, char* text) {
    size_t i = 0;
    while (i < WIDE_NUMBER_MAX && s[i] > 0 && s[i] < 128) {
        text[i] = (char)s[i];
        i++;
    }
    text[i] = 0;
    return i;
}

s64 PS4_SYSV_ABI internal_wcstoll(const libc_wchar_t* s, libc_wchar_t** end, s32 base) {
    char text[WIDE_NUMBER_MAX + 1];
    char* stop;
    s64 value;
    narrow_number(s, text);
    value = internal__Stoll(text, &stop, base);
    if (end != NULL) {
        *end = (libc_wchar_t*)s + (stop - text);
    }
    return value;
}

u64 PS4_SYSV_ABI internal_wcstoull(const libc_wchar_t* s, libc_wchar_t** end, s32 base) {
    char text[WIDE_NUMBER_MAX + 1];
    char* stop;
    u64 value;
    narrow_number(s, text);
    value = internal__Stoul(text, &stop, base);
    if (end != NULL) {
        *end = (libc_wchar_t*)s + (stop - text);
    }
    return value;
}

double PS4_SYSV_ABI internal_wcstod(const libc_wchar_t* s, libc_wchar_t** end) {
    char text[WIDE_NUMBER_MAX + 1];
    char* stop;
    double value;
    narrow_number(s, text);
    value = internal_strtod(text, &stop);
    if (end != NULL) {
        *end = (libc_wchar_t*)s + (stop - text);
    }
    return value;
}

float PS4_SYSV_ABI internal_wcstof(const libc_wchar_t* s, libc_wchar_t** end) {
    return (float)internal_wcstod(s, end);
}

size_t PS4_SYSV_ABI internal_wcsnlen(const libc_wchar_t* s, size_t max) {
    size_t n = 0;
    while (n < max && s[n] != 0) {
        n++;
    }
    return n;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcpcpy(libc_wchar_t* dest, const libc_wchar_t* src) {
    while ((*dest = *src++) != 0) {
        dest++;
    }
    return dest;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcpncpy(libc_wchar_t* dest, const libc_wchar_t* src,
                                            size_t n) {
    size_t i = 0;
    libc_wchar_t* end;
    for (; i < n && src[i] != 0; i++) {
        dest[i] = src[i];
    }
    end = dest + i;
    for (; i < n; i++) {
        dest[i] = 0;
    }
    return end;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcsdup(const libc_wchar_t* s) {
    const size_t bytes = (internal_wcslen(s) + 1) * sizeof(libc_wchar_t);
    libc_wchar_t* const copy = (libc_wchar_t*)internal_malloc(bytes);
    if (copy != NULL) {
        memcpy(copy, s, bytes);
    }
    return copy;
}

s32 PS4_SYSV_ABI internal_wcsncasecmp(const libc_wchar_t* a, const libc_wchar_t* b, size_t n) {
    for (; n > 0; a++, b++, n--) {
        const libc_wchar_t x = internal_towlower(*a);
        const libc_wchar_t y = internal_towlower(*b);
        if (x != y) {
            return x < y ? -1 : 1;
        }
        if (x == 0) {
            break;
        }
    }
    return 0;
}

s32 PS4_SYSV_ABI internal_wcscasecmp(const libc_wchar_t* a, const libc_wchar_t* b) {
    return internal_wcsncasecmp(a, b, (size_t)-1);
}

s32 PS4_SYSV_ABI internal_wcscoll(const libc_wchar_t* a, const libc_wchar_t* b) {
    return internal_wcscmp(a, b);
}

size_t PS4_SYSV_ABI internal_wcsxfrm(libc_wchar_t* dest, const libc_wchar_t* src, size_t n) {
    const size_t len = internal_wcslen(src);
    if (n != 0) {
        const size_t kept = len < n ? len : n - 1;
        memcpy(dest, src, kept * sizeof(libc_wchar_t));
        dest[kept] = 0;
    }
    return len;
}

libc_wchar_t* PS4_SYSV_ABI internal_wcstok(libc_wchar_t* s, const libc_wchar_t* delim,
                                           libc_wchar_t** save) {
    libc_wchar_t* start;
    if (s == NULL) {
        s = *save;
    }
    if (s == NULL) {
        return NULL;
    }
    s += internal_wcsspn(s, delim);
    if (*s == 0) {
        *save = NULL;
        return NULL;
    }
    start = s;
    s += internal_wcscspn(s, delim);
    if (*s != 0) {
        *s = 0;
        *save = s + 1;
    } else {
        *save = NULL;
    }
    return start;
}

s32 PS4_SYSV_ABI internal_iswcntrl(s32 c) {
    return c >= 0 && c < 128 ? internal_iscntrl(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswgraph(s32 c) {
    return c >= 0 && c < 128 ? internal_isgraph(c) : 0;
}

s32 PS4_SYSV_ABI internal_iswblank(s32 c) {
    return c == ' ' || c == '\t';
}

/* The classes by name: wctype gives a number for iswctype, 0 for a name that is none */
typedef s32(PS4_SYSV_ABI* wide_class_fn)(s32 c);
static const struct {
    const char* name;
    wide_class_fn is;
} wide_classes[] = {
    {"alnum", internal_iswalnum}, {"alpha", internal_iswalpha}, {"blank", internal_iswblank},
    {"cntrl", internal_iswcntrl}, {"digit", internal_iswdigit}, {"graph", internal_iswgraph},
    {"lower", internal_iswlower}, {"print", internal_iswprint}, {"punct", internal_iswpunct},
    {"space", internal_iswspace}, {"upper", internal_iswupper}, {"xdigit", internal_iswxdigit},
};
#define WIDE_CLASSES (sizeof(wide_classes) / sizeof(wide_classes[0]))

u64 PS4_SYSV_ABI internal_wctype(const char* name) {
    size_t i;
    for (i = 0; i < WIDE_CLASSES; i++) {
        if (strcmp(name, wide_classes[i].name) == 0) {
            return i + 1;
        }
    }
    return 0;
}

s32 PS4_SYSV_ABI internal_iswctype(s32 c, u64 type) {
    return type >= 1 && type <= WIDE_CLASSES ? wide_classes[type - 1].is(c) : 0;
}

/* The two mappings by name: 1 "tolower", 2 "toupper" */
u64 PS4_SYSV_ABI internal_wctrans(const char* name) {
    return strcmp(name, "tolower") == 0 ? 1 : strcmp(name, "toupper") == 0 ? 2 : 0;
}

s32 PS4_SYSV_ABI internal_towctrans(s32 c, u64 trans) {
    return trans == 1 ? internal_towlower(c) : trans == 2 ? internal_towupper(c) : c;
}
