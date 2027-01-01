/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 device the renderer draws with: the adapter it is on, its one queue of
 * commands, and the fence that says how far the GPU has got.
 *
 * Used by one thread, the one that submits; another that submits too has a view of its own
 * (d3d12_device_share). Nothing here sleeps or looks at a clock: a wait for the GPU is a
 * wait on the fence's event. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_DEVICE_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_DEVICE_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "video_core/renderer_d3d12/d3d12_platform.h"

RETRO_BEGIN_DECLS

/* What the device can do of what the translated shaders may ask (the feature bits a shader's
 * container names: dxil_shader.c) */
#define D3D12_DEVICE_FORMATS 160u
typedef struct d3d12_device_caps {
    uint32_t shader_model;   /* 0x62 for 6.2, the least the renderer takes */
    uint32_t wave_lanes_min; /* 0 with no wave operations */
    uint32_t wave_lanes_max;
    uint8_t wave_ops;
    uint8_t int64_ops;
    uint8_t doubles;
    uint8_t barycentrics;
    /* The device copies between a volume's slice and a layer or a picture of two dimensions
     * (TextureCopyBetweenDimensionsSupported). Where it does not say so, such a copy is one a
     * driver may do, may leave out or may lose the device over: it goes through a buffer. */
    uint8_t copies_between_dimensions;
    uint8_t typed_uav_load_formats; /* four values a texel loaded from a written texture */
    uint8_t layer_from_any_stage;   /* a vertex shader may write the render target's index */
    uint8_t stencil_from_shader;    /* a pixel shader may give the stencil's value */
    uint8_t depth_bounds;           /* pixels are tested by the depth that is there */
    uint32_t written_formats[D3D12_DEVICE_FORMATS / 32u]; /* a bit for each (d3d12_device_writes) */
} d3d12_device_caps_t;

typedef struct d3d12_device {
    ID3D12Device* device;
    ID3D12CommandQueue* queue;
    ID3D12Fence* fence;
    HANDLE fence_event;
    /* The last value the queue was told to set the fence to: work submitted before it is
     * done when the fence has reached it */
    uint64_t fence_submitted;
    /* The last value the fence was seen at while the device was there (d3d12_device_completed):
     * a lost device's fence says nothing of how far it got */
    uint64_t fence_seen;
    d3d12_device_caps_t caps;
    /* Which adapter, as DXGI numbers them (a LUID's eight bytes); zeros where there is no
     * telling */
    uint8_t adapter_luid[8];
    /* Which model of adapter and which driver: what a driver made of a pipeline is good for
     * the same alone (d3d12_pipeline_record_write). The vendor, the device with its revision,
     * and the driver's version; zeros where there is no telling */
    uint8_t adapter_identity[16];
    /* Bytes of the adapter's own memory the system had for this program when the device was
     * made; 0 where there is no telling */
    uint64_t memory_budget;
#ifdef _WIN32
    HMODULE d3d12_module;
    HMODULE dxgi_module;
    int modules_borrowed; /* another view's (d3d12_device_share) */
#endif
    /* How many images and buffers were made with it: each keeps its number, which no other has
     * after it is gone, as its address can be had */
    uint64_t resource_count;
    int is_lost; /* found so by d3d12_device_completed: nothing is made or drawn any more */
    /* The device keeps what its lists were at (d3d12_device_record_loss): each draw and dispatch
     * is to say what it is before it (d3d12_device_note) */
    int records_loss;
    /* For a device that records: what the system's own checks of it say (ID3D12InfoQueue; NULL
     * where the checks are not on the system), and of that what has been told */
    void* said_queue;
    uint32_t said_ids[24];
    uint32_t said_count;
} d3d12_device_t;

/* Devices made from now on keep, for each list given to the GPU, the commands of it and how far
 * the GPU got with them, so that a device that is lost can say where it was
 * (d3d12_device_lost_where). It costs something of every command recorded, so it is asked for
 * only for a run after one that lost its device. Nothing where the system has no such record. */
void d3d12_device_record_loss(int records);

/* What is drawn or dispatched next on @list, for that record: the caller's number for it and
 * its shaders' hashes. Nothing unless the device records. */
void d3d12_device_note(const d3d12_device_t* device, ID3D12GraphicsCommandList* list,
                       int is_compute, uint32_t number, uint64_t first, uint64_t second);

/* Where a lost device's lists were, as text: of each the GPU had begun and not ended, how many
 * commands it had done of how many, which command that was and what was noted last before it.
 * And the address the GPU could not read or write, where that is why. 0 where nothing is known:
 * the device does not record, or is not lost. */
/* How many bytes of the adapter's own memory the program has in use now, and how many the system
 * leaves it: for a lost device too. 0 where there is no telling. */
int d3d12_device_memory_in_use(const d3d12_device_t* device, uint64_t* used, uint64_t* budget);

/* @numbers, if not NULL: the numbers noted last before where each list was, *@number_count of
 * them, three at most. */
int d3d12_device_lost_where(const d3d12_device_t* device, char* text, size_t size,
                            uint32_t* numbers, uint32_t* number_count);

/* A device that records has the system's checks of what it is asked on as well (the debug layer,
 * where it is installed). What they found wrong since last asked, one message a call, into @text:
 * errors and corruption only, each kind of message once, and 24 kinds at most. Returns 0 for
 * nothing more. Not on the path of a draw: asked once a batch of them. */
int d3d12_device_said(d3d12_device_t* device, char* text, size_t size);

/* Makes the device on the adapter numbered @adapter_luid (eight bytes; NULL: the system's
 * first that will do). The frontend's adapter is the one to give: images are shared with its
 * device, and two devices share only on one adapter. Returns 0 with the reason in @why (may
 * be NULL) when there is no such adapter, or it has no Direct3D 12 at the level needed, or
 * no shader model 6.2. */
int d3d12_device_create(d3d12_device_t* device, const uint8_t* adapter_luid, char* why,
                        size_t why_size);

/* The device alone, with no queue: for making what other devices are to open
 * (d3d12_lent_images.h), so no shader model is asked for either. d3d12_device_destroy lets
 * it go. */
int d3d12_device_create_bare(d3d12_device_t* device, const uint8_t* adapter_luid, char* why,
                             size_t why_size);

/* Another thread's view of @from: the same device and queue, with a fence and an event of its
 * own, so that the thread counts and waits for its own batches. What the two give the queue
 * runs in the order it was given. Its own to destroy, before @from. Returns 0 if the device
 * gives no fence. */
int d3d12_device_share(d3d12_device_t* device, const d3d12_device_t* from);

/* A view of @from for a thread that only waits for it: the same fence, whose marks are @from's,
 * and an event of the thread's own. It has no device and no queue: for d3d12_device_completed,
 * _reached, _wait and _destroy alone. Returns 0 if the system gives no event. */
int d3d12_device_watch(d3d12_device_t* watch, const d3d12_device_t* from);

/* Waits for everything submitted, then lets it all go. */
void d3d12_device_destroy(d3d12_device_t* device);

/* The memory budget */
uint64_t d3d12_device_memory(const d3d12_device_t* device);

/* Marks the queue here: the value the fence has when the GPU is done with all submitted so
 * far. */
uint64_t d3d12_device_mark(d3d12_device_t* device);

/* The mark the GPU has got to: asked of the fence, no wait. Notes in is_lost that the device is
 * lost, which the fence shows. */
uint64_t d3d12_device_completed(d3d12_device_t* device);

/* Why the device is lost, as Direct3D 12 says it; S_OK while it is not */
HRESULT d3d12_device_lost_reason(const d3d12_device_t* device);

/* Whether shaders write images of @format (a DXGI_FORMAT) */
int d3d12_device_writes(const d3d12_device_t* device, uint32_t format);

/* Whether the GPU has got to @mark: asked of the fence, no wait. */
int d3d12_device_reached(const d3d12_device_t* device, uint64_t mark);

/* Waits on the fence's event until the GPU has got to @mark. */
void d3d12_device_wait(d3d12_device_t* device, uint64_t mark);

RETRO_END_DECLS

#endif
