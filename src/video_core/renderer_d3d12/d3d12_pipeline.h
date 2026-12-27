/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A graphics pipeline of the Direct3D 12 renderer: what one is made from (its key), where
 * its shaders' resources go (its layout, which is its root signature), and the state
 * Direct3D 12 is asked for.
 *
 * Direct3D 12 has the depth and stencil test and the rasterizer's state in the pipeline,
 * where Vulkan sets them draw by draw: they are in the key here, as the registers' own
 * words. The key is plain data with no pointers: equal keys are equal bytes
 * (d3d12_pipeline_key_init first), which is how a cache files them.
 *
 * Each stage's resources are in tables of its own, visible to that stage alone: one of its
 * buffers and images, in the order the translated shader lists them, and one of its
 * samplers. The registers are the ones the translator gives (dxil_emit.h). Nothing here is
 * called while a draw is made but the layout's numbers; making a pipeline is done ahead of
 * the draws that use it. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_PIPELINE_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_PIPELINE_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "video_core/renderer_d3d12/d3d12_device.h"

RETRO_BEGIN_DECLS

/* The stages, in the order a pipeline has them */
#define D3D12_PIPELINE_STAGE_VERTEX 0u
#define D3D12_PIPELINE_STAGE_HULL 1u
#define D3D12_PIPELINE_STAGE_DOMAIN 2u
#define D3D12_PIPELINE_STAGE_GEOMETRY 3u
#define D3D12_PIPELINE_STAGE_PIXEL 4u
#define D3D12_PIPELINE_STAGES 5u

#define D3D12_PIPELINE_TARGETS 8u
#define D3D12_PIPELINE_VERTEX_INPUTS 32u

/* One of the vertex shader's inputs: where its values are in the vertex buffers */
typedef struct d3d12_pipeline_vertex_input {
    uint8_t semantic_index; /* the shader's TEXCOORD<n> */
    uint8_t buffer_slot;
    uint8_t per_instance;
    uint8_t reserved;
    uint16_t format; /* DXGI_FORMAT */
    uint16_t reserved2;
    uint32_t offset;
    uint32_t step_rate; /* instances a value lasts, for a per-instance input */
} d3d12_pipeline_vertex_input_t;

#define D3D12_PIPELINE_STRIP_CUT_NONE 0u
#define D3D12_PIPELINE_STRIP_CUT_16 1u /* 0xffff */
#define D3D12_PIPELINE_STRIP_CUT_32 2u /* 0xffffffff */

typedef struct d3d12_pipeline_key {
    uint64_t stage_hashes[D3D12_PIPELINE_STAGES]; /* 0: no such stage */
    /* The targets: each one's blend (amdgpu_blend_of), DXGI format, number format (the emulated
     * GPU's) and write bits */
    uint32_t blend_controls[D3D12_PIPELINE_TARGETS];
    uint16_t target_formats[D3D12_PIPELINE_TARGETS];
    uint8_t target_number_formats[D3D12_PIPELINE_TARGETS];
    uint8_t target_write_masks[D3D12_PIPELINE_TARGETS];
    uint8_t target_count;
    uint8_t alpha_to_coverage;
    uint8_t reserved;
    uint8_t logic_op;                 /* ColorControl's; LIVERPOOL_LOGIC_COPY for none */
    uint16_t depth_format;            /* DXGI_FORMAT, DXGI_FORMAT_UNKNOWN for none */
    uint8_t depth_present;            /* the target has depth, and stencil */
    uint8_t stencil_present;
    uint8_t sample_count;
    uint8_t primitive_type; /* the emulated GPU's */
    uint8_t patch_control_points;
    uint8_t depth_clip_enable;
    /* The registers' words: PolygonControl, DepthControl, StencilControl and the front
     * face's StencilRefMask */
    uint32_t polygon_control;
    uint32_t depth_control;
    uint32_t stencil_control;
    uint32_t stencil_ref_mask_front;
    int32_t depth_bias;
    float depth_bias_clamp;
    float depth_bias_slope;
    /* The index that ends a strip and starts another: D3D12_PIPELINE_STRIP_CUT_* */
    uint32_t strip_cut;
    uint32_t vertex_input_count;
    d3d12_pipeline_vertex_input_t vertex_inputs[D3D12_PIPELINE_VERTEX_INPUTS];
} d3d12_pipeline_key_t;

/* All of it zero, the gaps between its fields too: before a key is filled in */
void d3d12_pipeline_key_init(d3d12_pipeline_key_t* key);

/* What of a draw's key its pipeline depends on: keys that say the same pipeline in other words, or
 * of which one says more of a test that is off, are the same after. The primitive type is that of
 * its class (liverpool_d3d12_primitive_class). */
void d3d12_pipeline_key_reduce(d3d12_pipeline_key_t* key);

/* A stage's translated shader: the container, and what dxil_emit said of it. A stage the
 * pipeline has none of has no bytecode. */
typedef struct d3d12_pipeline_shader {
    const void* bytecode;
    size_t bytecode_size;
    const dxil_resource_binding_t* resources;
    uint32_t resource_count;
    const dxil_signature_element_t* inputs; /* read for the vertex stage */
    uint32_t input_count;
} d3d12_pipeline_shader_t;

#define D3D12_PIPELINE_NO_TABLE 0xffu

/* Where a pipeline's resources go: kept with the pipeline, and read as its draws are made */
typedef struct d3d12_pipeline_layout {
    struct {
        /* The root parameters of the stage's two tables; D3D12_PIPELINE_NO_TABLE for one
         * it has not */
        uint8_t resource_table;
        uint8_t sampler_table;
        /* How many descriptors each holds */
        uint16_t resource_descriptors;
        uint16_t sampler_descriptors;
        /* Each of the shader's resources, in the order the shader lists them: its first
         * descriptor's place in the table it is in */
        uint16_t offsets[DXIL_EMIT_RESOURCES_MAX];
    } stages[D3D12_PIPELINE_STAGES];
    uint32_t parameter_count;
} d3d12_pipeline_layout_t;

/* The memory a root signature is described in while it is made: the caller's, too large
 * for a stack */
#define D3D12_PIPELINE_RANGES_MAX (D3D12_PIPELINE_STAGES * DXIL_EMIT_RESOURCES_MAX)
typedef struct d3d12_pipeline_layout_scratch {
    D3D12_ROOT_PARAMETER parameters[2u * D3D12_PIPELINE_STAGES];
    D3D12_DESCRIPTOR_RANGE ranges[D3D12_PIPELINE_RANGES_MAX];
} d3d12_pipeline_layout_scratch_t;

/* Lays out the resources of @shaders (D3D12_PIPELINE_STAGES of them) and describes the
 * root signature in @desc, which points into @scratch. Returns 0 if a shader lists more
 * resources than a stage may have or one of a kind there is no table for. */
int d3d12_pipeline_layout_build(const d3d12_pipeline_shader_t* shaders,
                                d3d12_pipeline_layout_t* layout,
                                d3d12_pipeline_layout_scratch_t* scratch,
                                D3D12_ROOT_SIGNATURE_DESC* desc);

/* What a pipeline's draws have to know that Direct3D 12 does not keep for them */
typedef struct d3d12_pipeline_info {
    D3D12_PRIMITIVE_TOPOLOGY topology;
    uint8_t rewrite;              /* LIVERPOOL_D3D12_REWRITE_*: its draws' indices are made anew */
    uint8_t culls_everything;     /* both faces culled: its triangles are not drawn */
    uint8_t wants_alpha_constant; /* the blend constant is set to its alpha four times */
    uint8_t reserved;
} d3d12_pipeline_info_t;

/* Why a pipeline's state could not be described */
#define D3D12_PIPELINE_OK 0
#define D3D12_PIPELINE_NO_TOPOLOGY 1   /* no primitive, or a patch with no control points */
#define D3D12_PIPELINE_INPUT_MISSING 2 /* the vertex shader reads an input the key has not */
#define D3D12_PIPELINE_NO_VERTEX_SHADER 3

/* Describes the pipeline of @key and @shaders in @desc, with the input layout in @elements
 * (room for D3D12_PIPELINE_VERTEX_INPUTS; @desc points into it, into @shaders and at
 * @root_signature). @has_alpha_factor: the device has the constant's alpha as a blend
 * factor. Returns D3D12_PIPELINE_OK or the reason it could not. */
int d3d12_pipeline_desc_build(const d3d12_pipeline_key_t* key,
                              const d3d12_pipeline_shader_t* shaders,
                              ID3D12RootSignature* root_signature, int has_alpha_factor,
                              D3D12_INPUT_ELEMENT_DESC* elements,
                              D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc,
                              d3d12_pipeline_info_t* info);

/* Makes the root signature described. NULL if the device does not take it. */
ID3D12RootSignature* d3d12_pipeline_root_signature_create(d3d12_device_t* device,
                                                          const D3D12_ROOT_SIGNATURE_DESC* desc);

#ifdef __ID3D12Device2_INTERFACE_DEFINED__
/* A pipeline with a test of the depth's bounds, which the description above has no place for: the
 * same part by part, each with what it is before it, at a pointer's alignment */
#define D3D12_PIPELINE_PART(type, name)                                                            \
    union {                                                                                        \
        struct {                                                                                   \
            D3D12_PIPELINE_STATE_SUBOBJECT_TYPE kind;                                              \
            type is;                                                                               \
        } part;                                                                                    \
        void* aligned;                                                                             \
    } name
typedef struct d3d12_pipeline_stream_formats {
    DXGI_FORMAT formats[8];
    UINT count;
} d3d12_pipeline_stream_formats_t;
typedef struct d3d12_pipeline_stream {
    D3D12_PIPELINE_PART(ID3D12RootSignature*, root);
    D3D12_PIPELINE_PART(D3D12_SHADER_BYTECODE, shaders[D3D12_PIPELINE_STAGES]);
    D3D12_PIPELINE_PART(D3D12_BLEND_DESC, blend);
    D3D12_PIPELINE_PART(UINT, sample_mask);
    D3D12_PIPELINE_PART(D3D12_RASTERIZER_DESC, rasterizer);
    D3D12_PIPELINE_PART(D3D12_DEPTH_STENCIL_DESC1, depth);
    D3D12_PIPELINE_PART(D3D12_INPUT_LAYOUT_DESC, inputs);
    D3D12_PIPELINE_PART(D3D12_INDEX_BUFFER_STRIP_CUT_VALUE, strip_cut);
    D3D12_PIPELINE_PART(D3D12_PRIMITIVE_TOPOLOGY_TYPE, topology);
    D3D12_PIPELINE_PART(d3d12_pipeline_stream_formats_t, targets);
    D3D12_PIPELINE_PART(DXGI_FORMAT, depth_format);
    D3D12_PIPELINE_PART(DXGI_SAMPLE_DESC, samples);
    D3D12_PIPELINE_PART(D3D12_CACHED_PIPELINE_STATE, blob);
} d3d12_pipeline_stream_t;
#endif

/* Makes the pipeline described: where the shaders are compiled for the GPU, which takes as
 * long as it takes and is not done on the way to a draw. @has_depth_bounds: with that test, which
 * a device without does not get. NULL if the device refuses it. */
ID3D12PipelineState* d3d12_pipeline_state_create(d3d12_device_t* device,
                                                 const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc,
                                                 int has_depth_bounds);

/* Whether the pipeline of @key tests the depth's bounds, on a device that can */
int d3d12_pipeline_has_depth_bounds(const d3d12_pipeline_key_t* key);

/* A pipeline made: what its draws bind, and what they have to know */
typedef struct d3d12_pipeline {
    ID3D12PipelineState* state;
    ID3D12RootSignature* root_signature;
    d3d12_pipeline_layout_t layout;
    d3d12_pipeline_info_t info;
    int from_driver_blob; /* the driver took what it had made before, and compiled nothing */
} d3d12_pipeline_t;

/* Why one could not be made, past D3D12_PIPELINE_NO_VERTEX_SHADER */
#define D3D12_PIPELINE_NO_LAYOUT 4         /* its shaders' resources could not be laid out */
#define D3D12_PIPELINE_NO_ROOT_SIGNATURE 5 /* the device took no root signature of them */
#define D3D12_PIPELINE_REFUSED 6           /* the device refused the pipeline itself */

/* What the driver made of a pipeline's shaders the last time, as it gave it then
 * (d3d12_pipeline_driver_blob): with it the driver compiles nothing. NULL and 0 for none. A
 * blob the driver no longer takes (another driver, another adapter) is left aside and the
 * pipeline made without it. */
typedef struct d3d12_pipeline_driver_blob {
    const void* bytes;
    size_t size;
} d3d12_pipeline_driver_blob_t;

/* Makes the pipeline of @key and @shaders, layout and root signature and state. @scratch is
 * working memory for the call; @driver_blob may be NULL. Returns D3D12_PIPELINE_OK, or the
 * reason with nothing made and @pipeline zero. */
int d3d12_pipeline_create(d3d12_pipeline_t* pipeline, d3d12_device_t* device,
                          const d3d12_pipeline_key_t* key, const d3d12_pipeline_shader_t* shaders,
                          int has_alpha_factor, const d3d12_pipeline_driver_blob_t* driver_blob,
                          d3d12_pipeline_layout_scratch_t* scratch);

/* A compute pipeline of one translated shader: its resources in tables as a graphics
 * stage's are, in the layout's first stage. The same results. */
int d3d12_pipeline_create_compute(d3d12_pipeline_t* pipeline, d3d12_device_t* device,
                                  const d3d12_pipeline_shader_t* shader,
                                  const d3d12_pipeline_driver_blob_t* driver_blob,
                                  d3d12_pipeline_layout_scratch_t* scratch);

/* Lays out a compute shader's resources (d3d12_pipeline_layout_build for a pipeline of one
 * stage, which every stage sees). */
int d3d12_pipeline_layout_build_compute(const d3d12_pipeline_shader_t* shader,
                                        d3d12_pipeline_layout_t* layout,
                                        d3d12_pipeline_layout_scratch_t* scratch,
                                        D3D12_ROOT_SIGNATURE_DESC* desc);

/* What the driver made of @pipeline's shaders, to keep for the next run: a blob the caller
 * releases (ID3D10Blob_Release). NULL when the driver gives none. */
ID3DBlob* d3d12_pipeline_driver_blob(const d3d12_pipeline_t* pipeline);

/* Lets it go: once the GPU is done with the draws that used it, which is the caller's to
 * know. */
void d3d12_pipeline_destroy(d3d12_pipeline_t* pipeline);

RETRO_END_DECLS

#endif
