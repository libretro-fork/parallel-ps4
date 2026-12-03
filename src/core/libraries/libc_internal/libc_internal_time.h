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

/* gmtime_r and localtime_r are the _s forms. timegm is mktime without the time zone. */
libc_tm_t* PS4_SYSV_ABI internal_gmtime_r(const s64* timer, libc_tm_t* out);
libc_tm_t* PS4_SYSV_ABI internal_localtime_r(const s64* timer, libc_tm_t* out);
s64 PS4_SYSV_ABI internal_timegm(libc_tm_t* tm);
/* The "C" locale's: English names, %c as "Thu Jan  1 00:00:00 1970", %x as %D, %X as %T.
 * %z and %Z give nothing: the nine fields say nothing of a time zone. 0 when the result
 * and its end do not fit in @max. */
size_t PS4_SYSV_ABI internal_strftime(char* s, size_t max, const char* format,
                                      const libc_tm_t* tm);
/* "Thu Jan  1 00:00:00 1970\n": 26 bytes with its end; NULL for a year of more than four
 * digits. asctime and ctime share one result. ctime is the local time. */
char* PS4_SYSV_ABI internal_asctime(const libc_tm_t* tm);
char* PS4_SYSV_ABI internal_asctime_r(const libc_tm_t* tm, char* buf);
char* PS4_SYSV_ABI internal_ctime(const s64* timer);
char* PS4_SYSV_ABI internal_ctime_r(const s64* timer, char* buf);

/* strftime's text as a wide string (32-bit characters); a format of 511 characters at most */
size_t PS4_SYSV_ABI internal_wcsftime(s32* s, size_t max, const s32* format,
                                      const libc_tm_t* tm);
/* strftime's other way round, for the "C" locale: reads @s by @format into the fields of
 * @tm the format names (the others are left as they were; the day of the week and of the
 * year are not worked out from the date). Where the reading ended, or NULL when @s does
 * not match. Names in any case, whole or their first three letters. */
const char* PS4_SYSV_ABI internal_strptime(const char* s, const char* format, libc_tm_t* tm);

RETRO_END_DECLS

#endif
