/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A pipeline of the Direct3D 12 renderer (d3d12_pipeline.c): the layout of two stages'
 * resources and the root signature it describes, which is made for real through vkd3d; and
 * the state a key and its shaders come to. The shaders here are descriptions alone, as
 * dxil_emit gives them: vkd3d takes no DXIL, so no pipeline is made. That is Windows'. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_pipeline.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_pipeline_test: %s\n", what);
        failures++;
    }
}

static const uint8_t stand_in_bytecode[4] = {'D', 'X', 'B', 'C'};

/* A vertex shader that reads two buffers; a pixel shader that reads a buffer, samples two
 * images, writes a third, and has a sampler of each kind */
static const dxil_resource_binding_t vertex_resources[2] = {
    {DXIL_RESOURCE_SRV_RAW, 0, 0, 0, DXIL_RESOURCE_KIND_RAW_BUFFER, 0, 0},
    {DXIL_RESOURCE_SRV_RAW, 0, 3, 3, DXIL_RESOURCE_KIND_RAW_BUFFER, 0, 0}};
static const dxil_resource_binding_t pixel_resources[6] = {
    {DXIL_RESOURCE_SAMPLER, 0, 0, 0, DXIL_RESOURCE_KIND_SAMPLER, 0, 0},
    {DXIL_RESOURCE_SRV_RAW, 0, 1, 1, DXIL_RESOURCE_KIND_RAW_BUFFER, 0, 0},
    {DXIL_RESOURCE_SRV_TYPED, 1, 0, 1, DXIL_RESOURCE_KIND_TEXTURE_2D, 0, 0},
    {DXIL_RESOURCE_SAMPLER, 1, 1, 1, DXIL_RESOURCE_KIND_SAMPLER, 0, 1},
    {DXIL_RESOURCE_UAV_TYPED, 1, 2, 2, DXIL_RESOURCE_KIND_TEXTURE_2D, 0, 0},
    {DXIL_RESOURCE_CBV, 0, 0, 0, DXIL_RESOURCE_KIND_CBUFFER, 0, 0}};

static dxil_signature_element_t vertex_inputs[3];

static void shaders_init(d3d12_pipeline_shader_t* shaders) {
    memset(shaders, 0, sizeof(*shaders) * D3D12_PIPELINE_STAGES);
    memset(vertex_inputs, 0, sizeof(vertex_inputs));
    vertex_inputs[0].name = "TEXCOORD";
    vertex_inputs[0].index = 2;
    vertex_inputs[1].name = "SV_VertexID";
    vertex_inputs[1].semantic = DXIL_SEMANTIC_VERTEX_ID;
    vertex_inputs[2].name = "TEXCOORD";
    vertex_inputs[2].index = 0;
    shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode = stand_in_bytecode;
    shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode_size = sizeof(stand_in_bytecode);
    shaders[D3D12_PIPELINE_STAGE_VERTEX].resources = vertex_resources;
    shaders[D3D12_PIPELINE_STAGE_VERTEX].resource_count = 2;
    shaders[D3D12_PIPELINE_STAGE_VERTEX].inputs = vertex_inputs;
    shaders[D3D12_PIPELINE_STAGE_VERTEX].input_count = 3;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].bytecode = stand_in_bytecode;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].bytecode_size = sizeof(stand_in_bytecode);
    shaders[D3D12_PIPELINE_STAGE_PIXEL].resources = pixel_resources;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].resource_count = 6;
}

static d3d12_pipeline_layout_scratch_t scratch;

static void key_fill(d3d12_pipeline_key_t* key);

static void test_layout(void) {
    static dxil_resource_binding_t many[DXIL_EMIT_RESOURCES_MAX + 1];
    static const dxil_resource_binding_t unknown = {99, 0, 0, 0, 0, 0, 0};
    d3d12_pipeline_shader_t shaders[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_layout_t layout;
    D3D12_ROOT_SIGNATURE_DESC desc;
    d3d12_device_t device;
    char why[96];
    const D3D12_ROOT_PARAMETER* parameter;
    const D3D12_DESCRIPTOR_RANGE* range;
    shaders_init(shaders);
    check(d3d12_pipeline_layout_build(shaders, &layout, &scratch, &desc), "a layout");
    check(layout.parameter_count == 3 && desc.NumParameters == 3 &&
              desc.pParameters == scratch.parameters,
          "a table of the vertex stage's, and two of the pixel stage's");
    check(layout.stages[D3D12_PIPELINE_STAGE_VERTEX].resource_table == 0 &&
              layout.stages[D3D12_PIPELINE_STAGE_VERTEX].sampler_table == D3D12_PIPELINE_NO_TABLE &&
              layout.stages[D3D12_PIPELINE_STAGE_VERTEX].resource_descriptors == 2 &&
              layout.stages[D3D12_PIPELINE_STAGE_VERTEX].offsets[0] == 0 &&
              layout.stages[D3D12_PIPELINE_STAGE_VERTEX].offsets[1] == 1,
          "the vertex stage's two buffers, one after the other");
    check(layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_table == 1 &&
              layout.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_table == 2 &&
              layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_descriptors == 5 &&
              layout.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_descriptors == 2,
          "the pixel stage's tables and how much they hold");
    check(layout.stages[D3D12_PIPELINE_STAGE_PIXEL].offsets[1] == 0 &&
              layout.stages[D3D12_PIPELINE_STAGE_PIXEL].offsets[2] == 1 &&
              layout.stages[D3D12_PIPELINE_STAGE_PIXEL].offsets[4] == 3 &&
              layout.stages[D3D12_PIPELINE_STAGE_PIXEL].offsets[5] == 4 &&
              layout.stages[D3D12_PIPELINE_STAGE_PIXEL].offsets[0] == 0 &&
              layout.stages[D3D12_PIPELINE_STAGE_PIXEL].offsets[3] == 1,
          "each resource's place in its table, two images taking two places");
    check(layout.stages[D3D12_PIPELINE_STAGE_HULL].resource_table == D3D12_PIPELINE_NO_TABLE &&
              layout.stages[D3D12_PIPELINE_STAGE_GEOMETRY].sampler_table == D3D12_PIPELINE_NO_TABLE,
          "no table for a stage there is not");
    parameter = &desc.pParameters[1];
    range = parameter->DescriptorTable.pDescriptorRanges;
    check(parameter->ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE &&
              parameter->ShaderVisibility == D3D12_SHADER_VISIBILITY_PIXEL &&
              parameter->DescriptorTable.NumDescriptorRanges == 4,
          "the pixel stage's table is the pixel stage's alone");
    check(range[0].RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV && range[0].NumDescriptors == 1 &&
              range[0].BaseShaderRegister == 1 && range[0].RegisterSpace == 0 &&
              range[1].RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV &&
              range[1].NumDescriptors == 2 && range[1].BaseShaderRegister == 0 &&
              range[1].RegisterSpace == 1 && range[1].OffsetInDescriptorsFromTableStart == 1 &&
              range[2].RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_UAV &&
              range[2].BaseShaderRegister == 2 && range[2].RegisterSpace == 1 &&
              range[2].OffsetInDescriptorsFromTableStart == 3 &&
              range[3].RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_CBV &&
              range[3].OffsetInDescriptorsFromTableStart == 4,
          "its ranges: the registers and spaces the translator gave");
    range = desc.pParameters[2].DescriptorTable.pDescriptorRanges;
    check(desc.pParameters[2].DescriptorTable.NumDescriptorRanges == 2 &&
              range[0].RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER &&
              range[0].RegisterSpace == 0 && range[0].BaseShaderRegister == 0 &&
              range[1].RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER &&
              range[1].RegisterSpace == 1 && range[1].BaseShaderRegister == 1 &&
              range[1].OffsetInDescriptorsFromTableStart == 1,
          "the samplers in a table of their own, the comparing one in its own space");
    check(desc.pParameters[0].ShaderVisibility == D3D12_SHADER_VISIBILITY_VERTEX,
          "the vertex stage's table is the vertex stage's");
    check((desc.Flags & D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT) &&
              (desc.Flags & D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS) &&
              (desc.Flags & D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS) &&
              (desc.Flags & D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS) &&
              !(desc.Flags & D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS) &&
              !(desc.Flags & D3D12_ROOT_SIGNATURE_FLAG_DENY_VERTEX_SHADER_ROOT_ACCESS),
          "stages with nothing in the root signature are said to have nothing");

    /* The device takes it */
    why[0] = 0;
    if (d3d12_device_create(&device, NULL, why, sizeof(why))) {
        ID3D12RootSignature* const root_signature =
            d3d12_pipeline_root_signature_create(&device, &desc);
        check(root_signature != NULL, "the device makes the root signature described");
        if (root_signature) {
            ID3D12RootSignature_Release(root_signature);
        }
        /* And one with nothing in it: shaders that read no resource */
        shaders[D3D12_PIPELINE_STAGE_VERTEX].resource_count = 0;
        shaders[D3D12_PIPELINE_STAGE_PIXEL].resource_count = 0;
        check(d3d12_pipeline_layout_build(shaders, &layout, &scratch, &desc) &&
                  layout.parameter_count == 0 && desc.pParameters == NULL,
              "a layout of nothing");
        {
            ID3D12RootSignature* const empty = d3d12_pipeline_root_signature_create(&device, &desc);
            check(empty != NULL, "and its root signature");
            if (empty) {
                ID3D12RootSignature_Release(empty);
            }
        }
        /* A whole pipeline: what cannot be described is found with nothing asked of the
         * device, and a pipeline the device refuses (the stand-in shaders are no shaders)
         * leaves nothing behind */
        {
            static d3d12_pipeline_t pipeline;
            d3d12_pipeline_key_t key;
            shaders_init(shaders);
            key_fill(&key);
            key.primitive_type = LIVERPOOL_PRIMITIVE_NONE;
            check(d3d12_pipeline_create(&pipeline, &device, &key, shaders, 0, NULL, &scratch) ==
                          D3D12_PIPELINE_NO_TOPOLOGY &&
                      !pipeline.state && !pipeline.root_signature,
                  "a pipeline that cannot be described is not asked for");
            key_fill(&key);
            check(d3d12_pipeline_create(&pipeline, &device, &key, shaders, 0, NULL, &scratch) ==
                          D3D12_PIPELINE_REFUSED &&
                      !pipeline.state && !pipeline.root_signature,
                  "a pipeline the device refuses leaves nothing behind");
            d3d12_pipeline_destroy(&pipeline);
        }
        /* A compute shader's resources: one stage's, seen by every stage there is */
        {
            static d3d12_pipeline_t pipeline;
            d3d12_pipeline_shader_t compute;
            ID3D12RootSignature* root_signature;
            memset(&compute, 0, sizeof(compute));
            compute.bytecode = stand_in_bytecode;
            compute.bytecode_size = sizeof(stand_in_bytecode);
            compute.resources = pixel_resources;
            compute.resource_count = 6;
            check(d3d12_pipeline_layout_build_compute(&compute, &layout, &scratch, &desc) &&
                      layout.parameter_count == 2 && layout.stages[0].resource_table == 0 &&
                      layout.stages[0].sampler_table == 1 &&
                      layout.stages[0].resource_descriptors == 5 &&
                      layout.stages[1].resource_table == D3D12_PIPELINE_NO_TABLE &&
                      desc.pParameters[0].ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL &&
                      desc.Flags == 0,
                  "a compute shader's layout");
            root_signature = d3d12_pipeline_root_signature_create(&device, &desc);
            check(root_signature != NULL, "and its root signature");
            if (root_signature) {
                ID3D12RootSignature_Release(root_signature);
            }
            check(d3d12_pipeline_create_compute(&pipeline, &device, &compute, NULL, &scratch) ==
                          D3D12_PIPELINE_REFUSED &&
                      !pipeline.state && !pipeline.root_signature,
                  "a compute pipeline the device refuses leaves nothing behind");
            check(d3d12_pipeline_driver_blob(&pipeline) == NULL,
                  "nothing of the driver's to keep of a pipeline that is not");
        }
        d3d12_device_destroy(&device);
    } else {
        printf("d3d12_pipeline_test: no device (%s), the root signature is not made\n", why);
    }

    shaders_init(shaders);
    memset(many, 0, sizeof(many));
    shaders[D3D12_PIPELINE_STAGE_PIXEL].resources = many;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].resource_count = DXIL_EMIT_RESOURCES_MAX + 1;
    check(!d3d12_pipeline_layout_build(shaders, &layout, &scratch, &desc),
          "more resources than a stage may have: refused");
    shaders[D3D12_PIPELINE_STAGE_PIXEL].resources = &unknown;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].resource_count = 1;
    check(!d3d12_pipeline_layout_build(shaders, &layout, &scratch, &desc),
          "a resource of no kind there is a table for: refused");
}

static void key_fill(d3d12_pipeline_key_t* key) {
    d3d12_pipeline_key_init(key);
    key->stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = 0x1111;
    key->stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = 0x2222;
    key->target_count = 2;
    key->target_formats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    key->target_formats[1] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    key->target_number_formats[0] = LIVERPOOL_NUMBER_UNORM;
    key->target_number_formats[1] = LIVERPOOL_NUMBER_FLOAT;
    key->target_write_masks[0] = 0xf;
    key->target_write_masks[1] = 0x3;
    /* Target 0 blends the usual way; target 1 does not */
    key->blend_controls[0] =
        LIVERPOOL_BLEND_SRC_ALPHA | LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA << 8 | 1u << 30;
    key->depth_format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    key->depth_present = 1;
    key->stencil_present = 1;
    key->sample_count = 1;
    key->primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_FAN;
    key->depth_clip_enable = 1;
    key->polygon_control = 1u << 1; /* back faces culled */
    key->depth_control = 1u << 1 | 1u << 2 | LIVERPOOL_COMPARE_LESS << 4;
    key->depth_bias = 3;
    key->depth_bias_slope = 1.5f;
    key->vertex_input_count = 3;
    key->vertex_inputs[0].semantic_index = 0;
    key->vertex_inputs[0].buffer_slot = 0;
    key->vertex_inputs[0].format = DXGI_FORMAT_R32G32B32_FLOAT;
    key->vertex_inputs[0].offset = 0;
    key->vertex_inputs[1].semantic_index = 5; /* one the shader does not read */
    key->vertex_inputs[1].format = DXGI_FORMAT_R8G8B8A8_UNORM;
    key->vertex_inputs[2].semantic_index = 2;
    key->vertex_inputs[2].buffer_slot = 1;
    key->vertex_inputs[2].format = DXGI_FORMAT_R16G16_FLOAT;
    key->vertex_inputs[2].offset = 12;
    key->vertex_inputs[2].per_instance = 1;
    key->vertex_inputs[2].step_rate = 4;
}

static void test_desc(void) {
    d3d12_pipeline_shader_t shaders[D3D12_PIPELINE_STAGES];
    D3D12_INPUT_ELEMENT_DESC elements[D3D12_PIPELINE_VERTEX_INPUTS];
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
    d3d12_pipeline_info_t info;
    d3d12_pipeline_key_t key;
    d3d12_pipeline_key_t same;
    ID3D12RootSignature* const stand_in_root = (ID3D12RootSignature*)(void*)&failures;
    shaders_init(shaders);
    key_fill(&key);
    memset(&same, 0xa5, sizeof(same));
    key_fill(&same);
    check(memcmp(&key, &same, sizeof(key)) == 0, "equal keys are equal bytes");

    check(d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info) ==
              D3D12_PIPELINE_OK,
          "a pipeline's state");
    check(desc.pRootSignature == stand_in_root && desc.VS.pShaderBytecode == stand_in_bytecode &&
              desc.VS.BytecodeLength == 4 && desc.PS.pShaderBytecode == stand_in_bytecode &&
              desc.GS.pShaderBytecode == NULL && desc.HS.BytecodeLength == 0,
          "its shaders and root signature");
    check(desc.InputLayout.NumElements == 2 && desc.InputLayout.pInputElementDescs == elements &&
              strcmp(elements[0].SemanticName, "TEXCOORD") == 0 && elements[0].SemanticIndex == 2 &&
              elements[0].Format == DXGI_FORMAT_R16G16_FLOAT && elements[0].InputSlot == 1 &&
              elements[0].AlignedByteOffset == 12 &&
              elements[0].InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA &&
              elements[0].InstanceDataStepRate == 4 && elements[1].SemanticIndex == 0 &&
              elements[1].Format == DXGI_FORMAT_R32G32B32_FLOAT && elements[1].InputSlot == 0 &&
              elements[1].InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA &&
              elements[1].InstanceDataStepRate == 0,
          "the input layout: what the shader reads from vertex buffers, and no more");
    check(desc.PrimitiveTopologyType == D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE &&
              info.topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
              info.rewrite == LIVERPOOL_D3D12_REWRITE_FAN && !info.culls_everything &&
              !info.wants_alpha_constant,
          "a fan: triangles, drawn as a list indexed anew");
    check(desc.NumRenderTargets == 2 && desc.RTVFormats[0] == DXGI_FORMAT_R8G8B8A8_UNORM &&
              desc.RTVFormats[1] == DXGI_FORMAT_R16G16B16A16_FLOAT &&
              desc.RTVFormats[2] == DXGI_FORMAT_UNKNOWN &&
              desc.DSVFormat == DXGI_FORMAT_D32_FLOAT_S8X24_UINT && desc.SampleDesc.Count == 1 &&
              desc.SampleMask == 0xffffffffu,
          "its targets");
    check(desc.BlendState.IndependentBlendEnable && desc.BlendState.RenderTarget[0].BlendEnable &&
              desc.BlendState.RenderTarget[0].SrcBlend == D3D12_BLEND_SRC_ALPHA &&
              desc.BlendState.RenderTarget[0].DestBlend == D3D12_BLEND_INV_SRC_ALPHA &&
              desc.BlendState.RenderTarget[0].RenderTargetWriteMask == 0xf &&
              !desc.BlendState.RenderTarget[1].BlendEnable &&
              desc.BlendState.RenderTarget[1].RenderTargetWriteMask == 0x3 &&
              !desc.BlendState.RenderTarget[2].BlendEnable &&
              desc.BlendState.RenderTarget[2].RenderTargetWriteMask == 0 &&
              !desc.BlendState.RenderTarget[0].LogicOpEnable,
          "each target's blend, and nothing written to a target there is not");
    check(desc.RasterizerState.CullMode == D3D12_CULL_MODE_BACK &&
              desc.RasterizerState.FillMode == D3D12_FILL_MODE_SOLID &&
              desc.RasterizerState.FrontCounterClockwise && desc.RasterizerState.DepthClipEnable &&
              desc.RasterizerState.DepthBias == 3 &&
              desc.RasterizerState.SlopeScaledDepthBias == 1.5f &&
              !desc.RasterizerState.MultisampleEnable,
          "the rasterizer's state, with the depth bias");
    check(desc.DepthStencilState.DepthEnable &&
              desc.DepthStencilState.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL &&
              desc.DepthStencilState.DepthFunc == D3D12_COMPARISON_FUNC_LESS &&
              !desc.DepthStencilState.StencilEnable,
          "the depth test");

    /* Which samples are drawn by the alpha */
    check(!desc.BlendState.AlphaToCoverageEnable, "not by the alpha");
    key.alpha_to_coverage = 1;
    d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info);
    check(desc.BlendState.AlphaToCoverageEnable, "the samples drawn by the alpha");
    key.alpha_to_coverage = 0;

    /* A logic operation: one for all targets, in the first one's place, and no blend */
    key.logic_op = LIVERPOOL_LOGIC_XOR;
    d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info);
    check(!desc.BlendState.IndependentBlendEnable &&
              desc.BlendState.RenderTarget[0].LogicOpEnable &&
              (uint32_t)desc.BlendState.RenderTarget[0].LogicOp == 10 &&
              !desc.BlendState.RenderTarget[0].BlendEnable &&
              desc.BlendState.RenderTarget[0].RenderTargetWriteMask == 0xf,
          "a logic operation in place of the blend");
    key.logic_op = LIVERPOOL_LOGIC_COPY;

    /* No depth in the target: no test, whatever the register says; more samples */
    key.depth_format = DXGI_FORMAT_UNKNOWN;
    key.sample_count = 4;
    key.polygon_control = 3; /* both faces culled */
    key.blend_controls[1] = LIVERPOOL_BLEND_CONSTANT_ALPHA | LIVERPOOL_BLEND_ONE << 8 | 1u << 30;
    d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info);
    check(!desc.DepthStencilState.DepthEnable && desc.DSVFormat == DXGI_FORMAT_UNKNOWN &&
              desc.SampleDesc.Count == 4 && desc.RasterizerState.MultisampleEnable,
          "no depth target, four samples");
    check(info.culls_everything && desc.RasterizerState.CullMode == D3D12_CULL_MODE_NONE &&
              info.wants_alpha_constant,
          "both faces culled and the constant's alpha wanted: said for the draws to see to");

    /* What cannot be described */
    key_fill(&key);
    key.vertex_input_count = 1; /* the shader's TEXCOORD2 is not there */
    check(d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info) ==
              D3D12_PIPELINE_INPUT_MISSING,
          "an input the shader reads and the key has not");
    key_fill(&key);
    key.primitive_type = LIVERPOOL_PRIMITIVE_NONE;
    check(d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info) ==
              D3D12_PIPELINE_NO_TOPOLOGY,
          "no primitive");
    key.primitive_type = LIVERPOOL_PRIMITIVE_PATCH;
    check(d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info) ==
              D3D12_PIPELINE_NO_TOPOLOGY,
          "a patch with no control points");
    key.patch_control_points = 4;
    check(d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info) ==
                  D3D12_PIPELINE_OK &&
              desc.PrimitiveTopologyType == D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH &&
              (uint32_t)info.topology == 36,
          "a patch of four control points");
    shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode = NULL;
    check(d3d12_pipeline_desc_build(&key, shaders, stand_in_root, 0, elements, &desc, &info) ==
              D3D12_PIPELINE_NO_VERTEX_SHADER,
          "no vertex shader");
}

static uint32_t reduce_seed = 5;
static uint32_t reduce_pick(uint32_t below) {
    reduce_seed = reduce_seed * 1664525u + 1013904223u;
    return (reduce_seed >> 8) % below;
}

/* A key made less of says the same pipeline, over random ones; and what is told apart by it is
 * another pipeline, but for what it is not meant to see */
static void test_reduce(void) {
    static const uint8_t types[14] = {1, 2, 3, 4, 5, 6, 10, 11, 12, 13, 17, 18, 19, 20};
    static const uint16_t depths[3] = {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_D32_FLOAT,
                                       DXGI_FORMAT_D32_FLOAT_S8X24_UINT};
    static uint8_t kept[2][sizeof(D3D12_GRAPHICS_PIPELINE_STATE_DESC)];
    d3d12_pipeline_shader_t shaders[D3D12_PIPELINE_STAGES];
    ID3D12RootSignature* const stand_in_root = (ID3D12RootSignature*)(void*)&failures;
    uint32_t round;
    uint32_t same = 0;
    d3d12_pipeline_key_t last;
    shaders_init(shaders);
    key_fill(&last);
    for (round = 0; round < 20000u; round++) {
        D3D12_INPUT_ELEMENT_DESC elements[D3D12_PIPELINE_VERTEX_INPUTS];
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
        d3d12_pipeline_info_t info[2];
        d3d12_pipeline_key_t keys[2];
        d3d12_pipeline_key_t again;
        uint32_t i;
        key_fill(&keys[0]);
        keys[0].primitive_type = types[reduce_pick(14)];
        keys[0].depth_format = depths[reduce_pick(3)];
        keys[0].depth_present = (uint8_t)reduce_pick(2);
        keys[0].stencil_present = (uint8_t)reduce_pick(2);
        keys[0].polygon_control = reduce_pick(1u << 11) | reduce_pick(4) << 19;
        keys[0].depth_control = reduce_pick(1u << 12) | reduce_pick(8) << 20 | reduce_pick(2) << 31;
        keys[0].stencil_control = reduce_pick(1u << 12) | reduce_pick(1u << 12) << 12;
        keys[0].stencil_ref_mask_front = reduce_pick(1u << 12) | reduce_pick(1u << 12) << 12;
        keys[1] = keys[0];
        d3d12_pipeline_key_reduce(&keys[1]);
        again = keys[1];
        d3d12_pipeline_key_reduce(&again);
        check(memcmp(&again, &keys[1], sizeof(again)) == 0, "less of it is all there is to it");
        for (i = 0; i < 2; i++) {
            check(d3d12_pipeline_desc_build(&keys[i], shaders, stand_in_root, 0, elements, &desc,
                                            &info[i]) == D3D12_PIPELINE_OK,
                  "a random pipeline's state");
            memcpy(kept[i], &desc, sizeof(desc));
        }
        check(memcmp(kept[0], kept[1], sizeof(desc)) == 0, "the same pipeline of less of its key");
        check(info[0].culls_everything == info[1].culls_everything &&
                  info[0].wants_alpha_constant == info[1].wants_alpha_constant &&
                  d3d12_pipeline_has_depth_bounds(&keys[0]) ==
                      d3d12_pipeline_has_depth_bounds(&keys[1]),
              "and what is said beside it");
        same += memcmp(&last, &keys[1], sizeof(last)) == 0;
        last = keys[1];
    }
    check(same != 0, "random draws that share a pipeline");
}

int main(void) {
    test_layout();
    test_desc();
    test_reduce();
    if (failures) {
        return 1;
    }
    printf("d3d12_pipeline_test: ok\n");
    return 0;
}
