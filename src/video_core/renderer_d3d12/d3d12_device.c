/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_device.h"

#ifdef _WIN32
#include <d3d12sdklayers.h>

/* ID3D12Debug and ID3D12InfoQueue, by their numbers: no library is linked for them */
static const GUID d3d12_device_iid_debug = {
    0x344488b7, 0x6846, 0x474b, {0xb9, 0x89, 0xf0, 0x27, 0x44, 0x82, 0x45, 0xe0}};
static const GUID d3d12_device_iid_info_queue = {
    0x0742a90b, 0xc387, 0x483f, {0xb9, 0x46, 0x30, 0xa7, 0xe4, 0xe6, 0x14, 0x58}};
#endif

/* d3d12_device_record_loss: set before the renderer is made, on the thread that makes it */
static int d3d12_device_records;

/* @text and @code in hexadecimal, as much as fits */
static void d3d12_device_why(char* why, size_t why_size, const char* text, long code) {
    static const char digits[] = "0123456789abcdef";
    const size_t length = strlen(text);
    size_t at = 0;
    int shift;
    if (!why || why_size == 0) {
        return;
    }
    while (at < length && at + 1 < why_size) {
        why[at] = text[at];
        at++;
    }
    if (at + 14 <= why_size) {
        why[at++] = ' ';
        why[at++] = '(';
        why[at++] = '0';
        why[at++] = 'x';
        for (shift = 28; shift >= 0; shift -= 4) {
            why[at++] = digits[((unsigned long)code >> shift) & 15u];
        }
        why[at++] = ')';
    }
    why[at] = 0;
}

/* What the device says it can do, each asked on its own: one it does not know of is one it
 * cannot do */
static void d3d12_device_read_caps(d3d12_device_t* device) {
    D3D12_FEATURE_DATA_SHADER_MODEL model;
    D3D12_FEATURE_DATA_D3D12_OPTIONS options;
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1;
#ifdef __ID3D12Device2_INTERFACE_DEFINED__
    D3D12_FEATURE_DATA_D3D12_OPTIONS2 options2;
#endif
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 options3;
    uint32_t format;
    memset(&device->caps, 0, sizeof(device->caps));

    /* The highest shader model the device takes, asked from 6.2 down: a device says no to
     * a model it has not heard of, not what it does have */
    model.HighestShaderModel = (D3D_SHADER_MODEL)0x62;
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device, D3D12_FEATURE_SHADER_MODEL,
                                                   &model, sizeof(model)))) {
        device->caps.shader_model = (uint32_t)model.HighestShaderModel;
    }
    memset(&options, 0, sizeof(options));
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device, D3D12_FEATURE_D3D12_OPTIONS,
                                                   &options, sizeof(options)))) {
        device->caps.doubles = options.DoublePrecisionFloatShaderOps != 0;
        device->caps.typed_uav_load_formats = options.TypedUAVLoadAdditionalFormats != 0;
        device->caps.stencil_from_shader = options.PSSpecifiedStencilRefSupported != 0;
        device->caps.layer_from_any_stage =
            options.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation != 0;
    }
    memset(&options1, 0, sizeof(options1));
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device, D3D12_FEATURE_D3D12_OPTIONS1,
                                                   &options1, sizeof(options1)))) {
        device->caps.wave_ops = options1.WaveOps != 0;
        device->caps.wave_lanes_min = options1.WaveLaneCountMin;
        device->caps.wave_lanes_max = options1.WaveLaneCountMax;
        device->caps.int64_ops = options1.Int64ShaderOps != 0;
    }
#ifdef __ID3D12Device2_INTERFACE_DEFINED__
    memset(&options2, 0, sizeof(options2));
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device, D3D12_FEATURE_D3D12_OPTIONS2,
                                                   &options2, sizeof(options2)))) {
        device->caps.depth_bounds = options2.DepthBoundsTestSupported != 0;
    }
#endif
    memset(&options3, 0, sizeof(options3));
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device, D3D12_FEATURE_D3D12_OPTIONS3,
                                                   &options3, sizeof(options3)))) {
        device->caps.barycentrics = options3.BarycentricsSupported != 0;
    }
    {
        /* D3D12_FEATURE_D3D12_OPTIONS13, by its number and its six answers: not all headers the
         * renderer is built with have it */
        BOOL options13[6];
        memset(options13, 0, sizeof(options13));
        if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device, (D3D12_FEATURE)42, options13,
                                                       sizeof(options13)))) {
            device->caps.copies_between_dimensions = options13[4] != 0;
        }
    }
    for (format = 1; format < D3D12_DEVICE_FORMATS; format++) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support;
        memset(&support, 0, sizeof(support));
        support.Format = (DXGI_FORMAT)format;
        if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device, D3D12_FEATURE_FORMAT_SUPPORT,
                                                       &support, sizeof(support))) &&
            (support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW)) {
            device->caps.written_formats[format / 32u] |= 1u << (format % 32u);
        }
    }
}

#ifdef _WIN32
typedef HRESULT(WINAPI* d3d12_create_device_fn)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
typedef HRESULT(WINAPI* d3d12_create_factory_fn)(REFIID, void**);

/* What the system leaves the program of the adapter's memory, and how much of it the program
 * has in use (@used may be NULL) */
static uint64_t d3d12_device_budget(IDXGIAdapter1* adapter, uint64_t* used) {
    DXGI_QUERY_VIDEO_MEMORY_INFO info;
    IDXGIAdapter3* adapter3 = NULL;
    uint64_t budget = 0;
    memset(&info, 0, sizeof(info));
    if (SUCCEEDED(IDXGIAdapter1_QueryInterface(adapter, &IID_IDXGIAdapter3, (void**)&adapter3))) {
        if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(adapter3, 0,
                                                         DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
            budget = info.Budget;
            if (used) {
                *used = info.CurrentUsage;
            }
        }
        IDXGIAdapter3_Release(adapter3);
    }
    return budget;
}

/* What a pipeline the driver made is good for: this adapter's model with this driver */
static void d3d12_device_identity(IDXGIAdapter1* adapter, const DXGI_ADAPTER_DESC1* desc,
                                  uint8_t* identity) {
    uint32_t words[2];
    LARGE_INTEGER driver;
    driver.QuadPart = 0;
    words[0] = desc->VendorId;
    words[1] = desc->DeviceId ^ (desc->Revision << 16);
    /* The one interface it answers for is the version of the driver itself */
    if (FAILED(IDXGIAdapter1_CheckInterfaceSupport(adapter, &IID_IDXGIDevice, &driver))) {
        driver.QuadPart = 0;
    }
    memcpy(identity, words, 8);
    memcpy(identity + 8, &driver.QuadPart, 8);
}

typedef HRESULT(WINAPI* d3d12_debug_interface_fn)(REFIID iid, void** out);

/* Asked for before the device is made: it is the device's from its start */
static int d3d12_device_begin_record(HMODULE d3d12_module) {
    const d3d12_debug_interface_fn interface_of =
        (d3d12_debug_interface_fn)(void*)GetProcAddress(d3d12_module, "D3D12GetDebugInterface");
    ID3D12DeviceRemovedExtendedDataSettings* settings = NULL;
    ID3D12Debug* checks = NULL;
    if (!interface_of ||
        FAILED(interface_of(&IID_ID3D12DeviceRemovedExtendedDataSettings, (void**)&settings)) ||
        !settings) {
        return 0;
    }
    ID3D12DeviceRemovedExtendedDataSettings_SetAutoBreadcrumbsEnablement(
        settings, D3D12_DRED_ENABLEMENT_FORCED_ON);
    ID3D12DeviceRemovedExtendedDataSettings_SetPageFaultEnablement(settings,
                                                                   D3D12_DRED_ENABLEMENT_FORCED_ON);
    ID3D12DeviceRemovedExtendedDataSettings_Release(settings);
    /* And the system's checks of every command, where they are installed: a command the device
     * should not have been given is said in words (d3d12_device_said) */
    if (SUCCEEDED(interface_of(&d3d12_device_iid_debug, (void**)&checks)) && checks) {
        ID3D12Debug_EnableDebugLayer(checks);
        ID3D12Debug_Release(checks);
    }
    return 1;
}

/* What the checks say is kept by the device: errors and corruption, and not without end */
static void d3d12_device_begin_said(d3d12_device_t* device) {
    ID3D12InfoQueue* queue = NULL;
    D3D12_INFO_QUEUE_FILTER filter;
    D3D12_MESSAGE_SEVERITY kept[2];
    if (FAILED(ID3D12Device_QueryInterface(device->device, &d3d12_device_iid_info_queue,
                                           (void**)&queue)) ||
        !queue) {
        return;
    }
    kept[0] = D3D12_MESSAGE_SEVERITY_CORRUPTION;
    kept[1] = D3D12_MESSAGE_SEVERITY_ERROR;
    memset(&filter, 0, sizeof(filter));
    filter.AllowList.NumSeverities = 2;
    filter.AllowList.pSeverityList = kept;
    ID3D12InfoQueue_PushStorageFilter(queue, &filter);
    ID3D12InfoQueue_SetMessageCountLimit(queue, 256);
    device->said_queue = queue;
}

/* The device on the adapter asked for. The two libraries are loaded here, not linked: the
 * core loads on a system without them, and says so when this renderer is asked for. */
static int d3d12_device_open(d3d12_device_t* device, const uint8_t* adapter_luid, char* why,
                             size_t why_size) {
    d3d12_create_device_fn create_device;
    d3d12_create_factory_fn create_factory;
    IDXGIFactory1* factory = NULL;
    IDXGIAdapter1* adapter = NULL;
    HRESULT hr;
    UINT i;
    device->d3d12_module = LoadLibraryA("d3d12.dll");
    device->dxgi_module = LoadLibraryA("dxgi.dll");
    if (!device->d3d12_module || !device->dxgi_module) {
        d3d12_device_why(why, why_size, "Direct3D 12 is not on this system", (long)GetLastError());
        return 0;
    }
    create_device =
        (d3d12_create_device_fn)(void*)GetProcAddress(device->d3d12_module, "D3D12CreateDevice");
    create_factory =
        (d3d12_create_factory_fn)(void*)GetProcAddress(device->dxgi_module, "CreateDXGIFactory1");
    if (!create_device || !create_factory) {
        d3d12_device_why(why, why_size, "Direct3D 12 is not on this system", 0);
        return 0;
    }
    hr = create_factory(&IID_IDXGIFactory1, (void**)&factory);
    if (FAILED(hr)) {
        d3d12_device_why(why, why_size, "no list of adapters", (long)hr);
        return 0;
    }
    device->records_loss = d3d12_device_records && d3d12_device_begin_record(device->d3d12_module);
    hr = E_FAIL;
    for (i = 0; IDXGIFactory1_EnumAdapters1(factory, i, &adapter) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 desc;
        memset(&desc, 0, sizeof(desc));
        IDXGIAdapter1_GetDesc1(adapter, &desc);
        /* The one asked for; or, none asked for, the first that is hardware and will do */
        if (adapter_luid ? memcmp(&desc.AdapterLuid, adapter_luid, 8) == 0
                         : !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            /* The least level Direct3D 12 has. What the renderer needs past it is shader
             * model 6.2, asked of the device below; nothing of level 12's own. */
            hr = create_device((IUnknown*)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device,
                               (void**)&device->device);
            if (SUCCEEDED(hr)) {
                memcpy(device->adapter_luid, &desc.AdapterLuid, 8);
                d3d12_device_identity(adapter, &desc, device->adapter_identity);
                device->memory_budget = d3d12_device_budget(adapter, NULL);
                if (device->records_loss) {
                    d3d12_device_begin_said(device);
                }
            }
            if (SUCCEEDED(hr) || adapter_luid) {
                IDXGIAdapter1_Release(adapter);
                break;
            }
        }
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory1_Release(factory);
    if (FAILED(hr) || !device->device) {
        d3d12_device_why(why, why_size,
                         adapter_luid ? "the frontend's adapter gives no Direct3D 12 device"
                                      : "no adapter gives a Direct3D 12 device",
                         (long)hr);
        return 0;
    }
    return 1;
}
#else
/* Through vkd3d there is one device, whatever Vulkan's first is */
static int d3d12_device_open(d3d12_device_t* device, const uint8_t* adapter_luid, char* why,
                             size_t why_size) {
    const HRESULT hr =
        D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void**)&device->device);
    (void)adapter_luid;
    if (FAILED(hr) || !device->device) {
        d3d12_device_why(why, why_size, "no Direct3D 12 device", (long)hr);
        return 0;
    }
    return 1;
}
#endif

int d3d12_device_create_bare(d3d12_device_t* device, const uint8_t* adapter_luid, char* why,
                             size_t why_size) {
    memset(device, 0, sizeof(*device));
    if (!d3d12_device_open(device, adapter_luid, why, why_size)) {
        d3d12_device_destroy(device);
        return 0;
    }
    return 1;
}

int d3d12_device_create(d3d12_device_t* device, const uint8_t* adapter_luid, char* why,
                        size_t why_size) {
    D3D12_COMMAND_QUEUE_DESC queue_desc;
    HRESULT hr;
    memset(device, 0, sizeof(*device));
    if (!d3d12_device_open(device, adapter_luid, why, why_size)) {
        d3d12_device_destroy(device);
        return 0;
    }
    d3d12_device_read_caps(device);
#ifdef _WIN32
    /* The translated shaders are shader model 6.2 (vkd3d, which the tests run on, takes no
     * shaders of this kind at all, and is asked for none) */
    if (device->caps.shader_model < 0x62) {
        d3d12_device_why(why, why_size, "the adapter's driver has no shader model 6.2",
                         (long)device->caps.shader_model);
        d3d12_device_destroy(device);
        return 0;
    }
#endif
    memset(&queue_desc, 0, sizeof(queue_desc));
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = ID3D12Device_CreateCommandQueue(device->device, &queue_desc, &IID_ID3D12CommandQueue,
                                         (void**)&device->queue);
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateFence(device->device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                      (void**)&device->fence);
    }
    if (SUCCEEDED(hr)) {
        device->fence_event = d3d12_event_create();
        if (!device->fence_event) {
            hr = E_FAIL;
        }
    }
    if (FAILED(hr)) {
        d3d12_device_why(why, why_size, "the device gives no queue or fence", (long)hr);
        d3d12_device_destroy(device);
        return 0;
    }
    return 1;
}

uint64_t d3d12_device_memory(const d3d12_device_t* device) {
    return device->memory_budget;
}

int d3d12_device_share(d3d12_device_t* device, const d3d12_device_t* from) {
    *device = *from;
    device->fence = NULL;
    device->fence_event = NULL;
    device->fence_submitted = 0;
    ID3D12Device_AddRef(device->device);
    ID3D12CommandQueue_AddRef(device->queue);
#ifdef _WIN32
    /* The libraries are looked in through both views and are the first's to let go of */
    device->modules_borrowed = 1;
    if (device->said_queue) {
        ID3D12InfoQueue_AddRef((ID3D12InfoQueue*)device->said_queue);
    }
#endif
    if (SUCCEEDED(ID3D12Device_CreateFence(device->device, 0, D3D12_FENCE_FLAG_NONE,
                                           &IID_ID3D12Fence, (void**)&device->fence))) {
        device->fence_event = d3d12_event_create();
    }
    if (!device->fence || !device->fence_event) {
        d3d12_device_destroy(device);
        return 0;
    }
    return 1;
}

int d3d12_device_watch(d3d12_device_t* watch, const d3d12_device_t* from) {
    memset(watch, 0, sizeof(*watch));
    watch->fence_event = d3d12_event_create();
    if (!watch->fence_event) {
        return 0;
    }
    watch->fence = from->fence;
    ID3D12Fence_AddRef(watch->fence);
    return 1;
}

void d3d12_device_destroy(d3d12_device_t* device) {
    if (device->queue && device->fence && device->fence_event) {
        d3d12_device_wait(device, d3d12_device_mark(device));
    }
    if (device->fence_event) {
        d3d12_event_destroy(device->fence_event);
    }
    if (device->fence) {
        ID3D12Fence_Release(device->fence);
    }
    if (device->queue) {
        ID3D12CommandQueue_Release(device->queue);
    }
#ifdef _WIN32
    if (device->said_queue) {
        ID3D12InfoQueue_Release((ID3D12InfoQueue*)device->said_queue);
    }
#endif
    if (device->device) {
        ID3D12Device_Release(device->device);
    }
#ifdef _WIN32
    if (device->dxgi_module && !device->modules_borrowed) {
        FreeLibrary(device->dxgi_module);
    }
    if (device->d3d12_module && !device->modules_borrowed) {
        FreeLibrary(device->d3d12_module);
    }
#endif
    memset(device, 0, sizeof(*device));
}

uint64_t d3d12_device_mark(d3d12_device_t* device) {
    ++device->fence_submitted;
    ID3D12CommandQueue_Signal(device->queue, device->fence, device->fence_submitted);
    return device->fence_submitted;
}

uint64_t d3d12_device_completed(d3d12_device_t* device) {
    const uint64_t completed = ID3D12Fence_GetCompletedValue(device->fence);
    /* A lost device's fences are at the highest there is */
    if (completed == ~(uint64_t)0) {
        device->is_lost = 1;
    } else {
        device->fence_seen = completed;
    }
    return completed;
}

HRESULT d3d12_device_lost_reason(const d3d12_device_t* device) {
    return ID3D12Device_GetDeviceRemovedReason(device->device);
}

void d3d12_device_record_loss(int records) {
    d3d12_device_records = records;
}

/* Where in a note its number is, in eight digits */
#define D3D12_DEVICE_NOTE_NUMBER 2u

void d3d12_device_note(const d3d12_device_t* device, ID3D12GraphicsCommandList* list,
                       int is_compute, uint32_t number, uint64_t first, uint64_t second) {
    static const char digits[] = "0123456789abcdef";
    /* "d " or "c ", the number in eight digits, a space, sixteen digits, a space, sixteen
     * digits and the end: in the wide characters the record keeps (metadata 0) */
    WCHAR text[2 + 8 + 1 + 16 + 1 + 16 + 1];
    unsigned i;
    if (!device->records_loss) {
        return;
    }
    text[0] = is_compute ? L'c' : L'd';
    text[1] = L' ';
    for (i = 0; i < 8; i++) {
        text[D3D12_DEVICE_NOTE_NUMBER + i] = (WCHAR)digits[number >> (28u - i * 4u) & 15u];
    }
    text[10] = L' ';
    for (i = 0; i < 16; i++) {
        text[11 + i] = (WCHAR)digits[first >> (60u - i * 4u) & 15u];
        text[28 + i] = (WCHAR)digits[second >> (60u - i * 4u) & 15u];
    }
    text[27] = L' ';
    text[44] = 0;
    ID3D12GraphicsCommandList_SetMarker(list, 0, text, (UINT)sizeof(text));
}

/* The names of the commands a list is likeliest to have stopped at; the rest by their numbers
 * (D3D12_AUTO_BREADCRUMB_OP) */
static const char* d3d12_device_command(unsigned command) {
    static const char* const names[16] = {"marker",       "event begun",
                                          "event ended",  "draw",
                                          "indexed draw", "indirect",
                                          "dispatch",     "buffer copy",
                                          "texture copy", "resource copy",
                                          "tiles copy",   "resolve",
                                          "target clear", "clear of an image written",
                                          "depth clear",  "barrier"};
    return command < 16u ? names[command] : "command";
}

int d3d12_device_lost_where(const d3d12_device_t* device, char* text, size_t size,
                            uint32_t* numbers, uint32_t* number_count) {
#ifdef _WIN32
    ID3D12DeviceRemovedExtendedData1* record = NULL;
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 lists;
    D3D12_DRED_PAGE_FAULT_OUTPUT fault;
    const D3D12_AUTO_BREADCRUMB_NODE1* node;
    size_t at = 0;
    unsigned told = 0;
    if (number_count) {
        *number_count = 0;
    }
    if (size < 64u) {
        return 0;
    }
    text[0] = 0;
    if (!device->records_loss || !device->device ||
        FAILED(ID3D12Device_QueryInterface(device->device, &IID_ID3D12DeviceRemovedExtendedData1,
                                           (void**)&record)) ||
        !record) {
        return 0;
    }
    memset(&lists, 0, sizeof(lists));
    if (SUCCEEDED(ID3D12DeviceRemovedExtendedData1_GetAutoBreadcrumbsOutput1(record, &lists))) {
        for (node = lists.pHeadAutoBreadcrumbNode; node && told < 3u && at + 200u < size;
             node = node->pNext) {
            const UINT done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
            const WCHAR* noted = NULL;
            UINT i;
            /* Begun and not ended: the command after the last one done is where it was */
            if (done == 0 || done >= node->BreadcrumbCount || !node->pCommandHistory) {
                continue;
            }
            for (i = 0; i < node->BreadcrumbContextsCount && node->pBreadcrumbContexts; i++) {
                if (node->pBreadcrumbContexts[i].BreadcrumbIndex <= done) {
                    noted = node->pBreadcrumbContexts[i].pContextString;
                }
            }
            at += (size_t)sprintf(text + at, "%sa list at command %lu of %lu, a %s (%u)",
                                  told ? "; " : "", (unsigned long)done + 1ul,
                                  (unsigned long)node->BreadcrumbCount,
                                  d3d12_device_command((unsigned)node->pCommandHistory[done]),
                                  (unsigned)node->pCommandHistory[done]);
            if (noted) {
                at += (size_t)sprintf(text + at, ", after \"");
                for (i = 0; noted[i] != 0 && i < 48u; i++) {
                    text[at++] = (char)noted[i];
                }
                text[at++] = '"';
                text[at] = 0;
                if (numbers && number_count && *number_count < 3u && i >= 10u) {
                    /* (the number d3d12_device_note put in it) */
                    uint32_t number = 0;
                    unsigned digit;
                    for (digit = 0; digit < 8u; digit++) {
                        const WCHAR c = noted[D3D12_DEVICE_NOTE_NUMBER + digit];
                        number =
                            number << 4 | (uint32_t)(c >= L'a' ? c - L'a' + 10 : c - L'0') % 16u;
                    }
                    numbers[(*number_count)++] = number;
                }
            }
            told++;
        }
    }
    memset(&fault, 0, sizeof(fault));
    if (at + 64u < size &&
        SUCCEEDED(ID3D12DeviceRemovedExtendedData1_GetPageFaultAllocationOutput(record, &fault)) &&
        fault.PageFaultVA != 0) {
        at += (size_t)sprintf(text + at, "%sthe GPU's address 0x%lx%08lx could not be reached",
                              at ? "; " : "", (unsigned long)(fault.PageFaultVA >> 32),
                              (unsigned long)(fault.PageFaultVA & 0xffffffffu));
    }
    ID3D12DeviceRemovedExtendedData1_Release(record);
    if (at == 0) {
        sprintf(text, "no list was begun and not ended, and no address was out of reach");
    }
    return 1;
#else
    (void)device;
    (void)text;
    (void)size;
    (void)numbers;
    if (number_count) {
        *number_count = 0;
    }
    return 0;
#endif
}

int d3d12_device_memory_in_use(const d3d12_device_t* device, uint64_t* used, uint64_t* budget) {
    *used = 0;
    *budget = 0;
#ifdef _WIN32
    {
        /* The adapter is asked anew, by its number: it answers for a device that is lost too */
        const d3d12_create_factory_fn create_factory =
            device->dxgi_module ? (d3d12_create_factory_fn)(void*)GetProcAddress(
                                      device->dxgi_module, "CreateDXGIFactory1")
                                : NULL;
        IDXGIFactory1* factory = NULL;
        IDXGIAdapter1* adapter = NULL;
        UINT i;
        if (!create_factory || FAILED(create_factory(&IID_IDXGIFactory1, (void**)&factory)) ||
            !factory) {
            return 0;
        }
        for (i = 0; *budget == 0 && IDXGIFactory1_EnumAdapters1(factory, i, &adapter) == S_OK;
             i++) {
            DXGI_ADAPTER_DESC1 desc;
            memset(&desc, 0, sizeof(desc));
            IDXGIAdapter1_GetDesc1(adapter, &desc);
            if (memcmp(&desc.AdapterLuid, device->adapter_luid, 8) == 0) {
                *budget = d3d12_device_budget(adapter, used);
            }
            IDXGIAdapter1_Release(adapter);
        }
        IDXGIFactory1_Release(factory);
    }
#else
    (void)device;
#endif
    return *budget != 0;
}

int d3d12_device_writes(const d3d12_device_t* device, uint32_t format) {
    return format < D3D12_DEVICE_FORMATS &&
           (device->caps.written_formats[format / 32u] >> (format % 32u) & 1u) != 0;
}

int d3d12_device_reached(const d3d12_device_t* device, uint64_t mark) {
    return ID3D12Fence_GetCompletedValue(device->fence) >= mark;
}

void d3d12_device_wait(d3d12_device_t* device, uint64_t mark) {
    if (d3d12_device_reached(device, mark)) {
        return;
    }
    /* The event is set when the fence gets there: one wait, on that */
    if (SUCCEEDED(ID3D12Fence_SetEventOnCompletion(device->fence, mark, device->fence_event))) {
        d3d12_event_wait(device->fence_event);
    }
}

int d3d12_device_said(d3d12_device_t* device, char* text, size_t size) {
#ifdef _WIN32
    ID3D12InfoQueue* const queue = (ID3D12InfoQueue*)device->said_queue;
    /* A message and its words: those longer than this are told by their number alone */
    union {
        D3D12_MESSAGE message;
        char bytes[2048];
    } kept;
    UINT64 stored;
    UINT64 at;
    if (!queue || size < 96u) {
        return 0;
    }
    stored = ID3D12InfoQueue_GetNumStoredMessages(queue);
    for (at = 0; at < stored && device->said_count < 24u; at++) {
        SIZE_T length = 0;
        uint32_t i;
        if (FAILED(ID3D12InfoQueue_GetMessage(queue, at, NULL, &length)) || length == 0 ||
            length > sizeof(kept)) {
            continue;
        }
        if (FAILED(ID3D12InfoQueue_GetMessage(queue, at, &kept.message, &length))) {
            continue;
        }
        for (i = 0; i < device->said_count && device->said_ids[i] != (uint32_t)kept.message.ID;
             i++) {
        }
        if (i < device->said_count) {
            continue;
        }
        device->said_ids[device->said_count++] = (uint32_t)kept.message.ID;
        at = (UINT64)sprintf(text, "The system's check %u says: ", (unsigned)kept.message.ID);
        for (i = 0; kept.message.pDescription && i < kept.message.DescriptionByteLength &&
                    kept.message.pDescription[i] != 0 && at + 1u < size;
             i++) {
            text[at++] = kept.message.pDescription[i];
        }
        text[at] = 0;
        /* (the rest of what is stored is looked at by the next call) */
        return 1;
    }
    /* All of it was told or is of a kind told before: room for what comes */
    if (stored != 0) {
        ID3D12InfoQueue_ClearStoredMessages(queue);
    }
    return 0;
#else
    (void)device;
    (void)text;
    (void)size;
    return 0;
#endif
}
