/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the emulated GPU's registers say, as Direct3D 12 says it: the tables the Vulkan
 * renderer has in liverpool_vk.c, and with them the whole of a sampler, of one
 * target's blend, of the depth and stencil test and of the rasterizer's state, each built
 * from the register's own bits. Nothing here touches a device.
 *
 * The registers' values are taken as numbers: amdgpu/liverpool_values.h
 * (amdgpu/regs_*.h, pixel_format.h, resource.h); amdgpu/regs.cpp holds each to its
 * value there at compile time.
 *
 * Where Direct3D 12 has no equal of something, the function says so in a value of its own
 * (LIVERPOOL_D3D12_REWRITE_*, a format of DXGI_FORMAT_UNKNOWN, culls_everything) and the
 * caller does the rest; where the Vulkan renderer settles for the nearest thing, the same
 * nearest thing is given here, so that the two draw the same picture. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_LIVERPOOL_TO_D3D12_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_LIVERPOOL_TO_D3D12_H

#include <stddef.h>

#include <retro_common_api.h>

#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/renderer_d3d12/d3d12_platform.h"

RETRO_BEGIN_DECLS

/* The stencil's bitwise operations are not Direct3D 12's (nor Vulkan's): Keep. Ones:
 * Replace. As the Vulkan renderer has them. */
D3D12_STENCIL_OP liverpool_d3d12_stencil_op(uint32_t stencil_func);

D3D12_COMPARISON_FUNC liverpool_d3d12_compare(uint32_t compare_func);

/* Whether a primitive of this type has a face to cull */
int liverpool_d3d12_primitive_culled(uint32_t primitive_type);

/* Direct3D 12 draws no fan, quad, rectangle or closed line: such primitives are drawn as
 * the topology given with their vertices indexed anew (a fan and a polygon as a triangle
 * list around the first vertex, a quad list as two triangles a quad, a line loop as a line
 * strip that ends where it began) or, the rectangle list, with its fourth vertex made by a
 * stage added to the pipeline. liverpool_d3d12_topology says which. A quad strip is drawn
 * as a triangle strip, as the Vulkan renderer draws it. */
#define LIVERPOOL_D3D12_REWRITE_NONE 0
#define LIVERPOOL_D3D12_REWRITE_FAN 1
#define LIVERPOOL_D3D12_REWRITE_QUAD_LIST 2
#define LIVERPOOL_D3D12_REWRITE_RECT_LIST 3
#define LIVERPOOL_D3D12_REWRITE_LINE_LOOP 4

/* The topology a draw is given, with @patch_control_points for a patch (1 to 32);
 * *@rewrite is one of the above. D3D_PRIMITIVE_TOPOLOGY_UNDEFINED for a type there is none
 * for. */
D3D12_PRIMITIVE_TOPOLOGY liverpool_d3d12_topology(uint32_t primitive_type,
                                                  uint32_t patch_control_points, int* rewrite);

/* The indices of a draw whose primitives are indexed anew: how many there are for @count
 * of the game's vertices, and the indices themselves, 32 bits each, written to @out (which
 * has room for that many). @indices are the game's, @index_size bytes each (1, 2 or 4), or
 * NULL for a draw without: the vertices in order from nought. A fan's triangle keeps the
 * order Vulkan gives it (its two new vertices, then the fan's first), so that its facing
 * and its first vertex are what the Vulkan renderer draws; a quad is its first three
 * vertices and its first, third and fourth. Vertices past the last whole primitive are left
 * out. With no rewrite, and for a rectangle list, the indices are the game's own. Returns
 * how many were written. */
uint32_t liverpool_d3d12_rewrite_count(int rewrite, uint32_t count);
uint32_t liverpool_d3d12_rewrite_indices(int rewrite, const void* indices, uint32_t index_size,
                                         uint32_t count, uint32_t* out);

/* The kind of primitive a pipeline is made for */
D3D12_PRIMITIVE_TOPOLOGY_TYPE liverpool_d3d12_topology_type(uint32_t primitive_type);

/* The first of the primitive types that a pipeline for @primitive_type is one for: which of them
 * is drawn, and with which indices, is each draw's */
uint32_t liverpool_d3d12_primitive_class(uint32_t primitive_type);

/* Points have no fill mode in Direct3D 12: lines */
D3D12_FILL_MODE liverpool_d3d12_fill_mode(uint32_t polygon_mode);

/* *@culls_everything: both faces are culled, which Direct3D 12 has no mode for (no
 * triangle is then drawn; points and lines still are) */
D3D12_CULL_MODE liverpool_d3d12_cull_mode(uint32_t cull_mode, int* culls_everything);

/* A blend factor, as it stands in the colour's place or (@for_alpha) in the alpha's, where
 * Direct3D 12 takes no colour factor and the colour's alpha is what such a factor means.
 * The constant's alpha as a colour factor is Direct3D 12's only where the device says so
 * (@has_alpha_factor: D3D12_FEATURE_D3D12_OPTIONS13, AlphaBlendFactorSupported); elsewhere
 * it is the blend constant, and *@wants_alpha_constant (may be NULL) is set: the constant
 * set for the draw is then its alpha in all four places. */
D3D12_BLEND liverpool_d3d12_blend_factor(uint32_t blend_factor, int for_alpha,
                                         int has_alpha_factor, int* wants_alpha_constant);

int liverpool_d3d12_blend_factor_is_dual_source(uint32_t blend_factor);

D3D12_BLEND_OP liverpool_d3d12_blend_op(uint32_t blend_func);

D3D12_LOGIC_OP liverpool_d3d12_logic_op(uint32_t logic_op);

D3D12_TEXTURE_ADDRESS_MODE liverpool_d3d12_address_mode(uint32_t clamp_mode);

/* A view's component mapping from a resource's four swizzles (red first), over the
 * order the view itself has its components in, as a mapping has them (NULL for as they are: a
 * stencil's one is its green). A reserved swizzle leaves its component where it is. */
UINT liverpool_d3d12_component_mapping(const uint8_t* comp_swizzle, const uint8_t* view_order);

/* A data and number format pair, after the emulated GPU's own remapping
 * (gcn_map_data_format, gcn_map_number_format), as a DXGI format. */
typedef struct liverpool_d3d12_format {
    DXGI_FORMAT format; /* DXGI_FORMAT_UNKNOWN: Direct3D 12 has none with these bits */
    /* A texel is the game's with its lowest bit, the alpha, moved above the others: 5_5_5_1 as
     * 1_5_5_5, which DXGI has (detile_t::is_turned) */
    uint8_t is_turned;
} liverpool_d3d12_format_t;

/* The pair's format. Returns 0, with DXGI_FORMAT_UNKNOWN, for a pair the emulated GPU has
 * no surface of or Direct3D 12 no format for. */
int liverpool_d3d12_surface_format(uint32_t data_format, uint32_t number_format,
                                   liverpool_d3d12_format_t* out);

/* The same for a binding that has to have some format whatever its descriptor says (one
 * the shader never uses can hold a pair no real resource has): the data format's bits
 * with another number format, and at the last R8G8B8A8_UNORM. As the Vulkan renderer. */
DXGI_FORMAT liverpool_d3d12_surface_format_or_near(uint32_t data_format, uint32_t number_format);

/* A depth target's format. 16-bit depth with stencil is 24-bit depth with stencil:
 * Direct3D 12 has no 16-bit one. DXGI_FORMAT_UNKNOWN for neither depth nor stencil. */
DXGI_FORMAT liverpool_d3d12_depth_format(uint32_t z_format, uint32_t stencil_format);

/* A depth format's resource is made typeless, so that it can be sampled as well as tested
 * against: the format of the resource, of the view its depth is sampled through, and of
 * the view its stencil is (DXGI_FORMAT_UNKNOWN for a format without). */
DXGI_FORMAT liverpool_d3d12_depth_resource_format(DXGI_FORMAT depth_format);
DXGI_FORMAT liverpool_d3d12_depth_view_format(DXGI_FORMAT depth_format);
DXGI_FORMAT liverpool_d3d12_stencil_view_format(DXGI_FORMAT depth_format);

/* The typeless format a colour format's resource is made in when it is viewed under more
 * than one number format (the game's sRGB and plain views of one surface); the format
 * itself when it has no family. */
DXGI_FORMAT liverpool_d3d12_typeless_format(DXGI_FORMAT format);

/* How many bits the console has a texel of a colour target or of depth in, whatever Direct3D has
 * beside them; 0 for a format that is neither */
uint32_t liverpool_d3d12_texel_bits(DXGI_FORMAT format);

/* The sample count to use for @num_samples, among those the device has for the format
 * (@supported_mask: bit n set for 1 << n samples): the most that is no more than asked. */
uint32_t liverpool_d3d12_sample_count(uint32_t num_samples, uint32_t supported_mask);

/* A sampler, from the two 64-bit words of its S#. @custom_border: the four floats its
 * border colour index names in the game's table, read only for a custom border (NULL:
 * black). @is_depth: the shader compares with it. The min and max reduction modes are
 * left out, as the Vulkan renderer leaves them. */
void liverpool_d3d12_sampler(uint64_t raw0, uint64_t raw1, const float* custom_border,
                             int is_depth, D3D12_SAMPLER_DESC* desc);

/* One target's blend, from its BlendControl. @number_format is the target's;
 * @write_mask its four write bits (red lowest). @alpha_masked_out: the shader's mask lets
 * no alpha out for this target, and the GPU then blends with an alpha of one;
 * @self_scale: the shader squares its output for a scaled min or max blend, and the
 * factors must not scale it again. Both as the Vulkan renderer has them. */
void liverpool_d3d12_blend_target(uint32_t blend_control, uint32_t number_format,
                                  uint32_t write_mask, int alpha_masked_out, int self_scale,
                                  int has_alpha_factor, D3D12_RENDER_TARGET_BLEND_DESC* desc,
                                  int* wants_alpha_constant);

/* The depth and stencil test, from DepthControl, StencilControl and the front face's
 * StencilRefMask (Direct3D 12 has one pair of masks for both faces: the front's).
 * @has_depth, @has_stencil: the target has them. */
void liverpool_d3d12_depth_stencil(uint32_t depth_control, uint32_t stencil_control,
                                   uint32_t stencil_ref_mask_front, int has_depth,
                                   int has_stencil, D3D12_DEPTH_STENCIL_DESC* desc);

/* The rasterizer's state, from PolygonControl and the primitive's type. The depth bias is
 * the caller's to add. */
void liverpool_d3d12_rasterizer(uint32_t polygon_control, uint32_t primitive_type,
                                int depth_clip_enable, D3D12_RASTERIZER_DESC* desc,
                                int* culls_everything);

RETRO_END_DECLS

#endif
