/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_MATH_H
#define SHADPS4_LIBC_INTERNAL_MATH_H

/* libSceLibcInternal's maths: the host's. Defined in libc_internal_math.c, registered in
 * libs.cpp. */

#include <stddef.h>

#include <retro_common_api.h>

#include "common/types.h"

RETRO_BEGIN_DECLS

double PS4_SYSV_ABI internal_sin(double x);
float PS4_SYSV_ABI internal_sinf(float x);
double PS4_SYSV_ABI internal_cos(double x);
float PS4_SYSV_ABI internal_cosf(float x);
void PS4_SYSV_ABI internal_sincos(double x, double* sinp, double* cosp);
void PS4_SYSV_ABI internal_sincosf(float x, float* sinp, float* cosp);
double PS4_SYSV_ABI internal_tan(double x);
float PS4_SYSV_ABI internal_tanf(float x);
double PS4_SYSV_ABI internal_asin(double x);
float PS4_SYSV_ABI internal_asinf(float x);
double PS4_SYSV_ABI internal_acos(double x);
float PS4_SYSV_ABI internal_acosf(float x);
double PS4_SYSV_ABI internal_atan(double x);
float PS4_SYSV_ABI internal_atanf(float x);
double PS4_SYSV_ABI internal_atan2(double y, double x);
float PS4_SYSV_ABI internal_atan2f(float y, float x);
double PS4_SYSV_ABI internal_exp(double x);
float PS4_SYSV_ABI internal_expf(float x);
double PS4_SYSV_ABI internal_exp2(double x);
float PS4_SYSV_ABI internal_exp2f(float x);
double PS4_SYSV_ABI internal_pow(double x, double y);
float PS4_SYSV_ABI internal_powf(float x, float y);
double PS4_SYSV_ABI internal_log(double x);
float PS4_SYSV_ABI internal_logf(float x);
double PS4_SYSV_ABI internal_log10(double x);
float PS4_SYSV_ABI internal_log10f(float x);

/* What the library's isnan, isinf and isfinite call for a double: read from its bits */
s32 PS4_SYSV_ABI internal___isnan(double x);
s32 PS4_SYSV_ABI internal___isinf(double x);
s32 PS4_SYSV_ABI internal___isfinite(double x);

/* The host's, as the functions above */
double PS4_SYSV_ABI internal_sqrt(double x);
float PS4_SYSV_ABI internal_sqrtf(float x);
double PS4_SYSV_ABI internal_floor(double x);
float PS4_SYSV_ABI internal_floorf(float x);
double PS4_SYSV_ABI internal_ceil(double x);
float PS4_SYSV_ABI internal_ceilf(float x);
double PS4_SYSV_ABI internal_fabs(double x);
float PS4_SYSV_ABI internal_fabsf(float x);
double PS4_SYSV_ABI internal_round(double x);
float PS4_SYSV_ABI internal_roundf(float x);
double PS4_SYSV_ABI internal_trunc(double x);
float PS4_SYSV_ABI internal_truncf(float x);
double PS4_SYSV_ABI internal_log2(double x);
float PS4_SYSV_ABI internal_log2f(float x);
double PS4_SYSV_ABI internal_sinh(double x);
float PS4_SYSV_ABI internal_sinhf(float x);
double PS4_SYSV_ABI internal_cosh(double x);
float PS4_SYSV_ABI internal_coshf(float x);
double PS4_SYSV_ABI internal_tanh(double x);
float PS4_SYSV_ABI internal_tanhf(float x);
double PS4_SYSV_ABI internal_cbrt(double x);
float PS4_SYSV_ABI internal_cbrtf(float x);
double PS4_SYSV_ABI internal_nearbyint(double x);
float PS4_SYSV_ABI internal_nearbyintf(float x);
double PS4_SYSV_ABI internal_rint(double x);
float PS4_SYSV_ABI internal_rintf(float x);
double PS4_SYSV_ABI internal_log1p(double x);
float PS4_SYSV_ABI internal_log1pf(float x);
double PS4_SYSV_ABI internal_expm1(double x);
float PS4_SYSV_ABI internal_expm1f(float x);
double PS4_SYSV_ABI internal_asinh(double x);
double PS4_SYSV_ABI internal_acosh(double x);
double PS4_SYSV_ABI internal_atanh(double x);
double PS4_SYSV_ABI internal_fmod(double x, double y);
float PS4_SYSV_ABI internal_fmodf(float x, float y);
double PS4_SYSV_ABI internal_hypot(double x, double y);
float PS4_SYSV_ABI internal_hypotf(float x, float y);
double PS4_SYSV_ABI internal_fmin(double x, double y);
float PS4_SYSV_ABI internal_fminf(float x, float y);
double PS4_SYSV_ABI internal_fmax(double x, double y);
float PS4_SYSV_ABI internal_fmaxf(float x, float y);
double PS4_SYSV_ABI internal_copysign(double x, double y);
float PS4_SYSV_ABI internal_copysignf(float x, float y);
double PS4_SYSV_ABI internal_remainder(double x, double y);
float PS4_SYSV_ABI internal_remainderf(float x, float y);
double PS4_SYSV_ABI internal_ldexp(double x, s32 exp);
double PS4_SYSV_ABI internal_frexp(double x, s32* exp);
double PS4_SYSV_ABI internal_modf(double x, double* whole);
double PS4_SYSV_ABI internal_fma(double x, double y, double z);
/* lround and lrint too: the caller's long is 64 bits */
s64 PS4_SYSV_ABI internal_llround(double x);
s64 PS4_SYSV_ABI internal_llrint(double x);
float PS4_SYSV_ABI internal_ldexpf(float x, s32 exp);
float PS4_SYSV_ABI internal_frexpf(float x, s32* exp);
float PS4_SYSV_ABI internal_modff(float x, float* whole);
float PS4_SYSV_ABI internal_fmaf(float x, float y, float z);
/* lroundf and lrintf too: the caller's long is 64 bits */
s64 PS4_SYSV_ABI internal_llroundf(float x);
s64 PS4_SYSV_ABI internal_llrintf(float x);

/* More of the host's math, as the ones above */
double PS4_SYSV_ABI internal_erf(double x);
float PS4_SYSV_ABI internal_erff(float x);
double PS4_SYSV_ABI internal_erfc(double x);
float PS4_SYSV_ABI internal_erfcf(float x);
double PS4_SYSV_ABI internal_tgamma(double x);
float PS4_SYSV_ABI internal_tgammaf(float x);
double PS4_SYSV_ABI internal_lgamma(double x);
float PS4_SYSV_ABI internal_lgammaf(float x);
double PS4_SYSV_ABI internal_logb(double x);
float PS4_SYSV_ABI internal_logbf(float x);
double PS4_SYSV_ABI internal_fdim(double x, double y);
float PS4_SYSV_ABI internal_fdimf(float x, float y);
double PS4_SYSV_ABI internal_nextafter(double x, double y);
float PS4_SYSV_ABI internal_nextafterf(float x, float y);
float PS4_SYSV_ABI internal_acoshf(float x);
float PS4_SYSV_ABI internal_asinhf(float x);
float PS4_SYSV_ABI internal_atanhf(float x);
double PS4_SYSV_ABI internal_remquo(double x, double y, s32* quo);
float PS4_SYSV_ABI internal_remquof(float x, float y, s32* quo);
s32 PS4_SYSV_ABI internal_ilogb(double x);
s32 PS4_SYSV_ABI internal_ilogbf(float x);
/* The caller's long is 64 bits: an exponent past an int's is the int's largest, which is
 * past any double's already */
double PS4_SYSV_ABI internal_scalbln(double x, s64 n);
float PS4_SYSV_ABI internal_scalblnf(float x, s64 n);
/* A quiet not-a-number; what @tag says is not looked at */
double PS4_SYSV_ABI internal_nan(const char* tag);
float PS4_SYSV_ABI internal_nanf(const char* tag);

/* The library's own sine (the callers' sin and cos call it): the sine of @x a quarter turn
 * on for each of @quadrant, so 0 is sin and 1 is cos */
double PS4_SYSV_ABI internal__Sin(double x, u32 quadrant);
float PS4_SYSV_ABI internal__FSin(float x, u32 quadrant);

RETRO_END_DECLS

#endif
