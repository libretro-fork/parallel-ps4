/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

#include "core/libraries/libc_internal/libc_internal_stdlib.h"
#include "core/libraries/libc_internal/libc_internal_str.h"

#define POSIX_EINVAL_STR 22
#define POSIX_ERANGE_STR 34

/* The bounds-checked forms (the C standard's Annex K), the same on every host: what does
 * not fit is not copied, the destination made an empty string, and 22 (a NULL, a size of
 * 0, no end within the size) or 34 (too long) given. The host's own on Windows stopped the
 * whole process on such a call, and elsewhere the size was not looked at. */
s32 PS4_SYSV_ABI internal_strcpy_s(char* dest, size_t dest_size, const char* src) {
    size_t n;
    if (dest == NULL || dest_size == 0) {
        return POSIX_EINVAL_STR;
    }
    if (src == NULL) {
        dest[0] = 0;
        return POSIX_EINVAL_STR;
    }
    n = internal_strnlen(src, dest_size);
    if (n >= dest_size) {
        dest[0] = 0;
        return POSIX_ERANGE_STR;
    }
    memmove(dest, src, n + 1);
    return 0;
}

s32 PS4_SYSV_ABI internal_strcat_s(char* dest, size_t dest_size, const char* src) {
    return internal_strncat_s(dest, dest_size, src, (size_t)-1);
}

s32 PS4_SYSV_ABI internal_strcmp(const char* str1, const char* str2) {
    return strcmp(str1, str2);
}

s32 PS4_SYSV_ABI internal_strncmp(const char* str1, const char* str2, size_t num) {
    return strncmp(str1, str2, num);
}

size_t PS4_SYSV_ABI internal_strlen(const char* str) {
    return strlen(str);
}

char* PS4_SYSV_ABI internal_strncpy(char* dest, const char* src, size_t count) {
    return strncpy(dest, src, count);
}

s32 PS4_SYSV_ABI internal_strncpy_s(char* dest, size_t destsz, const char* src, size_t count) {
    size_t n;
    if (dest == NULL || destsz == 0) {
        return POSIX_EINVAL_STR;
    }
    if (src == NULL) {
        dest[0] = 0;
        return POSIX_EINVAL_STR;
    }
    n = internal_strnlen(src, count);
    if (n >= destsz) {
        dest[0] = 0;
        return POSIX_ERANGE_STR;
    }
    memmove(dest, src, n);
    dest[n] = 0;
    return 0;
}

char* PS4_SYSV_ABI internal_strcat(char* dest, const char* src) {
    return strcat(dest, src);
}

const char* PS4_SYSV_ABI internal_strchr(const char* str, int c) {
    return strchr(str, c);
}

const char* PS4_SYSV_ABI internal_strstr(const char* str, const char* find) {
    return strstr(str, find);
}

char* PS4_SYSV_ABI internal_strncat(char* dest, const char* src, size_t count) {
    return strncat(dest, src, count);
}

static int digit_of(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'Z') {
        return c - 'A' + 10;
    }
    return 99;
}

/* The digits of a number as strtoul reads one. @negative is set for a '-'; @over when the
 * digits do not fit 64 bits (the value is then all ones). */
static u64 parse_number(const char* str, char** endptr, int base, int* negative, int* over) {
    const char* s = str;
    const char* digits;
    u64 value = 0;
    *negative = 0;
    *over = 0;
    if (endptr != NULL) {
        *endptr = (char*)str;
    }
    if (base < 0 || base == 1 || base > 36) {
        return 0;
    }
    while (*s == ' ' || (*s >= '\t' && *s <= '\r')) {
        s++;
    }
    if (*s == '-' || *s == '+') {
        *negative = *s == '-';
        s++;
    }
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
        digit_of(s[2]) < 16) {
        s += 2;
        base = 16;
    } else if (base == 0) {
        base = s[0] == '0' ? 8 : 10;
    }
    digits = s;
    for (; digit_of(*s) < base; s++) {
        const u64 d = (u64)digit_of(*s);
        if (value > (~(u64)0 - d) / (u64)base) {
            *over = 1;
        } else {
            value = value * (u64)base + d;
        }
    }
    if (s == digits) {
        return 0;
    }
    if (endptr != NULL) {
        *endptr = (char*)s;
    }
    return *over ? ~(u64)0 : value;
}

u64 PS4_SYSV_ABI internal__Stoul(const char* str, char** endptr, int base) {
    int negative, over;
    const u64 value = parse_number(str, endptr, base, &negative, &over);
    return negative && !over ? (u64)0 - value : value;
}

s64 PS4_SYSV_ABI internal__Stoll(const char* str, char** endptr, int base) {
    const u64 most = (u64)1 << 63;
    int negative, over;
    const u64 value = parse_number(str, endptr, base, &negative, &over);
    if (negative) {
        return over || value >= most ? (s64)most : -(s64)value;
    }
    return over || value >= most ? (s64)(most - 1) : (s64)value;
}

#define CT_XB 0x400 /* the tab, a blank that is not the space */
#define CT_BB 0x80  /* control characters */
#define CT_CN 0x40  /* tab, line feed, vertical tab, form feed, carriage return */
#define CT_DI 0x20  /* 0-9 */
#define CT_LO 0x10  /* a-z */
#define CT_PU 0x08  /* punctuation */
#define CT_SP 0x04  /* the space */
#define CT_UP 0x02  /* A-Z */
#define CT_XD 0x01  /* 0-9, A-F, a-f */

#define CT_C CT_BB
#define CT_W (CT_CN | CT_BB)
#define CT_P CT_PU
#define CT_D (CT_DI | CT_XD)
#define CT_UX (CT_UP | CT_XD)
#define CT_U CT_UP
#define CT_LX (CT_LO | CT_XD)
#define CT_L CT_LO

/* Entry 0 is EOF's; the characters from 128 up are nothing in the "C" locale */
static const s16 ctype_table[257] = {
    0,
    CT_C, CT_C, CT_C, CT_C, CT_C, CT_C, CT_C, CT_C,
    CT_C, CT_XB | CT_W, CT_W, CT_W, CT_W, CT_W, CT_C, CT_C,
    CT_C, CT_C, CT_C, CT_C, CT_C, CT_C, CT_C, CT_C,
    CT_C, CT_C, CT_C, CT_C, CT_C, CT_C, CT_C, CT_C,
    CT_SP, CT_P, CT_P, CT_P, CT_P, CT_P, CT_P, CT_P,
    CT_P, CT_P, CT_P, CT_P, CT_P, CT_P, CT_P, CT_P,
    CT_D, CT_D, CT_D, CT_D, CT_D, CT_D, CT_D, CT_D,
    CT_D, CT_D, CT_P, CT_P, CT_P, CT_P, CT_P, CT_P,
    CT_P, CT_UX, CT_UX, CT_UX, CT_UX, CT_UX, CT_UX, CT_U,
    CT_U, CT_U, CT_U, CT_U, CT_U, CT_U, CT_U, CT_U,
    CT_U, CT_U, CT_U, CT_U, CT_U, CT_U, CT_U, CT_U,
    CT_U, CT_U, CT_U, CT_P, CT_P, CT_P, CT_P, CT_P,
    CT_P, CT_LX, CT_LX, CT_LX, CT_LX, CT_LX, CT_LX, CT_L,
    CT_L, CT_L, CT_L, CT_L, CT_L, CT_L, CT_L, CT_L,
    CT_L, CT_L, CT_L, CT_L, CT_L, CT_L, CT_L, CT_L,
    CT_L, CT_L, CT_L, CT_P, CT_P, CT_P, CT_P, CT_C
};

const s16* PS4_SYSV_ABI internal__Getpctype(void) {
    return ctype_table + 1;
}

char* PS4_SYSV_ABI internal_strcpy(char* dest, const char* src) {
    return strcpy(dest, src);
}

char* PS4_SYSV_ABI internal_strrchr(const char* str, int c) {
    return (char*)strrchr(str, c);
}

void* PS4_SYSV_ABI internal_memchr(const void* s, int c, size_t n) {
    return (void*)memchr(s, c, n);
}

void* PS4_SYSV_ABI internal_memrchr(const void* s, int c, size_t n) {
    const u8* const p = (const u8*)s;
    while (n-- > 0) {
        if (p[n] == (u8)c) {
            return (void*)(p + n);
        }
    }
    return NULL;
}

size_t PS4_SYSV_ABI internal_strnlen(const char* s, size_t max) {
    size_t n = 0;
    while (n < max && s[n] != '\0') {
        n++;
    }
    return n;
}

size_t PS4_SYSV_ABI internal_strnlen_s(const char* s, size_t max) {
    return s != NULL ? internal_strnlen(s, max) : 0;
}

size_t PS4_SYSV_ABI internal_strspn(const char* s, const char* accept) {
    return strspn(s, accept);
}

size_t PS4_SYSV_ABI internal_strcspn(const char* s, const char* reject) {
    return strcspn(s, reject);
}

char* PS4_SYSV_ABI internal_strpbrk(const char* s, const char* accept) {
    return (char*)strpbrk(s, accept);
}

char* PS4_SYSV_ABI internal_strtok_r(char* s, const char* delim, char** save) {
    char* end;
    if (s == NULL) {
        s = *save;
    }
    if (s == NULL) {
        return NULL;
    }
    s += strspn(s, delim);
    if (*s == '\0') {
        *save = NULL;
        return NULL;
    }
    end = s + strcspn(s, delim);
    if (*end != '\0') {
        *end++ = '\0';
        *save = end;
    } else {
        *save = NULL;
    }
    return s;
}

char* PS4_SYSV_ABI internal_strtok(char* s, const char* delim) {
    static char* save;
    return internal_strtok_r(s, delim, &save);
}

char* PS4_SYSV_ABI internal_strdup(const char* s) {
    const size_t n = strlen(s) + 1;
    char* const copy = (char*)internal_malloc(n);
    if (copy != NULL) {
        memcpy(copy, s, n);
    }
    return copy;
}

s32 PS4_SYSV_ABI internal_strcoll(const char* a, const char* b) {
    return strcmp(a, b);
}

size_t PS4_SYSV_ABI internal_strlcpy(char* dest, const char* src, size_t size) {
    return strlcpy(dest, src, size);
}

size_t PS4_SYSV_ABI internal_strlcat(char* dest, const char* src, size_t size) {
    return strlcat(dest, src, size);
}

s32 PS4_SYSV_ABI internal_bcmp(const void* a, const void* b, size_t n) {
    return memcmp(a, b, n) != 0;
}

void PS4_SYSV_ABI internal_bzero(void* s, size_t n) {
    memset(s, 0, n);
}

void PS4_SYSV_ABI internal_bcopy(const void* src, void* dest, size_t n) {
    memmove(dest, src, n);
}

/* The character functions, from the table: the "C" locale whatever the host's is. A
 * character outside EOF to 255 is nothing. */
static int ct(int c, int bits) {
    return c >= -1 && c <= 255 ? ctype_table[c + 1] & bits : 0;
}

s32 PS4_SYSV_ABI internal_isalnum(s32 c) {
    return ct(c, CT_DI | CT_LO | CT_UP);
}
s32 PS4_SYSV_ABI internal_isalpha(s32 c) {
    return ct(c, CT_LO | CT_UP);
}
s32 PS4_SYSV_ABI internal_isblank(s32 c) {
    return ct(c, CT_SP | CT_XB);
}
s32 PS4_SYSV_ABI internal_iscntrl(s32 c) {
    return ct(c, CT_BB);
}
s32 PS4_SYSV_ABI internal_isdigit(s32 c) {
    return ct(c, CT_DI);
}
s32 PS4_SYSV_ABI internal_isgraph(s32 c) {
    return ct(c, CT_DI | CT_LO | CT_PU | CT_UP);
}
s32 PS4_SYSV_ABI internal_islower(s32 c) {
    return ct(c, CT_LO);
}
s32 PS4_SYSV_ABI internal_isprint(s32 c) {
    return ct(c, CT_DI | CT_LO | CT_PU | CT_SP | CT_UP);
}
s32 PS4_SYSV_ABI internal_ispunct(s32 c) {
    return ct(c, CT_PU);
}
s32 PS4_SYSV_ABI internal_isspace(s32 c) {
    return ct(c, CT_CN | CT_SP);
}
s32 PS4_SYSV_ABI internal_isupper(s32 c) {
    return ct(c, CT_UP);
}
s32 PS4_SYSV_ABI internal_isxdigit(s32 c) {
    return ct(c, CT_XD);
}
s32 PS4_SYSV_ABI internal_tolower(s32 c) {
    return ct(c, CT_UP) ? c + ('a' - 'A') : c;
}
s32 PS4_SYSV_ABI internal_toupper(s32 c) {
    return ct(c, CT_LO) ? c - ('a' - 'A') : c;
}

s32 PS4_SYSV_ABI internal_strncasecmp(const char* a, const char* b, size_t n) {
    for (; n > 0; a++, b++, n--) {
        const int ca = internal_tolower((u8)*a);
        const int cb = internal_tolower((u8)*b);
        if (ca != cb || ca == 0) {
            return ca - cb;
        }
    }
    return 0;
}

s32 PS4_SYSV_ABI internal_strcasecmp(const char* a, const char* b) {
    return internal_strncasecmp(a, b, (size_t)-1);
}

s32 PS4_SYSV_ABI internal_atoi(const char* s) {
    return (s32)internal__Stoll(s, NULL, 10);
}

s64 PS4_SYSV_ABI internal_atoll(const char* s) {
    return internal__Stoll(s, NULL, 10);
}

double PS4_SYSV_ABI internal_strtod(const char* s, char** end) {
    return strtod(s, end);
}

float PS4_SYSV_ABI internal_strtof(const char* s, char** end) {
    return (float)strtod(s, end);
}

double PS4_SYSV_ABI internal_atof(const char* s) {
    return strtod(s, NULL);
}

/* What tolower and toupper in the caller's own code read: by character from -1 (EOF, which
 * stays EOF) to 255 */
static const s16 tolower_table[257] = {
    -1,
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
    16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
    32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47,
    48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63,
    64, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
    112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 91, 92, 93, 94, 95,
    96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
    112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 126, 127,
    128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 138, 139, 140, 141, 142, 143,
    144, 145, 146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 156, 157, 158, 159,
    160, 161, 162, 163, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173, 174, 175,
    176, 177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190, 191,
    192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207,
    208, 209, 210, 211, 212, 213, 214, 215, 216, 217, 218, 219, 220, 221, 222, 223,
    224, 225, 226, 227, 228, 229, 230, 231, 232, 233, 234, 235, 236, 237, 238, 239,
    240, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251, 252, 253, 254, 255
};

static const s16 toupper_table[257] = {
    -1,
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
    16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
    32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47,
    48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63,
    64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79,
    80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95,
    96, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79,
    80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 123, 124, 125, 126, 127,
    128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 138, 139, 140, 141, 142, 143,
    144, 145, 146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 156, 157, 158, 159,
    160, 161, 162, 163, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173, 174, 175,
    176, 177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190, 191,
    192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207,
    208, 209, 210, 211, 212, 213, 214, 215, 216, 217, 218, 219, 220, 221, 222, 223,
    224, 225, 226, 227, 228, 229, 230, 231, 232, 233, 234, 235, 236, 237, 238, 239,
    240, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251, 252, 253, 254, 255
};

const s16* PS4_SYSV_ABI internal__Getptolower(void) {
    return tolower_table + 1;
}

const s16* PS4_SYSV_ABI internal__Getptoupper(void) {
    return toupper_table + 1;
}

size_t PS4_SYSV_ABI internal_strxfrm(char* dest, const char* src, size_t n) {
    const size_t len = strlen(src);
    if (n > 0) {
        const size_t copy = len < n ? len : n - 1;
        memcpy(dest, src, copy);
        dest[copy] = '\0';
    }
    return len;
}

s32 PS4_SYSV_ABI internal_memset_s(void* s, size_t smax, s32 c, size_t n) {
    if (s == NULL) {
        return POSIX_EINVAL_STR;
    }
    memset(s, c, n < smax ? n : smax);
    return n > smax ? POSIX_EINVAL_STR : 0;
}

char* PS4_SYSV_ABI internal_strndup(const char* s, size_t n) {
    const size_t len = internal_strnlen(s, n);
    char* const copy = (char*)internal_malloc(len + 1);
    if (copy != NULL) {
        memcpy(copy, s, len);
        copy[len] = 0;
    }
    return copy;
}

char* PS4_SYSV_ABI internal_stpcpy(char* dest, const char* src) {
    const size_t n = strlen(src);
    memcpy(dest, src, n + 1);
    return dest + n;
}

char* PS4_SYSV_ABI internal_stpncpy(char* dest, const char* src, size_t n) {
    size_t i = 0;
    char* end;
    for (; i < n && src[i] != 0; i++) {
        dest[i] = src[i];
    }
    end = dest + i;
    for (; i < n; i++) {
        dest[i] = 0;
    }
    return end;
}

void* PS4_SYSV_ABI internal_memccpy(void* dest, const void* src, s32 c, size_t n) {
    u8* d = (u8*)dest;
    const u8* s = (const u8*)src;
    size_t i;
    for (i = 0; i < n; i++) {
        d[i] = s[i];
        if (s[i] == (u8)c) {
            return d + i + 1;
        }
    }
    return NULL;
}

void* PS4_SYSV_ABI internal_mempcpy(void* dest, const void* src, size_t n) {
    memcpy(dest, src, n);
    return (u8*)dest + n;
}

void* PS4_SYSV_ABI internal_memmem(const void* hay, size_t hay_len, const void* needle,
                                   size_t needle_len) {
    const u8* h = (const u8*)hay;
    size_t i;
    if (needle_len == 0) {
        return (void*)hay;
    }
    if (needle_len > hay_len) {
        return NULL;
    }
    for (i = 0; i + needle_len <= hay_len; i++) {
        if (h[i] == *(const u8*)needle && memcmp(h + i, needle, needle_len) == 0) {
            return (void*)(h + i);
        }
    }
    return NULL;
}

char* PS4_SYSV_ABI internal_strsep(char** stringp, const char* delim) {
    char* const start = *stringp;
    char* p;
    if (start == NULL) {
        return NULL;
    }
    for (p = start; *p != 0; p++) {
        const char* d;
        for (d = delim; *d != 0; d++) {
            if (*p == *d) {
                *p = 0;
                *stringp = p + 1;
                return start;
            }
        }
    }
    *stringp = NULL;
    return start;
}

char* PS4_SYSV_ABI internal_strcasestr(const char* s, const char* find) {
    const size_t n = strlen(find);
    if (n == 0) {
        return (char*)s;
    }
    for (; *s != 0; s++) {
        if (internal_strncasecmp(s, find, n) == 0) {
            return (char*)s;
        }
    }
    return NULL;
}

char* PS4_SYSV_ABI internal_strnstr(const char* s, const char* find, size_t len) {
    const size_t n = strlen(find);
    size_t i;
    if (n == 0) {
        return (char*)s;
    }
    for (i = 0; i < len && s[i] != 0; i++) {
        if (i + n <= len && strncmp(s + i, find, n) == 0) {
            return (char*)(s + i);
        }
    }
    return NULL;
}

char* PS4_SYSV_ABI internal_index(const char* s, s32 c) {
    return (char*)strchr(s, c);
}

char* PS4_SYSV_ABI internal_rindex(const char* s, s32 c) {
    return (char*)strrchr(s, c);
}

/* The lowest bit set, counted from 1; 0 for 0 */
s32 PS4_SYSV_ABI internal_ffsll(s64 value) {
    u64 v = (u64)value;
    s32 n = 1;
    if (v == 0) {
        return 0;
    }
    while ((v & 1) == 0) {
        v >>= 1;
        n++;
    }
    return n;
}

s32 PS4_SYSV_ABI internal_ffs(s32 value) {
    return internal_ffsll((s64)(u64)(u32)value);
}

/* The highest bit set, counted from 1; 0 for 0 */
s32 PS4_SYSV_ABI internal_flsll(s64 value) {
    u64 v = (u64)value;
    s32 n = 0;
    while (v != 0) {
        v >>= 1;
        n++;
    }
    return n;
}

s32 PS4_SYSV_ABI internal_fls(s32 value) {
    return internal_flsll((s64)(u64)(u32)value);
}

s32 PS4_SYSV_ABI internal_isascii(s32 c) {
    return c >= 0 && c < 128;
}

s32 PS4_SYSV_ABI internal_toascii(s32 c) {
    return c & 127;
}

/* What an error number says, in the words POSIX gives each name; the numbers are the
 * console's kernel's (FreeBSD's) */
const char* PS4_SYSV_ABI internal_strerror(s32 errnum) {
    static const char* const text[] = {
        "No error",
        "Operation not permitted",
        "No such file or directory",
        "No such process",
        "Interrupted system call",
        "Input/output error",
        "Device not configured",
        "Argument list too long",
        "Exec format error",
        "Bad file descriptor",
        "No child processes",
        "Resource deadlock avoided",
        "Cannot allocate memory",
        "Permission denied",
        "Bad address",
        "Block device required",
        "Device busy",
        "File exists",
        "Cross-device link",
        "Operation not supported by device",
        "Not a directory",
        "Is a directory",
        "Invalid argument",
        "Too many open files in system",
        "Too many open files",
        "Inappropriate ioctl for device",
        "Text file busy",
        "File too large",
        "No space left on device",
        "Illegal seek",
        "Read-only file system",
        "Too many links",
        "Broken pipe",
        "Numerical argument out of domain",
        "Result too large",
        "Resource temporarily unavailable",
    };
    if (errnum < 0 || errnum >= (s32)(sizeof(text) / sizeof(text[0]))) {
        return "Unknown error";
    }
    return text[errnum];
}

s32 PS4_SYSV_ABI internal_strerror_r(s32 errnum, char* buf, size_t len) {
    const char* const text = internal_strerror(errnum);
    const size_t n = strlen(text);
    if (len == 0) {
        return 34; /* ERANGE */
    }
    if (n >= len) {
        memcpy(buf, text, len - 1);
        buf[len - 1] = 0;
        return 34;
    }
    memcpy(buf, text, n + 1);
    return errnum < 0 || errnum > 35 ? 22 /* EINVAL */ : 0;
}

/* memmove with the sizes checked (Annex K): what does not fit is not copied, the
 * destination zeroed, and 22 or 34 given */
s32 PS4_SYSV_ABI internal_memmove_s(void* dest, size_t destsz, const void* src, size_t count) {
    if (dest == NULL || destsz > (size_t)0x7fffffffffffffff) {
        return 22;
    }
    if (src == NULL || count > destsz) {
        memset(dest, 0, destsz);
        return src == NULL ? 22 : 34;
    }
    memmove(dest, src, count);
    return 0;
}

s32 PS4_SYSV_ABI internal_strncat_s(char* dest, size_t destsz, const char* src, size_t count) {
    size_t used;
    size_t n;
    if (dest == NULL || destsz == 0 || destsz > (size_t)0x7fffffffffffffff) {
        return 22;
    }
    if (src == NULL) {
        dest[0] = 0;
        return 22;
    }
    used = internal_strnlen(dest, destsz);
    if (used == destsz) {
        dest[0] = 0;
        return 22; /* no end within the size */
    }
    n = internal_strnlen(src, count);
    if (n >= destsz - used) {
        dest[0] = 0;
        return 34;
    }
    memcpy(dest + used, src, n);
    dest[used + n] = 0;
    return 0;
}

/* No environment: no variable has a value */
char* PS4_SYSV_ABI internal_getenv(const char* name) {
    (void)name;
    return NULL;
}

/* The one locale: "C". Asked what it is (NULL) or to set it ("", "C", "POSIX"), its name;
 * any other is not there */
const char* PS4_SYSV_ABI internal_setlocale(s32 category, const char* locale) {
    (void)category;
    if (locale == NULL || locale[0] == 0 || strcmp(locale, "C") == 0 ||
        strcmp(locale, "POSIX") == 0) {
        return "C";
    }
    return NULL;
}
