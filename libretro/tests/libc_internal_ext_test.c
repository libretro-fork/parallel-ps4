/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's own libSceLibcInternal, the later additions: strftime over every day of 140
 * years against the host's (the "C" locale's, which both are), asctime, the strings the
 * console's kernel's C library adds, the wide strings' and a few of the math functions. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/libraries/kernel/kernel_c.h"
#include "core/libraries/libc_internal/libc_internal_math.h"
#include "core/libraries/libc_internal/libc_internal_sort.h"
#include "core/libraries/libc_internal/libc_internal_stdlib.h"
#include "core/libraries/libc_internal/libc_internal_str.h"
#include "core/libraries/libc_internal/libc_internal_time.h"
#include "core/libraries/libc_internal/libc_internal_wchar.h"

static int failures;
#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            if (failures < 20)                                                                 \
                printf("libc_internal_ext_test: line %d: %s\n", __LINE__, #cond);              \
            failures++;                                                                        \
        }                                                                                      \
    } while (0)

s32 kernel_clock_gettime(u32 clock_id, kernel_timespec_t* tp) {
    (void)clock_id;
    tp->tv_sec = 1000000000;
    tp->tv_nsec = 0;
    return 0;
}

s32 kernel_gettimezone(kernel_timezone_t* tz) {
    tz->tz_minuteswest = -60;
    tz->tz_dsttime = 0;
    return 0;
}

/* The library's heap, a stand-in: the host's */
void* PS4_SYSV_ABI internal_malloc(size_t size) {
    return malloc(size);
}

static void test_time(void) {
    static const char format[] =
        "%a|%A|%b|%B|%c|%C|%d|%D|%e|%F|%g|%G|%h|%H|%I|%j|%m|%M|%n|%p|%r|%R|%S|%t|%T|%u|%U|%V|"
        "%w|%W|%x|%X|%y|%Y|%%|%Ey|%Od";
    s64 day;
    char ours[512], theirs[512];
    libc_tm_t tm;
    struct tm host;
    /* Every day from 1900 to 2040, at a time of day that moves through the day */
    for (day = -25567; day < 25567; day++) {
        const s64 seconds = day * 86400 + ((day * 7919) % 86400 + 86400) % 86400;
        size_t n, m;
        CHECK(libc_time_to_tm(seconds, &tm));
        memset(&host, 0, sizeof(host));
        host.tm_sec = tm.tm_sec;
        host.tm_min = tm.tm_min;
        host.tm_hour = tm.tm_hour;
        host.tm_mday = tm.tm_mday;
        host.tm_mon = tm.tm_mon;
        host.tm_year = tm.tm_year;
        host.tm_wday = tm.tm_wday;
        host.tm_yday = tm.tm_yday;
        n = internal_strftime(ours, sizeof(ours), format, &tm);
        m = strftime(theirs, sizeof(theirs), format, &host);
        if (n != m || strcmp(ours, theirs) != 0) {
            if (failures < 5) {
                printf("day %ld:\n ours   %s\n theirs %s\n", (long)day, ours, theirs);
            }
            failures++;
        }
    }
    CHECK(libc_time_to_tm(0, &tm));
    CHECK(strcmp(internal_asctime(&tm), "Thu Jan  1 00:00:00 1970\n") == 0);
    CHECK(internal_strftime(ours, 5, "%Y-", &tm) == 0);
    CHECK(internal_strftime(ours, 6, "%Y-", &tm) == 5 && strcmp(ours, "1970-") == 0);
    CHECK(internal_strftime(ours, 16, "[%z%Z]", &tm) == 2);
    {
        const s64 t = 86400 * 365;
        char text[26];
        CHECK(strcmp(internal_ctime_r(&t, text), "Fri Jan  1 01:00:00 1971\n") == 0);
        CHECK(internal_gmtime_r(&t, &tm) == &tm && tm.tm_year == 71 && tm.tm_hour == 0);
        CHECK(internal_localtime_r(&t, &tm) == &tm && tm.tm_hour == 1);
        tm.tm_hour = 0;
        CHECK(internal_timegm(&tm) == t);
    }
}

static void test_strings(void) {
    char buf[16];
    char text[] = "a,b;;c";
    char* rest = text;
    char* copy;
    CHECK(internal_stpcpy(buf, "abc") == buf + 3 && strcmp(buf, "abc") == 0);
    memset(buf, 'z', sizeof(buf));
    CHECK(internal_stpncpy(buf, "ab", 4) == buf + 2 && buf[2] == 0 && buf[3] == 0 &&
          buf[4] == 'z');
    CHECK(internal_stpncpy(buf, "abcdef", 3) == buf + 3 && buf[3] == 0);
    CHECK(internal_memccpy(buf, "hello", 'l', 5) == buf + 3);
    CHECK(internal_memccpy(buf, "hello", 'q', 5) == NULL);
    CHECK(internal_mempcpy(buf, "xy", 2) == buf + 2);
    {
        static const char hay[] = "abcabd";
        CHECK(internal_memmem(hay, 6, "abd", 3) == (const void*)&hay[3]);
    }
    CHECK(internal_memmem("abc", 3, "abcd", 4) == NULL && internal_memmem("abc", 3, "", 0) != NULL);
    CHECK(strcmp(internal_strsep(&rest, ",;"), "a") == 0);
    CHECK(strcmp(internal_strsep(&rest, ",;"), "b") == 0);
    CHECK(strcmp(internal_strsep(&rest, ",;"), "") == 0);
    CHECK(strcmp(internal_strsep(&rest, ",;"), "c") == 0 && rest == NULL);
    CHECK(internal_strsep(&rest, ",;") == NULL);
    CHECK(strcmp(internal_strcasestr("Hello World", "WORLD"), "World") == 0);
    CHECK(internal_strcasestr("Hello", "xyz") == NULL);
    CHECK(internal_strnstr("hello world", "world", 11) != NULL);
    CHECK(internal_strnstr("hello world", "world", 10) == NULL);
    CHECK(strcmp(internal_index("a/b/c", '/'), "/b/c") == 0);
    CHECK(strcmp(internal_rindex("a/b/c", '/'), "/c") == 0);
    CHECK(internal_ffs(0) == 0 && internal_ffs(1) == 1 && internal_ffs(0x80000000u) == 32);
    CHECK(internal_ffsll((s64)1 << 40) == 41 && internal_ffs(-1) == 1);
    CHECK(internal_fls(0) == 0 && internal_fls(1) == 1 && internal_fls(-1) == 32);
    CHECK(internal_flsll(-1) == 64 && internal_flsll((s64)1 << 40) == 41);
    CHECK(internal_isascii(127) && !internal_isascii(128) && internal_toascii(0xc1) == 'A');
    CHECK(strcmp(internal_strerror(2), "No such file or directory") == 0);
    CHECK(strcmp(internal_strerror(9999), "Unknown error") == 0);
    CHECK(internal_strerror_r(22, buf, sizeof(buf)) == 34 && strlen(buf) == 15);
    CHECK(internal_strerror_r(5, buf, 4) == 34 && strcmp(buf, "Inp") == 0);
    copy = internal_strndup("abcdef", 3);
    CHECK(copy != NULL && strcmp(copy, "abc") == 0);
    free(copy);
}

static void test_wide(void) {
    static const libc_wchar_t abc[] = {'A', 'b', 'C', 0};
    static const libc_wchar_t abd[] = {'a', 'B', 'd', 0};
    static const libc_wchar_t sep[] = {',', ' ', 0};
    libc_wchar_t list[] = {'x', ',', ' ', 'y', 'z', ',', 0};
    libc_wchar_t out[8];
    libc_wchar_t* save = NULL;
    libc_wchar_t* tok;
    libc_wchar_t* copy;
    CHECK(internal_wcsnlen(abc, 2) == 2 && internal_wcsnlen(abc, 9) == 3);
    CHECK(internal_wcpcpy(out, abc) == out + 3 && out[3] == 0);
    CHECK(internal_wcpncpy(out, abc, 6) == out + 3 && out[5] == 0);
    CHECK(internal_wcscasecmp(abc, abd) < 0 && internal_wcsncasecmp(abc, abd, 2) == 0);
    CHECK(internal_wcscoll(abc, abd) < 0);
    CHECK(internal_wcsxfrm(out, abc, 2) == 3 && out[0] == 'A' && out[1] == 0);
    tok = internal_wcstok(list, sep, &save);
    CHECK(tok == list && tok[1] == 0);
    tok = internal_wcstok(NULL, sep, &save);
    CHECK(tok == list + 3 && tok[2] == 0);
    CHECK(internal_wcstok(NULL, sep, &save) == NULL);
    copy = internal_wcsdup(abc);
    CHECK(copy != NULL && memcmp(copy, abc, sizeof(abc)) == 0);
    free(copy);
    CHECK(internal_iswcntrl(7) && !internal_iswcntrl('a') && !internal_iswcntrl(0x3042));
    CHECK(internal_iswgraph('a') && !internal_iswgraph(' ') && internal_iswblank('\t'));
    CHECK(internal_iswctype('5', internal_wctype("digit")) &&
          !internal_iswctype('x', internal_wctype("digit")) && internal_wctype("nope") == 0 &&
          !internal_iswctype('x', 0));
    CHECK(internal_towctrans('a', internal_wctrans("toupper")) == 'A' &&
          internal_towctrans('A', internal_wctrans("tolower")) == 'a' &&
          internal_towctrans('a', 0) == 'a');
}

static void test_numbers(void) {
    s32 quo = 0;
    s64 last = -1;
    int i, same = 0;
    CHECK(fabs(internal_erf(0.5) - 0.5204998778130465) < 1e-12);
    CHECK(fabs(internal_tgamma(5.0) - 24.0) < 1e-9 && fabs(internal_lgamma(1.0)) < 1e-12);
    CHECK(internal_fdim(5.0, 3.0) == 2.0 && internal_fdim(3.0, 5.0) == 0.0);
    CHECK(internal_nextafter(1.0, 2.0) > 1.0 && internal_logb(8.0) == 3.0);
    CHECK(internal_ilogb(1024.0) == 10 && internal_ilogbf(0.5f) == -1);
    CHECK(internal_remquo(10.0, 3.0, &quo) == 1.0 && (quo & 7) == 3);
    CHECK(internal_scalbln(1.0, 10) == 1024.0 && internal_scalbln(1.0, (s64)1 << 40) > 1e300);
    CHECK(internal_nan("") != internal_nan("") && internal_acoshf(1.0f) == 0.0f);
    CHECK(internal__Sin(0.5, 0) == sin(0.5) && internal__Sin(0.5, 1) == cos(0.5) &&
          internal__Sin(0.5, 2) == -sin(0.5) && internal__Sin(0.5, 7) == -cos(0.5));
    CHECK(internal__FSin(0.5f, 0) == sinf(0.5f) && internal__FSin(0.5f, 1) == cosf(0.5f));
    internal_srandom(7);
    for (i = 0; i < 1000; i++) {
        const s64 r = internal_random();
        CHECK(r >= 0 && r <= 0x7fffffff);
        same += r == last;
        last = r;
    }
    CHECK(same == 0);
    internal_srandom(7);
    CHECK(internal_random() != last);
}

static s32 PS4_SYSV_ABI by_key(const void* a, const void* b, void* context) {
    const int x = *(const int*)a / *(const int*)context;
    const int y = *(const int*)b / *(const int*)context;
    return (x > y) - (x < y);
}

static void test_more(void) {
    static const s32 wformat[] = {'%', 'Y', '-', '%', 'm', '-', '%', 'd', ' ', '%', 'a', 0};
    static const s32 wwant[] = {'1', '9', '7', '1', '-', '0', '1', '-', '0', '1', ' ', 'F', 'r', 'i', 0};
    s32 wide[32];
    libc_tm_t tm;
    const char* end;
    int numbers[500];
    int i, divisor = 10, key = 1230;
    int* found;
    /* strptime: what strftime wrote, read back, over every day of 140 years */
    s64 day;
    for (day = -25567; day < 25567; day += 1) {
        const s64 seconds = day * 86400 + ((day * 7919) % 86400 + 86400) % 86400;
        char text[64];
        libc_tm_t back;
        CHECK(libc_time_to_tm(seconds, &tm));
        internal_strftime(text, sizeof(text), "%a %d %B %Y %I:%M:%S %p", &tm);
        memset(&back, 0, sizeof(back));
        end = internal_strptime(text, "%a %d %B %Y %I:%M:%S %p", &back);
        if (end == NULL || *end != 0 || back.tm_year != tm.tm_year || back.tm_mon != tm.tm_mon ||
            back.tm_mday != tm.tm_mday || back.tm_hour != tm.tm_hour ||
            back.tm_min != tm.tm_min || back.tm_sec != tm.tm_sec || back.tm_wday != tm.tm_wday) {
            if (failures < 5) {
                printf("strptime: %s\n", text);
            }
            failures++;
        }
    }
    memset(&tm, 0, sizeof(tm));
    end = internal_strptime("2026-12-03T09:30:05 rest", "%Y-%m-%dT%H:%M:%S", &tm);
    CHECK(end != NULL && strcmp(end, " rest") == 0 && tm.tm_year == 126 && tm.tm_mon == 11 &&
          tm.tm_mday == 3 && tm.tm_hour == 9 && tm.tm_min == 30 && tm.tm_sec == 5);
    CHECK(internal_strptime("12/31/99", "%D", &tm) != NULL && tm.tm_year == 99 &&
          tm.tm_mon == 11 && tm.tm_mday == 31);
    CHECK(internal_strptime("68", "%y", &tm) != NULL && tm.tm_year == 168);
    CHECK(internal_strptime("20 07", "%C %y", &tm) != NULL && tm.tm_year == 107);
    CHECK(internal_strptime("dec", "%b", &tm) != NULL && tm.tm_mon == 11);
    CHECK(internal_strptime("13", "%m", &tm) == NULL && internal_strptime("x", "%d", &tm) == NULL);
    CHECK(internal_strptime("12 AM", "%I %p", &tm) != NULL && tm.tm_hour == 0);
    CHECK(internal_strptime("12 pm", "%I %p", &tm) != NULL && tm.tm_hour == 12);
    /* wcsftime */
    CHECK(libc_time_to_tm(86400 * 365, &tm));
    CHECK(internal_wcsftime(wide, 32, wformat, &tm) == 14 &&
          memcmp(wide, wwant, sizeof(wwant)) == 0);
    CHECK(internal_wcsftime(wide, 14, wformat, &tm) == 0);
    /* qsort_s and bsearch_s: by tens, the context the divisor */
    for (i = 0; i < 500; i++) {
        numbers[i] = (i * 7919) % 5000;
    }
    CHECK(internal_qsort_s(numbers, 500, sizeof(int), by_key, &divisor) == 0);
    for (i = 1; i < 500; i++) {
        CHECK(numbers[i - 1] / 10 <= numbers[i] / 10);
    }
    found = (int*)internal_bsearch_s(&key, numbers, 500, sizeof(int), by_key, &divisor);
    CHECK(found != NULL && *found / 10 == 123);
    CHECK(internal_qsort_s(NULL, 3, sizeof(int), by_key, NULL) == 22);
}

int main(void) {
    test_more();
    test_time();
    test_strings();
    test_wide();
    test_numbers();
    if (failures) {
        printf("libc_internal_ext_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("libc_internal_ext_test: ok\n");
    return 0;
}
