/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which of a shader's permutations a draw gets (stage_key.h), what its descriptors say
 * (gcn_sharp.h), and the bindings they are given (bind_resources.c).
 *
 * Each bit of each kind of descriptor is turned over by itself, and has to make another key or
 * not, as this file's own list of what shader code depends on says. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/stage_key.h"

#define FLAT_WORDS 64u

static int failures;
static uint32_t flat[FLAT_WORDS];
static gcn_buffer_resource_t buffers[GCN_BUFFERS_MAX];
static gcn_image_resource_t images[GCN_IMAGES_MAX];
static gcn_sampler_resource_t samplers[GCN_SAMPLERS_MAX];
static gcn_fmask_resource_t fmasks[GCN_FMASKS_MAX];
static gcn_resources_t resources;
static ir_inst_pool_t pool;
static ir_block_t block;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("stage_key_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    c_unreachable(file, line, func, msg);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

static void check(int is_right, const char* what, unsigned long which) {
    if (!is_right && failures++ < 20) {
        printf("stage_key_test: %s (%lu)\n", what, which);
    }
}

static void begin(void) {
    memset(flat, 0, sizeof(flat));
    memset(buffers, 0, sizeof(buffers));
    memset(images, 0, sizeof(images));
    memset(samplers, 0, sizeof(samplers));
    memset(fmasks, 0, sizeof(fmasks));
    memset(&resources, 0, sizeof(resources));
    resources.buffers = buffers;
    resources.images = images;
    resources.samplers = samplers;
    resources.fmasks = fmasks;
    ir_inst_pool_reset(&pool);
    ir_block_init(&block, &pool);
}

static void make_key(gcn_stage_key_t* key) {
    gcn_key_begin(key, 3, 2);
    gcn_key_add_resources(key, &resources, flat, 0);
}

/* The bits of the @count words at flat[0] that make another key, against @wanted */
static void check_bits(const uint32_t* wanted, uint32_t count, const char* what) {
    static gcn_stage_key_t kept;
    static gcn_stage_key_t now;
    uint32_t i;

    make_key(&kept);
    check(gcn_key_does_for(&kept, &kept), what, 9999);
    for (i = 0; i < count * 32; i++) {
        const uint32_t bit = (uint32_t)1 << i % 32;

        flat[i / 32] ^= bit;
        make_key(&now);
        flat[i / 32] ^= bit;
        check(gcn_key_does_for(&kept, &now) == !(wanted[i / 32] & bit), what, i);
    }
}

/* --- Formats --- */

static uint32_t selector(uint32_t selectors, uint32_t index) {
    return selectors >> index * 3 & 7;
}

static void test_formats(void) {
    /* Which component of the console's texel each of the host's is */
    static const struct {
        uint32_t from;
        uint32_t to;
        uint32_t order[4];
    } orders[] = {{7, 6, {2, 1, 0, 3}},   {8, 9, {3, 2, 1, 0}},   {16, 16, {2, 1, 0, 3}},
                  {17, 17, {2, 1, 0, 3}}, {18, 18, {3, 2, 1, 0}}, {19, 19, {2, 1, 0, 3}},
                  {10, 10, {0, 1, 2, 3}}, {12, 12, {0, 1, 2, 3}}};
    uint32_t selectors;
    uint32_t i;
    uint32_t k;

    for (i = 0; i < sizeof(orders) / sizeof(orders[0]); i++) {
        check(gcn_map_data_format(orders[i].from) == orders[i].to, "a format", orders[i].from);
        for (selectors = 0; selectors < 4096; selectors++) {
            const uint32_t mapped = gcn_map_order(orders[i].from, selectors);
            const uint32_t read = gcn_map_selectors(orders[i].from, selectors);

            for (k = 0; k < 4; k++) {
                if (selector(mapped, k) != selector(selectors, orders[i].order[k])) {
                    check(0, "an order of components", orders[i].from);
                }
                /* Where a read finds what each selector names */
                if (selector(selectors, k) >= 4
                        ? orders[i].order[selector(read, k) - 4] != selector(selectors, k) - 4
                        : selector(read, k) != selector(selectors, k)) {
                    check(0, "where a component is read from", orders[i].from);
                }
            }
        }
    }
    for (selectors = 0; selectors < 4096; selectors++) {
        const uint32_t mapped = gcn_map_selectors(IR_FORMAT_16, selectors);

        for (k = 0; k < 4; k++) {
            const uint32_t was = selector(selectors, k);

            if (selector(mapped, k) != (was == 7 ? 4 : was)) {
                check(0, "alpha of one component", selectors);
            }
        }
    }
    for (i = 0; i < 64; i++) {
        const int is_32 = i == 4 || i == 11 || i == 13 || i == 14;
        const int is_8 = i == 1 || i == 3 || i == 10;
        const int is_16 = i == 2 || i == 5 || i == 12;

        check(gcn_map_number_format(0, i) == (is_32 ? 4u : 0u) &&
                  gcn_map_conversion(0, i) ==
                      (is_32 ? (uint32_t)IR_CONVERT_UINT32_TO_UNORM : (uint32_t)IR_CONVERT_NONE),
              "UNORM", i);
        check(gcn_map_number_format(9, i) == (i >= 38 && i <= 40 ? 0u : 9u) &&
                  gcn_map_conversion(9, i) ==
                      (i == 40 ? (uint32_t)IR_CONVERT_SRGB_TO_NORM : (uint32_t)IR_CONVERT_NONE),
              "SRGB", i);
        check(gcn_map_number_format(6, i) == 5 &&
                  gcn_map_conversion(6, i) == (is_8    ? (uint32_t)IR_CONVERT_SINT8_TO_SNORM_NZ
                                               : is_16 ? (uint32_t)IR_CONVERT_SINT16_TO_SNORM_NZ
                                                       : (uint32_t)IR_CONVERT_NONE),
              "SNORM_NZ", i);
        check(gcn_map_number_format(7, i) == (i == 1 ? 4u : 7u) && !gcn_map_conversion(7, i),
              "FLOAT", i);
        check(gcn_map_number_format(2, i) == 4 && gcn_map_conversion(2, i) == 1 &&
                  gcn_map_number_format(3, i) == 5 && gcn_map_conversion(3, i) == 2 &&
                  gcn_map_number_format(10, i) == 0 && gcn_map_conversion(10, i) == 3,
              "scaled numbers", i);
        check(gcn_map_number_format(1, i) == 1 && gcn_map_number_format(4, i) == 4 &&
                  gcn_map_number_format(5, i) == 5,
              "numbers as they are", i);
    }
}

/* --- Descriptors --- */

static void test_sharps(void) {
    gcn_buffer_resource_t* const buffer = &buffers[0];
    gcn_image_resource_t* const image = &images[0];
    gcn_sampler_resource_t* const sampler = &samplers[0];
    uint32_t words[8];
    uint32_t i;

    begin();
    for (i = 0; i < 8; i++) {
        flat[i] = 0x01234567u * (i + 1);
        buffer->sharp.offsets[i % 4] = (uint16_t)(i % 4);
        image->sharp.offsets[i] = (uint16_t)i;
        sampler->sharp.offsets[i % 4] = (uint16_t)(i % 4);
    }
    /* A V# of 0x50 bytes a record */
    flat[1] = 0x00500012u;
    flat[2] = 100;
    flat[3] = 0x00024FACu;
    gcn_buffer_sharp(buffer, flat, 0, words);
    check(!memcmp(words, flat, 16) && GCN_BUFFER_STRIDE(words) == 0x50, "a V#", 0);
    {
        /* Where a V# is and how much of it there is */
        static const uint32_t striding[4] = {0x89ABCDE0u, 0x0010FF12u, 100, 0};
        static const uint32_t of_bytes[4] = {0x1000, 0xC0000000u, 77, 0};
        check(GCN_BUFFER_ADDRESS(striding) == (((uint64_t)0x12u << 32) | 0x89ABCDE0u),
              "a V#'s address, of forty bits", 0);
        check(GCN_BUFFER_STRIDE(striding) == 16 && gcn_buffer_bytes(striding) == 1600,
              "its records, a stride long each", 0);
        check(gcn_buffer_bytes(of_bytes) == 77, "with no stride they are bytes", 0);
    }
    {
        /* What a T# says that the renderer asks of it */
        static const uint32_t tsharp[8] = {
            0x89ABCDEFu,         /* its address, in units of 256 bytes, */
            0xFFFFFFC0u | 0x2Au, /* of which these are the top six bits */
            0,
            0x9u << 28 | 13u << 20 | 0xFFFFFu, /* a 2D image, tiling 13 */
            0x1234u << 13 | 0x1FFFu,           /* its pitch less one */
            0,
            1u << 20 | 0xA5u << 12 | 0xFFFu, /* levels counted, into bank 0xA5 */
            0};
        static const uint32_t plain[8] = {0, 0, 0, 0, 0, 0, ~(1u << 20), 0};
        check(GCN_IMAGE_ADDRESS(tsharp) == ((((uint64_t)0x2Au << 32) | 0x89ABCDEFu) << 8),
              "a T#'s address, of 38 bits of 256 bytes", 0);
        check(GCN_IMAGE_TILING(tsharp) == 13 && GCN_IMAGE_TYPE(tsharp) == 9, "its tiling", 0);
        check(GCN_IMAGE_PITCH_LESS_ONE(tsharp) == 0x1234u, "its pitch", 0);
        check(GCN_IMAGE_COUNTS_LEVELS(tsharp) == 1 && GCN_IMAGE_COUNTER_BANK(tsharp) == 0xA5u,
              "the bank its levels are counted into", 0);
        check(GCN_IMAGE_COUNTS_LEVELS(plain) == 0 && GCN_IMAGE_ADDRESS(plain) == 0,
              "one that is not counted, and is nowhere", 0);
    }
    buffer->fixup = IR_FIXUP_OR_WORD_1;
    buffer->fixup_number = 0x80000000u;
    gcn_buffer_sharp(buffer, flat, 0, words);
    check(GCN_BUFFER_IS_SWIZZLED(words) && GCN_BUFFER_STRIDE(words) == 0x50, "a V# with a bit", 0);
    buffer->fixup = IR_FIXUP_SHIFT_RECORDS;
    buffer->fixup_number = 4;
    gcn_buffer_sharp(buffer, flat, 0, words);
    check(words[1] == 0x12 && words[2] == 1600, "a V# in bytes", 0);
    buffer->fixup = IR_FIXUP_PROGRAM_BASE;
    flat[0] = 0xFFFFFFF0u;
    gcn_buffer_sharp(buffer, flat, 0x20, words);
    check(words[0] == 0x10 && words[1] == 0x00500013u, "a V# from the program's address", 0);
    flat[3] |= 0x80000000u;
    gcn_buffer_sharp(buffer, flat, 0, words);
    check(words[0] == 1 && !words[1] && !words[2] && !words[3], "a V# that is none", 0);
    flat[3] &= 0x7FFFFFFFu;
    buffer->fixup = IR_FIXUP_NONE;
    buffer->sharp.summary = IR_FETCH_MULTI_LOAD;
    buffer->sharp.load_mask = 5;
    buffer->sharp.immediates[1] = 77;
    buffer->sharp.immediates[3] = 0x123;
    gcn_buffer_sharp(buffer, flat, 0, words);
    check(words[0] == flat[0] && words[1] == 77 && words[2] == flat[2] && words[3] == 0x123,
          "a V# of constants", 0);
    buffer->sharp.summary = IR_FETCH_INVALID;
    gcn_buffer_sharp(buffer, flat, 0, words);
    check(words[0] == 1 && !words[2], "a V# nothing is known of", 0);

    /* A cube of 2 by 6 layers */
    flat[1] = IR_FORMAT_16 << 20 | (uint32_t)IR_NUMBER_UNORM << 26;
    flat[2] = 63 | 31u << 14;
    flat[3] = 0xFACu | 2u << 12 | 6u << 16 | (uint32_t)IR_IMAGE_CUBE << 28;
    flat[4] = 1 | 63u << 13;
    gcn_image_sharp(image, flat, words);
    check(!memcmp(words, flat, 32), "a T#", 0);
    check(gcn_image_bindings(image, words) == 1, "one binding", 0);
    image->level_binding = GCN_LEVELS_ARRAY;
    check(gcn_image_bindings(image, words) == 5, "a binding for each level", 0);
    image->fixup = IR_FIXUP_CUBE_TO_ARRAY;
    gcn_image_sharp(image, flat, words);
    check(GCN_IMAGE_TYPE(words) == IR_IMAGE_2D_ARRAY && words[4] == (11 | 63u << 13),
          "a cube's faces", 0);
    check(gcn_image_view(words, 0) == IR_IMAGE_2D && gcn_image_view(words, 1) == IR_IMAGE_2D_ARRAY,
          "how it is seen", 0);
    image->fixup = IR_FIXUP_NONE;
    image->is_r128 = 1;
    gcn_image_sharp(image, flat, words);
    check(!memcmp(words, flat, 16) && words[4] == 63u << 13 && !words[5] && !words[7], "a short T#",
          0);
    image->is_r128 = 0;
    image->is_depth = 1;
    gcn_image_sharp(image, flat, words);
    check(!memcmp(words, flat, 32), "a depth T#", 0);
    flat[1] = IR_FORMAT_8_8_8_8 << 20;
    gcn_image_sharp(image, flat, words);
    check(!GCN_IMAGE_IS_THERE(words) && GCN_IMAGE_DATA_FORMAT(words) == IR_FORMAT_32,
          "colours where depth is wanted", 0);
    image->is_depth = 0;
    flat[3] &= 0x0FFFFFFFu;
    gcn_image_sharp(image, flat, words);
    check(!GCN_IMAGE_IS_THERE(words) && GCN_IMAGE_TYPE(words) == IR_IMAGE_2D &&
              GCN_IMAGE_DATA_FORMAT(words) == IR_FORMAT_8_8_8_8,
          "a T# that is none", 0);

    flat[0] = 0xFFFFFFFFu;
    flat[20] = 0;
    sampler->image_word_3 = 20;
    sampler->fixup = IR_FIXUP_NO_ANISO_ONE_LEVEL;
    gcn_sampler_sharp(sampler, flat, words);
    check(words[0] == 0xFFFFF1FFu && words[1] == flat[1], "one level: no anisotropy", 0);
    flat[20] = 1u << 16;
    gcn_sampler_sharp(sampler, flat, words);
    check(words[0] == 0xFFFFFFFFu, "levels: anisotropy", 0);
    sampler->fixup = IR_FIXUP_WRAP;
    gcn_sampler_sharp(sampler, flat, words);
    check(words[0] == 0xFFFFFE00u, "a sampler that wraps", 0);
    sampler->fixup = IR_FIXUP_LAST_TEXEL;
    gcn_sampler_sharp(sampler, flat, words);
    check(words[0] == 0xFFFFFE12u, "a sampler that clamps", 0);
    sampler->fixup = IR_FIXUP_NO_ANISO;
    gcn_sampler_sharp(sampler, flat, words);
    check(words[0] == 0xFFF8F1FFu, "a sampler without anisotropy", 0);
}

/* --- The key --- */

static void test_buffer_key(void) {
    /* A record of 16 bytes, of four floats, 256 of them */
    static const uint32_t sharp[4] = {0x1000, 16u << 16, 256, 0xFACu | 7u << 12 | 14u << 15};
    static gcn_stage_key_t kept;
    static gcn_stage_key_t now;
    uint32_t wanted[4];
    uint32_t i;

    begin();
    resources.buffer_count = 1;
    for (i = 0; i < 4; i++) {
        buffers[0].sharp.offsets[i] = (uint16_t)i;
    }
    memcpy(flat, sharp, sizeof(sharp));
    /* As a constant buffer nothing but its memory counts */
    memset(wanted, 0, sizeof(wanted));
    check_bits(wanted, 4, "a constant buffer");
    /* Raw: swizzled or not, and the thread added */
    buffers[0].depends_on = GCN_DEPENDS_ON_LAYOUT;
    wanted[1] = 1u << 31;
    wanted[3] = 1u << 23;
    check_bits(wanted, 4, "a raw buffer");
    buffers[0].depends_on |= GCN_DEPENDS_ON_STRIDE;
    wanted[1] = 1u << 31 | 0x3FFFu << 16;
    check_bits(wanted, 4, "an indexed buffer");
    flat[1] |= 1u << 31;
    wanted[3] = 1u << 23 | 15u << 19;
    check_bits(wanted, 4, "a swizzled buffer");
    flat[1] = sharp[1];
    buffers[0].depends_on = GCN_DEPENDS_ON_LAYOUT;
    flat[3] |= 1u << 23;
    wanted[3] = 1u << 23;
    check_bits(wanted, 4, "a raw buffer that adds the thread");
    flat[3] = sharp[3];
    buffers[0].is_formatted = 1;
    buffers[0].depends_on = GCN_DEPENDS_ON_LAYOUT | GCN_DEPENDS_ON_STRIDE | GCN_DEPENDS_ON_FORMAT;
    /* (bit 14 makes 7, a float, a 3, and so on: each is another format) */
    wanted[3] = 1u << 23 | 0x7FFFFu;
    check_bits(wanted, 4, "a formatted buffer");
    /* Memory the threads share, for one that is written */
    buffers[0].depends_on = 0;
    flat[3] = sharp[3] | 3u << 27;
    memset(wanted, 0, sizeof(wanted));
    check_bits(wanted, 4, "shared memory that is read");
    buffers[0].is_written = 1;
    wanted[3] = 7u << 27;
    check_bits(wanted, 4, "shared memory that is written");
    /* One without records is served by any code; code made without them serves none with */
    make_key(&kept);
    flat[2] = 0;
    make_key(&now);
    check(gcn_key_does_for(&kept, &now) && !gcn_key_does_for(&now, &kept), "no records", 0);
    /* The emulator's own have nothing to tell */
    buffers[0] = gcn_own_buffer(GCN_BUFFER_USER_DATA, IR_VALUE_U32, 0);
    flat[2] = sharp[2];
    make_key(&now);
    check(now.words[now.word_count - 1] == 0, "a buffer of the emulator's", 0);
}

static void test_image_key(void) {
    static const uint32_t sharp[8] = {0x2000, 10u << 20, 63 | 63u << 14,
                                      0xFACu | 4u << 16 | 9u << 28, 63u << 13};
    uint32_t wanted[8];
    uint32_t i;

    begin();
    resources.image_count = 1;
    for (i = 0; i < 8; i++) {
        images[0].sharp.offsets[i] = (uint16_t)i;
    }
    memcpy(flat, sharp, sizeof(sharp));
    /* Read: its kind, and the type of its numbers. A bit away from 2D are a line, a cube, none
     * and an array, which is the same to a shader that knows no arrays. A bit away from UNORM
     * are SNORM and 8, floats as well, and USCALED and UINT. A bit away from 8_8_8_8 are 32_32
     * and 32_32_32_32, whose UNORM are whole numbers to the host. */
    memset(wanted, 0, sizeof(wanted));
    wanted[1] = 1u << 20 | 1u << 22 | 1u << 27 | 1u << 28;
    wanted[3] = 1u << 28 | 1u << 29;
    check_bits(wanted, 8, "an image");
    images[0].is_array = 1;
    wanted[3] |= 1u << 30;
    check_bits(wanted, 8, "an array");
    /* Written: its swizzle as well, which 10_10_10_2 and 16, a bit away too, have in other
     * places */
    images[0].is_written = 1;
    wanted[1] |= 1u << 21 | 1u << 23;
    wanted[3] |= 0xFFFu;
    check_bits(wanted, 8, "an image that is written");
    images[0].level_binding = GCN_LEVELS_ARRAY;
    wanted[3] |= 0xFFu << 12;
    check_bits(wanted, 8, "its levels");
    /* Unsigned numbers are not signed ones */
    images[0].is_written = 0;
    images[0].level_binding = GCN_LEVELS_AS_THEY_ARE;
    flat[1] = 10u << 20 | 4u << 26;
    /* (0, 6 and 12, which is no format, are other types, or need a conversion) */
    wanted[1] = 15u << 26;
    wanted[3] = 7u << 28;
    check_bits(wanted, 8, "whole numbers");
    /* Atomics are told the format, unless they are on the texels' bits */
    images[0].is_atomic = 1;
    wanted[1] = 0x3FFu << 20;
    check_bits(wanted, 8, "atomics");
    images[0].is_atomic_on_bits = 1;
    /* (8, 11 and 14 a step away: 8 is of 32 bits too, 2 and 42 are not) */
    wanted[1] = 15u << 26 | 1u << 20 | 1u << 22 | 1u << 23 | 1u << 24 | 1u << 25;
    check_bits(wanted, 8, "atomics on bits");
}

static void test_other_keys(void) {
    static gcn_stage_key_t kept;
    static gcn_stage_key_t now;
    static uint32_t wanted[8];
    uint32_t i;

    /* A sampler: whether its coordinates count texels, and whether it takes colours for sRGB */
    begin();
    resources.sampler_count = 2;
    for (i = 0; i < 4; i++) {
        samplers[1].sharp.offsets[i] = (uint16_t)i;
        samplers[0].sharp.offsets[i] = (uint16_t)(40 + i);
    }
    wanted[0] = 1u << 15 | 1u << 20;
    check_bits(wanted, 4, "a sampler");
    flat[0] = 1u << 15;
    make_key(&kept);
    flat[0] = 0;
    flat[40] = 1u << 20;
    make_key(&now);
    flat[40] = 0;
    check(!gcn_key_does_for(&kept, &now), "one sampler for another", 0);
    /* That an image is sRGB counts only with such a sampler */
    resources.image_count = 1;
    for (i = 0; i < 8; i++) {
        images[0].sharp.offsets[i] = (uint16_t)(8 + i);
    }
    flat[8] = 0x2000;
    flat[9] = 10u << 20;
    flat[11] = 0xFACu | 9u << 28;
    make_key(&kept);
    flat[9] |= 9u << 26;
    make_key(&now);
    check(gcn_key_does_for(&kept, &now), "sRGB is the view's", 0);
    flat[40] = 1u << 20;
    make_key(&now);
    flat[9] = 10u << 20;
    make_key(&kept);
    check(!gcn_key_does_for(&kept, &now), "sRGB for such a sampler", 0);
    /* An image where a table of samples was, and the other way round */
    flat[40] = 0;
    make_key(&kept);
    flat[9] = 46u << 20;
    make_key(&now);
    check(!gcn_key_does_for(&kept, &now), "a table of samples for an image", 0);
    begin();
    resources.fmask_count = 1;
    flat[0] = 0x3000;
    flat[1] = 46u << 20;
    flat[2] = 63 | 31u << 14;
    make_key(&kept);
    flat[2] = 0;
    make_key(&now);
    check(gcn_key_does_for(&kept, &now), "the size of a table nobody asks for", 0);
    flat[1] = 10u << 20;
    make_key(&now);
    check(!gcn_key_does_for(&kept, &now), "an image for a table of samples", 0);
    flat[1] = 46u << 20;
    fmasks[0].is_measured = 1;
    wanted[0] = 0;
    /* (47, 44, 42, 38, 62 and 14: some of them are no such table) */
    wanted[1] = 1u << 22 | 1u << 23 | 1u << 24 | 1u << 25;
    wanted[2] = 0xFFFFFFFu;
    check_bits(wanted, 3, "a table of samples");

    /* Vertex attributes, with records or without */
    begin();
    flat[1] = 16u << 16;
    flat[3] = 0xFACu | 4u << 12 | 14u << 15;
    gcn_key_begin(&kept, 0, 0);
    gcn_key_add_attribute(&kept, flat, 1);
    gcn_key_add_resources(&kept, &resources, flat, 0);
    for (i = 0; i < 128; i++) {
        const int is_format = i >= 96 && i < 96 + 19;
        /* 32_32_32_32 as whole numbers: 15, 12, 10 and 6 are too, in the same order */
        const int is_same = i >= 96 + 15;

        flat[i / 32] ^= (uint32_t)1 << i % 32;
        gcn_key_begin(&now, 5, 6);
        gcn_key_add_attribute(&now, flat, 1);
        gcn_key_add_resources(&now, &resources, flat, 0);
        flat[i / 32] ^= (uint32_t)1 << i % 32;
        check(gcn_key_does_for(&kept, &now) == !(is_format && !is_same), "an attribute", i);
    }
    gcn_key_begin(&now, 0, 0);
    gcn_key_add_attribute(&now, flat, 2);
    gcn_key_add_resources(&now, &resources, flat, 0);
    check(!gcn_key_does_for(&kept, &now), "how many instances have it", 0);
    gcn_key_begin(&now, 0, 0);
    gcn_key_add_resources(&now, &resources, flat, 0);
    check(!gcn_key_does_for(&kept, &now) && !gcn_key_does_for(&now, &kept), "none of them", 0);

    /* Where the bindings start is of no interest without any (above), and is with one */
    resources.sampler_count = 1;
    make_key(&kept);
    make_key(&now);
    now.start_unified++;
    check(!gcn_key_does_for(&kept, &now), "where the bindings start", 0);
    now.start_unified--;
    now.start_buffer++;
    check(!gcn_key_does_for(&kept, &now), "where the buffers start", 0);

    /* Read back from a file */
    resources.buffer_count = GCN_BUFFERS_MAX;
    resources.image_count = GCN_IMAGES_MAX;
    resources.fmask_count = GCN_FMASKS_MAX;
    gcn_key_begin(&kept, 0, 0);
    for (i = 0; i < GCN_FETCH_ATTRIBUTES_MAX; i++) {
        gcn_key_add_attribute(&kept, flat, i);
    }
    gcn_key_add_resources(&kept, &resources, flat, 0);
    check(gcn_key_size(&kept) == sizeof(kept) && gcn_key_is_whole(&kept, sizeof(kept)),
          "the largest key", 0);
    check(!gcn_key_is_whole(&kept, sizeof(kept) - 8) && !gcn_key_is_whole(&kept, 8), "half a key",
          0);
    kept.word_count = 0xFFFFFFFFu;
    check(!gcn_key_is_whole(&kept, 8), "no key", 0);
}

/* --- Bindings --- */

static ir_sharp_t sharps[128][2];
static ir_resource_t uses[128];
static uint32_t use_count;

/* An instruction whose descriptor's words are constants made from @from */
static ir_inst_t* use(uint32_t op, uint32_t access, uint64_t flags, const uint32_t* words,
                      uint32_t sampler) {
    ir_resource_t* const it = &uses[use_count];
    ir_sharp_t* const its = sharps[use_count];
    ir_inst_t* operands;
    uint32_t i;

    memset(it, 0, sizeof(*it));
    memset(its, 0, sizeof(sharps[0]));
    its[0].word_count = access & IR_ACCESS_IMAGE ? 8 : 4;
    memcpy(its[0].constants, words, its[0].word_count * 4);
    its[1].word_count = 4;
    its[1].constants[0] = sampler;
    operands = ir_block_insert(&block, &block.inst_list,
                               op == DXIL_IR_OP_ImageSampleRaw ? DXIL_IR_OP_CompositeConstructF32x4
                                                               : DXIL_IR_OP_CompositeConstructU32x4,
                               4);
    for (i = 0; i < 4; i++) {
        ir_arg_init(&operands->args[i],
                    op == DXIL_IR_OP_ImageSampleRaw ? IR_VALUE_F32 : IR_VALUE_U32, 0);
    }
    it->user = ir_block_insert(&block, &block.inst_list, op, ir_op_operand_count(op));
    for (i = 0; i < it->user->num_args; i++) {
        ir_arg_init(&it->user->args[i], IR_VALUE_NONE, 0);
    }
    ir_inst_set_arg(it->user, 0, IR_VALUE_U32, 0);
    ir_inst_set_arg(it->user, 1, IR_VALUE_INST, ir_value_of(operands).value_bits);
    for (i = 2; op == DXIL_IR_OP_ImageSampleRaw && i < 5; i++) {
        ir_inst_set_arg(it->user, i, IR_VALUE_INST, ir_value_of(operands).value_bits);
    }
    it->user->flags = flags;
    it->access = access;
    it->sharp_count = sampler ? 2 : 1;
    it->sharps = its;
    if (use_count) {
        uses[use_count - 1].next = it;
    }
    use_count++;
    return it->user;
}

static void test_bindings(void) {
    static const uint32_t vsharp[4] = {0x1000, 16u << 16, 256, 0xFACu | 7u << 12 | 14u << 15};
    static const uint32_t tsharp[8] = {0x2000, 10u << 20, 63 | 63u << 14, 0xFACu | 9u << 28};
    uint32_t other[8];
    gcn_binding_info_t info;
    ir_inst_t* insts[40];
    uint32_t i;

    memset(&info, 0, sizeof(info));
    info.flat = flat;
    info.is_pixel = 1;
    begin();
    use_count = 0;
    memcpy(other, vsharp, sizeof(vsharp));
    other[0] = 0x9000;
    insts[0] = use(DXIL_IR_OP_LoadBufferU32, IR_ACCESS_BUFFER, 0, vsharp, 0);
    insts[1] = use(DXIL_IR_OP_LoadBufferU32, IR_ACCESS_BUFFER, IR_BUFFER_INDEX, other, 0);
    insts[2] = use(DXIL_IR_OP_LoadBufferU16, IR_ACCESS_BUFFER, IR_BUFFER_INDEX, vsharp, 0);
    gcn_bind_resources(&resources, uses, &info);
    check(resources.buffer_count == 2 && insts[0]->args[0].value_bits == 0 &&
              insts[1]->args[0].value_bits == 1 && insts[2]->args[0].value_bits == 0,
          "one binding for the same buffer", resources.buffer_count);
    check(buffers[0].used_types == (IR_VALUE_U32 | IR_VALUE_U16) &&
              buffers[1].used_types == IR_VALUE_U32,
          "the types it is used as", 0);
    check(buffers[0].depends_on == (GCN_DEPENDS_ON_LAYOUT | GCN_DEPENDS_ON_STRIDE) &&
              !buffers[0].is_written && !buffers[0].is_formatted,
          "what its uses depend on", 0);

    /* A sampler that is read with levels of the reader's own and without has two bindings, and
     * the reads that do not care go with the first there is */
    begin();
    use_count = 0;
    insts[0] = use(DXIL_IR_OP_ImageSampleRaw, IR_ACCESS_IMAGE, IR_TEXTURE_FORCE_LEVEL_0, tsharp, 7);
    insts[1] = use(DXIL_IR_OP_ImageSampleRaw, IR_ACCESS_IMAGE, 0, tsharp, 7);
    insts[2] = use(DXIL_IR_OP_ImageSampleRaw, IR_ACCESS_IMAGE, IR_TEXTURE_HAS_LOD, tsharp, 7);
    insts[3] = use(DXIL_IR_OP_ImageSampleRaw, IR_ACCESS_IMAGE, IR_TEXTURE_FORCE_LEVEL_0, tsharp, 7);
    insts[4] = use(DXIL_IR_OP_ImageSampleRaw, IR_ACCESS_IMAGE, 0, tsharp, 8);
    gcn_bind_resources(&resources, uses, &info);
    check(resources.image_count == 1 && resources.sampler_count == 3, "samplers",
          resources.sampler_count);
    check(samplers[0].level_kind == GCN_LEVEL_AUTOMATIC &&
              samplers[1].level_kind == GCN_LEVEL_NAMED && !samplers[1].sharp.load_mask &&
              samplers[2].sharp.immediates[0] == 8,
          "how their levels are found", 0);
    /* With all bindings taken, one for both, and no bias for it */
    begin();
    use_count = 0;
    for (i = 0; i < GCN_SAMPLERS_MAX; i++) {
        use(DXIL_IR_OP_ImageSampleRaw, IR_ACCESS_IMAGE, 0, tsharp, i + 1);
    }
    use(DXIL_IR_OP_ImageSampleRaw, IR_ACCESS_IMAGE, IR_TEXTURE_HAS_LOD, tsharp, 5);
    gcn_bind_resources(&resources, uses, &info);
    check(resources.sampler_count == GCN_SAMPLERS_MAX &&
              samplers[4].level_kind == GCN_LEVEL_NAMED &&
              samplers[5].level_kind == GCN_LEVEL_AUTOMATIC,
          "no room for a sampler", 0);
    /* Outside of pixel shaders no level comes by itself */
    begin();
    use_count = 0;
    info.is_pixel = 0;
    use(DXIL_IR_OP_ImageSampleRaw, IR_ACCESS_IMAGE, 0, tsharp, 7);
    gcn_bind_resources(&resources, uses, &info);
    check(samplers[0].level_kind == GCN_LEVEL_ANY, "a level by itself", 0);

    /* Tables of samples are no images, and one more than there is room for is not kept */
    begin();
    use_count = 0;
    memcpy(other, tsharp, sizeof(tsharp));
    other[1] = 46u << 20;
    use(DXIL_IR_OP_ImageRead, IR_ACCESS_IMAGE, 0, other, 0);
    insts[0] = use(DXIL_IR_OP_ImageRead, IR_ACCESS_IMAGE, 0, tsharp, 0);
    gcn_bind_resources(&resources, uses, &info);
    check(resources.image_count == 1 && resources.fmask_count == 1 && !fmasks[0].is_measured &&
              fmasks[0].sharp_at == IR_FETCH_UNKNOWN,
          "a table of samples", 0);

    /* Written at a level: by its number if that is a constant, else an array of them all */
    begin();
    use_count = 0;
    insts[0] = use(DXIL_IR_OP_ImageRead, IR_ACCESS_IMAGE | IR_ACCESS_WRITES, IR_TEXTURE_HAS_LOD,
                   tsharp, 0);
    ir_inst_set_arg(insts[0], 2, IR_VALUE_U32, 3);
    ir_inst_set_arg(ir_arg_inst(&insts[0]->args[1]), 2, IR_VALUE_U32, 3);
    gcn_bind_resources(&resources, uses, &info);
    check(images[0].level_binding == GCN_LEVEL_CONSTANT && images[0].constant_level == 3,
          "a level named by a constant", images[0].constant_level);
}

int main(void) {
    memset(&pool, 0, sizeof(pool));
    test_formats();
    test_sharps();
    test_buffer_key();
    test_image_key();
    test_other_keys();
    test_bindings();
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("stage_key_test: %d failures\n", failures);
        return 1;
    }
    printf("stage_key_test: ok\n");
    return 0;
}
