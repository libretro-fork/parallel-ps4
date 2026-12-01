/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>

#include "common/gparam_patch.h"
#include "common/param_patch.h"

/* Dark Souls III's regulation key (as SoulsFormats has it), AES-256 */
static const char param_ds3_regulation_key[33] = "ds3#jn/8_7(rsY9pg55GFN7VFL#+3n/)";

static uint32_t param_le32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t param_le64(const unsigned char* p) {
    return (uint64_t)param_le32(p) | ((uint64_t)param_le32(p + 4) << 32);
}

static int param_lower(int c) {
    return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
}

int param_rule_parse(param_rule_t* rule, const char* param, const char* offset,
                     const char* type, const char* op, const char* value) {
    static const char* const types[7] = {"s8", "u8", "s16", "u16", "s32", "u32", "f32"};
    static const unsigned char codes[7] = {1, 5, 2, 6, 3, 7, 9};
    char* end = NULL;
    unsigned long off;
    unsigned i;
    size_t n;
    if (!rule || !param || !offset || !type || !value)
        return 0;
    n = strlen(param);
    if (n == 0 || n >= PARAM_NAME_MAX)
        return 0;
    memcpy(rule->param, param, n + 1);
    if (!offset[0])
        return 0;
    off = strtoul(offset, &end, 0);
    if (!end || *end || off > 0xffffu)
        return 0;
    rule->offset = (uint32_t)off;
    rule->type = 0;
    for (i = 0; i < 7; i++)
        if (strcmp(type, types[i]) == 0)
            rule->type = codes[i];
    if (rule->type == 0)
        return 0;
    if (!op || !op[0] || strcmp(op, "set") == 0)
        rule->op = GPARAM_OP_SET;
    else if (strcmp(op, "max") == 0)
        rule->op = GPARAM_OP_MAX;
    else if (strcmp(op, "min") == 0)
        rule->op = GPARAM_OP_MIN;
    else if (strcmp(op, "mul") == 0)
        rule->op = GPARAM_OP_MUL;
    else
        return 0;
    if (!value[0])
        return 0;
    rule->value = strtod(value, &end);
    return end && *end == 0;
}

static unsigned param_type_size(unsigned type) {
    return type == 1 || type == 5 ? 1 : type == 2 || type == 6 ? 2 : 4;
}

/* The rules for @name applied to one PARAM file, @data of @len bytes */
static int param_apply_one(unsigned char* data, size_t len, const char* name,
                           const param_rule_t* rules, unsigned count) {
    unsigned r;
    unsigned rows;
    unsigned i;
    int changed = 0;
    uint64_t* starts;
    if (len < 0x40 || !(data[0x2d] & 0x04))
        return -1;
    rows = (unsigned)(data[0x0a] | (data[0x0b] << 8));
    if ((uint64_t)0x40 + (uint64_t)rows * 24u > len)
        return -1;
    starts = (uint64_t*)malloc(((size_t)rows + 1) * sizeof(*starts));
    if (!starts)
        return -1;
    for (i = 0; i < rows; i++)
        starts[i] = param_le64(data + 0x40 + (size_t)i * 24 + 8);
    for (r = 0; r < count; r++) {
        const param_rule_t* rule = &rules[r];
        const unsigned size = param_type_size(rule->type);
        const char* a = rule->param;
        const char* b = name;
        while (*a && *b && param_lower((unsigned char)*a) == param_lower((unsigned char)*b)) {
            a++;
            b++;
        }
        if (*a || *b)
            continue;
        for (i = 0; i < rows; i++) {
            const uint64_t at = starts[i];
            uint64_t end = len;
            unsigned j;
            int seen = 0;
            /* A row's data runs to the next row's (or to the end of the file); rows that
             * share it are changed once */
            for (j = 0; j < rows; j++) {
                if (starts[j] > at && starts[j] < end)
                    end = starts[j];
                if (j < i && starts[j] == at)
                    seen = 1;
            }
            if (seen || at < 0x40 || at > len || (uint64_t)rule->offset + size > end - at)
                continue;
            changed += gparam_edit_typed(data + at + rule->offset, rule->type, rule->op,
                                         rule->value);
        }
    }
    free(starts);
    return changed;
}

/* A BND4's format byte as SoulsFormats reads it (as gparam_patch.c does) */
static unsigned param_bnd_format(unsigned raw, int bit_big_endian) {
    unsigned out = 0;
    unsigned b;
    if (bit_big_endian || ((raw & 1) && !(raw & 0x80)))
        return raw;
    for (b = 0; b < 8; b++)
        if (raw & (1u << b))
            out |= 0x80u >> b;
    return out;
}

/* The file name at @off of @data (UTF-16LE when @wide), from its last \ or / on and
 * without .param, into @out (ASCII; 0 when it is not one of those or too long) */
static int param_entry_name(const unsigned char* data, size_t len, size_t off, int wide,
                            char* out, size_t out_size) {
    size_t n = 0;
    size_t step = wide ? 2 : 1;
    size_t p;
    for (p = off; p + step <= len; p += step) {
        const unsigned c = wide ? (unsigned)(data[p] | (data[p + 1] << 8)) : data[p];
        if (c == 0)
            break;
        if (c == '\\' || c == '/') {
            n = 0;
            continue;
        }
        if (c > 0x7f || n + 1 >= out_size)
            return 0;
        out[n++] = (char)c;
    }
    out[n] = 0;
    if (n < 6 || strcmp(out + n - 6, ".param") != 0)
        return 0;
    out[n - 6] = 0;
    return 1;
}

int param_apply(unsigned char* data, size_t len, const param_rule_t* rules, unsigned count) {
    uint32_t file_count, i;
    uint64_t entry_size;
    unsigned format;
    int long_offsets, compression, has_names, wide;
    int changed = 0;
    if (!data || !rules || count == 0 || len < 0x40 || memcmp(data, "BND4", 4) != 0 ||
        data[9] != 0 || param_le64(data + 0x10) != 0x40)
        return -1;
    file_count = param_le32(data + 0x0c);
    entry_size = param_le64(data + 0x20);
    format = param_bnd_format(data[0x31], data[0x0a] == 0);
    long_offsets = (format & 0x10) != 0;
    compression = (format & 0x20) != 0;
    has_names = (format & 0x0c) != 0;
    wide = data[0x30] != 0;
    if (!has_names || entry_size < (uint64_t)(0x14 + (long_offsets ? 8 : 4) +
                                              (compression ? 8 : 0)) ||
        entry_size > 0x40 || file_count > (len - 0x40) / entry_size)
        return -1;
    for (i = 0; i < file_count; i++) {
        const unsigned char* e = data + 0x40 + (size_t)i * (size_t)entry_size;
        const uint64_t stored = param_le64(e + 8);
        const size_t at = compression ? 0x18 : 0x10;
        const uint64_t offset = long_offsets ? param_le64(e + at) : param_le32(e + at);
        const uint64_t size = compression ? param_le64(e + 0x10) : stored;
        const uint32_t name_off = param_le32(e + entry_size - 4);
        char name[PARAM_NAME_MAX];
        int n;
        if (size != stored || offset > len || size > len - offset || name_off >= len ||
            !param_entry_name(data, len, name_off, wide, name, sizeof(name)))
            continue;
        n = param_apply_one(data + offset, (size_t)size, name, rules, count);
        if (n > 0)
            changed += n;
    }
    return changed;
}

static int param_regulation_crypt(unsigned char* data, size_t len, int encrypt) {
    struct aes_ctx ctx;
    uint8_t iv[16];
    if (!data || len < 32 || (len - 16) % 16 != 0)
        return 0;
    if (aes_init(&ctx, (const uint8_t*)param_ds3_regulation_key, 32) != 0)
        return 0;
    memcpy(iv, data, 16);
    if (encrypt)
        aes_cbc_encrypt(&ctx, iv, data + 16, data + 16, len - 16);
    else
        aes_cbc_decrypt(&ctx, iv, data + 16, data + 16, len - 16);
    return 1;
}

int param_regulation_decrypt(unsigned char* data, size_t len) {
    return param_regulation_crypt(data, len, 0);
}

int param_regulation_encrypt(unsigned char* data, size_t len) {
    return param_regulation_crypt(data, len, 1);
}
