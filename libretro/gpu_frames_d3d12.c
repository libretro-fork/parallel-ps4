/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "gpu_frames_d3d12.h"
#include "gpu_upscaler.h"
#include "set_retire.h"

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
/* A picture, its depth and its motion vectors */
#define GPU_FRAMES_D3D12_KINDS 3u
/* How often room for another set is asked for before the old one goes, done with or not */
#define GPU_FRAMES_D3D12_MOST_WAITS 240u

typedef struct gpu_frames_d3d12_opened {
    gpu_frames_d3d12_set_t said; /* image_count 0: none */
    ID3D12Resource* images[GPU_FRAMES_D3D12_KINDS][GPU_FRAMES_D3D12_IMAGES];
} gpu_frames_d3d12_opened_t;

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
    gpu_frames_d3d12_opened_t in_use;
    gpu_frames_d3d12_opened_t retired; /* the set before it */
    set_retire_t retiring;
    int is_shown;         /* the frontend was given one of the set in use */
    uint32_t waits;       /* for the retired set to go */
    uint32_t shown_count; /* frames given: the turn, for a frontend that has no index of it */
} gpu_frames_d3d12;

/* The method gives its result through a pointer it is handed, whatever a header's C
 * declaration of it says (renderer_d3d12/d3d12_platform.h has the same for a heap's start) */
typedef LUID*(STDMETHODCALLTYPE* gpu_frames_d3d12_luid_fn)(ID3D12Device* device, LUID* out);

static void gpu_frames_d3d12_release(gpu_frames_d3d12_opened_t* set) {
    uint32_t kind;
    uint32_t i;
    for (kind = 0; kind < GPU_FRAMES_D3D12_KINDS; kind++) {
        for (i = 0; i < GPU_FRAMES_D3D12_IMAGES; i++) {
            if (set->images[kind][i]) {
                ID3D12Resource_Release(set->images[kind][i]);
            }
        }
    }
    memset(set, 0, sizeof(*set));
}

static void gpu_frames_d3d12_release_images(void) {
    gpu_frames_d3d12_release(&gpu_frames_d3d12.in_use);
    gpu_frames_d3d12_release(&gpu_frames_d3d12.retired);
    gpu_frames_d3d12.is_shown = 0;
    gpu_frames_d3d12.waits = 0;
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

int gpu_frames_d3d12_import(const uint64_t* handles, const gpu_frames_d3d12_set_t* set,
                            const uint8_t* adapter_luid, const char** why) {
    const struct retro_hw_render_interface_d3d12* const frontend = gpu_frames_d3d12.frontend;
    gpu_frames_d3d12_opened_t* const opened = &gpu_frames_d3d12.in_use;
    const int has_inputs = set->depth_format != 0 && set->motion_format != 0;
    uint8_t frontend_luid[8];
    uint32_t i;
    *why = NULL;
    if (opened->said.image_count != 0) {
        return 1;
    }
    if (!frontend) {
        return 0;
    }
    if (set->image_count == 0 || set->image_count > GPU_FRAMES_D3D12_IMAGES) {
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
    for (i = 0; i < set->image_count * (has_inputs ? GPU_FRAMES_D3D12_KINDS : 1u); i++) {
        void* image = NULL;
        if (FAILED(ID3D12Device_OpenSharedHandle(frontend->device, (HANDLE)(size_t)handles[i],
                                                 &gpu_frames_d3d12_iid_resource, &image)) ||
            !image) {
            gpu_frames_d3d12_release(opened);
            *why = "the frontend's device could not open one of the emulator's images";
            return 0;
        }
        opened->images[i / set->image_count][i % set->image_count] = (ID3D12Resource*)image;
    }
    opened->said = *set;
    gpu_frames_d3d12.is_shown = 0;
    return 1;
}

int gpu_frames_d3d12_shared(void) {
    return gpu_frames_d3d12.in_use.said.image_count != 0;
}

void gpu_frames_d3d12_retire(void) {
    if (gpu_frames_d3d12.in_use.said.image_count == 0) {
        return;
    }
    if (gpu_frames_d3d12.retired.said.image_count != 0 && !gpu_frames_d3d12.is_shown) {
        /* Nothing was ever shown from it, and the frontend is still at the one before */
        gpu_frames_d3d12_release(&gpu_frames_d3d12.in_use);
        return;
    }
    gpu_frames_d3d12_release(&gpu_frames_d3d12.retired);
    gpu_frames_d3d12.retired = gpu_frames_d3d12.in_use;
    memset(&gpu_frames_d3d12.in_use, 0, sizeof(gpu_frames_d3d12.in_use));
    gpu_frames_d3d12.is_shown = 0;
    set_retire_begin(&gpu_frames_d3d12.retiring);
}

int gpu_frames_d3d12_has_room(void) {
    if (!gpu_frames_d3d12.frontend || gpu_frames_d3d12.retired.said.image_count == 0 ||
        !gpu_frames_d3d12.is_shown || ++gpu_frames_d3d12.waits > GPU_FRAMES_D3D12_MOST_WAITS) {
        gpu_frames_d3d12.waits = 0;
        return 1;
    }
    return 0;
}

static const gpu_frames_d3d12_opened_t* gpu_frames_d3d12_find(uint32_t set_number) {
    const gpu_frames_d3d12_opened_t* const in_use = &gpu_frames_d3d12.in_use;
    const gpu_frames_d3d12_opened_t* const retired = &gpu_frames_d3d12.retired;
    return in_use->said.image_count != 0 && in_use->said.set_number == set_number     ? in_use
           : retired->said.image_count != 0 && retired->said.set_number == set_number ? retired
                                                                                      : NULL;
}

int gpu_frames_d3d12_has_set(uint32_t set_number) {
    return gpu_frames_d3d12_find(set_number) != NULL;
}

/* A picture was given to the frontend, of the set in use, the one before or none: the one before
 * is let go of once the frontend is done with it (set_retire.h) */
static void gpu_frames_d3d12_count(int shown) {
    const struct retro_hw_render_interface_d3d12* const frontend = gpu_frames_d3d12.frontend;
    if (!frontend || gpu_frames_d3d12.retired.said.image_count == 0) {
        return;
    }
    if (set_retire_shown(&gpu_frames_d3d12.retiring, shown,
                         gpu_frames_d3d12_fenced(frontend) && frontend->get_sync_index
                             ? frontend->get_sync_index(frontend->handle)
                             : gpu_frames_d3d12.shown_count,
                         gpu_frames_d3d12_in_flight())) {
        gpu_frames_d3d12_release(&gpu_frames_d3d12.retired);
    }
}

/* What the frontend's temporal upscaler takes beside the picture, before the picture: a frame of
 * the set in use that has it. Any other is shown as it is, and the upscaler starts over at the
 * next it is given. */
static void gpu_frames_d3d12_inputs(const gpu_frames_d3d12_opened_t* set,
                                    const gpu_frames_d3d12_frame_t* shown) {
    gpu_upscaler_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    if (set == &gpu_frames_d3d12.in_use && set->images[1][shown->image] &&
        (shown->inputs & 1u) != 0) {
        /* They rest in the common state, as the picture does */
        frame.depth.image = (uint64_t)(size_t)set->images[1][shown->image];
        frame.depth.format = set->said.depth_format;
        frame.depth.state = D3D12_RESOURCE_STATE_COMMON;
        frame.depth.width = set->said.image_width;
        frame.depth.height = set->said.image_height;
        frame.motion_vectors = frame.depth;
        frame.motion_vectors.image = (uint64_t)(size_t)set->images[2][shown->image];
        frame.motion_vectors.format = set->said.motion_format;
        frame.mv_scale_x = shown->motion_scale[0];
        frame.mv_scale_y = shown->motion_scale[1];
        frame.number = shown->frame_number;
        frame.flags = ((shown->inputs & 2u) != 0 ? RETRO_HW_UPSCALER_RESET : 0u) |
                      ((shown->inputs & 4u) != 0 ? RETRO_HW_UPSCALER_DEPTH_INVERTED : 0u);
    }
    (void)gpu_upscaler_submit(&frame);
}

void gpu_frames_d3d12_show(retro_video_refresh_t video, const gpu_frames_d3d12_frame_t* frame,
                           unsigned width, unsigned height) {
    const struct retro_hw_render_interface_d3d12* const frontend = gpu_frames_d3d12.frontend;
    const gpu_frames_d3d12_opened_t* const set =
        frame ? gpu_frames_d3d12_find(frame->set_number) : NULL;
    ID3D12Resource* picture;
    if (!video) {
        return;
    }
    if (!set || !frontend || frame->image >= set->said.image_count) {
        /* Nothing to show yet: the frontend draws what it drew last */
        video(NULL, width, height, 0);
        gpu_frames_d3d12_count(SET_RETIRE_SHOWN_NONE);
        return;
    }
    picture = set->images[0][frame->image];
    if (gpu_frames_d3d12_fenced(frontend)) {
        /* Its last use of this turn's image, a round of its frames ago, is over: that image
         * may be drawn into again (gpu_frames_d3d12_in_flight). No fence for this one: a
         * frame reaches the core once the emulator's GPU work on it is done. */
        frontend->wait_sync_index(frontend->handle);
    }
    if (gpu_upscaler_active()) {
        gpu_frames_d3d12_inputs(set, frame);
    }
    if (gpu_frames_d3d12_fenced(frontend)) {
        frontend->set_texture_fenced(frontend->handle, picture, (DXGI_FORMAT)set->said.image_format,
                                     NULL, 0);
    } else {
        frontend->set_texture(frontend->handle, picture, (DXGI_FORMAT)set->said.image_format);
    }
    video(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
    gpu_frames_d3d12.shown_count++;
    if (set == &gpu_frames_d3d12.in_use) {
        gpu_frames_d3d12.is_shown = 1;
        gpu_frames_d3d12_count(SET_RETIRE_SHOWN_NEW);
    } else {
        gpu_frames_d3d12_count(SET_RETIRE_SHOWN_OLD);
    }
}

void gpu_frames_d3d12_close(void) {
    gpu_frames_d3d12_release_images();
}
