/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's own libSceLibcInternal's formatted output against the host's printf: numbers
 * with a fraction of every size (any bits, short decimals, ties, the largest and the
 * smallest) through 48 formats, integers through 38, then strings, characters, widths and
 * precisions given as arguments, %n, a short buffer, wide strings, a long double as the
 * caller hands one, and the wide form. The arguments are handed as the caller's va_list
 * hands them once its registers are read. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core/libraries/libc_internal/libc_internal_printf.h"
static int failures; static long checks;
static u64 rng = 88172645463325252ull;
static u64 next(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
static int ours(char* s, size_t n, const char* f, const u64* args, int count) {
    u64 stack[8]; va_ctx_list_t l; memcpy(stack, args, sizeof(u64) * count);
    memset(&l, 0, sizeof(l)); l.gp_offset = 48; l.fp_offset = 304; l.overflow_arg_area = stack;
    return libc_vsnprintf_list(s, n, f, &l);
}
static void cmp(const char* f, const char* a, int an, const char* b, int bn) {
    checks++;
    /* The host's "%#g" drops the zeros of a number whose rounding gained a digit ("1.e+06"
     * for 999999.5, where the standard has "1.00000e+06"): not compared */
    if (strstr(f, "#") != NULL && strstr(b, ".e") != NULL) return;
    if (an != bn || strcmp(a, b) != 0) { if (failures++ < 25) printf("%s:\n ours   [%s] %d\n theirs [%s] %d\n", f, a, an, b, bn); }
}
static void one_double(const char* f, double v) {
    char a[2600], b[2600]; u64 arg; int an, bn;
    memcpy(&arg, &v, 8); an = ours(a, sizeof(a), f, &arg, 1); bn = snprintf(b, sizeof(b), f, v);
    cmp(f, a, an, b, bn);
}
int main(void) {
    static const char* const ff[] = {"%f","%.0f","%.1f","%.3f","%.10f","%.17f","%.40f","%10.2f","%-12.3f|","%+f","% f","%#.0f","%012.4f","%e","%.0e","%.1e","%.15e","%.16e","%.30e","%E","%#.0e","%+015.5e","%g","%.0g","%.1g","%.3g","%.10g","%.17g","%.30g","%G","%#g","%#.3g","%-15g|","%015g","%a","%.0a","%.1a","%.5a","%.13a","%.20a","%A","%#a","%20a","%-25.3a|","%.400f","%.350e","%.1100g","%.2000f"};
    static const double special[] = {0.0,-0.0,1.0,-1.0,0.5,1.5,2.5,0.125,9.5,9.95,9.995,99.5,999.5,0.1,0.01,1e-5,1e-4,9.9999e-5,123456.0,1234567.0,999999.5,1e21,1e22,1e23,1e100,1e300,1.7976931348623157e308,4.9e-324,2.2250738585072014e-308,2.225073858507201e-308,5e-324,1e-310,0.3,2.0/3.0,1e15,1e16,1e17,123456789.125,0.000123456,100.0,1e6,1e-7,0.999999,0.9999995,9.999995,HUGE_VAL,-HUGE_VAL};
    size_t i, k; int t;
    for (k = 0; k < sizeof(ff)/sizeof(ff[0]); k++) {
        for (i = 0; i < sizeof(special)/sizeof(special[0]); i++) one_double(ff[k], special[i]);
        for (t = 0; t < 3000; t++) {
            double v; u64 bits = next();
            switch (t % 5) {
            case 0: memcpy(&v, &bits, 8); break;                       /* any bits */
            case 1: v = (double)(s64)(bits % 2000001) / 1000.0 - 1000.0; break; /* short decimals */
            case 2: v = ldexp((double)(bits >> 11), (int)(next() % 200) - 150); break;
            case 3: v = (double)(bits % 100000) / 8.0; break;          /* ties */
            default: v = pow(10.0, (double)(next() % 60) - 30.0) * ((double)(bits % 1000) + 0.5); break;
            }
            if (v != v) continue;                                       /* a NaN's sign is the host's business */
            one_double(ff[k], v);
        }
    }
    {
        char a[256], b[256]; u64 args[4]; int an, bn;
        static const char* const fi[] = {"%d","%5d|","%-5d|","%05d","%+d","% d","%.3d","%8.3d|","%-8.3d|","%.0d","%x","%#x","%#X","%08x","%#010x","%o","%#o","%#.0o","%u","%.5u","%#.5x","%+.3d","%hhd","%hd","%hhu","%hu"};
        static const char* const fl[] = {"%ld","%lld","%lu","%lx","%#lo","%zd","%zu","%jd","%td","%20ld|","%-20lx|","%020lu"};
        for (k = 0; k < sizeof(fi)/sizeof(fi[0]); k++) for (t = 0; t < 4000; t++) {
            int v = t < 8 ? (int)(t == 0 ? 0 : t == 1 ? 1 : t == 2 ? -1 : t == 3 ? 2147483647 : t == 4 ? -2147483647 - 1 : t == 5 ? 255 : t == 6 ? 65535 : -32768) : (int)(next() >> (next() % 60));
            args[0] = (u64)(s64)v; an = ours(a, sizeof(a), fi[k], args, 1);
            bn = strstr(fi[k], "hh") ? snprintf(b, sizeof(b), fi[k], v) : snprintf(b, sizeof(b), fi[k], v);
            cmp(fi[k], a, an, b, bn);
        }
        for (k = 0; k < sizeof(fl)/sizeof(fl[0]); k++) for (t = 0; t < 4000; t++) {
            long v = t == 0 ? 0 : t == 1 ? (long)0x8000000000000000ull : (long)(next() >> (next() % 64));
            args[0] = (u64)v; an = ours(a, sizeof(a), fl[k], args, 1); bn = snprintf(b, sizeof(b), fl[k], v);
            cmp(fl[k], a, an, b, bn);
        }
        /* strings, characters, stars, %n, a short buffer */
        args[0] = (u64)(size_t)"hello"; args[1] = 'x'; args[2] = 42;
        an = ours(a, sizeof(a), "[%s][%c][%d][%%]", args, 3); bn = snprintf(b, sizeof(b), "[%s][%c][%d][%%]", "hello", 'x', 42); cmp("mix", a, an, b, bn);
        an = ours(a, sizeof(a), "[%10s][%-10s][%.2s][%10.3s]", (u64[]){args[0],args[0],args[0],args[0]}, 4); bn = snprintf(b, sizeof(b), "[%10s][%-10s][%.2s][%10.3s]", "hello","hello","hello","hello"); cmp("str", a, an, b, bn);
        an = ours(a, sizeof(a), "[%*d][%-*d][%.*f]", (u64[]){6, 42, (u64)-6, 42, 2, 0x400921fb54442d18ull}, 6); bn = snprintf(b, sizeof(b), "[%*d][%-*d][%.*f]", 6, 42, -6, 42, 2, 3.141592653589793); cmp("star", a, an, b, bn);
        an = ours(a, 6, "%d-%s", (u64[]){12345, args[0]}, 2); bn = snprintf(b, 6, "%d-%s", 12345, "hello"); cmp("short", a, an, b, bn);
        an = ours(NULL, 0, "%d-%s", (u64[]){12345, args[0]}, 2); cmp("null", "", an, "", 11);
        an = ours(a, sizeof(a), "%s|%5c|%-5c|", (u64[]){0, 'a', 'b'}, 3); cmp("nullstr", a, an, "(null)|    a|b    |", 19);
        { s32 n1 = -1; s64 n2 = -1; an = ours(a, sizeof(a), "abc%ndef%ln", (u64[]){(u64)(size_t)&n1, (u64)(size_t)&n2}, 2); cmp("n", a, an + n1 * 100 + (int)n2 * 10000, "abcdef", 6 + 300 + 60000); }
        an = ours(a, sizeof(a), "%p", (u64[]){0x1234abcdull}, 1); cmp("p", a, an, "000000001234ABCD", 16);
        { static const s32 w[] = {'w','i',0xe9,0x3042,0}; an = ours(a, sizeof(a), "[%ls][%.2ls][%lc]", (u64[]){(u64)(size_t)w,(u64)(size_t)w,0x41}, 3); cmp("wide", a, an, "[wi\xe9?][wi][A]", 13); }
        /* a long double: 16 bytes on the stack, aligned to 16; 1.5 and -2^70 */
        { struct { u64 pad[2]; u8 ld[16]; u64 after; } __attribute__((aligned(16))) st; va_ctx_list_t l; static const u8 one_half[10] = {0,0,0,0,0,0,0,0xc0,0xff,0x3f};
          memset(&st, 0, sizeof(st)); memcpy(st.ld, one_half, 10); st.after = 7; st.pad[0] = 5;
          memset(&l, 0, sizeof(l)); l.gp_offset = 48; l.fp_offset = 304; l.overflow_arg_area = &st.pad[0];
          an = libc_vsnprintf_list(a, sizeof(a), "%d %Lf %d", &l); cmp("ld", a, an, "5 1.500000 7", 12); }
        { s32 wout[32]; static const s32 wf[] = {'<','%','d','|','%','s','|','%','l','s','|','%','.','2','f','>',0}; static const s32 ws[] = {0x3042,'z',0}; va_ctx_list_t l; u64 st[4]; int j; static const s32 want[] = {'<','-','7','|','a','b','|',0x3042,'z','|','2','.','5','0','>',0};
          st[0] = (u64)(s64)-7; st[1] = (u64)(size_t)"ab"; st[2] = (u64)(size_t)ws; { double x = 2.5; memcpy(&st[3], &x, 8); }
          memset(&l, 0, sizeof(l)); l.gp_offset = 48; l.fp_offset = 304; l.overflow_arg_area = st;
          an = libc_vswprintf_list(wout, 32, wf, &l); checks++;
          for (j = 0; j < 16; j++) if (wout[j] != want[j]) { failures++; printf("swprintf differs at %d\n", j); break; }
          if (an != 15) { failures++; printf("swprintf length %d\n", an); } }
    }
    if (failures) { printf("libc_internal_printf_test: %d failure(s) of %ld\n", failures, checks); return 1; }
    printf("libc_internal_printf_test: ok (%ld checks)\n", checks);
    return 0;
}
