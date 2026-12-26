/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The game's memory where shaders write it, for the Direct3D 12 renderer.
 *
 * What a draw only reads is copied into the upload buffer each time. What a shader writes has to
 * stay where the next one finds it: the first time a stretch of memory is written it is given a
 * buffer of the GPU's own, and from then on whatever reads any of it (a shader, the vertices,
 * the indices, a dispatch's size) reads that. Stretches that turn out to overlap become one.
 *
 * The game writes such memory too. Its pages are watched (d3d12_textures.h), and beside each
 * buffer is what the game's memory held when it was last looked at: of a page the game wrote,
 * what differs from that is what the game changed, and that alone goes to the GPU. What shaders
 * wrote beside it stays. (A value written over with the one the game had there before is not
 * seen: the emulated GPU's own fills are, being made here.)
 *
 * What the GPU wrote is brought back to the game's memory by d3d12_landing.h, where that is
 * asked for: until it is, the page is marked.
 *
 * The drawing thread's. Nothing waits for the GPU. A buffer is allocated when a stretch is first
 * written. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_BUFFERS_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_BUFFERS_H

#include "video_core/renderer_d3d12/d3d12_lookup.h"
#include "video_core/renderer_d3d12/d3d12_ring.h"
#include "video_core/renderer_d3d12/d3d12_stream_buffer.h"
#include "video_core/renderer_d3d12/d3d12_textures.h"

RETRO_BEGIN_DECLS

#define D3D12_BUFFERS_MAX 1024u
#define D3D12_BUFFERS_USED 256u /* one draw or dispatch uses */
#define D3D12_BUFFERS_RETIRED 1024u
#define D3D12_BUFFERS_SCRATCH_BYTES ((uint64_t)32 * 1024 * 1024)
/* The largest stretch given a buffer */
#define D3D12_BUFFERS_LARGEST ((uint64_t)512 * 1024 * 1024)

typedef struct d3d12_buffer {
    uint64_t begin; /* the game's address, a page's start */
    uint64_t end;
    ID3D12Resource* resource;
    uint64_t resource_number; /* d3d12_device_t::resource_count */
    D3D12_GPU_VIRTUAL_ADDRESS gpu_address;
    D3D12_RESOURCE_STATES state; /* in the list being recorded */
    uint8_t* game_had;           /* the game's memory as last looked at */
    uint8_t* pages;              /* D3D12_BUFFER_PAGE_*, one a page */
    uint32_t* written_at;        /* when the GPU last wrote each: d3d12_buffers_t's now */
    uint32_t last_written_at;    /* and any of them */
    int is_own;                  /* the emulated GPU's data store, not the game's memory */
    uint32_t used_number;        /* the draw or dispatch that uses it, and how */
    uint32_t used_states;
} d3d12_buffer_t;

typedef struct d3d12_buffers_retired {
    ID3D12Resource* resource;
    uint64_t mark; /* 0: the batch being recorded */
} d3d12_buffers_retired_t;

typedef struct d3d12_buffers {
    const d3d12_textures_host_t* host; /* NULL: the game's memory is this process's, unwatched */
    d3d12_buffer_t* buffers;
    uint32_t count;
    d3d12_spans_t spans; /* where they are: no two have a byte in common */
    /* Where what is read is put when it cannot be read where it is: the same draw writes the
     * buffer, or it does not start where a view can */
    d3d12_buffer_t scratch;
    d3d12_ring_t scratch_ring;
    uint32_t number; /* of the draw or dispatch */
    uint32_t now;    /* the user's count of them, by which writes are remembered */
    d3d12_buffer_t* used[D3D12_BUFFERS_USED];
    uint32_t used_count;
    /* Told of pages shaders write that were not marked as written, and are now; and of those not
     * marked any more. NULL: none are marked (d3d12_landing.h). */
    void (*told_marked)(void* ctx, uint64_t address, uint64_t size, int is_marked);
    void* told_marked_ctx;
    int writes_pending; /* shaders wrote, and nothing has been told to wait for it */
    d3d12_buffers_retired_t* retired;
    uint32_t retired_count;
} d3d12_buffers_t;

/* A buffer of the GPU's own, in the common state, that shaders can write. NULL if the device gives
 * none. */
ID3D12Resource* d3d12_buffers_resource(d3d12_device_t* device, uint64_t size);

/* Returns 0 if out of memory */
int d3d12_buffers_create(d3d12_buffers_t* buffers, d3d12_device_t* device);
/* The GPU is done with everything */
void d3d12_buffers_destroy(d3d12_buffers_t* buffers);

/* Memory of the core's own that shaders write: @size bytes known by @address from the start,
 * nought. Returns 0 if the device gives none. */
int d3d12_buffers_own(d3d12_buffers_t* buffers, d3d12_device_t* device, uint64_t address,
                      uint64_t size);

/* The game wrote there, or its pages are not watched any more */
void d3d12_buffers_written(d3d12_buffers_t* buffers, uint64_t address, uint64_t size);
/* The memory there is another's from now on */
void d3d12_buffers_gone(d3d12_buffers_t* buffers, uint64_t address, uint64_t size);

/* Whether any of it has a buffer; and whether any of it was written by the GPU */
int d3d12_buffers_has(const d3d12_buffers_t* buffers, uint64_t address, uint64_t size);
int d3d12_buffers_gpu_wrote(const d3d12_buffers_t* buffers, uint64_t address, uint64_t size);

/* A draw or a dispatch, or a copy, is begun: what the one before used is forgotten */
void d3d12_buffers_begin(d3d12_buffers_t* buffers);

/* The buffer all of @address, @size is in, holding what the game's memory has there where the
 * GPU has not written since. @use: D3D12_BUFFERS_WRITE if it is to be written; it is then given
 * a buffer if it has none. Only read, NULL for what has none. Buffers got before can be gone after:
 * everything a draw uses is got first, and then got again, which changes nothing. NULL too with
 * *@needs_submit (d3d12_stream_buffer_take), after which it goes on from there when asked again. */
#define D3D12_BUFFERS_READ 0
#define D3D12_BUFFERS_WRITE 1
#define D3D12_BUFFERS_KEEP 2 /* only read, and given a buffer all the same */
d3d12_buffer_t* d3d12_buffers_get(d3d12_buffers_t* buffers, d3d12_device_t* device,
                                  ID3D12GraphicsCommandList* list, d3d12_stream_buffer_t* stream,
                                  uint64_t address, uint64_t size, int use, int* needs_submit);

/* When the GPU last wrote any of it, if that was at @since or after: else 0. Costs a look at
 * each buffer when it was not. */
uint32_t d3d12_buffers_written_since(const d3d12_buffers_t* buffers, uint64_t address,
                                     uint64_t size, uint32_t since);

/* Whether any page from @begin to @end (pages of @buffer's) is marked; and then when the last of
 * those was written, by the GPU or by the game's changes sent there */
int d3d12_buffers_is_marked(const d3d12_buffer_t* buffer, uint64_t begin, uint64_t end,
                            uint32_t* written);
/* The page at @address is marked no more; or none of @buffer's is */
void d3d12_buffers_unmark(d3d12_buffers_t* buffers, d3d12_buffer_t* buffer, uint64_t address);
void d3d12_buffers_unmark_all(d3d12_buffers_t* buffers, d3d12_buffer_t* buffer);

/* @size bytes of the scratch buffer, at a multiple of @alignment there: 0 when there is no room,
 * or with *@needs_submit */
int d3d12_buffers_room(d3d12_buffers_t* buffers, d3d12_device_t* device, uint64_t size,
                       uint32_t alignment, uint64_t* at, int* needs_submit);

/* Whether d3d12_buffers_room has it at hand, with no waiting and nothing given to the GPU first */
int d3d12_buffers_has_room(const d3d12_buffers_t* buffers, d3d12_device_t* device, uint64_t size,
                           uint32_t alignment);

/* @buffer is used in @states by what was begun. Read states add up; one that is written is not
 * read as well (d3d12_buffers_is_free_to_read). */
void d3d12_buffers_use(d3d12_buffers_t* buffers, d3d12_buffer_t* buffer, uint32_t states);
int d3d12_buffers_is_free_to_read(const d3d12_buffers_t* buffers, const d3d12_buffer_t* buffer);

/* A copy of @size bytes at @offset of @buffer in the scratch buffer, at a multiple of 256 there:
 * its place in *@at. NULL when there is no room, or with *@needs_submit. */
d3d12_buffer_t* d3d12_buffers_aside(d3d12_buffers_t* buffers, d3d12_device_t* device,
                                    ID3D12GraphicsCommandList* list, d3d12_buffer_t* buffer,
                                    uint64_t offset, uint64_t size, uint64_t* at,
                                    int* needs_submit);

/* Records what the buffers used have to go through before the draw or dispatch itself.
 * @writes: it has something it writes, which then comes after what was written before. */
void d3d12_buffers_ready(d3d12_buffers_t* buffers, ID3D12GraphicsCommandList* list, int writes);

/* Records @buffer's change to @state now */
void d3d12_buffers_transition(d3d12_buffer_t* buffer, ID3D12GraphicsCommandList* list,
                              D3D12_RESOURCE_STATES state);

/* A resource let go once the GPU is done with the batch being recorded. If there is no room to
 * remember it, 0: it is still the caller's. */
int d3d12_buffers_retire(d3d12_buffers_t* buffers, ID3D12Resource* resource);

/* The batch being recorded was given to the GPU, which is done with it at @mark */
void d3d12_buffers_commit(d3d12_buffers_t* buffers, uint64_t mark);
/* Lets go what the GPU is done with */
void d3d12_buffers_frame(d3d12_buffers_t* buffers, d3d12_device_t* device);

RETRO_END_DECLS

#endif
