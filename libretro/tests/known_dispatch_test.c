/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Compute shaders known by what they are given (known_dispatch.h): each kind, and what is only
 * almost one. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/known_dispatch.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("known_dispatch_test: FAILED: %s\n", what);
        failures++;
    }
}

#define FORMAT_8_8_8_8 10u
#define FORMAT_11_11_10 7u
#define FORMAT_32 4u
#define FORMAT_16_16_16_16 12u

/* A buffer of @size bytes, of texels of @stride in the format */
static void add(amdgpu_known_dispatch_t* known, uint64_t address, uint32_t size, uint32_t stride,
                uint32_t format, uint32_t number, int is_written, int is_formatted) {
    gcn_buffer_resource_t buffer = gcn_own_buffer(GCN_BUFFER_GUEST, 0, is_written);
    uint32_t words[4];
    buffer.is_formatted = (uint8_t)is_formatted;
    words[0] = (uint32_t)address;
    words[1] = (uint32_t)(address >> 32) | stride << 16;
    words[2] = stride ? size / stride : size;
    words[3] = 4u | 5u << 3 | 6u << 6 | 7u << 9 | number << 12 | format << 15;
    amdgpu_known_add_buffer(known, &buffer, words);
}

static void add_own(amdgpu_known_dispatch_t* known, uint32_t kind, int is_written) {
    static const uint32_t none[4] = {0, 0, 0, 0};
    const gcn_buffer_resource_t buffer = gcn_own_buffer(kind, 0, is_written);
    amdgpu_known_add_buffer(known, &buffer, none);
}

static void begin(amdgpu_known_dispatch_t* known, uint32_t x, uint32_t y, uint32_t z) {
    uint32_t groups[3];
    static const uint32_t threads[3] = {64, 1, 1};
    groups[0] = x;
    groups[1] = y;
    groups[2] = z;
    amdgpu_known_init(known, groups, threads, 0);
}

static const uint64_t A = 0x1234500000ull;
static const uint64_t B = 0x2234500000ull;

static void test_copy(void) {
    amdgpu_known_dispatch_t known;
    uint32_t from = 9;
    uint32_t to = 9;
    int turned;
    for (turned = 0; turned < 2; turned++) {
        begin(&known, 4096u, 1, 1);
        add(&known, A, 4096u * 256u, 4, FORMAT_32, IR_NUMBER_FLOAT, turned, 1);
        add(&known, B, 4096u * 256u, 4, FORMAT_32, IR_NUMBER_FLOAT, !turned, 1);
        add_own(&known, GCN_BUFFER_USER_DATA, 0);
        check(known.buffers[0].address == A && known.buffers[0].size == 4096u * 256u &&
                  known.buffers[0].texel_bytes == 4,
              "the words of a buffer");
        check(amdgpu_known_copy(&known, &from, &to) && from == (turned ? 1u : 0u) &&
                  to == (turned ? 0u : 1u),
              "a copy, from the one that is read");
        known.has_groups = 0;
        check(!amdgpu_known_copy(&known, &from, &to), "none of groups that are not known");
        known.has_groups = 1;
        known.groups[1] = 2;
        check(!amdgpu_known_copy(&known, &from, &to), "none of more groups than it takes");
        known.groups[1] = 1;
        known.buffers[1].number_format = IR_NUMBER_UINT;
        check(!amdgpu_known_copy(&known, &from, &to), "none that changes the numbers");
        known.buffers[1].number_format = IR_NUMBER_FLOAT;
        known.buffers[1].is_in_order = 0;
        check(!amdgpu_known_copy(&known, &from, &to), "or their order");
        known.buffers[1].is_in_order = 1;
        add_own(&known, GCN_BUFFER_GLOBAL_SHARE, 0);
        check(!amdgpu_known_copy(&known, &from, &to), "none that has something else to read");
    }
    begin(&known, 16, 1, 1);
    add(&known, A, 16u * 64u * 8u, 8, FORMAT_16_16_16_16, IR_NUMBER_FLOAT, 0, 1);
    add(&known, B, 16u * 64u * 8u, 8, FORMAT_16_16_16_16, IR_NUMBER_FLOAT, 1, 1);
    check(amdgpu_known_copy(&known, &from, &to), "a copy of texels of 8 bytes");
    known.groups[0] = 15;
    check(!amdgpu_known_copy(&known, &from, &to), "all of it, or none");
}

static void test_clear(void) {
    amdgpu_known_dispatch_t known;
    uint32_t value = 9;
    uint32_t to = 9;
    uint32_t colour[4];
    float floats[4] = {0.5f, 0.02f, 2.0f, 0.5f};
    float got[4];
    begin(&known, 100, 1, 1);
    add(&known, A, 16, 0, 0, 0, 0, 0);
    add(&known, B, 100u * 128u * 4u, 4, FORMAT_8_8_8_8, IR_NUMBER_UNORM, 1, 1);
    check(amdgpu_known_clear(&known, &value, &to) && value == 0 && to == 1, "a clear");
    known.groups[2] = 2;
    check(!amdgpu_known_clear(&known, &value, &to), "none of more groups than it takes");
    known.groups[2] = 1;

    memcpy(colour, floats, sizeof(colour));
    check(amdgpu_known_colour(&known.buffers[1], 0, colour) &&
              memcmp(colour, floats, sizeof(colour)) == 0,
          "a colour as it is");
    check(amdgpu_known_colour(&known.buffers[1], 1, colour), "one for an image that is sRGB");
    memcpy(got, colour, sizeof(got));
    check(fabs(got[0] - 0.214041) < 1e-5 && fabs(got[1] - 0.001548) < 1e-5 && got[2] == 1.0f &&
              got[3] == 0.5f,
          "is what gives the same bits there");
    known.buffers[1].number_format = IR_NUMBER_UINT;
    colour[0] = 255;
    colour[1] = colour[2] = colour[3] = 0;
    check(amdgpu_known_colour(&known.buffers[1], 0, colour), "a whole number with room for it");
    colour[3] = 256;
    check(!amdgpu_known_colour(&known.buffers[1], 0, colour), "and one with none");
    known.buffers[1].number_format = IR_NUMBER_SINT;
    colour[0] = 0xffffff80u;
    colour[3] = 127;
    check(amdgpu_known_colour(&known.buffers[1], 0, colour), "a negative one");
    colour[0] = 0xffffff7fu;
    check(!amdgpu_known_colour(&known.buffers[1], 0, colour), "and one that is too much so");
    begin(&known, 1, 1, 1);
    add(&known, B, 512, 4, FORMAT_11_11_10, IR_NUMBER_FLOAT, 1, 1);
    check(!amdgpu_known_colour(&known.buffers[0], 0, colour), "none in another order");
}

static int is_meta(void* ctx, uint64_t address) {
    const uint64_t* const at = (const uint64_t*)ctx;
    return address == at[0] || address == at[1];
}

static void test_metas(void) {
    amdgpu_known_dispatch_t known;
    uint64_t at[2];
    uint32_t metas[AMDGPU_KNOWN_BUFFERS];
    int is_all;
    unsigned i;
    at[0] = A;
    at[1] = B;
    begin(&known, 7, 7, 1);
    known.has_groups = 0; /* whatever they are */
    add(&known, 0x1000, 16, 0, 0, 0, 0, 0);
    add(&known, A, 4096, 0, 0, 0, 1, 0);
    add(&known, B, 4096, 0, 0, 0, 1, 0);
    check(amdgpu_known_metas(&known, is_meta, at, metas, &is_all) == 2 && metas[0] == 1 &&
              metas[1] == 2 && is_all,
          "both that it fills, and nothing else");
    known.has_xor = 1;
    check(amdgpu_known_metas(&known, is_meta, at, metas, &is_all) == 0,
          "not one that works out what belongs in each tile");
    known.has_xor = 0;
    amdgpu_known_add_image(&known, 0);
    (void)amdgpu_known_metas(&known, is_meta, at, metas, &is_all);
    check(is_all, "an image that is read is nothing it does");
    amdgpu_known_add_image(&known, 1);
    check(amdgpu_known_metas(&known, is_meta, at, metas, &is_all) == 2 && !is_all,
          "one that writes an image too is run");
    begin(&known, 1, 1, 1);
    add(&known, A, 4096, 0, 0, 0, 1, 0);
    add(&known, 0x9000, 4096, 0, 0, 0, 1, 0);
    check(amdgpu_known_metas(&known, is_meta, at, metas, &is_all) == 1 && !is_all,
          "and one that writes another buffer");
    add(&known, B, 4096, 0, 0, 0, 0, 0);
    check(amdgpu_known_metas(&known, is_meta, at, metas, &is_all) == 0, "a copy is no fill");
    begin(&known, 1, 1, 1);
    for (i = 0; i < AMDGPU_KNOWN_BUFFERS + 1u; i++) {
        add(&known, A, 4096, 0, 0, 0, 1, 0);
    }
    check(known.has_more && amdgpu_known_metas(&known, is_meta, at, metas, &is_all) == 0,
          "one with too many is none");
    check(amdgpu_known_is_clear(0) && amdgpu_known_is_clear(0xfffffff0u) &&
              !amdgpu_known_is_clear(0xffffffffu) && !amdgpu_known_is_clear(0xccccccccu) &&
              !amdgpu_known_is_clear(0xfffc000fu),
          "which tiles are clear");
}

static void test_fill(void) {
    amdgpu_known_dispatch_t known;
    uint32_t value;
    uint32_t to;
    begin(&known, 0x2400, 1, 1);
    add_own(&known, GCN_BUFFER_USER_DATA, 0);
    add(&known, A, 16, 0, 0, 0, 0, 0);
    add(&known, B, 0x240000u, 0, 0, 0, 1, 0);
    check(amdgpu_known_fill(&known, &value, &to) && value == 0 && to == 1 &&
              amdgpu_known_threads(&known) == 0x90000u,
          "a fill with one word");
    known.threads[1] = 0;
    known.threads[2] = 2;
    check(amdgpu_known_threads(&known) == 0x120000u, "all of its threads");
    known.has_groups = 0;
    check(!amdgpu_known_fill(&known, &value, &to), "not of groups that are not known");
    known.has_groups = 1;
    known.buffers[0].size = 32;
    check(!amdgpu_known_fill(&known, &value, &to), "nor with more than that to read");
}

int main(void) {
    test_copy();
    test_clear();
    test_metas();
    test_fill();
    if (failures) {
        return 1;
    }
    printf("known_dispatch_test: passed\n");
    return 0;
}
