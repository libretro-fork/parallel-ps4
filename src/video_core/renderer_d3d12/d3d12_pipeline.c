/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_pipeline.h"

#include <string.h>

#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

void d3d12_pipeline_key_init(d3d12_pipeline_key_t* key) {
    memset(key, 0, sizeof(*key));
    key->logic_op = LIVERPOOL_LOGIC_COPY;
}

static const D3D12_SHADER_VISIBILITY d3d12_pipeline_visibility[D3D12_PIPELINE_STAGES] = {
    D3D12_SHADER_VISIBILITY_VERTEX, D3D12_SHADER_VISIBILITY_HULL, D3D12_SHADER_VISIBILITY_DOMAIN,
    D3D12_SHADER_VISIBILITY_GEOMETRY, D3D12_SHADER_VISIBILITY_PIXEL};

/* The kind of range a resource is in; 0 if there is none for it */
static int d3d12_pipeline_range_type(uint32_t resource_type, D3D12_DESCRIPTOR_RANGE_TYPE* type) {
    switch (resource_type) {
    case DXIL_RESOURCE_SAMPLER:
        *type = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
        return 1;
    case DXIL_RESOURCE_CBV:
        *type = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
        return 1;
    case DXIL_RESOURCE_SRV_TYPED:
    case DXIL_RESOURCE_SRV_RAW:
    case DXIL_RESOURCE_SRV_STRUCTURED:
        *type = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        return 1;
    case DXIL_RESOURCE_UAV_TYPED:
    case DXIL_RESOURCE_UAV_RAW:
    case DXIL_RESOURCE_UAV_STRUCTURED:
        *type = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        return 1;
    default:
        return 0;
    }
}

/* @stage_count of @shaders laid out: a graphics pipeline's five, each visible to its own
 * stage, or (@compute) a compute pipeline's one */
static int d3d12_pipeline_layout_stages(const d3d12_pipeline_shader_t* shaders,
                                        uint32_t stage_count, int compute,
                                        d3d12_pipeline_layout_t* layout,
                                        d3d12_pipeline_layout_scratch_t* scratch,
                                        D3D12_ROOT_SIGNATURE_DESC* desc) {
    static const D3D12_ROOT_SIGNATURE_FLAGS deny[D3D12_PIPELINE_STAGES] = {
        D3D12_ROOT_SIGNATURE_FLAG_DENY_VERTEX_SHADER_ROOT_ACCESS,
        D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS,
        D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS,
        D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS,
        D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS};
    uint32_t flags =
        compute ? 0u : (uint32_t)D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    uint32_t range_count = 0;
    uint32_t stage;
    memset(layout, 0, sizeof(*layout));
    memset(desc, 0, sizeof(*desc));
    for (stage = 0; stage < D3D12_PIPELINE_STAGES; stage++) {
        layout->stages[stage].resource_table = D3D12_PIPELINE_NO_TABLE;
        layout->stages[stage].sampler_table = D3D12_PIPELINE_NO_TABLE;
    }
    for (stage = 0; stage < stage_count; stage++) {
        const d3d12_pipeline_shader_t* const shader = &shaders[stage];
        const uint32_t count = shader->bytecode ? shader->resource_count : 0;
        uint32_t pass;
        if (count > DXIL_EMIT_RESOURCES_MAX) {
            return 0;
        }
        /* The stage's buffers and images in one table, then its samplers in another:
         * Direct3D 12 keeps the two kinds in heaps of their own */
        for (pass = 0; pass < 2; pass++) {
            const uint32_t first_range = range_count;
            uint32_t descriptors = 0;
            uint32_t i;
            for (i = 0; i < count; i++) {
                const dxil_resource_binding_t* const resource = &shader->resources[i];
                D3D12_DESCRIPTOR_RANGE_TYPE type;
                D3D12_DESCRIPTOR_RANGE* range;
                if (!d3d12_pipeline_range_type(resource->type, &type) ||
                    resource->upper < resource->lower) {
                    return 0;
                }
                if ((type == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER) != (pass == 1)) {
                    continue;
                }
                range = &scratch->ranges[range_count++];
                range->RangeType = type;
                range->NumDescriptors = resource->upper - resource->lower + 1u;
                range->BaseShaderRegister = resource->lower;
                range->RegisterSpace = resource->space;
                range->OffsetInDescriptorsFromTableStart = descriptors;
                layout->stages[stage].offsets[i] = (uint16_t)descriptors;
                descriptors += range->NumDescriptors;
                if (descriptors > 0xffffu) {
                    return 0;
                }
            }
            if (range_count != first_range) {
                D3D12_ROOT_PARAMETER* const parameter =
                    &scratch->parameters[layout->parameter_count];
                memset(parameter, 0, sizeof(*parameter));
                parameter->ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                parameter->DescriptorTable.NumDescriptorRanges = range_count - first_range;
                parameter->DescriptorTable.pDescriptorRanges = &scratch->ranges[first_range];
                parameter->ShaderVisibility =
                    compute ? D3D12_SHADER_VISIBILITY_ALL : d3d12_pipeline_visibility[stage];
                if (pass == 0) {
                    layout->stages[stage].resource_table = (uint8_t)layout->parameter_count;
                    layout->stages[stage].resource_descriptors = (uint16_t)descriptors;
                } else {
                    layout->stages[stage].sampler_table = (uint8_t)layout->parameter_count;
                    layout->stages[stage].sampler_descriptors = (uint16_t)descriptors;
                }
                layout->parameter_count++;
            }
        }
        if (!compute && layout->stages[stage].resource_table == D3D12_PIPELINE_NO_TABLE &&
            layout->stages[stage].sampler_table == D3D12_PIPELINE_NO_TABLE) {
            /* Said, so that the device need not look */
            flags |= (uint32_t)deny[stage];
        }
    }
    desc->NumParameters = layout->parameter_count;
    desc->pParameters = layout->parameter_count ? scratch->parameters : NULL;
    desc->Flags = (D3D12_ROOT_SIGNATURE_FLAGS)flags;
    return 1;
}

int d3d12_pipeline_layout_build(const d3d12_pipeline_shader_t* shaders,
                                d3d12_pipeline_layout_t* layout,
                                d3d12_pipeline_layout_scratch_t* scratch,
                                D3D12_ROOT_SIGNATURE_DESC* desc) {
    return d3d12_pipeline_layout_stages(shaders, D3D12_PIPELINE_STAGES, 0, layout, scratch, desc);
}

int d3d12_pipeline_layout_build_compute(const d3d12_pipeline_shader_t* shader,
                                        d3d12_pipeline_layout_t* layout,
                                        d3d12_pipeline_layout_scratch_t* scratch,
                                        D3D12_ROOT_SIGNATURE_DESC* desc) {
    return d3d12_pipeline_layout_stages(shader, 1, 1, layout, scratch, desc);
}

static const char d3d12_pipeline_input_semantic[] = "TEXCOORD";

/* The vertex shader's inputs that are read from vertex buffers, as the input layout: the
 * rest of its inputs (the vertex's and the instance's numbers) are the system's */
static int d3d12_pipeline_input_layout(const d3d12_pipeline_key_t* key,
                                       const d3d12_pipeline_shader_t* vertex_shader,
                                       D3D12_INPUT_ELEMENT_DESC* elements, uint32_t* count) {
    uint32_t i;
    *count = 0;
    for (i = 0; i < vertex_shader->input_count; i++) {
        const dxil_signature_element_t* const input = &vertex_shader->inputs[i];
        D3D12_INPUT_ELEMENT_DESC* element;
        uint32_t k;
        if (input->semantic != DXIL_SEMANTIC_ARBITRARY) {
            continue;
        }
        for (k = 0; k < key->vertex_input_count; k++) {
            if (key->vertex_inputs[k].semantic_index == input->index) {
                break;
            }
        }
        if (k == key->vertex_input_count || *count == D3D12_PIPELINE_VERTEX_INPUTS) {
            return 0;
        }
        element = &elements[(*count)++];
        memset(element, 0, sizeof(*element));
        element->SemanticName = d3d12_pipeline_input_semantic;
        element->SemanticIndex = input->index;
        element->Format = (DXGI_FORMAT)key->vertex_inputs[k].format;
        element->InputSlot = key->vertex_inputs[k].buffer_slot;
        element->AlignedByteOffset = key->vertex_inputs[k].offset;
        if (key->vertex_inputs[k].per_instance) {
            element->InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
            element->InstanceDataStepRate = key->vertex_inputs[k].step_rate;
        } else {
            element->InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        }
    }
    return 1;
}

int d3d12_pipeline_desc_build(const d3d12_pipeline_key_t* key,
                              const d3d12_pipeline_shader_t* shaders,
                              ID3D12RootSignature* root_signature, int has_alpha_factor,
                              D3D12_INPUT_ELEMENT_DESC* elements,
                              D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc,
                              d3d12_pipeline_info_t* info) {
    const uint32_t target_count =
        key->target_count < D3D12_PIPELINE_TARGETS ? key->target_count : D3D12_PIPELINE_TARGETS;
    uint32_t element_count = 0;
    int rewrite = LIVERPOOL_D3D12_REWRITE_NONE;
    int culls_everything = 0;
    uint32_t i;
    memset(desc, 0, sizeof(*desc));
    memset(info, 0, sizeof(*info));
    if (!shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode) {
        return D3D12_PIPELINE_NO_VERTEX_SHADER;
    }
    info->topology =
        liverpool_d3d12_topology(key->primitive_type, key->patch_control_points, &rewrite);
    if (info->topology == D3D_PRIMITIVE_TOPOLOGY_UNDEFINED) {
        return D3D12_PIPELINE_NO_TOPOLOGY;
    }
    info->rewrite = (uint8_t)rewrite;
    if (!d3d12_pipeline_input_layout(key, &shaders[D3D12_PIPELINE_STAGE_VERTEX], elements,
                                     &element_count)) {
        return D3D12_PIPELINE_INPUT_MISSING;
    }

    desc->pRootSignature = root_signature;
    desc->VS.pShaderBytecode = shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode;
    desc->VS.BytecodeLength = shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode_size;
    desc->HS.pShaderBytecode = shaders[D3D12_PIPELINE_STAGE_HULL].bytecode;
    desc->HS.BytecodeLength = shaders[D3D12_PIPELINE_STAGE_HULL].bytecode_size;
    desc->DS.pShaderBytecode = shaders[D3D12_PIPELINE_STAGE_DOMAIN].bytecode;
    desc->DS.BytecodeLength = shaders[D3D12_PIPELINE_STAGE_DOMAIN].bytecode_size;
    desc->GS.pShaderBytecode = shaders[D3D12_PIPELINE_STAGE_GEOMETRY].bytecode;
    desc->GS.BytecodeLength = shaders[D3D12_PIPELINE_STAGE_GEOMETRY].bytecode_size;
    desc->PS.pShaderBytecode = shaders[D3D12_PIPELINE_STAGE_PIXEL].bytecode;
    desc->PS.BytecodeLength = shaders[D3D12_PIPELINE_STAGE_PIXEL].bytecode_size;

    if (key->logic_op != LIVERPOOL_LOGIC_COPY) {
        /* A logic operation is one for every target, with no blend beside it: Direct3D 12
         * takes it in the first target's place alone */
        D3D12_RENDER_TARGET_BLEND_DESC* const target = &desc->BlendState.RenderTarget[0];
        liverpool_d3d12_blend_target(0, key->target_number_formats[0], key->target_write_masks[0],
                                     0, 0, has_alpha_factor, target, NULL);
        target->LogicOpEnable = TRUE;
        target->LogicOp = liverpool_d3d12_logic_op(key->logic_op);
    } else {
        desc->BlendState.IndependentBlendEnable = TRUE;
        for (i = 0; i < D3D12_PIPELINE_TARGETS; i++) {
            int wants_alpha_constant = 0;
            if (i < target_count) {
                liverpool_d3d12_blend_target(key->blend_controls[i], key->target_number_formats[i],
                                             key->target_write_masks[i], 0, 0, has_alpha_factor,
                                             &desc->BlendState.RenderTarget[i],
                                             &wants_alpha_constant);
            } else {
                /* Not there: the one state for no blend, nothing written */
                liverpool_d3d12_blend_target(0, LIVERPOOL_NUMBER_UNORM, 0, 0, 0, has_alpha_factor,
                                             &desc->BlendState.RenderTarget[i], NULL);
            }
            if (wants_alpha_constant) {
                info->wants_alpha_constant = 1;
            }
        }
    }
    desc->BlendState.AlphaToCoverageEnable = key->alpha_to_coverage;
    desc->SampleMask = 0xffffffffu;

    liverpool_d3d12_rasterizer(key->polygon_control, key->primitive_type, key->depth_clip_enable,
                               &desc->RasterizerState, &culls_everything);
    info->culls_everything = (uint8_t)culls_everything;
    desc->RasterizerState.DepthBias = key->depth_bias;
    desc->RasterizerState.DepthBiasClamp = key->depth_bias_clamp;
    desc->RasterizerState.SlopeScaledDepthBias = key->depth_bias_slope;
    desc->RasterizerState.MultisampleEnable = key->sample_count > 1;

    liverpool_d3d12_depth_stencil(
        key->depth_control, key->stencil_control, key->stencil_ref_mask_front,
        key->depth_format != DXGI_FORMAT_UNKNOWN && key->depth_present,
        key->depth_format != DXGI_FORMAT_UNKNOWN && key->stencil_present, &desc->DepthStencilState);

    desc->InputLayout.pInputElementDescs = element_count ? elements : NULL;
    desc->InputLayout.NumElements = element_count;
    desc->PrimitiveTopologyType = liverpool_d3d12_topology_type(key->primitive_type);
    desc->IBStripCutValue = key->strip_cut == D3D12_PIPELINE_STRIP_CUT_16
                                ? D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF
                            : key->strip_cut == D3D12_PIPELINE_STRIP_CUT_32
                                ? D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF
                                : D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    desc->NumRenderTargets = target_count;
    for (i = 0; i < target_count; i++) {
        desc->RTVFormats[i] = (DXGI_FORMAT)key->target_formats[i];
    }
    desc->DSVFormat = (DXGI_FORMAT)key->depth_format;
    desc->SampleDesc.Count = key->sample_count ? key->sample_count : 1u;
    return D3D12_PIPELINE_OK;
}

#ifdef _WIN32
typedef HRESULT(WINAPI* d3d12_pipeline_serialize_fn)(const D3D12_ROOT_SIGNATURE_DESC*,
                                                     D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**,
                                                     ID3DBlob**);
#endif

ID3D12RootSignature* d3d12_pipeline_root_signature_create(d3d12_device_t* device,
                                                          const D3D12_ROOT_SIGNATURE_DESC* desc) {
    ID3D12RootSignature* root_signature = NULL;
    ID3DBlob* blob = NULL;
    HRESULT hr;
#ifdef _WIN32
    /* In the library the device came from, which is loaded and not linked */
    const d3d12_pipeline_serialize_fn serialize =
        (d3d12_pipeline_serialize_fn)(void*)GetProcAddress(device->d3d12_module,
                                                           "D3D12SerializeRootSignature");
    if (!serialize) {
        return NULL;
    }
    hr = serialize(desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL);
#else
    hr = D3D12SerializeRootSignature(desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL);
#endif
    if (FAILED(hr) || !blob) {
        return NULL;
    }
    hr = ID3D12Device_CreateRootSignature(device->device, 0, ID3D10Blob_GetBufferPointer(blob),
                                          ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                          (void**)&root_signature);
    ID3D10Blob_Release(blob);
    return SUCCEEDED(hr) ? root_signature : NULL;
}

void d3d12_pipeline_key_reduce(d3d12_pipeline_key_t* key) {
    const int has_format = key->depth_format != DXGI_FORMAT_UNKNOWN;
    const int has_depth = has_format && key->depth_present && (key->depth_control & 2u);
    const int has_stencil = has_format && key->stencil_present && (key->depth_control & 1u);
    const uint32_t control = key->depth_control;
    const uint32_t polygon = key->polygon_control;
    int is_filled = 1;
    if ((polygon >> 3) & 3u) {
        is_filled = ((polygon >> 5) & 7u) == LIVERPOOL_POLYGON_FILL;
    }
    /* Which side is the front is the shader's and the stencil's too */
    key->polygon_control =
        (polygon & (liverpool_d3d12_primitive_culled(key->primitive_type) ? 7u : 4u)) |
        (is_filled ? 0u : 1u << 3 | (uint32_t)LIVERPOOL_POLYGON_LINE << 5);
    key->primitive_type = (uint8_t)liverpool_d3d12_primitive_class(key->primitive_type);
    key->depth_control = has_format && key->depth_present ? control & 8u : 0u; /* the bounds */
    if (has_depth) {
        key->depth_control |= control & 0x76u;
    }
    if (has_stencil) {
        key->depth_control |= control & 0x781u;
        if (control & 0x80u) {
            key->depth_control |= control & 0x700000u;
        } else {
            key->stencil_control &= 0xfffu;
        }
        key->stencil_control &= 0xffffffu;
        key->stencil_ref_mask_front &= 0xffff00u;
    } else {
        key->stencil_control = 0;
        key->stencil_ref_mask_front = 0;
    }
}

int d3d12_pipeline_has_depth_bounds(const d3d12_pipeline_key_t* key) {
    return (key->depth_control >> 3 & 1u) && key->depth_present &&
           key->depth_format != DXGI_FORMAT_UNKNOWN;
}

#ifdef __ID3D12Device2_INTERFACE_DEFINED__
#define D3D12_PIPELINE_PUT(place, type, value)                                                     \
    ((place).part.kind = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_##type, (place).part.is = (value))

static HRESULT d3d12_pipeline_stream_create(ID3D12Device* device,
                                            const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc,
                                            int has_test, ID3D12PipelineState** state) {
    d3d12_pipeline_stream_t stream;
    D3D12_PIPELINE_STATE_STREAM_DESC whole;
    D3D12_DEPTH_STENCIL_DESC1* const depth = &stream.depth.part.is;
    ID3D12Device2* device2 = NULL;
    HRESULT hr = ID3D12Device_QueryInterface(device, &IID_ID3D12Device2, (void**)&device2);
    if (FAILED(hr)) {
        return hr;
    }
    memset(&stream, 0, sizeof(stream));
    D3D12_PIPELINE_PUT(stream.root, ROOT_SIGNATURE, desc->pRootSignature);
    D3D12_PIPELINE_PUT(stream.shaders[D3D12_PIPELINE_STAGE_VERTEX], VS, desc->VS);
    D3D12_PIPELINE_PUT(stream.shaders[D3D12_PIPELINE_STAGE_PIXEL], PS, desc->PS);
    D3D12_PIPELINE_PUT(stream.shaders[D3D12_PIPELINE_STAGE_DOMAIN], DS, desc->DS);
    D3D12_PIPELINE_PUT(stream.shaders[D3D12_PIPELINE_STAGE_HULL], HS, desc->HS);
    D3D12_PIPELINE_PUT(stream.shaders[D3D12_PIPELINE_STAGE_GEOMETRY], GS, desc->GS);
    D3D12_PIPELINE_PUT(stream.blend, BLEND, desc->BlendState);
    D3D12_PIPELINE_PUT(stream.sample_mask, SAMPLE_MASK, desc->SampleMask);
    D3D12_PIPELINE_PUT(stream.rasterizer, RASTERIZER, desc->RasterizerState);
    stream.depth.part.kind = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1;
    depth->DepthEnable = desc->DepthStencilState.DepthEnable;
    depth->DepthWriteMask = desc->DepthStencilState.DepthWriteMask;
    depth->DepthFunc = desc->DepthStencilState.DepthFunc;
    depth->StencilEnable = desc->DepthStencilState.StencilEnable;
    depth->StencilReadMask = desc->DepthStencilState.StencilReadMask;
    depth->StencilWriteMask = desc->DepthStencilState.StencilWriteMask;
    depth->FrontFace = desc->DepthStencilState.FrontFace;
    depth->BackFace = desc->DepthStencilState.BackFace;
    depth->DepthBoundsTestEnable = has_test;
    D3D12_PIPELINE_PUT(stream.inputs, INPUT_LAYOUT, desc->InputLayout);
    D3D12_PIPELINE_PUT(stream.strip_cut, IB_STRIP_CUT_VALUE, desc->IBStripCutValue);
    D3D12_PIPELINE_PUT(stream.topology, PRIMITIVE_TOPOLOGY, desc->PrimitiveTopologyType);
    stream.targets.part.kind = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS;
    memcpy(stream.targets.part.is.formats, desc->RTVFormats, sizeof(desc->RTVFormats));
    stream.targets.part.is.count = desc->NumRenderTargets;
    D3D12_PIPELINE_PUT(stream.depth_format, DEPTH_STENCIL_FORMAT, desc->DSVFormat);
    D3D12_PIPELINE_PUT(stream.samples, SAMPLE_DESC, desc->SampleDesc);
    D3D12_PIPELINE_PUT(stream.blob, CACHED_PSO, desc->CachedPSO);
    whole.SizeInBytes = sizeof(stream);
    whole.pPipelineStateSubobjectStream = &stream;
    hr =
        ID3D12Device2_CreatePipelineState(device2, &whole, &IID_ID3D12PipelineState, (void**)state);
    ID3D12Device2_Release(device2);
    return hr;
}
#endif

ID3D12PipelineState* d3d12_pipeline_state_create(d3d12_device_t* device,
                                                 const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc,
                                                 int has_depth_bounds) {
    ID3D12PipelineState* state = NULL;
    HRESULT hr;
#ifdef __ID3D12Device2_INTERFACE_DEFINED__
    if (has_depth_bounds) {
        hr = d3d12_pipeline_stream_create(device->device, desc, device->caps.depth_bounds, &state);
        if (SUCCEEDED(hr) || device->caps.depth_bounds) {
            return SUCCEEDED(hr) ? state : NULL;
        }
        state = NULL; /* a device of before there was such a test */
    }
#else
    (void)has_depth_bounds;
#endif
    hr = ID3D12Device_CreateGraphicsPipelineState(device->device, desc, &IID_ID3D12PipelineState,
                                                  (void**)&state);
    return SUCCEEDED(hr) ? state : NULL;
}

int d3d12_pipeline_create(d3d12_pipeline_t* pipeline, d3d12_device_t* device,
                          const d3d12_pipeline_key_t* key, const d3d12_pipeline_shader_t* shaders,
                          int has_alpha_factor, const d3d12_pipeline_driver_blob_t* driver_blob,
                          d3d12_pipeline_layout_scratch_t* scratch) {
    D3D12_INPUT_ELEMENT_DESC elements[D3D12_PIPELINE_VERTEX_INPUTS];
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
    D3D12_ROOT_SIGNATURE_DESC root_desc;
    int result;
    memset(pipeline, 0, sizeof(*pipeline));
    /* The state first, with no root signature: what cannot be described is found before
     * the device is asked for anything */
    result = d3d12_pipeline_desc_build(key, shaders, NULL, has_alpha_factor, elements, &desc,
                                       &pipeline->info);
    if (result != D3D12_PIPELINE_OK) {
        memset(pipeline, 0, sizeof(*pipeline));
        return result;
    }
    if (!d3d12_pipeline_layout_build(shaders, &pipeline->layout, scratch, &root_desc)) {
        memset(pipeline, 0, sizeof(*pipeline));
        return D3D12_PIPELINE_NO_LAYOUT;
    }
    pipeline->root_signature = d3d12_pipeline_root_signature_create(device, &root_desc);
    if (!pipeline->root_signature) {
        memset(pipeline, 0, sizeof(*pipeline));
        return D3D12_PIPELINE_NO_ROOT_SIGNATURE;
    }
    desc.pRootSignature = pipeline->root_signature;
    if (driver_blob && driver_blob->bytes && driver_blob->size) {
        desc.CachedPSO.pCachedBlob = driver_blob->bytes;
        desc.CachedPSO.CachedBlobSizeInBytes = driver_blob->size;
        pipeline->state =
            d3d12_pipeline_state_create(device, &desc, d3d12_pipeline_has_depth_bounds(key));
        pipeline->from_driver_blob = pipeline->state != NULL;
        desc.CachedPSO.pCachedBlob = NULL;
        desc.CachedPSO.CachedBlobSizeInBytes = 0;
    }
    if (!pipeline->state) {
        pipeline->state =
            d3d12_pipeline_state_create(device, &desc, d3d12_pipeline_has_depth_bounds(key));
    }
    if (!pipeline->state) {
        ID3D12RootSignature_Release(pipeline->root_signature);
        memset(pipeline, 0, sizeof(*pipeline));
        return D3D12_PIPELINE_REFUSED;
    }
    return D3D12_PIPELINE_OK;
}

int d3d12_pipeline_create_compute(d3d12_pipeline_t* pipeline, d3d12_device_t* device,
                                  const d3d12_pipeline_shader_t* shader,
                                  const d3d12_pipeline_driver_blob_t* driver_blob,
                                  d3d12_pipeline_layout_scratch_t* scratch) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc;
    D3D12_ROOT_SIGNATURE_DESC root_desc;
    HRESULT hr = E_FAIL;
    memset(pipeline, 0, sizeof(*pipeline));
    if (!shader->bytecode) {
        return D3D12_PIPELINE_NO_VERTEX_SHADER;
    }
    if (!d3d12_pipeline_layout_build_compute(shader, &pipeline->layout, scratch, &root_desc)) {
        memset(pipeline, 0, sizeof(*pipeline));
        return D3D12_PIPELINE_NO_LAYOUT;
    }
    pipeline->root_signature = d3d12_pipeline_root_signature_create(device, &root_desc);
    if (!pipeline->root_signature) {
        memset(pipeline, 0, sizeof(*pipeline));
        return D3D12_PIPELINE_NO_ROOT_SIGNATURE;
    }
    memset(&desc, 0, sizeof(desc));
    desc.pRootSignature = pipeline->root_signature;
    desc.CS.pShaderBytecode = shader->bytecode;
    desc.CS.BytecodeLength = shader->bytecode_size;
    if (driver_blob && driver_blob->bytes && driver_blob->size) {
        desc.CachedPSO.pCachedBlob = driver_blob->bytes;
        desc.CachedPSO.CachedBlobSizeInBytes = driver_blob->size;
        hr = ID3D12Device_CreateComputePipelineState(
            device->device, &desc, &IID_ID3D12PipelineState, (void**)&pipeline->state);
        pipeline->from_driver_blob = SUCCEEDED(hr) && pipeline->state != NULL;
        desc.CachedPSO.pCachedBlob = NULL;
        desc.CachedPSO.CachedBlobSizeInBytes = 0;
    }
    if (FAILED(hr) || !pipeline->state) {
        pipeline->state = NULL;
        hr = ID3D12Device_CreateComputePipelineState(
            device->device, &desc, &IID_ID3D12PipelineState, (void**)&pipeline->state);
    }
    if (FAILED(hr) || !pipeline->state) {
        ID3D12RootSignature_Release(pipeline->root_signature);
        memset(pipeline, 0, sizeof(*pipeline));
        return D3D12_PIPELINE_REFUSED;
    }
    return D3D12_PIPELINE_OK;
}

ID3DBlob* d3d12_pipeline_driver_blob(const d3d12_pipeline_t* pipeline) {
    ID3DBlob* blob = NULL;
    if (!pipeline->state || FAILED(ID3D12PipelineState_GetCachedBlob(pipeline->state, &blob))) {
        return NULL;
    }
    return blob;
}

void d3d12_pipeline_destroy(d3d12_pipeline_t* pipeline) {
    if (pipeline->state) {
        ID3D12PipelineState_Release(pipeline->state);
    }
    if (pipeline->root_signature) {
        ID3D12RootSignature_Release(pipeline->root_signature);
    }
    memset(pipeline, 0, sizeof(*pipeline));
}
