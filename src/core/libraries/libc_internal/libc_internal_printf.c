/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* libSceLibcInternal's formatted output, written from the C standard: one engine for the
 * narrow and the wide functions, reading the caller's own variable arguments (common/
 * va_ctx.h) with the caller's sizes (its long, size_t and pointers 8 bytes, its wchar_t 32
 * bits, its long double the x87's 80 bits, handed on the stack).
 *
 * Numbers with a fraction are written exactly: a double is a whole number of at most 53
 * bits times a power of two, so its decimal digits are all there to be worked out, in whole
 * number arithmetic (the whole part by dividing a many-word number by 10^9, the fraction by
 * multiplying one by 10^9), and the rounding to the precision asked for is of those digits,
 * to the nearest with a tie to the even digit. Nothing is allocated; the digits are on the
 * stack. */

#include <math.h>
#include <string.h>

#include "core/libraries/libc_internal/libc_internal_printf.h"

/* Where the text goes: a narrow or a wide buffer, counted past its end */
typedef struct fmt_out {
    char* narrow;
    s32* wide;
    size_t max; /* characters the buffer holds, its end among them */
    size_t len; /* characters the whole has so far */
} fmt_out_t;

static void put(fmt_out_t* o, u32 c) {
    if (o->len + 1 < o->max) {
        if (o->wide != NULL) {
            o->wide[o->len] = (s32)c;
        } else if (o->narrow != NULL) {
            /* The "C" locale has no byte for a character above 255 */
            o->narrow[o->len] = (char)(c > 255 ? '?' : c);
        }
    }
    o->len++;
}

static void put_many(fmt_out_t* o, u32 c, size_t n) {
    while (n-- > 0) {
        put(o, c);
    }
}

/* The format: a narrow or a wide string */
typedef struct fmt_in {
    const char* narrow;
    const s32* wide;
} fmt_in_t;

static u32 in_at(const fmt_in_t* in, size_t i) {
    return in->wide != NULL ? (u32)in->wide[i] : (u32)(unsigned char)in->narrow[i];
}

#define F_LEFT 1
#define F_PLUS 2
#define F_SPACE 4
#define F_HASH 8
#define F_ZERO 16
#define F_UPPER 32

enum { L_NONE, L_HH, L_H, L_L, L_LL, L_BIG, L_LD };

/* A long double of the caller's: on the stack, at the next 16 bytes aligned to 16. As a
 * double, rounded to the nearest (its 64 bits of number are more than a double's 53). */
static double arg_long_double(va_ctx_list_t* l) {
    u8* at = (u8*)(((uintptr_t)l->overflow_arg_area + 15) & ~(uintptr_t)15);
    u64 mantissa;
    u16 sign_exp;
    int exponent;
    double value;
    memcpy(&mantissa, at, 8);
    memcpy(&sign_exp, at + 8, 2);
    l->overflow_arg_area = at + 16;
    exponent = sign_exp & 0x7fff;
    if (exponent == 0x7fff) {
        value = (mantissa << 1) != 0 ? NAN : HUGE_VAL;
    } else {
        /* The two halves are exact doubles; their sum is rounded once, and so is the scaling */
        value = ldexp((double)(mantissa >> 32) * 4294967296.0 + (double)(mantissa & 0xffffffffu),
                      exponent - 16383 - 63);
    }
    return (sign_exp & 0x8000) ? -value : value;
}

/* A field: @sign (0 for none), a @prefix ("0x"), zeros, @body, zeros again (digits of a
 * precision the number does not have), padded to @width */
static void put_field(fmt_out_t* o, char sign, const char* prefix, size_t zeros,
                      const char* body, size_t body_len, size_t zeros_after, size_t width,
                      int flags) {
    const size_t prefix_len = prefix != NULL ? strlen(prefix) : 0;
    const size_t len = (sign != 0) + prefix_len + zeros + body_len + zeros_after;
    const size_t pad = width > len ? width - len : 0;
    size_t i;
    if (!(flags & (F_LEFT | F_ZERO))) {
        put_many(o, ' ', pad);
    }
    if (sign != 0) {
        put(o, (u32)sign);
    }
    for (i = 0; i < prefix_len; i++) {
        put(o, (u32)prefix[i]);
    }
    if ((flags & F_ZERO) && !(flags & F_LEFT)) {
        put_many(o, '0', pad);
    }
    put_many(o, '0', zeros);
    for (i = 0; i < body_len; i++) {
        put(o, (u32)(unsigned char)body[i]);
    }
    put_many(o, '0', zeros_after);
    if (flags & F_LEFT) {
        put_many(o, ' ', pad);
    }
}

static char sign_of(int negative, int flags) {
    return negative ? '-' : (flags & F_PLUS) ? '+' : (flags & F_SPACE) ? ' ' : 0;
}

static void put_integer(fmt_out_t* o, u64 value, int negative, unsigned base, int flags,
                        size_t width, int precision) {
    char digits[24];
    size_t n = 0;
    const char* const set = (flags & F_UPPER) ? "0123456789ABCDEF" : "0123456789abcdef";
    const char* prefix = NULL;
    size_t zeros = 0;
    const int had_value = value != 0;
    while (value != 0) {
        digits[sizeof(digits) - 1 - n++] = set[value % base];
        value /= base;
    }
    if (precision < 0) {
        precision = 1;
    } else {
        flags &= ~F_ZERO; /* a precision is the number's own zeros */
    }
    if ((size_t)precision > n) {
        zeros = (size_t)precision - n;
    }
    if (flags & F_HASH) {
        if (base == 8 && zeros == 0) {
            zeros = 1;
        } else if (base == 16 && had_value) {
            prefix = (flags & F_UPPER) ? "0X" : "0x";
        }
    }
    put_field(o, sign_of(negative, flags), prefix, zeros, digits + sizeof(digits) - n, n, 0,
              width, flags);
}

/* The decimal digits of a double: 309 before the point at most, and as many after it as are
 * asked for, of the 1074 there can be */
#define DEC_WHOLE_MAX 310
#define DEC_FRAC_MAX 1100
#define DEC_WORDS 36 /* 32-bit words of a number of 1074 + 53 bits */

typedef struct decimal {
    char digits[DEC_WHOLE_MAX + DEC_FRAC_MAX + 2]; /* one spare in front for a carry */
    size_t first;                                  /* where they start (1, or 0 after a carry) */
    size_t whole;                                  /* how many are before the point */
    size_t count;                                  /* how many there are */
    int rest;                                      /* more digits follow that are not all 0 */
} decimal_t;

/* @mantissa * 2^@exp2, with @frac_wanted digits after the point at most */
static void decimal_of(decimal_t* d, u64 mantissa, int exp2, size_t frac_wanted) {
    u32 words[DEC_WORDS];
    size_t used = 0;
    size_t i;
    u64 whole_low = 0;
    d->first = 1;
    d->whole = 0;
    d->count = 0;
    d->rest = 0;
    memset(words, 0, sizeof(words));

    if (exp2 >= 0) {
        /* A whole number: the mantissa shifted up */
        const size_t word = (size_t)exp2 / 32;
        const unsigned bit = (unsigned)exp2 % 32;
        words[word] = (u32)(mantissa << bit);
        words[word + 1] = (u32)(mantissa >> (32 - bit));
        if (bit != 0) {
            words[word + 2] = (u32)(mantissa >> (64 - bit));
        }
        used = word + 3;
    } else if (exp2 > -64) {
        whole_low = mantissa >> -exp2;
        words[0] = (u32)whole_low;
        words[1] = (u32)(whole_low >> 32);
        used = 2;
    }
    /* The whole part's digits, nine at a time from its low end */
    {
        char rev[DEC_WHOLE_MAX + 9];
        size_t n = 0;
        while (used > 0 && words[used - 1] == 0) {
            used--;
        }
        while (used > 0) {
            u64 rem = 0;
            int k;
            for (i = used; i-- > 0;) {
                const u64 cur = (rem << 32) | words[i];
                words[i] = (u32)(cur / 1000000000u);
                rem = cur % 1000000000u;
            }
            while (used > 0 && words[used - 1] == 0) {
                used--;
            }
            for (k = 0; k < 9; k++) {
                rev[n++] = (char)('0' + (int)(rem % 10));
                rem /= 10;
            }
        }
        while (n > 0 && rev[n - 1] == '0') {
            n--;
        }
        for (i = 0; i < n; i++) {
            d->digits[d->first + i] = rev[n - 1 - i];
        }
        d->whole = n;
        d->count = n;
    }
    if (exp2 >= 0) {
        return;
    }
    /* The fraction: the mantissa's bits below the point, as a number of -exp2 bits whose top
     * is the point; times 10^9 it carries nine digits out past it */
    {
        const size_t bits = (size_t)-exp2;
        const size_t top = (bits + 31) / 32; /* words of the fraction */
        const unsigned shift = (unsigned)(top * 32 - bits);
        u64 frac = exp2 > -64 ? mantissa & ((((u64)1) << -exp2) - 1) : mantissa;
        size_t low = 0;
        memset(words, 0, sizeof(words));
        /* frac << shift, in the low words of @top (it is below 2^bits) */
        words[0] = (u32)(frac << shift);
        words[1] = (u32)(shift != 0 ? frac >> (32 - shift) : frac >> 32);
        if (top > 2) {
            words[2] = (u32)(shift != 0 ? (frac >> 32) >> (32 - shift) : 0);
        }
        used = top;
        while (frac_wanted > 0) {
            u64 carry = 0;
            u32 nine;
            int k;
            char group[9];
            while (low < used && words[low] == 0) {
                low++;
            }
            if (low == used) {
                break; /* no more digits that are not 0 */
            }
            for (i = low; i < used; i++) {
                const u64 cur = (u64)words[i] * 1000000000u + carry;
                words[i] = (u32)cur;
                carry = cur >> 32;
            }
            nine = (u32)carry;
            for (k = 8; k >= 0; k--) {
                group[k] = (char)('0' + (int)(nine % 10));
                nine /= 10;
            }
            for (k = 0; k < 9 && frac_wanted > 0; k++, frac_wanted--) {
                d->digits[d->first + d->count++] = group[k];
            }
            for (; k < 9; k++) {
                d->rest |= group[k] != '0';
            }
        }
        for (i = low; i < used && !d->rest; i++) {
            d->rest |= words[i] != 0;
        }
    }
}

/* Cuts the digits to @keep of them, rounding to the nearest, a tie to the even digit.
 * Whether the number gained a digit in front (9.99 to 10.0). */
static int decimal_round(decimal_t* d, size_t keep) {
    char* const at = d->digits + d->first;
    int up;
    size_t i;
    if (keep >= d->count) {
        return 0;
    }
    up = at[keep] > '5';
    if (at[keep] == '5') {
        int more = d->rest;
        for (i = keep + 1; i < d->count && !more; i++) {
            more = at[i] != '0';
        }
        up = more || (keep > 0 ? (at[keep - 1] - '0') & 1 : 0);
    }
    d->count = keep;
    d->rest = 0;
    if (!up) {
        return 0;
    }
    for (i = keep; i-- > 0;) {
        if (at[i] != '9') {
            at[i]++;
            return 0;
        }
        at[i] = '0';
    }
    d->first--;
    d->digits[d->first] = '1';
    d->count++;
    d->whole++;
    return 1;
}

static void put_special(fmt_out_t* o, double value, int negative, int flags, size_t width) {
    const char* const text =
        value != value ? ((flags & F_UPPER) ? "NAN" : "nan") : ((flags & F_UPPER) ? "INF" : "inf");
    put_field(o, sign_of(negative, flags), NULL, 0, text, 3, 0, width, flags & ~F_ZERO);
}

/* The sign bit and, for a number, its whole mantissa and power of two */
static int double_parts(double value, u64* mantissa, int* exp2) {
    u64 bits;
    int exponent;
    memcpy(&bits, &value, sizeof(bits));
    exponent = (int)((bits >> 52) & 0x7ff);
    *mantissa = bits & ((((u64)1) << 52) - 1);
    if (exponent != 0) {
        *mantissa |= ((u64)1) << 52;
        *exp2 = exponent - 1075;
    } else {
        *exp2 = -1074;
    }
    return (int)(bits >> 63);
}

/* %f: all the whole part's digits and @precision of the fraction's */
static void put_fixed(fmt_out_t* o, decimal_t* d, int negative, int flags, size_t width,
                      size_t precision) {
    const char* at;
    size_t frac;
    size_t len;
    size_t pad;
    const char sign = sign_of(negative, flags);
    const int point = precision != 0 || (flags & F_HASH);
    decimal_round(d, d->whole + precision);
    at = d->digits + d->first;
    frac = d->count - d->whole;
    len = (sign != 0) + (d->whole != 0 ? d->whole : 1) + (size_t)point + precision;
    pad = width > len ? width - len : 0;
    if (!(flags & (F_LEFT | F_ZERO))) {
        put_many(o, ' ', pad);
    }
    if (sign != 0) {
        put(o, (u32)sign);
    }
    if ((flags & F_ZERO) && !(flags & F_LEFT)) {
        put_many(o, '0', pad);
    }
    if (d->whole == 0) {
        put(o, '0');
    } else {
        size_t i;
        for (i = 0; i < d->whole; i++) {
            put(o, (u32)at[i]);
        }
    }
    if (point) {
        size_t i;
        put(o, '.');
        for (i = 0; i < frac; i++) {
            put(o, (u32)at[d->whole + i]);
        }
        put_many(o, '0', precision - frac);
    }
    if (flags & F_LEFT) {
        put_many(o, ' ', pad);
    }
}

/* Where the first digit that is not 0 is, and the power of ten it stands for; 0 for 0 */
static size_t decimal_lead(const decimal_t* d, int* exp10) {
    const char* const at = d->digits + d->first;
    size_t z = 0;
    while (z < d->count && at[z] == '0') {
        z++;
    }
    if (z == d->count) {
        *exp10 = 0;
        return d->count;
    }
    *exp10 = (int)d->whole - 1 - (int)z;
    return z;
}

/* %e: one digit, @precision more, and the power of ten. @strip leaves out the fraction's
 * last zeros (%g). */
static void put_exponent(fmt_out_t* o, decimal_t* d, int negative, int flags, size_t width,
                         size_t precision, int strip) {
    char text[16];
    size_t text_len = 0;
    const char* at;
    int exp10;
    size_t lead = decimal_lead(d, &exp10);
    size_t have;
    size_t frac;
    size_t zeros_after;
    size_t len;
    size_t pad;
    size_t i;
    unsigned e;
    const char sign = sign_of(negative, flags);
    if (lead < d->count) {
        const size_t whole_before = d->whole;
        decimal_round(d, lead + precision + 1);
        if (d->whole != whole_before && lead == 0) {
            exp10++; /* 9.99 became 10.0: the digit in front is the first now */
        } else if (d->digits[d->first + lead] == '0') {
            /* The digits before the first rounded up into one (0.0999 to 0.100) */
            lead--;
            exp10++;
        }
    }
    at = d->digits + d->first + (lead < d->count ? lead : 0);
    have = lead < d->count ? d->count - lead : 0; /* digits there are, the first among them */
    if (have > precision + 1) {
        have = precision + 1;
    }
    frac = have > 0 ? have - 1 : 0;
    zeros_after = precision - frac;
    if (strip) {
        zeros_after = 0;
        while (frac > 0 && at[frac] == '0') {
            frac--;
        }
    }
    text[text_len++] = (flags & F_UPPER) ? 'E' : 'e';
    text[text_len++] = exp10 < 0 ? '-' : '+';
    e = (unsigned)(exp10 < 0 ? -exp10 : exp10);
    if (e >= 100) {
        text[text_len++] = (char)('0' + e / 100);
    }
    text[text_len++] = (char)('0' + e / 10 % 10);
    text[text_len++] = (char)('0' + e % 10);
    {
        const int point = frac + zeros_after != 0 || (flags & F_HASH);
        len = (sign != 0) + 1 + (size_t)point + frac + zeros_after + text_len;
        pad = width > len ? width - len : 0;
        if (!(flags & (F_LEFT | F_ZERO))) {
            put_many(o, ' ', pad);
        }
        if (sign != 0) {
            put(o, (u32)sign);
        }
        if ((flags & F_ZERO) && !(flags & F_LEFT)) {
            put_many(o, '0', pad);
        }
        put(o, have > 0 ? (u32)at[0] : '0');
        if (point) {
            put(o, '.');
        }
        for (i = 0; i < frac; i++) {
            put(o, (u32)at[1 + i]);
        }
        put_many(o, '0', zeros_after);
        for (i = 0; i < text_len; i++) {
            put(o, (u32)text[i]);
        }
        if (flags & F_LEFT) {
            put_many(o, ' ', pad);
        }
    }
}

/* %a: the number in hexadecimal, 1.h...p+e (0.h...p-1022 for the smallest) */
static void put_hex_float(fmt_out_t* o, double value, int negative, int flags, size_t width,
                          int precision) {
    char body[40];
    size_t n = 0;
    u64 mantissa;
    int exp2;
    u64 frac;
    unsigned lead;
    int exponent;
    int digits = 13;
    unsigned e;
    const char* const set = (flags & F_UPPER) ? "0123456789ABCDEF" : "0123456789abcdef";
    double_parts(value, &mantissa, &exp2);
    lead = (unsigned)(mantissa >> 52);
    frac = mantissa & ((((u64)1) << 52) - 1);
    exponent = mantissa == 0 ? 0 : exp2 + 52;
    if (precision >= 0 && precision < 13) {
        /* Rounded to @precision hexadecimal digits, a tie to the even */
        const unsigned drop = (unsigned)(13 - precision) * 4;
        const u64 half = ((u64)1) << (drop - 1);
        const u64 rest = frac & ((((u64)1) << drop) - 1);
        u64 kept = (((u64)lead << 52) | frac) >> drop;
        if (rest > half || (rest == half && (kept & 1))) {
            kept++;
        }
        kept <<= drop;
        lead = (unsigned)(kept >> 52);
        frac = kept & ((((u64)1) << 52) - 1);
        digits = precision;
    }
    if (precision < 0) {
        /* As many as the number has */
        while (digits > 0 && (frac & 0xf) == 0) {
            frac >>= 4;
            digits--;
        }
        frac <<= (13 - digits) * 4;
    }
    body[n++] = (char)('0' + lead);
    if (digits > 0 || precision > 0 || (flags & F_HASH)) {
        int k;
        body[n++] = '.';
        for (k = 0; k < digits; k++) {
            body[n++] = set[(frac >> (48 - 4 * k)) & 0xf];
        }
    }
    {
        char tail[8];
        size_t t = 0;
        size_t zeros_after = precision > 13 ? (size_t)precision - 13 : 0;
        char text[48];
        tail[t++] = (flags & F_UPPER) ? 'P' : 'p';
        tail[t++] = exponent < 0 ? '-' : '+';
        e = (unsigned)(exponent < 0 ? -exponent : exponent);
        if (e >= 1000) {
            tail[t++] = (char)('0' + e / 1000);
        }
        if (e >= 100) {
            tail[t++] = (char)('0' + e / 100 % 10);
        }
        if (e >= 10) {
            tail[t++] = (char)('0' + e / 10 % 10);
        }
        tail[t++] = (char)('0' + e % 10);
        if (zeros_after == 0) {
            memcpy(text, body, n);
            memcpy(text + n, tail, t);
            put_field(o, sign_of(negative, flags), (flags & F_UPPER) ? "0X" : "0x", 0, text,
                      n + t, 0, width, flags);
        } else {
            /* A precision past the number's 13 digits: zeros between them and the exponent */
            const char sign = sign_of(negative, flags);
            const size_t len = (sign != 0) + 2 + n + zeros_after + t;
            const size_t pad = width > len ? width - len : 0;
            size_t i;
            if (!(flags & (F_LEFT | F_ZERO))) {
                put_many(o, ' ', pad);
            }
            if (sign != 0) {
                put(o, (u32)sign);
            }
            put(o, '0');
            put(o, (flags & F_UPPER) ? 'X' : 'x');
            if ((flags & F_ZERO) && !(flags & F_LEFT)) {
                put_many(o, '0', pad);
            }
            for (i = 0; i < n; i++) {
                put(o, (u32)body[i]);
            }
            put_many(o, '0', zeros_after);
            for (i = 0; i < t; i++) {
                put(o, (u32)tail[i]);
            }
            if (flags & F_LEFT) {
                put_many(o, ' ', pad);
            }
        }
    }
}

static void put_double(fmt_out_t* o, double value, u32 conv, int flags, size_t width,
                       int precision) {
    decimal_t d;
    u64 mantissa;
    int exp2;
    const int negative = double_parts(value, &mantissa, &exp2);
    const u32 lower = conv | 0x20;
    if (value != value || (value != 0.0 && value == value * 0.5)) {
        put_special(o, value, negative, flags, width);
        return;
    }
    if (lower == 'a') {
        put_hex_float(o, value, negative, flags, width, precision);
        return;
    }
    if (precision < 0) {
        precision = 6;
    }
    if (lower == 'f') {
        /* Digits of the fraction past the 1100 there can be are zeros, which put_fixed adds */
        decimal_of(&d, mantissa, exp2, (size_t)precision + 1);
        put_fixed(o, &d, negative, flags, width, (size_t)precision);
        return;
    }
    /* %e and %g count digits from the first that is not 0, which for a small number is far
     * into the fraction: all of them, the precision's and one more to round by */
    {
        size_t wanted = (size_t)precision + 2 + 330;
        int exp10;
        if (wanted > DEC_FRAC_MAX) {
            wanted = DEC_FRAC_MAX;
        }
        decimal_of(&d, mantissa, exp2, wanted);
        if (lower == 'e') {
            put_exponent(o, &d, negative, flags, width, (size_t)precision, 0);
            return;
        }
        /* %g: @precision digits in all; by the power of ten the rounded number has, written
         * as %f or as %e */
        {
            decimal_t probe = d;
            const size_t p = precision == 0 ? 1 : (size_t)precision;
            size_t lead = decimal_lead(&probe, &exp10);
            if (lead < probe.count) {
                const size_t whole_before = probe.whole;
                decimal_round(&probe, lead + p);
                if (probe.whole != whole_before && lead == 0) {
                    exp10++;
                } else if (probe.digits[probe.first + lead] == '0') {
                    exp10++;
                }
            }
            if (exp10 >= -4 && exp10 < (int)p) {
                size_t frac = (size_t)((int)p - 1 - exp10);
                if (!(flags & F_HASH)) {
                    /* Without the fraction's last zeros: as many digits as are not */
                    decimal_round(&d, d.whole + frac);
                    while (frac > 0 && (d.whole + frac > d.count ||
                                        d.digits[d.first + d.whole + frac - 1] == '0')) {
                        frac--;
                    }
                }
                put_fixed(o, &d, negative, flags, width, frac);
            } else {
                put_exponent(o, &d, negative, flags, width, p - 1, !(flags & F_HASH));
            }
        }
    }
}

static int format_to(fmt_out_t* o, const fmt_in_t* in, va_ctx_list_t* list) {
    size_t i = 0;
    for (;;) {
        u32 c = in_at(in, i);
        int flags = 0;
        size_t width = 0;
        int precision = -1;
        int length = L_NONE;
        if (c == 0) {
            break;
        }
        if (c != '%') {
            put(o, c);
            i++;
            continue;
        }
        i++;
        for (;; i++) {
            c = in_at(in, i);
            if (c == '-') {
                flags |= F_LEFT;
            } else if (c == '+') {
                flags |= F_PLUS;
            } else if (c == ' ') {
                flags |= F_SPACE;
            } else if (c == '#') {
                flags |= F_HASH;
            } else if (c == '0') {
                flags |= F_ZERO;
            } else {
                break;
            }
        }
        if (c == '*') {
            const int w = va_arg_int(list);
            if (w < 0) {
                flags |= F_LEFT;
                width = (size_t)0 - (size_t)w;
            } else {
                width = (size_t)w;
            }
            c = in_at(in, ++i);
        } else {
            while (c >= '0' && c <= '9') {
                if (width < 0x0fffffff) {
                    width = width * 10 + (c - '0');
                }
                c = in_at(in, ++i);
            }
        }
        if (c == '.') {
            c = in_at(in, ++i);
            precision = 0;
            if (c == '*') {
                precision = va_arg_int(list);
                if (precision < 0) {
                    precision = -1;
                }
                c = in_at(in, ++i);
            } else {
                while (c >= '0' && c <= '9') {
                    if (precision < 0x0fffffff) {
                        precision = precision * 10 + (int)(c - '0');
                    }
                    c = in_at(in, ++i);
                }
            }
        }
        switch (c) {
        case 'h':
            length = L_H;
            c = in_at(in, ++i);
            if (c == 'h') {
                length = L_HH;
                c = in_at(in, ++i);
            }
            break;
        case 'l':
            length = L_L;
            c = in_at(in, ++i);
            if (c == 'l') {
                length = L_LL;
                c = in_at(in, ++i);
            }
            break;
        case 'j':
        case 'z':
        case 't':
        case 'q':
            length = L_BIG;
            c = in_at(in, ++i);
            break;
        case 'L':
            length = L_LD;
            c = in_at(in, ++i);
            break;
        default:
            break;
        }
        if (c == 0) {
            break;
        }
        i++;
        switch (c) {
        case 'd':
        case 'i': {
            const s64 raw = va_arg_s64(list);
            const s64 v = length == L_HH  ? (s64)(s8)raw
                          : length == L_H ? (s64)(s16)raw
                          : length == L_NONE ? (s64)(s32)raw
                                             : raw;
            put_integer(o, v < 0 ? (u64)0 - (u64)v : (u64)v, v < 0, 10, flags, width, precision);
            break;
        }
        case 'u':
        case 'o':
        case 'x':
        case 'X': {
            const u64 raw = va_arg_gp_u64(list);
            const u64 v = length == L_HH  ? (u64)(u8)raw
                          : length == L_H ? (u64)(u16)raw
                          : length == L_NONE ? (u64)(u32)raw
                                             : raw;
            put_integer(o, v, 0, c == 'u' ? 10 : c == 'o' ? 8 : 16,
                        (flags & ~(F_PLUS | F_SPACE)) | (c == 'X' ? F_UPPER : 0), width,
                        precision);
            break;
        }
        case 'p':
            /* 16 hexadecimal digits, as the engine before this one wrote a pointer */
            put_integer(o, va_arg_gp_u64(list), 0, 16, (flags & F_LEFT) | F_UPPER,
                        width, 16);
            break;
        case 'c': {
            const u32 ch = length == L_L ? (u32)va_arg_int(list) : (u32)(u8)va_arg_int(list);
            const size_t pad = width > 1 ? width - 1 : 0;
            if (!(flags & F_LEFT)) {
                put_many(o, ' ', pad);
            }
            put(o, ch);
            if (flags & F_LEFT) {
                put_many(o, ' ', pad);
            }
            break;
        }
        case 's': {
            const void* const p = va_arg_ptr(list);
            const char* const narrow = length == L_L ? NULL : p != NULL ? (const char*)p : "(null)";
            const s32* wide = length == L_L ? (const s32*)p : NULL;
            static const s32 wide_null[] = {'(', 'n', 'u', 'l', 'l', ')', 0};
            size_t n = 0;
            size_t k;
            size_t pad;
            if (length == L_L && wide == NULL) {
                wide = wide_null;
            }
            while ((precision < 0 || n < (size_t)precision) &&
                   (wide != NULL ? wide[n] != 0 : narrow[n] != 0)) {
                n++;
            }
            pad = width > n ? width - n : 0;
            if (!(flags & F_LEFT)) {
                put_many(o, ' ', pad);
            }
            for (k = 0; k < n; k++) {
                put(o, wide != NULL ? (u32)wide[k] : (u32)(unsigned char)narrow[k]);
            }
            if (flags & F_LEFT) {
                put_many(o, ' ', pad);
            }
            break;
        }
        case 'n': {
            void* const to = va_arg_ptr(list);
            if (to != NULL) {
                const u64 count = o->len;
                if (length == L_HH) {
                    const u8 v = (u8)count;
                    memcpy(to, &v, sizeof(v));
                } else if (length == L_H) {
                    const u16 v = (u16)count;
                    memcpy(to, &v, sizeof(v));
                } else if (length == L_NONE) {
                    const u32 v = (u32)count;
                    memcpy(to, &v, sizeof(v));
                } else {
                    memcpy(to, &count, sizeof(count));
                }
            }
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
            const double v = length == L_LD ? arg_long_double(list) : va_arg_double(list);
            put_double(o, v, c, flags | (c < 'a' ? F_UPPER : 0), width, precision);
            break;
        }
        case '%':
            put(o, '%');
            break;
        default:
            /* Not a conversion: as it is written */
            put(o, '%');
            put(o, c);
            break;
        }
    }
    /* The end, within the buffer */
    if (o->max != 0) {
        const size_t at = o->len < o->max ? o->len : o->max - 1;
        if (o->wide != NULL) {
            o->wide[at] = 0;
        } else if (o->narrow != NULL) {
            o->narrow[at] = 0;
        }
    }
    return (int)o->len;
}

int libc_vsnprintf_list(char* s, size_t n, const char* format, const va_ctx_list_t* list) {
    va_ctx_list_t copy = *list;
    fmt_out_t o;
    fmt_in_t in;
    o.narrow = s;
    o.wide = NULL;
    o.max = s != NULL ? n : 0;
    o.len = 0;
    in.narrow = format;
    in.wide = NULL;
    return format_to(&o, &in, &copy);
}

int libc_snprintf_ctx(char* s, size_t n, va_ctx_t* ctx) {
    fmt_out_t o;
    fmt_in_t in;
    o.narrow = s;
    o.wide = NULL;
    o.max = s != NULL ? n : 0;
    o.len = 0;
    in.narrow = (const char*)va_arg_ptr(&ctx->list);
    in.wide = NULL;
    return format_to(&o, &in, &ctx->list);
}

int libc_vswprintf_list(s32* s, size_t n, const s32* format, const va_ctx_list_t* list) {
    va_ctx_list_t copy = *list;
    fmt_out_t o;
    fmt_in_t in;
    o.narrow = NULL;
    o.wide = s;
    o.max = s != NULL ? n : 0;
    o.len = 0;
    in.narrow = NULL;
    in.wide = format;
    return format_to(&o, &in, &copy);
}
