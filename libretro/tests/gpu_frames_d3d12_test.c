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
#include "../set_retire.c"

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
#define FAKE_IMAGES 36u /* two sets of three kinds */
static fake_image_t fake_images[FAKE_IMAGES];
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
    if (number == 0 || number > FAKE_IMAGES) {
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
static int fake_upscaler_on;
static gpu_upscaler_frame_t fake_inputs;
int gpu_upscaler_active(void) {
    return fake_upscaler_on;
}
int gpu_upscaler_submit(const gpu_upscaler_frame_t* frame) {
    fake_inputs = *frame;
    fake_call('U');
    return frame->depth.image != 0;
}

static gpu_frames_d3d12_set_t set_said(uint32_t number, uint32_t format, int has_inputs) {
    gpu_frames_d3d12_set_t set;
    memset(&set, 0, sizeof(set));
    set.set_number = number;
    set.image_count = 6;
    set.image_format = format;
    set.image_width = 64;
    set.image_height = 48;
    if (has_inputs) {
        set.depth_format = 41;
        set.motion_format = 34;
    }
    return set;
}

static void show(uint32_t set_number, uint32_t image) {
    gpu_frames_d3d12_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.set_number = set_number;
    frame.image = image;
    frame.inputs = 1u | 4u;
    frame.motion_scale[0] = 1.0f;
    frame.motion_scale[1] = 0.5f;
    frame.frame_number = 77;
    gpu_frames_d3d12_show(fake_video, &frame, 64, 48);
}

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
    uint64_t handles[FAKE_IMAGES];
    gpu_frames_d3d12_set_t set;
    const struct retro_hw_render_context_negotiation_interface_d3d12* asked;
    const char* why = NULL;
    uint32_t i;
    fake_image_calls.Release = fake_image_release;
    fake_device_calls.GetAdapterLuid = (void*)fake_adapter;
    fake_device_calls.OpenSharedHandle = fake_open;
    fake_device.lpVtbl = &fake_device_calls;
    for (i = 0; i < FAKE_IMAGES; i++) {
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
    set = set_said(1, 87, 0);
    check(!gpu_frames_d3d12_import(handles, &set, (const uint8_t*)"adapter8", &why) && why,
          "images of another adapter are refused, and it is said why");
    check(gpu_frames_d3d12_import(handles, &set, (const uint8_t*)"adapter7", &why) &&
              gpu_frames_d3d12_shared(),
          "the images are opened");
    show(1, 2);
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
    show(1, 1);
    check(strcmp(fake_calls, "N") == 0, "no images yet: the last picture again");
    set = set_said(1, 24, 0);
    check(gpu_frames_d3d12_import(handles, &set, (const uint8_t*)"adapter7", &why),
          "opened again in the new device");
    fake_calls_clear();
    show(1, 4);
    show(1, 5);
    check(strcmp(fake_calls, "WFVWFV") == 0 && !fake_fence_given &&
              fake_texture == (ID3D12Resource*)(void*)&fake_images[5],
          "version 2: its last use waited for, the texture as it is, the frame");
    fake_calls_clear();
    show(1, 6);
    gpu_frames_d3d12_show(fake_video, NULL, 64, 48);
    show(2, 0);
    check(strcmp(fake_calls, "NNN") == 0, "no such image, or no frame: the last picture again");

    /* An upscaler: the emulator makes its images again, with depth and motion. The set before
     * stays until the frontend is round all its frames after the first of the new one. */
    fake_mask = 7;
    fake_upscaler_on = 1;
    fake_calls_clear();
    show(1, 0);
    check(strcmp(fake_calls, "WUFV") == 0 && fake_inputs.depth.image == 0,
          "a frame with nothing beside it: the upscaler is told that, before the picture");
    check(gpu_frames_d3d12_has_room(), "one set in use: there is room for another");
    gpu_frames_d3d12_retire();
    check(!gpu_frames_d3d12_shared() && gpu_frames_d3d12_has_set(1) && !gpu_frames_d3d12_has_set(2),
          "the set before is still shown from");
    set = set_said(2, 24, 1);
    check(gpu_frames_d3d12_import(handles + 6, &set, (const uint8_t*)"adapter7", &why) &&
              gpu_frames_d3d12_has_set(2) && fake_images[23].references == 1,
          "the next is opened, three images a picture");
    show(1, 3);
    check(fake_texture == (ID3D12Resource*)(void*)&fake_images[3] && fake_inputs.depth.image == 0,
          "a frame that was on its way is shown from the old set");
    fake_calls_clear();
    show(2, 2);
    check(strcmp(fake_calls, "WUFV") == 0 &&
              fake_texture == (ID3D12Resource*)(void*)&fake_images[8] &&
              fake_inputs.depth.image == (uint64_t)(size_t)&fake_images[14] &&
              fake_inputs.motion_vectors.image == (uint64_t)(size_t)&fake_images[20] &&
              fake_inputs.depth.format == 41 && fake_inputs.motion_vectors.format == 34 &&
              fake_inputs.depth.state == D3D12_RESOURCE_STATE_COMMON &&
              fake_inputs.depth.width == 64 && fake_inputs.motion_vectors.height == 48 &&
              fake_inputs.flags == RETRO_HW_UPSCALER_DEPTH_INVERTED && fake_inputs.number == 77 &&
              fake_inputs.mv_scale_y == 0.5f,
          "its depth and its motion, and what is said of them");
    check(!gpu_frames_d3d12_has_room(), "no room for a third while the first is kept");
    for (i = 0; i < 4; i++) {
        fake_index = (fake_index + 1u) % 3u;
        show(2, i);
        check(fake_images[0].references == 1, "kept while the frontend may read it");
    }
    fake_index = (fake_index + 1u) % 3u;
    show(2, 5);
    check(fake_images[0].references == 0 && !gpu_frames_d3d12_has_set(1) &&
              gpu_frames_d3d12_has_room(),
          "and gone after");
    fake_hw.context_destroy();
    fake_hw.context_reset();
    check(gpu_frames_d3d12_import(handles + 6, &set, (const uint8_t*)"adapter7", &why) &&
              gpu_frames_d3d12_has_set(2),
          "the last set is opened again in a new device");
    set = set_said(3, 24, 1);
    gpu_frames_d3d12_retire();
    handles[30] = 0;
    check(!gpu_frames_d3d12_import(handles + 18, &set, (const uint8_t*)"adapter7", &why) && why &&
              fake_images[18].references == 1 && fake_images[25].references == 0,
          "a set of which one is not to be opened is none");
    gpu_frames_d3d12_close();
    for (i = 0; i < FAKE_IMAGES; i++) {
        check(fake_images[i].references == 0, "every image is let go of");
    }
    if (failures) {
        return 1;
    }
    printf("gpu_frames_d3d12_test: ok\n");
    return 0;
}
