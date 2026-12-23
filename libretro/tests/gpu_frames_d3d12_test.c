/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's side of a picture handed to a Direct3D 12 frontend (libretro/gpu_frames_d3d12.c),
 * against a frontend made here: which version of the interface is asked for and used, that
 * with version 2 nothing is handed over before the frontend's last use of that turn is waited
 * for, how many images count as still being read, and what happens without images or without
 * a context. A Windows program (tools/d3d12_wine_rig.sh); no Direct3D 12 device is made: the
 * one here only answers for its adapter and opens numbers. */

#include <stdio.h>
#include <string.h>

#include "../gpu_frames_d3d12.c"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("gpu_frames_d3d12_test: %s\n", what);
        failures++;
    }
}

/* What the frontend was called for, in order: W waited, F fenced, T version 1's texture,
 * V a frame, N none */
static char fake_calls[256];
static unsigned fake_call_count;
static void fake_call(char what) {
    if (fake_call_count + 1 < sizeof(fake_calls)) {
        fake_calls[fake_call_count++] = what;
        fake_calls[fake_call_count] = 0;
    }
}
static void fake_calls_clear(void) {
    fake_call_count = 0;
    fake_calls[0] = 0;
}

static struct retro_hw_render_interface_d3d12 fake_interface;
static struct retro_hw_render_callback fake_hw;
static const struct retro_hw_render_context_negotiation_interface* fake_negotiated;
static unsigned fake_knows_negotiation;
static int fake_gives_context;
static unsigned fake_mask;
static unsigned fake_index;
static ID3D12Resource* fake_texture;
static int fake_fence_given;
static int fake_context_changes;

/* An image the device opened: only counted */
typedef struct fake_image {
    ID3D12ResourceVtbl* lpVtbl;
    int references;
} fake_image_t;
static ID3D12ResourceVtbl fake_image_calls;
static fake_image_t fake_images[GPU_FRAMES_D3D12_IMAGES];
static ULONG STDMETHODCALLTYPE fake_image_release(ID3D12Resource* image) {
    return (ULONG)--((fake_image_t*)(void*)image)->references;
}

static ID3D12DeviceVtbl fake_device_calls;
static ID3D12Device fake_device;
static LUID* STDMETHODCALLTYPE fake_adapter(ID3D12Device* device, LUID* out) {
    (void)device;
    memcpy(out, "adapter7", 8);
    return out;
}
static HRESULT STDMETHODCALLTYPE fake_open(ID3D12Device* device, HANDLE handle, REFIID iid,
                                           void** out) {
    const size_t number = (size_t)handle;
    (void)device;
    (void)iid;
    if (number == 0 || number > GPU_FRAMES_D3D12_IMAGES) {
        return E_FAIL;
    }
    fake_images[number - 1].references++;
    *out = &fake_images[number - 1];
    return S_OK;
}

static unsigned fake_get_index(void* handle) {
    (void)handle;
    return fake_index;
}
static unsigned fake_get_mask(void* handle) {
    (void)handle;
    return fake_mask;
}
static void fake_wait(void* handle) {
    (void)handle;
    fake_call('W');
}
static void fake_fenced(void* handle, ID3D12Resource* texture, DXGI_FORMAT format,
                        ID3D12Fence* fence, UINT64 value) {
    (void)handle;
    (void)format;
    (void)value;
    fake_texture = texture;
    fake_fence_given |= fence != NULL;
    fake_call('F');
}
static void fake_set_texture(void* handle, ID3D12Resource* texture, DXGI_FORMAT format) {
    (void)handle;
    (void)format;
    fake_texture = texture;
    fake_call('T');
}
static void RETRO_CALLCONV fake_video(const void* data, unsigned width, unsigned height,
                                      size_t pitch) {
    (void)width;
    (void)height;
    (void)pitch;
    fake_call(data == RETRO_HW_FRAME_BUFFER_VALID ? 'V' : data ? '?' : 'N');
}

static bool RETRO_CALLCONV fake_environment(unsigned command, void* data) {
    switch (command) {
    case RETRO_ENVIRONMENT_SET_HW_RENDER:
        fake_hw = *(const struct retro_hw_render_callback*)data;
        return fake_gives_context != 0;
    case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT: {
        struct retro_hw_render_context_negotiation_interface* const asked =
            (struct retro_hw_render_context_negotiation_interface*)data;
        if (!fake_knows_negotiation) {
            return false;
        }
        asked->interface_version =
            asked->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12 ? 1 : 0;
        return true;
    }
    case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
        fake_negotiated = (const struct retro_hw_render_context_negotiation_interface*)data;
        return true;
    case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
        *(const void**)data = &fake_interface;
        return true;
    default:
        return false;
    }
}

int gpu_upscaler_context_reset(void) {
    return 0;
}
void gpu_upscaler_context_destroy(void) {}

static void changed(void) {
    fake_context_changes++;
}

static void frontend(unsigned version) {
    memset(&fake_interface, 0, sizeof(fake_interface));
    fake_interface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D12;
    fake_interface.interface_version = version;
    fake_interface.device = &fake_device;
    fake_interface.required_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    fake_interface.set_texture = fake_set_texture;
    if (version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2) {
        fake_interface.get_sync_index = fake_get_index;
        fake_interface.get_sync_index_mask = fake_get_mask;
        fake_interface.wait_sync_index = fake_wait;
        fake_interface.set_texture_fenced = fake_fenced;
    }
}

int main(void) {
    uint64_t handles[GPU_FRAMES_D3D12_IMAGES];
    const struct retro_hw_render_context_negotiation_interface_d3d12* asked;
    const char* why = NULL;
    uint32_t i;
    fake_image_calls.Release = fake_image_release;
    fake_device_calls.GetAdapterLuid = (void*)fake_adapter;
    fake_device_calls.OpenSharedHandle = fake_open;
    fake_device.lpVtbl = &fake_device_calls;
    for (i = 0; i < GPU_FRAMES_D3D12_IMAGES; i++) {
        fake_images[i].lpVtbl = &fake_image_calls;
        handles[i] = i + 1u;
    }

    /* A frontend that gives no such context: nothing more is asked of it */
    fake_knows_negotiation = 1;
    check(!gpu_frames_d3d12_request(fake_environment, changed) && !fake_negotiated,
          "a refusal is the answer");

    /* One that knows version 1 alone */
    fake_gives_context = 1;
    fake_knows_negotiation = 0;
    check(gpu_frames_d3d12_request(fake_environment, changed) && !fake_negotiated &&
              fake_hw.context_type == RETRO_HW_CONTEXT_D3D12,
          "version 2 is not asked of a frontend that does not know of it");
    frontend(RETRO_HW_RENDER_INTERFACE_D3D12_VERSION);
    fake_hw.context_reset();
    check(fake_context_changes == 1 && gpu_frames_d3d12_in_flight() == GPU_FRAMES_D3D12_IN_FLIGHT,
          "version 1: two frames in flight");
    check(!gpu_frames_d3d12_import(handles, 6, 87, (const uint8_t*)"adapter8", &why) && why,
          "images of another adapter are refused, and it is said why");
    check(gpu_frames_d3d12_import(handles, 6, 87, (const uint8_t*)"adapter7", &why) &&
              gpu_frames_d3d12_shared(),
          "the images are opened");
    gpu_frames_d3d12_show(fake_video, 2, 1, 64, 48);
    check(strcmp(fake_calls, "TV") == 0 && fake_texture == (ID3D12Resource*)(void*)&fake_images[2],
          "version 1: the texture, then the frame");
    fake_hw.context_destroy();
    check(!gpu_frames_d3d12_shared() && fake_images[2].references == 0,
          "the images go with the context");

    /* One that knows version 2 */
    fake_knows_negotiation = 1;
    check(gpu_frames_d3d12_request(fake_environment, changed) && fake_negotiated, "it is asked");
    asked = (const struct retro_hw_render_context_negotiation_interface_d3d12*)fake_negotiated;
    check(asked && asked->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12 &&
              asked->interface_version == 1 && asked->max_render_interface_version == 2,
          "for version 2 of the interface");
    frontend(RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2);
    fake_hw.context_reset();
    fake_mask = 7;
    check(gpu_frames_d3d12_in_flight() == 3, "as many in flight as it has sync indices");
    fake_mask = 1;
    check(gpu_frames_d3d12_in_flight() == 1, "or one");
    fake_calls_clear();
    gpu_frames_d3d12_show(fake_video, 1, 1, 64, 48);
    check(strcmp(fake_calls, "N") == 0, "no images yet: the last picture again");
    check(gpu_frames_d3d12_import(handles, 6, 24, (const uint8_t*)"adapter7", &why),
          "opened again in the new device");
    fake_calls_clear();
    gpu_frames_d3d12_show(fake_video, 4, 1, 64, 48);
    gpu_frames_d3d12_show(fake_video, 5, 1, 64, 48);
    check(strcmp(fake_calls, "WFVWFV") == 0 && !fake_fence_given &&
              fake_texture == (ID3D12Resource*)(void*)&fake_images[5],
          "version 2: its last use waited for, the texture as it is, the frame");
    fake_calls_clear();
    gpu_frames_d3d12_show(fake_video, 6, 1, 64, 48);
    gpu_frames_d3d12_show(fake_video, 0, 0, 64, 48);
    check(strcmp(fake_calls, "NN") == 0, "no such image, or no frame: the last picture again");
    gpu_frames_d3d12_close();
    for (i = 0; i < GPU_FRAMES_D3D12_IMAGES; i++) {
        check(fake_images[i].references == 0, "every image is let go of");
    }
    if (failures) {
        return 1;
    }
    printf("gpu_frames_d3d12_test: ok\n");
    return 0;
}
