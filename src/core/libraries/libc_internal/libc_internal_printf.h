/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_PRINTF_H
#define SHADPS4_LIBC_INTERNAL_PRINTF_H

/* The game's printf formatting, of its own variable arguments (common/va_ctx.h): the core's
 * own engine, from the C standard. Defined in libc_internal_printf.c. */

#include <stddef.h>

#include <retro_common_api.h>

#include "common/types.h"
#include "common/va_ctx.h"

RETRO_BEGIN_DECLS

/* snprintf: the format is the context's next argument. At most @n - 1 characters and a
 * terminator are written to @s (nothing if @n is 0, or @s is NULL); the length the whole would
 * have, without its terminator, is returned. */
int libc_snprintf_ctx(char* s, size_t n, va_ctx_t* ctx);

/* vsnprintf: the same with the format given and the arguments a va_list of the caller's
 * (@list, which is read from a copy and left as it was) */
int libc_vsnprintf_list(char* s, size_t n, const char* format, const va_ctx_list_t* list);

/* The wide form: a wide format, wide text (the caller's wchar_t is 32 bits). %s there is a
 * narrow string and %ls a wide one, as in the narrow form. */
int libc_vswprintf_list(s32* s, size_t n, const s32* format, const va_ctx_list_t* list);

RETRO_END_DECLS

#endif
