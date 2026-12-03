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

libc_tm_t* PS4_SYSV_ABI internal_gmtime_r(const s64* timer, libc_tm_t* out) {
    return internal_gmtime_s(timer, out);
}

libc_tm_t* PS4_SYSV_ABI internal_localtime_r(const s64* timer, libc_tm_t* out) {
    return internal_localtime_s(timer, out);
}

s64 PS4_SYSV_ABI internal_timegm(libc_tm_t* tm) {
    return tm == NULL ? -1 : libc_tm_to_time(tm);
}

static const char day_names[7][10] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                      "Thursday", "Friday", "Saturday"};
static const char month_names[12][10] = {"January",   "February", "March",    "April",
                                         "May",       "June",     "July",     "August",
                                         "September", "October",  "November", "December"};

/* Where strftime writes: what does not fit is counted and not written */
typedef struct time_out {
    char* s;
    size_t max;
    size_t len;
} time_out_t;

static void out_char(time_out_t* o, char c) {
    if (o->len < o->max) {
        o->s[o->len] = c;
    }
    o->len++;
}

static void out_text(time_out_t* o, const char* text, size_t n) {
    size_t i;
    for (i = 0; i < n && text[i] != 0; i++) {
        out_char(o, text[i]);
    }
}

/* @value in at least @width digits, padded with @pad; a negative one with its sign first */
static void out_number(time_out_t* o, s64 value, int width, char pad) {
    char digits[24];
    int n = 0;
    u64 v = value < 0 ? (u64)0 - (u64)value : (u64)value;
    if (value < 0) {
        out_char(o, '-');
        width--;
    }
    do {
        digits[n++] = (char)('0' + (int)(v % 10));
        v /= 10;
    } while (v != 0);
    for (; width > n; width--) {
        out_char(o, pad);
    }
    while (n > 0) {
        out_char(o, digits[--n]);
    }
}

static int tm_in(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

static int year_is_leap(s64 year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

/* ISO 8601's week of @tm (1 to 53), whose year (the one most of the week's days are in)
 * goes to @iso_year */
static int iso_week(const libc_tm_t* tm, s64* iso_year) {
    const int wday = (tm->tm_wday + 6) % 7; /* 0: Monday */
    s64 year = (s64)tm->tm_year + 1900;
    int week = (tm->tm_yday - wday + 10) / 7;
    if (week < 1) {
        /* The last week of the year before: 53 when that year began on a Thursday, or on a
         * Wednesday and was a leap year */
        const int days_before = year_is_leap(year - 1) ? 366 : 365;
        year--;
        week = (tm->tm_yday + days_before - wday + 10) / 7;
    } else if (week == 53) {
        const int days = year_is_leap(year) ? 366 : 365;
        /* The year's last days from Monday to Wednesday belong to the next year's week 1 */
        if (tm->tm_yday - wday + 3 >= days) {
            year++;
            week = 1;
        }
    }
    *iso_year = year;
    return week;
}

static void format_time(time_out_t* o, const char* format, const libc_tm_t* tm) {
    const s64 year = (s64)tm->tm_year + 1900;
    const int hour12 = tm->tm_hour % 12 == 0 ? 12 : tm->tm_hour % 12;
    for (; *format != 0; format++) {
        s64 iso_year;
        if (*format != '%') {
            out_char(o, *format);
            continue;
        }
        format++;
        if (*format == 'E' || *format == 'O') {
            format++; /* the "C" locale has no other forms */
        }
        switch (*format) {
        case 0:
            return;
        case 'a':
            out_text(o, day_names[tm_in(tm->tm_wday, 0, 6)], 3);
            break;
        case 'A':
            out_text(o, day_names[tm_in(tm->tm_wday, 0, 6)], 10);
            break;
        case 'b':
        case 'h':
            out_text(o, month_names[tm_in(tm->tm_mon, 0, 11)], 3);
            break;
        case 'B':
            out_text(o, month_names[tm_in(tm->tm_mon, 0, 11)], 10);
            break;
        case 'c':
            format_time(o, "%a %b %e %H:%M:%S %Y", tm);
            break;
        case 'C':
            out_number(o, (year - (year % 100 < 0 ? 100 + year % 100 : year % 100)) / 100, 2,
                       '0');
            break;
        case 'd':
            out_number(o, tm->tm_mday, 2, '0');
            break;
        case 'D':
        case 'x':
            format_time(o, "%m/%d/%y", tm);
            break;
        case 'e':
            out_number(o, tm->tm_mday, 2, ' ');
            break;
        case 'F':
            format_time(o, "%Y-%m-%d", tm);
            break;
        case 'g':
            iso_week(tm, &iso_year);
            out_number(o, ((iso_year % 100) + 100) % 100, 2, '0');
            break;
        case 'G':
            iso_week(tm, &iso_year);
            out_number(o, iso_year, 1, '0');
            break;
        case 'H':
            out_number(o, tm->tm_hour, 2, '0');
            break;
        case 'I':
            out_number(o, hour12, 2, '0');
            break;
        case 'j':
            out_number(o, (s64)tm->tm_yday + 1, 3, '0');
            break;
        case 'm':
            out_number(o, (s64)tm->tm_mon + 1, 2, '0');
            break;
        case 'M':
            out_number(o, tm->tm_min, 2, '0');
            break;
        case 'n':
            out_char(o, '\n');
            break;
        case 'p':
            out_text(o, tm->tm_hour < 12 ? "AM" : "PM", 2);
            break;
        case 'r':
            format_time(o, "%I:%M:%S %p", tm);
            break;
        case 'R':
            format_time(o, "%H:%M", tm);
            break;
        case 'S':
            out_number(o, tm->tm_sec, 2, '0');
            break;
        case 't':
            out_char(o, '\t');
            break;
        case 'T':
        case 'X':
            format_time(o, "%H:%M:%S", tm);
            break;
        case 'u':
            out_number(o, tm->tm_wday == 0 ? 7 : tm->tm_wday, 1, '0');
            break;
        case 'U':
            out_number(o, (tm->tm_yday + 7 - tm->tm_wday) / 7, 2, '0');
            break;
        case 'V':
            out_number(o, iso_week(tm, &iso_year), 2, '0');
            break;
        case 'w':
            out_number(o, tm->tm_wday, 1, '0');
            break;
        case 'W':
            out_number(o, (tm->tm_yday + 7 - (tm->tm_wday + 6) % 7) / 7, 2, '0');
            break;
        case 'y':
            out_number(o, ((year % 100) + 100) % 100, 2, '0');
            break;
        case 'Y':
            out_number(o, year, 1, '0');
            break;
        case 'z':
        case 'Z':
            /* The fields say nothing of a time zone: no characters, as the standard has it */
            break;
        case '%':
            out_char(o, '%');
            break;
        default:
            out_char(o, '%');
            out_char(o, *format);
            break;
        }
    }
}

size_t PS4_SYSV_ABI internal_strftime(char* s, size_t max, const char* format,
                                      const libc_tm_t* tm) {
    time_out_t o;
    o.s = s;
    o.max = max;
    o.len = 0;
    format_time(&o, format, tm);
    if (o.len >= max) {
        return 0; /* it and its end do not fit: what @s holds is not to be used */
    }
    s[o.len] = 0;
    return o.len;
}

char* PS4_SYSV_ABI internal_asctime_r(const libc_tm_t* tm, char* buf) {
    const size_t n = internal_strftime(buf, 26, "%a %b %e %H:%M:%S %Y\n", tm);
    return n == 0 ? NULL : buf;
}

/* The one result asctime and ctime share, as the C standard lets them */
static char shared_text[26];

char* PS4_SYSV_ABI internal_asctime(const libc_tm_t* tm) {
    return internal_asctime_r(tm, shared_text);
}

char* PS4_SYSV_ABI internal_ctime_r(const s64* timer, char* buf) {
    libc_tm_t tm;
    if (internal_localtime_s(timer, &tm) == NULL) {
        return NULL;
    }
    return internal_asctime_r(&tm, buf);
}

char* PS4_SYSV_ABI internal_ctime(const s64* timer) {
    return internal_ctime_r(timer, shared_text);
}

/* wcsftime: strftime's text, widened. The format's characters are the "C" locale's (below
 * 128; another is written as it is by strftime's rule for what is no conversion, as a '?'). */
#define WIDE_TIME_MAX 512

size_t PS4_SYSV_ABI internal_wcsftime(s32* s, size_t max, const s32* format,
                                      const libc_tm_t* tm) {
    char narrow_format[WIDE_TIME_MAX];
    char text[WIDE_TIME_MAX];
    size_t i;
    size_t n;
    for (i = 0; format[i] != 0; i++) {
        if (i + 1 >= WIDE_TIME_MAX) {
            return 0;
        }
        narrow_format[i] = (char)(format[i] > 0 && format[i] < 128 ? format[i] : '?');
    }
    narrow_format[i] = 0;
    n = internal_strftime(text, sizeof(text), narrow_format, tm);
    if (n == 0 || n >= max) {
        return 0;
    }
    for (i = 0; i <= n; i++) {
        s[i] = (s32)(unsigned char)text[i];
    }
    return n;
}

/* strptime: a number of @digits at most at *@s, within @low and @high */
static int parse_number(const char** s, int digits, int low, int high, int* out) {
    const char* p = *s;
    int value = 0;
    int n = 0;
    while (n < digits && *p >= '0' && *p <= '9') {
        value = value * 10 + (*p - '0');
        p++;
        n++;
    }
    if (n == 0 || value < low || value > high) {
        return 0;
    }
    *s = p;
    *out = value;
    return 1;
}

static int lower_of(int c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

/* One of @count names of 10 bytes each at *@s, whole or its first three letters, in any
 * case; -1 when none */
static int parse_name(const char** s, const char names[][10], int count) {
    int i;
    for (i = 0; i < count; i++) {
        size_t n = 0;
        while (names[i][n] != 0 && lower_of((unsigned char)(*s)[n]) == lower_of(names[i][n])) {
            n++;
        }
        if (names[i][n] == 0 || n >= 3) {
            /* The whole name when it is all there, else the three letters */
            *s += names[i][n] == 0 ? n : 3;
            return i;
        }
    }
    return -1;
}

static int space_of(int c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

const char* PS4_SYSV_ABI internal_strptime(const char* s, const char* format, libc_tm_t* tm) {
    int pm = -1; /* 0: AM, 1: PM */
    int hour12 = -1;
    int century = -1;
    int year2 = -1;
    for (; *format != 0; format++) {
        int v;
        if (space_of((unsigned char)*format)) {
            while (space_of((unsigned char)*s)) {
                s++;
            }
            continue;
        }
        if (*format != '%') {
            if (*s != *format) {
                return NULL;
            }
            s++;
            continue;
        }
        format++;
        if (*format == 'E' || *format == 'O') {
            format++;
        }
        /* The conversions that read a number or a name skip white space before it */
        if (*format != '%' && *format != 'n' && *format != 't' && *format != 0) {
            while (space_of((unsigned char)*s)) {
                s++;
            }
        }
        switch (*format) {
        case 'a':
        case 'A':
            if ((v = parse_name(&s, day_names, 7)) < 0) {
                return NULL;
            }
            tm->tm_wday = v;
            break;
        case 'b':
        case 'B':
        case 'h':
            if ((v = parse_name(&s, month_names, 12)) < 0) {
                return NULL;
            }
            tm->tm_mon = v;
            break;
        case 'c':
            if ((s = internal_strptime(s, "%a %b %e %H:%M:%S %Y", tm)) == NULL) {
                return NULL;
            }
            break;
        case 'C':
            if (!parse_number(&s, 2, 0, 99, &century)) {
                return NULL;
            }
            break;
        case 'd':
        case 'e':
            if (!parse_number(&s, 2, 1, 31, &tm->tm_mday)) {
                return NULL;
            }
            break;
        case 'D':
        case 'x':
            if ((s = internal_strptime(s, "%m/%d/%y", tm)) == NULL) {
                return NULL;
            }
            break;
        case 'F':
            if ((s = internal_strptime(s, "%Y-%m-%d", tm)) == NULL) {
                return NULL;
            }
            break;
        case 'H':
            if (!parse_number(&s, 2, 0, 23, &tm->tm_hour)) {
                return NULL;
            }
            break;
        case 'I':
            if (!parse_number(&s, 2, 1, 12, &hour12)) {
                return NULL;
            }
            break;
        case 'j':
            if (!parse_number(&s, 3, 1, 366, &v)) {
                return NULL;
            }
            tm->tm_yday = v - 1;
            break;
        case 'm':
            if (!parse_number(&s, 2, 1, 12, &v)) {
                return NULL;
            }
            tm->tm_mon = v - 1;
            break;
        case 'M':
            if (!parse_number(&s, 2, 0, 59, &tm->tm_min)) {
                return NULL;
            }
            break;
        case 'n':
        case 't':
            while (space_of((unsigned char)*s)) {
                s++;
            }
            break;
        case 'p':
            if (lower_of((unsigned char)s[0]) == 'a' && lower_of((unsigned char)s[1]) == 'm') {
                pm = 0;
            } else if (lower_of((unsigned char)s[0]) == 'p' &&
                       lower_of((unsigned char)s[1]) == 'm') {
                pm = 1;
            } else {
                return NULL;
            }
            s += 2;
            break;
        case 'r':
            if ((s = internal_strptime(s, "%I:%M:%S %p", tm)) == NULL) {
                return NULL;
            }
            break;
        case 'R':
            if ((s = internal_strptime(s, "%H:%M", tm)) == NULL) {
                return NULL;
            }
            break;
        case 'S':
            if (!parse_number(&s, 2, 0, 60, &tm->tm_sec)) {
                return NULL;
            }
            break;
        case 'T':
        case 'X':
            if ((s = internal_strptime(s, "%H:%M:%S", tm)) == NULL) {
                return NULL;
            }
            break;
        case 'w':
            if (!parse_number(&s, 1, 0, 6, &tm->tm_wday)) {
                return NULL;
            }
            break;
        case 'y':
            if (!parse_number(&s, 2, 0, 99, &year2)) {
                return NULL;
            }
            break;
        case 'Y':
            if (!parse_number(&s, 4, 0, 9999, &v)) {
                return NULL;
            }
            tm->tm_year = v - 1900;
            century = -1;
            year2 = -1;
            break;
        case '%':
            if (*s != '%') {
                return NULL;
            }
            s++;
            break;
        default:
            return NULL;
        }
    }
    if (hour12 >= 0) {
        /* 12 AM is 0 and 12 PM is 12 */
        tm->tm_hour = hour12 % 12 + (pm == 1 ? 12 : 0);
    } else if (pm == 1 && tm->tm_hour < 12) {
        tm->tm_hour += 12;
    }
    if (century >= 0) {
        tm->tm_year = century * 100 + (year2 >= 0 ? year2 : 0) - 1900;
    } else if (year2 >= 0) {
        /* Two digits alone: 69 to 99 are 1969 to 1999, 0 to 68 are 2000 to 2068 */
        tm->tm_year = year2 < 69 ? year2 + 100 : year2;
    }
    return s;
}
