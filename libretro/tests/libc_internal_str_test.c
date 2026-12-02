/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's own libSceLibcInternal, the parts with something to get wrong: _Stoul and
 * _Stoll (the library's strtoul and strtoll) against numbers with their answers and where
 * they end, the character table of _Getpctype against the C standard's "C" locale, and __isnan, __isinf and __isfinite. */

#include <stdio.h>
#include <string.h>

#include "core/libraries/libc_internal/libc_internal_math.h"
#include "core/libraries/libc_internal/libc_internal_str.h"

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            printf("libc_internal_str_test: line %d: %s\n", __LINE__, #cond);                  \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

/* The bits of the table the callers' own isdigit, isalpha and the rest test */
#define T_XB 0x400
#define T_BB 0x80
#define T_CN 0x40
#define T_DI 0x20
#define T_LO 0x10
#define T_PU 0x08
#define T_SP 0x04
#define T_UP 0x02
#define T_XD 0x01

/* What the C standard's "C" locale says of the character @c, in those bits */
static int bits_of(int c) {
    int bits = 0;
    if (c > 127) {
        return 0;
    }
    if (c >= '0' && c <= '9') {
        bits |= T_DI | T_XD;
    } else if (c >= 'a' && c <= 'z') {
        bits |= T_LO | (c <= 'f' ? T_XD : 0);
    } else if (c >= 'A' && c <= 'Z') {
        bits |= T_UP | (c <= 'F' ? T_XD : 0);
    } else if (c == ' ') {
        bits |= T_SP;
    } else if (c > ' ' && c < 127) {
        bits |= T_PU;
    } else {
        bits |= T_BB;
        if (c >= '\t' && c <= '\r') {
            bits |= T_CN;
        }
        if (c == '\t') {
            bits |= T_XB;
        }
    }
    return bits;
}

static int stoul_is(const char* s, int base, u64 value, int used) {
    char* end = NULL;
    return internal__Stoul(s, &end, base) == value && end == s + used;
}

static int stoll_is(const char* s, int base, s64 value, int used) {
    char* end = NULL;
    return internal__Stoll(s, &end, base) == value && end == s + used;
}

int main(void) {
    const s16* const table = internal__Getpctype();
    const double zero = 0.0;
    char text[16];
    int c;
    CHECK(table[-1] == 0);
    for (c = 0; c < 256; c++) {
        CHECK(table[c] == bits_of(c));
    }

    CHECK(stoul_is("0", 10, 0, 1));
    CHECK(stoul_is("  \t123abc", 10, 123, 6));
    CHECK(stoul_is("+42", 0, 42, 3));
    CHECK(stoul_is("0x1fz", 0, 0x1f, 4));
    CHECK(stoul_is("0X1F", 16, 0x1f, 4));
    CHECK(stoul_is("0x", 0, 0, 1)); /* the 0, and the x is not part of it */
    CHECK(stoul_is("0xg", 16, 0, 1));
    CHECK(stoul_is("0755", 0, 0755, 4));
    CHECK(stoul_is("089", 0, 0, 1));
    CHECK(stoul_is("zz", 36, 35 * 36 + 35, 2));
    CHECK(stoul_is("18446744073709551615", 10, ~(u64)0, 20));
    CHECK(stoul_is("18446744073709551616", 10, ~(u64)0, 20));
    CHECK(stoul_is("99999999999999999999999", 10, ~(u64)0, 23));
    CHECK(stoul_is("-1", 10, ~(u64)0, 2));
    CHECK(stoul_is("", 10, 0, 0));
    CHECK(stoul_is("  -", 10, 0, 0));
    CHECK(stoul_is("abc", 10, 0, 0));
    CHECK(stoul_is("12", 1, 0, 0));
    CHECK(stoul_is("12", 37, 0, 0));
    CHECK(internal__Stoul("77", NULL, 8) == 077);

    CHECK(stoll_is("-123x", 10, -123, 4));
    CHECK(stoll_is("9223372036854775807", 10, (s64)(~(u64)0 >> 1), 19));
    CHECK(stoll_is("9223372036854775808", 10, (s64)(~(u64)0 >> 1), 19));
    CHECK(stoll_is("-9223372036854775808", 10, -(s64)(~(u64)0 >> 1) - 1, 20));
    CHECK(stoll_is("-9223372036854775809", 10, -(s64)(~(u64)0 >> 1) - 1, 20));
    CHECK(stoll_is("-0x10", 0, -16, 5));
    CHECK(stoll_is("nothing", 10, 0, 0));

    strcpy(text, "ab");
    CHECK(internal_strncat(text, "cdef", 2) == text && strcmp(text, "abcd") == 0);
    CHECK(internal_strstr(text, "cd") == text + 2 && internal_strstr(text, "x") == NULL);

    CHECK(internal___isnan(zero / zero) && !internal___isnan(1.0 / zero) && !internal___isnan(1.5));
    CHECK(internal___isinf(1.0 / zero) && internal___isinf(-1.0 / zero));
    CHECK(!internal___isinf(zero / zero) && !internal___isinf(0.0));
    CHECK(internal___isfinite(-2.5) && !internal___isfinite(1.0 / zero));
    CHECK(!internal___isfinite(zero / zero));
    printf("libc_internal_str_test: ok\n");
    return 0;
}
