/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The emulated GPU's registers as Direct3D 12 says them (liverpool_to_d3d12.c): every table
 * walked, and a sampler, a target's blend, the depth and stencil test and the rasterizer's
 * state built from register words made here bit by bit. No device: the values are compared
 * with Direct3D 12's own, by name where vkd3d's headers have the name and by number where
 * they do not. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("liverpool_to_d3d12_test: %s\n", what);
        failures++;
    }
}

static DXGI_FORMAT surface(uint32_t data_format, uint32_t number_format) {
    liverpool_d3d12_format_t format;
    liverpool_d3d12_surface_format(data_format, number_format, &format);
    return format.format;
}

static void test_tables(void) {
    static const uint8_t compares[8] = {1, 2, 3, 4, 5, 6, 7, 8}; /* never ... always */
    /* The register's values 0x00, 0x11 ... 0xff as Direct3D 12's numbers */
    static const uint8_t logic[16] = {0, 9, 13, 3, 12, 5, 10, 7, 6, 11, 4, 15, 2, 14, 8, 1};
    int rewrite = -1;
    int everything = -1;
    int wants = 0;
    uint32_t i;
    for (i = 0; i < 8; i++) {
        check((uint32_t)liverpool_d3d12_compare(i) == compares[i], "a comparison");
    }
    check(liverpool_d3d12_compare(LIVERPOOL_COMPARE_LESS_EQUAL) ==
                  D3D12_COMPARISON_FUNC_LESS_EQUAL &&
              liverpool_d3d12_compare(LIVERPOOL_COMPARE_ALWAYS) == D3D12_COMPARISON_FUNC_ALWAYS,
          "comparisons by name");
    check(liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_KEEP) == D3D12_STENCIL_OP_KEEP &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_ZERO) == D3D12_STENCIL_OP_ZERO &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_REPLACE_TEST) ==
                  D3D12_STENCIL_OP_REPLACE &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_REPLACE_OP) ==
                  D3D12_STENCIL_OP_REPLACE &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_ONES) == D3D12_STENCIL_OP_REPLACE &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_ADD_CLAMP) ==
                  D3D12_STENCIL_OP_INCR_SAT &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_SUB_CLAMP) ==
                  D3D12_STENCIL_OP_DECR_SAT &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_ADD_WRAP) == D3D12_STENCIL_OP_INCR &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_SUB_WRAP) == D3D12_STENCIL_OP_DECR &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_INVERT) == D3D12_STENCIL_OP_INVERT &&
              liverpool_d3d12_stencil_op(LIVERPOOL_STENCIL_XNOR) == D3D12_STENCIL_OP_KEEP,
          "the stencil's operations");

    check(liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_TRIANGLE_LIST, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
              rewrite == LIVERPOOL_D3D12_REWRITE_NONE,
          "a triangle list as it is");
    check(liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_TRIANGLE_FAN, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
              rewrite == LIVERPOOL_D3D12_REWRITE_FAN &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_POLYGON, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
              rewrite == LIVERPOOL_D3D12_REWRITE_FAN,
          "a fan and a polygon as a list, indexed anew");
    check(liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_QUAD_LIST, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
              rewrite == LIVERPOOL_D3D12_REWRITE_QUAD_LIST &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_RECT_LIST, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
              rewrite == LIVERPOOL_D3D12_REWRITE_RECT_LIST &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_LINE_LOOP, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_LINESTRIP &&
              rewrite == LIVERPOOL_D3D12_REWRITE_LINE_LOOP,
          "quads, rectangles and closed lines");
    check(liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_QUAD_STRIP, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP &&
              rewrite == LIVERPOOL_D3D12_REWRITE_NONE &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_POINT_LIST, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_POINTLIST,
          "strips, adjacency and points");
    check((uint32_t)liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_PATCH, 3, &rewrite) == 35 &&
              (uint32_t)liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_PATCH, 32, &rewrite) == 64 &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_PATCH, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_UNDEFINED &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_PATCH, 33, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_UNDEFINED &&
              liverpool_d3d12_topology(LIVERPOOL_PRIMITIVE_NONE, 0, &rewrite) ==
                  D3D_PRIMITIVE_TOPOLOGY_UNDEFINED &&
              liverpool_d3d12_topology(7, 0, &rewrite) == D3D_PRIMITIVE_TOPOLOGY_UNDEFINED,
          "patches by their control points, and no topology for no primitive");
    check(liverpool_d3d12_topology_type(LIVERPOOL_PRIMITIVE_POINT_LIST) ==
                  D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT &&
              liverpool_d3d12_topology_type(LIVERPOOL_PRIMITIVE_LINE_LOOP) ==
                  D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE &&
              liverpool_d3d12_topology_type(LIVERPOOL_PRIMITIVE_RECT_LIST) ==
                  D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE &&
              liverpool_d3d12_topology_type(LIVERPOOL_PRIMITIVE_POLYGON) ==
                  D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE &&
              liverpool_d3d12_topology_type(LIVERPOOL_PRIMITIVE_PATCH) ==
                  D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH &&
              liverpool_d3d12_topology_type(LIVERPOOL_PRIMITIVE_NONE) ==
                  D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED,
          "the kind of primitive a pipeline is for");
    check(liverpool_d3d12_primitive_culled(LIVERPOOL_PRIMITIVE_QUAD_LIST) &&
              liverpool_d3d12_primitive_culled(LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP) &&
              !liverpool_d3d12_primitive_culled(LIVERPOOL_PRIMITIVE_RECT_LIST) &&
              !liverpool_d3d12_primitive_culled(LIVERPOOL_PRIMITIVE_LINE_LIST),
          "which primitives have a face to cull");

    check(liverpool_d3d12_fill_mode(LIVERPOOL_POLYGON_FILL) == D3D12_FILL_MODE_SOLID &&
              liverpool_d3d12_fill_mode(LIVERPOOL_POLYGON_LINE) == D3D12_FILL_MODE_WIREFRAME &&
              liverpool_d3d12_fill_mode(LIVERPOOL_POLYGON_POINT) == D3D12_FILL_MODE_WIREFRAME,
          "fill modes");
    check(liverpool_d3d12_cull_mode(LIVERPOOL_CULL_BACK, &everything) == D3D12_CULL_MODE_BACK &&
              !everything &&
              liverpool_d3d12_cull_mode(LIVERPOOL_CULL_FRONT, &everything) ==
                  D3D12_CULL_MODE_FRONT &&
              liverpool_d3d12_cull_mode(LIVERPOOL_CULL_NONE, &everything) ==
                  D3D12_CULL_MODE_NONE &&
              !everything,
          "cull modes");
    check(liverpool_d3d12_cull_mode(LIVERPOOL_CULL_FRONT_AND_BACK, &everything) ==
                  D3D12_CULL_MODE_NONE &&
              everything,
          "both faces culled is said, there being no mode for it");

    check(liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_ZERO, 0, 0, NULL) == D3D12_BLEND_ZERO &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_ONE, 1, 0, NULL) == D3D12_BLEND_ONE &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_SRC_COLOR, 0, 0, NULL) ==
                  D3D12_BLEND_SRC_COLOR &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_ONE_MINUS_DST_COLOR, 0, 0, NULL) ==
                  D3D12_BLEND_INV_DEST_COLOR &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_SRC_ALPHA_SATURATE, 0, 0, NULL) ==
                  D3D12_BLEND_SRC_ALPHA_SAT &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_COLOR, 0, 0,
                                           NULL) == D3D12_BLEND_INV_BLEND_FACTOR &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_INV_SRC1_COLOR, 0, 0, NULL) ==
                  D3D12_BLEND_INV_SRC1_COLOR,
          "blend factors in the colour's place");
    check(liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_SRC_COLOR, 1, 0, NULL) ==
                  D3D12_BLEND_SRC_ALPHA &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_ONE_MINUS_SRC_COLOR, 1, 0, NULL) ==
                  D3D12_BLEND_INV_SRC_ALPHA &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_DST_COLOR, 1, 0, NULL) ==
                  D3D12_BLEND_DEST_ALPHA &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_ONE_MINUS_DST_COLOR, 1, 0, NULL) ==
                  D3D12_BLEND_INV_DEST_ALPHA &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_SRC1_COLOR, 1, 0, NULL) ==
                  D3D12_BLEND_SRC1_ALPHA &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_INV_SRC1_COLOR, 1, 0, NULL) ==
                  D3D12_BLEND_INV_SRC1_ALPHA &&
              liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_SRC_ALPHA_SATURATE, 1, 0, NULL) ==
                  D3D12_BLEND_ONE,
          "in the alpha's place a colour factor is that colour's alpha");
    check((uint32_t)liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_CONSTANT_ALPHA, 0, 1, &wants) ==
                  20 &&
              (uint32_t)liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA, 0,
                                                     1, &wants) == 21 &&
              !wants,
          "the constant's alpha as a colour factor, where the device has it");
    check(liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_CONSTANT_ALPHA, 0, 0, &wants) ==
                  D3D12_BLEND_BLEND_FACTOR &&
              wants,
          "and where it has not: the constant, to be set to its alpha");
    wants = 0;
    check(liverpool_d3d12_blend_factor(LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA, 1, 0, &wants) ==
                  D3D12_BLEND_INV_BLEND_FACTOR &&
              !wants,
          "in the alpha's place the constant is its alpha already");
    check(liverpool_d3d12_blend_factor_is_dual_source(LIVERPOOL_BLEND_SRC1_ALPHA) &&
              liverpool_d3d12_blend_factor_is_dual_source(LIVERPOOL_BLEND_INV_SRC1_COLOR) &&
              !liverpool_d3d12_blend_factor_is_dual_source(LIVERPOOL_BLEND_SRC_ALPHA),
          "which factors read the second colour");
    check(liverpool_d3d12_blend_op(LIVERPOOL_BLEND_FUNC_ADD) == D3D12_BLEND_OP_ADD &&
              liverpool_d3d12_blend_op(LIVERPOOL_BLEND_FUNC_SUBTRACT) ==
                  D3D12_BLEND_OP_SUBTRACT &&
              liverpool_d3d12_blend_op(LIVERPOOL_BLEND_FUNC_REVERSE_SUBTRACT) ==
                  D3D12_BLEND_OP_REV_SUBTRACT &&
              liverpool_d3d12_blend_op(LIVERPOOL_BLEND_FUNC_MIN) == D3D12_BLEND_OP_MIN &&
              liverpool_d3d12_blend_op(LIVERPOOL_BLEND_FUNC_MAX) == D3D12_BLEND_OP_MAX,
          "blend operations");
    for (i = 0; i < 16; i++) {
        check((uint32_t)liverpool_d3d12_logic_op(i * 0x11u) == logic[i], "a logic operation");
    }
    check(liverpool_d3d12_logic_op(LIVERPOOL_LOGIC_COPY) == D3D12_LOGIC_OP_COPY &&
              liverpool_d3d12_logic_op(LIVERPOOL_LOGIC_NOOP) == D3D12_LOGIC_OP_NOOP &&
              liverpool_d3d12_logic_op(LIVERPOOL_LOGIC_CLEAR) == D3D12_LOGIC_OP_CLEAR &&
              liverpool_d3d12_logic_op(LIVERPOOL_LOGIC_SET) == D3D12_LOGIC_OP_SET &&
              liverpool_d3d12_logic_op(LIVERPOOL_LOGIC_COPY_INVERTED) ==
                  D3D12_LOGIC_OP_COPY_INVERTED &&
              liverpool_d3d12_logic_op(LIVERPOOL_LOGIC_BRUSH_XOR) ==
                  liverpool_d3d12_logic_op(LIVERPOOL_LOGIC_XOR),
          "logic operations by name, and the brush's xor as the plain one");
    check(liverpool_d3d12_address_mode(LIVERPOOL_CLAMP_WRAP) == D3D12_TEXTURE_ADDRESS_MODE_WRAP &&
              liverpool_d3d12_address_mode(LIVERPOOL_CLAMP_MIRROR) ==
                  D3D12_TEXTURE_ADDRESS_MODE_MIRROR &&
              liverpool_d3d12_address_mode(LIVERPOOL_CLAMP_LAST_TEXEL) ==
                  D3D12_TEXTURE_ADDRESS_MODE_CLAMP &&
              liverpool_d3d12_address_mode(LIVERPOOL_CLAMP_MIRROR_ONCE_LAST_TEXEL) ==
                  D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE &&
              liverpool_d3d12_address_mode(LIVERPOOL_CLAMP_MIRROR_ONCE_BORDER) ==
                  D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE &&
              liverpool_d3d12_address_mode(LIVERPOOL_CLAMP_HALF_BORDER) ==
                  D3D12_TEXTURE_ADDRESS_MODE_BORDER &&
              liverpool_d3d12_address_mode(LIVERPOOL_CLAMP_BORDER) ==
                  D3D12_TEXTURE_ADDRESS_MODE_BORDER,
          "address modes");
}

static void test_formats(void) {
    static const uint8_t straight[4] = {LIVERPOOL_SWIZZLE_RED, LIVERPOOL_SWIZZLE_GREEN,
                                        LIVERPOOL_SWIZZLE_BLUE, LIVERPOOL_SWIZZLE_ALPHA};
    static const uint8_t mixed[4] = {LIVERPOOL_SWIZZLE_BLUE, LIVERPOOL_SWIZZLE_ZERO,
                                     LIVERPOOL_SWIZZLE_ONE, LIVERPOOL_SWIZZLE_RED};
    static const uint8_t reserved[4] = {2, 3, LIVERPOOL_SWIZZLE_GREEN, LIVERPOOL_SWIZZLE_ALPHA};
    liverpool_d3d12_format_t format;
    uint32_t data;
    uint32_t number;
    uint32_t found = 0;
    for (data = 0; data < LIVERPOOL_FORMAT_COUNT; data++) {
        for (number = 0; number < LIVERPOOL_NUMBER_COUNT; number++) {
            const int has = liverpool_d3d12_surface_format(data, number, &format);
            check(has == (format.format != DXGI_FORMAT_UNKNOWN), "a format or none, said twice");
            if (has) {
                const DXGI_FORMAT typeless = liverpool_d3d12_typeless_format(format.format);
                found++;
                check(typeless != DXGI_FORMAT_UNKNOWN, "a resource format for every format");
                check(format.swizzled == (data == LIVERPOOL_FORMAT_4_4_4_4),
                      "one format has its components in another order");
                check(liverpool_d3d12_surface_format_or_near(data, number) == format.format,
                      "the nearest format to one there is, is itself");
            }
        }
    }
    check(found == 62, "as many formats as the table has");
    check(surface(LIVERPOOL_FORMAT_8_8_8_8, LIVERPOOL_NUMBER_SRGB) ==
                  DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
              surface(LIVERPOOL_FORMAT_16_16_16_16, LIVERPOOL_NUMBER_FLOAT) ==
                  DXGI_FORMAT_R16G16B16A16_FLOAT &&
              surface(LIVERPOOL_FORMAT_16_16_16_16, LIVERPOOL_NUMBER_SNORM_NZ) ==
                  DXGI_FORMAT_R16G16B16A16_SNORM &&
              surface(LIVERPOOL_FORMAT_32_32_32, LIVERPOOL_NUMBER_FLOAT) ==
                  DXGI_FORMAT_R32G32B32_FLOAT &&
              surface(LIVERPOOL_FORMAT_BC6, LIVERPOOL_NUMBER_SNORM) == DXGI_FORMAT_BC6H_SF16 &&
              surface(LIVERPOOL_FORMAT_BC7, LIVERPOOL_NUMBER_SRGB) == DXGI_FORMAT_BC7_UNORM_SRGB,
          "formats that have the same name in both");
    check(surface(LIVERPOOL_FORMAT_10_11_11, LIVERPOOL_NUMBER_FLOAT) ==
                  DXGI_FORMAT_R11G11B10_FLOAT &&
              surface(LIVERPOOL_FORMAT_2_10_10_10, LIVERPOOL_NUMBER_UNORM) ==
                  DXGI_FORMAT_R10G10B10A2_UNORM &&
              surface(LIVERPOOL_FORMAT_5_9_9_9, LIVERPOOL_NUMBER_FLOAT) ==
                  DXGI_FORMAT_R9G9B9E5_SHAREDEXP &&
              surface(LIVERPOOL_FORMAT_5_6_5, LIVERPOOL_NUMBER_UNORM) ==
                  DXGI_FORMAT_B5G6R5_UNORM &&
              surface(LIVERPOOL_FORMAT_1_5_5_5, LIVERPOOL_NUMBER_UNORM) ==
                  DXGI_FORMAT_B5G5R5A1_UNORM,
          "packed formats, which DXGI names from the low bits up");
    check(surface(LIVERPOOL_FORMAT_8, LIVERPOOL_NUMBER_SRGB) == DXGI_FORMAT_UNKNOWN &&
              surface(LIVERPOOL_FORMAT_8_8, LIVERPOOL_NUMBER_SRGB) == DXGI_FORMAT_UNKNOWN &&
              surface(LIVERPOOL_FORMAT_2_10_10_10, LIVERPOOL_NUMBER_SNORM) ==
                  DXGI_FORMAT_UNKNOWN &&
              surface(LIVERPOOL_FORMAT_2_10_10_10, LIVERPOOL_NUMBER_SINT) ==
                  DXGI_FORMAT_UNKNOWN &&
              surface(LIVERPOOL_FORMAT_5_5_5_1, LIVERPOOL_NUMBER_UNORM) == DXGI_FORMAT_UNKNOWN,
          "the five the Vulkan renderer has that DXGI has no format for");
    check(liverpool_d3d12_surface_format_or_near(LIVERPOOL_FORMAT_8, LIVERPOOL_NUMBER_SRGB) ==
                  DXGI_FORMAT_R8_UNORM &&
              liverpool_d3d12_surface_format_or_near(LIVERPOOL_FORMAT_32, LIVERPOOL_NUMBER_UNORM) ==
                  DXGI_FORMAT_R32_UINT &&
              liverpool_d3d12_surface_format_or_near(LIVERPOOL_FORMAT_10_11_11,
                                                     LIVERPOOL_NUMBER_UNORM) ==
                  DXGI_FORMAT_R11G11B10_FLOAT &&
              liverpool_d3d12_surface_format_or_near(LIVERPOOL_FORMAT_8_24,
                                                     LIVERPOOL_NUMBER_UNORM) ==
                  DXGI_FORMAT_R8G8B8A8_UNORM &&
              liverpool_d3d12_surface_format_or_near(LIVERPOOL_FORMAT_INVALID,
                                                     LIVERPOOL_NUMBER_UNORM) ==
                  DXGI_FORMAT_UNKNOWN,
          "the nearest format: the same bits under another number format, then any");

    /* 4_4_4_4: the bits from the top are blue, green, red, alpha for the emulated GPU (and
     * Vulkan's pack), and alpha, red, green, blue for DXGI's format */
    liverpool_d3d12_surface_format(LIVERPOOL_FORMAT_4_4_4_4, LIVERPOOL_NUMBER_UNORM, &format);
    check(format.format == DXGI_FORMAT_B4G4R4A4_UNORM && format.swizzle[0] == 1 &&
              format.swizzle[1] == 0 && format.swizzle[2] == 3 && format.swizzle[3] == 2,
          "4_4_4_4 with each component where DXGI has its bits");
    check(liverpool_d3d12_component_mapping(straight, NULL) ==
              (UINT)D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          "a view as the resource is");
    check(liverpool_d3d12_component_mapping(mixed, NULL) ==
              (UINT)D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(2, 4, 5, 0),
          "a view's components moved, and forced to nought and one");
    check(liverpool_d3d12_component_mapping(reserved, NULL) ==
              (UINT)D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(0, 1, 1, 3),
          "a reserved swizzle leaves its component where it is");
    check(liverpool_d3d12_component_mapping(mixed, format.swizzle) ==
              (UINT)D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(3, 4, 5, 1),
          "a view's mapping over the format's own order");

    check(liverpool_d3d12_depth_format(LIVERPOOL_Z_16, LIVERPOOL_STENCIL_FORMAT_INVALID) ==
                  DXGI_FORMAT_D16_UNORM &&
              liverpool_d3d12_depth_format(LIVERPOOL_Z_16, LIVERPOOL_STENCIL_FORMAT_8) ==
                  DXGI_FORMAT_D24_UNORM_S8_UINT &&
              liverpool_d3d12_depth_format(LIVERPOOL_Z_32_FLOAT,
                                           LIVERPOOL_STENCIL_FORMAT_INVALID) ==
                  DXGI_FORMAT_D32_FLOAT &&
              liverpool_d3d12_depth_format(LIVERPOOL_Z_32_FLOAT, LIVERPOOL_STENCIL_FORMAT_8) ==
                  DXGI_FORMAT_D32_FLOAT_S8X24_UINT &&
              liverpool_d3d12_depth_format(LIVERPOOL_Z_INVALID, LIVERPOOL_STENCIL_FORMAT_8) ==
                  DXGI_FORMAT_D32_FLOAT_S8X24_UINT &&
              liverpool_d3d12_depth_format(LIVERPOOL_Z_INVALID,
                                           LIVERPOOL_STENCIL_FORMAT_INVALID) ==
                  DXGI_FORMAT_UNKNOWN,
          "depth formats");
    check(liverpool_d3d12_depth_resource_format(DXGI_FORMAT_D16_UNORM) ==
                  DXGI_FORMAT_R16_TYPELESS &&
              liverpool_d3d12_depth_view_format(DXGI_FORMAT_D16_UNORM) == DXGI_FORMAT_R16_UNORM &&
              liverpool_d3d12_stencil_view_format(DXGI_FORMAT_D16_UNORM) ==
                  DXGI_FORMAT_UNKNOWN &&
              liverpool_d3d12_depth_resource_format(DXGI_FORMAT_D24_UNORM_S8_UINT) ==
                  DXGI_FORMAT_R24G8_TYPELESS &&
              liverpool_d3d12_depth_view_format(DXGI_FORMAT_D24_UNORM_S8_UINT) ==
                  DXGI_FORMAT_R24_UNORM_X8_TYPELESS &&
              liverpool_d3d12_stencil_view_format(DXGI_FORMAT_D24_UNORM_S8_UINT) ==
                  DXGI_FORMAT_X24_TYPELESS_G8_UINT &&
              liverpool_d3d12_depth_resource_format(DXGI_FORMAT_D32_FLOAT) ==
                  DXGI_FORMAT_R32_TYPELESS &&
              liverpool_d3d12_depth_view_format(DXGI_FORMAT_D32_FLOAT) == DXGI_FORMAT_R32_FLOAT &&
              liverpool_d3d12_depth_resource_format(DXGI_FORMAT_D32_FLOAT_S8X24_UINT) ==
                  DXGI_FORMAT_R32G8X24_TYPELESS &&
              liverpool_d3d12_depth_view_format(DXGI_FORMAT_D32_FLOAT_S8X24_UINT) ==
                  DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS &&
              liverpool_d3d12_stencil_view_format(DXGI_FORMAT_D32_FLOAT_S8X24_UINT) ==
                  DXGI_FORMAT_X32_TYPELESS_G8X24_UINT &&
              liverpool_d3d12_depth_resource_format(DXGI_FORMAT_R8G8B8A8_UNORM) ==
                  DXGI_FORMAT_UNKNOWN,
          "a depth format's resource and its two views");
    check(liverpool_d3d12_texel_bits(DXGI_FORMAT_R8_UINT) == 8 &&
              liverpool_d3d12_texel_bits(DXGI_FORMAT_D16_UNORM) == 16 &&
              liverpool_d3d12_texel_bits(DXGI_FORMAT_D24_UNORM_S8_UINT) == 16 &&
              liverpool_d3d12_texel_bits(DXGI_FORMAT_D32_FLOAT_S8X24_UINT) == 32 &&
              liverpool_d3d12_texel_bits(DXGI_FORMAT_R11G11B10_FLOAT) == 32 &&
              liverpool_d3d12_texel_bits(DXGI_FORMAT_R16G16B16A16_FLOAT) == 64 &&
              liverpool_d3d12_texel_bits(DXGI_FORMAT_R32G32B32A32_UINT) == 128 &&
              liverpool_d3d12_texel_bits(DXGI_FORMAT_BC1_UNORM) == 0,
          "how many bits the console has a texel in");
    check(liverpool_d3d12_typeless_format(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ==
                  DXGI_FORMAT_R8G8B8A8_TYPELESS &&
              liverpool_d3d12_typeless_format(DXGI_FORMAT_R8G8B8A8_UNORM) ==
                  DXGI_FORMAT_R8G8B8A8_TYPELESS &&
              liverpool_d3d12_typeless_format(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ==
                  DXGI_FORMAT_B8G8R8A8_TYPELESS &&
              liverpool_d3d12_typeless_format(DXGI_FORMAT_BC3_UNORM_SRGB) ==
                  DXGI_FORMAT_BC3_TYPELESS &&
              liverpool_d3d12_typeless_format(DXGI_FORMAT_R32_FLOAT) ==
                  DXGI_FORMAT_R32_TYPELESS &&
              liverpool_d3d12_typeless_format(DXGI_FORMAT_R11G11B10_FLOAT) ==
                  DXGI_FORMAT_R11G11B10_FLOAT &&
              liverpool_d3d12_typeless_format(DXGI_FORMAT_B5G6R5_UNORM) ==
                  DXGI_FORMAT_B5G6R5_UNORM,
          "a format's family, and a format with none as itself");
    check(liverpool_d3d12_sample_count(4, 0x7) == 4 && liverpool_d3d12_sample_count(8, 0x7) == 4 &&
              liverpool_d3d12_sample_count(8, 0x1) == 1 &&
              liverpool_d3d12_sample_count(3, 0xf) == 2 &&
              liverpool_d3d12_sample_count(0, 0xf) == 1 &&
              liverpool_d3d12_sample_count(16, 0x1f) == 16 &&
              liverpool_d3d12_sample_count(4, 0x9) == 1,
          "the most samples the device has that are no more than asked");
}

static uint64_t bits(uint32_t value, uint32_t first) {
    return (uint64_t)value << first;
}

static void test_sampler(void) {
    static const float custom[4] = {0.25f, 0.5f, 0.75f, 0.125f};
    D3D12_SAMPLER_DESC desc;
    uint64_t raw0;
    uint64_t raw1;
    /* Wrap, mirror, border; 8x anisotropy; compare less-equal; levels 1 to 8; a bias of
     * minus a half; magnified anisotropically, minified bilinearly; white border */
    raw0 = bits(LIVERPOOL_CLAMP_WRAP, 0) | bits(LIVERPOOL_CLAMP_MIRROR, 3) |
           bits(LIVERPOOL_CLAMP_BORDER, 6) | bits(3, 9) | bits(LIVERPOOL_COMPARE_LESS_EQUAL, 12) |
           bits(0x100, 32) | bits(0x800, 44);
    raw1 = bits(0x3f80, 0) | bits(LIVERPOOL_FILTER_ANISO_LINEAR, 20) |
           bits(LIVERPOOL_FILTER_BILINEAR, 22) | bits(LIVERPOOL_MIP_FILTER_LINEAR, 26) |
           bits(LIVERPOOL_BORDER_WHITE, 62);
    liverpool_d3d12_sampler(raw0, raw1, NULL, 0, &desc);
    check(desc.Filter == D3D12_FILTER_ANISOTROPIC && desc.MaxAnisotropy == 8,
          "an anisotropic sampler and its ratio");
    check(desc.AddressU == D3D12_TEXTURE_ADDRESS_MODE_WRAP &&
              desc.AddressV == D3D12_TEXTURE_ADDRESS_MODE_MIRROR &&
              desc.AddressW == D3D12_TEXTURE_ADDRESS_MODE_BORDER,
          "a sampler's three address modes");
    check(desc.MipLODBias == -0.5f && desc.MinLOD == 1.0f && desc.MaxLOD == 8.0f,
          "a sampler's levels and bias, in 256ths");
    check(desc.ComparisonFunc == D3D12_COMPARISON_FUNC_LESS_EQUAL, "a sampler's comparison");
    check(desc.BorderColor[0] == 1.0f && desc.BorderColor[1] == 1.0f &&
              desc.BorderColor[2] == 1.0f && desc.BorderColor[3] == 1.0f,
          "a white border");
    liverpool_d3d12_sampler(raw0, raw1, NULL, 1, &desc);
    check(desc.Filter == D3D12_FILTER_COMPARISON_ANISOTROPIC, "the same, compared with");

    /* Minified bilinearly, magnified and across levels by the nearest; a custom border; the
     * largest bias there is */
    raw0 = bits(LIVERPOOL_CLAMP_LAST_TEXEL, 0) | bits(LIVERPOOL_CLAMP_LAST_TEXEL, 3) |
           bits(LIVERPOOL_CLAMP_LAST_TEXEL, 6) | bits(4, 9);
    raw1 = bits(0x1fff, 0) | bits(LIVERPOOL_FILTER_POINT, 20) |
           bits(LIVERPOOL_FILTER_BILINEAR, 22) | bits(LIVERPOOL_MIP_FILTER_POINT, 26) |
           bits(7, 32) | bits(LIVERPOOL_BORDER_CUSTOM, 62);
    liverpool_d3d12_sampler(raw0, raw1, custom, 0, &desc);
    check(desc.Filter == D3D12_FILTER_MIN_LINEAR_MAG_MIP_POINT && desc.MaxAnisotropy == 1,
          "a filter from its three parts");
    check(desc.MipLODBias == 15.99f, "a bias past Direct3D 12's range is the range's end");
    check(memcmp(desc.BorderColor, custom, sizeof(custom)) == 0, "a border of the game's own");
    liverpool_d3d12_sampler(raw0, raw1, NULL, 0, &desc);
    check(desc.BorderColor[0] == 0.0f && desc.BorderColor[3] == 1.0f,
          "a custom border with no table to read: black");
    raw1 = bits(LIVERPOOL_FILTER_BILINEAR, 20) | bits(LIVERPOOL_FILTER_POINT, 22) |
           bits(LIVERPOOL_MIP_FILTER_LINEAR, 26) | bits(LIVERPOOL_BORDER_OPAQUE_BLACK, 62);
    liverpool_d3d12_sampler(raw0, raw1, NULL, 1, &desc);
    check(desc.Filter == D3D12_FILTER_COMPARISON_MIN_POINT_MAG_MIP_LINEAR,
          "the other way round, compared with");
    check(desc.BorderColor[0] == 0.0f && desc.BorderColor[3] == 1.0f && desc.MipLODBias == 0.0f,
          "a black border");
    raw1 = bits(LIVERPOOL_FILTER_BILINEAR, 20) | bits(LIVERPOOL_FILTER_BILINEAR, 22) |
           bits(LIVERPOOL_MIP_FILTER_NONE, 26);
    liverpool_d3d12_sampler(raw0, raw1, NULL, 0, &desc);
    check(desc.Filter == D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT && desc.BorderColor[3] == 0.0f,
          "no filter across levels is the nearest level; a transparent border");
    raw1 = bits(LIVERPOOL_FILTER_ANISO_POINT, 22);
    liverpool_d3d12_sampler(bits(4, 9), raw1, NULL, 0, &desc);
    check(desc.Filter == D3D12_FILTER_ANISOTROPIC && desc.MaxAnisotropy == 16,
          "sixteen times, the most");
}

static uint32_t blend_control(uint32_t color_src, uint32_t color_func, uint32_t color_dst,
                              uint32_t alpha_src, uint32_t alpha_func, uint32_t alpha_dst,
                              uint32_t separate) {
    return color_src | color_func << 5 | color_dst << 8 | alpha_src << 16 | alpha_func << 21 |
           alpha_dst << 24 | separate << 29 | 1u << 30;
}

static void test_blend(void) {
    D3D12_RENDER_TARGET_BLEND_DESC desc;
    D3D12_RENDER_TARGET_BLEND_DESC other;
    int wants = -1;
    uint32_t control;
    /* Not enabled: the same state whatever else the register holds */
    liverpool_d3d12_blend_target(0, LIVERPOOL_NUMBER_UNORM, 0xf, 0, 0, 0, &desc, &wants);
    liverpool_d3d12_blend_target(blend_control(4, 2, 5, 7, 3, 9, 1) & ~(1u << 30),
                                 LIVERPOOL_NUMBER_FLOAT, 0xf, 1, 1, 1, &other, NULL);
    check(!desc.BlendEnable && desc.SrcBlend == D3D12_BLEND_ONE &&
              desc.DestBlend == D3D12_BLEND_ZERO && desc.BlendOp == D3D12_BLEND_OP_ADD &&
              desc.RenderTargetWriteMask == 0xf && !desc.LogicOpEnable && wants == 0 &&
              memcmp(&desc, &other, sizeof(desc)) == 0,
          "no blend is one state");

    control = blend_control(LIVERPOOL_BLEND_SRC_ALPHA, LIVERPOOL_BLEND_FUNC_ADD,
                            LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA, 0, 0, 0, 0);
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_UNORM, 0x7, 0, 0, 0, &desc, &wants);
    check(desc.BlendEnable && desc.SrcBlend == D3D12_BLEND_SRC_ALPHA &&
              desc.DestBlend == D3D12_BLEND_INV_SRC_ALPHA && desc.BlendOp == D3D12_BLEND_OP_ADD &&
              desc.SrcBlendAlpha == D3D12_BLEND_SRC_ALPHA &&
              desc.DestBlendAlpha == D3D12_BLEND_INV_SRC_ALPHA &&
              desc.BlendOpAlpha == D3D12_BLEND_OP_ADD && desc.RenderTargetWriteMask == 0x7,
          "the usual blend, its alpha blended as its colour, and three components written");
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_UNORM, 0xf, 1, 0, 0, &desc, NULL);
    check(desc.SrcBlend == D3D12_BLEND_ONE && desc.DestBlend == D3D12_BLEND_ZERO &&
              desc.SrcBlendAlpha == D3D12_BLEND_SRC_ALPHA &&
              desc.DestBlendAlpha == D3D12_BLEND_INV_SRC_ALPHA,
          "no alpha let out by the shader: the colour blends with an alpha of one");

    control = blend_control(LIVERPOOL_BLEND_DST_COLOR, LIVERPOOL_BLEND_FUNC_REVERSE_SUBTRACT,
                            LIVERPOOL_BLEND_SRC1_COLOR, LIVERPOOL_BLEND_ONE,
                            LIVERPOOL_BLEND_FUNC_SUBTRACT, LIVERPOOL_BLEND_DST_COLOR, 1);
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_FLOAT, 0xf, 0, 0, 0, &desc, NULL);
    check(desc.SrcBlend == D3D12_BLEND_DEST_COLOR && desc.DestBlend == D3D12_BLEND_SRC1_COLOR &&
              desc.BlendOp == D3D12_BLEND_OP_REV_SUBTRACT &&
              desc.SrcBlendAlpha == D3D12_BLEND_ONE &&
              desc.DestBlendAlpha == D3D12_BLEND_DEST_ALPHA &&
              desc.BlendOpAlpha == D3D12_BLEND_OP_SUBTRACT,
          "an alpha blend of its own, its colour factor taken as that colour's alpha");
    control = blend_control(LIVERPOOL_BLEND_DST_COLOR, LIVERPOOL_BLEND_FUNC_ADD,
                            LIVERPOOL_BLEND_SRC_COLOR, LIVERPOOL_BLEND_ONE,
                            LIVERPOOL_BLEND_FUNC_SUBTRACT, LIVERPOOL_BLEND_ONE, 0);
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_FLOAT, 0xf, 0, 0, 0, &desc, NULL);
    check(desc.SrcBlendAlpha == D3D12_BLEND_DEST_ALPHA &&
              desc.DestBlendAlpha == D3D12_BLEND_SRC_ALPHA &&
              desc.BlendOpAlpha == D3D12_BLEND_OP_ADD,
          "no alpha blend of its own: the alpha fields are not read");

    /* Min and max of a target between nought and one, against nought or one, as sums */
    control = blend_control(LIVERPOOL_BLEND_ONE, LIVERPOOL_BLEND_FUNC_MIN, LIVERPOOL_BLEND_ZERO,
                            LIVERPOOL_BLEND_ONE, LIVERPOOL_BLEND_FUNC_MAX, LIVERPOOL_BLEND_ZERO,
                            1);
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_UNORM, 0xf, 0, 0, 0, &desc, NULL);
    check(desc.BlendOp == D3D12_BLEND_OP_ADD && desc.SrcBlend == D3D12_BLEND_ZERO &&
              desc.DestBlend == D3D12_BLEND_ZERO && desc.BlendOpAlpha == D3D12_BLEND_OP_ADD &&
              desc.SrcBlendAlpha == D3D12_BLEND_ONE && desc.DestBlendAlpha == D3D12_BLEND_ZERO,
          "a min against nought is nought, a max against nought the source");
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_FLOAT, 0xf, 0, 0, 0, &desc, NULL);
    check(desc.BlendOp == D3D12_BLEND_OP_MIN && desc.SrcBlend == D3D12_BLEND_ONE &&
              desc.DestBlend == D3D12_BLEND_ONE && desc.BlendOpAlpha == D3D12_BLEND_OP_MAX &&
              desc.SrcBlendAlpha == D3D12_BLEND_ONE && desc.DestBlendAlpha == D3D12_BLEND_ONE,
          "of a float target they stay a min and a max, with no factor");
    control = blend_control(LIVERPOOL_BLEND_ONE, LIVERPOOL_BLEND_FUNC_MAX, LIVERPOOL_BLEND_ONE, 0,
                            0, 0, 0);
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_SRGB, 0xf, 0, 0, 0, &desc, NULL);
    check(desc.BlendOp == D3D12_BLEND_OP_MAX && desc.SrcBlend == D3D12_BLEND_ONE &&
              desc.DestBlend == D3D12_BLEND_ONE,
          "a max of the two as they are stays a max");
    control = blend_control(LIVERPOOL_BLEND_SRC_ALPHA, LIVERPOOL_BLEND_FUNC_MAX,
                            LIVERPOOL_BLEND_DST_ALPHA, 0, 0, 0, 0);
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_FLOAT, 0xf, 0, 1, 0, &desc, NULL);
    check(desc.BlendOp == D3D12_BLEND_OP_MAX && desc.SrcBlend == D3D12_BLEND_ONE &&
              desc.DestBlend == D3D12_BLEND_ONE,
          "a scaled max the shader squares its output for: no factor scales it again");

    control = blend_control(LIVERPOOL_BLEND_CONSTANT_ALPHA, LIVERPOOL_BLEND_FUNC_ADD,
                            LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA, 0, 0, 0, 0);
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_UNORM, 0xf, 0, 0, 0, &desc, &wants);
    check(desc.SrcBlend == D3D12_BLEND_BLEND_FACTOR &&
              desc.DestBlend == D3D12_BLEND_INV_BLEND_FACTOR &&
              desc.SrcBlendAlpha == D3D12_BLEND_BLEND_FACTOR && wants == 1,
          "the constant's alpha as a colour factor: the constant, and its alpha asked for");
    liverpool_d3d12_blend_target(control, LIVERPOOL_NUMBER_UNORM, 0xf, 0, 0, 1, &desc, &wants);
    check((uint32_t)desc.SrcBlend == 20 && (uint32_t)desc.DestBlend == 21 &&
              desc.DestBlendAlpha == D3D12_BLEND_INV_BLEND_FACTOR && wants == 0,
          "and Direct3D 12's own factor where the device has it");
}

static void test_depth_stencil(void) {
    D3D12_DEPTH_STENCIL_DESC desc;
    D3D12_DEPTH_STENCIL_DESC other;
    /* Stencil and depth on, depth written, depth less-equal, both faces, the front's test
     * equal and the back's greater */
    const uint32_t depth_control = 1u | 1u << 1 | 1u << 2 | LIVERPOOL_COMPARE_LESS_EQUAL << 4 |
                                   1u << 7 | LIVERPOOL_COMPARE_EQUAL << 8 |
                                   (uint32_t)LIVERPOOL_COMPARE_GREATER << 20;
    const uint32_t stencil_control =
        LIVERPOOL_STENCIL_ZERO | LIVERPOOL_STENCIL_REPLACE_TEST << 4 |
        LIVERPOOL_STENCIL_INVERT << 8 | LIVERPOOL_STENCIL_ADD_WRAP << 12 |
        LIVERPOOL_STENCIL_SUB_CLAMP << 16 | LIVERPOOL_STENCIL_KEEP << 20;
    const uint32_t ref_mask = 0x12u | 0x3cu << 8 | 0xf0u << 16 | 0x99u << 24;
    liverpool_d3d12_depth_stencil(depth_control, stencil_control, ref_mask, 1, 1, &desc);
    check(desc.DepthEnable && desc.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL &&
              desc.DepthFunc == D3D12_COMPARISON_FUNC_LESS_EQUAL,
          "the depth test");
    check(desc.StencilEnable && desc.StencilReadMask == 0x3c && desc.StencilWriteMask == 0xf0,
          "the stencil's masks");
    check(desc.FrontFace.StencilFailOp == D3D12_STENCIL_OP_ZERO &&
              desc.FrontFace.StencilPassOp == D3D12_STENCIL_OP_REPLACE &&
              desc.FrontFace.StencilDepthFailOp == D3D12_STENCIL_OP_INVERT &&
              desc.FrontFace.StencilFunc == D3D12_COMPARISON_FUNC_EQUAL,
          "the front face's stencil");
    check(desc.BackFace.StencilFailOp == D3D12_STENCIL_OP_INCR &&
              desc.BackFace.StencilPassOp == D3D12_STENCIL_OP_DECR_SAT &&
              desc.BackFace.StencilDepthFailOp == D3D12_STENCIL_OP_KEEP &&
              desc.BackFace.StencilFunc == D3D12_COMPARISON_FUNC_GREATER,
          "the back face's stencil");
    liverpool_d3d12_depth_stencil(depth_control & ~(1u << 7), stencil_control, ref_mask, 1, 1,
                                  &desc);
    check(memcmp(&desc.BackFace, &desc.FrontFace, sizeof(desc.FrontFace)) == 0 &&
              desc.BackFace.StencilFunc == D3D12_COMPARISON_FUNC_EQUAL,
          "one test for both faces when the back has none of its own");
    /* A target with neither: nothing is tested, whatever the registers say */
    liverpool_d3d12_depth_stencil(depth_control, stencil_control, ref_mask, 0, 0, &desc);
    liverpool_d3d12_depth_stencil(0, 0, 0, 1, 1, &other);
    check(!desc.DepthEnable && !desc.StencilEnable &&
              desc.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ZERO &&
              desc.DepthFunc == D3D12_COMPARISON_FUNC_ALWAYS &&
              desc.FrontFace.StencilFunc == D3D12_COMPARISON_FUNC_ALWAYS &&
              memcmp(&desc, &other, sizeof(desc)) == 0,
          "no test is one state");
    /* Depth written with the test off: not written (neither renderer's API writes then) */
    liverpool_d3d12_depth_stencil(1u << 2, 0, 0, 1, 1, &desc);
    check(!desc.DepthEnable && desc.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ZERO,
          "depth is written only where it is tested");
}

static void test_rasterizer(void) {
    D3D12_RASTERIZER_DESC desc;
    int everything = -1;
    /* Back faces culled, clockwise front, lines (the mode enabled) */
    uint32_t control = 1u << 1 | LIVERPOOL_FRONT_CLOCKWISE << 2 | 1u << 3 |
                       LIVERPOOL_POLYGON_LINE << 5;
    liverpool_d3d12_rasterizer(control, LIVERPOOL_PRIMITIVE_TRIANGLE_LIST, 1, &desc, &everything);
    check(desc.CullMode == D3D12_CULL_MODE_BACK && !desc.FrontCounterClockwise &&
              desc.FillMode == D3D12_FILL_MODE_WIREFRAME && desc.DepthClipEnable && !everything,
          "the rasterizer's state");
    liverpool_d3d12_rasterizer(control & ~(1u << 3), LIVERPOOL_PRIMITIVE_TRIANGLE_LIST, 0, &desc,
                               &everything);
    check(desc.FillMode == D3D12_FILL_MODE_SOLID && !desc.DepthClipEnable,
          "a polygon mode that is not enabled is fill");
    liverpool_d3d12_rasterizer(control, LIVERPOOL_PRIMITIVE_RECT_LIST, 1, &desc, &everything);
    check(desc.CullMode == D3D12_CULL_MODE_NONE && !everything,
          "a rectangle is not culled");
    control = 3u;
    liverpool_d3d12_rasterizer(control, LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP, 1, &desc,
                               &everything);
    check(desc.CullMode == D3D12_CULL_MODE_NONE && everything && desc.FrontCounterClockwise,
          "both faces culled: said, for the draw to be left out");
    liverpool_d3d12_rasterizer(control, LIVERPOOL_PRIMITIVE_LINE_LIST, 1, &desc, &everything);
    check(!everything, "lines have no face");
}

static int same_indices(const uint32_t* got, const uint32_t* expected, uint32_t count) {
    return memcmp(got, expected, count * sizeof(uint32_t)) == 0;
}

static void test_rewrites(void) {
    static const uint16_t fan16[5] = {10, 11, 12, 13, 14};
    static const uint32_t quads32[9] = {100000, 1, 2, 3, 7, 6, 5, 4, 9};
    static const uint8_t loop8[3] = {5, 6, 7};
    static const uint32_t fan_plain[9] = {1, 2, 0, 2, 3, 0, 3, 4, 0};
    static const uint32_t fan_indexed[9] = {11, 12, 10, 12, 13, 10, 13, 14, 10};
    static const uint32_t quads_indexed[12] = {100000, 1, 2, 100000, 2, 3, 7, 6, 5, 7, 5, 4};
    static const uint32_t quad_plain[6] = {0, 1, 2, 0, 2, 3};
    static const uint32_t loop_indexed[4] = {5, 6, 7, 5};
    static const uint32_t kept[3] = {5, 6, 7};
    uint32_t out[16];
    memset(out, 0xee, sizeof(out));
    check(liverpool_d3d12_rewrite_count(LIVERPOOL_D3D12_REWRITE_FAN, 5) == 9 &&
              liverpool_d3d12_rewrite_count(LIVERPOOL_D3D12_REWRITE_FAN, 2) == 0 &&
              liverpool_d3d12_rewrite_count(LIVERPOOL_D3D12_REWRITE_QUAD_LIST, 9) == 12 &&
              liverpool_d3d12_rewrite_count(LIVERPOOL_D3D12_REWRITE_QUAD_LIST, 3) == 0 &&
              liverpool_d3d12_rewrite_count(LIVERPOOL_D3D12_REWRITE_LINE_LOOP, 3) == 4 &&
              liverpool_d3d12_rewrite_count(LIVERPOOL_D3D12_REWRITE_LINE_LOOP, 1) == 0 &&
              liverpool_d3d12_rewrite_count(LIVERPOOL_D3D12_REWRITE_RECT_LIST, 6) == 6 &&
              liverpool_d3d12_rewrite_count(LIVERPOOL_D3D12_REWRITE_NONE, 7) == 7,
          "how many indices a draw indexed anew has");
    check(liverpool_d3d12_rewrite_indices(LIVERPOOL_D3D12_REWRITE_FAN, NULL, 0, 5, out) == 9 &&
              same_indices(out, fan_plain, 9) && out[9] == 0xeeeeeeeeu,
          "a fan as a list: each triangle's new vertices, then the fan's first");
    check(liverpool_d3d12_rewrite_indices(LIVERPOOL_D3D12_REWRITE_FAN, fan16, 2, 5, out) == 9 &&
              same_indices(out, fan_indexed, 9),
          "a fan of the game's 16-bit indices");
    check(liverpool_d3d12_rewrite_indices(LIVERPOOL_D3D12_REWRITE_QUAD_LIST, quads32, 4, 9,
                                          out) == 12 &&
              same_indices(out, quads_indexed, 12) && out[12] == 0xeeeeeeeeu,
          "quads of the game's 32-bit indices, two triangles each, the odd vertex left out");
    check(liverpool_d3d12_rewrite_indices(LIVERPOOL_D3D12_REWRITE_QUAD_LIST, NULL, 0, 4, out) ==
                  6 &&
              same_indices(out, quad_plain, 6),
          "a quad without indices");
    check(liverpool_d3d12_rewrite_indices(LIVERPOOL_D3D12_REWRITE_LINE_LOOP, loop8, 1, 3, out) ==
                  4 &&
              same_indices(out, loop_indexed, 4),
          "a closed line of the game's 8-bit indices ends where it began");
    check(liverpool_d3d12_rewrite_indices(LIVERPOOL_D3D12_REWRITE_NONE, loop8, 1, 3, out) == 3 &&
              same_indices(out, kept, 3),
          "no rewrite: the game's indices, widened");
    out[0] = 0xeeeeeeeeu;
    check(liverpool_d3d12_rewrite_indices(LIVERPOOL_D3D12_REWRITE_FAN, fan16, 2, 2, out) == 0 &&
              out[0] == 0xeeeeeeeeu,
          "too few vertices for a primitive: nothing written");
}

int main(void) {
    test_rewrites();
    test_tables();
    test_formats();
    test_sampler();
    test_blend();
    test_depth_stencil();
    test_rasterizer();
    if (failures) {
        return 1;
    }
    printf("liverpool_to_d3d12_test: ok\n");
    return 0;
}
