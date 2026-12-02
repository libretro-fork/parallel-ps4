/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's own libSceLibcInternal, the parts with something to get wrong: _Stoul and
 * _Stoll (the library's strtoul and strtoll) against numbers with their answers and where
 * they end, the character table of _Getpctype against the C standard's "C" locale, and __isnan, __isinf and __isfinite. */

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "core/libraries/libc_internal/libc_internal_math.h"
#include "core/libraries/libc_internal/libc_internal_sort.h"
#include "core/libraries/libc_internal/libc_internal_stdlib.h"
#include "core/libraries/libc_internal/libc_internal_wchar.h"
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

/* strdup's heap, a stand-in: one block */
static char one_block[64];
void* PS4_SYSV_ABI internal_malloc(size_t size) {
    return size <= sizeof(one_block) ? one_block : NULL;
}

static int compares;
static s32 PS4_SYSV_ABI by_int(const void* a, const void* b) {
    const int x = *(const int*)a, y = *(const int*)b;
    compares++;
    return (x > y) - (x < y);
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

    /* The character functions against the host's in its "C" locale, EOF to 255 */
    for (c = -1; c < 256; c++) {
        const int ascii = c >= 0 && c < 128;
        CHECK(!internal_isalnum(c) == !(ascii && isalnum(c)));
        CHECK(!internal_isalpha(c) == !(ascii && isalpha(c)));
        CHECK(!internal_isblank(c) == !(c == ' ' || c == '\t'));
        CHECK(!internal_iscntrl(c) == !(ascii && iscntrl(c)));
        CHECK(!internal_isdigit(c) == !(ascii && isdigit(c)));
        CHECK(!internal_isgraph(c) == !(ascii && isgraph(c)));
        CHECK(!internal_islower(c) == !(ascii && islower(c)));
        CHECK(!internal_isprint(c) == !(ascii && isprint(c)));
        CHECK(!internal_ispunct(c) == !(ascii && ispunct(c)));
        CHECK(!internal_isspace(c) == !(ascii && isspace(c)));
        CHECK(!internal_isupper(c) == !(ascii && isupper(c)));
        CHECK(!internal_isxdigit(c) == !(ascii && isxdigit(c)));
        CHECK(internal_tolower(c) == (ascii ? tolower(c) : c));
        CHECK(internal_toupper(c) == (ascii ? toupper(c) : c));
    }
    CHECK(!internal_isalpha(1000) && !internal_isalpha(-5) && internal_tolower(1000) == 1000);

    {
        char line[32];
        char* save = NULL;
        strcpy(line, ",,a,bc;;d");
        CHECK(strcmp(internal_strtok_r(line, ",;", &save), "a") == 0);
        CHECK(strcmp(internal_strtok_r(NULL, ",;", &save), "bc") == 0);
        CHECK(strcmp(internal_strtok_r(NULL, ",;", &save), "d") == 0);
        CHECK(internal_strtok_r(NULL, ",;", &save) == NULL);
        CHECK(internal_strtok_r(NULL, ",;", &save) == NULL);
        strcpy(line, "x y");
        CHECK(strcmp(internal_strtok(line, " "), "x") == 0);
        CHECK(strcmp(internal_strtok(NULL, " "), "y") == 0 && internal_strtok(NULL, " ") == NULL);
        CHECK(internal_strlcpy(line, "abcdef", 4) == 6 && strcmp(line, "abc") == 0);
        CHECK(internal_strlcat(line, "xyz", 6) == 6 && strcmp(line, "abcxy") == 0);
        CHECK(internal_strdup("copy") == one_block && strcmp(one_block, "copy") == 0);
    }
    CHECK(internal_strnlen("abc", 2) == 2 && internal_strnlen("abc", 9) == 3);
    CHECK(internal_strnlen_s(NULL, 9) == 0);
    CHECK(internal_memrchr(text, 'b', 4) == (void*)(text + 1));
    CHECK(internal_memrchr("xyz", 'q', 3) == NULL);
    CHECK(internal_strcasecmp("HeLLo", "hello") == 0 && internal_strcasecmp("a", "B") < 0);
    CHECK(internal_strncasecmp("ABCx", "abcy", 3) == 0 && internal_strncasecmp("ab", "abc", 3) < 0);
    CHECK(internal_bcmp("ab", "ab", 2) == 0 && internal_bcmp("ab", "ac", 2) != 0);
    CHECK(internal_atoi(" -42z") == -42 && internal_atoll("9000000000") == 9000000000ll);
    CHECK(internal_atof("2.5") == 2.5 && internal_strtof("0.25", NULL) == 0.25f);

    /* qsort and bsearch: 2000 numbers of a fixed sequence, in order after and all found;
     * never more comparisons than a heap's 2 n log2 n */
    {
        static int v[2000], seen[2000];
        u32 state = 12345;
        int key;
        for (c = 0; c < 2000; c++) {
            v[c] = internal_rand_r(&state) % 2000;
            seen[v[c]]++;
        }
        internal_qsort(v, 2000, sizeof(v[0]), by_int);
        CHECK(compares < 2 * 2000 * 11);
        for (c = 1; c < 2000; c++) {
            CHECK(v[c - 1] <= v[c]);
        }
        for (key = 0; key < 2000; key++) {
            const int* const hit = (const int*)internal_bsearch(&key, v, 2000, sizeof(v[0]), by_int);
            CHECK((hit != NULL) == (seen[key] != 0) && (hit == NULL || *hit == key));
            seen[key] -= hit != NULL ? seen[key] : 0;
        }
        internal_qsort(v, 0, sizeof(v[0]), by_int);
        internal_qsort(v, 1, sizeof(v[0]), by_int);
        CHECK(internal_bsearch(&key, v, 0, sizeof(v[0]), by_int) == NULL);
    }
    /* The tables of tolower and toupper, and the wide strings (32-bit characters) */
    CHECK(internal__Getptolower()[-1] == -1 && internal__Getptoupper()[-1] == -1);
    for (c = 0; c < 256; c++) {
        CHECK(internal__Getptolower()[c] == internal_tolower(c));
        CHECK(internal__Getptoupper()[c] == internal_toupper(c));
    }
    {
        static const libc_wchar_t abc[] = {'a', 'b', 0x1f600, 'b', 0};
        static const libc_wchar_t b[] = {'b', 0};
        static const libc_wchar_t tail[] = {0x1f600, 'b', 0};
        libc_wchar_t w[12];
        char x[8];
        CHECK(internal_wcslen(abc) == 4 && internal_wcscpy(w, abc) == w);
        CHECK(internal_wcscmp(w, abc) == 0 && internal_wcscmp(b, abc) > 0);
        CHECK(internal_wcsncmp(abc, b, 0) == 0 && internal_wcsncmp(abc + 1, b, 1) == 0);
        CHECK(internal_wcschr(abc, 'b') == abc + 1 && internal_wcsrchr(abc, 'b') == abc + 3);
        CHECK(internal_wcschr(abc, 'z') == NULL && internal_wcschr(abc, 0) == abc + 4);
        CHECK(internal_wcsstr(abc, tail) == abc + 2 && internal_wcsstr(b, abc) == NULL);
        CHECK(internal_wcscat(w, b) == w && internal_wcslen(w) == 5 && w[4] == 'b');
        CHECK(internal_wcsncat(w, abc, 2) == w && internal_wcslen(w) == 7 && w[6] == 'b');
        CHECK(internal_wcsncpy(w, b, 4) == w && w[1] == 0 && w[3] == 0 && w[4] == 'b');
        CHECK(internal_wcsspn(abc, b) == 0 && internal_wcscspn(abc, tail) == 1);
        CHECK(internal_wcspbrk(abc, tail) == abc + 1 && internal_wcspbrk(b, tail + 2) == NULL);
        CHECK(internal_wmemset(w, 7, 3) == w && w[2] == 7 && internal_wmemchr(w, 7, 3) == w);
        CHECK(internal_wmemcpy(w, abc, 5) == w && internal_wmemcmp(w, abc, 5) == 0);
        CHECK(internal_wmemmove(w + 1, w, 5) == w + 1 && w[1] == 'a' && w[5] == 0);
        CHECK(internal_iswalpha('q') && !internal_iswalpha(0x1f600) && internal_iswdigit('7'));
        CHECK(internal_towupper('q') == 'Q' && internal_towlower(0x400) == 0x400);
        CHECK(internal_strxfrm(x, "abcdefghij", sizeof(x)) == 10 && strcmp(x, "abcdefg") == 0);
        CHECK(internal_memset_s(x, sizeof(x), 1, 4) == 0 && x[3] == 1 && x[4] == 'e');
        CHECK(internal_memset_s(x, sizeof(x), 2, 99) == 22 && x[7] == 2);
    }
    internal_srand(1);
    c = internal_rand();
    internal_srand(1);
    CHECK(internal_rand() == c && c >= 0 && c <= 32767);
    CHECK(internal_abs(-7) == 7 && internal_llabs(-((s64)1 << 40)) == (s64)1 << 40);
    CHECK(internal_div(-7, 2).quot == -3 && internal_div(-7, 2).rem == -1);
    CHECK(internal_lldiv(((s64)1 << 40) + 3, 4).rem == 3);
    printf("libc_internal_str_test: ok\n");
    return 0;
}
