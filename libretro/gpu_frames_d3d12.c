/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "gpu_frames_d3d12.h"
#include "gpu_upscaler.h"

#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <string.h>
#include <windows.h>

#include <libretro_d3d12.h>

#define GPU_FRAMES_D3D12_IMAGES 6u

static const GUID gpu_frames_d3d12_iid_resource = {
    0x696442be, 0xa72e, 0x4059, {0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad}};

static struct {
    retro_environment_t environment;
    void (*context_changed)(void);
    struct retro_hw_render_callback hw_render;
    /* Asks for version 2 of the interface; the frontend reads it while the core runs */
    struct retro_hw_render_context_negotiation_interface_d3d12 negotiation;
    /* The frontend's, from its context being made until it lets it go */
    const struct retro_hw_render_interface_d3d12* frontend;
    ID3D12Resource* images[GPU_FRAMES_D3D12_IMAGES];
    uint32_t image_count;
    DXGI_FORMAT image_format;
} gpu_frames_d3d12;

/* The method gives its result through a pointer it is handed, whatever a header's C
 * declaration of it says (renderer_d3d12/d3d12_platform.h has the same for a heap's start) */
typedef LUID*(STDMETHODCALLTYPE* gpu_frames_d3d12_luid_fn)(ID3D12Device* device, LUID* out);

static void gpu_frames_d3d12_release_images(void) {
    uint32_t i;
    for (i = 0; i < GPU_FRAMES_D3D12_IMAGES; i++) {
        if (gpu_frames_d3d12.images[i]) {
            ID3D12Resource_Release(gpu_frames_d3d12.images[i]);
            gpu_frames_d3d12.images[i] = NULL;
        }
    }
    gpu_frames_d3d12.image_count = 0;
}

static void gpu_frames_d3d12_context_reset(void) {
    const struct retro_hw_render_interface_d3d12* frontend = NULL;
    gpu_frames_d3d12_release_images();
    gpu_frames_d3d12.frontend = NULL;
    if (gpu_frames_d3d12.environment(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*)&frontend) &&
        frontend && frontend->interface_type == RETRO_HW_RENDER_INTERFACE_D3D12 &&
        frontend->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION &&
        frontend->device && frontend->set_texture) {
        gpu_frames_d3d12.frontend = frontend;
    }
    if (gpu_frames_d3d12.context_changed) {
        gpu_frames_d3d12.context_changed();
    }
    /* The frontend's temporal upscaler for this context, if it has one */
    (void)gpu_upscaler_context_reset();
}

static void gpu_frames_d3d12_context_destroy(void) {
    /* The device goes: what was opened in it goes first. The handles are still the
     * caller's, and the images are opened again in the next device. */
    gpu_upscaler_context_destroy();
    gpu_frames_d3d12_release_images();
    gpu_frames_d3d12.frontend = NULL;
}

/* The frontend gave version 2 of the interface (libretro_d3d12.h): it reads the image where it
 * is and says when it is done, where version 1 has to copy it inside the call */
static int gpu_frames_d3d12_fenced(const struct retro_hw_render_interface_d3d12* frontend) {
    return frontend->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2 &&
           frontend->get_sync_index_mask && frontend->wait_sync_index &&
           frontend->set_texture_fenced;
}

uint32_t gpu_frames_d3d12_in_flight(void) {
    const struct retro_hw_render_interface_d3d12* const frontend = gpu_frames_d3d12.frontend;
    uint32_t count = 0;
    unsigned mask;
    if (!frontend || !gpu_frames_d3d12_fenced(frontend)) {
        return GPU_FRAMES_D3D12_IN_FLIGHT;
    }
    for (mask = frontend->get_sync_index_mask(frontend->handle); mask; mask &= mask - 1u) {
        count++;
    }
    return count;
}

int gpu_frames_d3d12_request(retro_environment_t environment, void (*context_changed)(void)) {
    struct retro_hw_render_callback* const hw_render = &gpu_frames_d3d12.hw_render;
    struct retro_hw_render_context_negotiation_interface probe;
    gpu_frames_d3d12.environment = environment;
    gpu_frames_d3d12.context_changed = context_changed;
    memset(hw_render, 0, sizeof(*hw_render));
    hw_render->context_type = RETRO_HW_CONTEXT_D3D12;
    hw_render->version_major = 12;
    hw_render->version_minor = 0;
    hw_render->context_reset = gpu_frames_d3d12_context_reset;
    hw_render->context_destroy = gpu_frames_d3d12_context_destroy;
    hw_render->cache_context = false;
    if (!environment(RETRO_ENVIRONMENT_SET_HW_RENDER, hw_render)) {
        return 0;
    }
    /* A frontend that does not know of version 2 answers nought here, and gives version 1 */
    memset(&probe, 0, sizeof(probe));
    probe.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
    if (environment(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT,
                    &probe) &&
        probe.interface_version >= RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION) {
        gpu_frames_d3d12.negotiation.interface_type =
            RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
        gpu_frames_d3d12.negotiation.interface_version =
            RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION;
        gpu_frames_d3d12.negotiation.max_render_interface_version =
            RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
        environment(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE,
                    &gpu_frames_d3d12.negotiation);
    }
    return 1;
}

int gpu_frames_d3d12_adapter(uint8_t* adapter_luid) {
    LUID adapter;
    ID3D12Device* device;
    if (!gpu_frames_d3d12.frontend) {
        return 0;
    }
    device = gpu_frames_d3d12.frontend->device;
    memset(&adapter, 0, sizeof(adapter));
    ((gpu_frames_d3d12_luid_fn)device->lpVtbl->GetAdapterLuid)(device, &adapter);
    memcpy(adapter_luid, &adapter, 8);
    return 1;
}

/* The states an image resting in the common state is read in with no transition */
static int gpu_frames_d3d12_state_needs_nothing(D3D12_RESOURCE_STATES state) {
    return state == D3D12_RESOURCE_STATE_COMMON || state == D3D12_RESOURCE_STATE_COPY_SOURCE ||
           state == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE ||
           state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE ||
           state == (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

int gpu_frames_d3d12_import(const uint64_t* handles, uint32_t count, uint32_t format,
                            const uint8_t* adapter_luid, const char** why) {
    const struct retro_hw_render_interface_d3d12* const frontend = gpu_frames_d3d12.frontend;
    uint8_t frontend_luid[8];
    uint32_t i;
    *why = NULL;
    if (gpu_frames_d3d12.image_count != 0) {
        return 1;
    }
    if (!frontend) {
        return 0;
    }
    if (count == 0 || count > GPU_FRAMES_D3D12_IMAGES) {
        *why = "what the emulator wrote about its images cannot be read";
        return 0;
    }
    if (!gpu_frames_d3d12_adapter(frontend_luid) || memcmp(frontend_luid, adapter_luid, 8) != 0) {
        *why = "the emulator's Direct3D 12 device is on another adapter than the frontend's";
        return 0;
    }
    if (!gpu_frames_d3d12_state_needs_nothing(frontend->required_state)) {
        *why = "the frontend wants the images in a state they are not handed over in";
        return 0;
    }
    for (i = 0; i < count; i++) {
        void* opened = NULL;
        if (FAILED(ID3D12Device_OpenSharedHandle(frontend->device, (HANDLE)(size_t)handles[i],
                                                 &gpu_frames_d3d12_iid_resource, &opened)) ||
            !opened) {
            gpu_frames_d3d12_release_images();
            *why = "the frontend's device could not open one of the emulator's images";
            return 0;
        }
        gpu_frames_d3d12.images[i] = (ID3D12Resource*)opened;
    }
    gpu_frames_d3d12.image_count = count;
    gpu_frames_d3d12.image_format = (DXGI_FORMAT)format;
    return 1;
}

int gpu_frames_d3d12_shared(void) {
    return gpu_frames_d3d12.image_count != 0;
}

void gpu_frames_d3d12_show(retro_video_refresh_t video, uint32_t image, int have_frame,
                           unsigned width, unsigned height) {
    const struct retro_hw_render_interface_d3d12* const frontend = gpu_frames_d3d12.frontend;
    if (!video) {
        return;
    }
    if (!have_frame || !frontend || image >= gpu_frames_d3d12.image_count) {
        /* Nothing to show yet: the frontend draws what it drew last */
        video(NULL, width, height, 0);
        return;
    }
    if (gpu_frames_d3d12_fenced(frontend)) {
        /* Its last use of this turn's image, a round of its frames ago, is over: that image
         * may be drawn into again (gpu_frames_d3d12_in_flight). No fence for this one: a
         * frame reaches the core once the emulator's GPU work on it is done. */
        frontend->wait_sync_index(frontend->handle);
        frontend->set_texture_fenced(frontend->handle, gpu_frames_d3d12.images[image],
                                     gpu_frames_d3d12.image_format, NULL, 0);
    } else {
        frontend->set_texture(frontend->handle, gpu_frames_d3d12.images[image],
                              gpu_frames_d3d12.image_format);
    }
    video(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

void gpu_frames_d3d12_close(void) {
    gpu_frames_d3d12_release_images();
}
