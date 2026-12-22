/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Whether Direct3D 12 takes the DXIL the core writes: the one thing no machine without Windows
 * can say. It builds the renderer's own shaders (src/shader_recompiler/backend/dxil/
 * dxil_host.c) exactly as the core will, and on the display adapter and then on Microsoft's
 * software one (WARP) makes a pipeline of them, draws one triangle over a 64x64 target and
 * reads the target back: every pixel has to be the pixel shader's colour. Run it with no
 * arguments; what it finds is printed and also written to dxil_d3d12_check.txt beside it. With
 * the debug layer installed (Windows' "Graphics Tools" feature) the runtime's own complaints
 * are printed too; without it the results are the same, only less said on a failure.
 *
 * A checking tool, no part of the core. .ci/build-windows-cross.sh builds it after the core,
 * as dxil_d3d12_check.exe; on Windows itself (MSYS2), from the top of the tree:
 *
 *   D=src/shader_recompiler/backend/dxil
 *   cc -std=gnu89 -O2 -static -Isrc -Ilibretro/libretro-common/include \
 *      tools/dxil_d3d12_check.c $D/dxil_host.c $D/dxil_shader.c $D/dxil_parts.c \
 *      $D/dxil_module.c $D/dxil_container.c $D/dxil_bitstream.c \
 *      src/video_core/renderer_d3d12/d3d12_pipeline.c \
 *      src/video_core/renderer_d3d12/liverpool_to_d3d12.c \
 *      -o dxil_d3d12_check.exe -ld3d12 -ldxgi -ldxguid */

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_host.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

#define CHECK_SIZE 64u

static FILE* check_file;

static void say(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    if (check_file) {
        va_start(args, format);
        vfprintf(check_file, format, args);
        va_end(args);
        fflush(check_file);
    }
    fflush(stdout);
}

/* What the debug layer has said since it was last asked */
static void say_messages(ID3D12InfoQueue* queue) {
    UINT64 count;
    UINT64 i;
    if (!queue) {
        return;
    }
    count = ID3D12InfoQueue_GetNumStoredMessages(queue);
    for (i = 0; i < count; i++) {
        SIZE_T length = 0;
        D3D12_MESSAGE* message;
        ID3D12InfoQueue_GetMessage(queue, i, NULL, &length);
        message = (D3D12_MESSAGE*)malloc(length ? length : 1);
        if (message && SUCCEEDED(ID3D12InfoQueue_GetMessage(queue, i, message, &length))) {
            say("    debug layer: %s\n", message->pDescription);
        }
        free(message);
    }
    ID3D12InfoQueue_ClearStoredMessages(queue);
}

typedef struct check_shaders {
    const void* vertex;
    size_t vertex_size;
    const void* pixel;
    size_t pixel_size;
    unsigned char colour[4]; /* what the pixel shader's colour is in the target */
} check_shaders_t;

#define STEP(what, result)                                                                     \
    do {                                                                                       \
        hr = (result);                                                                         \
        if (FAILED(hr)) {                                                                      \
            say("  FAIL  %s: 0x%08lx\n", what, (unsigned long)hr);                            \
            say_messages(info);                                                                \
            goto done;                                                                         \
        }                                                                                      \
    } while (0)

static int check_adapter(IDXGIAdapter1* adapter, const check_shaders_t* shaders) {
    static const float black[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ID3D12Device* device = NULL;
    ID3D12InfoQueue* info = NULL;
    ID3D10Blob* blob = NULL;
    ID3D10Blob* error = NULL;
    ID3D12RootSignature* root = NULL;
    ID3D12PipelineState* pipeline = NULL;
    ID3D12Resource* target = NULL;
    ID3D12Resource* readback = NULL;
    ID3D12DescriptorHeap* heap = NULL;
    ID3D12CommandQueue* queue = NULL;
    ID3D12CommandAllocator* allocator = NULL;
    ID3D12GraphicsCommandList* list = NULL;
    ID3D12Fence* fence = NULL;
    HANDLE event = NULL;
    D3D12_FEATURE_DATA_SHADER_MODEL model;
    D3D12_ROOT_SIGNATURE_DESC root_desc;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline_desc;
    D3D12_HEAP_PROPERTIES heap_properties;
    D3D12_RESOURCE_DESC target_desc;
    D3D12_RESOURCE_DESC buffer_desc;
    D3D12_CLEAR_VALUE clear;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc;
    D3D12_COMMAND_QUEUE_DESC queue_desc;
    D3D12_CPU_DESCRIPTOR_HANDLE view;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
    D3D12_TEXTURE_COPY_LOCATION from;
    D3D12_TEXTURE_COPY_LOCATION to;
    D3D12_RESOURCE_BARRIER barrier;
    D3D12_VIEWPORT viewport;
    D3D12_RECT scissor;
    D3D12_RANGE range;
    ID3D12CommandList* lists[1];
    DXGI_ADAPTER_DESC1 adapter_desc;
    UINT64 total = 0;
    void* mapped = NULL;
    unsigned wrong = 0;
    unsigned x;
    unsigned y;
    int passed = 0;
    HRESULT hr;

    if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &adapter_desc))) {
        say("%ls\n", adapter_desc.Description);
    }
    STEP("the device", D3D12CreateDevice((IUnknown*)adapter, D3D_FEATURE_LEVEL_11_0,
                                         &IID_ID3D12Device, (void**)&device));
    if (FAILED(ID3D12Device_QueryInterface(device, &IID_ID3D12InfoQueue, (void**)&info))) {
        info = NULL;
    }

    model.HighestShaderModel = D3D_SHADER_MODEL_6_2;
    hr = ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_SHADER_MODEL, &model,
                                          sizeof(model));
    if (FAILED(hr) || model.HighestShaderModel < D3D_SHADER_MODEL_6_2) {
        say("  FAIL  shader model 6.2 is not offered (0x%08lx, highest 0x%x)\n",
            (unsigned long)hr, FAILED(hr) ? 0u : (unsigned)model.HighestShaderModel);
        goto done;
    }
    say("  ok    shader model 6.2 is offered\n");

    /* Nothing is bound: a root signature of no parameters */
    memset(&root_desc, 0, sizeof(root_desc));
    STEP("the root signature's description",
         D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
    STEP("the root signature",
         ID3D12Device_CreateRootSignature(device, 0, ID3D10Blob_GetBufferPointer(blob),
                                          ID3D10Blob_GetBufferSize(blob),
                                          &IID_ID3D12RootSignature, (void**)&root));

    /* The pipeline: where the runtime checks both containers and their signatures against
     * each other, and the driver compiles them */
    memset(&pipeline_desc, 0, sizeof(pipeline_desc));
    pipeline_desc.pRootSignature = root;
    pipeline_desc.VS.pShaderBytecode = shaders->vertex;
    pipeline_desc.VS.BytecodeLength = shaders->vertex_size;
    pipeline_desc.PS.pShaderBytecode = shaders->pixel;
    pipeline_desc.PS.BytecodeLength = shaders->pixel_size;
    pipeline_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pipeline_desc.SampleMask = 0xffffffffu;
    pipeline_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline_desc.RasterizerState.DepthClipEnable = TRUE;
    pipeline_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipeline_desc.NumRenderTargets = 1;
    pipeline_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pipeline_desc.SampleDesc.Count = 1;
    STEP("the pipeline (the shaders are not taken)",
         ID3D12Device_CreateGraphicsPipelineState(device, &pipeline_desc,
                                                  &IID_ID3D12PipelineState, (void**)&pipeline));
    say("  ok    the pipeline is made: both shaders are taken\n");
    say_messages(info);

    /* The same pipeline as the renderer makes one (d3d12_pipeline.c): from a key, with the
     * root signature and the state it describes */
    {
        static d3d12_pipeline_layout_scratch_t layout_scratch;
        d3d12_pipeline_shader_t stage_shaders[D3D12_PIPELINE_STAGES];
        d3d12_pipeline_t renderer_pipeline;
        d3d12_pipeline_key_t key;
        d3d12_device_t renderer_device;
        int made;
        memset(&renderer_device, 0, sizeof(renderer_device));
        renderer_device.device = device;
        renderer_device.d3d12_module = LoadLibraryA("d3d12.dll");
        memset(stage_shaders, 0, sizeof(stage_shaders));
        stage_shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode = shaders->vertex;
        stage_shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode_size = shaders->vertex_size;
        stage_shaders[D3D12_PIPELINE_STAGE_PIXEL].bytecode = shaders->pixel;
        stage_shaders[D3D12_PIPELINE_STAGE_PIXEL].bytecode_size = shaders->pixel_size;
        d3d12_pipeline_key_init(&key);
        key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = 1;
        key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = 2;
        key.target_count = 1;
        key.target_formats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        key.target_number_formats[0] = LIVERPOOL_NUMBER_UNORM;
        key.target_write_masks[0] = 0xf;
        key.sample_count = 1;
        key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
        key.depth_clip_enable = 1;
        made = d3d12_pipeline_create(&renderer_pipeline, &renderer_device, &key, stage_shaders, 0,
                                     NULL, &layout_scratch);
        if (renderer_device.d3d12_module) {
            FreeLibrary(renderer_device.d3d12_module);
        }
        if (made != D3D12_PIPELINE_OK) {
            say("  FAIL  the pipeline as the renderer makes it, from a key: reason %d\n", made);
            say_messages(info);
            goto done;
        }
        say("  ok    the pipeline as the renderer makes it, from a key\n");
        say_messages(info);
        /* And again from what the driver made of it, as the cache keeps it between runs */
        {
            ID3DBlob* const driver_blob = d3d12_pipeline_driver_blob(&renderer_pipeline);
            d3d12_pipeline_destroy(&renderer_pipeline);
            if (!driver_blob) {
                say("  note  the driver gives nothing to keep of a pipeline\n");
            } else {
                d3d12_pipeline_driver_blob_t kept;
                kept.bytes = ID3D10Blob_GetBufferPointer(driver_blob);
                kept.size = ID3D10Blob_GetBufferSize(driver_blob);
                renderer_device.d3d12_module = LoadLibraryA("d3d12.dll");
                made = d3d12_pipeline_create(&renderer_pipeline, &renderer_device, &key,
                                             stage_shaders, 0, &kept, &layout_scratch);
                if (renderer_device.d3d12_module) {
                    FreeLibrary(renderer_device.d3d12_module);
                }
                say(made == D3D12_PIPELINE_OK
                        ? "  ok    the pipeline again, from the %lu bytes the driver kept\n"
                        : "  FAIL  the pipeline again, from the %lu bytes the driver kept\n",
                    (unsigned long)kept.size);
                say_messages(info);
                ID3D10Blob_Release(driver_blob);
                if (made != D3D12_PIPELINE_OK) {
                    goto done;
                }
                d3d12_pipeline_destroy(&renderer_pipeline);
            }
        }
    }

    /* The target, and a buffer to read it back into */
    memset(&heap_properties, 0, sizeof(heap_properties));
    heap_properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    memset(&target_desc, 0, sizeof(target_desc));
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = CHECK_SIZE;
    target_desc.Height = CHECK_SIZE;
    target_desc.DepthOrArraySize = 1;
    target_desc.MipLevels = 1;
    target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    target_desc.SampleDesc.Count = 1;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    memset(&clear, 0, sizeof(clear));
    clear.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    STEP("the target",
         ID3D12Device_CreateCommittedResource(device, &heap_properties, D3D12_HEAP_FLAG_NONE,
                                              &target_desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                              &clear, &IID_ID3D12Resource, (void**)&target));
    ID3D12Device_GetCopyableFootprints(device, &target_desc, 0, 1, 0, &footprint, NULL, NULL,
                                       &total);
    heap_properties.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&buffer_desc, 0, sizeof(buffer_desc));
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = total;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    STEP("the buffer to read back into",
         ID3D12Device_CreateCommittedResource(device, &heap_properties, D3D12_HEAP_FLAG_NONE,
                                              &buffer_desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                              NULL, &IID_ID3D12Resource, (void**)&readback));
    memset(&heap_desc, 0, sizeof(heap_desc));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    STEP("the target's view heap",
         ID3D12Device_CreateDescriptorHeap(device, &heap_desc, &IID_ID3D12DescriptorHeap,
                                           (void**)&heap));
    /* Called through the table: the C form of this method takes where to put its result */
    heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap, &view);
    ID3D12Device_CreateRenderTargetView(device, target, NULL, view);

    memset(&queue_desc, 0, sizeof(queue_desc));
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    STEP("the queue", ID3D12Device_CreateCommandQueue(device, &queue_desc,
                                                      &IID_ID3D12CommandQueue, (void**)&queue));
    STEP("the allocator",
         ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             &IID_ID3D12CommandAllocator, (void**)&allocator));
    STEP("the command list",
         ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator,
                                        pipeline, &IID_ID3D12GraphicsCommandList,
                                        (void**)&list));
    STEP("the fence", ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE,
                                               &IID_ID3D12Fence, (void**)&fence));

    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    viewport.Width = (float)CHECK_SIZE;
    viewport.Height = (float)CHECK_SIZE;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    scissor.left = 0;
    scissor.top = 0;
    scissor.right = (LONG)CHECK_SIZE;
    scissor.bottom = (LONG)CHECK_SIZE;
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
    ID3D12GraphicsCommandList_RSSetViewports(list, 1, &viewport);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &scissor);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &view, FALSE, NULL);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, view, black, 0, NULL);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    memset(&barrier, 0, sizeof(barrier));
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = target;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    memset(&from, 0, sizeof(from));
    from.pResource = target;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = 0;
    memset(&to, 0, sizeof(to));
    to.pResource = readback;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint = footprint;
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, NULL);
    STEP("closing the command list", ID3D12GraphicsCommandList_Close(list));
    lists[0] = (ID3D12CommandList*)list;
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, lists);
    STEP("the fence's signal", ID3D12CommandQueue_Signal(queue, fence, 1));
    event = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!event) {
        say("  FAIL  no event to wait on\n");
        goto done;
    }
    STEP("the fence's event", ID3D12Fence_SetEventOnCompletion(fence, 1, event));
    if (WaitForSingleObject(event, 30000) != WAIT_OBJECT_0) {
        say("  FAIL  the draw did not finish in 30 seconds\n");
        say_messages(info);
        goto done;
    }
    say_messages(info);
    STEP("the device after the draw", ID3D12Device_GetDeviceRemovedReason(device));

    range.Begin = 0;
    range.End = (SIZE_T)total;
    STEP("mapping what was read back", ID3D12Resource_Map(readback, 0, &range, &mapped));
    for (y = 0; y < CHECK_SIZE; y++) {
        const unsigned char* const row =
            (const unsigned char*)mapped + footprint.Offset + y * footprint.Footprint.RowPitch;
        for (x = 0; x < CHECK_SIZE; x++) {
            unsigned c;
            for (c = 0; c < 4; c++) {
                const int difference = (int)row[x * 4 + c] - (int)shaders->colour[c];
                if (difference < -1 || difference > 1) {
                    if (wrong == 0) {
                        say("  first wrong pixel: (%u,%u) is %u,%u,%u,%u\n", x, y, row[x * 4],
                            row[x * 4 + 1], row[x * 4 + 2], row[x * 4 + 3]);
                    }
                    wrong++;
                    break;
                }
            }
        }
    }
    range.End = 0;
    ID3D12Resource_Unmap(readback, 0, &range);
    if (wrong != 0) {
        say("  FAIL  %u of %u pixels are not %u,%u,%u,%u\n", wrong, CHECK_SIZE * CHECK_SIZE,
            shaders->colour[0], shaders->colour[1], shaders->colour[2], shaders->colour[3]);
        goto done;
    }
    say("  ok    the triangle covers the target and every pixel is %u,%u,%u,%u\n",
        shaders->colour[0], shaders->colour[1], shaders->colour[2], shaders->colour[3]);
    passed = 1;

done:
    if (error) {
        say("    %s\n", (const char*)ID3D10Blob_GetBufferPointer(error));
        ID3D10Blob_Release(error);
    }
    if (event) {
        CloseHandle(event);
    }
    if (fence) {
        ID3D12Fence_Release(fence);
    }
    if (list) {
        ID3D12GraphicsCommandList_Release(list);
    }
    if (allocator) {
        ID3D12CommandAllocator_Release(allocator);
    }
    if (queue) {
        ID3D12CommandQueue_Release(queue);
    }
    if (heap) {
        ID3D12DescriptorHeap_Release(heap);
    }
    if (readback) {
        ID3D12Resource_Release(readback);
    }
    if (target) {
        ID3D12Resource_Release(target);
    }
    if (pipeline) {
        ID3D12PipelineState_Release(pipeline);
    }
    if (root) {
        ID3D12RootSignature_Release(root);
    }
    if (blob) {
        ID3D10Blob_Release(blob);
    }
    if (info) {
        ID3D12InfoQueue_Release(info);
    }
    if (device) {
        ID3D12Device_Release(device);
    }
    say(passed ? "  PASS\n\n" : "  FAILED\n\n");
    return passed;
}

int main(void) {
    /* 0.25, 0.5, 0.75, 1 */
    static const uint32_t colour[4] = {0x3e800000u, 0x3f000000u, 0x3f400000u, 0x3f800000u};
    static unsigned char vertex[4096];
    static unsigned char pixel[4096];
    check_shaders_t shaders;
    IDXGIFactory4* factory = NULL;
    IDXGIAdapter1* adapter = NULL;
    ID3D12Debug* debug = NULL;
    const size_t scratch_size = dxil_host_scratch_size();
    void* const scratch = malloc(scratch_size);
    int ran = 0;
    int passed = 0;

    check_file = fopen("dxil_d3d12_check.txt", "w");
    say("dxil_d3d12_check: does Direct3D 12 take the core's DXIL\n\n");
    if (!scratch) {
        say("FAIL  no memory\n");
        return 1;
    }
    shaders.vertex = vertex;
    shaders.vertex_size = dxil_host_fullscreen_vertex(vertex, sizeof(vertex), scratch,
                                                      scratch_size);
    shaders.pixel = pixel;
    shaders.pixel_size = dxil_host_colour_pixel(pixel, sizeof(pixel), scratch, scratch_size,
                                                colour);
    shaders.colour[0] = 64;
    shaders.colour[1] = 128;
    shaders.colour[2] = 191;
    shaders.colour[3] = 255;
    free(scratch);
    if (shaders.vertex_size == 0 || shaders.pixel_size == 0) {
        say("FAIL  the shaders could not be built\n");
        return 1;
    }
    say("vertex shader %lu bytes, pixel shader %lu bytes\n", (unsigned long)shaders.vertex_size,
        (unsigned long)shaders.pixel_size);

    if (SUCCEEDED(D3D12GetDebugInterface(&IID_ID3D12Debug, (void**)&debug))) {
        ID3D12Debug_EnableDebugLayer(debug);
        ID3D12Debug_Release(debug);
        say("debug layer: on\n\n");
    } else {
        say("debug layer: not installed (the checks are the same without it)\n\n");
    }
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory4, (void**)&factory))) {
        say("FAIL  no DXGI factory\n");
        return 1;
    }
    if (SUCCEEDED(IDXGIFactory4_EnumAdapters1(factory, 0, &adapter))) {
        ran++;
        passed += check_adapter(adapter, &shaders);
        IDXGIAdapter1_Release(adapter);
    }
    if (SUCCEEDED(IDXGIFactory4_EnumWarpAdapter(factory, &IID_IDXGIAdapter1, (void**)&adapter))) {
        ran++;
        passed += check_adapter(adapter, &shaders);
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory4_Release(factory);
    say("%d of %d adapters passed\n", passed, ran);
    if (check_file) {
        fclose(check_file);
    }
    return (ran != 0 && passed == ran) ? 0 : 1;
}
