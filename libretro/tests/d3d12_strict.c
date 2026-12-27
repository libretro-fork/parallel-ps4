/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* d3d12_strict.h. The rules are those of the system's own Direct3D 12, by its documentation and
 * its debug layer's messages. States are followed as the queue is given lists, in that order. */

#define D3D12_STRICT_ITSELF
#include "d3d12_strict.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "video_core/renderer_d3d12/d3d12_pipeline.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

#define STRICT_RESOURCES 8192u
#define STRICT_PARTS 1024u /* levels of layers of one */
#define STRICT_VIEWS (1u << 20)
#define STRICT_LISTS 32u
#define STRICT_ROOTS 1024u
#define STRICT_PIPELINES 1024u
#define STRICT_RANGES 160u
#define STRICT_SAID 40u
#define STRICT_HEAPS 64u

#define STRICT_WRITES                                                                              \
    (D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS |                  \
     D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_COPY_DEST |                           \
     D3D12_RESOURCE_STATE_RESOLVE_DEST)
#define STRICT_READ_BY_SHADERS                                                                     \
    (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)

typedef struct strict_resource_note {
    ID3D12Resource* object;
    D3D12_RESOURCE_DESC desc;
    D3D12_HEAP_TYPE heap;
    uint32_t parts;
    uint32_t states[STRICT_PARTS];
    uint8_t promoted[STRICT_PARTS];
    uint64_t gpu_address;
    uint64_t last_execute; /* of a list that names it */
    int is_gone;
} strict_resource_note_t;

typedef enum strict_view_kind {
    STRICT_NO_VIEW,
    STRICT_SRV,
    STRICT_UAV,
    STRICT_RTV,
    STRICT_DSV,
    STRICT_SAMPLER
} strict_view_kind_t;

typedef struct strict_view {
    size_t at;
    strict_view_kind_t kind;
    strict_resource_note_t* resource;
    uint32_t first_mip;
    uint32_t mip_count;
    uint32_t first_layer;
    uint32_t layer_count;
    uint32_t plane;
    DXGI_FORMAT format;
    int is_read_only;
    uint64_t last_execute; /* that a draw with it is in: the next to come when it was recorded */
} strict_view_t;

typedef struct strict_event {
    strict_resource_note_t* resource;
    uint32_t first_mip;
    uint32_t mip_count;
    uint32_t first_layer;
    uint32_t layer_count;
    uint32_t plane; /* ~0: all of them */
    uint32_t before;
    uint32_t after;
    int is_barrier;
    const char* file;
    int line;
} strict_event_t;

typedef struct strict_root_note {
    ID3D12RootSignature* object;
    uint32_t parameter_count;
    uint32_t first_range[32];
    uint32_t range_count[32];
    D3D12_DESCRIPTOR_RANGE ranges[STRICT_RANGES];
} strict_root_note_t;

typedef struct strict_pipeline_note {
    ID3D12PipelineState* object;
    ID3D12RootSignature* root;
    int is_compute;
    uint32_t target_count;
    DXGI_FORMAT targets[8];
    DXGI_FORMAT depth;
    uint32_t samples;
    D3D12_PRIMITIVE_TOPOLOGY_TYPE topology;
} strict_pipeline_note_t;

typedef struct strict_list {
    ID3D12GraphicsCommandList* object;
    strict_event_t* events;
    uint32_t event_count;
    uint32_t event_room;
    uint32_t allocator; /* its number plus one */
    int is_open;
    int is_bad;
    int has_heaps;
    const strict_root_note_t* roots[2];
    D3D12_GPU_DESCRIPTOR_HANDLE tables[2][32];
    uint32_t table_set[2];
    const strict_pipeline_note_t* pipeline;
    D3D12_PRIMITIVE_TOPOLOGY topology;
    int has_viewports;
    uint32_t target_count;
    strict_view_t targets[8];
    strict_view_t depth;
    int has_targets;
    /* Looked at when they are drawn with: a barrier can come between */
    D3D12_VERTEX_BUFFER_VIEW vertices[32];
    D3D12_INDEX_BUFFER_VIEW indices;
} strict_list_t;

typedef struct strict_heap_note {
    ID3D12DescriptorHeap* object;
    D3D12_DESCRIPTOR_HEAP_DESC desc;
    size_t cpu;
    uint64_t gpu;
    size_t stride;
} strict_heap_note_t;

static slock_t* strict_lock;
static strict_resource_note_t* strict_resources[STRICT_RESOURCES];
static uint32_t strict_resource_count;
static strict_view_t* strict_views;
typedef struct strict_allocator {
    ID3D12CommandAllocator* object;
    uint64_t last_execute;
} strict_allocator_t;
static strict_allocator_t strict_allocators[256];
static uint32_t strict_allocator_count;
static strict_list_t strict_lists[STRICT_LISTS];
static uint32_t strict_list_count;
static strict_root_note_t* strict_roots[STRICT_ROOTS];
static uint32_t strict_root_count;
static strict_pipeline_note_t strict_pipelines[STRICT_PIPELINES];
static uint32_t strict_pipeline_count;
static strict_heap_note_t strict_heaps_noted[STRICT_HEAPS];
static uint32_t strict_heap_count;
static unsigned strict_fault_count;
static uint64_t strict_executes;
/* The last fence value signalled after so many executes */
static ID3D12Fence* strict_fences[4096];
static uint64_t strict_fence_values[4096];
static unsigned strict_expected;
/* What the thread has just serialized: its root signature is made next */
static __thread strict_root_note_t* strict_serialized;

unsigned d3d12_strict_faults(void) {
    return strict_fault_count;
}

void d3d12_strict_expect(unsigned count) {
    strict_expected = count;
}

static void strict_enter(void) {
    if (!strict_lock) {
        strict_lock = slock_new(); /* (the first call is made before there is a second thread) */
        strict_views = (strict_view_t*)calloc(STRICT_VIEWS, sizeof(*strict_views));
    }
    slock_lock(strict_lock);
}

static void strict_leave(void) {
    slock_unlock(strict_lock);
}

static void strict_fault(STRICT_AT, const char* text, ...) {
    va_list arguments;
    if (strict_expected != 0) {
        strict_expected--;
        return;
    }
    if (strict_fault_count++ >= STRICT_SAID) {
        return;
    }
    printf("d3d12_strict: %s:%d: ", file, line);
    va_start(arguments, text);
    vprintf(text, arguments);
    va_end(arguments);
    printf("\n");
    fflush(stdout);
}

static int strict_is_done(uint64_t execute);

/* --- What is known --- */

static strict_resource_note_t* strict_find(ID3D12Resource* object) {
    uint32_t i;
    for (i = strict_resource_count; i-- > 0;) {
        if (strict_resources[i]->object == object && !strict_resources[i]->is_gone) {
            return strict_resources[i];
        }
    }
    return NULL;
}

static strict_resource_note_t* strict_use(STRICT_AT, ID3D12Resource* object, const char* what) {
    strict_resource_note_t* const note = object ? strict_find(object) : NULL;
    if (!note) {
        strict_fault(file, line, "%s: a resource that is not there (%p)", what, (void*)object);
    }
    return note;
}

static strict_view_t* strict_view_slot(size_t at) {
    uint32_t slot = (uint32_t)((at >> 3) * 2654435761u) & (STRICT_VIEWS - 1u);
    while (strict_views[slot].at != 0 && strict_views[slot].at != at) {
        slot = (slot + 1u) & (STRICT_VIEWS - 1u);
    }
    return &strict_views[slot];
}

static strict_list_t* strict_list_of(ID3D12GraphicsCommandList* object) {
    uint32_t i;
    for (i = 0; i < strict_list_count; i++) {
        if (strict_lists[i].object == object) {
            return &strict_lists[i];
        }
    }
    if (strict_list_count == STRICT_LISTS) {
        printf("d3d12_strict: more lists than there is room for\n");
        exit(1);
    }
    strict_lists[strict_list_count].object = object;
    strict_lists[strict_list_count].is_open = 1; /* a list is made open */
    return &strict_lists[strict_list_count++];
}

static strict_list_t* strict_record(STRICT_AT, ID3D12GraphicsCommandList* object) {
    strict_list_t* const list = strict_list_of(object);
    if (!list->is_open) {
        strict_fault(file, line, "recorded into a list that is closed");
    }
    return list;
}

static uint32_t strict_layers(const D3D12_RESOURCE_DESC* desc) {
    return desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1u : desc->DepthOrArraySize;
}

static uint32_t strict_planes(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return 2;
    default:
        return 1;
    }
}

static int strict_is_typeless(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC4_TYPELESS:
    case DXGI_FORMAT_BC5_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_BC6H_TYPELESS:
    case DXGI_FORMAT_BC7_TYPELESS:
        return 1;
    default:
        return 0;
    }
}

/* The family's one name */
static DXGI_FORMAT strict_family(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_D32_FLOAT:
        return DXGI_FORMAT_R32_TYPELESS;
    case DXGI_FORMAT_D16_UNORM:
        return DXGI_FORMAT_R16_TYPELESS;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        return DXGI_FORMAT_R24G8_TYPELESS;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        return DXGI_FORMAT_R32G8X24_TYPELESS;
    default:
        return liverpool_d3d12_typeless_format(format);
    }
}

static int strict_is_block(DXGI_FORMAT format) {
    return (format >= DXGI_FORMAT_BC1_TYPELESS && format <= DXGI_FORMAT_BC5_SNORM) ||
           (format >= DXGI_FORMAT_BC6H_TYPELESS && format <= DXGI_FORMAT_BC7_UNORM_SRGB);
}

static int strict_is_depth(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_D32_FLOAT || format == DXGI_FORMAT_D16_UNORM ||
           format == DXGI_FORMAT_D24_UNORM_S8_UINT || format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
}

/* --- Made --- */

/* --- Shared images, where the driver has none --- */

#define STRICT_SHARED 256u
static struct {
    HANDLE handle;
    ID3D12Resource* resource;
} strict_shares[STRICT_SHARED];
static unsigned strict_share_count;

ID3D12Resource* d3d12_strict_shared(uint64_t handle) {
    unsigned i;
    /* The last given: a number is used again once its handle is closed */
    for (i = strict_share_count; i-- != 0;) {
        if ((uint64_t)(size_t)strict_shares[i].handle == handle) {
            return strict_shares[i].resource;
        }
    }
    return NULL;
}

#ifdef _WIN32
HRESULT strict_share(ID3D12Device* device, ID3D12DeviceChild* object,
                     const SECURITY_ATTRIBUTES* attributes, DWORD access, const WCHAR* name,
                     HANDLE* handle) {
    if (!getenv("D3D12_TEST_NO_SHARED_IMAGES")) {
        return ID3D12Device_CreateSharedHandle(device, object, attributes, access, name, handle);
    }
    if (strict_share_count == STRICT_SHARED) {
        return E_FAIL;
    }
    *handle = CreateEventW(NULL, FALSE, FALSE, NULL);
    strict_shares[strict_share_count].handle = *handle;
    strict_shares[strict_share_count++].resource = (ID3D12Resource*)(void*)object;
    return *handle ? S_OK : E_FAIL;
}
#endif

HRESULT strict_resource(STRICT_AT, ID3D12Device* device, const D3D12_HEAP_PROPERTIES* heap,
                        D3D12_HEAP_FLAGS flags, const D3D12_RESOURCE_DESC* desc,
                        D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear, REFIID id,
                        void** out) {
    HRESULT hr;
    D3D12_RESOURCE_DESC plain;
    strict_enter();
#ifdef _WIN32
    if ((flags & D3D12_HEAP_FLAG_SHARED) && getenv("D3D12_TEST_NO_SHARED_IMAGES")) {
        plain = *desc;
        plain.Flags &= ~D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        desc = &plain;
        flags &= ~D3D12_HEAP_FLAG_SHARED;
    }
#else
    (void)plain;
#endif
    if (desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (desc->Width == 0 || desc->Height != 1 || desc->DepthOrArraySize != 1 ||
            desc->MipLevels != 1 || desc->Format != DXGI_FORMAT_UNKNOWN ||
            desc->SampleDesc.Count != 1 || desc->SampleDesc.Quality != 0 ||
            desc->Layout != D3D12_TEXTURE_LAYOUT_ROW_MAJOR) {
            strict_fault(file, line, "a buffer that is described as none can be");
        }
    } else {
        const uint32_t most = desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 2048 : 16384;
        const uint32_t depth =
            desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? desc->DepthOrArraySize : 1u;
        uint32_t largest =
            (uint32_t)desc->Width > desc->Height ? (uint32_t)desc->Width : desc->Height;
        uint32_t levels = 1;
        largest = largest > depth ? largest : depth;
        if (desc->Width == 0 || desc->Height == 0 || desc->DepthOrArraySize == 0 ||
            largest > most || desc->DepthOrArraySize > 2048 ||
            desc->Format == DXGI_FORMAT_UNKNOWN) {
            strict_fault(file, line, "a texture of %ux%ux%u, format %d", (unsigned)desc->Width,
                         (unsigned)desc->Height, (unsigned)desc->DepthOrArraySize,
                         (int)desc->Format);
        }
        while (largest >>= 1) {
            levels++;
        }
        if (desc->MipLevels == 0 || desc->MipLevels > levels) {
            strict_fault(file, line, "%u levels of a texture of %ux%u", (unsigned)desc->MipLevels,
                         (unsigned)desc->Width, (unsigned)desc->Height);
        }
        if (strict_is_block(desc->Format) && (desc->Flags & 7u)) {
            /* (whole blocks at the first level: asked of the device, d3d12_textures_create) */
            strict_fault(file, line, "blocks: %ux%u, flags %u", (unsigned)desc->Width,
                         (unsigned)desc->Height, (unsigned)desc->Flags);
        }
        if (desc->SampleDesc.Count > 1 &&
            (desc->MipLevels != 1 || (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) ||
             !(desc->Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                              D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)))) {
            strict_fault(file, line, "several samples with levels, or to be written");
        }
        if ((desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) &&
            ((desc->Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) ||
             (!strict_is_depth(desc->Format) && !strict_is_typeless(desc->Format)))) {
            strict_fault(file, line, "a depth target of flags %u, format %d", (unsigned)desc->Flags,
                         (int)desc->Format);
        }
    }
    if ((heap->Type == D3D12_HEAP_TYPE_UPLOAD && state != D3D12_RESOURCE_STATE_GENERIC_READ) ||
        (heap->Type == D3D12_HEAP_TYPE_READBACK && state != D3D12_RESOURCE_STATE_COPY_DEST)) {
        strict_fault(file, line, "an upload or readback buffer in state %#x", (unsigned)state);
    }
    hr = ID3D12Device_CreateCommittedResource(device, heap, flags, desc, state, clear, id, out);
    if (SUCCEEDED(hr)) {
        strict_resource_note_t* const note = (strict_resource_note_t*)calloc(1, sizeof(*note));
        uint32_t i;
        if (!note || strict_resource_count == STRICT_RESOURCES) {
            printf("d3d12_strict: more resources than there is room for\n");
            exit(1);
        }
        note->object = (ID3D12Resource*)*out;
        note->desc = *desc;
        note->heap = heap->Type;
        note->parts = desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER
                          ? 1u
                          : desc->MipLevels * strict_layers(desc) * strict_planes(desc->Format);
        if (note->parts > STRICT_PARTS) {
            note->parts = STRICT_PARTS;
        }
        for (i = 0; i < note->parts; i++) {
            note->states[i] = (uint32_t)state;
        }
        if (desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
            note->gpu_address = ID3D12Resource_GetGPUVirtualAddress(note->object);
        }
        strict_resources[strict_resource_count++] = note;
    }
    strict_leave();
    return hr;
}

ULONG strict_release(STRICT_AT, ID3D12Resource* resource) {
    strict_resource_note_t* note;
    ULONG left;
    strict_enter();
    note = strict_use(file, line, resource, "Release");
    if (note && note->last_execute != 0) {
        if (!strict_is_done(note->last_execute)) {
            strict_fault(file, line, "a resource let go of while the GPU may use it");
        }
    }
    left = ID3D12Resource_Release(resource);
    if (note && left == 0) {
        note->is_gone = 1;
    }
    strict_leave();
    return left;
}

HRESULT strict_heap(STRICT_AT, ID3D12Device* device, const D3D12_DESCRIPTOR_HEAP_DESC* desc,
                    REFIID id, void** out) {
    HRESULT hr;
    strict_enter();
    if (desc->Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) {
        if (desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER ? desc->NumDescriptors > 2048
                                                             : desc->NumDescriptors > 1000000) {
            strict_fault(file, line, "a heap of %u descriptors", (unsigned)desc->NumDescriptors);
        }
        if (desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV ||
            desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV) {
            strict_fault(file, line, "a heap of targets that shaders see");
        }
    }
    hr = ID3D12Device_CreateDescriptorHeap(device, desc, id, out);
    if (SUCCEEDED(hr) && strict_heap_count < STRICT_HEAPS) {
        strict_heap_note_t* const note = &strict_heaps_noted[strict_heap_count++];
        note->object = (ID3D12DescriptorHeap*)*out;
        note->desc = *desc;
        note->cpu = (size_t)d3d12_heap_cpu_start(note->object).ptr;
        note->gpu = (desc->Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)
                        ? d3d12_heap_gpu_start(note->object).ptr
                        : 0;
        note->stride = ID3D12Device_GetDescriptorHandleIncrementSize(device, desc->Type);
    }
    strict_leave();
    return hr;
}

static void strict_note_root(const D3D12_ROOT_SIGNATURE_DESC* desc) {
    strict_root_note_t* const note = (strict_root_note_t*)calloc(1, sizeof(*note));
    uint32_t ranges = 0;
    uint32_t i;
    note->parameter_count = desc->NumParameters < 32u ? desc->NumParameters : 32u;
    for (i = 0; i < note->parameter_count; i++) {
        const D3D12_ROOT_PARAMETER* const parameter = &desc->pParameters[i];
        uint32_t k;
        note->first_range[i] = ranges;
        for (k = 0; parameter->ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE &&
                    k < parameter->DescriptorTable.NumDescriptorRanges && ranges < STRICT_RANGES;
             k++) {
            note->ranges[ranges++] = parameter->DescriptorTable.pDescriptorRanges[k];
        }
        note->range_count[i] = ranges - note->first_range[i];
    }
    free(strict_serialized);
    strict_serialized = note;
}

#ifdef _WIN32
typedef HRESULT(WINAPI* strict_serialize_fn)(const D3D12_ROOT_SIGNATURE_DESC*,
                                             D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
static strict_serialize_fn strict_serialize_real;

static HRESULT WINAPI strict_serialize(const D3D12_ROOT_SIGNATURE_DESC* desc,
                                       D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob** blob,
                                       ID3DBlob** error) {
    strict_note_root(desc);
    return strict_serialize_real(desc, version, blob, error);
}

FARPROC strict_address(HMODULE module, const char* name) {
    const FARPROC address = GetProcAddress(module, name);
    if (address && strcmp(name, "D3D12SerializeRootSignature") == 0) {
        strict_serialize_real = (strict_serialize_fn)(void*)address;
        return (FARPROC)(void*)strict_serialize;
    }
    return address;
}
#else
HRESULT strict_serialize(const D3D12_ROOT_SIGNATURE_DESC* desc, D3D_ROOT_SIGNATURE_VERSION version,
                         ID3DBlob** blob, ID3DBlob** error) {
    strict_note_root(desc);
    return D3D12SerializeRootSignature(desc, version, blob, error);
}
#endif

HRESULT strict_root(STRICT_AT, ID3D12Device* device, UINT node, const void* blob, SIZE_T size,
                    REFIID id, void** out) {
    HRESULT hr;
    (void)file;
    (void)line;
    strict_enter();
    hr = ID3D12Device_CreateRootSignature(device, node, blob, size, id, out);
    if (SUCCEEDED(hr) && strict_serialized && strict_root_count < STRICT_ROOTS) {
        strict_serialized->object = (ID3D12RootSignature*)*out;
        strict_roots[strict_root_count++] = strict_serialized;
        strict_serialized = NULL;
    }
    strict_leave();
    return hr;
}

static void strict_note_pipeline(const strict_pipeline_note_t* made) {
    if (strict_pipeline_count < STRICT_PIPELINES) {
        strict_pipelines[strict_pipeline_count++] = *made;
    }
}

HRESULT strict_graphics(STRICT_AT, ID3D12Device* device,
                        const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID id, void** out) {
    strict_pipeline_note_t note;
    HRESULT hr;
    uint32_t i;
    strict_enter();
    memset(&note, 0, sizeof(note));
    for (i = 0; i < 8; i++) {
        const D3D12_RENDER_TARGET_BLEND_DESC* const blend = &desc->BlendState.RenderTarget[i];
        if (i >= desc->NumRenderTargets && desc->RTVFormats[i] != DXGI_FORMAT_UNKNOWN) {
            strict_fault(file, line, "a format of target %u, of %u", (unsigned)i,
                         (unsigned)desc->NumRenderTargets);
        }
        if ((i == 0 || desc->BlendState.IndependentBlendEnable) && blend->BlendEnable &&
            (blend->SrcBlend == 0 || blend->DestBlend == 0 || blend->BlendOp == 0 ||
             blend->SrcBlendAlpha == 0 || blend->DestBlendAlpha == 0 || blend->BlendOpAlpha == 0)) {
            strict_fault(file, line, "a blend of target %u without all it is of", (unsigned)i);
        }
        note.targets[i] = desc->RTVFormats[i];
    }
    if (desc->RasterizerState.FillMode == 0 || desc->RasterizerState.CullMode == 0) {
        strict_fault(file, line, "a rasterizer without a fill or cull mode");
    }
    if (desc->DepthStencilState.DepthEnable &&
        (desc->DepthStencilState.DepthFunc == 0 || desc->DSVFormat == DXGI_FORMAT_UNKNOWN)) {
        strict_fault(file, line, "a depth test without a comparison or a target");
    }
    if (desc->DepthStencilState.StencilEnable &&
        (desc->DepthStencilState.FrontFace.StencilFunc == 0 ||
         desc->DepthStencilState.FrontFace.StencilPassOp == 0 ||
         desc->DepthStencilState.BackFace.StencilFunc == 0 ||
         desc->DepthStencilState.BackFace.StencilPassOp == 0)) {
        strict_fault(file, line, "a stencil test without all it is of");
    }
    hr = ID3D12Device_CreateGraphicsPipelineState(device, desc, id, out);
    if (SUCCEEDED(hr)) {
        note.object = (ID3D12PipelineState*)*out;
        note.root = desc->pRootSignature;
        note.target_count = desc->NumRenderTargets;
        note.depth = desc->DSVFormat;
        note.samples = desc->SampleDesc.Count;
        note.topology = desc->PrimitiveTopologyType;
        strict_note_pipeline(&note);
    }
    strict_leave();
    return hr;
}

#ifdef __ID3D12Device2_INTERFACE_DEFINED__
/* As the renderer puts it together: every part of it, in that order */
HRESULT strict_stream(STRICT_AT, ID3D12Device2* device,
                      const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID id, void** out) {
    const d3d12_pipeline_stream_t* const stream =
        (const d3d12_pipeline_stream_t*)desc->pPipelineStateSubobjectStream;
    strict_pipeline_note_t note;
    HRESULT hr;
    uint32_t i;
    strict_enter();
    memset(&note, 0, sizeof(note));
    if (desc->SizeInBytes != sizeof(*stream)) {
        strict_fault(file, line, "a pipeline's parts of another size");
    }
    if (stream->depth_format.part.is == DXGI_FORMAT_UNKNOWN) {
        strict_fault(file, line, "a test of the bounds of a depth that is not there");
    }
    hr = ID3D12Device2_CreatePipelineState(device, desc, id, out);
    if (SUCCEEDED(hr)) {
        for (i = 0; i < 8; i++) {
            note.targets[i] = stream->targets.part.is.formats[i];
        }
        note.object = (ID3D12PipelineState*)*out;
        note.root = stream->root.part.is;
        note.target_count = stream->targets.part.is.count;
        note.depth = stream->depth_format.part.is;
        note.samples = stream->samples.part.is.Count;
        note.topology = stream->topology.part.is;
        strict_note_pipeline(&note);
    }
    strict_leave();
    return hr;
}
#endif

HRESULT strict_compute(STRICT_AT, ID3D12Device* device,
                       const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID id, void** out) {
    strict_pipeline_note_t note;
    HRESULT hr;
    (void)file;
    (void)line;
    strict_enter();
    memset(&note, 0, sizeof(note));
    hr = ID3D12Device_CreateComputePipelineState(device, desc, id, out);
    if (SUCCEEDED(hr)) {
        note.object = (ID3D12PipelineState*)*out;
        note.root = desc->pRootSignature;
        note.is_compute = 1;
        strict_note_pipeline(&note);
    }
    strict_leave();
    return hr;
}

/* --- Views --- */

/* Whether the GPU is done with the lists of that time */
static int strict_is_done(uint64_t execute) {
    const uint64_t mark = strict_fence_values[execute & 4095u];
    return execute <= strict_executes &&
           (execute + 4096u <= strict_executes ||
            (mark != 0 && ID3D12Fence_GetCompletedValue(strict_fences[execute & 4095u]) >= mark));
}

static strict_view_t* strict_view_to(STRICT_AT, D3D12_CPU_DESCRIPTOR_HANDLE to,
                                     strict_view_kind_t kind, D3D12_DESCRIPTOR_HEAP_TYPE type) {
    strict_view_t* view;
    uint32_t i;
    for (i = strict_heap_count; i-- > 0;) {
        const strict_heap_note_t* const heap = &strict_heaps_noted[i];
        if (heap->desc.Type == type && (size_t)to.ptr >= heap->cpu &&
            (size_t)to.ptr < heap->cpu + heap->stride * heap->desc.NumDescriptors) {
            break;
        }
        if (i == 0) {
            strict_fault(file, line, "a view written outside every heap of its kind");
        }
    }
    view = strict_view_slot((size_t)to.ptr);
    if (view->last_execute != 0 && !strict_is_done(view->last_execute)) {
        strict_fault(file, line, "a descriptor written that the GPU may be reading");
    }
    memset(view, 0, sizeof(*view));
    view->at = (size_t)to.ptr;
    view->kind = kind;
    return view;
}

/* Views copied from a heap of the CPU's own: they are what those are now */
void strict_copy_views(STRICT_AT, ID3D12Device* device, UINT count, D3D12_CPU_DESCRIPTOR_HANDLE to,
                       D3D12_CPU_DESCRIPTOR_HANDLE from, D3D12_DESCRIPTOR_HEAP_TYPE type) {
    const strict_heap_note_t* heap = NULL;
    uint32_t i;
    strict_enter();
    for (i = 0; i < strict_heap_count; i++) {
        const strict_heap_note_t* const tried = &strict_heaps_noted[i];
        if (tried->desc.Type == type && (size_t)from.ptr >= tried->cpu &&
            (size_t)from.ptr + (count - 1u) * tried->stride <
                tried->cpu + tried->stride * tried->desc.NumDescriptors) {
            heap = tried;
        }
    }
    if (!heap || count == 0) {
        strict_fault(file, line, "views copied from outside every heap of their kind");
    } else if (heap->desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) {
        strict_fault(file, line, "views copied from a heap shaders read, which is slow to read");
    }
    for (i = 0; heap && i < count; i++) {
        const strict_view_t was = *strict_view_slot((size_t)from.ptr + i * heap->stride);
        D3D12_CPU_DESCRIPTOR_HANDLE at;
        strict_view_t* view;
        at.ptr = to.ptr + i * heap->stride;
        if (was.kind == STRICT_NO_VIEW || (was.resource && was.resource->is_gone)) {
            strict_fault(file, line, "view %u copied is of nothing, or of what was let go of",
                         (unsigned)i);
        }
        view = strict_view_to(file, line, at, was.kind, type);
        *view = was;
        view->at = (size_t)at.ptr;
        view->last_execute = 0;
    }
    ID3D12Device_CopyDescriptorsSimple(device, count, to, from, type);
    strict_leave();
}

/* The part of a texture a view is of, against what there is */
static void strict_view_part(STRICT_AT, strict_view_t* view, uint32_t mip, uint32_t mips,
                             uint32_t layer, uint32_t layers, DXGI_FORMAT format) {
    const D3D12_RESOURCE_DESC* const desc = view->resource ? &view->resource->desc : NULL;
    view->first_mip = mip;
    view->mip_count = mips;
    view->first_layer = layer;
    view->layer_count = layers;
    view->format = format;
    if (mips == 0 || layers == 0) {
        strict_fault(file, line, "a view of %u levels, %u layers", (unsigned)mips,
                     (unsigned)layers);
    }
    if (!desc) {
        return;
    }
    if (mip + mips > desc->MipLevels || (desc->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D &&
                                         layer + layers > desc->DepthOrArraySize)) {
        strict_fault(file, line, "levels %u+%u, layers %u+%u of a texture that has %u and %u",
                     (unsigned)mip, (unsigned)mips, (unsigned)layer, (unsigned)layers,
                     (unsigned)desc->MipLevels, (unsigned)desc->DepthOrArraySize);
    }
    if (strict_family(format) != strict_family(desc->Format) ||
        (!strict_is_typeless(desc->Format) && format != desc->Format)) {
        strict_fault(file, line, "a view of format %d of a texture of format %d", (int)format,
                     (int)desc->Format);
    }
}

static void strict_view_buffer(STRICT_AT, const strict_resource_note_t* note, DXGI_FORMAT format,
                               UINT64 first, UINT count, UINT stride, int is_raw) {
    const uint64_t element = stride ? stride : 4u;
    if (is_raw && (format != DXGI_FORMAT_R32_TYPELESS || (first & 3u) || stride)) {
        strict_fault(file, line, "a raw view of format %d from element %lu", (int)format,
                     (unsigned long)first);
    }
    if (count == 0) {
        strict_fault(file, line, "a view of a buffer with no elements");
    }
    if (note && (note->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
                 (first + count) * element > note->desc.Width)) {
        strict_fault(file, line, "elements %lu+%lu of a buffer of %lu bytes", (unsigned long)first,
                     (unsigned long)count, (unsigned long)note->desc.Width);
    }
}

void strict_srv(STRICT_AT, ID3D12Device* device, ID3D12Resource* resource,
                const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE to) {
    strict_view_t* view;
    strict_resource_note_t* note;
    uint32_t mips;
    int is_multisampled = 0;
    strict_enter();
    note = resource ? strict_use(file, line, resource, "a view to read") : NULL;
    view = strict_view_to(file, line, to, STRICT_SRV, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    view->resource = note;
    if (!(desc->Shader4ComponentMapping >> 12 & 1u)) {
        strict_fault(file, line, "a component mapping without its mark (%#x)",
                     (unsigned)desc->Shader4ComponentMapping);
    }
    if (note && (note->desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
        strict_fault(file, line, "a resource shaders may not read");
    }
    switch (desc->ViewDimension) {
    case D3D12_SRV_DIMENSION_BUFFER:
        strict_view_buffer(file, line, note, desc->Format, desc->Buffer.FirstElement,
                           desc->Buffer.NumElements, desc->Buffer.StructureByteStride,
                           (desc->Buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0);
        break;
    case D3D12_SRV_DIMENSION_TEXTURE1D:
    case D3D12_SRV_DIMENSION_TEXTURE1DARRAY:
        strict_view_part(file, line, view, desc->Texture1D.MostDetailedMip,
                         desc->Texture1D.MipLevels, 0, 1, desc->Format);
        break;
    case D3D12_SRV_DIMENSION_TEXTURE2D:
        mips = desc->Texture2D.MipLevels;
        view->plane = desc->Texture2D.PlaneSlice;
        strict_view_part(file, line, view, desc->Texture2D.MostDetailedMip, mips, 0, 1,
                         desc->Format);
        break;
    case D3D12_SRV_DIMENSION_TEXTURE2DARRAY:
        view->plane = desc->Texture2DArray.PlaneSlice;
        strict_view_part(file, line, view, desc->Texture2DArray.MostDetailedMip,
                         desc->Texture2DArray.MipLevels, desc->Texture2DArray.FirstArraySlice,
                         desc->Texture2DArray.ArraySize, desc->Format);
        break;
    case D3D12_SRV_DIMENSION_TEXTURE2DMS:
        is_multisampled = 1;
        strict_view_part(file, line, view, 0, 1, 0, 1, desc->Format);
        break;
    case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY:
        is_multisampled = 1;
        strict_view_part(file, line, view, 0, 1, desc->Texture2DMSArray.FirstArraySlice,
                         desc->Texture2DMSArray.ArraySize, desc->Format);
        break;
    case D3D12_SRV_DIMENSION_TEXTURE3D:
        strict_view_part(file, line, view, desc->Texture3D.MostDetailedMip,
                         desc->Texture3D.MipLevels, 0, 1, desc->Format);
        if (note && note->desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
            strict_fault(file, line, "a volume's view of what is none");
        }
        break;
    case D3D12_SRV_DIMENSION_TEXTURECUBE:
        strict_view_part(file, line, view, desc->TextureCube.MostDetailedMip,
                         desc->TextureCube.MipLevels, 0, 6, desc->Format);
        break;
    case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY:
        strict_view_part(file, line, view, desc->TextureCubeArray.MostDetailedMip,
                         desc->TextureCubeArray.MipLevels, desc->TextureCubeArray.First2DArrayFace,
                         desc->TextureCubeArray.NumCubes * 6u, desc->Format);
        break;
    default:
        strict_fault(file, line, "a view of no dimension");
        break;
    }
    if (note && note->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
        is_multisampled != (note->desc.SampleDesc.Count > 1)) {
        strict_fault(file, line, "samples: the view's and the texture's");
    }
    if (desc->ViewDimension != D3D12_SRV_DIMENSION_BUFFER &&
        (strict_is_typeless(desc->Format) || strict_is_depth(desc->Format))) {
        strict_fault(file, line, "a view to read of format %d", (int)desc->Format);
    }
    ID3D12Device_CreateShaderResourceView(device, resource, desc, to);
    strict_leave();
}

void strict_uav(STRICT_AT, ID3D12Device* device, ID3D12Resource* resource, ID3D12Resource* counter,
                const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE to) {
    strict_view_t* view;
    strict_resource_note_t* note;
    strict_enter();
    note = resource ? strict_use(file, line, resource, "a view to write") : NULL;
    view = strict_view_to(file, line, to, STRICT_UAV, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    view->resource = note;
    if (note && !(note->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
        strict_fault(file, line, "a view to write of what shaders may not write");
    }
    switch (desc->ViewDimension) {
    case D3D12_UAV_DIMENSION_BUFFER:
        strict_view_buffer(file, line, note, desc->Format, desc->Buffer.FirstElement,
                           desc->Buffer.NumElements, desc->Buffer.StructureByteStride,
                           (desc->Buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW) != 0);
        break;
    case D3D12_UAV_DIMENSION_TEXTURE2D:
        strict_view_part(file, line, view, desc->Texture2D.MipSlice, 1, 0, 1, desc->Format);
        break;
    case D3D12_UAV_DIMENSION_TEXTURE2DARRAY:
        strict_view_part(file, line, view, desc->Texture2DArray.MipSlice, 1,
                         desc->Texture2DArray.FirstArraySlice, desc->Texture2DArray.ArraySize,
                         desc->Format);
        break;
    case D3D12_UAV_DIMENSION_TEXTURE1D:
        strict_view_part(file, line, view, desc->Texture1D.MipSlice, 1, 0, 1, desc->Format);
        break;
    case D3D12_UAV_DIMENSION_TEXTURE1DARRAY:
        strict_view_part(file, line, view, desc->Texture1DArray.MipSlice, 1,
                         desc->Texture1DArray.FirstArraySlice, desc->Texture1DArray.ArraySize,
                         desc->Format);
        break;
    case D3D12_UAV_DIMENSION_TEXTURE3D:
        if (desc->Texture3D.WSize == 0) {
            strict_fault(file, line, "a view to write of a volume with no slices");
        } else if (note && desc->Texture3D.WSize != ~0u) {
            const uint32_t depth =
                (uint32_t)note->desc.DepthOrArraySize >> desc->Texture3D.MipSlice;
            if (desc->Texture3D.FirstWSlice + desc->Texture3D.WSize > (depth ? depth : 1u)) {
                strict_fault(file, line, "more slices than the level has");
            }
        }
        strict_view_part(file, line, view, desc->Texture3D.MipSlice, 1, 0, 1, desc->Format);
        break;
    default:
        strict_fault(file, line, "a view of no dimension");
        break;
    }
    if (note && note->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support;
        memset(&support, 0, sizeof(support));
        support.Format = desc->Format;
        if (FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_FORMAT_SUPPORT, &support,
                                                    sizeof(support))) ||
            !(support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW)) {
            strict_fault(file, line, "format %d is none shaders write", (int)desc->Format);
        }
    }
    ID3D12Device_CreateUnorderedAccessView(device, resource, counter, desc, to);
    strict_leave();
}

void strict_rtv(STRICT_AT, ID3D12Device* device, ID3D12Resource* resource,
                const D3D12_RENDER_TARGET_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE to) {
    strict_view_t* view;
    strict_resource_note_t* note;
    strict_enter();
    note = resource ? strict_use(file, line, resource, "a target's view") : NULL;
    view = strict_view_to(file, line, to, STRICT_RTV, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    view->resource = note;
    if (note && !(note->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) {
        strict_fault(file, line, "a target's view of what is none");
    }
    if (!desc) {
        if (!note || strict_is_typeless(note->desc.Format)) {
            strict_fault(file, line, "a target's view that has to say what it is");
        } else {
            strict_view_part(file, line, view, 0, 1, 0, strict_layers(&note->desc),
                             note->desc.Format);
        }
    } else if (desc->ViewDimension == D3D12_RTV_DIMENSION_TEXTURE2DARRAY ||
               desc->ViewDimension == D3D12_RTV_DIMENSION_TEXTURE2D) {
        const int is_array = desc->ViewDimension == D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
        strict_view_part(file, line, view, desc->Texture2DArray.MipSlice, 1,
                         is_array ? desc->Texture2DArray.FirstArraySlice : 0,
                         is_array ? desc->Texture2DArray.ArraySize : 1, desc->Format);
        if (note && note->desc.SampleDesc.Count > 1) {
            strict_fault(file, line, "samples: the view's and the target's");
        }
    } else if (desc->ViewDimension == D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY) {
        strict_view_part(file, line, view, 0, 1, desc->Texture2DMSArray.FirstArraySlice,
                         desc->Texture2DMSArray.ArraySize, desc->Format);
        if (note && note->desc.SampleDesc.Count == 1) {
            strict_fault(file, line, "samples: the view's and the target's");
        }
    }
    if (desc && strict_is_typeless(desc->Format)) {
        strict_fault(file, line, "a target's view of format %d", (int)desc->Format);
    }
    ID3D12Device_CreateRenderTargetView(device, resource, desc, to);
    strict_leave();
}

void strict_dsv(STRICT_AT, ID3D12Device* device, ID3D12Resource* resource,
                const D3D12_DEPTH_STENCIL_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE to) {
    strict_view_t* view;
    strict_resource_note_t* note;
    strict_enter();
    note = resource ? strict_use(file, line, resource, "a depth target's view") : NULL;
    view = strict_view_to(file, line, to, STRICT_DSV, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    view->resource = note;
    view->plane = ~0u;
    view->is_read_only = (desc->Flags & D3D12_DSV_FLAG_READ_ONLY_DEPTH) != 0;
    if (!strict_is_depth(desc->Format)) {
        strict_fault(file, line, "a depth target's view of format %d", (int)desc->Format);
    }
    if ((desc->Flags & D3D12_DSV_FLAG_READ_ONLY_STENCIL) && strict_planes(desc->Format) == 1) {
        strict_fault(file, line, "stencil only to be read, of a format without");
    }
    if (desc->ViewDimension == D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY) {
        strict_view_part(file, line, view, 0, 1, desc->Texture2DMSArray.FirstArraySlice,
                         desc->Texture2DMSArray.ArraySize, desc->Format);
    } else {
        strict_view_part(file, line, view, desc->Texture2DArray.MipSlice, 1,
                         desc->Texture2DArray.FirstArraySlice, desc->Texture2DArray.ArraySize,
                         desc->Format);
    }
    if (note && (desc->ViewDimension == D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY) !=
                    (note->desc.SampleDesc.Count > 1)) {
        strict_fault(file, line, "samples: the view's and the depth target's");
    }
    ID3D12Device_CreateDepthStencilView(device, resource, desc, to);
    strict_leave();
}

void strict_sampler(STRICT_AT, ID3D12Device* device, const D3D12_SAMPLER_DESC* desc,
                    D3D12_CPU_DESCRIPTOR_HANDLE to) {
    const uint32_t filter = (uint32_t)desc->Filter;
    strict_enter();
    strict_view_to(file, line, to, STRICT_SAMPLER, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    if (desc->AddressU < 1 || desc->AddressU > 5 || desc->AddressV < 1 || desc->AddressV > 5 ||
        desc->AddressW < 1 || desc->AddressW > 5) {
        strict_fault(file, line, "a sampler of address modes %d %d %d", (int)desc->AddressU,
                     (int)desc->AddressV, (int)desc->AddressW);
    }
    if ((filter & 0x40u) && (filter & 0x7fu) != 0x55u && (filter & 0x7fu) != 0x54u) {
        strict_fault(file, line, "a sampler of filter %#x", (unsigned)filter);
    }
    if ((filter & 0x80u) && (desc->ComparisonFunc < 1 || desc->ComparisonFunc > 8)) {
        strict_fault(file, line, "a sampler that compares by nothing");
    }
    if (desc->MaxAnisotropy > 16 || ((filter & 0x40u) && desc->MaxAnisotropy == 0) ||
        !(desc->MipLODBias >= -16.0f && desc->MipLODBias <= 15.99f) ||
        desc->MinLOD != desc->MinLOD || desc->MaxLOD != desc->MaxLOD) {
        strict_fault(file, line, "a sampler of anisotropy %u, bias %f",
                     (unsigned)desc->MaxAnisotropy, (double)desc->MipLODBias);
    }
    ID3D12Device_CreateSampler(device, desc, to);
    strict_leave();
}

/* --- Lists --- */

static uint32_t strict_allocator_of(ID3D12CommandAllocator* object) {
    uint32_t i;
    for (i = 0; i < strict_allocator_count; i++) {
        if (strict_allocators[i].object == object) {
            return i;
        }
    }
    if (strict_allocator_count < 256u) {
        strict_allocators[strict_allocator_count].object = object;
        return strict_allocator_count++;
    }
    return 0;
}

HRESULT strict_allocator_reset(STRICT_AT, ID3D12CommandAllocator* allocator) {
    HRESULT hr;
    uint32_t number;
    strict_enter();
    number = strict_allocator_of(allocator);
    if (strict_allocators[number].last_execute != 0 &&
        !strict_is_done(strict_allocators[number].last_execute)) {
        strict_fault(file, line, "a list's memory reset that the GPU may be reading");
    }
    hr = ID3D12CommandAllocator_Reset(allocator);
    strict_leave();
    return hr;
}

static const strict_pipeline_note_t* strict_pipeline_of(ID3D12PipelineState* object) {
    uint32_t i;
    for (i = strict_pipeline_count; i-- > 0;) {
        if (strict_pipelines[i].object == object) {
            return &strict_pipelines[i];
        }
    }
    return NULL;
}

/* Begun anew: nothing is recorded or set */
static void strict_begin(strict_list_t* list, ID3D12CommandAllocator* allocator,
                         ID3D12PipelineState* state) {
    ID3D12GraphicsCommandList* const object = list->object;
    strict_event_t* const events = list->events;
    const uint32_t room = list->event_room;
    memset(list, 0, sizeof(*list));
    list->object = object;
    list->events = events;
    list->event_room = room;
    list->is_open = 1;
    list->allocator = strict_allocator_of(allocator) + 1u;
    list->pipeline = state ? strict_pipeline_of(state) : NULL;
}

HRESULT strict_list(STRICT_AT, ID3D12Device* device, UINT node, D3D12_COMMAND_LIST_TYPE type,
                    ID3D12CommandAllocator* allocator, ID3D12PipelineState* state, REFIID id,
                    void** out) {
    HRESULT hr;
    (void)file;
    (void)line;
    strict_enter();
    hr = ID3D12Device_CreateCommandList(device, node, type, allocator, state, id, out);
    if (SUCCEEDED(hr)) {
        /* (where one was that has been let go of, maybe) */
        strict_begin(strict_list_of((ID3D12GraphicsCommandList*)*out), allocator, state);
    }
    strict_leave();
    return hr;
}

HRESULT strict_reset(STRICT_AT, ID3D12GraphicsCommandList* object,
                     ID3D12CommandAllocator* allocator, ID3D12PipelineState* state) {
    strict_list_t* list;
    HRESULT hr;
    strict_enter();
    list = strict_list_of(object);
    if (list->is_open) {
        strict_fault(file, line, "a list begun again that is not closed");
    }
    strict_begin(list, allocator, state);
    hr = ID3D12GraphicsCommandList_Reset(object, allocator, state);
    strict_leave();
    return hr;
}

HRESULT strict_close(STRICT_AT, ID3D12GraphicsCommandList* object) {
    strict_list_t* list;
    HRESULT hr;
    strict_enter();
    list = strict_record(file, line, object);
    list->is_open = 0;
    hr = ID3D12GraphicsCommandList_Close(object);
    if (FAILED(hr)) {
        strict_fault(file, line, "a list that cannot be closed (%#lx)", (unsigned long)hr);
        list->is_bad = 1;
    }
    if (list->is_bad) {
        hr = E_INVALIDARG; /* as the system's own says of a list with such a copy in it */
    }
    strict_leave();
    return hr;
}

static void strict_event(STRICT_AT, strict_list_t* list, strict_resource_note_t* resource,
                         uint32_t first_mip, uint32_t mip_count, uint32_t first_layer,
                         uint32_t layer_count, uint32_t plane, uint32_t before, uint32_t after,
                         int is_barrier) {
    strict_event_t* event;
    if (!resource) {
        return;
    }
    if (list->event_count == list->event_room) {
        list->event_room = list->event_room ? list->event_room * 2u : 1024u;
        list->events =
            (strict_event_t*)realloc(list->events, list->event_room * sizeof(*list->events));
    }
    event = &list->events[list->event_count++];
    event->resource = resource;
    event->first_mip = first_mip;
    event->mip_count = mip_count;
    event->first_layer = first_layer;
    event->layer_count = layer_count;
    event->plane = plane;
    event->before = before;
    event->after = after;
    event->is_barrier = is_barrier;
    event->file = file;
    event->line = line;
}

/* A use of a whole resource in @state */
static void strict_whole(STRICT_AT, strict_list_t* list, strict_resource_note_t* resource,
                         uint32_t state) {
    strict_event(file, line, list, resource, 0, ~0u, 0, ~0u, ~0u, 0, state, 0);
}

static void strict_part(STRICT_AT, strict_list_t* list, strict_resource_note_t* resource,
                        uint32_t part, uint32_t state) {
    if (resource) {
        const uint32_t mips = resource->desc.MipLevels;
        const uint32_t layers = strict_layers(&resource->desc);
        strict_event(file, line, list, resource, part % mips, 1, part / mips % layers, 1,
                     part / (mips * layers), 0, state, 0);
    }
}

static void strict_of_view(STRICT_AT, strict_list_t* list, const strict_view_t* view,
                           uint32_t state) {
    strict_event(file, line, list, view->resource, view->first_mip, view->mip_count,
                 view->first_layer, view->layer_count, view->plane, 0, state, 0);
}

void strict_barrier(STRICT_AT, ID3D12GraphicsCommandList* object, UINT count,
                    const D3D12_RESOURCE_BARRIER* barriers) {
    strict_list_t* list;
    UINT i;
    strict_enter();
    list = strict_record(file, line, object);
    for (i = 0; i < count; i++) {
        const D3D12_RESOURCE_TRANSITION_BARRIER* const t = &barriers[i].Transition;
        strict_resource_note_t* note;
        if (barriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
            continue;
        }
        note = strict_use(file, line, t->pResource, "a barrier");
        if (t->StateBefore == t->StateAfter) {
            strict_fault(file, line, "a barrier from %#x to itself", (unsigned)t->StateBefore);
        }
        if (((t->StateAfter & STRICT_WRITES) && (t->StateAfter & (t->StateAfter - 1))) ||
            ((t->StateBefore & STRICT_WRITES) && (t->StateBefore & (t->StateBefore - 1)))) {
            strict_fault(file, line, "a barrier from %#x to %#x: written and more",
                         (unsigned)t->StateBefore, (unsigned)t->StateAfter);
        }
        if (!note) {
            continue;
        }
        if (note->heap != D3D12_HEAP_TYPE_DEFAULT) {
            strict_fault(file, line, "a barrier of an upload or readback buffer");
        }
        if (((t->StateAfter & D3D12_RESOURCE_STATE_RENDER_TARGET) &&
             !(note->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) ||
            ((t->StateAfter & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) &&
             !(note->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) ||
            ((t->StateAfter &
              (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_DEPTH_READ)) &&
             !(note->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))) {
            strict_fault(file, line, "a barrier to %#x, which it may not be in",
                         (unsigned)t->StateAfter);
        }
        if (note->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
            (t->StateAfter &
             (D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER |
              D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT))) {
            strict_fault(file, line, "a barrier of a texture to a buffer's state %#x",
                         (unsigned)t->StateAfter);
        }
        if (t->Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            strict_event(file, line, list, note, 0, ~0u, 0, ~0u, ~0u, (uint32_t)t->StateBefore,
                         (uint32_t)t->StateAfter, 1);
        } else {
            const uint32_t mips = note->desc.MipLevels;
            const uint32_t layers = strict_layers(&note->desc);
            if (t->Subresource >= note->parts) {
                strict_fault(file, line, "a barrier of a part that is not there");
            }
            strict_event(file, line, list, note, t->Subresource % mips, 1,
                         t->Subresource / mips % layers, 1, t->Subresource / (mips * layers),
                         (uint32_t)t->StateBefore, (uint32_t)t->StateAfter, 1);
        }
    }
    ID3D12GraphicsCommandList_ResourceBarrier(object, count, barriers);
    strict_leave();
}

/* What an event asks of one part, as the queue comes to it */
static void strict_apply(const strict_event_t* event, uint32_t part) {
    strict_resource_note_t* const note = event->resource;
    const int is_buffer = note->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    const int is_shared =
        is_buffer || (note->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS);
    uint32_t* const state = &note->states[part];
    if (note->heap != D3D12_HEAP_TYPE_DEFAULT) {
        if ((*state & event->after) != event->after) {
            strict_fault(event->file, event->line, "an upload or readback buffer used as %#x",
                         (unsigned)event->after);
        }
        return;
    }
    if (event->is_barrier) {
        /* (one nothing was done with yet can be said to be in any state it goes to by itself) */
        if (*state != event->before && !(*state == 0 && is_shared)) {
            strict_fault(event->file, event->line,
                         "a barrier from %#x to %#x of what is in %#x (part %u, format %d)",
                         (unsigned)event->before, (unsigned)event->after, (unsigned)*state,
                         (unsigned)part, (int)note->desc.Format);
        }
        *state = event->after;
        note->promoted[part] = 0;
        return;
    }
    if (event->after & STRICT_WRITES ? *state == event->after
                                     : *state != 0 && (*state & event->after) == event->after) {
        return;
    }
    if (*state == 0 ||
        (note->promoted[part] && !(*state & STRICT_WRITES) && !(event->after & STRICT_WRITES))) {
        if (is_shared ||
            !(event->after & ~(uint32_t)(STRICT_READ_BY_SHADERS | D3D12_RESOURCE_STATE_COPY_DEST |
                                         D3D12_RESOURCE_STATE_COPY_SOURCE))) {
            *state |= event->after;
            note->promoted[part] = 1;
            return;
        }
    }
    strict_fault(event->file, event->line, "used as %#x what is in %#x (part %u, format %d)",
                 (unsigned)event->after, (unsigned)*state, (unsigned)part, (int)note->desc.Format);
    *state = event->after;
}

void strict_execute(STRICT_AT, ID3D12CommandQueue* queue, UINT count,
                    ID3D12CommandList* const* lists) {
    UINT i;
    uint32_t k;
    strict_enter();
    strict_executes++;
    strict_fence_values[strict_executes & 4095u] = 0;
    for (i = 0; i < count; i++) {
        strict_list_t* const list = strict_list_of((ID3D12GraphicsCommandList*)lists[i]);
        if (list->is_open || list->is_bad) {
            strict_fault(file, line, "a list given to the queue that is not closed");
        }
        if (list->allocator != 0) {
            strict_allocators[list->allocator - 1u].last_execute = strict_executes;
        }
        for (k = 0; k < list->event_count; k++) {
            const strict_event_t* const event = &list->events[k];
            strict_resource_note_t* const note = event->resource;
            const int is_buffer = note->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
            const uint32_t mips = is_buffer ? 1u : note->desc.MipLevels;
            const uint32_t layers = is_buffer ? 1u : strict_layers(&note->desc);
            uint32_t part;
            note->last_execute = strict_executes;
            if (note->is_gone) {
                strict_fault(event->file, event->line, "a list that names what was let go of");
                continue;
            }
            for (part = 0; part < note->parts; part++) {
                const uint32_t mip = part % mips;
                const uint32_t layer = part / mips % layers;
                const uint32_t plane = part / (mips * layers);
                if (mip >= event->first_mip && mip - event->first_mip < event->mip_count &&
                    layer >= event->first_layer &&
                    layer - event->first_layer < event->layer_count &&
                    (event->plane == ~0u || event->plane == plane)) {
                    strict_apply(event, part);
                }
            }
        }
    }
    /* What decays: buffers, and textures that were only read without having been put in a state */
    for (k = 0; k < strict_resource_count; k++) {
        strict_resource_note_t* const note = strict_resources[k];
        uint32_t part;
        if (note->last_execute != strict_executes || note->heap != D3D12_HEAP_TYPE_DEFAULT) {
            continue;
        }
        for (part = 0; part < note->parts; part++) {
            if (note->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ||
                (note->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) ||
                (note->promoted[part] && !(note->states[part] & STRICT_WRITES))) {
                note->states[part] = 0;
                note->promoted[part] = 0;
            }
        }
    }
    ID3D12CommandQueue_ExecuteCommandLists(queue, count, lists);
    strict_leave();
}

HRESULT strict_signal(STRICT_AT, ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value) {
    HRESULT hr;
    (void)file;
    (void)line;
    strict_enter();
    if (strict_fence_values[strict_executes & 4095u] == 0) {
        if (strict_fences[strict_executes & 4095u]) {
            ID3D12Fence_Release(strict_fences[strict_executes & 4095u]);
        }
        ID3D12Fence_AddRef(fence);
        strict_fences[strict_executes & 4095u] = fence;
        strict_fence_values[strict_executes & 4095u] = value;
    }
    hr = ID3D12CommandQueue_Signal(queue, fence, value);
    strict_leave();
    return hr;
}

/* --- Copies --- */

void strict_copy_buffer(STRICT_AT, ID3D12GraphicsCommandList* object, ID3D12Resource* to,
                        UINT64 to_at, ID3D12Resource* from, UINT64 from_at, UINT64 bytes) {
    strict_list_t* list;
    strict_resource_note_t* target;
    strict_resource_note_t* source;
    strict_enter();
    list = strict_record(file, line, object);
    target = strict_use(file, line, to, "a copy to");
    source = strict_use(file, line, from, "a copy from");
    if (target && source &&
        (bytes == 0 || to_at + bytes > target->desc.Width || from_at + bytes > source->desc.Width ||
         target == source)) {
        strict_fault(file, line, "a copy of %lu bytes from %lu of %lu to %lu of %lu%s",
                     (unsigned long)bytes, (unsigned long)from_at,
                     (unsigned long)source->desc.Width, (unsigned long)to_at,
                     (unsigned long)target->desc.Width, target == source ? ", to itself" : "");
        list->is_bad = 1;
    }
    strict_whole(file, line, list, source, D3D12_RESOURCE_STATE_COPY_SOURCE);
    strict_whole(file, line, list, target, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyBufferRegion(object, to, to_at, from, from_at, bytes);
    strict_leave();
}

static void strict_place(STRICT_AT, strict_list_t* list, const D3D12_TEXTURE_COPY_LOCATION* place,
                         uint32_t state) {
    strict_resource_note_t* const note = strict_use(file, line, place->pResource, "a copy");
    if (!note) {
        return;
    }
    if (place->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) {
        const D3D12_SUBRESOURCE_FOOTPRINT* const f = &place->PlacedFootprint.Footprint;
        if ((place->PlacedFootprint.Offset & 511u) || (f->RowPitch & 255u) || f->Width == 0 ||
            f->Height == 0 || f->Depth == 0 ||
            (uint64_t)f->RowPitch * (strict_is_block(f->Format) ? f->Height / 4u : f->Height) *
                    f->Depth >
                note->desc.Width - place->PlacedFootprint.Offset + f->RowPitch ||
            note->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
            (strict_is_block(f->Format) && ((f->Width & 3u) || (f->Height & 3u)))) {
            strict_fault(file, line, "rows at %lu, %u apart, %ux%ux%u of format %d",
                         (unsigned long)place->PlacedFootprint.Offset, (unsigned)f->RowPitch,
                         (unsigned)f->Width, (unsigned)f->Height, (unsigned)f->Depth,
                         (int)f->Format);
        }
        strict_whole(file, line, list, note, state);
    } else {
        if (note->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ||
            place->SubresourceIndex >= note->parts) {
            strict_fault(file, line, "a copy of a part that is not there");
        }
        strict_part(file, line, list, note, place->SubresourceIndex, state);
    }
}

void strict_copy_texture(STRICT_AT, ID3D12GraphicsCommandList* object,
                         const D3D12_TEXTURE_COPY_LOCATION* to, UINT x, UINT y, UINT z,
                         const D3D12_TEXTURE_COPY_LOCATION* from, const D3D12_BOX* box) {
    strict_list_t* list;
    const strict_resource_note_t* source;
    strict_enter();
    list = strict_record(file, line, object);
    strict_place(file, line, list, from, D3D12_RESOURCE_STATE_COPY_SOURCE);
    strict_place(file, line, list, to, D3D12_RESOURCE_STATE_COPY_DEST);
    source = strict_find(from->pResource);
    if (source && from->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
        to->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
        const strict_resource_note_t* const target = strict_find(to->pResource);
        if (target && (strict_family(target->desc.Format) != strict_family(source->desc.Format) ||
                       target->desc.SampleDesc.Count != source->desc.SampleDesc.Count ||
                       (box && (x + box->right - box->left > target->desc.Width ||
                                y + box->bottom - box->top > target->desc.Height)))) {
            strict_fault(file, line, "a copy between textures of formats %d and %d, or past one",
                         (int)source->desc.Format, (int)target->desc.Format);
        }
    }
    if (box && source) {
        if (box->left >= box->right || box->top >= box->bottom || box->front >= box->back) {
            strict_fault(file, line, "a copy of an empty box");
        }
        if (source->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
            (box->right > source->desc.Width || box->bottom > source->desc.Height ||
             source->desc.SampleDesc.Count > 1 ||
             (source->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))) {
            strict_fault(file, line, "a copy of a box of what is copied whole or not at all");
        }
    }
    ID3D12GraphicsCommandList_CopyTextureRegion(object, to, x, y, z, from, box);
    strict_leave();
}

void strict_copy_resource(STRICT_AT, ID3D12GraphicsCommandList* object, ID3D12Resource* to,
                          ID3D12Resource* from) {
    strict_list_t* list;
    strict_resource_note_t* target;
    strict_resource_note_t* source;
    strict_enter();
    list = strict_record(file, line, object);
    target = strict_use(file, line, to, "a copy to");
    source = strict_use(file, line, from, "a copy from");
    if (target && source &&
        (target == source || target->desc.Width != source->desc.Width ||
         target->desc.Height != source->desc.Height ||
         target->desc.DepthOrArraySize != source->desc.DepthOrArraySize ||
         target->desc.MipLevels != source->desc.MipLevels ||
         target->desc.SampleDesc.Count != source->desc.SampleDesc.Count ||
         strict_family(target->desc.Format) != strict_family(source->desc.Format))) {
        strict_fault(file, line, "a copy of a whole resource to one of another kind");
    }
    strict_whole(file, line, list, source, D3D12_RESOURCE_STATE_COPY_SOURCE);
    strict_whole(file, line, list, target, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyResource(object, to, from);
    strict_leave();
}

void strict_resolve(STRICT_AT, ID3D12GraphicsCommandList* object, ID3D12Resource* to, UINT to_part,
                    ID3D12Resource* from, UINT from_part, DXGI_FORMAT format) {
    strict_list_t* list;
    strict_resource_note_t* target;
    strict_resource_note_t* source;
    strict_enter();
    list = strict_record(file, line, object);
    target = strict_use(file, line, to, "a resolve to");
    source = strict_use(file, line, from, "a resolve from");
    if (target && source &&
        (target->desc.SampleDesc.Count != 1 || source->desc.SampleDesc.Count <= 1 ||
         strict_is_typeless(format) || target->desc.Width != source->desc.Width ||
         target->desc.Height != source->desc.Height ||
         strict_family(format) != strict_family(source->desc.Format) ||
         strict_family(format) != strict_family(target->desc.Format))) {
        strict_fault(file, line, "a resolve between two that do not go together");
    }
    strict_part(file, line, list, source, from_part, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    strict_part(file, line, list, target, to_part, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    ID3D12GraphicsCommandList_ResolveSubresource(object, to, to_part, from, from_part, format);
    strict_leave();
}

/* --- Targets --- */

static const strict_view_t* strict_target(STRICT_AT, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                                          strict_view_kind_t kind) {
    const strict_view_t* const view = handle.ptr ? strict_view_slot((size_t)handle.ptr) : NULL;
    if (!view || view->kind != kind) {
        strict_fault(file, line, "a target's handle that is no view (%#lx)",
                     (unsigned long)handle.ptr);
        return NULL;
    }
    if (view->resource && view->resource->is_gone) {
        strict_fault(file, line, "a view of a target that was let go of");
        return NULL;
    }
    return view;
}

void strict_clear_rtv(STRICT_AT, ID3D12GraphicsCommandList* object, D3D12_CPU_DESCRIPTOR_HANDLE at,
                      const FLOAT* colour, UINT count, const D3D12_RECT* rects) {
    const strict_view_t* view;
    strict_list_t* list;
    strict_enter();
    list = strict_record(file, line, object);
    view = strict_target(file, line, at, STRICT_RTV);
    if (view) {
        strict_of_view(file, line, list, view, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    ID3D12GraphicsCommandList_ClearRenderTargetView(object, at, colour, count, rects);
    strict_leave();
}

void strict_clear_dsv(STRICT_AT, ID3D12GraphicsCommandList* object, D3D12_CPU_DESCRIPTOR_HANDLE at,
                      D3D12_CLEAR_FLAGS flags, FLOAT depth, UINT8 stencil, UINT count,
                      const D3D12_RECT* rects) {
    const strict_view_t* view;
    strict_list_t* list;
    strict_enter();
    list = strict_record(file, line, object);
    view = strict_target(file, line, at, STRICT_DSV);
    if (view) {
        strict_of_view(file, line, list, view, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        if ((flags & D3D12_CLEAR_FLAG_STENCIL) && strict_planes(view->format) == 1) {
            strict_fault(file, line, "stencil cleared of a format without");
        }
        if (view->is_read_only) {
            strict_fault(file, line, "a clear through a view that only reads");
        }
    }
    if (!(depth >= 0.0f && depth <= 1.0f)) {
        strict_fault(file, line, "depth cleared to %f", (double)depth);
    }
    ID3D12GraphicsCommandList_ClearDepthStencilView(object, at, flags, depth, stencil, count,
                                                    rects);
    strict_leave();
}

void strict_targets(STRICT_AT, ID3D12GraphicsCommandList* object, UINT count,
                    const D3D12_CPU_DESCRIPTOR_HANDLE* views, BOOL is_range,
                    const D3D12_CPU_DESCRIPTOR_HANDLE* depth) {
    strict_list_t* list;
    UINT i;
    strict_enter();
    list = strict_record(file, line, object);
    memset(list->targets, 0, sizeof(list->targets));
    memset(&list->depth, 0, sizeof(list->depth));
    list->target_count = count;
    list->has_targets = 1;
    for (i = 0; i < count && i < 8; i++) {
        const strict_view_t* const view = strict_target(file, line, views[i], STRICT_RTV);
        if (view) {
            list->targets[i] = *view;
        }
    }
    if (depth) {
        const strict_view_t* const view = strict_target(file, line, *depth, STRICT_DSV);
        if (view) {
            list->depth = *view;
        }
    }
    ID3D12GraphicsCommandList_OMSetRenderTargets(object, count, views, is_range, depth);
    strict_leave();
}

/* --- Draws --- */

void strict_heaps(STRICT_AT, ID3D12GraphicsCommandList* object, UINT count,
                  ID3D12DescriptorHeap* const* heaps) {
    strict_enter();
    strict_record(file, line, object)->has_heaps = 1;
    ID3D12GraphicsCommandList_SetDescriptorHeaps(object, count, heaps);
    strict_leave();
}

void strict_set_root(STRICT_AT, ID3D12GraphicsCommandList* object, ID3D12RootSignature* root,
                     int is_compute) {
    strict_list_t* list;
    uint32_t i;
    strict_enter();
    list = strict_record(file, line, object);
    list->roots[is_compute] = NULL;
    list->table_set[is_compute] = 0;
    for (i = strict_root_count; i-- > 0;) {
        if (strict_roots[i]->object == root) {
            list->roots[is_compute] = strict_roots[i];
            break;
        }
    }
    if (!list->roots[is_compute]) {
        strict_fault(file, line, "a root signature that is not known");
    }
    if (is_compute) {
        ID3D12GraphicsCommandList_SetComputeRootSignature(object, root);
    } else {
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(object, root);
    }
    strict_leave();
}

void strict_table(STRICT_AT, ID3D12GraphicsCommandList* object, UINT number,
                  D3D12_GPU_DESCRIPTOR_HANDLE table, int is_compute) {
    strict_list_t* list;
    strict_enter();
    list = strict_record(file, line, object);
    if (!list->has_heaps) {
        strict_fault(file, line, "a table without the heaps it is in");
    }
    if (!list->roots[is_compute] || number >= list->roots[is_compute]->parameter_count) {
        strict_fault(file, line, "table %u of a root signature that has it not", (unsigned)number);
    } else {
        list->tables[is_compute][number] = table;
        list->table_set[is_compute] |= 1u << number;
    }
    if (is_compute) {
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(object, number, table);
    } else {
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(object, number, table);
    }
    strict_leave();
}

void strict_pipeline(STRICT_AT, ID3D12GraphicsCommandList* object, ID3D12PipelineState* state) {
    strict_list_t* list;
    strict_enter();
    list = strict_record(file, line, object);
    list->pipeline = strict_pipeline_of(state);
    if (!list->pipeline) {
        strict_fault(file, line, "a pipeline that is not known");
    }
    ID3D12GraphicsCommandList_SetPipelineState(object, state);
    strict_leave();
}

void strict_topology(STRICT_AT, ID3D12GraphicsCommandList* object,
                     D3D12_PRIMITIVE_TOPOLOGY topology) {
    strict_enter();
    strict_record(file, line, object)->topology = topology;
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(object, topology);
    strict_leave();
}

void strict_viewports(STRICT_AT, ID3D12GraphicsCommandList* object, UINT count,
                      const D3D12_VIEWPORT* viewports) {
    UINT i;
    strict_enter();
    strict_record(file, line, object)->has_viewports = 1;
    for (i = 0; i < count; i++) {
        const D3D12_VIEWPORT* const v = &viewports[i];
        if (!(v->Width >= 0.0f && v->Height >= 0.0f && v->TopLeftX >= -32768.0f &&
              v->TopLeftY >= -32768.0f && v->TopLeftX + v->Width <= 32767.0f &&
              v->TopLeftY + v->Height <= 32767.0f && v->MinDepth >= 0.0f && v->MinDepth <= 1.0f &&
              v->MaxDepth >= 0.0f && v->MaxDepth <= 1.0f)) {
            strict_fault(file, line, "a viewport at %f, %f of %f by %f, depth %f to %f",
                         (double)v->TopLeftX, (double)v->TopLeftY, (double)v->Width,
                         (double)v->Height, (double)v->MinDepth, (double)v->MaxDepth);
        }
    }
    ID3D12GraphicsCommandList_RSSetViewports(object, count, viewports);
    strict_leave();
}

/* The buffer an address the GPU reads from is in, with all of @bytes */
static void strict_address_use(STRICT_AT, strict_list_t* list, uint64_t address, uint64_t bytes,
                               uint32_t state) {
    uint32_t i;
    for (i = strict_resource_count; i-- > 0;) {
        strict_resource_note_t* const note = strict_resources[i];
        if (!note->is_gone && note->gpu_address != 0 && address >= note->gpu_address &&
            address < note->gpu_address + note->desc.Width) {
            if (address + bytes > note->gpu_address + note->desc.Width) {
                strict_fault(file, line, "%lu bytes read past a buffer's end",
                             (unsigned long)bytes);
            }
            strict_whole(file, line, list, note, state);
            return;
        }
    }
    strict_fault(file, line, "an address in no buffer (%#lx)", (unsigned long)address);
}

void strict_vertices(STRICT_AT, ID3D12GraphicsCommandList* object, UINT first, UINT count,
                     const D3D12_VERTEX_BUFFER_VIEW* views) {
    strict_list_t* list;
    UINT i;
    strict_enter();
    list = strict_record(file, line, object);
    for (i = 0; i < count; i++) {
        if (views[i].StrideInBytes > 2048u || (views[i].BufferLocation & 3u)) {
            strict_fault(file, line, "vertices at %#lx, %u apart",
                         (unsigned long)views[i].BufferLocation, (unsigned)views[i].StrideInBytes);
        }
        if (first + i < 32u) {
            list->vertices[first + i] = views[i];
        }
    }
    ID3D12GraphicsCommandList_IASetVertexBuffers(object, first, count, views);
    strict_leave();
}

void strict_indices(STRICT_AT, ID3D12GraphicsCommandList* object,
                    const D3D12_INDEX_BUFFER_VIEW* view) {
    strict_list_t* list;
    strict_enter();
    list = strict_record(file, line, object);
    if ((view->Format != DXGI_FORMAT_R16_UINT && view->Format != DXGI_FORMAT_R32_UINT) ||
        (view->BufferLocation & (view->Format == DXGI_FORMAT_R16_UINT ? 1u : 3u))) {
        strict_fault(file, line, "indices of format %d at %#lx", (int)view->Format,
                     (unsigned long)view->BufferLocation);
    }
    list->indices = *view;
    ID3D12GraphicsCommandList_IASetIndexBuffer(object, view);
    strict_leave();
}

/* What the tables name is there and in the state it is read or written in */
static void strict_read_tables(STRICT_AT, strict_list_t* list, int is_compute) {
    const strict_root_note_t* const root = list->roots[is_compute];
    uint32_t i;
    uint32_t k;
    uint32_t n;
    if (!root) {
        strict_fault(file, line, "a draw or dispatch without a root signature");
        return;
    }
    if (!list->pipeline || list->pipeline->is_compute != is_compute ||
        list->pipeline->root != root->object) {
        strict_fault(file, line, "a draw or dispatch without its own pipeline and root signature");
        return;
    }
    for (i = 0; i < root->parameter_count; i++) {
        uint32_t next = 0;
        for (k = 0; k < root->range_count[i]; k++) {
            const D3D12_DESCRIPTOR_RANGE* const range = &root->ranges[root->first_range[i] + k];
            const uint64_t gpu = list->tables[is_compute][i].ptr;
            const uint32_t from =
                range->OffsetInDescriptorsFromTableStart == D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND
                    ? next
                    : range->OffsetInDescriptorsFromTableStart;
            const strict_heap_note_t* heap = NULL;
            uint32_t h;
            next = from + range->NumDescriptors;
            if (!(list->table_set[is_compute] >> i & 1u)) {
                strict_fault(file, line, "table %u was not set", (unsigned)i);
                break;
            }
            for (h = 0; h < strict_heap_count; h++) {
                const strict_heap_note_t* const tried = &strict_heaps_noted[h];
                if (tried->gpu != 0 && gpu >= tried->gpu &&
                    gpu < tried->gpu + tried->stride * tried->desc.NumDescriptors) {
                    heap = tried;
                }
            }
            if (!heap) {
                strict_fault(file, line, "table %u is in no heap", (unsigned)i);
                break;
            }
            for (n = 0; n < range->NumDescriptors; n++) {
                const size_t at =
                    heap->cpu + (size_t)(gpu - heap->gpu) + (size_t)(from + n) * heap->stride;
                strict_view_t* const view = strict_view_slot(at);
                const strict_view_kind_t wanted =
                    range->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV       ? STRICT_SRV
                    : range->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_UAV     ? STRICT_UAV
                    : range->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER ? STRICT_SAMPLER
                                                                              : STRICT_NO_VIEW;
                if (view->kind != wanted) {
                    strict_fault(file, line, "table %u, descriptor %u: kind %d, wanted %d",
                                 (unsigned)i, (unsigned)(from + n), (int)view->kind, (int)wanted);
                    continue;
                }
                view->last_execute = strict_executes + 1u;
                if (view->resource && view->resource->is_gone) {
                    strict_fault(file, line, "table %u names what was let go of", (unsigned)i);
                    continue;
                }
                if (view->resource && view->kind == STRICT_SRV) {
                    strict_of_view(file, line, list, view,
                                   is_compute ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                                              : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                } else if (view->resource && view->kind == STRICT_UAV) {
                    strict_of_view(file, line, list, view, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
            }
        }
    }
}

static int strict_topology_goes(D3D12_PRIMITIVE_TOPOLOGY topology,
                                D3D12_PRIMITIVE_TOPOLOGY_TYPE type) {
    switch (type) {
    case D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT:
        return topology == D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
    case D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE:
        return topology == D3D_PRIMITIVE_TOPOLOGY_LINELIST ||
               topology == D3D_PRIMITIVE_TOPOLOGY_LINESTRIP || topology == 10 || topology == 11;
    case D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE:
        return topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
               topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP || topology == 12 || topology == 13;
    default:
        return topology >= 33;
    }
}

static strict_list_t* strict_before_draw(STRICT_AT, ID3D12GraphicsCommandList* object,
                                         int is_indexed) {
    strict_list_t* const list = strict_record(file, line, object);
    const strict_pipeline_note_t* pipeline;
    uint32_t i;
    for (i = 0; i < 32; i++) {
        if (list->vertices[i].SizeInBytes != 0) {
            strict_address_use(file, line, list, list->vertices[i].BufferLocation,
                               list->vertices[i].SizeInBytes,
                               D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        }
    }
    if (is_indexed) {
        strict_address_use(file, line, list, list->indices.BufferLocation,
                           list->indices.SizeInBytes, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    }
    strict_read_tables(file, line, list, 0);
    pipeline = list->pipeline;
    if (!pipeline) {
        return list;
    }
    if (!list->has_viewports || !strict_topology_goes(list->topology, pipeline->topology)) {
        strict_fault(file, line, "a draw without viewports, or of topology %d as type %d",
                     (int)list->topology, (int)pipeline->topology);
    }
    if (list->target_count < pipeline->target_count) {
        strict_fault(file, line, "%u targets for a pipeline of %u", (unsigned)list->target_count,
                     (unsigned)pipeline->target_count);
    }
    for (i = 0; i < list->target_count && i < 8; i++) {
        const strict_view_t* const view = &list->targets[i];
        if (!view->resource) {
            continue;
        }
        if (view->resource->is_gone) {
            strict_fault(file, line, "target %u was let go of", (unsigned)i);
            continue;
        }
        if (i < pipeline->target_count && pipeline->targets[i] != view->format) {
            strict_fault(file, line, "target %u of format %d, the pipeline's is %d", (unsigned)i,
                         (int)view->format, (int)pipeline->targets[i]);
        }
        if (view->resource->desc.SampleDesc.Count != pipeline->samples) {
            strict_fault(file, line, "a target of %u samples, the pipeline's are %u",
                         (unsigned)view->resource->desc.SampleDesc.Count,
                         (unsigned)pipeline->samples);
        }
        strict_of_view(file, line, list, view, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    if (list->depth.resource) {
        if (list->depth.resource->is_gone) {
            strict_fault(file, line, "the depth target was let go of");
        } else {
            if (pipeline->depth != list->depth.format) {
                strict_fault(file, line, "a depth target of format %d, the pipeline's is %d",
                             (int)list->depth.format, (int)pipeline->depth);
            }
            strict_of_view(file, line, list, &list->depth,
                           list->depth.is_read_only ? D3D12_RESOURCE_STATE_DEPTH_READ
                                                    : D3D12_RESOURCE_STATE_DEPTH_WRITE);
        }
    } else if (pipeline->depth != DXGI_FORMAT_UNKNOWN) {
        strict_fault(file, line, "a pipeline of a depth target, and none is bound");
    }
    return list;
}

void strict_draw(STRICT_AT, ID3D12GraphicsCommandList* object, UINT vertices, UINT instances,
                 UINT first, UINT first_instance) {
    strict_enter();
    strict_before_draw(file, line, object, 0);
    ID3D12GraphicsCommandList_DrawInstanced(object, vertices, instances, first, first_instance);
    strict_leave();
}

void strict_draw_indexed(STRICT_AT, ID3D12GraphicsCommandList* object, UINT indices, UINT instances,
                         UINT first, INT base, UINT first_instance) {
    strict_enter();
    strict_before_draw(file, line, object, 1);
    ID3D12GraphicsCommandList_DrawIndexedInstanced(object, indices, instances, first, base,
                                                   first_instance);
    strict_leave();
}

void strict_dispatch(STRICT_AT, ID3D12GraphicsCommandList* object, UINT x, UINT y, UINT z) {
    strict_enter();
    strict_read_tables(file, line, strict_record(file, line, object), 1);
    if (x > 65535u || y > 65535u || z > 65535u) {
        strict_fault(file, line, "a dispatch of %ux%ux%u groups", (unsigned)x, (unsigned)y,
                     (unsigned)z);
    }
    ID3D12GraphicsCommandList_Dispatch(object, x, y, z);
    strict_leave();
}

void strict_indirect(STRICT_AT, ID3D12GraphicsCommandList* object,
                     ID3D12CommandSignature* signature, UINT count, ID3D12Resource* arguments,
                     UINT64 at, ID3D12Resource* counter, UINT64 counter_at) {
    strict_list_t* list;
    strict_enter();
    list = strict_record(file, line, object);
    if (list->pipeline && list->pipeline->is_compute) {
        strict_read_tables(file, line, list, 1);
    } else {
        strict_before_draw(file, line, object, 0);
    }
    strict_whole(file, line, list, strict_use(file, line, arguments, "arguments"),
                 D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    if ((at & 3u) || (counter && (counter_at & 3u))) {
        strict_fault(file, line, "arguments at %lu", (unsigned long)at);
    }
    if (counter) {
        strict_whole(file, line, list, strict_use(file, line, counter, "a count"),
                     D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    }
    ID3D12GraphicsCommandList_ExecuteIndirect(object, signature, count, arguments, at, counter,
                                              counter_at);
    strict_leave();
}
