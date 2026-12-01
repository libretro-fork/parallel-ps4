/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_COMMON_PARAM_PATCH_H
#define SHADPS4_COMMON_PARAM_PATCH_H

/* Patch lines that change the values of FromSoftware's game params (the
 * PARAM files of Bloodborne's and Sekiro's param/gameparam/gameparam.parambnd.dcx
 * and of Dark Souls III's encrypted regulation, param/regulation/ regbnd.dcx.enc files)
 * as the game reads them: a field of every row of one param, by the param's
 * file name (LoadBalancerParam), the field's byte offset in a row and its type,
 * set to a value, raised to it, lowered to it or multiplied by it (the ops of
 * common/gparam_patch.h). The game gets its own file with those values
 * changed; the edit is made where the values are, so nothing of the file
 * moves.
 *
 * A PARAM file here has 64-bit offsets (all three games): a header of 0x40
 * bytes, then one entry of 24 bytes a row (its id, 4 bytes of nothing, the
 * offset of its data and of its name), the rows' data, then their names.
 * Rows that share their data are changed once. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define PARAM_NAME_MAX 64
#define PARAM_RULES_MAX 32

typedef struct param_rule {
    char param[PARAM_NAME_MAX]; /* the param's file name without .param; ASCII case aside */
    uint32_t offset;            /* the field's byte offset in a row */
    unsigned type;              /* a GPARAM type number (gparam_edit_typed) */
    int op;                     /* enum gparam_op */
    double value;
} param_rule_t;

/* A rule from a patch line's text: @offset a whole number (0x for hex), @type
 * s8, u8, s16, u16, s32, u32 or f32, @op "set", "max", "min" or "mul" ("set"
 * where empty), @value a decimal number. 0 when any of them is not one. */
int param_rule_parse(param_rule_t* rule, const char* param, const char* offset,
                     const char* type, const char* op, const char* value);

/* Applies @rules to a BND4 of PARAM files (not compressed), in place in @data
 * (@len bytes): each rule to the file named @param.param in it. The number of
 * values changed; -1 when @data is not a BND4 or is malformed. */
int param_apply(unsigned char* data, size_t len, const param_rule_t* rules, unsigned count);

/* Dark Souls III's regulation file: AES-256-CBC with the game's key, the first
 * 16 bytes the IV, the rest a DCX padded with zeros to whole blocks. In place:
 * @len (bytes after the IV) must be a multiple of 16. 0 when it is not. */
int param_regulation_decrypt(unsigned char* data, size_t len);
/* The other way, with the IV in @data's first 16 bytes as it is */
int param_regulation_encrypt(unsigned char* data, size_t len);

RETRO_END_DECLS

#endif
