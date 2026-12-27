/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Direct3D 12's own rules, for the tests of the renderer. What the tests run on (vkd3d,
 * vkd3d-proton) takes many things the system's Direct3D 12 does not: there a view that is not as
 * it has to be, or a list that could not be closed, takes the device away, and nothing is drawn
 * from then on. This header, included before all else in each of the renderer's files (-include),
 * has the calls go by way of d3d12_strict.c, which says what is wrong with one and where, and
 * hands it on. */

#ifndef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
#define SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H

#include "video_core/renderer_d3d12/d3d12_platform.h"

/* How many calls broke a rule, said on the way */
unsigned d3d12_strict_faults(void);
/* With D3D12_TEST_NO_SHARED_IMAGES set (the software driver has no memory another device opens)
 * images to share are made plain, and get a handle of Windows' that names nothing: what is done
 * with them is run all the same. This is the image such a handle was given for. */
ID3D12Resource* d3d12_strict_shared(uint64_t handle);
/* The next @count of them are meant: neither said nor counted */
void d3d12_strict_expect(unsigned count);

#define STRICT_AT const char *file, int line

#ifdef _WIN32
HRESULT strict_share(ID3D12Device* device, ID3D12DeviceChild* object,
                     const SECURITY_ATTRIBUTES* attributes, DWORD access, const WCHAR* name,
                     HANDLE* handle);
#endif
HRESULT strict_resource(STRICT_AT, ID3D12Device* device, const D3D12_HEAP_PROPERTIES* heap,
                        D3D12_HEAP_FLAGS flags, const D3D12_RESOURCE_DESC* desc,
                        D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear, REFIID id,
                        void** out);
HRESULT strict_heap(STRICT_AT, ID3D12Device* device, const D3D12_DESCRIPTOR_HEAP_DESC* desc,
                    REFIID id, void** out);
HRESULT strict_root(STRICT_AT, ID3D12Device* device, UINT node, const void* blob, SIZE_T size,
                    REFIID id, void** out);
#ifdef __ID3D12Device2_INTERFACE_DEFINED__
HRESULT strict_stream(STRICT_AT, ID3D12Device2* device,
                      const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID id, void** out);
#endif
HRESULT strict_graphics(STRICT_AT, ID3D12Device* device,
                        const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID id, void** out);
HRESULT strict_compute(STRICT_AT, ID3D12Device* device,
                       const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID id, void** out);
void strict_copy_views(STRICT_AT, ID3D12Device* device, UINT count, D3D12_CPU_DESCRIPTOR_HANDLE to,
                       D3D12_CPU_DESCRIPTOR_HANDLE from, D3D12_DESCRIPTOR_HEAP_TYPE type);
void strict_srv(STRICT_AT, ID3D12Device* device, ID3D12Resource* resource,
                const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE to);
void strict_uav(STRICT_AT, ID3D12Device* device, ID3D12Resource* resource, ID3D12Resource* counter,
                const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE to);
void strict_rtv(STRICT_AT, ID3D12Device* device, ID3D12Resource* resource,
                const D3D12_RENDER_TARGET_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE to);
void strict_dsv(STRICT_AT, ID3D12Device* device, ID3D12Resource* resource,
                const D3D12_DEPTH_STENCIL_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE to);
void strict_sampler(STRICT_AT, ID3D12Device* device, const D3D12_SAMPLER_DESC* desc,
                    D3D12_CPU_DESCRIPTOR_HANDLE to);
ULONG strict_release(STRICT_AT, ID3D12Resource* resource);
HRESULT strict_list(STRICT_AT, ID3D12Device* device, UINT node, D3D12_COMMAND_LIST_TYPE type,
                    ID3D12CommandAllocator* allocator, ID3D12PipelineState* state, REFIID id,
                    void** out);
HRESULT strict_close(STRICT_AT, ID3D12GraphicsCommandList* list);
HRESULT strict_reset(STRICT_AT, ID3D12GraphicsCommandList* list, ID3D12CommandAllocator* allocator,
                     ID3D12PipelineState* state);
HRESULT strict_allocator_reset(STRICT_AT, ID3D12CommandAllocator* allocator);
void strict_execute(STRICT_AT, ID3D12CommandQueue* queue, UINT count,
                    ID3D12CommandList* const* lists);
HRESULT strict_signal(STRICT_AT, ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value);
void strict_barrier(STRICT_AT, ID3D12GraphicsCommandList* list, UINT count,
                    const D3D12_RESOURCE_BARRIER* barriers);
void strict_copy_buffer(STRICT_AT, ID3D12GraphicsCommandList* list, ID3D12Resource* to,
                        UINT64 to_at, ID3D12Resource* from, UINT64 from_at, UINT64 bytes);
void strict_copy_texture(STRICT_AT, ID3D12GraphicsCommandList* list,
                         const D3D12_TEXTURE_COPY_LOCATION* to, UINT x, UINT y, UINT z,
                         const D3D12_TEXTURE_COPY_LOCATION* from, const D3D12_BOX* box);
void strict_copy_resource(STRICT_AT, ID3D12GraphicsCommandList* list, ID3D12Resource* to,
                          ID3D12Resource* from);
void strict_resolve(STRICT_AT, ID3D12GraphicsCommandList* list, ID3D12Resource* to, UINT to_part,
                    ID3D12Resource* from, UINT from_part, DXGI_FORMAT format);
void strict_clear_rtv(STRICT_AT, ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE view,
                      const FLOAT* colour, UINT count, const D3D12_RECT* rects);
void strict_clear_dsv(STRICT_AT, ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE view,
                      D3D12_CLEAR_FLAGS flags, FLOAT depth, UINT8 stencil, UINT count,
                      const D3D12_RECT* rects);
void strict_targets(STRICT_AT, ID3D12GraphicsCommandList* list, UINT count,
                    const D3D12_CPU_DESCRIPTOR_HANDLE* views, BOOL is_range,
                    const D3D12_CPU_DESCRIPTOR_HANDLE* depth);
void strict_heaps(STRICT_AT, ID3D12GraphicsCommandList* list, UINT count,
                  ID3D12DescriptorHeap* const* heaps);
void strict_set_root(STRICT_AT, ID3D12GraphicsCommandList* list, ID3D12RootSignature* root,
                     int is_compute);
void strict_table(STRICT_AT, ID3D12GraphicsCommandList* list, UINT number,
                  D3D12_GPU_DESCRIPTOR_HANDLE table, int is_compute);
void strict_pipeline(STRICT_AT, ID3D12GraphicsCommandList* list, ID3D12PipelineState* state);
void strict_topology(STRICT_AT, ID3D12GraphicsCommandList* list, D3D12_PRIMITIVE_TOPOLOGY topology);
void strict_viewports(STRICT_AT, ID3D12GraphicsCommandList* list, UINT count,
                      const D3D12_VIEWPORT* viewports);
void strict_vertices(STRICT_AT, ID3D12GraphicsCommandList* list, UINT first, UINT count,
                     const D3D12_VERTEX_BUFFER_VIEW* views);
void strict_indices(STRICT_AT, ID3D12GraphicsCommandList* list,
                    const D3D12_INDEX_BUFFER_VIEW* view);
void strict_draw(STRICT_AT, ID3D12GraphicsCommandList* list, UINT vertices, UINT instances,
                 UINT first, UINT first_instance);
void strict_draw_indexed(STRICT_AT, ID3D12GraphicsCommandList* list, UINT indices, UINT instances,
                         UINT first, INT base, UINT first_instance);
void strict_dispatch(STRICT_AT, ID3D12GraphicsCommandList* list, UINT x, UINT y, UINT z);
void strict_indirect(STRICT_AT, ID3D12GraphicsCommandList* list, ID3D12CommandSignature* signature,
                     UINT count, ID3D12Resource* arguments, UINT64 at, ID3D12Resource* counter,
                     UINT64 counter_at);
#ifdef _WIN32
FARPROC strict_address(HMODULE module, const char* name);
#else
HRESULT strict_serialize(const D3D12_ROOT_SIGNATURE_DESC* desc, D3D_ROOT_SIGNATURE_VERSION version,
                         ID3DBlob** blob, ID3DBlob** error);
#endif

#ifndef D3D12_STRICT_ITSELF
#undef ID3D12Device_CreateCommittedResource
#undef ID3D12Device_CreateDescriptorHeap
#undef ID3D12Device_CreateCommandList
#undef ID3D12Device_CreateRootSignature
#undef ID3D12Device_CreateGraphicsPipelineState
#undef ID3D12Device2_CreatePipelineState
#undef ID3D12Device_CreateComputePipelineState
#undef ID3D12Device_CopyDescriptorsSimple
#undef ID3D12Device_CreateShaderResourceView
#undef ID3D12Device_CreateUnorderedAccessView
#undef ID3D12Device_CreateRenderTargetView
#undef ID3D12Device_CreateDepthStencilView
#undef ID3D12Device_CreateSampler
#undef ID3D12Resource_Release
#undef ID3D12CommandAllocator_Reset
#undef ID3D12CommandQueue_ExecuteCommandLists
#undef ID3D12CommandQueue_Signal
#undef ID3D12GraphicsCommandList_Close
#undef ID3D12GraphicsCommandList_Reset
#undef ID3D12GraphicsCommandList_ResourceBarrier
#undef ID3D12GraphicsCommandList_CopyBufferRegion
#undef ID3D12GraphicsCommandList_CopyTextureRegion
#undef ID3D12GraphicsCommandList_CopyResource
#undef ID3D12GraphicsCommandList_ResolveSubresource
#undef ID3D12GraphicsCommandList_ClearRenderTargetView
#undef ID3D12GraphicsCommandList_ClearDepthStencilView
#undef ID3D12GraphicsCommandList_OMSetRenderTargets
#undef ID3D12GraphicsCommandList_SetDescriptorHeaps
#undef ID3D12GraphicsCommandList_SetGraphicsRootSignature
#undef ID3D12GraphicsCommandList_SetComputeRootSignature
#undef ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable
#undef ID3D12GraphicsCommandList_SetComputeRootDescriptorTable
#undef ID3D12GraphicsCommandList_SetPipelineState
#undef ID3D12GraphicsCommandList_IASetPrimitiveTopology
#undef ID3D12GraphicsCommandList_RSSetViewports
#undef ID3D12GraphicsCommandList_IASetVertexBuffers
#undef ID3D12GraphicsCommandList_IASetIndexBuffer
#undef ID3D12GraphicsCommandList_DrawInstanced
#undef ID3D12GraphicsCommandList_DrawIndexedInstanced
#undef ID3D12GraphicsCommandList_Dispatch
#undef ID3D12GraphicsCommandList_ExecuteIndirect

#ifdef _WIN32
#undef ID3D12Device_CreateSharedHandle
#define ID3D12Device_CreateSharedHandle(o, a, b, c, d, e) strict_share(o, a, b, c, d, e)
#endif
#define ID3D12Device_CreateCommittedResource(o, a, b, c, d, e, f, g)                               \
    strict_resource(__FILE__, __LINE__, o, a, b, c, d, e, f, g)
#define ID3D12Device_CreateDescriptorHeap(o, a, b, c) strict_heap(__FILE__, __LINE__, o, a, b, c)
#define ID3D12Device_CreateCommandList(o, a, b, c, d, e, f)                                        \
    strict_list(__FILE__, __LINE__, o, a, b, c, d, e, f)
#define ID3D12Device_CreateRootSignature(o, a, b, c, d, e)                                         \
    strict_root(__FILE__, __LINE__, o, a, b, c, d, e)
#define ID3D12Device2_CreatePipelineState(o, a, b, c) strict_stream(__FILE__, __LINE__, o, a, b, c)
#define ID3D12Device_CreateGraphicsPipelineState(o, a, b, c)                                       \
    strict_graphics(__FILE__, __LINE__, o, a, b, c)
#define ID3D12Device_CreateComputePipelineState(o, a, b, c)                                        \
    strict_compute(__FILE__, __LINE__, o, a, b, c)
#define ID3D12Device_CopyDescriptorsSimple(o, a, b, c, d)                                          \
    strict_copy_views(__FILE__, __LINE__, o, a, b, c, d)
#define ID3D12Device_CreateShaderResourceView(o, a, b, c) strict_srv(__FILE__, __LINE__, o, a, b, c)
#define ID3D12Device_CreateUnorderedAccessView(o, a, b, c, d)                                      \
    strict_uav(__FILE__, __LINE__, o, a, b, c, d)
#define ID3D12Device_CreateRenderTargetView(o, a, b, c) strict_rtv(__FILE__, __LINE__, o, a, b, c)
#define ID3D12Device_CreateDepthStencilView(o, a, b, c) strict_dsv(__FILE__, __LINE__, o, a, b, c)
#define ID3D12Device_CreateSampler(o, a, b) strict_sampler(__FILE__, __LINE__, o, a, b)
#define ID3D12Resource_Release(o) strict_release(__FILE__, __LINE__, o)
#define ID3D12CommandAllocator_Reset(o) strict_allocator_reset(__FILE__, __LINE__, o)
#define ID3D12CommandQueue_ExecuteCommandLists(o, a, b) strict_execute(__FILE__, __LINE__, o, a, b)
#define ID3D12CommandQueue_Signal(o, a, b) strict_signal(__FILE__, __LINE__, o, a, b)
#define ID3D12GraphicsCommandList_Close(o) strict_close(__FILE__, __LINE__, o)
#define ID3D12GraphicsCommandList_Reset(o, a, b) strict_reset(__FILE__, __LINE__, o, a, b)
#define ID3D12GraphicsCommandList_ResourceBarrier(o, a, b)                                         \
    strict_barrier(__FILE__, __LINE__, o, a, b)
#define ID3D12GraphicsCommandList_CopyBufferRegion(o, a, b, c, d, e)                               \
    strict_copy_buffer(__FILE__, __LINE__, o, a, b, c, d, e)
#define ID3D12GraphicsCommandList_CopyTextureRegion(o, a, b, c, d, e, f)                           \
    strict_copy_texture(__FILE__, __LINE__, o, a, b, c, d, e, f)
#define ID3D12GraphicsCommandList_CopyResource(o, a, b)                                            \
    strict_copy_resource(__FILE__, __LINE__, o, a, b)
#define ID3D12GraphicsCommandList_ResolveSubresource(o, a, b, c, d, e)                             \
    strict_resolve(__FILE__, __LINE__, o, a, b, c, d, e)
#define ID3D12GraphicsCommandList_ClearRenderTargetView(o, a, b, c, d)                             \
    strict_clear_rtv(__FILE__, __LINE__, o, a, b, c, d)
#define ID3D12GraphicsCommandList_ClearDepthStencilView(o, a, b, c, d, e, f)                       \
    strict_clear_dsv(__FILE__, __LINE__, o, a, b, c, d, e, f)
#define ID3D12GraphicsCommandList_OMSetRenderTargets(o, a, b, c, d)                                \
    strict_targets(__FILE__, __LINE__, o, a, b, c, d)
#define ID3D12GraphicsCommandList_SetDescriptorHeaps(o, a, b)                                      \
    strict_heaps(__FILE__, __LINE__, o, a, b)
#define ID3D12GraphicsCommandList_SetGraphicsRootSignature(o, a)                                   \
    strict_set_root(__FILE__, __LINE__, o, a, 0)
#define ID3D12GraphicsCommandList_SetComputeRootSignature(o, a)                                    \
    strict_set_root(__FILE__, __LINE__, o, a, 1)
#define ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(o, a, b)                          \
    strict_table(__FILE__, __LINE__, o, a, b, 0)
#define ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(o, a, b)                           \
    strict_table(__FILE__, __LINE__, o, a, b, 1)
#define ID3D12GraphicsCommandList_SetPipelineState(o, a) strict_pipeline(__FILE__, __LINE__, o, a)
#define ID3D12GraphicsCommandList_IASetPrimitiveTopology(o, a)                                     \
    strict_topology(__FILE__, __LINE__, o, a)
#define ID3D12GraphicsCommandList_RSSetViewports(o, a, b)                                          \
    strict_viewports(__FILE__, __LINE__, o, a, b)
#define ID3D12GraphicsCommandList_IASetVertexBuffers(o, a, b, c)                                   \
    strict_vertices(__FILE__, __LINE__, o, a, b, c)
#define ID3D12GraphicsCommandList_IASetIndexBuffer(o, a) strict_indices(__FILE__, __LINE__, o, a)
#define ID3D12GraphicsCommandList_DrawInstanced(o, a, b, c, d)                                     \
    strict_draw(__FILE__, __LINE__, o, a, b, c, d)
#define ID3D12GraphicsCommandList_DrawIndexedInstanced(o, a, b, c, d, e)                           \
    strict_draw_indexed(__FILE__, __LINE__, o, a, b, c, d, e)
#define ID3D12GraphicsCommandList_Dispatch(o, a, b, c)                                             \
    strict_dispatch(__FILE__, __LINE__, o, a, b, c)
#define ID3D12GraphicsCommandList_ExecuteIndirect(o, a, b, c, d, e, f)                             \
    strict_indirect(__FILE__, __LINE__, o, a, b, c, d, e, f)
#ifdef _WIN32
#define GetProcAddress(module, name) strict_address(module, name)
#else
#undef D3D12SerializeRootSignature
#define D3D12SerializeRootSignature(a, b, c, d) strict_serialize(a, b, c, d)
#endif
#endif

#endif /* SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H */
