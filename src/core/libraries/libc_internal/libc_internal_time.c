/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stddef.h>

#include "core/libraries/kernel/kernel_c.h"
#include "core/libraries/libc_internal/libc_internal_time.h"

#define DAY_SECONDS 86400
#define ERA_DAYS 146097 /* 400 years */

/* The days from 1970-01-01 to the first of March of @year: years are counted from March,
 * so the leap day is a year's last */
static s64 days_to_march(s64 year) {
    const s64 era = (year >= 0 ? year : year - 399) / 400;
    const s64 yoe = year - era * 400;
    return era * ERA_DAYS + yoe * 365 + yoe / 4 - yoe / 100 - 719468;
}

static int is_leap(s64 year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

/* The day of the year the month @mon (0: January) starts at */
static int month_start(int mon, int leap) {
    static const s16 starts[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    return starts[mon] + (leap && mon >= 2);
}

int libc_time_to_tm(s64 seconds, libc_tm_t* out) {
    s64 days = seconds / DAY_SECONDS;
    s64 rest = seconds % DAY_SECONDS;
    s64 era, doe, yoe, year, doy, mp;
    int mon, leap;
    if (rest < 0) {
        rest += DAY_SECONDS;
        days--;
    }
    out->tm_hour = (s32)(rest / 3600);
    out->tm_min = (s32)(rest % 3600 / 60);
    out->tm_sec = (s32)(rest % 60);
    out->tm_wday = (s32)(((days % 7) + 11) % 7); /* 1970-01-01 was a Thursday */
    days += 719468;                              /* from 0000-03-01 */
    era = (days >= 0 ? days : days - (ERA_DAYS - 1)) / ERA_DAYS;
    doe = days - era * ERA_DAYS;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100); /* from the first of March */
    mp = (5 * doy + 2) / 153;                      /* 0: March */
    year = yoe + era * 400;
    mon = (int)(mp < 10 ? mp + 2 : mp - 10);
    if (mon < 2) {
        year++;
    }
    if (year - 1900 > 0x7fffffff || year - 1900 < -(s64)0x7fffffff) {
        return 0;
    }
    leap = is_leap(year);
    out->tm_mday = (s32)(doy - (153 * mp + 2) / 5 + 1);
    out->tm_mon = mon;
    out->tm_year = (s32)(year - 1900);
    out->tm_yday = month_start(mon, leap) + out->tm_mday - 1;
    out->tm_isdst = 0;
    return 1;
}

s64 libc_tm_to_time(libc_tm_t* tm) {
    s64 year = (s64)tm->tm_year + 1900;
    s64 mon = tm->tm_mon;
    s64 days, seconds;
    year += mon / 12;
    mon %= 12;
    if (mon < 0) {
        mon += 12;
        year--;
    }
    /* From March: January and February belong to the year before */
    days = days_to_march(mon < 2 ? year - 1 : year) +
           (153 * (mon < 2 ? mon + 10 : mon - 2) + 2) / 5 + ((s64)tm->tm_mday - 1);
    seconds = days * DAY_SECONDS + (s64)tm->tm_hour * 3600 + (s64)tm->tm_min * 60 + tm->tm_sec;
    if (!libc_time_to_tm(seconds, tm)) {
        return -1;
    }
    return seconds;
}

/* The seconds local time is ahead of UTC */
static s64 local_offset(void) {
    kernel_timezone_t tz;
    tz.tz_minuteswest = 0;
    tz.tz_dsttime = 0;
    if (kernel_gettimezone(&tz) != 0) {
        return 0;
    }
    return -(s64)tz.tz_minuteswest * 60;
}

s64 PS4_SYSV_ABI internal_time(s64* out) {
    kernel_timespec_t now;
    now.tv_sec = 0;
    now.tv_nsec = 0;
    if (kernel_clock_gettime(0 /* the real time clock */, &now) != 0) {
        return -1;
    }
    if (out != NULL) {
        *out = now.tv_sec;
    }
    return now.tv_sec;
}

/* The one result gmtime and localtime share, as the C standard lets them */
static libc_tm_t shared_tm;

libc_tm_t* PS4_SYSV_ABI internal_gmtime_s(const s64* timer, libc_tm_t* out) {
    if (timer == NULL || out == NULL || !libc_time_to_tm(*timer, out)) {
        return NULL;
    }
    return out;
}

libc_tm_t* PS4_SYSV_ABI internal_gmtime(const s64* timer) {
    return internal_gmtime_s(timer, &shared_tm);
}

libc_tm_t* PS4_SYSV_ABI internal_localtime_s(const s64* timer, libc_tm_t* out) {
    if (timer == NULL || out == NULL || !libc_time_to_tm(*timer + local_offset(), out)) {
        return NULL;
    }
    return out;
}

libc_tm_t* PS4_SYSV_ABI internal_localtime(const s64* timer) {
    return internal_localtime_s(timer, &shared_tm);
}

s64 PS4_SYSV_ABI internal_mktime(libc_tm_t* tm) {
    s64 local;
    if (tm == NULL) {
        return -1;
    }
    local = libc_tm_to_time(tm);
    return local == -1 && tm->tm_year != 69 ? -1 : local - local_offset();
}

double PS4_SYSV_ABI internal_difftime(s64 end, s64 start) {
    return (double)(end - start);
}
