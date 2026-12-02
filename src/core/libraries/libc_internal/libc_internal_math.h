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

RETRO_END_DECLS

#endif
