/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Direct3D 12's own headers, for the C89 of this folder, and the little of the system beside
 * them the renderer uses: an event to wait on.
 *
 * On Windows they are the system's. Anywhere else they are vkd3d's (Direct3D 12 made of
 * Vulkan, a library), which is how the test suite runs this folder's code on the build
 * machine; the core itself has this renderer on Windows alone.
 *
 * Every call is through the C form of an interface (ID3D12Device_CreateFence and so on). */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_PLATFORM_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_PLATFORM_H

#ifndef COBJMACROS
#define COBJMACROS
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#else
#include <vkd3d_windows.h>

#include <vkd3d_d3d12.h>
#include <vkd3d_utils.h>
#endif

#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

/* An event a fence sets when the GPU has got as far as asked: what a wait for the GPU waits
 * on. Never a sleep and never a poll in a loop. */
#ifdef _WIN32
static INLINE HANDLE d3d12_event_create(void) {
    return CreateEventA(NULL, FALSE, FALSE, NULL);
}

static INLINE void d3d12_event_wait(HANDLE event) {
    WaitForSingleObject(event, INFINITE);
}

static INLINE void d3d12_event_destroy(HANDLE event) {
    CloseHandle(event);
}
#else
static INLINE HANDLE d3d12_event_create(void) {
    return vkd3d_create_event();
}

static INLINE void d3d12_event_wait(HANDLE event) {
    vkd3d_wait_event(event, 0xffffffffu);
}

static INLINE void d3d12_event_destroy(HANDLE event) {
    vkd3d_destroy_event(event);
}
#endif

/* What calls the interfaces as C has them; the core's C++ only hands them on */
#ifndef __cplusplus

/* Where a heap of descriptors starts. The method gives its result through a pointer it is
 * handed, on every system, whatever a header's C declaration of it says (some say it returns
 * the handle itself, which is not how the function is built): called here as it is built. */
typedef D3D12_CPU_DESCRIPTOR_HANDLE*(STDMETHODCALLTYPE* d3d12_heap_start_fn)(
    ID3D12DescriptorHeap* heap, D3D12_CPU_DESCRIPTOR_HANDLE* out);

static INLINE D3D12_CPU_DESCRIPTOR_HANDLE d3d12_heap_cpu_start(ID3D12DescriptorHeap* heap) {
    D3D12_CPU_DESCRIPTOR_HANDLE start;
    ((d3d12_heap_start_fn)heap->lpVtbl->GetCPUDescriptorHandleForHeapStart)(heap, &start);
    return start;
}

/* And where it starts for the GPU, of a heap shaders read: the same */
typedef D3D12_GPU_DESCRIPTOR_HANDLE*(STDMETHODCALLTYPE* d3d12_heap_gpu_start_fn)(
    ID3D12DescriptorHeap* heap, D3D12_GPU_DESCRIPTOR_HANDLE* out);

static INLINE D3D12_GPU_DESCRIPTOR_HANDLE d3d12_heap_gpu_start(ID3D12DescriptorHeap* heap) {
    D3D12_GPU_DESCRIPTOR_HANDLE start;
    ((d3d12_heap_gpu_start_fn)heap->lpVtbl->GetGPUDescriptorHandleForHeapStart)(heap, &start);
    return start;
}

/* The adapter a device is on, 8 bytes. The method is built the same way. */
typedef LUID*(STDMETHODCALLTYPE* d3d12_adapter_luid_fn)(ID3D12Device* device, LUID* out);

static INLINE void d3d12_device_adapter_luid(ID3D12Device* device, uint8_t* luid) {
    LUID adapter;
    memset(&adapter, 0, sizeof(adapter));
    ((d3d12_adapter_luid_fn)device->lpVtbl->GetAdapterLuid)(device, &adapter);
    memcpy(luid, &adapter, 8);
}

#endif /* __cplusplus */

#endif
