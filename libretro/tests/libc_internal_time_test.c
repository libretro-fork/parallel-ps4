/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's own libSceLibcInternal, its calendar: every day from 1600 to 2400 against a
 * count kept by the rules themselves (the month lengths, the leap years, the week going
 * round), dates with their known seconds, and mktime bringing fields into range. The
 * kernel's clock and time zone are stand-ins here: 1000000000 seconds, an hour east. */

#include <stdio.h>

#include "core/libraries/kernel/kernel_c.h"
#include "core/libraries/libc_internal/libc_internal_time.h"

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            printf("libc_internal_time_test: line %d: %s\n", __LINE__, #cond);                 \
            return 1;                                                                          \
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

static int leap(int y) {
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

int main(void) {
    static const int len[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    libc_tm_t tm, back;
    s64 day = -135140; /* 1600-01-01, a Saturday */
    s64 t;
    int y, m, d, yday, wday = 6;
    for (y = 1600; y < 2400; y++) {
        yday = 0;
        for (m = 0; m < 12; m++) {
            const int n = len[m] + (m == 1 && leap(y));
            for (d = 1; d <= n; d++) {
                CHECK(libc_time_to_tm(day * 86400 + 86399, &tm));
                CHECK(tm.tm_year == y - 1900 && tm.tm_mon == m && tm.tm_mday == d);
                CHECK(tm.tm_yday == yday && tm.tm_wday == wday);
                CHECK(tm.tm_hour == 23 && tm.tm_min == 59 && tm.tm_sec == 59);
                back = tm;
                back.tm_wday = back.tm_yday = -1;
                CHECK(libc_tm_to_time(&back) == day * 86400 + 86399);
                CHECK(back.tm_wday == wday && back.tm_yday == yday);
                day++;
                yday++;
                wday = (wday + 1) % 7;
            }
        }
    }
    CHECK(day == 157054); /* 2400-01-01 */

    CHECK(libc_time_to_tm(0, &tm) && tm.tm_year == 70 && tm.tm_yday == 0 && tm.tm_wday == 4);
    CHECK(libc_time_to_tm(951782400, &tm)); /* 2000-02-29 */
    CHECK(tm.tm_year == 100 && tm.tm_mon == 1 && tm.tm_mday == 29 && tm.tm_wday == 2);
    CHECK(libc_time_to_tm(-1, &tm) && tm.tm_year == 69 && tm.tm_mon == 11 && tm.tm_mday == 31);
    CHECK(!libc_time_to_tm((s64)1 << 62, &tm));

    /* Month 14 of 2019 (March 2020) with day 0 and second -5: 5 seconds before February 29 */
    tm.tm_year = 119, tm.tm_mon = 14, tm.tm_mday = 0, tm.tm_hour = 0, tm.tm_min = 0;
    tm.tm_sec = -5;
    CHECK(libc_tm_to_time(&tm) == 1582934400 - 5);
    CHECK(tm.tm_year == 120 && tm.tm_mon == 1 && tm.tm_mday == 28 && tm.tm_hour == 23);
    CHECK(tm.tm_min == 59 && tm.tm_sec == 55);
    tm.tm_year = 70, tm.tm_mon = -1, tm.tm_mday = 1, tm.tm_hour = 0, tm.tm_min = 0;
    tm.tm_sec = 0;
    CHECK(libc_tm_to_time(&tm) == -31 * 86400 && tm.tm_year == 69 && tm.tm_mon == 11);

    /* The functions: the stand-in clock, and local time an hour ahead */
    CHECK(internal_time(&t) == 1000000000 && t == 1000000000);
    CHECK(internal_time(NULL) == 1000000000);
    CHECK(internal_gmtime_s(&t, &tm) == &tm); /* 2001-09-09 01:46:40 */
    CHECK(tm.tm_year == 101 && tm.tm_mon == 8 && tm.tm_mday == 9 && tm.tm_hour == 1);
    CHECK(tm.tm_min == 46 && tm.tm_sec == 40 && tm.tm_wday == 0);
    CHECK(internal_localtime_s(&t, &tm) == &tm && tm.tm_hour == 2);
    CHECK(internal_mktime(&tm) == t);
    CHECK(internal_gmtime(&t)->tm_hour == 1 && internal_localtime(&t)->tm_hour == 2);
    CHECK(internal_gmtime_s(NULL, &tm) == NULL && internal_gmtime_s(&t, NULL) == NULL);
    CHECK(internal_mktime(NULL) == -1);
    printf("libc_internal_time_test: ok\n");
    return 0;
}
