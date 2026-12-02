/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_TIME_H
#define SHADPS4_LIBC_INTERNAL_TIME_H

/* libSceLibcInternal's calendar functions: time, gmtime, localtime, mktime and the _s forms.
 * The time is the kernel's (which the frontend's frames move, not the host's clock) and the
 * local time is the kernel's time zone's, without daylight saving. The calendar is the
 * Gregorian one both ways from 1970, by arithmetic. Defined in libc_internal_time.c,
 * registered in libs.cpp. */

#include <retro_common_api.h>

#include "common/types.h"

RETRO_BEGIN_DECLS

/* The fields of the C standard's struct tm, in its order. The callers' struct may end here,
 * so nothing after these is written. */
typedef struct libc_tm {
    s32 tm_sec;
    s32 tm_min;
    s32 tm_hour;
    s32 tm_mday;
    s32 tm_mon;  /* 0-11 */
    s32 tm_year; /* since 1900 */
    s32 tm_wday; /* 0: Sunday */
    s32 tm_yday; /* 0-365 */
    s32 tm_isdst;
} libc_tm_t;

/* @seconds since 1970 as a date and time of day; 0 when the year does not fit */
int libc_time_to_tm(s64 seconds, libc_tm_t* out);

/* The seconds since 1970 of @tm's date and time, whose fields may be out of their ranges
 * (month 14, day 0, second -5); @tm gets them brought into range, with the day of the week
 * and of the year */
s64 libc_tm_to_time(libc_tm_t* tm);

s64 PS4_SYSV_ABI internal_time(s64* out);
libc_tm_t* PS4_SYSV_ABI internal_gmtime(const s64* timer);
libc_tm_t* PS4_SYSV_ABI internal_gmtime_s(const s64* timer, libc_tm_t* out);
libc_tm_t* PS4_SYSV_ABI internal_localtime(const s64* timer);
libc_tm_t* PS4_SYSV_ABI internal_localtime_s(const s64* timer, libc_tm_t* out);
s64 PS4_SYSV_ABI internal_mktime(libc_tm_t* tm);
double PS4_SYSV_ABI internal_difftime(s64 end, s64 start);

RETRO_END_DECLS

#endif
