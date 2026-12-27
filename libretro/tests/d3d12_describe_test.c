/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A draw as the Direct3D 12 renderer takes it, from the registers: a few by hand, and of many
 * random ones a sum of all that came out, which is that of the C++ this was before (compared with
 * it byte for byte). No device: the headers are what it needs. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/amdgpu/targets.h"
#include "video_core/renderer_d3d12/d3d12_describe.h"

#define REGISTERS 0xD000u
#define FORMAT_8_8_8_8 10u
#define TILED 14u /* in two dimensions, thin */

static int failures;
static void check(int ok, const char* what) {
    if (!ok) {
        failures++;
        fprintf(stderr, "d3d12_describe_test: FAILED: %s\n", what);
    }
}

static uint32_t* regs;
static uint32_t extents[8];
static d3d12_describe_from_t from;
static d3d12_describe_room_t room;
static d3d12_draw_t draw;
static gcn_info_t info;
static uint32_t flat[64];

static uint64_t half_there(uint64_t address, uint64_t size) {
    return address & 0x100u ? size / 2u : size;
}

static void read_counting(void* to, uint64_t address, uint64_t size) {
    float* const out = (float*)to;
    uint64_t i;
    for (i = 0; i < size / 4u; i++) {
        out[i] = (float)(address & 0xFFu) + (float)i;
    }
}

static const d3d12_describe_memory_t memory = {half_there, half_there, read_counting};

static void begin(void) {
    memset(regs, 0, REGISTERS * sizeof(*regs));
    memset(extents, 0, sizeof(extents));
    memset(&draw, 0, sizeof(draw));
    memset(&info, 0, sizeof(info));
    memset(flat, 0, sizeof(flat));
    from.regs = regs;
    from.color_extents = extents;
    from.depth_extent = 0;
    from.more_bias = -0.5f;
    from.is_pro = 0;
    from.memory = &memory;
    regs[AMDGPU_REG_COLOR_CONTROL] = 1u << 4;
    regs[AMDGPU_REG_PRIMITIVE_TYPE] = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    regs[AMDGPU_REG_POLYGON_CONTROL] = 0;
}

/* A target of 256 by 128, slices @first to @last of it */
static void color(uint32_t index, uint32_t first, uint32_t last, uint32_t samples) {
    uint32_t* const words = &regs[AMDGPU_REG_COLOR_BUFFERS + index * AMDGPU_COLOUR_WORDS];
    words[0] = 0x10000u * (index + 1u);
    words[1] = 256u / 8u - 1u;
    words[2] = 256u * 128u / 64u - 1u;
    words[3] = first | last << 13;
    words[4] = FORMAT_8_8_8_8 << 2;
    words[5] = TILED | samples << 15;
    regs[AMDGPU_REG_COLOR_TARGET_MASK] |= 15u << (index * 4u);
}

static void depth(uint32_t samples) {
    uint32_t* const words = &regs[AMDGPU_REG_DEPTH_BUFFER];
    words[0] = (uint32_t)LIVERPOOL_Z_32_FLOAT | samples << 2 | 2u << 20;
    words[1] = LIVERPOOL_STENCIL_FORMAT_8;
    words[2] = words[4] = 0x5000;
    words[3] = words[5] = 0x6000;
    words[6] = (256u / 8u - 1u) | (128u / 8u - 1u) << 11;
    words[7] = 256u * 128u / 64u - 1u;
}

static void targets(void) {
    amdgpu_graphics_key_t key;
    d3d12_texture_desc_t desc;
    begin();
    memset(&key, 0, sizeof(key));
    key.mrt_mask = 5;
    key.num_color_attachments = 3;
    key.num_samples = 1;
    key.write_masks[0] = 15;
    key.write_masks[2] = 7;
    color(0, 2, 5, 0);
    color(1, 0, 0, 0);
    color(2, 0, 0, 0);
    depth(0);
    extents[2] = 200u | 100u << 16;
    regs[AMDGPU_REG_DEPTH_CONTROL] = 2u | 4u;
    regs[AMDGPU_REG_DEPTH_RENDER_CONTROL] = 1;
    d3d12_describe_targets(&from, &key, &draw);
    check(draw.targets[0].address == 0x1000000u + 2u * 256u * 128u * 4u &&
              draw.targets[0].layers == 4 && draw.targets[0].layer_bytes == 256u * 128u * 4u &&
              draw.targets[0].width == 256 && draw.targets[0].height == 128,
          "some slices of a target");
    check(draw.targets[1].address == 0 && draw.key.target_count == 3 &&
              draw.targets[2].width == 200 && draw.targets[2].height == 100 &&
              draw.key.target_write_masks[2] == 7,
          "the targets that are written");
    check(draw.depth.address == 0x500000u && draw.depth.stencil_address == 0x600000u &&
              draw.key.depth_format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT &&
              draw.depth_clears == D3D12_DRAW_CLEAR_DEPTH && !(draw.key.depth_control & 4u),
          "a depth target that is cleared");
    memset(&desc, 0, sizeof(desc));
    check(d3d12_describe_target_memory(&from, 1, &desc) && desc.first_layer == 2 &&
              desc.image.depth_or_layers == 4 && desc.address == draw.targets[0].address &&
              desc.image.format == DXGI_FORMAT_R8G8B8A8_UNORM && desc.is_tiled,
          "and its memory");
    memset(&desc, 0, sizeof(desc));
    check(d3d12_describe_target_memory(&from, D3D12_DRAW_SLOT_DEPTH, &desc) &&
              desc.image.format == DXGI_FORMAT_R32_FLOAT && desc.image.width == 256,
          "and depth's");
    depth(2);
    memset(&desc, 0, sizeof(desc));
    check(!d3d12_describe_target_memory(&from, D3D12_DRAW_SLOT_DEPTH, &desc),
          "not that of several samples");
}

static void passes(void) {
    begin();
    regs[AMDGPU_REG_COLOR_CONTROL] = 3u << 4;
    check(d3d12_describe_pass(&from, &draw) == D3D12_DRAW_NOTHING, "nothing made one sample");
    color(0, 0, 0, 2);
    color(1, 0, 0, 0);
    check(d3d12_describe_pass(&from, &draw) == D3D12_DRAWN && draw.pass == D3D12_DRAW_PASS_RESOLVE,
          "samples made one");
    regs[AMDGPU_REG_COLOR_CONTROL] = 2u << 4;
    check(d3d12_describe_pass(&from, &draw) == D3D12_DRAWN && draw.pass == D3D12_DRAW_PASS_CLEAR &&
              draw.key.sample_count == 4,
          "a clear written out");
    regs[AMDGPU_REG_COLOR_CONTROL] = 1u << 4;
    regs[AMDGPU_REG_DEPTH_RENDER_CONTROL] = 8u | 3u << 8;
    depth(2);
    check(d3d12_describe_pass(&from, &draw) == D3D12_DRAWN &&
              draw.pass == D3D12_DRAW_PASS_DEPTH_TO_COLOUR && draw.pass_stencil &&
              draw.pass_sample == 3,
          "a sample of the stencil");
    regs[AMDGPU_REG_DEPTH_RENDER_CONTROL] = 0;
    regs[AMDGPU_REG_COLOR_CONTROL] = 0;
    regs[AMDGPU_REG_DEPTH_RENDER_OVERRIDE] = 1u << 27 | 1u << 29;
    regs[AMDGPU_REG_DEPTH_BUFFER + 4] = 0x7000;
    check(d3d12_describe_pass(&from, &draw) == D3D12_DRAWN &&
              draw.pass == D3D12_DRAW_PASS_DEPTH_COPY && draw.depth.address == 0x500000u &&
              draw.depth_to.address == 0x700000u,
          "depth copied");
    regs[AMDGPU_REG_DEPTH_RENDER_OVERRIDE] = 0;
    check(d3d12_describe_pass(&from, &draw) == D3D12_DRAWN && draw.pass == D3D12_DRAW_PASS_NONE,
          "a draw");
    regs[AMDGPU_REG_PRIMITIVE_TYPE] = LIVERPOOL_PRIMITIVE_NONE;
    check(d3d12_describe_pass(&from, &draw) == D3D12_DRAW_SPECIAL, "of no primitives");
}

static void stage(void) {
    d3d12_draw_stage_t is;
    begin();
    memset(&is, 0, sizeof(is));
    info.buffer_count = 2;
    info.buffers[0].sharp.offsets[0] = 0; /* four words from there on */
    info.buffers[1].buffer_kind = GCN_BUFFER_USER_DATA;
    flat[0] = 0x2100; /* of which there is half */
    flat[1] = 16u << 16;
    flat[2] = 10;
    info.image_count = 1;
    info.images[0].sharp.offsets[0] = 8;
    info.images[0].is_array = 1;
    info.images[0].is_written = 1;
    info.images[0].level_binding = GCN_LEVEL_CONSTANT;
    info.images[0].constant_level = 1;
    flat[8] = 0x30;
    flat[9] = FORMAT_8_8_8_8 << 20;
    flat[10] = 63u | 31u << 14;
    flat[11] = GCN_SELECTORS_IDENTITY | 1u << 12 | 5u << 16 | TILED << 20 |
               (uint32_t)IR_IMAGE_2D_ARRAY << 28;
    flat[12] = 5u | 63u << 13;
    flat[13] = 2u | 9u << 13;
    info.sampler_count = 1;
    info.samplers[0].sharp.offsets[0] = 16;
    info.samplers[0].level_kind = GCN_LEVEL_AUTOMATIC;
    flat[19] = 3u << 30 | 1u;
    regs[AMDGPU_REG_BORDER_COLORS] = 0x40;
    check(d3d12_describe_stage(&from, &room, 1, &info, flat, 64, &is), "a stage");
    check(is.buffers[0].data == (const void*)(uintptr_t)0x2100u && is.buffers[0].bytes == 80 &&
              is.buffers[1].data == flat && is.buffers[1].bytes == 256 && is.buffers[1].is_host,
          "its buffers");
    check(is.images[0].address == 0x3000 && is.images[0].first_mip == 2 &&
              is.images[0].mip_count == 5 && is.images[0].first_layer == 2 &&
              is.images[0].layer_count == 4 && is.images[0].width == 64 && !is.images[0].is_plain &&
              is.images[0].swizzle[0] == LIVERPOOL_SWIZZLE_RED,
          "its texture");
    check(is.samplers[0].more_bias == -0.5f && is.samplers[0].border[0] == 16.0f &&
              is.samplers[0].border[3] == 19.0f,
          "its sampler, with a border of its own");
    d3d12_describe_scale(&room, 1, &is);
    check(is.buffer_count == 3 && is.buffers[2].is_scale, "and one behind them");
}

static void rest(void) {
    float bias[5];
    begin();
    regs[AMDGPU_REG_POLYGON_CONTROL] = 1u << 11 | 1u << 12;
    regs[AMDGPU_REG_POLYGON_OFFSET_FORMAT] = 0xF0u; /* 16 bits, as the target has */
    draw.key.depth_format = DXGI_FORMAT_D16_UNORM;
    bias[0] = 0.0f;
    bias[1] = bias[3] = 32.0f;
    bias[2] = bias[4] = 2.5f;
    memcpy(&regs[AMDGPU_REG_POLYGON_OFFSETS], bias, sizeof(bias));
    regs[AMDGPU_REG_INDEX_COUNT] = 9;
    regs[AMDGPU_REG_INDEX_MOST] = 6;
    regs[AMDGPU_REG_INDEX_BASE] = 1;
    regs[AMDGPU_REG_INDEX_BASE + 1] = 0x1001;
    regs[AMDGPU_REG_PRIMITIVE_RESTART] = 1;
    regs[AMDGPU_REG_INDEX_OFFSET] = 3;
    d3d12_describe_rest(&from, 0, 0, &draw);
    check(draw.key.depth_bias == 2 && draw.key.depth_bias_slope == 2.0f,
          "a bias halfway goes to the even number");
    check(d3d12_describe_vertices(&from, &room, &info, flat, NULL, 0, &draw) &&
              draw.vertex_count == 9 && draw.instance_count == 1 && draw.vertex_offset == 3,
          "what is drawn");
    d3d12_describe_indices(&from, 2, 0, &draw);
    check(draw.indices == (const void*)(uintptr_t)(((uint64_t)1 << 32) + 0x1004u) &&
              draw.index_size == 2 && draw.vertex_count == 6 &&
              draw.key.strip_cut == D3D12_PIPELINE_STRIP_CUT_16,
          "no more indices than there are");
}

static uint32_t seed = 4242;
static uint32_t any(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static uint32_t sum = 2166136261u;
static void add(const void* data, size_t size) {
    const uint8_t* const bytes = (const uint8_t*)data;
    size_t i;
    for (i = 0; i < size; i++) {
        sum = (sum ^ bytes[i]) * 16777619u;
    }
}

static void many(void) {
    static const uint32_t slots[3] = {1, 4, D3D12_DRAW_SLOT_DEPTH};
    uint32_t round;
    begin();
    for (round = 0; round < 3000; round++) {
        amdgpu_graphics_key_t key;
        amdgpu_key_host_t host;
        d3d12_texture_desc_t desc;
        uint32_t words[8];
        uint32_t i;
        for (i = 0xA000; i < 0xA400; i++) {
            /* (no floats: what is worked out from any would be the compiler's) */
            regs[i] =
                (i >= AMDGPU_REG_VIEWPORTS && i < AMDGPU_REG_CLIP_PLANES) ||
                        (i >= AMDGPU_REG_POLYGON_OFFSETS && i < AMDGPU_REG_POLYGON_OFFSETS + 5)
                    ? 0
                    : any();
        }
        regs[AMDGPU_REG_PRIMITIVE_TYPE] = any() % 24u;
        if (round & 3u) {
            regs[AMDGPU_REG_COLOR_CONTROL] = 1u << 4;
        }
        regs[AMDGPU_REG_DEPTH_VIEW] = (any() & 3u) | (any() & 7u) << 13;
        extents[any() & 7u] = any() & 1u ? 0 : 1280u | 720u << 16;
        from.depth_extent = extents[0];
        from.is_pro = (int)(any() & 1u);
        memset(&draw, 0, sizeof(draw));
        memset(&host, 0, sizeof(host));
        info.mrt_mask = (uint8_t)any();
        amdgpu_graphics_key_begin(regs, &key);
        (void)amdgpu_graphics_key_end(regs, &host, &info, &key);
        if (d3d12_describe_pass(&from, &draw) == D3D12_DRAWN && draw.pass == D3D12_DRAW_PASS_NONE) {
            d3d12_describe_targets(&from, &key, &draw);
            d3d12_describe_rest(&from, (int)(any() & 1u), 0, &draw);
        }
        for (i = 0; i < 8; i++) {
            /* (a clear of any bits is not one number everywhere either) */
            memset(draw.targets[i].clear_colour, 0, sizeof(draw.targets[i].clear_colour));
        }
        add(&draw, sizeof(draw));
        for (i = 0; i < 3; i++) {
            memset(&desc, 0, sizeof(desc));
            if (d3d12_describe_target_memory(&from, slots[i], &desc)) {
                add(&desc, sizeof(desc));
            }
        }
        for (i = 0; i < 8; i++) {
            words[i] = any();
        }
        words[2] &= 255u | 255u << 14;
        words[3] = (words[3] & ~(8u << 16)) | 1u << 31;
        words[4] = (words[4] & 7u) | (any() & 511u) << 13;
        memset(&desc, 0, sizeof(desc));
        if (d3d12_describe_texture(words, from.is_pro, &desc)) {
            add(&desc, sizeof(desc));
        }
    }
    check(sum == 0xfd465fa7u, "many as they were");
    if (sum != 0xfd465fa7u) {
        fprintf(stderr, "d3d12_describe_test: the sum is 0x%08x\n", (unsigned)sum);
    }
}

int main(void) {
    regs = (uint32_t*)calloc(REGISTERS, sizeof(*regs));
    if (!regs) {
        return 1;
    }
    targets();
    passes();
    stage();
    rest();
    many();
    free(regs);
    if (!failures) {
        printf("d3d12_describe_test: ok\n");
    }
    return failures != 0;
}
