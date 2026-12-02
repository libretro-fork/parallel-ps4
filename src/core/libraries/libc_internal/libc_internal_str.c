/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "core/libraries/libc_internal/libc_internal_str.h"

s32 PS4_SYSV_ABI internal_strcpy_s(char* dest, size_t dest_size, const char* src) {
#ifdef _WIN64
    return strcpy_s(dest, dest_size, src);
#else
    (void)dest_size;
    strcpy(dest, src);
    return 0; /* ALL OK */
#endif
}

s32 PS4_SYSV_ABI internal_strcat_s(char* dest, size_t dest_size, const char* src) {
#ifdef _WIN64
    return strcat_s(dest, dest_size, src);
#else
    (void)dest_size;
    strcat(dest, src);
    return 0; /* ALL OK */
#endif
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
#ifdef _WIN64
    return strncpy_s(dest, destsz, src, count);
#else
    /* As the C++ did: the whole of @src, whatever @count says */
    (void)destsz;
    (void)count;
    strcpy(dest, src);
    return 0;
#endif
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
