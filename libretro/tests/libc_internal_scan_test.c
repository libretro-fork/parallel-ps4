/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's own libSceLibcInternal: sscanf's engine against strings with their answers
 * (each conversion, widths, lengths, sets, what is returned when the string ends or does
 * not match), the 80-bit number it stores for a long double, and the conversions between
 * strings and wide strings. The arguments are handed as the caller's va_list hands them
 * once its registers are read: 8 bytes each, on the stack. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core/libraries/libc_internal/libc_internal_scan.h"
#include "core/libraries/libc_internal/libc_internal_stdlib.h"
#include "core/libraries/libc_internal/libc_internal_wchar.h"

static int failures;
#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            printf("libc_internal_scan_test: line %d: %s\n", __LINE__, #cond);                 \
            failures++;                                                                        \
        }                                                                                      \
    } while (0)

s32 PS4_SYSV_ABI internal_fgetc(OrbisFILE* file) {
    (void)file;
    return -1;
}
s32 PS4_SYSV_ABI internal_ungetc(s32 c, OrbisFILE* file) {
    (void)c;
    (void)file;
    return -1;
}

/* Not linked here: the library's files and its heap (strdup's) */
void* PS4_SYSV_ABI internal_malloc(size_t size) {
    (void)size;
    return NULL;
}

OrbisFILE* libc_internal_std_stream(int which) {
    static OrbisFILE files[3];
    return &files[which];
}

static int scan(const char* s, const char* format, void* a, void* b, void* c, void* d) {
    void* stack[4];
    va_ctx_list_t list;
    stack[0] = a;
    stack[1] = b;
    stack[2] = c;
    stack[3] = d;
    memset(&list, 0, sizeof(list));
    list.gp_offset = 48;  /* the integer registers all read */
    list.fp_offset = 304; /* and the vector ones */
    list.overflow_arg_area = stack;
    return libc_vsscanf_list(s, format, &list);
}

static void test_integers(void) {
    s32 i = 0, j = 0, n = 0;
    u32 u = 0;
    s64 big = 0;
    s16 h = 0;
    s8 hh = 0;
    u64 p = 0;
    s32 guard[2];
    CHECK(scan("  42 -17", "%d%d", &i, &j, NULL, NULL) == 2 && i == 42 && j == -17);
    CHECK(scan("0x1F 017 9", "%i %i %i", &i, &j, &n, NULL) == 3 && i == 31 && j == 15 && n == 9);
    CHECK(scan("ff FFx", "%x %X", &u, &i, NULL, NULL) == 2 && u == 255 && i == 255);
    CHECK(scan("0x", "%x", &u, NULL, NULL, NULL) == 1 && u == 0);
    CHECK(scan("777", "%o", &u, NULL, NULL, NULL) == 1 && u == 511);
    CHECK(scan("4294967295", "%u", &u, NULL, NULL, NULL) == 1 && u == 4294967295u);
    CHECK(scan("-9223372036854775807", "%lld", &big, NULL, NULL, NULL) == 1 &&
          big == -((s64)0x7fffffff << 32 | 0xffffffffu));
    CHECK(scan("123456789012", "%ld", &big, NULL, NULL, NULL) == 1 &&
          big == (s64)1234567 * 100000 + 89012);
    CHECK(scan("123456789012", "%zu", &big, NULL, NULL, NULL) == 1 &&
          big == (s64)1234567 * 100000 + 89012);
    CHECK(scan("-2 300", "%hd %hhd", &h, &hh, NULL, NULL) == 2 && h == -2 && hh == 44);
    CHECK(scan("0xdeadbeef00", "%p", &p, NULL, NULL, NULL) == 1 && p == ((u64)0xdeadbeef << 8));
    /* An int is 4 bytes: what lies after it is left alone */
    guard[0] = 0;
    guard[1] = 0x5a5a5a5a;
    CHECK(scan("-1", "%d", &guard[0], NULL, NULL, NULL) == 1 && guard[0] == -1 &&
          guard[1] == 0x5a5a5a5a);
    /* Widths */
    CHECK(scan("12345", "%2d%3d", &i, &j, NULL, NULL) == 2 && i == 12 && j == 345);
    CHECK(scan("-12345", "%3d%d", &i, &j, NULL, NULL) == 2 && i == -12 && j == 345);
    /* Not stored, and where the reading is */
    CHECK(scan("1 2 3", "%d %*d %d%n", &i, &j, &n, NULL) == 2 && i == 1 && j == 3 && n == 5);
    /* Ends and mismatches */
    CHECK(scan("", "%d", &i, NULL, NULL, NULL) == -1);
    CHECK(scan("   ", "%d", &i, NULL, NULL, NULL) == -1);
    CHECK(scan("x", "%d", &i, NULL, NULL, NULL) == 0);
    CHECK(scan("-", "%d", &i, NULL, NULL, NULL) == 0);
    CHECK(scan("5", "%d %d", &i, &j, NULL, NULL) == 1 && i == 5);
    CHECK(scan("5 x", "%d %d", &i, &j, NULL, NULL) == 1);
    CHECK(scan("a=7;b=8", "a=%d;b=%d", &i, &j, NULL, NULL) == 2 && i == 7 && j == 8);
    CHECK(scan("a=7,b=8", "a=%d;b=%d", &i, &j, NULL, NULL) == 1);
    CHECK(scan("50%", "%d%%%n", &i, &n, NULL, NULL) == 1 && i == 50 && n == 3);
    CHECK(scan("192.168.1.20", "%u.%u.%u.%u", &i, &j, &n, &u) == 4 && i == 192 && j == 168 &&
          n == 1 && u == 20);
}

static void test_floats(void) {
    float f = 0, g = 0;
    double d = 0;
    u8 x[16];
    s32 n = 0;
    CHECK(scan("1.5 -2.25e2", "%f %g", &f, &g, NULL, NULL) == 2 && f == 1.5f && g == -225.0f);
    CHECK(scan(".5", "%lf", &d, NULL, NULL, NULL) == 1 && d == 0.5);
    CHECK(scan("5.", "%lf%n", &d, &n, NULL, NULL) == 1 && d == 5.0 && n == 2);
    CHECK(scan("1e", "%lf%n", &d, &n, NULL, NULL) == 1 && d == 1.0 && n == 1);
    CHECK(scan("3.25abc", "%lf%n", &d, &n, NULL, NULL) == 1 && d == 3.25 && n == 4);
    CHECK(scan("0x1.8p1", "%la", &d, NULL, NULL, NULL) == 1 && d == 3.0);
    CHECK(scan("-inf", "%lf", &d, NULL, NULL, NULL) == 1 && d < 0 && d == d * 2);
    CHECK(scan("NaN", "%lf", &d, NULL, NULL, NULL) == 1 && d != d);
    CHECK(scan("12.75", "%4lf%n", &d, &n, NULL, NULL) == 1 && d == 12.7 && n == 4);
    CHECK(scan(".", "%lf", &d, NULL, NULL, NULL) == 0);
    CHECK(scan("e5", "%lf", &d, NULL, NULL, NULL) == 0);
    /* The long double: 1.0 is the top bit of the 64 and the exponent 16383 */
    memset(x, 0xff, sizeof(x));
    CHECK(scan("1.0", "%Lf", x, NULL, NULL, NULL) == 1);
    {
        static const u8 one[16] = {0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0x3f, 0, 0, 0, 0, 0, 0};
        static const u8 minus_three_halves[10] = {0, 0, 0, 0, 0, 0, 0, 0xc0, 0xff, 0xbf};
        static const u8 zero[16] = {0};
        CHECK(memcmp(x, one, 16) == 0);
        libc_double_to_x87(-1.5, x);
        CHECK(memcmp(x, minus_three_halves, 10) == 0);
        libc_double_to_x87(0.0, x);
        CHECK(memcmp(x, zero, 16) == 0);
        libc_double_to_x87(ldexp(1.0, -1074), x); /* the smallest double */
        CHECK(x[7] == 0x80 && x[6] == 0 && (x[8] | x[9] << 8) == 16383 - 1074);
        libc_double_to_x87(HUGE_VAL, x);
        CHECK(x[7] == 0x80 && x[8] == 0xff && x[9] == 0x7f);
    }
}

static void test_strings(void) {
    char a[16], b[16];
    u32 w[8];
    s32 n = 0, i = 0;
    memset(a, 'z', sizeof(a));
    CHECK(scan("  hello world", "%s %s", a, b, NULL, NULL) == 2 && strcmp(a, "hello") == 0 &&
          strcmp(b, "world") == 0);
    CHECK(scan("abcdef", "%3s%s", a, b, NULL, NULL) == 2 && strcmp(a, "abc") == 0 &&
          strcmp(b, "def") == 0);
    memset(a, 'z', sizeof(a));
    CHECK(scan(" xy", "%c%c", a, b, NULL, NULL) == 2 && a[0] == ' ' && b[0] == 'x' &&
          a[1] == 'z');
    CHECK(scan(" xy", " %2c", a, NULL, NULL, NULL) == 1 && a[0] == 'x' && a[1] == 'y' &&
          a[2] == 'z');
    CHECK(scan("x", "%2c", a, NULL, NULL, NULL) == -1);
    CHECK(scan("key = value 12", "%[a-z] = %[^ ] %d", a, b, &i, NULL) == 3 &&
          strcmp(a, "key") == 0 && strcmp(b, "value") == 0 && i == 12);
    CHECK(scan("]x-", "%[]x]%[-]", a, b, NULL, NULL) == 2 && strcmp(a, "]x") == 0 &&
          strcmp(b, "-") == 0);
    CHECK(scan("abc", "%[0-9]", a, NULL, NULL, NULL) == 0);
    CHECK(scan("12:34:56", "%*[^:]:%[^:]%n", a, &n, NULL, NULL) == 1 && strcmp(a, "34") == 0 &&
          n == 5);
    CHECK(scan("ab cd", "%ls", w, NULL, NULL, NULL) == 1 && w[0] == 'a' && w[1] == 'b' &&
          w[2] == 0);
    CHECK(scan("\xe9t", "%s", a, NULL, NULL, NULL) == 1 && (u8)a[0] == 0xe9 && a[2] == 0);
}

static void test_wide(void) {
    static const libc_wchar_t wide[] = {'a', 0xe9, 'c', 0};
    static const libc_wchar_t high[] = {'a', 0x3042, 0};
    static const libc_wchar_t number[] = {' ', '-', '0', 'x', '1', 'f', 'g', 0};
    static const libc_wchar_t fraction[] = {'2', '.', '5', 'e', '1', 0x3042, 0};
    libc_wchar_t out[8];
    libc_wchar_t* end;
    const libc_wchar_t* wsrc;
    const char* src;
    char narrow[8];
    libc_wchar_t one = 0;
    CHECK(internal_mbstowcs(out, "a\xe9" "c", 8) == 3 && memcmp(out, wide, sizeof(wide)) == 0);
    CHECK(internal_mbstowcs(out, "abc", 2) == 2);
    CHECK(internal_mbstowcs(NULL, "abcd", 0) == 4);
    CHECK(internal_wcstombs(narrow, wide, 8) == 3 && memcmp(narrow, "a\xe9" "c", 4) == 0);
    CHECK(internal_wcstombs(NULL, wide, 0) == 3);
    CHECK(internal_wcstombs(narrow, high, 8) == (size_t)-1);
    CHECK(internal_mbtowc(&one, "\xe9", 1) == 1 && one == 0xe9);
    CHECK(internal_mbtowc(&one, "", 1) == 0 && one == 0);
    CHECK(internal_mbtowc(&one, "a", 0) == -1 && internal_mbtowc(NULL, NULL, 0) == 0);
    CHECK(internal_mblen("a", 1) == 1 && internal_mblen("", 1) == 0);
    CHECK(internal_wctomb(narrow, 0x41) == 1 && narrow[0] == 'A');
    CHECK(internal_wctomb(narrow, 0x3042) == -1 && internal_wctomb(NULL, 0) == 0);
    CHECK(internal_btowc(-1) == -1 && internal_btowc(0xe9) == 0xe9);
    CHECK(internal_wctob(0xe9) == 0xe9 && internal_wctob(0x100) == -1);
    CHECK(internal_mbsinit(NULL) == 1);
    CHECK(internal_mbrtowc(&one, "x", 0, NULL) == (size_t)-2);
    CHECK(internal_mbrtowc(&one, "x", 1, NULL) == 1 && one == 'x');
    CHECK(internal_mbrlen("", 1, NULL) == 0);
    CHECK(internal_wcrtomb(narrow, 'q', NULL) == 1 && narrow[0] == 'q');
    CHECK(internal_wcrtomb(narrow, 0x3042, NULL) == (size_t)-1);
    src = "abc";
    CHECK(internal_mbsrtowcs(out, &src, 2, NULL) == 2 && src[0] == 'c');
    CHECK(internal_mbsrtowcs(out, &src, 8, NULL) == 1 && src == NULL && out[0] == 'c' &&
          out[1] == 0);
    wsrc = wide;
    CHECK(internal_wcsrtombs(NULL, &wsrc, 0, NULL) == 3 && wsrc == wide);
    CHECK(internal_wcsrtombs(narrow, &wsrc, 8, NULL) == 3 && wsrc == NULL);
    wsrc = high;
    CHECK(internal_wcsrtombs(narrow, &wsrc, 8, NULL) == (size_t)-1 && wsrc == high + 1);
    CHECK(internal_wcstoll(number, &end, 0) == -31 && end == number + 6);
    CHECK(internal_wcstoull(number + 2, &end, 16) == 31 && end == number + 6);
    CHECK(internal_wcstod(fraction, &end) == 25.0 && end == fraction + 5);
    CHECK(internal_wcstof(fraction, NULL) == 25.0f);
}

/* The same hand-over for the wide and the bounds-checked forms: 8 bytes an argument */
static int scan_list(int which, const void* s, const void* format, u64 a, u64 b, u64 c, u64 d) {
    u64 stack[4];
    va_ctx_list_t list;
    stack[0] = a;
    stack[1] = b;
    stack[2] = c;
    stack[3] = d;
    memset(&list, 0, sizeof(list));
    list.gp_offset = 48;
    list.fp_offset = 304;
    list.overflow_arg_area = stack;
    return which ? libc_vsscanf_s_list((const char*)s, (const char*)format, &list)
                 : libc_vswscanf_list((const s32*)s, (const s32*)format, &list);
}
#define P(x) ((u64)(size_t)(x))

static void test_wide_and_checked(void) {
    static const s32 text[] = {'1', '2', ' ', 'a', 0x3042, 'b', ' ', '-', '3', '.', '5', ' ', 0x3042, 'x', 0};
    static const s32 format[] = {'%', 'd', ' ', '%', 's', ' ', '%', 'l', 'f', ' ', '%', 'l', 's', 0};
    static const s32 set_format[] = {'%', '*', 'd', ' ', '%', '[', '^', ' ', ']', 0};
    static const s32 lit_format[] = {'1', '2', ' ', 'a', 0x3042, 0};
    s32 i = 0;
    double d = 0;
    char word[8];
    s32 wide[8];
    char small[4];
    /* A wide string by a wide format: %s narrow (the character above 255 a '?'), %ls wide */
    CHECK(scan_list(0, text, format, P(&i), P(word), P(&d), P(wide)) == 4 && i == 12 &&
          strcmp(word, "a?b") == 0 && d == -3.5 && wide[0] == 0x3042 && wide[1] == 'x' &&
          wide[2] == 0);
    /* A character above 255 is in a negated set */
    CHECK(scan_list(0, text, set_format, P(word), 0, 0, 0) == 1 && strcmp(word, "a?b") == 0);
    /* and in a format matches nothing */
    CHECK(scan_list(0, text, lit_format, 0, 0, 0, 0) == 0);
    /* The bounds-checked form: a size after each string's pointer */
    CHECK(scan_list(1, "abc 42", "%s %d", P(small), 4, P(&i), 0) == 2 &&
          strcmp(small, "abc") == 0 && i == 42);
    small[0] = 'z';
    i = 7;
    CHECK(scan_list(1, "abcd 42", "%s %d", P(small), 4, P(&i), 0) == 0 && small[0] == 0 &&
          i == 7);
    CHECK(scan_list(1, "xy", "%2c", P(small), 2, 0, 0) == 1 && small[0] == 'x' &&
          small[1] == 'y');
    small[0] = 'z';
    CHECK(scan_list(1, "xy", "%2c", P(small), 1, 0, 0) == 0 && small[0] == 0);
    CHECK(scan_list(1, "7 ab", "%d %[a-z]", P(&i), P(small), 3, 0) == 2 && i == 7 &&
          strcmp(small, "ab") == 0);
}

int main(void) {
    test_wide_and_checked();
    test_integers();
    test_floats();
    test_strings();
    test_wide();
    CHECK(internal_fputc('a', libc_internal_std_stream(1)) == 'a');
    CHECK(internal_fputc('a', libc_internal_std_stream(0)) == -1);
    CHECK(internal_putchar(0x1e9) == 0xe9 && internal_getchar() == -1);
    if (failures) {
        printf("libc_internal_scan_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("libc_internal_scan_test: ok\n");
    return 0;
}
