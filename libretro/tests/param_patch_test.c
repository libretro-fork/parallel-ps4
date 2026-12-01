/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Game param lines (common/param_patch.h): a field of every row of one PARAM
 * file in a BND4 changed, rows that share their data changed once, other
 * params and fields left alone; and Dark Souls III's regulation encryption
 * against a known answer and back. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "common/gparam_patch.h"
#include "common/param_patch.h"

static int failures;

#define CHECK(c, what)                                                                             \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static void put32(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static void put64(unsigned char* p, uint64_t v) {
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

static float getf(const unsigned char* p) {
    uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
                 ((uint32_t)p[3] << 24);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static void putf(unsigned char* p, float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    put32(p, u);
}

/* A PARAM of 3 rows of 16 bytes (the second and third share their data) at @p:
 * its length */
static size_t make_param(unsigned char* p) {
    unsigned i;
    memset(p, 0, 0x40 + 3 * 24 + 2 * 16);
    p[0x0a] = 3;
    p[0x2d] = 0x85;
    for (i = 0; i < 3; i++) {
        put32(p + 0x40 + i * 24, i * 10);
        put64(p + 0x40 + i * 24 + 8, 0x88 + (i ? 16 : 0));
    }
    for (i = 0; i < 2; i++) {
        putf(p + 0x88 + i * 16, 23.0f);
        putf(p + 0x88 + i * 16 + 4, 27.0f);
        p[0x88 + i * 16 + 8] = 20;
    }
    return 0x88 + 2 * 16;
}

/* A BND4 (names UTF-16, compression bit, entries of 0x24) of two files */
static size_t make_bnd(unsigned char* b, const char* name0, const char* name1, size_t* at0,
                       size_t* at1) {
    const char* names[2];
    size_t off = 0x40 + 2 * 0x24;
    size_t name_at[2];
    size_t data_at[2];
    size_t len[2];
    unsigned i;
    names[0] = name0;
    names[1] = name1;
    memset(b, 0, 4096);
    memcpy(b, "BND4", 4);
    b[0x0a] = 1;
    put32(b + 0x0c, 2);
    put64(b + 0x10, 0x40);
    put64(b + 0x20, 0x24);
    b[0x30] = 1;
    b[0x31] = 0x74;
    for (i = 0; i < 2; i++) {
        size_t j, n = strlen(names[i]);
        name_at[i] = off;
        for (j = 0; j < n; j++)
            b[off + 2 * j] = (unsigned char)names[i][j];
        off += 2 * n + 2;
    }
    off = (off + 15) & ~(size_t)15;
    for (i = 0; i < 2; i++) {
        data_at[i] = off;
        len[i] = make_param(b + off);
        off += (len[i] + 15) & ~(size_t)15;
    }
    for (i = 0; i < 2; i++) {
        unsigned char* e = b + 0x40 + i * 0x24;
        e[0] = 0x40;
        put32(e + 4, 0xffffffffu);
        put64(e + 8, len[i]);
        put64(e + 0x10, len[i]);
        put32(e + 0x18, (uint32_t)data_at[i]);
        put32(e + 0x1c, i);
        put32(e + 0x20, (uint32_t)name_at[i]);
    }
    *at0 = data_at[0];
    *at1 = data_at[1];
    return off;
}

int main(void) {
    static unsigned char bnd[4096];
    param_rule_t rules[3];
    size_t a0, a1, n;
    int changed;

    CHECK(param_rule_parse(&rules[0], "LoadBalancerParam", "0", "f32", "set", "0"),
          "a set line read");
    CHECK(param_rule_parse(&rules[1], "loadbalancerparam", "0x8", "u8", "mul", "2"),
          "a mul line read, hex offset, case aside");
    CHECK(param_rule_parse(&rules[2], "LoadBalancerParam", "12", "u32", "", "5"),
          "an empty op is set");
    CHECK(!param_rule_parse(&rules[2], "LoadBalancerParam", "0", "f64", "set", "1"),
          "an unknown type refused");
    CHECK(!param_rule_parse(&rules[2], "LoadBalancerParam", "x", "f32", "set", "1"),
          "a bad offset refused");
    CHECK(!param_rule_parse(&rules[2], "LoadBalancerParam", "0", "f32", "add", "1"),
          "an unknown op refused");

    n = make_bnd(bnd, "N:\\FDP\\data\\Param\\GameParam\\LoadBalancerParam.param",
                 "N:\\FDP\\data\\Param\\GameParam\\OtherParam.param", &a0, &a1);
    changed = param_apply(bnd, n, rules, 2);
    /* Two distinct rows' data (the third shares the second's), two fields each */
    CHECK(changed == 4, "four values changed");
    CHECK(getf(bnd + a0 + 0x88) == 0.0f && getf(bnd + a0 + 0x88 + 16) == 0.0f,
          "the threshold set in each row");
    CHECK(bnd[a0 + 0x88 + 8] == 40 && bnd[a0 + 0x88 + 24] == 40,
          "the shared row multiplied once");
    CHECK(getf(bnd + a0 + 0x88 + 4) == 27.0f, "another field left alone");
    CHECK(getf(bnd + a1 + 0x88) == 23.0f && bnd[a1 + 0x88 + 8] == 20,
          "another param left alone");
    CHECK(param_apply(bnd, n, rules, 2) == 2, "applied again: only the mul changes, once a row");
    {
        param_rule_t past;
        CHECK(param_rule_parse(&past, "LoadBalancerParam", "14", "u32", "set", "1"),
              "a line past the row read");
        CHECK(param_apply(bnd, n, &past, 1) == 0, "a field past the row's end left alone");
    }
    CHECK(param_apply(bnd, 0x20, rules, 2) == -1, "a short file refused");

    {
        /* The regulation's encryption: the known answer for a DCX header's first two
         * blocks under the game's key and an IV of zeros, and back */
        static const unsigned char want[32] = {
            0x44, 0x86, 0x29, 0x24, 0x43, 0x72, 0x3c, 0xcb, 0xdf, 0x6c, 0x52,
            0x00, 0xd7, 0x72, 0xe5, 0xca, 0x8d, 0x4b, 0x52, 0xb8, 0x22, 0x0d,
            0x9f, 0xa8, 0xc1, 0xfc, 0x48, 0x08, 0x92, 0xf7, 0xff, 0x66};
        unsigned char file[48];
        memset(file, 0, sizeof(file));
        memcpy(file + 16, "DCX", 4);
        CHECK(param_regulation_encrypt(file, sizeof(file)), "encrypted");
        CHECK(memcmp(file + 16, want, 32) == 0, "the known answer");
        CHECK(param_regulation_decrypt(file, sizeof(file)), "decrypted");
        CHECK(memcmp(file + 16, "DCX", 4) == 0 && file[47] == 0, "back as it was");
        CHECK(!param_regulation_decrypt(file, 40), "not whole blocks refused");
    }

    if (failures) {
        printf("param_patch: %d failed\n", failures);
        return 1;
    }
    printf("param_patch: all passed\n");
    return 0;
}
