/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/libraries/libc_internal/libc_internal_scan.h"

/* The "C" locale's white space */
static int scan_space(int c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

static int scan_digit(int c, int base) {
    int d;
    if (c >= '0' && c <= '9') {
        d = c - '0';
    } else if (c >= 'a' && c <= 'z') {
        d = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'Z') {
        d = c - 'A' + 10;
    } else {
        return -1;
    }
    return d < base ? d : -1;
}

static int scan_lower(int c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

/* The lengths of a conversion */
enum { LEN_NONE, LEN_HH, LEN_H, LEN_L, LEN_LL, LEN_BIG };

static void store_int(void* to, u64 value, int length) {
    switch (length) {
    case LEN_HH: {
        u8 v = (u8)value;
        memcpy(to, &v, sizeof(v));
        break;
    }
    case LEN_H: {
        u16 v = (u16)value;
        memcpy(to, &v, sizeof(v));
        break;
    }
    case LEN_NONE: {
        u32 v = (u32)value;
        memcpy(to, &v, sizeof(v));
        break;
    }
    default:
        memcpy(to, &value, sizeof(value));
        break;
    }
}

void libc_double_to_x87(double value, u8 out[16]) {
    u64 mantissa = 0;
    u16 exponent = 0;
    int sign = 0;
    u64 bits;
    memcpy(&bits, &value, sizeof(bits));
    sign = (int)(bits >> 63);
    if (value != value) {
        mantissa = ((u64)3) << 62;
        exponent = 0x7fff;
    } else if (value != 0.0 && value == value * 0.5) {
        mantissa = ((u64)1) << 63;
        exponent = 0x7fff;
    } else if (value != 0.0) {
        int e;
        double m = frexp(value < 0.0 ? -value : value, &e); /* 0.5 <= m < 1 */
        /* 53 bits of it at most, so exact in 64 */
        mantissa = (u64)ldexp(m, 53) << 11;
        exponent = (u16)(e - 1 + 16383);
    }
    memset(out, 0, 16);
    memcpy(out, &mantissa, 8);
    exponent = (u16)(exponent | (sign ? 0x8000 : 0));
    out[8] = (u8)(exponent & 0xff);
    out[9] = (u8)(exponent >> 8);
}

/* What is read: a string, or a file by the character. PEEK looks @k characters ahead of
 * where the reading is (-1 at the end; never asked past an end already seen) and SKIP moves
 * on. A file's characters looked at and not taken are put back when the reading ends: 5 at
 * most (a number with a fraction that turns out not to go on, "infinit" and a character
 * that is not its y), within the 6 a file takes back. */
#define SCAN_WINDOW 192

typedef struct scan_src {
    const char* s;  /* a string: where the reading is */
    const s32* ws;   /* or a wide string */
    OrbisFILE* file; /* or a file */
    int secure;      /* the bounds-checked forms: a size follows each string's pointer */
    unsigned char win[SCAN_WINDOW];
    size_t have;     /* characters of the file in the window */
    int ended;       /* the file's end was read */
    u64 taken;       /* characters taken so far, for %n */
} scan_src_t;

static int src_peek(scan_src_t* src, size_t k) {
    if (src->ws != NULL) {
        const s32 c = src->ws[k];
        return c == 0 ? -1 : (int)(c < 0 ? 0x7fffffff : c);
    }
    if (src->file == NULL) {
        const unsigned char c = (unsigned char)src->s[k];
        return c == 0 ? -1 : (int)c;
    }
    while (src->have <= k) {
        int c;
        if (src->ended || src->have >= SCAN_WINDOW) {
            return -1;
        }
        c = internal_fgetc(src->file);
        if (c < 0) {
            src->ended = 1;
            return -1;
        }
        src->win[src->have++] = (unsigned char)c;
    }
    return src->win[k];
}

static void src_skip(scan_src_t* src, size_t n) {
    src->taken += n;
    if (src->ws != NULL) {
        src->ws += n;
        return;
    }
    if (src->file == NULL) {
        src->s += n;
        return;
    }
    if (n >= src->have) {
        src->have = 0;
    } else {
        memmove(src->win, src->win + n, src->have - n);
        src->have -= n;
    }
}

/* The file's characters looked at and not taken go back to it, the last first */
static void src_end(scan_src_t* src) {
    if (src->file != NULL) {
        while (src->have > 0) {
            internal_ungetc(src->win[--src->have], src->file);
        }
    }
}

#define PEEK(k) src_peek(src, (k))

/* How many characters ahead, @width at most, are the start of a number with a fraction as
 * strtod reads one; 0 when there is none */
static size_t float_span(scan_src_t* src, size_t width) {
    size_t i = 0;
    size_t digits = 0;
    int hex = 0;
    static const char inf[] = "infinity";
    static const char nan[] = "nan";
    if (i < width && (PEEK(i) == '+' || PEEK(i) == '-')) {
        i++;
    }
    {
        size_t k = 0;
        while (k < 8 && i + k < width && scan_lower(PEEK(i + k)) == inf[k]) {
            k++;
        }
        if (k == 8) {
            return i + 8;
        }
        if (k >= 3) {
            return i + 3;
        }
        k = 0;
        while (k < 3 && i + k < width && scan_lower(PEEK(i + k)) == nan[k]) {
            k++;
        }
        if (k == 3) {
            return i + 3;
        }
    }
    if (i + 1 < width && PEEK(i) == '0' && (PEEK(i + 1) == 'x' || PEEK(i + 1) == 'X') &&
        i + 2 < width &&
        (scan_digit(PEEK(i + 2), 16) >= 0 ||
         (PEEK(i + 2) == '.' && i + 3 < width && scan_digit(PEEK(i + 3), 16) >= 0))) {
        hex = 1;
        i += 2;
    }
    while (i < width && scan_digit(PEEK(i), hex ? 16 : 10) >= 0) {
        i++;
        digits++;
    }
    if (i < width && PEEK(i) == '.') {
        size_t j = i + 1;
        size_t more = 0;
        while (j < width && scan_digit(PEEK(j), hex ? 16 : 10) >= 0) {
            j++;
            more++;
        }
        if (digits + more != 0) {
            i = j;
            digits += more;
        }
    }
    if (digits == 0) {
        return 0;
    }
    if (i < width && scan_lower(PEEK(i)) == (hex ? 'p' : 'e')) {
        size_t j = i + 1;
        if (j < width && (PEEK(j) == '+' || PEEK(j) == '-')) {
            j++;
        }
        if (j < width && PEEK(j) >= '0' && PEEK(j) <= '9') {
            while (j < width && PEEK(j) >= '0' && PEEK(j) <= '9') {
                j++;
            }
            i = j;
        }
    }
    return i;
}

/* The longest number with a fraction read: more of it is taken as read and left out, which
 * moves only digits no double holds */
#define SCAN_FLOAT_MAX 127

static int scan_from(scan_src_t* src, const char* format, va_ctx_list_t* list) {
    const unsigned char* f = (const unsigned char*)format;
    int stored = 0;
    int converted = 0; /* conversions done, the unstored too: an end of @s after one is not -1 */

    for (; *f != 0; f++) {
        int suppress = 0;
        int length = LEN_NONE;
        int long_double = 0;
        size_t width = 0;
        int have_width = 0;
        int conv;

        if (scan_space(*f)) {
            while (scan_space(PEEK(0))) {
                src_skip(src, 1);
            }
            continue;
        }
        if (*f != '%') {
            if (PEEK(0) < 0) {
                goto input_end;
            }
            if (PEEK(0) != (int)*f) {
                return stored;
            }
            src_skip(src, 1);
            continue;
        }
        f++;
        if (*f == '%') {
            while (scan_space(PEEK(0))) {
                src_skip(src, 1);
            }
            if (PEEK(0) < 0) {
                goto input_end;
            }
            if (PEEK(0) != '%') {
                return stored;
            }
            src_skip(src, 1);
            continue;
        }
        if (*f == '*') {
            suppress = 1;
            f++;
        }
        while (*f >= '0' && *f <= '9') {
            if (width < 0x0fffffff) {
                width = width * 10 + (size_t)(*f - '0');
            }
            have_width = 1;
            f++;
        }
        switch (*f) {
        case 'h':
            f++;
            length = LEN_H;
            if (*f == 'h') {
                f++;
                length = LEN_HH;
            }
            break;
        case 'l':
            f++;
            length = LEN_L;
            if (*f == 'l') {
                f++;
                length = LEN_LL;
            }
            break;
        case 'j':
        case 'z':
        case 't':
        case 'q':
            f++;
            length = LEN_BIG;
            break;
        case 'L':
            f++;
            length = LEN_BIG;
            long_double = 1;
            break;
        default:
            break;
        }
        conv = *f;
        if (conv == 0) {
            return stored;
        }

        if (conv == 'n') {
            if (!suppress) {
                store_int(va_arg_ptr(list), src->taken, length);
            }
            continue;
        }
        if (conv != 'c' && conv != '[') {
            while (scan_space(PEEK(0))) {
                src_skip(src, 1);
            }
        }
        if (PEEK(0) < 0) {
            goto input_end;
        }

        switch (conv) {
        case 'd':
        case 'i':
        case 'u':
        case 'o':
        case 'x':
        case 'X':
        case 'p': {
            size_t left = have_width && width != 0 ? width : (size_t)-1;
            size_t p = 0; /* characters ahead that are the number's */
            int negative = 0;
            int base = conv == 'o' ? 8 : conv == 'd' || conv == 'u' ? 10 : 16;
            u64 value = 0;
            size_t digits = 0;
            if (left != 0 && (PEEK(p) == '+' || PEEK(p) == '-')) {
                negative = PEEK(p) == '-';
                p++;
                left--;
            }
            if (conv == 'i') {
                base = 10;
                if (left != 0 && PEEK(p) == '0') {
                    base = 8;
                    if (left > 1 && (PEEK(p + 1) == 'x' || PEEK(p + 1) == 'X')) {
                        base = 16;
                    }
                }
            }
            if (base == 16 && left > 1 && PEEK(p) == '0' &&
                (PEEK(p + 1) == 'x' || PEEK(p + 1) == 'X')) {
                /* "0x" with no digit after it is the 0 alone */
                if (left > 2 && scan_digit(PEEK(p + 2), 16) >= 0) {
                    p += 2;
                    left -= 2;
                }
            }
            /* The sign and the "0x" are taken only with a digit after them */
            if (scan_digit(PEEK(p), base) < 0 || left == 0) {
                return stored;
            }
            src_skip(src, p);
            while (left != 0) {
                const int d = scan_digit(PEEK(0), base);
                if (d < 0) {
                    break;
                }
                value = value * (u64)base + (u64)d;
                src_skip(src, 1);
                left--;
                digits++;
            }
            if (digits == 0) {
                return stored;
            }
            converted++;
            if (!suppress) {
                if (negative) {
                    value = (u64)0 - value;
                }
                store_int(va_arg_ptr(list), value, conv == 'p' ? LEN_BIG : length);
                stored++;
            }
            break;
        }
        case 'a':
        case 'A':
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G': {
            char text[SCAN_FLOAT_MAX + 1];
            const size_t span = float_span(src, have_width && width != 0 ? width : (size_t)-1);
            const size_t kept = span < SCAN_FLOAT_MAX ? span : SCAN_FLOAT_MAX;
            double value;
            if (span == 0) {
                return stored;
            }
            {
                size_t k;
                for (k = 0; k < kept; k++) {
                    text[k] = (char)PEEK(k);
                }
            }
            text[kept] = 0;
            value = strtod(text, NULL);
            src_skip(src, span);
            converted++;
            if (!suppress) {
                void* const to = va_arg_ptr(list);
                if (long_double) {
                    u8 wide[16];
                    libc_double_to_x87(value, wide);
                    memcpy(to, wide, sizeof(wide));
                } else if (length == LEN_L || length == LEN_LL) {
                    memcpy(to, &value, sizeof(value));
                } else {
                    const float single = (float)value;
                    memcpy(to, &single, sizeof(single));
                }
                stored++;
            }
            break;
        }
        case 'c':
        case 's':
        case '[': {
            size_t left = have_width && width != 0 ? width : conv == 'c' ? 1 : (size_t)-1;
            const int wide = length == LEN_L;
            u8 in_set[256];
            u8* to = NULL;
            size_t count = 0;
            size_t room = (size_t)-1; /* characters @to holds, when the caller says */
            int negate = 0;
            if (conv == '[') {
                int first = 1;
                f++;
                if (*f == '^') {
                    negate = 1;
                    f++;
                }
                memset(in_set, 0, sizeof(in_set));
                for (; *f != 0 && (first || *f != ']'); f++) {
                    first = 0;
                    if (f[1] == '-' && f[2] != 0 && f[2] != ']' && f[2] >= f[0]) {
                        unsigned c;
                        for (c = f[0]; c <= f[2]; c++) {
                            in_set[c] = 1;
                        }
                        f += 2;
                    } else {
                        in_set[*f] = 1;
                    }
                }
                if (*f == 0) {
                    return stored;
                }
                if (negate) {
                    int c;
                    for (c = 0; c < 256; c++) {
                        in_set[c] = (u8)!in_set[c];
                    }
                }
                in_set[0] = 0;
            }
            if (!suppress) {
                to = (u8*)va_arg_ptr(list);
                if (src->secure) {
                    room = (size_t)va_arg_gp_u64(list);
                }
            }
            while (left != 0 && PEEK(0) >= 0) {
                /* A wide string's character above 255 is in no set but a negated one, and
                 * is a '?' in a narrow string */
                const u32 c = (u32)PEEK(0);
                if (conv == 's' ? scan_space((int)c)
                                : conv == '[' ? !(c < 256 ? in_set[c] : negate) : 0) {
                    break;
                }
                if (to != NULL && count + (conv != 'c') >= room) {
                    /* It does not fit in what the caller said @to holds: nothing is stored */
                    if (room != 0) {
                        if (wide) {
                            const u32 w = 0;
                            memcpy(to, &w, sizeof(w));
                        } else {
                            to[0] = 0;
                        }
                    }
                    return stored;
                }
                if (to != NULL) {
                    if (wide) {
                        memcpy(to + count * 4, &c, sizeof(c));
                    } else {
                        to[count] = (u8)(c > 255 ? '?' : c);
                    }
                }
                count++;
                src_skip(src, 1);
                left--;
            }
            if (count == 0) {
                return stored;
            }
            if (conv == 'c' && left != 0) {
                /* Fewer characters than asked for: @s ended in it */
                if (converted == 0) {
                    return -1;
                }
                return stored;
            }
            if (to != NULL && conv != 'c') {
                if (wide) {
                    const u32 w = 0;
                    memcpy(to + count * 4, &w, sizeof(w));
                } else {
                    to[count] = 0;
                }
            }
            converted++;
            if (!suppress) {
                stored++;
            }
            break;
        }
        default:
            return stored;
        }
    }
    return stored;

input_end:
    return converted == 0 ? -1 : stored;
}


int libc_vsscanf_list(const char* s, const char* format, va_ctx_list_t* list) {
    scan_src_t src;
    src.s = s;
    src.ws = NULL;
    src.secure = 0;
    src.file = NULL;
    src.have = 0;
    src.ended = 0;
    src.taken = 0;
    return scan_from(&src, format, list);
}

int libc_vfscanf_list(OrbisFILE* file, const char* format, va_ctx_list_t* list) {
    scan_src_t src;
    int result;
    src.s = NULL;
    src.ws = NULL;
    src.secure = 0;
    src.file = file;
    src.have = 0;
    src.ended = 0;
    src.taken = 0;
    result = scan_from(&src, format, list);
    src_end(&src);
    return result;
}

/* A wide format as a narrow one for the engine: its characters above 255 become one that
 * no input matches. 0 when it is longer than the engine takes. */
#define SCAN_WIDE_FORMAT_MAX 512

static int narrow_format(const s32* format, char* out) {
    size_t i;
    for (i = 0; format[i] != 0; i++) {
        if (i + 1 >= SCAN_WIDE_FORMAT_MAX) {
            return 0;
        }
        out[i] = (char)(format[i] > 0 && format[i] < 256 ? format[i] : 0x1a);
    }
    out[i] = 0;
    return 1;
}

int libc_vswscanf_list(const s32* s, const s32* format, va_ctx_list_t* list) {
    char narrow[SCAN_WIDE_FORMAT_MAX];
    scan_src_t src;
    if (!narrow_format(format, narrow)) {
        return -1;
    }
    src.s = NULL;
    src.ws = s;
    src.secure = 0;
    src.file = NULL;
    src.have = 0;
    src.ended = 0;
    src.taken = 0;
    return scan_from(&src, narrow, list);
}

int libc_vsscanf_s_list(const char* s, const char* format, va_ctx_list_t* list) {
    scan_src_t src;
    src.s = s;
    src.ws = NULL;
    src.secure = 1;
    src.file = NULL;
    src.have = 0;
    src.ended = 0;
    src.taken = 0;
    return scan_from(&src, format, list);
}

s32 PS4_SYSV_ABI internal_swscanf(VA_ARGS) {
    const s32* s;
    const s32* format;
    VA_CTX(ctx);
    s = (const s32*)va_arg_ptr(&ctx.list);
    format = (const s32*)va_arg_ptr(&ctx.list);
    return libc_vswscanf_list(s, format, &ctx.list);
}

s32 PS4_SYSV_ABI internal_vswscanf(const s32* s, const s32* format, const va_ctx_list_t* list) {
    va_ctx_list_t copy = *list;
    return libc_vswscanf_list(s, format, &copy);
}

s32 PS4_SYSV_ABI internal_sscanf_s(VA_ARGS) {
    const char* s;
    const char* format;
    VA_CTX(ctx);
    s = (const char*)va_arg_ptr(&ctx.list);
    format = (const char*)va_arg_ptr(&ctx.list);
    return libc_vsscanf_s_list(s, format, &ctx.list);
}

s32 PS4_SYSV_ABI internal_vsscanf_s(const char* s, const char* format,
                                    const va_ctx_list_t* list) {
    va_ctx_list_t copy = *list;
    return libc_vsscanf_s_list(s, format, &copy);
}

s32 PS4_SYSV_ABI internal_fscanf(VA_ARGS) {
    OrbisFILE* file;
    const char* format;
    VA_CTX(ctx);
    file = (OrbisFILE*)va_arg_ptr(&ctx.list);
    format = (const char*)va_arg_ptr(&ctx.list);
    return libc_vfscanf_list(file, format, &ctx.list);
}

s32 PS4_SYSV_ABI internal_vfscanf(OrbisFILE* file, const char* format,
                                  const va_ctx_list_t* list) {
    va_ctx_list_t copy = *list;
    return libc_vfscanf_list(file, format, &copy);
}

s32 PS4_SYSV_ABI internal_sscanf(VA_ARGS) {
    const char* s;
    const char* format;
    VA_CTX(ctx);
    s = (const char*)va_arg_ptr(&ctx.list);
    format = (const char*)va_arg_ptr(&ctx.list);
    return libc_vsscanf_list(s, format, &ctx.list);
}

s32 PS4_SYSV_ABI internal_vsscanf(const char* s, const char* format,
                                  const va_ctx_list_t* list) {
    va_ctx_list_t copy = *list;
    return libc_vsscanf_list(s, format, &copy);
}

s32 PS4_SYSV_ABI internal_scanf(VA_ARGS) {
    (void)rdi;
    (void)rsi;
    (void)rdx;
    (void)rcx;
    (void)r8;
    (void)r9;
    (void)overflow_arg_area;
    (void)xmm0;
    (void)xmm1;
    (void)xmm2;
    (void)xmm3;
    (void)xmm4;
    (void)xmm5;
    (void)xmm6;
    (void)xmm7;
    return -1;
}

s32 PS4_SYSV_ABI internal_vscanf(const char* format, const va_ctx_list_t* list) {
    (void)format;
    (void)list;
    return -1;
}

s32 PS4_SYSV_ABI internal_getchar(void) {
    return -1;
}

s32 PS4_SYSV_ABI internal_fputc(s32 c, OrbisFILE* file) {
    if (file != libc_internal_std_stream(1) && file != libc_internal_std_stream(2)) {
        return -1;
    }
    return (s32)(u8)c;
}

s32 PS4_SYSV_ABI internal_putchar(s32 c) {
    return (s32)(u8)c;
}
