/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <string.h>

#include "core/libraries/libc_internal/libc_internal_math.h"

double PS4_SYSV_ABI internal_sin(double x) {
    return sin(x);
}

float PS4_SYSV_ABI internal_sinf(float x) {
    return sinf(x);
}

double PS4_SYSV_ABI internal_cos(double x) {
    return cos(x);
}

float PS4_SYSV_ABI internal_cosf(float x) {
    return cosf(x);
}

void PS4_SYSV_ABI internal_sincos(double x, double* sinp, double* cosp) {
    *sinp = sin(x);
    *cosp = cos(x);
}

void PS4_SYSV_ABI internal_sincosf(float x, float* sinp, float* cosp) {
    *sinp = sinf(x);
    *cosp = cosf(x);
}

double PS4_SYSV_ABI internal_tan(double x) {
    return tan(x);
}

float PS4_SYSV_ABI internal_tanf(float x) {
    return tanf(x);
}

double PS4_SYSV_ABI internal_asin(double x) {
    return asin(x);
}

float PS4_SYSV_ABI internal_asinf(float x) {
    return asinf(x);
}

double PS4_SYSV_ABI internal_acos(double x) {
    return acos(x);
}

float PS4_SYSV_ABI internal_acosf(float x) {
    return acosf(x);
}

double PS4_SYSV_ABI internal_atan(double x) {
    return atan(x);
}

float PS4_SYSV_ABI internal_atanf(float x) {
    return atanf(x);
}

double PS4_SYSV_ABI internal_atan2(double y, double x) {
    return atan2(y, x);
}

float PS4_SYSV_ABI internal_atan2f(float y, float x) {
    return atan2f(y, x);
}

double PS4_SYSV_ABI internal_exp(double x) {
    return exp(x);
}

float PS4_SYSV_ABI internal_expf(float x) {
    return expf(x);
}

double PS4_SYSV_ABI internal_exp2(double x) {
    return exp2(x);
}

float PS4_SYSV_ABI internal_exp2f(float x) {
    return exp2f(x);
}

double PS4_SYSV_ABI internal_pow(double x, double y) {
    return pow(x, y);
}

float PS4_SYSV_ABI internal_powf(float x, float y) {
    return powf(x, y);
}

double PS4_SYSV_ABI internal_log(double x) {
    return log(x);
}

float PS4_SYSV_ABI internal_logf(float x) {
    return logf(x);
}

double PS4_SYSV_ABI internal_log10(double x) {
    return log10(x);
}

float PS4_SYSV_ABI internal_log10f(float x) {
    return log10f(x);
}

#define DOUBLE_EXPONENT 0x7ff0000000000000ull
#define DOUBLE_FRACTION 0x000fffffffffffffull

static u64 double_bits(double x) {
    u64 bits;
    memcpy(&bits, &x, sizeof(bits));
    return bits;
}

s32 PS4_SYSV_ABI internal___isnan(double x) {
    const u64 bits = double_bits(x);
    return (bits & DOUBLE_EXPONENT) == DOUBLE_EXPONENT && (bits & DOUBLE_FRACTION) != 0;
}

s32 PS4_SYSV_ABI internal___isinf(double x) {
    const u64 bits = double_bits(x);
    return (bits & DOUBLE_EXPONENT) == DOUBLE_EXPONENT && (bits & DOUBLE_FRACTION) == 0;
}

s32 PS4_SYSV_ABI internal___isfinite(double x) {
    return (double_bits(x) & DOUBLE_EXPONENT) != DOUBLE_EXPONENT;
}

double PS4_SYSV_ABI internal_sqrt(double x) {
    return sqrt(x);
}

float PS4_SYSV_ABI internal_sqrtf(float x) {
    return sqrtf(x);
}

double PS4_SYSV_ABI internal_floor(double x) {
    return floor(x);
}

float PS4_SYSV_ABI internal_floorf(float x) {
    return floorf(x);
}

double PS4_SYSV_ABI internal_ceil(double x) {
    return ceil(x);
}

float PS4_SYSV_ABI internal_ceilf(float x) {
    return ceilf(x);
}

double PS4_SYSV_ABI internal_fabs(double x) {
    return fabs(x);
}

float PS4_SYSV_ABI internal_fabsf(float x) {
    return fabsf(x);
}

double PS4_SYSV_ABI internal_round(double x) {
    return round(x);
}

float PS4_SYSV_ABI internal_roundf(float x) {
    return roundf(x);
}

double PS4_SYSV_ABI internal_trunc(double x) {
    return trunc(x);
}

float PS4_SYSV_ABI internal_truncf(float x) {
    return truncf(x);
}

double PS4_SYSV_ABI internal_log2(double x) {
    return log2(x);
}

float PS4_SYSV_ABI internal_log2f(float x) {
    return log2f(x);
}

double PS4_SYSV_ABI internal_sinh(double x) {
    return sinh(x);
}

float PS4_SYSV_ABI internal_sinhf(float x) {
    return sinhf(x);
}

double PS4_SYSV_ABI internal_cosh(double x) {
    return cosh(x);
}

float PS4_SYSV_ABI internal_coshf(float x) {
    return coshf(x);
}

double PS4_SYSV_ABI internal_tanh(double x) {
    return tanh(x);
}

float PS4_SYSV_ABI internal_tanhf(float x) {
    return tanhf(x);
}

double PS4_SYSV_ABI internal_cbrt(double x) {
    return cbrt(x);
}

float PS4_SYSV_ABI internal_cbrtf(float x) {
    return cbrtf(x);
}

double PS4_SYSV_ABI internal_nearbyint(double x) {
    return nearbyint(x);
}

float PS4_SYSV_ABI internal_nearbyintf(float x) {
    return nearbyintf(x);
}

double PS4_SYSV_ABI internal_rint(double x) {
    return rint(x);
}

float PS4_SYSV_ABI internal_rintf(float x) {
    return rintf(x);
}

double PS4_SYSV_ABI internal_log1p(double x) {
    return log1p(x);
}

float PS4_SYSV_ABI internal_log1pf(float x) {
    return log1pf(x);
}

double PS4_SYSV_ABI internal_expm1(double x) {
    return expm1(x);
}

float PS4_SYSV_ABI internal_expm1f(float x) {
    return expm1f(x);
}

double PS4_SYSV_ABI internal_asinh(double x) {
    return asinh(x);
}

double PS4_SYSV_ABI internal_acosh(double x) {
    return acosh(x);
}

double PS4_SYSV_ABI internal_atanh(double x) {
    return atanh(x);
}

double PS4_SYSV_ABI internal_fmod(double x, double y) {
    return fmod(x, y);
}

float PS4_SYSV_ABI internal_fmodf(float x, float y) {
    return fmodf(x, y);
}

double PS4_SYSV_ABI internal_hypot(double x, double y) {
    return hypot(x, y);
}

float PS4_SYSV_ABI internal_hypotf(float x, float y) {
    return hypotf(x, y);
}

double PS4_SYSV_ABI internal_fmin(double x, double y) {
    return fmin(x, y);
}

float PS4_SYSV_ABI internal_fminf(float x, float y) {
    return fminf(x, y);
}

double PS4_SYSV_ABI internal_fmax(double x, double y) {
    return fmax(x, y);
}

float PS4_SYSV_ABI internal_fmaxf(float x, float y) {
    return fmaxf(x, y);
}

double PS4_SYSV_ABI internal_copysign(double x, double y) {
    return copysign(x, y);
}

float PS4_SYSV_ABI internal_copysignf(float x, float y) {
    return copysignf(x, y);
}

double PS4_SYSV_ABI internal_remainder(double x, double y) {
    return remainder(x, y);
}

float PS4_SYSV_ABI internal_remainderf(float x, float y) {
    return remainderf(x, y);
}

double PS4_SYSV_ABI internal_ldexp(double x, s32 exp) {
    return ldexp(x, exp);
}

double PS4_SYSV_ABI internal_frexp(double x, s32* exp) {
    int e = 0;
    const double r = frexp(x, &e);
    *exp = e;
    return r;
}

double PS4_SYSV_ABI internal_modf(double x, double* whole) {
    return modf(x, whole);
}

double PS4_SYSV_ABI internal_fma(double x, double y, double z) {
    return fma(x, y, z);
}

s64 PS4_SYSV_ABI internal_llround(double x) {
    return (s64)llround(x);
}

s64 PS4_SYSV_ABI internal_llrint(double x) {
    return (s64)llrint(x);
}

float PS4_SYSV_ABI internal_ldexpf(float x, s32 exp) {
    return ldexpf(x, exp);
}

float PS4_SYSV_ABI internal_frexpf(float x, s32* exp) {
    int e = 0;
    const float r = frexpf(x, &e);
    *exp = e;
    return r;
}

float PS4_SYSV_ABI internal_modff(float x, float* whole) {
    return modff(x, whole);
}

float PS4_SYSV_ABI internal_fmaf(float x, float y, float z) {
    return fmaf(x, y, z);
}

s64 PS4_SYSV_ABI internal_llroundf(float x) {
    return (s64)llroundf(x);
}

s64 PS4_SYSV_ABI internal_llrintf(float x) {
    return (s64)llrintf(x);
}

double PS4_SYSV_ABI internal_erf(double x) {
    return erf(x);
}

float PS4_SYSV_ABI internal_erff(float x) {
    return erff(x);
}

double PS4_SYSV_ABI internal_erfc(double x) {
    return erfc(x);
}

float PS4_SYSV_ABI internal_erfcf(float x) {
    return erfcf(x);
}

double PS4_SYSV_ABI internal_tgamma(double x) {
    return tgamma(x);
}

float PS4_SYSV_ABI internal_tgammaf(float x) {
    return tgammaf(x);
}

double PS4_SYSV_ABI internal_lgamma(double x) {
    return lgamma(x);
}

float PS4_SYSV_ABI internal_lgammaf(float x) {
    return lgammaf(x);
}

double PS4_SYSV_ABI internal_logb(double x) {
    return logb(x);
}

float PS4_SYSV_ABI internal_logbf(float x) {
    return logbf(x);
}

double PS4_SYSV_ABI internal_fdim(double x, double y) {
    return fdim(x, y);
}

float PS4_SYSV_ABI internal_fdimf(float x, float y) {
    return fdimf(x, y);
}

double PS4_SYSV_ABI internal_nextafter(double x, double y) {
    return nextafter(x, y);
}

float PS4_SYSV_ABI internal_nextafterf(float x, float y) {
    return nextafterf(x, y);
}

float PS4_SYSV_ABI internal_acoshf(float x) {
    return acoshf(x);
}

float PS4_SYSV_ABI internal_asinhf(float x) {
    return asinhf(x);
}

float PS4_SYSV_ABI internal_atanhf(float x) {
    return atanhf(x);
}

double PS4_SYSV_ABI internal_remquo(double x, double y, s32* quo) {
    int q = 0;
    const double r = remquo(x, y, &q);
    *quo = (s32)q;
    return r;
}

float PS4_SYSV_ABI internal_remquof(float x, float y, s32* quo) {
    int q = 0;
    const float r = remquof(x, y, &q);
    *quo = (s32)q;
    return r;
}

s32 PS4_SYSV_ABI internal_ilogb(double x) {
    return (s32)ilogb(x);
}

s32 PS4_SYSV_ABI internal_ilogbf(float x) {
    return (s32)ilogbf(x);
}

double PS4_SYSV_ABI internal_scalbln(double x, s64 n) {
    return scalbn(x, n > 0x7fffffff ? 0x7fffffff : n < -0x7fffffff ? -0x7fffffff : (int)n);
}

float PS4_SYSV_ABI internal_scalblnf(float x, s64 n) {
    return scalbnf(x, n > 0x7fffffff ? 0x7fffffff : n < -0x7fffffff ? -0x7fffffff : (int)n);
}

double PS4_SYSV_ABI internal_nan(const char* tag) {
    (void)tag;
    return nan("");
}

float PS4_SYSV_ABI internal_nanf(const char* tag) {
    (void)tag;
    return nanf("");
}

/* The library's own sine, which the callers' sin and cos are made of: the sine of @x a
 * quarter turn on for each of @quadrant (0: sin, 1: cos, 2: -sin, 3: -cos) */
double PS4_SYSV_ABI internal__Sin(double x, u32 quadrant) {
    switch (quadrant & 3) {
    case 0:
        return sin(x);
    case 1:
        return cos(x);
    case 2:
        return -sin(x);
    default:
        return -cos(x);
    }
}

float PS4_SYSV_ABI internal__FSin(float x, u32 quadrant) {
    switch (quadrant & 3) {
    case 0:
        return sinf(x);
    case 1:
        return cosf(x);
    case 2:
        return -sinf(x);
    default:
        return -cosf(x);
    }
}
