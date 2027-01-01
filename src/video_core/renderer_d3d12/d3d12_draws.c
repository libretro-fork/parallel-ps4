/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_draws.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_host.h"
#include "video_core/amdgpu/index_range.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

#define D3D12_DRAWS_PAGE ((uint64_t)4096)
#define D3D12_DRAWS_STREAM_BYTES ((uint64_t)128 * 1024 * 1024)
/* For what stands still: a sixteenth of the memory there is, within these */
#define D3D12_DRAWS_STILL_LEAST ((uint64_t)64 * 1024 * 1024)
#define D3D12_DRAWS_STILL_MOST ((uint64_t)512 * 1024 * 1024)
#define D3D12_DRAWS_DESCRIPTORS 262144u
#define D3D12_DRAWS_BATCHES 32
/* Of a colour that becomes depth of several samples, in the scratch buffer at once */
#define D3D12_DRAWS_SPREAD_MOST (8u * 1024u * 1024u)
#define D3D12_DRAWS_GROUPS_MAX 65535u     /* of a dispatch, each way */
#define D3D12_DRAWS_PIECE_BYTES 0x800000u /* copied or filled at once */
/* A target not drawn into for this many frames is let go; for the fewer when half the places
 * for them are taken */
#define D3D12_DRAWS_TARGET_FRAMES_FULL 8u
#define D3D12_DRAWS_TARGET_FRAMES 600u
/* A shader's raw view of a buffer starts at a multiple of this */
#define D3D12_DRAWS_BUFFER_ALIGNMENT 16u
/* Images of the game's textures kept while they are not drawn with, where the device does not
 * say how much memory there is */
#define D3D12_DRAWS_TEXTURE_BYTES ((uint64_t)2 * 1024 * 1024 * 1024)
/* A target another size than the texture where it was drawn, and not drawn into for this many
 * frames: the game has put something else there since */
#define D3D12_DRAWS_STALE_FRAMES 2u
/* Frames each draw has a batch of its own after the device refused a list, how often it is to
 * refuse the draws of one pipeline before none is made with it, and how many times trouble is
 * told of */
#define D3D12_DRAWS_APART_FRAMES 2u
#define D3D12_DRAWS_REFUSALS 3u
#define D3D12_DRAWS_TROUBLES 16u
/* The lowest bias of a sampler's level Direct3D 12 takes */
#define D3D12_DRAWS_LEAST_BIAS (-16.0f)
/* The most layers of a target drawn into at once */
#define D3D12_DRAWS_TARGET_LAYERS 128u
/* What the host was asked of a target's memory by: the draw's registers, an image's descriptor */
#define D3D12_DRAWS_ASKED_SLOT 1u
#define D3D12_DRAWS_ASKED_WORDS 2u

/* A shader reads it, whichever stage's */
#define D3D12_DRAWS_SAMPLED                                                                        \
    ((D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |                          \
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))

/* --- The game's picture shown --- */

static int d3d12_draws_show_create(d3d12_draws_t* draws) {
    enum { SHOW_ROOM = 16384 };
    d3d12_pipeline_shader_t shaders[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_layout_scratch_t* const layout_scratch =
        (d3d12_pipeline_layout_scratch_t*)malloc(sizeof(*layout_scratch));
    const size_t host_scratch_size = dxil_host_scratch_size();
    void* const host_scratch = malloc(host_scratch_size);
    uint8_t* const vertex = (uint8_t*)malloc(SHOW_ROOM);
    d3d12_pipeline_key_t key;
    int made = 0;
    memset(shaders, 0, sizeof(shaders));
    if (layout_scratch && host_scratch && vertex) {
        d3d12_pipeline_shader_t* const vs = &shaders[D3D12_PIPELINE_STAGE_VERTEX];
        d3d12_pipeline_shader_t* const ps = &shaders[D3D12_PIPELINE_STAGE_PIXEL];
        vs->bytecode = vertex;
        vs->bytecode_size =
            dxil_host_fullscreen_vertex(vertex, SHOW_ROOM, host_scratch, host_scratch_size);
        d3d12_shader_stage(draws->passes.shaders[D3D12_PASS_SHOW], ps);
        d3d12_pipeline_key_init(&key);
        key.target_count = 1;
        key.target_formats[0] = draws->show_format;
        key.target_number_formats[0] = LIVERPOOL_NUMBER_UNORM;
        key.target_write_masks[0] = 0xf;
        key.logic_op = LIVERPOOL_LOGIC_COPY;
        key.sample_count = 1;
        key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
        key.depth_clip_enable = 1;
        made = vs->bytecode_size != 0 &&
               d3d12_pipeline_create(&draws->show_pipeline, &draws->device, &key, shaders, 0, NULL,
                                     layout_scratch) == D3D12_PIPELINE_OK;
    }
    free(vertex);
    free(host_scratch);
    free(layout_scratch);
    return made;
}

/* --- Made and let go --- */

/* How a dispatch's size, or a draw's, is read from a buffer: @words of them */
static int d3d12_draws_signature_create(d3d12_draws_t* draws, D3D12_INDIRECT_ARGUMENT_TYPE type,
                                        uint32_t bytes, ID3D12CommandSignature** signature) {
    D3D12_INDIRECT_ARGUMENT_DESC argument;
    D3D12_COMMAND_SIGNATURE_DESC desc;
    memset(&argument, 0, sizeof(argument));
    argument.Type = type;
    memset(&desc, 0, sizeof(desc));
    desc.ByteStride = bytes;
    desc.NumArgumentDescs = 1;
    desc.pArgumentDescs = &argument;
    return SUCCEEDED(ID3D12Device_CreateCommandSignature(
        draws->device.device, &desc, NULL, &IID_ID3D12CommandSignature, (void**)signature));
}

/* How many samples a pixel can have, of the formats the most targets are */
static uint32_t d3d12_draws_sample_counts(d3d12_device_t* device) {
    static const DXGI_FORMAT formats[2] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_D32_FLOAT};
    uint32_t counts = 1u;
    uint32_t bit;
    for (bit = 1; bit <= 4u; bit++) {
        uint32_t i;
        uint32_t has = 0;
        for (i = 0; i < 2; i++) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels;
            memset(&levels, 0, sizeof(levels));
            levels.Format = formats[i];
            levels.SampleCount = 1u << bit;
            if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device,
                                                           D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS,
                                                           &levels, sizeof(levels))) &&
                levels.NumQualityLevels != 0) {
                has++;
            }
        }
        counts |= has == 2u ? 1u << bit : 0u;
    }
    return counts;
}

int d3d12_draws_create(d3d12_draws_t* draws, const d3d12_device_t* device, uint16_t show_format) {
    D3D12_RENDER_TARGET_VIEW_DESC no_target;
    memset(draws, 0, sizeof(*draws));
    draws->show_format = show_format;
    if (!d3d12_device_share(&draws->device, device)) {
        memset(&draws->device, 0, sizeof(draws->device));
        return 0;
    }
    draws->sample_counts = d3d12_draws_sample_counts(&draws->device);
    draws->spread_most = D3D12_DRAWS_SPREAD_MOST;
    draws->targets = (d3d12_drawn_target_t*)calloc(D3D12_DRAWS_TARGETS, sizeof(*draws->targets));
    if (!draws->targets || !d3d12_commands_create(&draws->commands, &draws->device) ||
        !d3d12_stream_buffer_create(&draws->stream, &draws->device, D3D12_DRAWS_STREAM_BYTES) ||
        !d3d12_descriptor_ring_create(&draws->descriptors, &draws->device,
                                      D3D12_DRAWS_DESCRIPTORS) ||
        !d3d12_sampler_tables_create(&draws->samplers, &draws->device) ||
        !d3d12_stage_tables_create(&draws->stage_tables, &draws->device) ||
        !d3d12_descriptor_pool_create(&draws->colour_views, &draws->device,
                                      D3D12_DESCRIPTOR_HEAP_TYPE_RTV, D3D12_DRAWS_TARGETS + 1u) ||
        !d3d12_descriptor_pool_create(&draws->depth_views, &draws->device,
                                      D3D12_DESCRIPTOR_HEAP_TYPE_DSV, D3D12_DRAWS_TARGETS * 2u) ||
        !d3d12_buffers_create(&draws->buffers, &draws->device) ||
        !d3d12_layers_create(&draws->layers) ||
        !d3d12_counting_create(&draws->counting, &draws->device) ||
        !d3d12_planes_create(&draws->planes, &draws->device) ||
        !d3d12_untile_create(&draws->untile, &draws->device) ||
        !d3d12_remake_create(&draws->remake, &draws->device) ||
        !d3d12_landing_create(&draws->landing, &draws->device, &draws->buffers, NULL) ||
        !d3d12_draws_signature_create(draws, D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, 12u,
                                      &draws->dispatch_signature) ||
        !d3d12_draws_signature_create(draws, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, 16u,
                                      &draws->draw_signature) ||
        !d3d12_draws_signature_create(draws, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, D3D12_REMAKE_STRIDE,
                                      &draws->remade_signature) ||
        !d3d12_draws_signature_create(draws, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 20u,
                                      &draws->indexed_signature) ||
        !d3d12_pipeline_cache_init(&draws->pipelines) ||
        !d3d12_pipeline_maker_start(&draws->maker, &draws->device) ||
        !d3d12_passes_create(&draws->passes) || !d3d12_draws_show_create(draws)) {
        d3d12_draws_destroy(draws);
        return 0;
    }
    memset(&no_target, 0, sizeof(no_target));
    no_target.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    no_target.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    draws->no_target_view = d3d12_descriptor_pool_take(&draws->colour_views);
    ID3D12Device_CreateRenderTargetView(
        draws->device.device, NULL, &no_target,
        d3d12_descriptor_pool_handle(&draws->colour_views, draws->no_target_view));
    return 1;
}

void d3d12_draws_keep(d3d12_draws_t* draws, const d3d12_kept_host_t* host,
                      d3d12_kept_counts_t* counts) {
    d3d12_pipeline_maker_keep(&draws->maker, host);
    d3d12_kept_load(&draws->pipelines, &draws->maker, host, &draws->passes, counts);
}

/* The first target from number @from on that has a layer at @address, or its stencil; target_count
 * for none. Every texture of every draw asks. */
static uint32_t d3d12_draws_next_at(d3d12_draws_t* draws, uint64_t address, uint32_t from) {
    return d3d12_places_next(&draws->places, draws->target_count, address, from);
}

/* Where the target is was set, or changed */
static void d3d12_draws_target_placed(d3d12_draws_t* draws, const d3d12_drawn_target_t* target) {
    d3d12_places_set(&draws->places, (uint32_t)(target - draws->targets), target->address,
                     target->layers, target->layer_bytes, target->stencil_address);
}

static void d3d12_draws_target_stencil(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                       uint64_t address) {
    if (target->stencil_address != address) {
        target->stencil_address = address;
        draws->targets_version++;
        d3d12_draws_target_placed(draws, target);
    }
}

/* The same of the targets that have memory under them */
static void d3d12_draws_targets_told(d3d12_draws_t* draws, uint64_t address, uint64_t size,
                                     int is_gone) {
    const uint64_t last = size > ~(uint64_t)0 - address ? ~(uint64_t)0 : address + size - 1u;
    const uint64_t first_page = address / D3D12_DRAWS_PAGE;
    const d3d12_places_t* const places = &draws->places;
    uint32_t i;
    for (i = 0; (i = d3d12_lookup_next(places->memory_begins, places->memory_ends,
                                       draws->target_count, first_page * D3D12_DRAWS_PAGE,
                                       last | (D3D12_DRAWS_PAGE - 1u), i)) < draws->target_count;
         i++) {
        d3d12_texture_t* const memory = &draws->targets[i].memory;
        const uint64_t begin = memory->desc.address;
        const uint64_t end = begin + memory->desc.bytes;
        if (memory->is_dirty) {
            continue;
        }
        draws->targets_pending = 1;
        if (begin > last || end <= address) {
            memory->is_doubtful = 1; /* in a page it shares */
        } else {
            memory->is_dirty = 1;
            if (!is_gone) {
                d3d12_textures_unwatch(&draws->textures, begin, end);
            }
        }
    }
}

/* The game wrote memory that is watched, or it is another's: textures and buffers both watch */
static void d3d12_draws_memory_told(void* ctx, uint64_t address, uint64_t size, int is_gone) {
    d3d12_draws_t* const draws = (d3d12_draws_t*)ctx;
    d3d12_draws_targets_told(draws, address, size, is_gone);
    if (is_gone) {
        d3d12_buffers_gone(&draws->buffers, address, size);
        d3d12_still_written(&draws->still, address, size);
    } else {
        d3d12_buffers_written(&draws->buffers, address, size);
        d3d12_still_written(&draws->still, address, size);
    }
}

/* A picture whose memory shaders wrote as a buffer is untiled from that buffer, by the GPU: 1. Of
 * several layers those @only has a bit for, or all of them (NULL).
 * 0: they did not, or it is not one the GPU untiles; -1 with *@needs_submit. */
static int d3d12_draws_untile_buffer(d3d12_draws_t* draws, d3d12_texture_t* texture,
                                     const uint32_t* only, int* needs_submit) {
    const d3d12_texture_desc_t* const desc = &texture->desc;
    const uint32_t layers = desc->image.dimensions == 3 ? 1u : desc->image.depth_or_layers;
    d3d12_kernel_batch_t batch;
    d3d12_buffer_t* buffer;
    uint32_t part;
    int any;
    *needs_submit = 0;
    if (!d3d12_buffers_gpu_wrote(&draws->buffers, desc->address, desc->bytes)) {
        texture->looked_at = draws->draw_count;
        return 0;
    }
    /* What the game wrote since is brought there too: the buffer has it all */
    buffer = d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                               desc->address, desc->bytes, D3D12_BUFFERS_READ, needs_submit);
    if (!buffer) {
        return *needs_submit ? -1 : 0;
    }
    if (!d3d12_textures_image(&draws->textures, &draws->device, texture)) {
        return 0;
    }
    batch.device = &draws->device;
    batch.list = draws->list;
    batch.stream = &draws->stream;
    batch.descriptors = &draws->descriptors;
    batch.buffers = &draws->buffers;
    draws->pipeline = NULL; /* not set after this */
    texture->used_batch = draws->textures.batch;
    if (!texture->is_untiling) {
        texture->is_untiling = 1;
        texture->next_part = 0;
    }
    any = texture->next_part != 0;
    for (part = texture->next_part; part < desc->image.mip_count * layers; part++) {
        const uint32_t layer = part / desc->image.mip_count;
        if (only && !(only[layer / 32u] >> (layer % 32u) & 1u)) {
            continue;
        }
        if (!d3d12_untile_level(&draws->untile, &batch, desc, &texture->image, buffer,
                                part % desc->image.mip_count, layer, needs_submit)) {
            if (*needs_submit) {
                texture->next_part = part; /* from there on in the next batch */
                return -1;
            }
            break;
        }
        any = 1;
    }
    texture->is_untiling = 0;
    texture->looked_at = draws->draw_count;
    if (!any) {
        return 0;
    }
    d3d12_textures_filled(&draws->textures, texture);
    return 1;
}

/* d3d12_textures_t's fill: the same for a texture. The first of a draw's looks at it does it
 * (d3d12_draws_gather), before anything of the draw is set. */
static int d3d12_draws_fill_texture(void* ctx, d3d12_texture_t* texture, int* needs_submit) {
    d3d12_draws_t* const draws = (d3d12_draws_t*)ctx;
    const d3d12_texture_desc_t* const desc = &texture->desc;
    const uint32_t looked_at = texture->looked_at;
    int filled;
    if (draws->buffers.count == 0 || !draws->may_untile || looked_at == draws->draw_count) {
        return 0;
    }
    if (!texture->is_dirty &&
        !d3d12_buffers_written_since(&draws->buffers, desc->address, desc->bytes, looked_at)) {
        texture->looked_at = draws->draw_count;
        return 0;
    }
    filled = d3d12_draws_untile_buffer(draws, texture, NULL, needs_submit);
    if (filled == 0 && texture->image.resource &&
        d3d12_buffers_gpu_wrote(&draws->buffers, desc->address, desc->bytes)) {
        /* Not one the GPU untiles: as the CPU has it */
        texture->is_dirty = 1;
    }
    return filled;
}

/* --- Textures read before the batch --- */

/* Smaller ones the CPU is through with sooner than a dispatch is set up; larger ones there is
 * no room for */
#define D3D12_DRAWS_UNTILE_LEAST (32u * 1024u)
#define D3D12_DRAWS_UNTILE_MOST (24u * 1024u * 1024u)

static ID3D12GraphicsCommandList* d3d12_draws_before(void* ctx) {
    return d3d12_commands_before(&((d3d12_draws_t*)ctx)->commands);
}

/* d3d12_textures_t's untile: the texture as the game has it is copied to the GPU, once for all of
 * its levels, and put in rows there */
static int d3d12_draws_untile_texture(void* ctx, d3d12_texture_t* texture,
                                      ID3D12GraphicsCommandList* list, const uint8_t* memory,
                                      uint32_t mip, uint32_t layer, int* needs_submit) {
    d3d12_draws_t* const draws = (d3d12_draws_t*)ctx;
    const d3d12_texture_desc_t* const desc = &texture->desc;
    d3d12_buffer_t* const raw = &draws->raw_tiles.scratch;
    d3d12_image_upload_t rows;
    d3d12_kernel_batch_t batch;
    /* Of one that is too large the layers are copied one by one */
    const int is_apart = desc->bytes > draws->untile_most && desc->image.mip_count == 1 &&
                         desc->image.dimensions == 2 && desc->levels[0].layer_bytes != 0;
    const uint32_t bytes = is_apart ? desc->levels[0].layer_bytes : desc->bytes;
    const uint64_t first = is_apart ? (uint64_t)layer * bytes : 0u;
    if (desc->bytes < D3D12_DRAWS_UNTILE_LEAST || bytes > draws->untile_most ||
        first + bytes > desc->bytes || !raw->resource ||
        d3d12_image_upload_layout(&texture->image, &draws->device, mip, layer, &rows) == 0 ||
        !d3d12_buffers_has_room(&draws->rows, &draws->device,
                                (uint64_t)rows.row_pitch * rows.row_count * rows.slice_count,
                                D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT)) {
        return 0;
    }
    if (draws->raw_batch != draws->textures.batch || draws->raw_serial != texture->serial ||
        draws->raw_upload != draws->textures.uploads || draws->raw_first != first) {
        uint64_t from = 0;
        uint64_t at = 0;
        void* room;
        if (!d3d12_buffers_has_room(&draws->raw_tiles, &draws->device, bytes, 256u)) {
            return 0;
        }
        room = d3d12_stream_buffer_take(&draws->stream, &draws->device, bytes, 16u, &from,
                                        needs_submit);
        if (!room) {
            return *needs_submit ? -1 : 0;
        }
        if (!d3d12_buffers_room(&draws->raw_tiles, &draws->device, bytes, 256u, &at,
                                needs_submit)) {
            return *needs_submit ? -1 : 0;
        }
        memcpy(room, memory + first, bytes);
        d3d12_buffers_transition(raw, list, D3D12_RESOURCE_STATE_COPY_DEST);
        ID3D12GraphicsCommandList_CopyBufferRegion(list, raw->resource, at, draws->stream.resource,
                                                   from, bytes);
        /* The buffer is as if it lay where the texture then does in it */
        raw->begin = desc->address + first - at;
        raw->end = raw->begin + D3D12_BUFFERS_SCRATCH_BYTES;
        draws->raw_batch = draws->textures.batch;
        draws->raw_serial = texture->serial;
        draws->raw_upload = draws->textures.uploads;
        draws->raw_first = first;
    }
    if (draws->heaps_batch != draws->textures.batch + 1u) {
        ID3D12DescriptorHeap* heaps[2];
        heaps[0] = draws->descriptors.heap;
        heaps[1] = draws->samplers.heap;
        ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 2, heaps);
        draws->heaps_batch = draws->textures.batch + 1u;
    }
    batch.device = &draws->device;
    batch.list = list;
    batch.stream = &draws->stream;
    batch.descriptors = &draws->descriptors;
    batch.buffers = &draws->rows;
    if (!d3d12_untile_level(&draws->untile, &batch, desc, &texture->image, raw, mip, layer,
                            needs_submit)) {
        return *needs_submit ? -1 : 0;
    }
    return 1;
}

static uint64_t d3d12_draws_still_bytes(uint64_t memory) {
    const uint64_t bytes = memory / 16u & ~(uint64_t)0xffff;
    if (bytes < D3D12_DRAWS_STILL_LEAST) {
        return D3D12_DRAWS_STILL_LEAST;
    }
    return bytes < D3D12_DRAWS_STILL_MOST ? bytes : D3D12_DRAWS_STILL_MOST;
}

int d3d12_draws_textures(d3d12_draws_t* draws, const d3d12_textures_host_t* host) {
    /* Half of what the system leaves the program: targets and the frontend want theirs */
    const uint64_t memory = d3d12_device_memory(&draws->device);
    if (!d3d12_textures_create(&draws->textures, &draws->device, host,
                               memory ? memory / 2u : D3D12_DRAWS_TEXTURE_BYTES)) {
        return 0;
    }
    draws->textures.tell = d3d12_draws_memory_told;
    draws->textures.tell_ctx = draws;
    draws->textures.fill = d3d12_draws_fill_texture;
    draws->textures.fill_ctx = draws;
    draws->textures.before = d3d12_draws_before;
    draws->textures.before_ctx = draws;
    /* The CPU puts them in rows where there is no room for this */
    if (d3d12_buffers_create(&draws->raw_tiles, &draws->device) &&
        d3d12_buffers_create(&draws->rows, &draws->device)) {
        draws->textures.untile = d3d12_draws_untile_texture;
    }
    draws->raw_batch = ~0u;
    draws->untile_most = D3D12_DRAWS_UNTILE_MOST;
    draws->buffers.host = host;
    /* Without it everything read is copied each time */
    d3d12_still_create(&draws->still, &draws->device, host, d3d12_draws_still_bytes(memory));
    return 1;
}

void d3d12_draws_destroy(d3d12_draws_t* draws) {
    uint32_t i;
    if (!draws->device.device) {
        return;
    }
    d3d12_draws_submit(draws);
    d3d12_device_wait(&draws->device, draws->device.fence_submitted);
    d3d12_counting_destroy(&draws->counting);
    d3d12_results_destroy(&draws->brought);
    d3d12_pipeline_maker_stop(&draws->maker);
    d3d12_pipeline_cache_destroy(&draws->pipelines);
    d3d12_pipeline_destroy(&draws->show_pipeline);
    d3d12_passes_destroy(&draws->passes);
    for (i = 0; i < draws->target_count; i++) {
        d3d12_image_destroy(&draws->targets[i].image);
        d3d12_image_destroy(&draws->targets[i].single);
    }
    free(draws->targets);
    if (draws->textures.host) {
        d3d12_textures_destroy(&draws->textures);
    }
    if (draws->dispatch_signature) {
        ID3D12CommandSignature_Release(draws->dispatch_signature);
    }
    if (draws->draw_signature) {
        ID3D12CommandSignature_Release(draws->draw_signature);
    }
    if (draws->indexed_signature) {
        ID3D12CommandSignature_Release(draws->indexed_signature);
    }
    if (draws->remade_signature) {
        ID3D12CommandSignature_Release(draws->remade_signature);
    }
    d3d12_motion_destroy(&draws->motion);
    d3d12_landing_destroy(&draws->landing);
    d3d12_layers_destroy(&draws->layers);
    d3d12_planes_destroy(&draws->planes);
    d3d12_untile_destroy(&draws->untile);
    d3d12_remake_destroy(&draws->remake);
    d3d12_buffers_destroy(&draws->buffers);
    d3d12_buffers_destroy(&draws->raw_tiles);
    d3d12_buffers_destroy(&draws->rows);
    d3d12_still_destroy(&draws->still);
    d3d12_descriptor_pool_destroy(&draws->depth_views);
    d3d12_descriptor_pool_destroy(&draws->colour_views);
    d3d12_sampler_tables_destroy(&draws->samplers);
    d3d12_stage_tables_destroy(&draws->stage_tables);
    d3d12_descriptor_ring_destroy(&draws->descriptors);
    d3d12_stream_buffer_destroy(&draws->stream);
    d3d12_commands_destroy(&draws->commands);
    d3d12_device_destroy(&draws->device);
    memset(draws, 0, sizeof(*draws));
}

/* --- The list --- */

/* Nothing of a draw is set on the list any more */
static void d3d12_draws_unset(d3d12_draws_t* draws) {
    d3d12_draw_state_invalidate(&draws->state);
    draws->pipeline = NULL;
    draws->bound_any = 0;
}

static ID3D12GraphicsCommandList* d3d12_draws_begin(d3d12_draws_t* draws) {
    ID3D12DescriptorHeap* heaps[2];
    if (draws->list) {
        return draws->list;
    }
    draws->list = d3d12_commands_begin(&draws->commands, &draws->device);
    if (!draws->list) {
        return NULL;
    }
    heaps[0] = draws->descriptors.heap;
    heaps[1] = draws->samplers.heap;
    ID3D12GraphicsCommandList_SetDescriptorHeaps(draws->list, 2, heaps);
    d3d12_draws_unset(draws);
    return draws->list;
}

ID3D12GraphicsCommandList* d3d12_draws_list(d3d12_draws_t* draws) {
    ID3D12GraphicsCommandList* const list = d3d12_draws_begin(draws);
    d3d12_draws_unset(draws);
    return list;
}

/* Something to be said: the first of a few, until it has been */
static void d3d12_draws_say(d3d12_draws_t* draws, const char* what, HRESULT result, uint64_t first,
                            uint64_t second) {
    if (draws->trouble[0] != 0 || draws->trouble_count >= D3D12_DRAWS_TROUBLES) {
        return;
    }
    draws->trouble_count++;
    sprintf(draws->trouble, "%s (0x%08lx), frame %lu, shaders 0x%lx%08lx 0x%lx%08lx", what,
            (unsigned long)result & 0xffffffffu, (unsigned long)draws->frame,
            (unsigned long)(first >> 32), (unsigned long)(first & 0xffffffffu),
            (unsigned long)(second >> 32), (unsigned long)(second & 0xffffffffu));
}

int d3d12_draws_trouble(d3d12_draws_t* draws, char* text, size_t size) {
    if (draws->trouble[0] == 0 || size < sizeof(draws->trouble)) {
        return 0;
    }
    memcpy(text, draws->trouble, sizeof(draws->trouble));
    draws->trouble[0] = 0;
    return 1;
}

/* A draw or dispatch that was noted, as text at @text; returns how much */
static size_t d3d12_draws_work_text(const d3d12_draws_work_note_t* note, char* text) {
    if (note->work_kind & D3D12_DRAWS_WORK_COMPUTE) {
        return (size_t)sprintf(text, "a dispatch of %ux%ux%u groups%s, shader 0x%016llx",
                               (unsigned)note->amounts[0], (unsigned)note->amounts[1],
                               (unsigned)note->amounts[2],
                               note->work_kind & D3D12_DRAWS_WORK_ARGUMENTS ? " (in memory)" : "",
                               (unsigned long long)note->shaders[0]);
    }
    if (note->work_kind & D3D12_DRAWS_WORK_ARGUMENTS) {
        return (size_t)sprintf(
            text,
            "up to %u %sdraws with their numbers in memory%s, into %u targets of %ux%u, shaders "
            "0x%016llx 0x%016llx",
            (unsigned)note->amounts[2],
            note->work_kind & D3D12_DRAWS_WORK_INDEXED ? "indexed " : "",
            note->work_kind & D3D12_DRAWS_WORK_REMADE ? " (made anew)" : "",
            (unsigned)note->target_count, (unsigned)note->target_width,
            (unsigned)note->target_height, (unsigned long long)note->shaders[0],
            (unsigned long long)note->shaders[1]);
    }
    return (size_t)sprintf(
        text,
        "a draw of %u %s by %u instances, into %u targets of %ux%u, shaders 0x%016llx 0x%016llx",
        (unsigned)note->amounts[0],
        note->work_kind & D3D12_DRAWS_WORK_INDEXED ? "indices" : "vertices",
        (unsigned)note->amounts[1], (unsigned)note->target_count, (unsigned)note->target_width,
        (unsigned)note->target_height, (unsigned long long)note->shaders[0],
        (unsigned long long)note->shaders[1]);
}

/* The note of draw or dispatch @number, NULL when it is no longer kept */
static const d3d12_draws_work_note_t* d3d12_draws_work_of(const d3d12_draws_t* draws,
                                                          uint32_t number) {
    if (draws->work_count - number - 1u >= D3D12_DRAWS_WORK_NOTES) {
        return NULL;
    }
    return &draws->work_notes[number % D3D12_DRAWS_WORK_NOTES];
}

/* What the largest of a batch's draws and dispatches were, as text: 0 when none is kept */
static int d3d12_draws_batch_largest(const d3d12_draws_t* draws,
                                     const d3d12_draws_batch_note_t* batch, char* text) {
    const d3d12_draws_work_note_t* draw = NULL;
    const d3d12_draws_work_note_t* dispatch = NULL;
    const d3d12_draws_work_note_t* arguments = NULL;
    uint64_t draw_size = 0;
    uint64_t dispatch_size = 0;
    uint32_t arguments_count = 0;
    size_t at;
    uint32_t i;
    for (i = 0; i < batch->work_count; i++) {
        const d3d12_draws_work_note_t* const note =
            d3d12_draws_work_of(draws, batch->first_work + i);
        uint64_t size;
        if (!note) {
            continue;
        }
        if (note->work_kind & D3D12_DRAWS_WORK_COMPUTE) {
            size = (uint64_t)note->amounts[0] * note->amounts[1] * note->amounts[2] + 1u;
            if (size > dispatch_size) {
                dispatch_size = size;
                dispatch = note;
            }
        } else if (note->work_kind & D3D12_DRAWS_WORK_ARGUMENTS) {
            arguments_count++;
            if (!arguments || note->amounts[2] > arguments->amounts[2]) {
                arguments = note;
            }
        } else {
            size = (uint64_t)note->amounts[0] * note->amounts[1] + 1u;
            if (size > draw_size) {
                draw_size = size;
                draw = note;
            }
        }
    }
    if (!draw && !dispatch && !arguments) {
        return 0;
    }
    at = (size_t)sprintf(text, "Of that batch of frame %u, the largest: ", (unsigned)batch->frame);
    if (draw) {
        at += d3d12_draws_work_text(draw, text + at);
    }
    if (arguments) {
        at += (size_t)sprintf(text + at, "%s%u with numbers in memory, the most ", draw ? "; " : "",
                              (unsigned)arguments_count);
        at += d3d12_draws_work_text(arguments, text + at);
    }
    if (dispatch) {
        at += (size_t)sprintf(text + at, "%s", draw || arguments ? "; " : "");
        at += d3d12_draws_work_text(dispatch, text + at);
    }
    return 1;
}

int d3d12_draws_lost_where(d3d12_draws_t* draws, char* text, size_t size) {
    if (draws->lost_line == 0 || size < sizeof(draws->lost_where)) {
        return 0;
    }
    if (draws->lost_line == 1) {
        draws->lost_line = 2;
        if (draws->lost_where[0] != 0) {
            memcpy(text, draws->lost_where, sizeof(draws->lost_where));
            draws->lost_where[0] = 0;
            return 1;
        }
    }
    if (draws->lost_memory[1] != 0) {
        sprintf(text,
                "When it was lost the program had %lu MiB of the adapter's memory in use, of the "
                "%lu MiB the system leaves it",
                (unsigned long)(draws->lost_memory[0] >> 20),
                (unsigned long)(draws->lost_memory[1] >> 20));
        draws->lost_memory[0] = draws->lost_memory[1] = 0;
        return 1;
    }
    /* The batches the GPU was not seen done with, the oldest first: it stopped in one of them,
     * most likely the first. Two lines each: what it was, and the largest of what was in it. */
    while (draws->lost_line - 2u < 2u * D3D12_DRAWS_BATCH_NOTES) {
        const uint32_t line = draws->lost_line - 2u;
        const d3d12_draws_batch_note_t* const note =
            &draws->batch_notes[(draws->batch_note_count + line / 2u) % D3D12_DRAWS_BATCH_NOTES];
        draws->lost_line++;
        if (note->mark == 0 || note->mark <= draws->device.fence_seen) {
            continue;
        }
        if (line & 1u) {
            if (d3d12_draws_batch_largest(draws, note, text)) {
                return 1;
            }
            continue;
        }
        sprintf(
            text,
            "The GPU was not seen done with a batch of frame %u: %u draws and dispatches (%u "
            "dispatches), %u slices of volumes copied as they are and %u through a buffer, "
            "from shaders 0x%016llx 0x%016llx to 0x%016llx 0x%016llx",
            (unsigned)note->frame, (unsigned)note->work_count, (unsigned)note->dispatch_count,
            (unsigned)note->slices_direct, (unsigned)note->slices_through,
            (unsigned long long)note->first_shaders[0], (unsigned long long)note->first_shaders[1],
            (unsigned long long)note->last_shaders[0], (unsigned long long)note->last_shaders[1]);
        return 1;
    }
    /* And what the device's record has the lists stopped at or just after */
    while (draws->lost_line - 2u - 2u * D3D12_DRAWS_BATCH_NOTES < draws->lost_work_count) {
        const uint32_t number =
            draws->lost_works[draws->lost_line - 2u - 2u * D3D12_DRAWS_BATCH_NOTES];
        const d3d12_draws_work_note_t* const note = d3d12_draws_work_of(draws, number);
        draws->lost_line++;
        if (note) {
            const size_t at =
                (size_t)sprintf(text, "A list stopped at or after number %u: ", (unsigned)number);
            d3d12_draws_work_text(note, text + at);
            return 1;
        }
    }
    draws->lost_line = 0;
    draws->lost_work_count = 0;
    return 0;
}

/* A draw or dispatch goes into the batch being recorded, and is kept under its number, which
 * is returned */
static uint32_t d3d12_draws_batch_work(d3d12_draws_t* draws, const d3d12_draws_work_note_t* work) {
    d3d12_draws_batch_note_t* const now = &draws->batch_now;
    const uint32_t number = draws->work_count++;
    if (now->work_count == 0) {
        now->first_shaders[0] = work->shaders[0];
        now->first_shaders[1] = work->shaders[1];
        now->frame = draws->frame;
        now->first_work = number;
    }
    now->last_shaders[0] = work->shaders[0];
    now->last_shaders[1] = work->shaders[1];
    now->work_count++;
    now->dispatch_count += (work->work_kind & D3D12_DRAWS_WORK_COMPUTE) != 0;
    draws->work_notes[number % D3D12_DRAWS_WORK_NOTES] = *work;
    return number;
}

int d3d12_draws_said(d3d12_draws_t* draws, char* text, size_t size) {
    return d3d12_device_said(&draws->device, text, size);
}

/* A list was refused, and what it was to copy is not there: all of it is read again */
static void d3d12_draws_list_refused(d3d12_draws_t* draws) {
    draws->refused_seen = draws->commands.refused_lists;
    if (!draws->is_apart) {
        d3d12_draws_say(draws, "The device refused a list of draws: they go one by one for a while",
                        draws->commands.refused_result, 0, 0);
        draws->is_apart = 1;
    }
    draws->apart_until = draws->frame + D3D12_DRAWS_APART_FRAMES;
    if (draws->textures.host) {
        retro_atomic_store_release_int(&draws->textures.writes_lost, 1);
    }
}

/* After a draw or dispatch, when the device is lost or each has a batch of its own */
static void d3d12_draws_check(d3d12_draws_t* draws, const d3d12_pipeline_key_t* key, int is_compute,
                              uint64_t first, uint64_t second) {
    const uint32_t refused = draws->commands.refused_lists;
    if (draws->device.is_lost) {
        if (!draws->told_lost) {
            draws->told_lost = 1;
            draws->trouble[0] = 0;
            d3d12_draws_say(draws, "The device is lost", d3d12_device_lost_reason(&draws->device),
                            first, second);
            if (!d3d12_device_lost_where(&draws->device, draws->lost_where,
                                         sizeof(draws->lost_where), draws->lost_works,
                                         &draws->lost_work_count)) {
                draws->lost_where[0] = 0;
            }
            draws->lost_line = 1;
            (void)d3d12_device_memory_in_use(&draws->device, &draws->lost_memory[0],
                                             &draws->lost_memory[1]);
        }
        return;
    }
    if (!draws->list) {
        return;
    }
    d3d12_draws_submit(draws);
    if (draws->commands.refused_lists != refused) {
        d3d12_pipeline_cache_entry_t* entry;
        d3d12_pipeline_key_t reduced;
        memcpy(&reduced, key, sizeof(reduced));
        if (!is_compute) {
            d3d12_pipeline_key_reduce(&reduced); /* as d3d12_draws_find_pipeline has it filed */
        }
        entry = d3d12_pipeline_cache_find(
            &draws->pipelines, &reduced, d3d12_pipeline_key_hash(&reduced, is_compute), is_compute);
        draws->trouble[0] = 0;
        d3d12_draws_say(draws,
                        is_compute ? "The device refused a dispatch" : "The device refused a draw",
                        draws->commands.refused_result, first, second);
        if (entry && entry->refusals < D3D12_DRAWS_REFUSALS) {
            entry->refusals++;
        }
    }
}

uint64_t d3d12_draws_submit(d3d12_draws_t* draws) {
    uint64_t mark;
    uint32_t i;
    if (!draws->list) {
        return draws->device.fence_submitted;
    }
    /* What the GPU has copied out by now lands; and what the game has lately wanted is copied
     * out of what this batch wrote, for it to find when it comes */
    d3d12_landing_land(&draws->landing, &draws->device);
    if (d3d12_landing_ahead(&draws->landing, draws->list)) {
        draws->draw_count++; /* what is written from here on is written after */
        draws->buffers.now = draws->draw_count;
    }
    d3d12_still_finish(&draws->still, &draws->commands);
    d3d12_counting_finish(&draws->counting, draws->list);
    mark = d3d12_commands_submit(&draws->commands, &draws->device);
    draws->list = NULL;
    draws->batch_now.mark = mark;
    draws->batch_notes[draws->batch_note_count++ % D3D12_DRAWS_BATCH_NOTES] = draws->batch_now;
    memset(&draws->batch_now, 0, sizeof(draws->batch_now));
    d3d12_counting_commit(&draws->counting, mark,
                          draws->commands.refused_lists != draws->refused_seen);
    draws->motion.list_state = D3D12_MOTION_LIST_NOTHING;
    d3d12_landing_commit(&draws->landing, mark);
    d3d12_stream_buffer_commit(&draws->stream, mark);
    d3d12_descriptor_ring_commit(&draws->descriptors, mark);
    d3d12_textures_commit(&draws->textures, mark);
    d3d12_buffers_commit(&draws->buffers, mark);
    if (draws->textures.untile) {
        d3d12_buffers_commit(&draws->raw_tiles, mark);
        d3d12_buffers_commit(&draws->rows, mark);
    }
    d3d12_still_commit(&draws->still, mark);
    if (draws->commands.refused_lists != draws->refused_seen) {
        d3d12_draws_list_refused(draws);
    }
    for (i = 0; i < draws->target_count; i++) {
        if (draws->targets[i].last_mark == 0) {
            draws->targets[i].last_mark = mark;
        }
    }
    return mark;
}

/* --- Targets --- */

/* Whether @format is one of whole numbers: the texel's bits as they are */
static int d3d12_draws_is_whole(uint16_t format) {
    switch (format) {
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SINT:
    case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_R10G10B10A2_UINT:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return 1;
    default:
        return 0;
    }
}

/* Whether @format is one of blocks of 4 by 4 texels */
static int d3d12_draws_is_blocks(uint16_t format) {
    return (format >= DXGI_FORMAT_BC1_TYPELESS && format <= DXGI_FORMAT_BC5_SNORM) ||
           (format >= DXGI_FORMAT_BC6H_TYPELESS && format <= DXGI_FORMAT_BC7_UNORM_SRGB);
}

/* Whether a target of @format is made so that it can be looked at under another number format
 * of its family. The ones games do that with: a typeless resource can cost the GPU its
 * compression. */
static int d3d12_draws_is_mutable(uint16_t format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R32_FLOAT:
        return 1;
    default:
        /* What a shader puts in place as whole numbers is looked at as what it is */
        return d3d12_draws_is_whole(format);
    }
}

/* The format whose numbers are those @format stores, without the sRGB curve */
static uint16_t d3d12_draws_plain_format(uint16_t format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
        return format;
    }
}

/* The image is let go once the GPU is done with it. Its views can be used again at once: they
 * were read when they were recorded. */
static void d3d12_draws_let_go(d3d12_draws_t* draws, d3d12_image_t* image) {
    if (!d3d12_buffers_retire(&draws->buffers, image->resource)) {
        /* More of them than there is room to remember: as it was before they were */
        d3d12_device_wait(&draws->device, d3d12_draws_submit(draws));
        ID3D12Resource_Release(image->resource);
    }
    memset(image, 0, sizeof(*image));
}

/* --- A frame drawn smaller than the game takes it to be --- */

static int d3d12_draws_is_smaller(const d3d12_drawn_target_t* target) {
    return target->image.desc.width != target->width;
}

/* The size a target of the game's is made at: the frame's own, and its height rounded up as the
 * console does, smaller */
static void d3d12_draws_host_size(const d3d12_draws_t* draws, uint32_t width, uint32_t height,
                                  uint32_t* host_width, uint32_t* host_height) {
    *host_width = width;
    *host_height = height;
    if (draws->render_width != 0 && width == draws->frame_width && height >= draws->frame_height &&
        height < draws->frame_height + 64u) {
        const uint32_t scaled =
            (uint32_t)((uint64_t)height * draws->render_width / draws->frame_width);
        *host_width = draws->render_width;
        *host_height = scaled ? scaled : 1u;
    }
}

static void d3d12_draws_target_drop(d3d12_draws_t* draws, uint32_t number) {
    d3d12_drawn_target_t* const target = &draws->targets[number];
    d3d12_descriptor_pool_give_back(
        (target->image.desc.usage & D3D12_IMAGE_DEPTH) ? &draws->depth_views : &draws->colour_views,
        target->view);
    if (target->image.desc.usage & D3D12_IMAGE_DEPTH) {
        d3d12_descriptor_pool_give_back(&draws->depth_views, target->view_read_only);
    }
    d3d12_draws_let_go(draws, &target->image);
    if (target->single.resource) {
        d3d12_draws_let_go(draws, &target->single);
    }
    draws->bound_any = 0; /* another target can have its view's place */
    draws->targets_layered -= target->layers > 1u;
    draws->targets_version++;
    d3d12_places_drop(&draws->places, number, draws->target_count);
    draws->target_count--;
    if (number != draws->target_count) {
        *target = draws->targets[draws->target_count];
    }
    memset(&draws->targets[draws->target_count], 0, sizeof(*target));
}

/* Room for all the targets a draw can have, before any is looked for: the ones drawn into
 * longest ago go. It moves targets about. */
static void d3d12_draws_target_room(d3d12_draws_t* draws) {
    while (draws->target_count > D3D12_DRAWS_TARGETS - (D3D12_PIPELINE_TARGETS + 1u)) {
        uint32_t oldest = 0;
        uint32_t i;
        for (i = 1; i < draws->target_count; i++) {
            if (draws->frame - draws->targets[i].used_frame >
                draws->frame - draws->targets[oldest].used_frame) {
                oldest = i;
            }
        }
        d3d12_draws_target_drop(draws, oldest);
    }
}

/* The target is made one that shaders can write too, with what it holds. Returns 0 if the device
 * makes no such image. */
static int d3d12_draws_target_written(d3d12_draws_t* draws, d3d12_drawn_target_t* target) {
    d3d12_image_desc_t desc = target->image.desc;
    d3d12_image_view_desc_t view;
    d3d12_image_t made;
    if (desc.usage & D3D12_IMAGE_WRITTEN) {
        return 1;
    }
    desc.usage |= D3D12_IMAGE_WRITTEN;
    if (!d3d12_image_create(&made, &draws->device, &desc)) {
        return 0;
    }
    d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d12_image_transition(&made, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyResource(draws->list, made.resource, target->image.resource);
    d3d12_draws_let_go(draws, &target->image);
    target->image = made;
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = 1;
    view.layer_count = 1;
    d3d12_image_view_target(&target->image, &draws->device, &view,
                            d3d12_descriptor_pool_handle(&draws->colour_views, target->view));
    draws->bound_any = 0;
    return 1;
}

/* --- The memory under a target --- */

/* All of the target is as it is to be: what memory has there is not wanted, until something is
 * written there from here on */
static void d3d12_draws_target_settle(d3d12_draws_t* draws, d3d12_drawn_target_t* target) {
    target->is_new = 0;
    target->memory_buffer = 0;
    memset(target->buffer_layers, 0, sizeof(target->buffer_layers));
    if (target->memory.desc.bytes != 0) {
        target->memory.is_untiling = 0;
        target->memory.looked_at = draws->draw_count;
        d3d12_textures_filled(&draws->textures, &target->memory);
    }
}

/* @desc is how memory has the target's picture, if it is that */
static void d3d12_draws_target_lies(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                    const d3d12_texture_desc_t* desc) {
    d3d12_texture_t* const memory = &target->memory;
    d3d12_image_upload_t rows;
    if (desc->bytes != 0 && (target->image.desc.usage & D3D12_IMAGE_DEPTH)) {
        /* Where it is, whether or not it can be read */
        target->memory_address = desc->address;
        target->memory_apart = desc->levels[0].layer_bytes;
    }
    /* (a layer of depth has its number in its target's address) */
    if (desc->bytes == 0 ||
        (desc->address != target->address && !(target->image.desc.usage & D3D12_IMAGE_DEPTH)) ||
        desc->image.dimensions != 2 || desc->is_block ||
        desc->image.depth_or_layers < target->layers ||
        (desc->image.depth_or_layers > 1u && desc->levels[0].layer_bytes == 0) ||
        desc->image.width != target->width || desc->image.height != target->height ||
        d3d12_image_upload_layout(&target->image, &draws->device, 0, 0, &rows) == 0 ||
        rows.row_bytes != target->image.desc.width * (desc->texel_bits / 8u)) {
        return;
    }
    memset(memory, 0, sizeof(*memory));
    memory->desc = *desc;
    memory->desc.image.mip_count = 1;
    if (desc->image.depth_or_layers != target->layers) {
        /* Not all that there are are drawn into at once */
        memory->desc.image.depth_or_layers = (uint16_t)target->layers;
        memory->desc.bytes = target->layers * desc->levels[0].layer_bytes;
    }
    memory->serial = ++draws->textures.next_serial;
    memory->is_dirty = 1;
    d3d12_places_set_memory(&draws->places, (uint32_t)(target - draws->targets),
                            memory->desc.address, memory->desc.bytes);
}

/* The host is asked how memory has the picture, once by each of the two ways there are */
static void d3d12_draws_target_ask(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                   const d3d12_draw_target_t* wanted) {
    const d3d12_textures_host_t* const host = draws->textures.host;
    const unsigned way = wanted->memory_words  ? D3D12_DRAWS_ASKED_WORDS
                         : wanted->memory_slot ? D3D12_DRAWS_ASKED_SLOT
                                               : 0u;
    d3d12_texture_desc_t desc;
    if (!host || (target->memory_asked & way) == way || target->memory.desc.bytes != 0 ||
        target->image.desc.sample_count > 1) {
        return;
    }
    target->memory_asked |= (uint8_t)way;
    memset(&desc, 0, sizeof(desc));
    if (wanted->memory_words
            ? host->describe(wanted->memory_words, &desc)
            : host->describe_target && host->describe_target(wanted->memory_slot, &desc)) {
        d3d12_draws_target_lies(draws, target, &desc);
        if (target->memory.desc.bytes != 0 && !target->is_new) {
            d3d12_draws_target_settle(draws, target); /* it was drawn into before this is known */
        }
    }
}

/* A shader, or the emulated GPU, wrote a buffer that begins at @address. One that begins
 * elsewhere and reaches over a target is not taken as writing it: games bind all they have. */
static void d3d12_draws_buffer_written(d3d12_draws_t* draws, uint64_t address, uint64_t size) {
    const d3d12_places_t* const places = &draws->places;
    uint32_t i;
    for (i = 0; i < draws->target_count; i++) {
        const uint64_t begin = places->memory_begins[i];
        const uint64_t end = places->memory_ends[i];
        d3d12_drawn_target_t* const target = &draws->targets[i];
        const d3d12_texture_desc_t* const desc = &target->memory.desc;
        uint32_t layer = 0;
        /* (what most of them are, without a look at the target) */
        if (end != 0 ? address - begin >= end - begin : address != places->begins[i]) {
            continue;
        }
        if (desc->bytes != 0 && address - desc->address < desc->bytes && target->layers > 1u) {
            /* From one of its layers on, as far as the buffer goes */
            const uint32_t on = (uint32_t)(address - desc->address);
            if (on % desc->levels[0].layer_bytes != 0) {
                continue;
            }
            layer = on / desc->levels[0].layer_bytes;
            while (layer < target->layers &&
                   (uint64_t)layer * desc->levels[0].layer_bytes < on + size) {
                target->buffer_layers[layer / 32u] |= 1u << (layer % 32u);
                layer++;
            }
        } else if (address != (desc->bytes != 0 ? desc->address : target->address)) {
            continue;
        }
        target->memory_buffer = 1;
        draws->targets_pending = 1;
    }
}

static uint32_t d3d12_draws_content(const d3d12_drawn_target_t* target);

/* Whether what is in memory is to be looked at before the target is used */
static int d3d12_draws_target_pending(const d3d12_drawn_target_t* target) {
    return target->is_new || target->memory_buffer || target->memory.is_dirty ||
           target->memory.is_doubtful;
}

/* Whether it has a stencil beside its depth */
static int d3d12_draws_has_stencil(const d3d12_drawn_target_t* target) {
    return (target->image.desc.usage & D3D12_IMAGE_DEPTH) &&
           liverpool_d3d12_stencil_view_format((DXGI_FORMAT)target->image.desc.format) !=
               DXGI_FORMAT_UNKNOWN;
}

/* @clears of a depth target (D3D12_CLEAR_FLAG_*), those it has, made @depth and nought */
static void d3d12_draws_depth_start(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                    uint32_t clears, float depth) {
    if (!d3d12_draws_has_stencil(target)) {
        clears &= ~(uint32_t)D3D12_CLEAR_FLAG_STENCIL;
    }
    if (clears != 0) {
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        ID3D12GraphicsCommandList_ClearDepthStencilView(
            draws->list, d3d12_descriptor_pool_handle(&draws->depth_views, target->view),
            (D3D12_CLEAR_FLAGS)clears, depth, 0, 0, NULL);
    }
}

/* Whether the device copies texels of one to the other as they are, of several samples too */
static int d3d12_draws_is_family(const d3d12_image_desc_t* one, const d3d12_image_desc_t* other) {
    const DXGI_FORMAT format = (one->usage & D3D12_IMAGE_DEPTH)
                                   ? liverpool_d3d12_depth_resource_format((DXGI_FORMAT)one->format)
                                   : liverpool_d3d12_typeless_format((DXGI_FORMAT)one->format);
    return format == ((other->usage & D3D12_IMAGE_DEPTH)
                          ? liverpool_d3d12_depth_resource_format((DXGI_FORMAT)other->format)
                          : liverpool_d3d12_typeless_format((DXGI_FORMAT)other->format));
}

/* Layer @from_part of @from (or level and layer: d3d12_image_subresource) copied into layer
 * @to_layer of @to, of its size, as many samples and as many bits a texel. Returns 0
 * when it can not be, or with *@needs_submit. Nothing of a draw is set on the list yet. */
static int d3d12_draws_copy_over(d3d12_draws_t* draws, d3d12_image_t* from, uint32_t from_part,
                                 d3d12_image_t* to, uint32_t to_layer, int* needs_submit) {
    *needs_submit = 0;
    if (d3d12_draws_is_family(&from->desc, &to->desc)) {
        /* (of depth with a stencil the depth: the stencil's memory is another) */
        D3D12_TEXTURE_COPY_LOCATION source;
        D3D12_TEXTURE_COPY_LOCATION at;
        memset(&source, 0, sizeof(source));
        source.pResource = from->resource;
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        source.SubresourceIndex = from_part;
        at = source;
        at.pResource = to->resource;
        at.SubresourceIndex = to_layer;
        d3d12_image_transition(from, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
        d3d12_image_transition(to, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
        ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &at, 0, 0, 0, &source, NULL);
        return 1;
    }
    {
        d3d12_kernel_batch_t batch;
        batch.device = &draws->device;
        batch.list = draws->list;
        batch.stream = &draws->stream;
        batch.descriptors = &draws->descriptors;
        batch.buffers = &draws->buffers;
        draws->pipeline = NULL; /* not set after this */
        return d3d12_planes_copy(&draws->planes, &batch, from, from_part, 0, to, 0, to_layer,
                                 needs_submit);
    }
}

/* A volume's slice and a layer of the same size, one copied to the other through the scratch
 * buffer: for a device that does not say it copies between the two as they are. @volume_part: the
 * volume's level. Returns 0 when it can not be, or with *@needs_submit. */
static int d3d12_draws_slice_through(d3d12_draws_t* draws, d3d12_image_t* volume,
                                     uint32_t volume_part, uint32_t slice, d3d12_image_t* layers,
                                     uint32_t layer, int is_to_volume, int* needs_submit) {
    d3d12_buffer_t* const scratch = &draws->buffers.scratch;
    D3D12_TEXTURE_COPY_LOCATION in_buffer;
    D3D12_TEXTURE_COPY_LOCATION in_volume;
    D3D12_TEXTURE_COPY_LOCATION in_layers;
    d3d12_image_upload_t rows;
    D3D12_BOX box;
    uint64_t at = 0;
    *needs_submit = 0;
    if (d3d12_image_upload_layout(layers, &draws->device, 0, layer, &rows) == 0 ||
        !d3d12_buffers_room(&draws->buffers, &draws->device,
                            (uint64_t)rows.row_pitch * rows.row_count,
                            D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &at, needs_submit)) {
        return 0;
    }
    memset(&in_buffer, 0, sizeof(in_buffer));
    in_buffer.pResource = scratch->resource;
    in_buffer.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    in_buffer.PlacedFootprint = rows.placed;
    in_buffer.PlacedFootprint.Offset = at;
    draws->batch_now.slices_through++;
    memset(&in_volume, 0, sizeof(in_volume));
    in_volume.pResource = volume->resource;
    in_volume.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    in_volume.SubresourceIndex = volume_part;
    in_layers = in_volume;
    in_layers.pResource = layers->resource;
    in_layers.SubresourceIndex = rows.subresource;
    d3d12_buffers_transition(scratch, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
    if (is_to_volume) {
        d3d12_image_transition(layers, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &in_buffer, 0, 0, 0, &in_layers,
                                                    NULL);
        d3d12_buffers_transition(scratch, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
        d3d12_image_transition(volume, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
        ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &in_volume, 0, 0, slice,
                                                    &in_buffer, NULL);
        return 1;
    }
    memset(&box, 0, sizeof(box));
    box.right = rows.placed.Footprint.Width;
    box.bottom = rows.placed.Footprint.Height;
    box.front = slice;
    box.back = slice + 1u;
    d3d12_image_transition(volume, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &in_buffer, 0, 0, 0, &in_volume, &box);
    d3d12_buffers_transition(scratch, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d12_image_transition(layers, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &in_layers, 0, 0, 0, &in_buffer, NULL);
    return 1;
}

/* Slice @slice of the volume @from copied into layer @to_layer of @to, of its size and one sample
 * a pixel. Returns 0 where the device does not copy texels of one to the other as they are, or
 * with *@needs_submit. */
static int d3d12_draws_copy_slice(d3d12_draws_t* draws, d3d12_image_t* from, uint32_t slice,
                                  d3d12_image_t* to, uint32_t to_layer, int* needs_submit) {
    D3D12_TEXTURE_COPY_LOCATION source;
    D3D12_TEXTURE_COPY_LOCATION at;
    D3D12_BOX box;
    *needs_submit = 0;
    if (!d3d12_draws_is_family(&from->desc, &to->desc) || (to->desc.usage & D3D12_IMAGE_DEPTH)) {
        return 0;
    }
    if (!draws->device.caps.copies_between_dimensions) {
        return d3d12_draws_slice_through(draws, from, 0, slice, to, to_layer, 0, needs_submit);
    }
    memset(&source, 0, sizeof(source));
    source.pResource = from->resource;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    at = source;
    at.pResource = to->resource;
    at.SubresourceIndex = to_layer;
    memset(&box, 0, sizeof(box));
    box.right = to->desc.width;
    box.bottom = to->desc.height;
    box.front = slice;
    box.back = slice + 1u;
    d3d12_image_transition(from, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d12_image_transition(to, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &at, 0, 0, 0, &source, &box);
    draws->batch_now.slices_direct++;
    return 1;
}

/* Layers that are copied through the scratch buffer can be more than a batch has room for: a draw
 * that is tried again goes on from there */
static uint32_t d3d12_draws_resumed(const d3d12_draws_t* draws,
                                    const d3d12_drawn_target_t* target) {
    return target->resume_layer != 0 && draws->draw_count - target->resume_draw <= 2u
               ? target->resume_layer
               : 0u;
}

static void d3d12_draws_resume_at(const d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                  uint32_t layer) {
    target->resume_layer = layer;
    target->resume_draw = draws->draw_count;
}

/* Where the game's memory has the target's layer: a target of depth has the layer's number in
 * its address, so where its memory is known that is asked */
static uint64_t d3d12_draws_layer_memory(const d3d12_drawn_target_t* target, uint32_t layer) {
    return target->memory_address != 0
               ? target->memory_address + (uint64_t)layer * target->memory_apart
               : target->address + (uint64_t)layer * target->layer_bytes;
}

/* The texture shaders wrote last that has the target's first layer, in *@part which of its parts
 * that is, and in *@number when that level of it was written. NULL for none. */
static d3d12_texture_t* d3d12_draws_texture_there(d3d12_draws_t* draws,
                                                  const d3d12_drawn_target_t* target,
                                                  uint32_t* part, uint32_t* number) {
    const uint64_t address = d3d12_draws_layer_memory(target, 0);
    d3d12_texture_t* found = NULL;
    uint32_t i;
    *part = 0;
    *number = 0;
    for (i = 0;
         draws->textures.written_count != 0 &&
         (i = d3d12_lookup_next(draws->textures.begins, draws->textures.ends, draws->textures.count,
                                address, address, i)) < draws->textures.count;
         i++) {
        d3d12_texture_t* const texture = &draws->textures.textures[i];
        uint32_t at = 0;
        uint32_t when = texture->written_number;
        if (when <= *number) {
            continue;
        }
        if (d3d12_layers_parts(&texture->desc) != 0) {
            at = address == texture->desc.address && target->width == texture->desc.image.width &&
                         target->height == texture->desc.image.height
                     ? 0u
                     : d3d12_layers_part(&texture->desc, address, target->width, target->height);
            if (at == D3D12_LAYERS_PARTS) {
                continue;
            }
            when = texture->level_numbers[at % texture->desc.image.mip_count];
            if (when == 0 && target->is_new) {
                /* Not a level that was written, but its image has what was there */
                when = texture->written_number;
            }
        } else if (address != texture->desc.address) {
            continue;
        }
        if (when > *number) {
            found = texture;
            *part = at;
            *number = when;
        }
    }
    return found;
}

/* What a texture that shaders wrote since has of the target, into it. Returns whether there is
 * such a one; 0 with *@needs_submit. */
static int d3d12_draws_target_from_texture(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                           int* needs_submit) {
    const uint32_t bits = liverpool_d3d12_texel_bits((DXGI_FORMAT)target->image.desc.format);
    uint32_t part;
    uint32_t number;
    uint32_t levels;
    uint32_t mip;
    uint32_t layer;
    d3d12_texture_t* const texture = d3d12_draws_texture_there(draws, target, &part, &number);
    *needs_submit = 0;
    if (!texture || number <= target->last_draw || number == draws->draw_count ||
        texture->is_dirty || !texture->image.resource ||
        (texture->image.desc.dimensions != 2 &&
         (texture->image.desc.dimensions != 3 || d3d12_layers_parts(&texture->desc) == 0)) ||
        target->image.desc.sample_count > 1 || bits == 0 ||
        liverpool_d3d12_texel_bits((DXGI_FORMAT)texture->image.desc.format) != bits) {
        return 0;
    }
    levels = texture->image.desc.mip_count;
    mip = part % levels;
    layer = part / levels;
    if ((texture->image.desc.width >> mip ? texture->image.desc.width >> mip : 1u) !=
            target->image.desc.width ||
        (texture->image.desc.height >> mip ? texture->image.desc.height >> mip : 1u) !=
            target->image.desc.height ||
        layer + target->layers > texture->image.desc.depth_or_layers) {
        return 0;
    }
    if (texture->image.desc.dimensions == 3) {
        /* A volume that shaders wrote (Unreal Engine clears those it lights translucent things
         * from in a dispatch, then draws into their slices): its slices are the layers */
        for (part = d3d12_draws_resumed(draws, target); part < target->layers; part++) {
            if (!d3d12_draws_copy_slice(draws, &texture->image, layer + part, &target->image, part,
                                        needs_submit)) {
                d3d12_draws_resume_at(draws, target, *needs_submit ? part : 0);
                return 0;
            }
        }
        texture->used_batch = draws->textures.batch;
        texture->used_frame = draws->frame;
        target->last_draw = number;
        return 1;
    }
    for (part = d3d12_draws_resumed(draws, target); part < target->layers; part++) {
        if (!d3d12_draws_copy_over(draws, &texture->image,
                                   d3d12_image_subresource(&texture->image, mip, layer + part),
                                   &target->image, part, needs_submit)) {
            d3d12_draws_resume_at(draws, target, *needs_submit ? part : 0);
            return 0;
        }
    }
    texture->used_batch = draws->textures.batch;
    texture->used_frame = draws->frame;
    target->last_draw = number;
    return 1;
}

/* Whether what one has can be copied over the other as another format of the game's: of the same
 * size and as many bits a texel; and of several samples where the device copies them */
static int d3d12_draws_is_alias(const d3d12_drawn_target_t* target,
                                const d3d12_drawn_target_t* other) {
    const d3d12_image_desc_t* const desc = &target->image.desc;
    const d3d12_image_desc_t* const have = &other->image.desc;
    const uint32_t bits = liverpool_d3d12_texel_bits((DXGI_FORMAT)desc->format);
    return other->width == target->width && other->height == target->height &&
           have->width == desc->width && have->height == desc->height &&
           have->sample_count == desc->sample_count && bits != 0 &&
           liverpool_d3d12_texel_bits((DXGI_FORMAT)have->format) == bits &&
           (desc->sample_count <= 1 || d3d12_draws_is_family(desc, have));
}

/* Whether the target is depth of several samples a pixel, and @other a colour of one that has all
 * the bits of those: the samples of a pixel lie one after the other */
static int d3d12_draws_is_spread(const d3d12_drawn_target_t* target,
                                 const d3d12_drawn_target_t* other) {
    const d3d12_image_desc_t* const desc = &target->image.desc;
    const d3d12_image_desc_t* const have = &other->image.desc;
    const uint32_t bits = liverpool_d3d12_texel_bits((DXGI_FORMAT)desc->format);
    return (desc->usage & D3D12_IMAGE_DEPTH) && !(have->usage & D3D12_IMAGE_DEPTH) &&
           desc->sample_count > 1 && have->sample_count <= 1 && bits != 0 &&
           other->width == target->width && other->height == target->height &&
           have->width == desc->width && have->height == desc->height &&
           liverpool_d3d12_texel_bits((DXGI_FORMAT)have->format) == bits * desc->sample_count;
}

/* Whether what was drawn into @other is the target's, under another format */
static int d3d12_draws_is_twin(const d3d12_drawn_target_t* target,
                               const d3d12_drawn_target_t* other) {
    return other != target && other->layers == 1u && target->layers == 1u &&
           d3d12_draws_layer_memory(other, 0) == d3d12_draws_layer_memory(target, 0) &&
           (d3d12_draws_is_alias(target, other) || d3d12_draws_is_spread(target, other));
}

static void d3d12_draws_clear_pending(d3d12_draws_t* draws, d3d12_drawn_target_t* target);
static int d3d12_draws_spread(d3d12_draws_t* draws, d3d12_drawn_target_t* from,
                              d3d12_drawn_target_t* target, int* needs_submit);

/* What was drawn into the target's memory since, as a target of another format, into it: a depth
 * buffer the game fills as a colour, or a picture it draws on under another format. Returns
 * whether there was any; 0 with *@needs_submit. */
static int d3d12_draws_target_from_twin(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                        int* needs_submit) {
    d3d12_drawn_target_t* newest = NULL;
    uint32_t content = d3d12_draws_content(target);
    uint32_t i;
    *needs_submit = 0;
    for (i = 0; i < draws->target_count; i++) {
        d3d12_drawn_target_t* const other = &draws->targets[i];
        if (d3d12_draws_content(other) > content && d3d12_draws_is_twin(target, other)) {
            newest = other;
            content = d3d12_draws_content(other);
        }
    }
    if (!newest) {
        return 0;
    }
    if (draws->textures.host) {
        /* What was written there after it was drawn is newer still */
        d3d12_textures_look(&draws->textures, &newest->memory);
        if (newest->memory.is_dirty || newest->memory_buffer) {
            return 0;
        }
        if (draws->textures.written_last > content) {
            uint32_t part;
            uint32_t number;
            if (d3d12_draws_texture_there(draws, target, &part, &number) && number > content) {
                return 0;
            }
        }
    }
    if (newest->cleared) {
        d3d12_draws_clear_pending(draws, newest);
    }
    if (!(d3d12_draws_is_spread(target, newest)
              ? d3d12_draws_spread(draws, newest, target, needs_submit)
              : d3d12_draws_copy_over(draws, &newest->image, 0, &target->image, 0, needs_submit))) {
        return 0;
    }
    newest->last_mark = 0;
    newest->used_frame = draws->frame;
    draws->twins_copied++;
    return 1;
}

static void d3d12_draws_target_views(d3d12_draws_t* draws, d3d12_drawn_target_t* target) {
    d3d12_image_view_desc_t view;
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = 1;
    view.layer_count = target->image.desc.depth_or_layers;
    if (target->image.desc.usage & D3D12_IMAGE_DEPTH) {
        d3d12_image_view_depth(&target->image, &draws->device, &view, 0,
                               d3d12_descriptor_pool_handle(&draws->depth_views, target->view));
        d3d12_image_view_depth(
            &target->image, &draws->device, &view, 1,
            d3d12_descriptor_pool_handle(&draws->depth_views, target->view_read_only));
    } else {
        d3d12_image_view_target(&target->image, &draws->device, &view,
                                d3d12_descriptor_pool_handle(&draws->colour_views, target->view));
    }
    draws->bound_any = 0;
}

/* The target's image made again @width by @height: it holds nothing. Returns 0 if the device makes
 * no such image; the target is as it was then. */
static int d3d12_draws_target_resize(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                     uint32_t width, uint32_t height) {
    d3d12_image_desc_t desc = target->image.desc;
    d3d12_image_t made;
    desc.width = width;
    desc.height = height;
    if (!d3d12_image_create(&made, &draws->device, &desc)) {
        return 0;
    }
    d3d12_draws_let_go(draws, &target->image);
    if (target->single.resource) {
        d3d12_draws_let_go(draws, &target->single);
    }
    target->image = made;
    target->last_mark = 0;
    draws->targets_version++;
    d3d12_draws_target_views(draws, target);
    return 1;
}

static void d3d12_draws_target_nought(d3d12_draws_t* draws, d3d12_drawn_target_t* target) {
    static const float nought[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (target->image.desc.usage & D3D12_IMAGE_DEPTH) {
        d3d12_draws_depth_start(draws, target, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL,
                                0.0f);
        return;
    }
    d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_ClearRenderTargetView(
        draws->list, d3d12_descriptor_pool_handle(&draws->colour_views, target->view), nought, 0,
        NULL);
}

/* The target holds what memory has where that is newer, before it is used: nothing of the draw is
 * set on the list yet. Returns 0 with *@needs_submit when the batch has to be given to the GPU
 * first; it goes on from there when asked again. */
static int d3d12_draws_target_refresh(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                      int* needs_submit) {
    d3d12_texture_t* const memory = &target->memory;
    int filled = 0;
    *needs_submit = 0;
    if (target->cleared) {
        return 1; /* whatever there is, it is cleared before it is used */
    }
    if ((target->has_twin && d3d12_draws_target_from_twin(draws, target, needs_submit)) ||
        (!*needs_submit && draws->textures.written_last > target->last_draw &&
         d3d12_draws_target_from_texture(draws, target, needs_submit))) {
        if (target->is_new) {
            d3d12_draws_depth_start(draws, target, D3D12_CLEAR_FLAG_STENCIL, 0.0f);
        }
        target->filled_draw = draws->draw_count;
        target->single_draw = target->written_draw - 1u;
        target->resume_layer = 0;
        d3d12_draws_target_settle(draws, target);
        return 1;
    }
    if (*needs_submit || draws->is_own_pending) {
        return 0;
    }
    if (!d3d12_draws_target_pending(target)) {
        return 1;
    }
    if (d3d12_draws_is_smaller(target)) {
        if (target->is_new || (target->image.desc.usage & D3D12_IMAGE_DEPTH)) {
            /* (depth stays of the size of what is drawn with it) */
            if (target->is_new) {
                d3d12_draws_target_nought(draws, target);
            }
            d3d12_draws_target_settle(draws, target);
            return 1;
        }
        if (memory->desc.bytes != 0) {
            d3d12_textures_look(&draws->textures, memory);
        }
        if (memory->desc.bytes == 0 || !(memory->is_dirty || target->memory_buffer) ||
            !d3d12_draws_target_resize(draws, target, target->width, target->height)) {
            d3d12_draws_target_settle(draws, target);
            return 1;
        }
        /* What was written there is as large as the game has it. (One written each frame, as a
         * film is, stays so.) */
        target->is_new = 1;
        target->full_until = draws->frame + 2u;
    }
    if (target->full_until != 0) {
        target->full_until = draws->frame + 2u;
    }
    if (memory->desc.bytes != 0) {
        int was_dirty;
        memory->image = target->image;
        /* One that was just made is in no list yet, and is filled before the batch */
        memory->used_batch = target->is_new ? draws->textures.batch - 1u : draws->textures.batch;
        d3d12_textures_look(&draws->textures, memory);
        was_dirty = memory->is_dirty;
        if (draws->buffers.count != 0 && (target->memory_buffer || memory->is_dirty)) {
            /* What was drawn into the layers no shader wrote stays */
            const int is_part = target->layers > 1u && !memory->is_dirty && !target->is_new;
            filled = d3d12_draws_untile_buffer(
                draws, memory, is_part ? target->buffer_layers : NULL, needs_submit);
        }
        if (filled == 0 && memory->is_dirty) {
            filled = d3d12_textures_refill(&draws->textures, &draws->device, draws->list,
                                           &draws->stream, memory, needs_submit);
        }
        target->image = memory->image;
        memset(&memory->image, 0, sizeof(memory->image));
        if (*needs_submit) {
            memory->is_dirty = (uint8_t)was_dirty; /* not through with it */
            return 0;
        }
        /* Where there is nothing to be read it stays as it was */
        memory->is_dirty = 0;
        memory->is_refused = 0;
        memory->is_untiling = 0;
    }
    if (filled <= 0 && target->is_new) {
        d3d12_draws_target_nought(draws, target);
    } else if (target->is_new) {
        /* The stencil's memory is another, and is not read */
        d3d12_draws_depth_start(draws, target, D3D12_CLEAR_FLAG_STENCIL, 0.0f);
    }
    target->is_new = 0;
    target->memory_buffer = 0;
    memset(target->buffer_layers, 0, sizeof(target->buffer_layers));
    if (filled > 0) {
        if (!target->is_carry_due) {
            /* Its layers can be newer in other targets still (d3d12_draws_layers_carry) */
            target->is_carry_due = 1;
            target->carry_content = d3d12_draws_content(target);
        }
        target->filled_draw = draws->draw_count;
    }
    memory->looked_at = draws->draw_count;
    return 1;
}

/* What a target whose image was just made holds. One with its tiles described elsewhere starts
 * cleared, as a game does before it draws into it; another as what memory has, or nought where that
 * is not known. A list is being recorded. */
static void d3d12_draws_target_start(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                     const d3d12_draw_target_t* wanted, float clear_depth,
                                     int is_refreshed) {
    target->is_new = 1;
    d3d12_draws_target_ask(draws, target, wanted);
    if (wanted->meta_address && (target->image.desc.usage & D3D12_IMAGE_DEPTH)) {
        d3d12_draws_depth_start(draws, target, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL,
                                clear_depth);
        target->filled_draw = draws->draw_count;
        d3d12_draws_target_settle(draws, target);
    } else if (wanted->meta_address) {
        target->filled_draw = draws->draw_count;
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_ClearRenderTargetView(
            draws->list, d3d12_descriptor_pool_handle(&draws->colour_views, target->view),
            wanted->clear_colour, 0, NULL);
        d3d12_draws_target_settle(draws, target);
    } else if (!is_refreshed) {
        d3d12_draws_target_nought(draws, target);
        d3d12_draws_target_settle(draws, target);
    } else {
        draws->targets_pending = 1;
    }
}

/* The target the game has at @wanted, of @format: found, or made and cleared to nought. With
 * @is_refreshed the caller goes on to d3d12_draws_target_refresh, which gives one that was made
 * what memory has. The number of it, or D3D12_DRAWS_TARGETS when there can be none. */
static uint32_t d3d12_draws_target(d3d12_draws_t* draws, const d3d12_draw_target_t* wanted,
                                   uint16_t format, uint32_t samples, int is_depth,
                                   float clear_depth, int is_refreshed) {
    const uint32_t layers = wanted->layers ? wanted->layers : 1u;
    const uint32_t usage =
        is_depth ? D3D12_IMAGE_DEPTH
                 : D3D12_IMAGE_TARGET | (d3d12_draws_is_mutable(format) ? D3D12_IMAGE_MUTABLE : 0u);
    d3d12_drawn_target_t* target;
    d3d12_image_desc_t desc;
    const int is_whole = d3d12_draws_is_whole(format);
    uint32_t width;
    uint32_t height;
    uint32_t i;
    width = wanted->width;
    height = wanted->height;
    if (!wanted->is_of_several) {
        d3d12_draws_host_size(draws, wanted->width, wanted->height, &width, &height);
    }
    for (i = d3d12_draws_next_at(draws, wanted->address, 0); i < draws->target_count;
         i = d3d12_draws_next_at(draws, wanted->address, i + 1u)) {
        const d3d12_image_desc_t* const have = &draws->targets[i].image.desc;
        target = &draws->targets[i];
        if (target->address == wanted->address && target->width == wanted->width &&
            target->height == wanted->height && target->layers == layers &&
            (have->format == format ||
             ((have->usage & D3D12_IMAGE_MUTABLE) &&
              liverpool_d3d12_typeless_format((DXGI_FORMAT)have->format) ==
                  liverpool_d3d12_typeless_format((DXGI_FORMAT)format))) &&
            ((have->usage ^ usage) & ~(D3D12_IMAGE_WRITTEN | D3D12_IMAGE_MUTABLE)) == 0 &&
            have->sample_count == samples) {
            draws->whole_written = is_whole ? draws->draw_count : draws->whole_written;
            if (have->format != format) {
                /* The same texels under another number format: the one image, looked at so */
                target->image.desc.format = format;
                d3d12_draws_target_views(draws, target);
            }
            target->used_frame = draws->frame;
            target->meta_address = wanted->meta_address;
            if ((have->width != width || have->height != height) &&
                (target->full_until == 0 || (int32_t)(target->full_until - draws->frame) <= 0) &&
                d3d12_draws_begin(draws) &&
                d3d12_draws_target_resize(draws, target, width, height)) {
                target->full_until = 0;
                d3d12_draws_target_start(draws, target, wanted, clear_depth, is_refreshed);
            }
            d3d12_draws_target_ask(draws, target, wanted);
            return i;
        }
    }
    if (draws->target_count == D3D12_DRAWS_TARGETS) {
        return D3D12_DRAWS_TARGETS;
    }
    memset(&desc, 0, sizeof(desc));
    desc.format = format;
    desc.dimensions = 2;
    desc.sample_count = (uint8_t)samples;
    desc.mip_count = 1;
    desc.usage = (uint8_t)usage;
    desc.depth_or_layers = (uint16_t)layers;
    desc.width = width;
    desc.height = height;
    target = &draws->targets[draws->target_count];
    memset(target, 0, sizeof(*target));
    d3d12_places_set_memory(&draws->places, draws->target_count, 0, 0);
    if (width == 0 || height == 0 || !d3d12_image_create(&target->image, &draws->device, &desc)) {
        return D3D12_DRAWS_TARGETS;
    }
    target->address = wanted->address;
    target->width = wanted->width;
    target->height = wanted->height;
    target->layers = layers;
    target->layer_bytes = wanted->layer_bytes;
    target->used_frame = draws->frame;
    target->meta_address = wanted->meta_address;
    target->view =
        d3d12_descriptor_pool_take(is_depth ? &draws->depth_views : &draws->colour_views);
    if (target->view == D3D12_DESCRIPTOR_POOL_NONE || !d3d12_draws_begin(draws)) {
        d3d12_image_destroy(&target->image);
        return D3D12_DRAWS_TARGETS;
    }
    if (is_depth) {
        target->view_read_only = d3d12_descriptor_pool_take(&draws->depth_views);
    }
    d3d12_draws_target_views(draws, target);
    d3d12_draws_target_start(draws, target, wanted, clear_depth, is_refreshed);
    for (i = 0; i < draws->target_count; i++) {
        if (d3d12_draws_is_twin(target, &draws->targets[i]) ||
            d3d12_draws_is_twin(&draws->targets[i], target)) {
            target->has_twin = draws->targets[i].has_twin = 1;
        }
    }
    d3d12_draws_target_placed(draws, target);
    draws->whole_written = is_whole ? draws->draw_count : draws->whole_written;
    draws->targets_version++;
    draws->targets_layered += layers > 1u;
    return draws->target_count++;
}

void d3d12_draws_render_size(d3d12_draws_t* draws, uint32_t render_width, uint32_t frame_width,
                             uint32_t frame_height) {
    uint32_t i = 0;
    if (render_width >= frame_width) {
        render_width = 0;
    }
    if (render_width == draws->render_width &&
        (render_width == 0 ||
         (frame_width == draws->frame_width && frame_height == draws->frame_height))) {
        return;
    }
    draws->render_width = render_width;
    draws->frame_width = frame_width;
    draws->frame_height = frame_height;
    /* The shaders are told of one size. Those as large as the game has them are made again when
     * they are next drawn into. */
    while (i < draws->target_count) {
        if (d3d12_draws_is_smaller(&draws->targets[i])) {
            d3d12_draws_target_drop(draws, i);
        } else {
            i++;
        }
    }
}

d3d12_drawn_target_t* d3d12_draws_target_at(d3d12_draws_t* draws, uint64_t address) {
    d3d12_drawn_target_t* found = NULL;
    uint32_t i;
    for (i = d3d12_draws_next_at(draws, address, 0); i < draws->target_count;
         i = d3d12_draws_next_at(draws, address, i + 1u)) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        if (target->address == address && !(target->image.desc.usage & D3D12_IMAGE_DEPTH) &&
            (!found ||
             draws->draw_count - target->last_draw < draws->draw_count - found->last_draw)) {
            found = target;
        }
    }
    return found;
}

void d3d12_draws_frame(d3d12_draws_t* draws) {
    /* More of them than a game has in use: the sooner they go, the less a draw waits for one
     * to (d3d12_draws_target_room) */
    const uint32_t kept = draws->target_count > D3D12_DRAWS_TARGETS / 2u
                              ? D3D12_DRAWS_TARGET_FRAMES_FULL
                              : D3D12_DRAWS_TARGET_FRAMES;
    uint32_t i = 0;
    if (draws->motion.is_on) {
        d3d12_motion_frame(&draws->motion, d3d12_draws_submit(draws));
    }
    draws->frame++;
    draws->targets_pending = 0;
    if (draws->is_apart && (int32_t)(draws->frame - draws->apart_until) >= 0) {
        draws->is_apart = 0;
    }
    d3d12_buffers_frame(&draws->buffers, &draws->device);
    d3d12_still_frame(&draws->still);
    if (draws->textures.host) {
        d3d12_textures_frame(&draws->textures, &draws->device, draws->frame);
    }
    while (i < draws->target_count) {
        const d3d12_drawn_target_t* const target = &draws->targets[i];
        if (draws->frame - target->used_frame > kept) {
            d3d12_draws_target_drop(draws, i);
        } else {
            draws->targets_pending |= d3d12_draws_target_pending(target);
            i++;
        }
    }
}

/* --- What a draw reads --- */

/* @size bytes at @address (@is_host: not the game's) into the upload buffer: the GPU's address of
 * them, 0 with
 * *@needs_submit as the buffer has it */
static uint64_t d3d12_draws_put(d3d12_draws_t* draws, uint64_t address, int is_host, uint64_t size,
                                uint64_t alignment, uint64_t* offset, int* needs_submit) {
    void* const to = d3d12_stream_buffer_take(&draws->stream, &draws->device, size, alignment,
                                              offset, needs_submit);
    if (!to) {
        return 0;
    }
    if (draws->copy && !is_host) {
        draws->copy(to, address, size);
    } else {
        memcpy(to, (const void*)(size_t)address, (size_t)size);
    }
    return draws->stream.gpu_address + *offset;
}

/* What is to be read of memory, where the GPU can read it in @states: in the buffer shaders
 * write, if it is in one, or with what stands still, else put into the upload buffer. @alignment is
 * what the view needs. Returns 0 with *@needs_submit, or for more than there is room for. */
typedef struct d3d12_draws_place {
    ID3D12Resource* resource;
    uint64_t resource_number; /* for d3d12_view_name_t */
    uint64_t offset;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_address;
} d3d12_draws_place_t;

/* The numbers of what is there from the first draw to the last, which none of the counted get
 * to; and of what is no resource */
#define D3D12_DRAWS_NUMBER_STREAM (~(uint64_t)0)
#define D3D12_DRAWS_NUMBER_STILL (~(uint64_t)1)
#define D3D12_DRAWS_NUMBER_NOTHING (~(uint64_t)2)

/* Which descriptor of which stage's table is written (d3d12_stage_tables_t) */
typedef struct d3d12_draws_slot {
    uint32_t table_stage;
    uint32_t table_at;
} d3d12_draws_slot_t;

static int d3d12_draws_read(d3d12_draws_t* draws, uint64_t address, int is_host, uint64_t size,
                            uint32_t alignment, uint32_t states, d3d12_draws_place_t* place,
                            int* needs_submit) {
    *needs_submit = 0;
    if (!is_host && d3d12_buffers_has(&draws->buffers, address, size)) {
        d3d12_buffer_t* buffer = d3d12_buffers_get(&draws->buffers, &draws->device, draws->list,
                                                   &draws->stream, address, size, 0, needs_submit);
        if (buffer) {
            uint64_t at = address - buffer->begin;
            if ((at & (alignment - 1u)) != 0 ||
                !d3d12_buffers_is_free_to_read(&draws->buffers, buffer)) {
                buffer = d3d12_buffers_aside(&draws->buffers, &draws->device, draws->list, buffer,
                                             at, size, &at, needs_submit);
            }
            if (buffer) {
                d3d12_buffers_use(&draws->buffers, buffer, states);
                place->resource = buffer->resource;
                place->resource_number = buffer->resource_number;
                place->offset = at;
                place->gpu_address = buffer->gpu_address + at;
                return 1;
            }
        }
        if (*needs_submit) {
            return 0;
        }
    } else if (!is_host) {
        const d3d12_still_range_t* const range =
            d3d12_still_get(&draws->still, &draws->device, &draws->commands, &draws->stream,
                            draws->copy, address, size, needs_submit);
        if (range) {
            place->resource = draws->still.resource;
            place->resource_number = D3D12_DRAWS_NUMBER_STILL;
            place->offset = range->at;
            place->gpu_address = draws->still.gpu_address + range->at;
            return 1;
        }
        if (*needs_submit) {
            return 0;
        }
    }
    place->resource = draws->stream.resource;
    place->resource_number = D3D12_DRAWS_NUMBER_STREAM;
    place->gpu_address =
        d3d12_draws_put(draws, address, is_host, size, alignment < 16u ? 16u : alignment,
                        &place->offset, needs_submit);
    return place->gpu_address != 0;
}

/* The view of an image in the slot: 1 if it is to be written, at *@descriptor */
static int d3d12_draws_wants_view(d3d12_draws_t* draws, const d3d12_draws_slot_t* slot,
                                  const d3d12_image_t* image, uint32_t view_type,
                                  const d3d12_image_view_desc_t* view,
                                  D3D12_CPU_DESCRIPTOR_HANDLE* descriptor) {
    /* (it has no byte that is not one of its own) */
    typedef char d3d12_draws_view_fits[sizeof(*view) == 16u ? 1 : -1];
    d3d12_view_name_t name;
    name.resource_number = image->resource_number;
    name.view_type = view_type;
    name.view_words[4] = 0;
    memcpy(name.view_words, view, sizeof(d3d12_draws_view_fits) * sizeof(*view));
    return d3d12_stage_tables_wants(&draws->stage_tables, slot->table_stage, slot->table_at, &name,
                                    descriptor);
}

/* The same of @bytes of a buffer from @offset on */
static int d3d12_draws_wants_bytes(d3d12_draws_t* draws, const d3d12_draws_slot_t* slot,
                                   uint64_t resource_number, uint32_t view_type, uint64_t offset,
                                   uint32_t bytes, D3D12_CPU_DESCRIPTOR_HANDLE* descriptor) {
    d3d12_view_name_t name;
    name.resource_number = resource_number;
    name.view_type = view_type;
    name.view_words[0] = (uint32_t)offset;
    name.view_words[1] = (uint32_t)(offset >> 32);
    name.view_words[2] = bytes;
    name.view_words[3] = 0;
    name.view_words[4] = 0;
    return d3d12_stage_tables_wants(&draws->stage_tables, slot->table_stage, slot->table_at, &name,
                                    descriptor);
}

/* A view that reads as nothing, of the kind the shader names */
static void d3d12_draws_null_view(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                  const d3d12_draws_slot_t* slot) {
    D3D12_SHADER_RESOURCE_VIEW_DESC desc;
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    if (!d3d12_draws_wants_bytes(draws, slot, D3D12_DRAWS_NUMBER_NOTHING, D3D12_VIEW_NAME_NOTHING,
                                 (uint64_t)resource->type << 32 | resource->kind,
                                 resource->component, &descriptor)) {
        return;
    }
    if (resource->type >= DXIL_RESOURCE_UAV_TYPED) {
        /* What is written there goes nowhere */
        D3D12_UNORDERED_ACCESS_VIEW_DESC written;
        memset(&written, 0, sizeof(written));
        written.Format = resource->component == DXIL_SIGNATURE_UINT32   ? DXGI_FORMAT_R32_UINT
                         : resource->component == DXIL_SIGNATURE_SINT32 ? DXGI_FORMAT_R32_SINT
                                                                        : DXGI_FORMAT_R32_FLOAT;
        if (resource->type != DXIL_RESOURCE_UAV_TYPED) {
            written.Format = DXGI_FORMAT_R32_TYPELESS;
            written.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            written.Buffer.NumElements = 4; /* none is no view, and that loses the device */
            written.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        } else if (resource->kind == DXIL_RESOURCE_KIND_TEXTURE_3D) {
            written.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
            written.Texture3D.WSize = 1;
        } else if (resource->kind == DXIL_RESOURCE_KIND_TEXTURE_2D) {
            written.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        } else {
            written.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
            written.Texture2DArray.ArraySize = 1;
        }
        ID3D12Device_CreateUnorderedAccessView(draws->device.device, NULL, NULL, &written,
                                               descriptor);
        return;
    }
    memset(&desc, 0, sizeof(desc));
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Format = resource->component == DXIL_SIGNATURE_UINT32   ? DXGI_FORMAT_R32G32B32A32_UINT
                  : resource->component == DXIL_SIGNATURE_SINT32 ? DXGI_FORMAT_R32G32B32A32_SINT
                                                                 : DXGI_FORMAT_R8G8B8A8_UNORM;
    switch (resource->kind) {
    case DXIL_RESOURCE_KIND_RAW_BUFFER:
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Buffer.NumElements = 4;
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_1D:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
        desc.Texture1D.MipLevels = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_1D_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1DARRAY;
        desc.Texture1DArray.MipLevels = 1;
        desc.Texture1DArray.ArraySize = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipLevels = 1;
        desc.Texture2DArray.ArraySize = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_MS:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
        desc.Texture2DMSArray.ArraySize = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_3D:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        desc.Texture3D.MipLevels = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_CUBE:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        desc.TextureCube.MipLevels = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_CUBE_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
        desc.TextureCubeArray.MipLevels = 1;
        desc.TextureCubeArray.NumCubes = 1;
        break;
    default:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipLevels = 1;
        break;
    }
    ID3D12Device_CreateShaderResourceView(draws->device.device, NULL, &desc, descriptor);
}

/* How the shader reads a texture of @number_format: as whole numbers, with a sign or
 * without, or as fractions */
static unsigned d3d12_draws_number_class(unsigned number_format) {
    return number_format == LIVERPOOL_NUMBER_UINT   ? DXIL_SIGNATURE_UINT32
           : number_format == LIVERPOOL_NUMBER_SINT ? DXIL_SIGNATURE_SINT32
                                                    : DXIL_SIGNATURE_FLOAT32;
}

/* Which layer of the target is at @address, if *@is_there says that one is */
static uint32_t d3d12_draws_layer_at(const d3d12_drawn_target_t* target, uint64_t address,
                                     int* is_there) {
    const uint64_t on = address - target->address;
    *is_there = 1;
    if (on == 0) {
        return 0;
    }
    if (target->layers > 1u && address > target->address && target->layer_bytes != 0 &&
        on % target->layer_bytes == 0 && on / target->layer_bytes < target->layers) {
        return (uint32_t)(on / target->layer_bytes);
    }
    *is_there = 0;
    return 0;
}

/* The target that was drawn where the texture is, and in *@layer which of its layers: one of its
 * size before another, and of those the last drawn into */
static d3d12_drawn_target_t* d3d12_draws_find_drawn(d3d12_draws_t* draws,
                                                    const d3d12_draw_image_t* image,
                                                    uint32_t* layer) {
    d3d12_drawn_target_t* found = NULL;
    int found_fits = 0;
    uint32_t i;
    *layer = 0;
    for (i = d3d12_draws_next_at(draws, image->address, 0); i < draws->target_count;
         i = d3d12_draws_next_at(draws, image->address, i + 1u)) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        int is_there;
        int fits;
        const uint32_t at = d3d12_draws_layer_at(target, image->address, &is_there);
        if (!is_there && target->stencil_address != image->address) {
            continue;
        }
        fits = target->width == image->width && target->height == image->height;
        if (!found || fits > found_fits ||
            (fits == found_fits &&
             draws->draw_count - target->last_draw < draws->draw_count - found->last_draw)) {
            found = target;
            found_fits = fits;
            *layer = at;
        }
    }
    return found;
}

/* Whether the image was written since the target there was drawn into: by shaders, as a texture or
 * its memory as a buffer, or by the game */
static int d3d12_draws_written_after(d3d12_draws_t* draws, const d3d12_draw_image_t* image,
                                     const d3d12_drawn_target_t* target) {
    return (draws->textures.host && (target->memory_buffer || target->memory.is_dirty)) ||
           (draws->textures.written_last > target->last_draw &&
            d3d12_textures_last_written(&draws->textures, image->address) > target->last_draw);
}

/* Whether what a texture shows is what the game's memory holds, not what was drawn there */
static int d3d12_draws_is_memory(d3d12_draws_t* draws, const d3d12_draw_image_t* image) {
    uint32_t layer;
    const d3d12_drawn_target_t* const target = d3d12_draws_find_drawn(draws, image, &layer);
    return !target || d3d12_draws_written_after(draws, image, target);
}

/* Which texture the draw's image is; one look a draw. (The images of a stage are in a row: no two
 * of one stage are in one place.) */
static d3d12_draws_found_t* d3d12_draws_find_texture(d3d12_draws_t* draws,
                                                     const d3d12_draw_image_t* image) {
    d3d12_draws_found_t* const found =
        &draws->found[(size_t)image / sizeof(*image) % D3D12_DRAWS_FOUND];
    if (found->image != image || found->found_draw != draws->draw_count ||
        found->found_batch != draws->textures.batch ||
        (found->texture && found->texture->serial != found->serial)) {
        found->texture = d3d12_textures_find(&draws->textures, image->words, draws->frame);
        found->serial = found->texture ? found->texture->serial : 0;
        found->image = image;
        found->found_draw = draws->draw_count;
        found->found_batch = draws->textures.batch;
        found->is_ready = 0;
    }
    return found;
}

/* The texture's image, to be read by the draw. As d3d12_textures_get. */
static d3d12_image_t* d3d12_draws_get_texture(d3d12_draws_t* draws, const d3d12_draw_image_t* image,
                                              int* needs_submit) {
    d3d12_draws_found_t* const found = d3d12_draws_find_texture(draws, image);
    d3d12_image_t* made;
    *needs_submit = 0;
    if (found->is_ready) {
        return &found->texture->image;
    }
    made = d3d12_textures_get_found(&draws->textures, &draws->device, draws->list, &draws->stream,
                                    found->texture, 0, needs_submit);
    found->is_ready = made != NULL;
    return made;
}

static void d3d12_draws_clear_pending(d3d12_draws_t* draws, d3d12_drawn_target_t* target);

/* What was written as whole numbers, of level @mip and layer @layer of @desc: a texel for each of
 * its own, or for each block. The image of it, if it was written after *@number; which draw or
 * dispatch did is then there, and its level in *@from_mip. */
static d3d12_image_t* d3d12_draws_renamed_from(d3d12_draws_t* draws, const d3d12_texture_t* texture,
                                               uint32_t mip, uint32_t layer, uint32_t* number,
                                               uint32_t* from_mip, d3d12_drawn_target_t** target) {
    const d3d12_texture_desc_t* const desc = &texture->desc;
    const uint32_t side = desc->is_block ? 4u : 1u;
    const uint32_t level_width = desc->image.width >> mip ? desc->image.width >> mip : 1u;
    const uint32_t level_height = desc->image.height >> mip ? desc->image.height >> mip : 1u;
    const uint32_t width = (level_width + side - 1u) / side;
    const uint32_t height = (level_height + side - 1u) / side;
    const uint64_t address =
        desc->address + desc->levels[mip].offset + (uint64_t)layer * desc->levels[mip].layer_bytes;
    d3d12_image_t* found = NULL;
    uint32_t i;
    *target = NULL;
    for (i = d3d12_draws_next_at(draws, address, 0); i < draws->target_count;
         i = d3d12_draws_next_at(draws, address, i + 1u)) {
        d3d12_drawn_target_t* const other = &draws->targets[i];
        const uint32_t content = d3d12_draws_content(other);
        if (other->address != address || other->layers > 1u || other->width != width ||
            other->height != height || content <= *number || other->image.desc.sample_count > 1 ||
            !d3d12_draws_is_whole(other->image.desc.format) || d3d12_draws_is_smaller(other) ||
            liverpool_d3d12_texel_bits((DXGI_FORMAT)other->image.desc.format) != desc->texel_bits) {
            continue;
        }
        d3d12_textures_look(&draws->textures, &other->memory);
        if (other->memory.is_dirty || other->memory_buffer) {
            continue; /* the game, or a shader, wrote there since */
        }
        found = &other->image;
        *target = other;
        *number = content;
        *from_mip = 0;
    }
    for (i = 0;
         layer == 0 && draws->textures.written_count != 0 &&
         (i = d3d12_lookup_next(draws->textures.begins, draws->textures.ends, draws->textures.count,
                                address, address, i)) < draws->textures.count;
         i++) {
        d3d12_texture_t* const other = &draws->textures.textures[i];
        const d3d12_image_desc_t* const have = &other->desc.image;
        uint32_t level;
        if (other == texture || !other->is_written || !other->image.resource ||
            have->dimensions != 2 || other->desc.texel_bits != desc->texel_bits ||
            !d3d12_draws_is_whole(have->format)) {
            continue;
        }
        for (level = 0; level < have->mip_count; level++) {
            if (other->desc.address + other->desc.levels[level].offset == address &&
                (have->width >> level ? have->width >> level : 1u) == width &&
                (have->height >> level ? have->height >> level : 1u) == height &&
                other->level_numbers[level] > *number) {
                found = &other->image;
                *target = NULL;
                *number = other->level_numbers[level];
                *from_mip = level;
            }
        }
    }
    return found;
}

/* Whether the texture's format is none a picture of whole numbers can be looked at under, so that
 * what was written there as those is copied into it. */
static int d3d12_draws_is_renamed(d3d12_draws_t* draws, const d3d12_draw_image_t* image) {
    const d3d12_drawn_target_t* target;
    uint32_t layer;
    if (draws->whole_written == 0 || d3d12_draws_is_whole(image->format)) {
        return 0;
    }
    if (d3d12_draws_is_blocks(image->format)) {
        return 1;
    }
    target = d3d12_draws_find_drawn(draws, image, &layer);
    return target && d3d12_draws_is_whole(target->image.desc.format) &&
           liverpool_d3d12_typeless_format((DXGI_FORMAT)target->image.desc.format) !=
               liverpool_d3d12_typeless_format((DXGI_FORMAT)image->format);
}

/* What was written of the texture as whole numbers since it was last looked at is copied into it,
 * by way of a buffer: the bits stay. Nothing of the draw is set on the list yet. Returns 0 with
 * *@needs_submit. */
static int d3d12_draws_renamed(d3d12_draws_t* draws, d3d12_texture_t* texture, int* needs_submit) {
    const d3d12_texture_desc_t* const desc = &texture->desc;
    const uint32_t since = texture->renamed_fills == texture->fills ? texture->renamed_at : 0;
    d3d12_buffer_t* const scratch = &draws->buffers.scratch;
    uint32_t mip;
    uint32_t layer;
    *needs_submit = 0;
    if (!texture->image.resource || desc->image.dimensions != 2 || draws->whole_written < since) {
        return 1;
    }
    for (mip = 0; mip < desc->image.mip_count; mip++) {
        for (layer = 0; layer < desc->image.depth_or_layers; layer++) {
            uint32_t number = since;
            uint32_t from_mip = 0;
            d3d12_drawn_target_t* target;
            d3d12_image_t* const from =
                d3d12_draws_renamed_from(draws, texture, mip, layer, &number, &from_mip, &target);
            d3d12_image_upload_t rows;
            d3d12_image_upload_t from_rows;
            uint64_t at = 0;
            if (!from ||
                d3d12_image_upload_layout(&texture->image, &draws->device, mip, layer, &rows) ==
                    0 ||
                d3d12_image_upload_layout(from, &draws->device, from_mip, 0, &from_rows) == 0 ||
                rows.row_pitch != from_rows.row_pitch || rows.row_count != from_rows.row_count) {
                continue;
            }
            if (!d3d12_buffers_room(&draws->buffers, &draws->device,
                                    (uint64_t)rows.row_pitch * rows.row_count,
                                    D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &at, needs_submit)) {
                if (*needs_submit) {
                    return 0;
                }
                continue;
            }
            if (target) {
                if (target->cleared) {
                    d3d12_draws_clear_pending(draws, target);
                }
                target->used_frame = draws->frame;
                target->last_mark = 0;
            }
            d3d12_buffers_transition(scratch, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
            d3d12_image_copy_out(from, &draws->device, draws->list, from_mip, 0, scratch->resource,
                                 at, &from_rows.placed);
            d3d12_buffers_transition(scratch, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
            d3d12_image_upload_from(&texture->image, draws->list, scratch->resource, at, &rows);
            texture->level_numbers[mip] = number;
            texture->used_batch = draws->textures.batch;
            draws->renamed_copied++;
        }
    }
    texture->renamed_at = draws->draw_count;
    texture->renamed_fills = texture->fills;
    return 1;
}

/* What was cleared by its metadata and not drawn into since is cleared before it is read */
static void d3d12_draws_clear_pending(d3d12_draws_t* draws, d3d12_drawn_target_t* target) {
    target->cleared = 0;
    target->filled_draw = draws->draw_count;
    d3d12_draws_target_settle(draws, target);
    target->single_draw = target->written_draw - 1u;
    if (target->image.desc.usage & D3D12_IMAGE_DEPTH) {
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        ID3D12GraphicsCommandList_ClearDepthStencilView(
            draws->list, d3d12_descriptor_pool_handle(&draws->depth_views, target->view),
            D3D12_CLEAR_FLAG_DEPTH, target->clear_depth, 0, 0, NULL);
    } else {
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_ClearRenderTargetView(
            draws->list, d3d12_descriptor_pool_handle(&draws->colour_views, target->view),
            target->clear_colour, 0, NULL);
    }
}

/* --- Samples --- */

/* What was drawn last at @address, of the kind; NULL for nothing */
static d3d12_drawn_target_t* d3d12_draws_latest(d3d12_draws_t* draws, uint64_t address,
                                                int is_depth) {
    d3d12_drawn_target_t* found = NULL;
    uint32_t i;
    if (address == 0) {
        return NULL;
    }
    for (i = d3d12_draws_next_at(draws, address, 0); i < draws->target_count;
         i = d3d12_draws_next_at(draws, address, i + 1u)) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        if (target->address == address &&
            ((target->image.desc.usage & D3D12_IMAGE_DEPTH) != 0) == is_depth &&
            (!found ||
             draws->draw_count - target->last_draw < draws->draw_count - found->last_draw)) {
            found = target;
        }
    }
    return found;
}

/* Whether the device makes one of the samples of a pixel of @format by itself. It does not of
 * whole numbers, which have no mean. */
static int d3d12_draws_resolves(d3d12_draws_t* draws, uint16_t format) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support;
    memset(&support, 0, sizeof(support));
    support.Format = (DXGI_FORMAT)format;
    return SUCCEEDED(ID3D12Device_CheckFeatureSupport(
               draws->device.device, D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
           (support.Support1 & D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RESOLVE) != 0;
}

/* @to, as large as @from, is the mean of its samples */
static void d3d12_draws_resolve_image(d3d12_draws_t* draws, d3d12_image_t* from,
                                      d3d12_image_t* to) {
    uint32_t layer;
    d3d12_image_transition(from, draws->list, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    d3d12_image_transition(to, draws->list, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    for (layer = 0; layer < from->desc.depth_or_layers && layer < to->desc.depth_or_layers;
         layer++) {
        ID3D12GraphicsCommandList_ResolveSubresource(draws->list, to->resource, layer,
                                                     from->resource, layer,
                                                     (DXGI_FORMAT)from->desc.format);
    }
}

/* The colour target with one sample a pixel: itself, if it has no more. NULL if there is no
 * such image to be had. */
static d3d12_image_t* d3d12_draws_single(d3d12_draws_t* draws, d3d12_drawn_target_t* target) {
    if (target->cleared) {
        d3d12_draws_clear_pending(draws, target);
    }
    if (target->image.desc.sample_count <= 1) {
        return &target->image;
    }
    if ((target->image.desc.usage & D3D12_IMAGE_DEPTH) ||
        !d3d12_draws_resolves(draws, target->image.desc.format)) {
        return NULL;
    }
    if (!target->single.resource) {
        d3d12_image_desc_t desc = target->image.desc;
        desc.sample_count = 1;
        if (!d3d12_image_create(&target->single, &draws->device, &desc)) {
            return NULL;
        }
        target->single_draw = target->written_draw - 1u;
    }
    if (target->single_draw != target->written_draw) {
        d3d12_draws_resolve_image(draws, &target->image, &target->single);
        target->single_draw = target->written_draw;
    }
    return &target->single;
}

/* --- Textures drawn into a part at a time --- */

#define D3D12_DRAWS_LAYERS_NONE 0    /* nothing is known of its parts: by its address */
#define D3D12_DRAWS_LAYERS_TEXTURE 1 /* the texture's image has all of it */
#define D3D12_DRAWS_LAYERS_TARGET 2  /* all that is looked at is one target */

/* The draw before which what the target holds came there */
static uint32_t d3d12_draws_content(const d3d12_drawn_target_t* target) {
    return target->written_draw > target->filled_draw ? target->written_draw : target->filled_draw;
}

/* Whether the target's texels can be copied into the texture's as they are */
static int d3d12_draws_is_alike(const d3d12_drawn_target_t* target,
                                const d3d12_texture_desc_t* desc) {
    const DXGI_FORMAT format = (DXGI_FORMAT)target->image.desc.format;
    return liverpool_d3d12_typeless_format((DXGI_FORMAT)desc->image.format) ==
           ((target->image.desc.usage & D3D12_IMAGE_DEPTH)
                ? liverpool_d3d12_depth_resource_format(format)
                : liverpool_d3d12_typeless_format(format));
}

/* Whether a target can be copied into the texture: as many bits a texel in the same order, or a
 * plane of it that is, and as large as the game has it */
static int d3d12_draws_is_part(d3d12_draws_t* draws, const d3d12_drawn_target_t* target,
                               const d3d12_texture_desc_t* desc, uint32_t part, int is_stencil) {
    const int is_depth = (target->image.desc.usage & D3D12_IMAGE_DEPTH) != 0;
    const uint32_t mip = part % desc->image.mip_count;
    const uint32_t width = desc->image.width >> mip;
    const uint32_t height = desc->image.height >> mip;
    if (d3d12_draws_is_smaller(target)) {
        return 0;
    }
    if (!is_depth) {
        /* (one of more samples as their mean) */
        return !is_stencil && d3d12_draws_is_alike(target, desc) &&
               (target->image.desc.sample_count <= 1 ||
                d3d12_draws_resolves(draws, target->image.desc.format));
    }
    /* Depth is copied whole or not at all */
    return target->image.desc.sample_count <= 1 && target->width == (width ? width : 1u) &&
           target->height == (height ? height : 1u) &&
           ((!is_stencil && d3d12_draws_is_alike(target, desc)) ||
            d3d12_planes_fits(target->image.desc.format, desc->image.format, is_stencil));
}

/* One of the target's layers taken for the part of the texture it is, if it is one */
static void d3d12_draws_layers_take(d3d12_draws_t* draws, const d3d12_texture_t* texture,
                                    d3d12_layers_t* layers, uint32_t number, uint32_t layer,
                                    uint64_t address, int is_stencil) {
    const d3d12_drawn_target_t* const target = &draws->targets[number];
    const uint32_t part = d3d12_layers_part(&texture->desc, address, target->width, target->height);
    if (part == D3D12_LAYERS_PARTS ||
        !d3d12_draws_is_part(draws, target, &texture->desc, part, is_stencil)) {
        return;
    }
    if (texture->desc.image.dimensions == 3 &&
        (is_stencil || !d3d12_draws_is_alike(target, &texture->desc) ||
         (target->layers > 1u &&
          target->layer_bytes != d3d12_layers_slice_bytes(&texture->desc)))) {
        return; /* a slice is copied as it is, and the target's layers are as far apart */
    }
    if (layers->targets[part] != D3D12_LAYERS_NO_TARGET) {
        layers->has_twins = 1;
        if (d3d12_draws_content(&draws->targets[layers->targets[part]]) >=
            d3d12_draws_content(target)) {
            return;
        }
    } else {
        layers->drawn_parts++;
    }
    layers->is_stencil |= is_stencil;
    layers->targets[part] = (uint16_t)number;
    layers->target_layers[part] = (uint8_t)layer;
}

/* Which targets are parts of the texture. NULL when none is. */
static d3d12_layers_t* d3d12_draws_layers_map(d3d12_draws_t* draws, d3d12_texture_t* texture) {
    d3d12_layers_t* layers;
    uint32_t i;
    if (texture->targets_version == draws->targets_version && !texture->is_drawn) {
        return NULL;
    }
    if (texture->targets_version != draws->targets_version) {
        texture->targets_version = draws->targets_version;
        texture->is_drawn = 0;
        for (i = 0; i < draws->target_count && !texture->is_drawn; i++) {
            const d3d12_drawn_target_t* const target = &draws->targets[i];
            texture->is_drawn =
                (target->address >= texture->desc.address &&
                 target->address - texture->desc.address < texture->desc.bytes) ||
                (target->stencil_address >= texture->desc.address &&
                 target->stencil_address - texture->desc.address < texture->desc.bytes);
        }
        if (!texture->is_drawn) {
            return NULL;
        }
    }
    layers = d3d12_layers_of(&draws->layers, texture, draws->targets_version, draws->frame);
    if (layers->drawn_parts == ~0u) {
        layers->drawn_parts = 0;
        for (i = 0; i < draws->target_count; i++) {
            const d3d12_drawn_target_t* const target = &draws->targets[i];
            uint32_t layer;
            for (layer = 0; layer < target->layers; layer++) {
                const uint64_t on = (uint64_t)layer * target->layer_bytes;
                d3d12_draws_layers_take(draws, texture, layers, i, layer, target->address + on, 0);
                if (target->stencil_address != 0 && target->stencil_address != target->address) {
                    /* Its layers are told apart as the depth's are */
                    d3d12_draws_layers_take(
                        draws, texture, layers, i, layer,
                        target->stencil_address + (target->address & 0xffu) + on, 1);
                }
            }
        }
    }
    return layers->drawn_parts != 0 ? layers : NULL;
}

/* The target that is @part and newer than what shaders wrote of its level; NULL for none */
static d3d12_drawn_target_t* d3d12_draws_layers_target(d3d12_draws_t* draws,
                                                       const d3d12_layers_t* layers,
                                                       const d3d12_texture_t* texture,
                                                       uint32_t part) {
    const uint32_t number = layers->targets[part];
    d3d12_drawn_target_t* const target =
        number != D3D12_LAYERS_NO_TARGET ? &draws->targets[number] : NULL;
    return target && (target->cleared ||
                      d3d12_draws_content(target) >
                          texture->level_numbers[part % texture->desc.image.mip_count])
               ? target
               : NULL;
}

/* What was drawn since is copied into the texture's image, of the levels from @first on. Returns 0
 * when there is no such image, or with *@needs_submit. */
static int d3d12_draws_layers_copy(d3d12_draws_t* draws, const d3d12_draw_image_t* image,
                                   d3d12_layers_t* layers, d3d12_texture_t* texture,
                                   uint32_t first_mip, uint32_t mip_count, uint32_t first_layer,
                                   uint32_t layer_count, int* needs_submit) {
    const uint32_t levels = texture->desc.image.mip_count;
    d3d12_image_t* to;
    uint32_t mip;
    uint32_t layer;
    if (!texture->image.resource && layers->drawn_parts == d3d12_layers_parts(&texture->desc) &&
        d3d12_textures_image(&draws->textures, &draws->device, texture)) {
        /* All of it was drawn: what memory has there is not wanted */
        d3d12_textures_filled(&draws->textures, texture);
        texture->looked_at = draws->draw_count;
    }
    to = d3d12_draws_get_texture(draws, image, needs_submit);
    if (!to) {
        return 0;
    }
    if (layers->texture_fills != texture->fills) {
        memset(layers->copied, 0, sizeof(layers->copied));
        layers->texture_fills = texture->fills;
    }
    for (mip = first_mip; mip < first_mip + mip_count; mip++) {
        for (layer = first_layer; layer < first_layer + layer_count; layer++) {
            const uint32_t part = mip + layer * levels;
            d3d12_drawn_target_t* const target =
                d3d12_draws_layers_target(draws, layers, texture, part);
            D3D12_TEXTURE_COPY_LOCATION from;
            D3D12_TEXTURE_COPY_LOCATION at;
            D3D12_BOX box;
            d3d12_image_t* source;
            int is_whole;
            if (!target || target->last_draw == draws->draw_count) {
                /* (what this draw is drawn into is as it was before) */
                continue;
            }
            target->used_frame = draws->frame;
            if (target->cleared) {
                d3d12_draws_clear_pending(draws, target);
            } else if (draws->may_untile && d3d12_draws_target_pending(target) &&
                       !d3d12_draws_target_refresh(draws, target, needs_submit)) {
                return 0;
            }
            if (layers->copied[part] == d3d12_draws_content(target)) {
                continue;
            }
            target->last_mark = 0;
            if (layers->is_stencil || !d3d12_draws_is_alike(target, &texture->desc)) {
                d3d12_kernel_batch_t batch;
                batch.device = &draws->device;
                batch.list = draws->list;
                batch.stream = &draws->stream;
                batch.descriptors = &draws->descriptors;
                batch.buffers = &draws->buffers;
                draws->pipeline = NULL; /* not set after this */
                if (!d3d12_planes_copy(&draws->planes, &batch, &target->image,
                                       layers->target_layers[part], layers->is_stencil, to, mip,
                                       layer, needs_submit)) {
                    if (*needs_submit) {
                        return 0;
                    }
                    continue; /* more than there is room for */
                }
                layers->copied[part] = d3d12_draws_content(target);
                draws->parts_copied++;
                continue;
            }
            source = d3d12_draws_single(draws, target);
            if (!source) {
                continue;
            }
            if (to->desc.dimensions == 3 && !draws->device.caps.copies_between_dimensions) {
                /* (a volume's slices are whole ones of its one level: d3d12_layers_parts) */
                if (!d3d12_draws_slice_through(draws, to, d3d12_image_subresource(to, mip, layer),
                                               layer, source, layers->target_layers[part], 1,
                                               needs_submit)) {
                    if (*needs_submit) {
                        return 0;
                    }
                    continue; /* more than there is room for */
                }
                layers->copied[part] = d3d12_draws_content(target);
                draws->parts_copied++;
                continue;
            }
            layers->copied[part] = d3d12_draws_content(target);
            memset(&from, 0, sizeof(from));
            from.pResource = source->resource;
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            from.SubresourceIndex = layers->target_layers[part];
            at = from;
            at.pResource = to->resource;
            at.SubresourceIndex = d3d12_image_subresource(to, mip, layer);
            memset(&box, 0, sizeof(box));
            box.right = texture->desc.image.width >> mip;
            box.bottom = texture->desc.image.height >> mip;
            box.right = box.right ? box.right : 1u;
            box.bottom = box.bottom ? box.bottom : 1u;
            box.back = 1;
            is_whole = target->width == box.right && target->height == box.bottom;
            d3d12_image_transition(source, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
            d3d12_image_transition(to, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
            /* (a volume's slice is how deep in its level it goes) */
            ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &at, 0, 0,
                                                        to->desc.dimensions == 3 ? layer : 0u,
                                                        &from, is_whole ? NULL : &box);
            draws->batch_now.slices_direct += to->desc.dimensions == 3;
            draws->parts_copied++;
        }
    }
    return 1;
}

/* How a texture of several levels or layers, that was drawn into, is to be looked at:
 * D3D12_DRAWS_LAYERS_*, with the one target it is all in in *@part and its layer, or in how many
 * levels from its first there is something in *@drawn_mips, if any was drawn. What was drawn is
 * then in the texture's image. With *@needs_submit as elsewhere. */
static int d3d12_draws_layers(d3d12_draws_t* draws, const d3d12_draw_image_t* image, int is_written,
                              d3d12_drawn_target_t** part, uint32_t* part_layer,
                              uint32_t* drawn_mips, int* needs_submit) {
    d3d12_texture_t* texture;
    d3d12_layers_t* layers;
    d3d12_drawn_target_t* only = NULL;
    uint32_t drawn = 0;
    uint32_t levels;
    uint32_t first_mip;
    uint32_t mip_count;
    uint32_t first_layer;
    uint32_t layer_count;
    uint32_t mip;
    uint32_t layer;
    *needs_submit = 0;
    if (!draws->textures.host || image->is_plain || draws->target_count == 0) {
        return D3D12_DRAWS_LAYERS_NONE;
    }
    texture = d3d12_draws_find_texture(draws, image)->texture;
    if (!texture || d3d12_layers_parts(&texture->desc) == 0) {
        return D3D12_DRAWS_LAYERS_NONE;
    }
    layers = d3d12_draws_layers_map(draws, texture);
    if (!layers) {
        return D3D12_DRAWS_LAYERS_NONE;
    }
    /* What of it is looked at, as d3d12_draws_memory_view has it */
    levels = texture->desc.image.mip_count;
    layer_count = texture->desc.image.depth_or_layers;
    first_mip = image->first_mip < levels ? image->first_mip : levels - 1u;
    mip_count = is_written ? 1u : levels - first_mip;
    if (!is_written && image->mip_count != 0 && image->mip_count < mip_count) {
        mip_count = image->mip_count;
    }
    first_layer = 0;
    if (!is_written && texture->desc.image.dimensions != 3) { /* (a volume is read whole) */
        first_layer = image->first_layer < layer_count ? image->first_layer : layer_count - 1u;
        layer_count -= first_layer;
        if (image->layer_count != 0 && image->layer_count < layer_count) {
            layer_count = image->layer_count;
        }
    }
    for (mip = first_mip; mip < first_mip + mip_count; mip++) {
        int is_there = texture->level_numbers[mip] != 0;
        for (layer = first_layer; layer < first_layer + layer_count; layer++) {
            d3d12_drawn_target_t* const target =
                d3d12_draws_layers_target(draws, layers, texture, mip + layer * levels);
            if (target) {
                only = target;
                *part_layer = layers->target_layers[mip + layer * levels];
                drawn++;
                is_there = 1;
            }
        }
        if (!is_there && mip != first_mip) {
            /* A level nothing was made of: the game does not get as far, or has not yet */
            break;
        }
    }
    if (drawn == 0) {
        /* Its parts elsewhere are not what is looked at */
        return first_mip == 0 && first_layer == 0 ? D3D12_DRAWS_LAYERS_NONE
                                                  : D3D12_DRAWS_LAYERS_TEXTURE;
    }
    mip_count = mip - first_mip;
    if (!is_written && drawn == 1u && mip_count == 1u && layer_count == 1u &&
        only->last_draw != draws->draw_count) {
        *part = only;
        if (draws->may_untile && !only->cleared && d3d12_draws_target_pending(only)) {
            d3d12_draws_target_refresh(draws, only, needs_submit);
        }
        return D3D12_DRAWS_LAYERS_TARGET;
    }
    if (!d3d12_draws_layers_copy(draws, image, layers, texture, first_mip, mip_count, first_layer,
                                 layer_count, needs_submit)) {
        return D3D12_DRAWS_LAYERS_NONE;
    }
    *drawn_mips = mip_count;
    return D3D12_DRAWS_LAYERS_TEXTURE;
}

/* A view of what was drawn where the texture is, or of @part if that is not NULL
 * (d3d12_draws_layers), in the state to be read. Returns 0 when there
 * is none the shader can read: nothing drawn there, a texture of another kind, or one this
 * draw writes. */
static int d3d12_draws_drawn_view(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                  const d3d12_draw_image_t* image, d3d12_drawn_target_t* part,
                                  uint32_t part_layer, const d3d12_draws_slot_t* slot) {
    /* Red is the second component; the rest nought, nought and one */
    static const uint8_t from_green[4] = {1, 4, 4, 5};
    uint32_t layer = part_layer;
    d3d12_drawn_target_t* const target = part ? part : d3d12_draws_find_drawn(draws, image, &layer);
    const uint8_t* order = NULL;
    d3d12_image_t* read;
    d3d12_image_view_desc_t view;
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    int multisampled;
    int is_depth;
    if (!target || target->written_draw == draws->draw_count ||
        d3d12_draws_is_blocks(image->format)) {
        return 0;
    }
    if (!part && d3d12_draws_written_after(draws, image, target)) {
        return 0;
    }
    if (!part && draws->textures.host &&
        draws->frame - target->drawn_frame > D3D12_DRAWS_STALE_FRAMES &&
        (target->width != image->width || target->height != image->height)) {
        return 0;
    }
    multisampled = resource->kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS ||
                   resource->kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY;
    read = &target->image;
    if (multisampled != (target->image.desc.sample_count > 1)) {
        read = multisampled ? NULL : d3d12_draws_single(draws, target);
        if (!read) {
            return 0;
        }
    }
    memset(&view, 0, sizeof(view));
    switch (resource->kind) {
    case DXIL_RESOURCE_KIND_TEXTURE_2D:
    case DXIL_RESOURCE_KIND_TEXTURE_2D_MS:
        view.view_kind = D3D12_IMAGE_VIEW_2D;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
    case DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY:
        view.view_kind = D3D12_IMAGE_VIEW_2D_ARRAY;
        break;
    default:
        return 0;
    }
    view.mip_count = 1;
    view.first_layer = (uint16_t)layer;
    view.layer_count = 1;
    is_depth = (target->image.desc.usage & D3D12_IMAGE_DEPTH) != 0;
    if (is_depth) {
        if (image->address == target->stencil_address &&
            liverpool_d3d12_stencil_view_format((DXGI_FORMAT)target->image.desc.format) !=
                DXGI_FORMAT_UNKNOWN) {
            view.stencil = 1;
            order = from_green;
        }
        if (d3d12_draws_number_class(image->number_format) !=
            (unsigned)(view.stencil ? DXIL_SIGNATURE_UINT32 : DXIL_SIGNATURE_FLOAT32)) {
            return 0;
        }
    } else if (image->format != target->image.desc.format) {
        const DXGI_FORMAT family = liverpool_d3d12_typeless_format((DXGI_FORMAT)image->format);
        if ((target->image.desc.usage & D3D12_IMAGE_MUTABLE) &&
            family == liverpool_d3d12_typeless_format((DXGI_FORMAT)target->image.desc.format)) {
            view.format = image->format;
        } else if (d3d12_draws_number_class(image->number_format) !=
                   d3d12_draws_number_class(target->number_format)) {
            return 0;
        }
    }
    view.component_mapping = liverpool_d3d12_component_mapping(image->swizzle, order);
    if (target->cleared) {
        d3d12_draws_clear_pending(draws, target);
    }
    target->used_frame = draws->frame;
    target->last_mark = 0;
    if (!(is_depth && target->last_draw == draws->draw_count)) {
        /* This draw's own depth target is in a state to be tested against as well */
        d3d12_image_transition(read, draws->list, D3D12_DRAWS_SAMPLED);
    }
    if (d3d12_draws_wants_view(draws, slot, read, D3D12_VIEW_NAME_SAMPLED, &view, &descriptor)) {
        d3d12_image_view_sampled(read, &draws->device, &view, descriptor);
    }
    if (d3d12_draws_is_smaller(target)) {
        draws->smaller_images |= 1u << resource->lower;
    }
    return 1;
}

/* A view of the texture as the game's memory has it, read from there first if it has to be.
 * With @drawn_mips it holds what was drawn into it (d3d12_draws_layers), in that many levels.
 * Returns 0 for none, or with *@needs_submit. */
static int d3d12_draws_memory_view(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                   const d3d12_draw_image_t* image, uint32_t drawn_mips,
                                   const d3d12_draws_slot_t* slot, int* needs_submit) {
    d3d12_image_view_desc_t view;
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    d3d12_image_t* made;
    uint32_t layers;
    if (!draws->textures.host) {
        return 0;
    }
    memset(&view, 0, sizeof(view));
    switch (resource->kind) {
    case DXIL_RESOURCE_KIND_TEXTURE_2D:
        view.view_kind = D3D12_IMAGE_VIEW_2D;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        view.view_kind = D3D12_IMAGE_VIEW_2D_ARRAY;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_3D:
        view.view_kind = D3D12_IMAGE_VIEW_3D;
        break;
    default:
        return 0;
    }
    made = d3d12_draws_get_texture(draws, image, needs_submit);
    if (!made || (view.view_kind == D3D12_IMAGE_VIEW_3D) != (made->desc.dimensions == 3)) {
        return 0;
    }
    layers = made->desc.dimensions == 3 ? 1u : made->desc.depth_or_layers;
    view.first_mip = image->first_mip < made->desc.mip_count ? image->first_mip
                                                             : (uint8_t)(made->desc.mip_count - 1u);
    view.mip_count = image->mip_count;
    if (view.mip_count == 0 || view.mip_count > made->desc.mip_count - view.first_mip) {
        view.mip_count = (uint8_t)(made->desc.mip_count - view.first_mip);
    }
    if (drawn_mips != 0 && view.mip_count > drawn_mips) {
        view.mip_count = (uint8_t)drawn_mips;
    }
    view.first_layer = image->first_layer < layers ? image->first_layer : (uint16_t)(layers - 1u);
    view.layer_count = image->layer_count;
    if (view.layer_count == 0 || view.layer_count > layers - view.first_layer) {
        view.layer_count = (uint16_t)(layers - view.first_layer);
    }
    view.component_mapping = liverpool_d3d12_component_mapping(image->swizzle, NULL);
    if (made->desc.usage & D3D12_IMAGE_MUTABLE) {
        view.format = image->format;
    }
    made->read_number = draws->draw_count;
    d3d12_image_transition(made, draws->list, D3D12_DRAWS_SAMPLED);
    if (d3d12_draws_wants_view(draws, slot, made, D3D12_VIEW_NAME_SAMPLED, &view, &descriptor)) {
        d3d12_image_view_sampled(made, &draws->device, &view, descriptor);
    }
    return 1;
}

/* The format of the target that is where @image is, when it can be viewed as @image's: the image
 * is then that target under another number format. Else its own. */
static uint16_t d3d12_draws_format_there(d3d12_draws_t* draws, const d3d12_draw_image_t* image) {
    const d3d12_drawn_target_t* found = NULL;
    uint32_t i;
    for (i = d3d12_draws_next_at(draws, image->address, 0); i < draws->target_count;
         i = d3d12_draws_next_at(draws, image->address, i + 1u)) {
        const d3d12_drawn_target_t* const target = &draws->targets[i];
        const d3d12_image_desc_t* const desc = &target->image.desc;
        if (target->address == image->address && target->width == image->width &&
            target->height == image->height && desc->sample_count == 1 &&
            (desc->usage & D3D12_IMAGE_MUTABLE) &&
            liverpool_d3d12_typeless_format((DXGI_FORMAT)desc->format) ==
                liverpool_d3d12_typeless_format((DXGI_FORMAT)image->format) &&
            (!found || target->last_draw > found->last_draw)) {
            found = target;
        }
    }
    return found ? found->image.desc.format : image->format;
}

/* Whether shaders can write the image: as it is stored, not through the sRGB curve, as the console
 * does. A view of a format the device does not write would lose it. */
static int d3d12_draws_is_writable(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                   const d3d12_draw_image_t* image) {
    return d3d12_device_writes(&draws->device, d3d12_draws_plain_format(image->format)) &&
           d3d12_draws_number_class(image->number_format) == resource->component;
}

/* The target that an image of a single picture is; as d3d12_draws_target has it */
static uint32_t d3d12_draws_picture(d3d12_draws_t* draws, const d3d12_draw_image_t* image,
                                    int is_refreshed) {
    d3d12_draw_target_t wanted;
    memset(&wanted, 0, sizeof(wanted));
    wanted.address = image->address;
    wanted.width = image->width;
    wanted.height = image->height;
    wanted.memory_words = image->words;
    return d3d12_draws_target(draws, &wanted, d3d12_draws_format_there(draws, image), 1, 0, 0.0f,
                              is_refreshed);
}

/* A few texels the game draws now and then are a result it reads with the CPU: Unreal Engine's sky
 * light is nine, computed when a level starts and read from the target's memory, and all that
 * moves is lit by them. One drawn into every frame or every few is not: that is the option's
 * (results_are_all), as is what shaders write (@is_written). The same rule as the Vulkan
 * renderer's (texture_cache.cpp: FindRenderTarget). */
#define D3D12_DRAWS_RESULT_TEXELS 64u
#define D3D12_DRAWS_RESULT_FRAMES 60u
static void d3d12_draws_note_result(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                    int is_written) {
    const uint32_t frame = draws->frame + 1u; /* (they count from 1) */
    const d3d12_texture_desc_t* const desc = &target->memory.desc;
    const int is_rare = !is_written &&
                        (uint64_t)target->width * target->height <= D3D12_DRAWS_RESULT_TEXELS &&
                        target_frames_rare(&target->frames, frame, D3D12_DRAWS_RESULT_FRAMES);
    target_frames_draw(&target->frames, frame);
    if ((is_rare || (draws->results_are_all && (!desc->is_tiled || target->width <= 8u))) &&
        target->is_result == D3D12_DRAWS_RESULT_NONE && desc->bytes != 0 &&
        !d3d12_draws_is_smaller(target) && d3d12_results_fits(&draws->brought, desc)) {
        target->is_result = D3D12_DRAWS_RESULT_WANTED;
        draws->results_wanted++;
    }
}

/* A view of an image for a shader to write. One of a single picture is a target, as what is
 * drawn into is; one with levels, layers or depth is a texture. Returns 0 for none, or with
 * *@needs_submit. */
static int d3d12_draws_written_view(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                    const d3d12_draw_image_t* image, const d3d12_draws_slot_t* slot,
                                    int* needs_submit) {
    d3d12_image_view_desc_t view;
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    d3d12_image_t* made;
    *needs_submit = 0;
    if (draws->written_image_count == DXIL_EMIT_IMAGES_MAX ||
        !d3d12_draws_is_writable(draws, resource, image)) {
        return 0;
    }
    memset(&view, 0, sizeof(view));
    view.view_kind = resource->kind == DXIL_RESOURCE_KIND_TEXTURE_2D   ? D3D12_IMAGE_VIEW_2D
                     : resource->kind == DXIL_RESOURCE_KIND_TEXTURE_3D ? D3D12_IMAGE_VIEW_3D
                                                                       : D3D12_IMAGE_VIEW_2D_ARRAY;
    view.mip_count = 1;
    view.layer_count = 1;
    if (image->is_plain) {
        d3d12_drawn_target_t* target;
        const uint32_t number = d3d12_draws_picture(draws, image, 0);
        if (number == D3D12_DRAWS_TARGETS) {
            return 0;
        }
        target = &draws->targets[number];
        if (!d3d12_draws_target_written(draws, target)) {
            return 0;
        }
        if (target->cleared) {
            d3d12_draws_clear_pending(draws, target);
        }
        target->used_frame = draws->frame;
        target->drawn_frame = draws->frame;
        target->last_mark = 0;
        target->last_draw = draws->draw_count;
        target->written_draw = draws->draw_count;
        if (target->image.desc.format == image->format) {
            target->number_format = image->number_format;
        }
        if (draws->brought.resource) {
            d3d12_draws_note_result(draws, target, 1);
        }
        if (d3d12_draws_is_smaller(target)) {
            draws->smaller_images |= 1u << resource->lower;
        }
        made = &target->image;
    } else {
        if (!draws->textures.host) {
            return 0;
        }
        if (d3d12_draws_is_whole(image->format)) {
            draws->whole_written = draws->draw_count;
        }
        made = d3d12_textures_get(&draws->textures, &draws->device, draws->list, &draws->stream,
                                  image->words, draws->frame, draws->draw_count, needs_submit);
        if (!made || (view.view_kind == D3D12_IMAGE_VIEW_3D) != (made->desc.dimensions == 3) ||
            image->first_mip >= made->desc.mip_count) {
            return 0;
        }
        view.first_mip = image->first_mip;
        if (view.first_mip < D3D12_TEXTURES_LEVELS) {
            d3d12_textures_of(made)->level_numbers[view.first_mip] = draws->draw_count;
        }
        if (made->desc.dimensions == 3) {
            const uint32_t depth = (uint32_t)made->desc.depth_or_layers >> view.first_mip;
            view.layer_count = (uint16_t)(depth ? depth : 1u);
        } else {
            const uint32_t layers = made->desc.depth_or_layers;
            view.first_layer =
                image->first_layer < layers ? image->first_layer : (uint16_t)(layers - 1u);
            view.layer_count = image->layer_count;
            if (view.layer_count == 0 || view.layer_count > layers - view.first_layer) {
                view.layer_count = (uint16_t)(layers - view.first_layer);
            }
        }
    }
    view.format = d3d12_draws_plain_format(image->format);
    if (d3d12_draws_wants_view(draws, slot, made, D3D12_VIEW_NAME_WRITTEN, &view, &descriptor)) {
        d3d12_image_view_written(made, &draws->device, &view, descriptor);
    }
    draws->written_images[draws->written_image_count].image = made;
    draws->written_images[draws->written_image_count].mip = view.first_mip;
    draws->written_images[draws->written_image_count].first_layer = view.first_layer;
    draws->written_images[draws->written_image_count].layer_count =
        made->desc.dimensions == 3 ? 1u : view.layer_count;
    draws->written_images[draws->written_image_count].is_apart = 0;
    draws->written_image_count++;
    draws->writes = 1;
    return 1;
}

/* One level's layers of an image between being sampled and being written */
static void d3d12_draws_level_barrier(d3d12_draws_t* draws, uint32_t number, int to_written) {
    d3d12_image_t* const image = draws->written_images[number].image;
    uint32_t layer;
    for (layer = 0; layer < draws->written_images[number].layer_count; layer++) {
        D3D12_RESOURCE_BARRIER barrier;
        memset(&barrier, 0, sizeof(barrier));
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = image->resource;
        barrier.Transition.Subresource =
            d3d12_image_subresource(image, draws->written_images[number].mip,
                                    draws->written_images[number].first_layer + layer);
        barrier.Transition.StateBefore =
            to_written ? D3D12_DRAWS_SAMPLED : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        barrier.Transition.StateAfter =
            to_written ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_DRAWS_SAMPLED;
        ID3D12GraphicsCommandList_ResourceBarrier(draws->list, 1, &barrier);
    }
}

/* Everything the draw or dispatch reads and writes is in the state it is read or written in.
 * A shader that makes a level of an image from the one before has them in two. */
static void d3d12_draws_ready(d3d12_draws_t* draws) {
    uint32_t i;
    for (i = 0; i < draws->written_image_count; i++) {
        d3d12_image_t* const image = draws->written_images[i].image;
        if (image->read_number == draws->draw_count) {
            draws->written_images[i].is_apart = 1;
            d3d12_draws_level_barrier(draws, i, 1);
        } else {
            d3d12_image_transition(image, draws->list, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
    }
    d3d12_buffers_ready(&draws->buffers, draws->list, draws->writes);
}

static void d3d12_draws_done(d3d12_draws_t* draws) {
    uint32_t i;
    for (i = 0; i < draws->written_image_count; i++) {
        if (draws->written_images[i].is_apart) {
            d3d12_draws_level_barrier(draws, i, 0);
        }
    }
}

/* A buffer's view for a shader to write. The same results. */
static int d3d12_draws_written_buffer(d3d12_draws_t* draws, const d3d12_draw_buffer_t* buffer,
                                      const d3d12_draws_slot_t* slot, int* needs_submit) {
    const uint64_t address = buffer->is_gds ? draws->gds : (uint64_t)(size_t)buffer->data;
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    d3d12_buffer_t* made;
    *needs_submit = 0;
    if (address == 0 || buffer->bytes < 4u || (buffer->is_host && !buffer->is_gds)) {
        return 0;
    }
    made = d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream, address,
                             buffer->bytes, 1, needs_submit);
    if (!made || ((address - made->begin) & (D3D12_DRAWS_BUFFER_ALIGNMENT - 1u)) != 0) {
        return 0;
    }
    if (d3d12_draws_wants_bytes(draws, slot, made->resource_number, D3D12_VIEW_NAME_BUFFER_WRITTEN,
                                address - made->begin, buffer->bytes, &descriptor)) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
        memset(&desc, 0, sizeof(desc));
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        desc.Buffer.FirstElement = (address - made->begin) / 4u;
        desc.Buffer.NumElements = buffer->bytes / 4u;
        desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        ID3D12Device_CreateUnorderedAccessView(draws->device.device, made->resource, NULL, &desc,
                                               descriptor);
    }
    draws->gds_is_new |= buffer->is_gds != 0;
    d3d12_draws_buffer_written(draws, address, buffer->bytes);
    d3d12_buffers_use(&draws->buffers, made, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    draws->writes = 1;
    return 1;
}

/* The stage's buffer of @resource; NULL for one that is not there */
static const d3d12_draw_buffer_t* d3d12_draws_stage_buffer(
    const d3d12_draws_t* draws, const d3d12_draw_stage_t* stage,
    const dxil_resource_binding_t* resource) {
    const int is_buffer =
        resource->type == DXIL_RESOURCE_SRV_RAW || resource->type == DXIL_RESOURCE_UAV_RAW;
    if (!is_buffer || resource->space != 0 || resource->lower >= stage->buffer_count) {
        return NULL;
    }
    return stage->buffers[resource->lower].is_draw_start ? &draws->draw_start
                                                         : &stage->buffers[resource->lower];
}

/* The memory shaders write that a stage has a hand in, found or given buffers before any of it
 * is bound: what is written (@writes) and then what is read, as one can become part of the
 * other. Returns 0 with *@needs_submit. */
static int d3d12_draws_gather(d3d12_draws_t* draws, const d3d12_draw_stage_t* stage, int writes,
                              int* needs_submit) {
    uint32_t i;
    *needs_submit = 0;
    for (i = 0; stage->shader && i < stage->shader->resource_count; i++) {
        const dxil_resource_binding_t* const resource = &stage->shader->resources[i];
        const d3d12_draw_buffer_t* const buffer = d3d12_draws_stage_buffer(draws, stage, resource);
        const int is_written = resource->type == DXIL_RESOURCE_UAV_RAW;
        if (!buffer || !buffer->data || buffer->is_host || buffer->is_gds || buffer->bytes < 4u ||
            is_written != writes) {
            continue;
        }
        d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                          (uint64_t)(size_t)buffer->data, buffer->bytes, is_written, needs_submit);
        if (*needs_submit) {
            return 0;
        }
    }
    /* Pictures that are written or read where memory is newer than what was drawn there, the same
     */
    for (i = 0; draws->textures.host && (writes || draws->targets_pending) && stage->shader &&
                i < stage->shader->resource_count;
         i++) {
        const dxil_resource_binding_t* const resource = &stage->shader->resources[i];
        const int is_written = resource->type == DXIL_RESOURCE_UAV_TYPED;
        const d3d12_draw_image_t* image;
        d3d12_drawn_target_t* target = NULL;
        if (resource->space != 1 || resource->lower >= stage->image_count ||
            (!is_written && resource->type != DXIL_RESOURCE_SRV_TYPED) || is_written != writes) {
            continue;
        }
        image = &stage->images[resource->lower];
        if (image->address == 0 || !image->is_plain) {
            continue;
        }
        if (is_written) {
            const uint32_t number = d3d12_draws_is_writable(draws, resource, image)
                                        ? d3d12_draws_picture(draws, image, 1)
                                        : D3D12_DRAWS_TARGETS;
            target = number != D3D12_DRAWS_TARGETS ? &draws->targets[number] : NULL;
        } else {
            uint32_t layer;
            target = d3d12_draws_find_drawn(draws, image, &layer);
            if (target && (target->memory.desc.bytes == 0 || !d3d12_draws_target_pending(target) ||
                           target->width != image->width || target->height != image->height)) {
                target = NULL;
            }
        }
        /* (one the draw itself is drawn into was seen to before) */
        if (target && target->last_draw != draws->draw_count &&
            !d3d12_draws_target_refresh(draws, target, needs_submit)) {
            return 0;
        }
    }
    /* Textures of such memory, while nothing of the draw is set: to fill one is a dispatch */
    for (i = 0; !writes && (draws->buffers.count != 0 || draws->target_count != 0) &&
                draws->textures.host && stage->shader && i < stage->shader->resource_count;
         i++) {
        const dxil_resource_binding_t* const resource = &stage->shader->resources[i];
        if (resource->space == 1 && resource->lower < stage->image_count &&
            (resource->type == DXIL_RESOURCE_SRV_TYPED ||
             resource->type == DXIL_RESOURCE_UAV_TYPED)) {
            const d3d12_draw_image_t* const image = &stage->images[resource->lower];
            const int is_written = resource->type == DXIL_RESOURCE_UAV_TYPED;
            d3d12_drawn_target_t* part = NULL;
            uint32_t part_layer = 0;
            uint32_t drawn_mips = 0;
            int way;
            int is_renamed;
            if (image->address == 0) {
                continue;
            }
            is_renamed = !is_written && d3d12_draws_is_renamed(draws, image);
            draws->may_untile = 1;
            way = d3d12_draws_layers(draws, image, is_written, &part, &part_layer, &drawn_mips,
                                     needs_submit);
            draws->may_untile = 0;
            if (*needs_submit) {
                return 0;
            }
            if (is_renamed ||
                (draws->buffers.count != 0 && !(is_written && image->is_plain) &&
                 (way == D3D12_DRAWS_LAYERS_TEXTURE ||
                  (way == D3D12_DRAWS_LAYERS_NONE && d3d12_draws_is_memory(draws, image))))) {
                draws->may_untile = 1;
                d3d12_draws_get_texture(draws, image, needs_submit);
                draws->may_untile = 0;
                if (*needs_submit) {
                    return 0;
                }
            }
            if (is_renamed) {
                d3d12_texture_t* const texture = d3d12_draws_find_texture(draws, image)->texture;
                if (texture && !d3d12_draws_renamed(draws, texture, needs_submit)) {
                    return 0;
                }
            }
        }
    }
    return 1;
}

/* What the stage writes is said before anything it reads is bound, once all has its buffer: a
 * buffer can not be both at once, and what is read of one that is written is copied aside
 * (d3d12_draws_read), whichever of the two the shader has first */
static void d3d12_draws_say_written(d3d12_draws_t* draws, const d3d12_draw_stage_t* stage) {
    uint32_t i;
    for (i = 0; stage->shader && i < stage->shader->resource_count; i++) {
        const dxil_resource_binding_t* const resource = &stage->shader->resources[i];
        const d3d12_draw_buffer_t* const buffer = d3d12_draws_stage_buffer(draws, stage, resource);
        d3d12_buffer_t* made;
        int needs_submit = 0;
        if (resource->type != DXIL_RESOURCE_UAV_RAW || !buffer || !buffer->data ||
            buffer->is_host || buffer->is_gds || buffer->bytes < 4u) {
            continue;
        }
        made = d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                                 (uint64_t)(size_t)buffer->data, buffer->bytes, 1, &needs_submit);
        if (made) {
            d3d12_buffers_use(&draws->buffers, made, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
    }
}

/* A draw or dispatch is begun: nothing is used by it yet */
static void d3d12_draws_begin_use(d3d12_draws_t* draws) {
    draws->is_own_pending = 0;
    draws->buffers.now = draws->draw_count;
    d3d12_buffers_begin(&draws->buffers);
    draws->written_image_count = 0;
    draws->writes = 0;
}

/* A sampler where the game gives none */
static void d3d12_draws_plain_sampler(D3D12_SAMPLER_DESC* sampler, int compares) {
    sampler->Filter =
        compares ? D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler->AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler->AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler->AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler->MaxAnisotropy = 1;
    sampler->ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler->MaxLOD = D3D12_FLOAT32_MAX;
}

/* A view of @bytes of a buffer from @place on, for a shader to read words of */
static void d3d12_draws_raw_view(d3d12_draws_t* draws, const d3d12_draws_place_t* place,
                                 uint32_t bytes, D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    D3D12_SHADER_RESOURCE_VIEW_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Buffer.FirstElement = place->offset / 4u;
    desc.Buffer.NumElements = bytes / 4u;
    desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    ID3D12Device_CreateShaderResourceView(draws->device.device, place->resource, &desc, descriptor);
}

/* The same in a draw's table */
static void d3d12_draws_raw_slot(d3d12_draws_t* draws, const d3d12_draws_place_t* place,
                                 uint32_t bytes, const d3d12_draws_slot_t* slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    if (d3d12_draws_wants_bytes(draws, slot, place->resource_number, D3D12_VIEW_NAME_BUFFER,
                                place->offset, bytes, &descriptor)) {
        d3d12_draws_raw_view(draws, place, bytes, descriptor);
    }
}

/* The noted draw's run of positions, for its shader to write, or the two words that say which
 * vertices it holds */
static int d3d12_draws_positions_view(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                      const d3d12_draws_slot_t* slot, int* needs_submit) {
    const d3d12_motion_draw_t* const noted = draws->motion_draw;
    if (resource->type == DXIL_RESOURCE_UAV_RAW) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
        D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
        /* (it has no number: another place each time) */
        d3d12_draws_wants_bytes(draws, slot, 0, D3D12_VIEW_NAME_BUFFER_WRITTEN, 0, 0, &descriptor);
        memset(&desc, 0, sizeof(desc));
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        desc.Buffer.FirstElement = (uint64_t)noted->now * 4u;
        desc.Buffer.NumElements = noted->places * 4u;
        desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        ID3D12Device_CreateUnorderedAccessView(draws->device.device, draws->motion.positions, NULL,
                                               &desc, descriptor);
        d3d12_motion_use(&draws->motion, draws->list, D3D12_MOTION_LIST_WRITTEN);
    } else {
        d3d12_draws_place_t place;
        uint32_t words[4];
        words[0] = noted->lowest;
        words[1] = noted->count;
        words[2] = 0;
        words[3] = 0;
        if (!d3d12_draws_read(draws, (uint64_t)(size_t)words, 1, sizeof(words),
                              D3D12_DRAWS_BUFFER_ALIGNMENT, D3D12_DRAWS_SAMPLED, &place,
                              needs_submit)) {
            return 0;
        }
        d3d12_draws_raw_slot(draws, &place, sizeof(words), slot);
    }
    return 1;
}

/* How much smaller the frame is drawn, and which of the stage's images are, for a shader that
 * counts in pixels (dxil_ir_program_t's scale_buffer) */
static int d3d12_draws_scale(d3d12_draws_t* draws, int is_compute, const d3d12_draws_slot_t* slot,
                             int* needs_submit) {
    struct {
        float image_scale;
        float image_unscale;
        float pixel_unscale;
        float nought;
        uint32_t images[4];
    } words;
    d3d12_draws_place_t place;
    memset(&words, 0, sizeof(words));
    words.image_scale =
        draws->render_width != 0 ? (float)draws->render_width / (float)draws->frame_width : 1.0f;
    words.image_unscale = 1.0f / words.image_scale;
    words.pixel_unscale = !is_compute && draws->is_pass_smaller ? words.image_unscale : 1.0f;
    words.images[0] = draws->smaller_images;
    if (!d3d12_draws_read(draws, (uint64_t)(size_t)&words, 1, sizeof(words),
                          D3D12_DRAWS_BUFFER_ALIGNMENT, D3D12_DRAWS_SAMPLED, &place,
                          needs_submit)) {
        return 0;
    }
    d3d12_draws_raw_slot(draws, &place, sizeof(words), slot);
    return 1;
}

/* The stage's samplers as the game has them, and their table: the last draw's where they are the
 * same. Returns 0 with *@needs_submit. */
static int d3d12_draws_samplers(d3d12_draws_t* draws, const d3d12_draw_stage_t* stage,
                                const d3d12_pipeline_layout_t* layout, unsigned number,
                                uint32_t table_stage, D3D12_GPU_DESCRIPTOR_HANDLE* gpu,
                                int* needs_submit) {
    enum { IS_PASSED_OVER, IS_PLAIN, IS_THE_GAMES, COMPARES = 4 };
    const d3d12_shader_t* const shader = stage->shader;
    const uint32_t count = layout->stages[number].sampler_descriptors < D3D12_SAMPLER_TABLE_SAMPLERS
                               ? layout->stages[number].sampler_descriptors
                               : D3D12_SAMPLER_TABLE_SAMPLERS;
    d3d12_stage_sampler_t wanted[D3D12_SAMPLER_TABLE_SAMPLERS];
    D3D12_SAMPLER_DESC samplers[D3D12_SAMPLER_TABLE_SAMPLERS];
    uint32_t i;
    memset(wanted, 0, count * sizeof(wanted[0]));
    for (i = 0; i < shader->resource_count; i++) {
        const dxil_resource_binding_t* const resource = &shader->resources[i];
        const uint32_t at = layout->stages[number].offsets[i];
        if (resource->type != DXIL_RESOURCE_SAMPLER || at >= count) {
            continue;
        }
        wanted[at].sampler_kind = IS_PLAIN;
        if (resource->lower < stage->sampler_count) {
            const d3d12_draw_sampler_t* const from = &stage->samplers[resource->lower];
            wanted[at].sampler_kind = IS_THE_GAMES;
            memcpy(wanted[at].words, from->words, sizeof(from->words));
            memcpy(wanted[at].border, from->border, sizeof(from->border));
            wanted[at].more_bias = from->more_bias;
        }
        wanted[at].sampler_kind |= resource->component == 1u ? COMPARES : 0;
    }
    if (d3d12_stage_tables_samplers(&draws->stage_tables, table_stage, wanted, count,
                                    &draws->samplers, gpu)) {
        return 1;
    }
    memset(samplers, 0, count * sizeof(samplers[0]));
    for (i = 0; i < count; i++) {
        const int compares = (wanted[i].sampler_kind & COMPARES) != 0;
        if ((wanted[i].sampler_kind & ~(uint32_t)COMPARES) != IS_THE_GAMES) {
            /* One of a number the shader passes over: a sampler all the same */
            d3d12_draws_plain_sampler(&samplers[i], compares);
            continue;
        }
        liverpool_d3d12_sampler(wanted[i].words[0], wanted[i].words[1], wanted[i].border, compares,
                                &samplers[i]);
        samplers[i].MipLODBias += wanted[i].more_bias;
        if (samplers[i].MipLODBias < D3D12_DRAWS_LEAST_BIAS) {
            samplers[i].MipLODBias = D3D12_DRAWS_LEAST_BIAS;
        }
    }
    if (!d3d12_sampler_tables_get(&draws->samplers, &draws->device, samplers, count, gpu)) {
        /* Every table is in use: once the GPU is done with them they are forgotten */
        const uint64_t mark = d3d12_draws_submit(draws);
        d3d12_device_wait(&draws->device, mark);
        d3d12_sampler_tables_reset(&draws->samplers);
        *needs_submit = 1;
        return 0;
    }
    d3d12_stage_tables_keep_samplers(&draws->stage_tables, table_stage, wanted, count,
                                     &draws->samplers, *gpu);
    return 1;
}

/* A stage's two tables, written and bound. Returns 0 with *@needs_submit as the rings have
 * it. */
static int d3d12_draws_tables(d3d12_draws_t* draws, const d3d12_pipeline_t* pipeline,
                              unsigned number, const d3d12_draw_stage_t* stage, int is_compute,
                              int* needs_submit) {
    const d3d12_shader_t* const shader = stage->shader;
    const uint8_t resource_table = pipeline->layout.stages[number].resource_table;
    const uint8_t sampler_table = pipeline->layout.stages[number].sampler_table;
    const uint32_t table_stage = is_compute ? D3D12_STAGE_TABLES_COMPUTE : number;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    uint32_t i;
    draws->smaller_images = 0;
    if (resource_table != D3D12_PIPELINE_NO_TABLE) {
        d3d12_draws_slot_t scale;
        int has_scale = 0;
        for (i = 0; i < shader->resource_count; i++) {
            const dxil_resource_binding_t* const resource = &shader->resources[i];
            const d3d12_draw_buffer_t* buffer;
            d3d12_draws_slot_t slot;
            d3d12_draws_place_t place;
            if (resource->type == DXIL_RESOURCE_SAMPLER) {
                continue;
            }
            slot.table_stage = table_stage;
            slot.table_at = pipeline->layout.stages[number].offsets[i];
            buffer = d3d12_draws_stage_buffer(draws, stage, resource);
            if (buffer && buffer->is_positions) {
                if (!draws->motion_draw) {
                    d3d12_draws_null_view(draws, resource, &slot);
                } else if (!d3d12_draws_positions_view(draws, resource, &slot, needs_submit)) {
                    return 0;
                }
                continue;
            }
            if (resource->type >= DXIL_RESOURCE_UAV_TYPED) {
                const int is_image = resource->type == DXIL_RESOURCE_UAV_TYPED &&
                                     resource->space == 1 && resource->lower < stage->image_count &&
                                     stage->images[resource->lower].address != 0;
                if ((buffer && d3d12_draws_written_buffer(draws, buffer, &slot, needs_submit)) ||
                    (is_image &&
                     d3d12_draws_written_view(draws, resource, &stage->images[resource->lower],
                                              &slot, needs_submit))) {
                    continue;
                }
                if (*needs_submit) {
                    return 0;
                }
                d3d12_draws_null_view(draws, resource, &slot);
                continue;
            }
            if (resource->type == DXIL_RESOURCE_SRV_TYPED && resource->space == 1 &&
                resource->lower < stage->image_count &&
                stage->images[resource->lower].address != 0) {
                const d3d12_draw_image_t* const image = &stage->images[resource->lower];
                d3d12_drawn_target_t* part = NULL;
                uint32_t part_layer = 0;
                uint32_t drawn_mips = 0;
                const int way = d3d12_draws_layers(draws, image, 0, &part, &part_layer, &drawn_mips,
                                                   needs_submit);
                if (*needs_submit) {
                    return 0;
                }
                if ((way != D3D12_DRAWS_LAYERS_TEXTURE &&
                     d3d12_draws_drawn_view(draws, resource, image, part, part_layer, &slot)) ||
                    d3d12_draws_memory_view(draws, resource, image, drawn_mips, &slot,
                                            needs_submit)) {
                    continue;
                }
                if (*needs_submit) {
                    return 0;
                }
            }
            if (buffer && buffer->is_scale) {
                scale = slot; /* once it is known which images are smaller */
                has_scale = 1;
                continue;
            }
            if (!buffer || !(buffer->data || (buffer->is_gds && draws->gds)) ||
                buffer->bytes < 4u) {
                d3d12_draws_null_view(draws, resource, &slot);
                continue;
            }
            /* As large as it says: what is read past its end reads as nought */
            if (!d3d12_draws_read(
                    draws, buffer->is_gds ? draws->gds : (uint64_t)(size_t)buffer->data,
                    buffer->is_host && !buffer->is_gds, buffer->bytes & ~3u,
                    D3D12_DRAWS_BUFFER_ALIGNMENT, D3D12_DRAWS_SAMPLED, &place, needs_submit)) {
                return 0;
            }
            d3d12_draws_raw_slot(draws, &place, buffer->bytes, &slot);
        }
        if (has_scale && !d3d12_draws_scale(draws, is_compute, &scale, needs_submit)) {
            return 0;
        }
        if (!d3d12_stage_tables_get(&draws->stage_tables, table_stage,
                                    pipeline->layout.stages[number].resource_descriptors,
                                    &draws->descriptors, &draws->device, &gpu, needs_submit)) {
            return 0;
        }
        if (is_compute) {
            ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(draws->list, resource_table,
                                                                    gpu);
        } else {
            d3d12_stage_tables_bind(&draws->stage_tables, draws->list, resource_table, gpu);
        }
    }
    if (sampler_table != D3D12_PIPELINE_NO_TABLE) {
        if (!d3d12_draws_samplers(draws, stage, &pipeline->layout, number, table_stage, &gpu,
                                  needs_submit)) {
            return 0;
        }
        if (is_compute) {
            ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(draws->list, sampler_table,
                                                                    gpu);
        } else {
            d3d12_stage_tables_bind(&draws->stage_tables, draws->list, sampler_table, gpu);
        }
    }
    return 1;
}

/* Whether the vertex shader reads @semantic, a vertex's or an instance's number. Direct3D 12
 * counts both from the draw's own first, where the console's shader is given them with the
 * draw's offset in them. */
static int d3d12_draws_reads_number(const d3d12_shader_t* shader, unsigned semantic) {
    uint32_t i;
    for (i = 0; i < shader->input_count; i++) {
        if (shader->inputs[i].semantic == semantic) {
            return 1;
        }
    }
    return 0;
}

/* The draw's indices are given with its offset in them, so that a vertex's number has it */
static int d3d12_draws_numbers_offset(const d3d12_draw_t* draw) {
    return draw->vertex_offset != 0 && draw->arguments_address == 0 &&
           !draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader->vertex_number_added &&
           d3d12_draws_reads_number(draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader,
                                    DXIL_SEMANTIC_VERTEX_ID);
}

/* Draws whose arguments the GPU reads by itself */
typedef struct d3d12_draws_arguments {
    uint64_t address;
    uint32_t bytes; /* of one, which is as far as the next is */
    uint32_t count;
    uint64_t count_address; /* 0: @count is how many, not how many at most */
    /* Made anew, if @remade_count is not 0: that many, all of the game's draw's, @stride bytes
     * apart from @remade_from on, of which this is number @number */
    uint32_t remade_count;
    uint32_t remade_number;
    uint32_t stride;
    uint64_t remade_from;
    uint32_t remade_batch; /* they were made in, plus one, and where */
    uint64_t remade_at;
} d3d12_draws_arguments_t;

/* A draw's vertices as they are to be given to the list */
typedef struct d3d12_draws_vertices {
    uint32_t first;     /* the lowest vertex read, the draw's offset in it */
    uint32_t count;     /* from it to the highest */
    int32_t base;       /* what the list adds to an index to find a vertex's values */
    uint32_t index_add; /* what is added to each index as it is copied */
    uint32_t index_count;
    int indexed;
    int from_gpu; /* the indices are what a shader wrote: which vertices they name is not known */
    d3d12_draws_arguments_t* arguments; /* NULL: how much is drawn is known here */
    uint32_t remade_limit;              /* not 0: the GPU makes its indices anew, of this many */
    D3D12_GPU_VIRTUAL_ADDRESS remade_indices;
} d3d12_draws_vertices_t;

/* How the draw's indices are made anew. A rectangle's are the game's: its fourth vertex is made
 * on the GPU (d3d12_pipeline_maker.c). */
static int d3d12_draws_rewrite(const d3d12_draw_t* draw) {
    int rewrite;
    liverpool_d3d12_topology(draw->key.primitive_type, draw->key.patch_control_points, &rewrite);
    return rewrite == LIVERPOOL_D3D12_REWRITE_RECT_LIST ? LIVERPOOL_D3D12_REWRITE_NONE : rewrite;
}

/* What the draw's pipeline, which is for all of a class, is to draw */
static D3D12_PRIMITIVE_TOPOLOGY d3d12_draws_topology(const d3d12_draw_t* draw) {
    int rewrite;
    return liverpool_d3d12_topology(draw->key.primitive_type, draw->key.patch_control_points,
                                    &rewrite);
}

/* The draw's indices where the CPU reads them: in the memory behind the game's address, when
 * that is one stretch, as the game may let go of the address meanwhile */
static const void* d3d12_draws_indices(const d3d12_draws_t* draws, const d3d12_draw_t* draw) {
    const uint64_t bytes = (uint64_t)draw->vertex_count * draw->index_size;
    const void* lent = NULL;
    uint64_t there = 0;
    if (draw->indices && draws->textures.host) {
        lent = draws->textures.host->lend((uint64_t)(size_t)draw->indices, bytes, &there);
    }
    return lent && there >= bytes ? lent : draw->indices;
}

/* The vertices the draw's indices name, looked for once in indices that stand still. Returns 0
 * for none. */
static int d3d12_draws_index_range(d3d12_draws_t* draws, const d3d12_draw_t* draw, uint32_t* lowest,
                                   uint32_t* vertices) {
    d3d12_still_range_t* const range =
        d3d12_still_find(&draws->still, (uint64_t)(size_t)draw->indices,
                         (uint64_t)draw->vertex_count * draw->index_size);
    int any;
    if (range && range->index_size == draw->index_size) {
        *lowest = range->index_lowest;
        *vertices = range->index_vertices;
        return *vertices != 0;
    }
    any = index_range_read(d3d12_draws_indices(draws, draw), draw->vertex_count,
                           draw->index_size == 4u, lowest, vertices);
    if (range) {
        range->index_size = draw->index_size;
        range->index_lowest = *lowest;
        range->index_vertices = *vertices;
    }
    return any;
}

/* Of how many indices, or vertices, an indirect draw may be whose indices are made anew */
static uint32_t d3d12_draws_remade_limit(const d3d12_draw_t* draw, int rewrite) {
    return draw->index_size != 0                          ? draw->vertex_count
           : rewrite == LIVERPOOL_D3D12_REWRITE_QUAD_LIST ? D3D12_REMAKE_QUAD_VERTICES
                                                          : D3D12_REMAKE_VERTICES;
}

/* D3D12_DRAWN, or why there are none */
static int d3d12_draws_find_vertices(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                     d3d12_draws_arguments_t* arguments,
                                     d3d12_draws_vertices_t* out) {
    const int rewrite = d3d12_draws_rewrite(draw);
    uint32_t lowest = 0;
    uint32_t vertices = draw->vertex_count;
    memset(out, 0, sizeof(*out));
    if (arguments) {
        out->arguments = arguments;
        out->from_gpu = 1;
        out->indexed = draw->index_size != 0;
        out->count = ~0u;
        out->index_count = draw->vertex_count;
        if (rewrite != LIVERPOOL_D3D12_REWRITE_NONE) {
            out->indexed = 1;
            out->remade_limit = d3d12_draws_remade_limit(draw, rewrite);
            out->index_count = liverpool_d3d12_rewrite_count(rewrite, out->remade_limit);
            if (out->index_count == 0) {
                return D3D12_DRAW_NOTHING;
            }
            if (arguments->remade_count == 0 || out->index_count > D3D12_REMAKE_INDICES_MAX) {
                return D3D12_DRAW_ARGUMENTS;
            }
        }
        return D3D12_DRAWN;
    }
    if (draw->indices && d3d12_buffers_gpu_wrote(&draws->buffers, (uint64_t)(size_t)draw->indices,
                                                 (uint64_t)draw->vertex_count * draw->index_size)) {
        if (rewrite != LIVERPOOL_D3D12_REWRITE_NONE || d3d12_draws_numbers_offset(draw)) {
            out->from_gpu = 1;
            out->indexed = 1;
            out->count = ~0u;
            if (d3d12_draws_numbers_offset(draw)) {
                out->index_add = draw->vertex_offset;
            } else {
                out->base = (int32_t)draw->vertex_offset;
            }
            out->remade_limit = draw->vertex_count;
            out->index_count = liverpool_d3d12_rewrite_count(rewrite, draw->vertex_count);
            return out->index_count == 0                         ? D3D12_DRAW_NOTHING
                   : out->index_count > D3D12_REMAKE_INDICES_MAX ? D3D12_DRAW_GPU_INDICES
                                                                 : D3D12_DRAWN;
        }
        out->from_gpu = 1;
        out->indexed = 1;
        out->count = ~0u;
        out->base = (int32_t)draw->vertex_offset;
        out->index_count = draw->vertex_count;
        return D3D12_DRAWN;
    }
    if (draw->indices && !d3d12_draws_index_range(draws, draw, &lowest, &vertices)) {
        return D3D12_DRAW_NOTHING;
    }
    out->first = lowest + draw->vertex_offset;
    out->count = vertices;
    out->indexed = draw->indices != NULL || rewrite != LIVERPOOL_D3D12_REWRITE_NONE;
    if (d3d12_draws_numbers_offset(draw)) {
        out->indexed = 1;
        out->index_add = draw->vertex_offset;
        out->base = (int32_t)(0u - out->first);
    } else {
        /* The values copied start with the first vertex read */
        out->base = (int32_t)(0u - lowest);
    }
    out->index_count = liverpool_d3d12_rewrite_count(rewrite, draw->vertex_count);
    return out->index_count != 0 ? D3D12_DRAWN : D3D12_DRAW_NOTHING;
}

/* The attributes' memory the draw reads, copied once a stretch, and the views bound */
static int d3d12_draws_put_vertices(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                    const d3d12_draws_vertices_t* vertices, int* needs_submit) {
    d3d12_vertex_attribute_t read[D3D12_PIPELINE_VERTEX_INPUTS];
    d3d12_vertex_range_t ranges[D3D12_PIPELINE_VERTEX_INPUTS];
    D3D12_VERTEX_BUFFER_VIEW views[D3D12_PIPELINE_VERTEX_INPUTS];
    const uint32_t count = draw->attribute_count < D3D12_PIPELINE_VERTEX_INPUTS
                               ? draw->attribute_count
                               : D3D12_PIPELINE_VERTEX_INPUTS;
    unsigned range_count;
    unsigned i;
    if (count == 0) {
        return 1;
    }
    for (i = 0; i < count; i++) {
        uint64_t skipped = 0;
        uint64_t bytes;
        uint32_t values;
        read[i] = draw->attributes[i];
        if (read[i].step == D3D12_VERTEX_STEP_VERTEX) {
            skipped = (uint64_t)vertices->first * read[i].stride;
            values = vertices->count;
        } else {
            /* From the first there is, as the list counts instances */
            values = vertices->arguments ? ~0u : draw->first_instance + draw->instance_count;
        }
        /* The last value whole: no attribute is more than 16 bytes */
        bytes = values ? (uint64_t)(values - 1u) * read[i].stride + 16u : 0u;
        if (skipped >= read[i].size) {
            read[i].address = 0;
            read[i].size = 0;
            continue;
        }
        read[i].address += skipped;
        read[i].size -= (uint32_t)skipped;
        if (read[i].size > bytes) {
            read[i].size = (uint32_t)bytes;
        }
    }
    range_count = d3d12_vertex_ranges(read, count, ranges);
    for (i = 0; i < range_count; i++) {
        /* As far into four bytes on the GPU as in the game's memory: a view starts there */
        const uint64_t skew = ranges[i].begin & 3u;
        d3d12_draws_place_t place;
        if (!d3d12_draws_read(
                draws, ranges[i].begin - skew, 0, ranges[i].end - ranges[i].begin + skew, 4u,
                D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, &place, needs_submit)) {
            return 0;
        }
        ranges[i].gpu_address = place.gpu_address + skew;
    }
    d3d12_vertex_views(read, count, ranges, range_count, views);
    d3d12_draw_state_vertices(&draws->state, draws->list, views, count);
    return 1;
}

/* The draw's indices made anew, 32 bits each, at @out */
static void d3d12_draws_make_indices(const d3d12_draw_t* draw,
                                     const d3d12_draws_vertices_t* vertices, const void* indices,
                                     uint32_t* out) {
    uint32_t i;
    if (d3d12_draws_rewrite(draw) != LIVERPOOL_D3D12_REWRITE_NONE) {
        liverpool_d3d12_rewrite_indices(d3d12_draws_rewrite(draw), indices, draw->index_size,
                                        draw->vertex_count, out);
    } else if (!draw->indices) {
        for (i = 0; i < vertices->index_count; i++) {
            out[i] = i;
        }
    } else if (draw->index_size == 2u) {
        const uint16_t* const in = (const uint16_t*)indices;
        const int cuts = draw->key.strip_cut != D3D12_PIPELINE_STRIP_CUT_NONE;
        for (i = 0; i < vertices->index_count; i++) {
            out[i] = cuts && in[i] == 0xffffu ? 0xffffffffu : in[i];
        }
    } else {
        memcpy(out, indices, (size_t)vertices->index_count * 4u);
    }
    if (vertices->index_add != 0) {
        for (i = 0; i < vertices->index_count; i++) {
            /* The highest there is ends a strip and names no vertex */
            out[i] = out[i] == 0xffffffffu ? out[i] : out[i] + vertices->index_add;
        }
    }
}

static int d3d12_draws_put_indices(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                   const d3d12_draws_vertices_t* vertices, int* needs_submit) {
    const int made = d3d12_draws_rewrite(draw) != LIVERPOOL_D3D12_REWRITE_NONE ||
                     vertices->index_add != 0 || !draw->indices;
    const uint32_t index_size = made ? 4u : draw->index_size;
    const uint64_t bytes = (uint64_t)vertices->index_count * index_size;
    const void* const indices = made ? d3d12_draws_indices(draws, draw) : NULL;
    d3d12_motion_draw_t* const noted = draws->motion_draw;
    D3D12_INDEX_BUFFER_VIEW view;
    uint64_t offset = 0;
    void* to;
    if (vertices->remade_limit != 0) {
        if (vertices->remade_indices != draws->remake.quads_address) {
            d3d12_buffers_use(&draws->buffers, &draws->buffers.scratch,
                              D3D12_RESOURCE_STATE_INDEX_BUFFER);
        }
        view.BufferLocation = vertices->remade_indices;
        view.SizeInBytes = (UINT)vertices->index_count * 4u;
        view.Format = DXGI_FORMAT_R32_UINT;
        d3d12_draw_state_indices(&draws->state, draws->list, &view);
        return 1;
    }
    if (noted) {
        /* The motion pass draws with them again when the frame is done: they are to be there */
        const d3d12_still_range_t* const range =
            made ? NULL
                 : d3d12_still_get(&draws->still, &draws->device, &draws->commands, &draws->stream,
                                   draws->copy, (uint64_t)(size_t)draw->indices, bytes,
                                   needs_submit);
        if (*needs_submit) {
            return 0;
        }
        to = range ? NULL
                   : d3d12_motion_indices(&draws->motion, &draws->device, bytes,
                                          &view.BufferLocation);
        if (range) {
            view.BufferLocation = draws->still.gpu_address + range->at;
        }
        if (range || to) {
            view.SizeInBytes = (UINT)bytes;
            view.Format = index_size == 2u ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
            if (to && made) {
                d3d12_draws_make_indices(draw, vertices, indices, (uint32_t*)to);
            } else if (to && draws->copy) {
                draws->copy(to, (uint64_t)(size_t)draw->indices, bytes);
            } else if (to) {
                memcpy(to, draw->indices, (size_t)bytes);
            }
            noted->indices = view;
            d3d12_draw_state_indices(&draws->state, draws->list, &view);
            return 1;
        }
        noted->vertex_count = 0; /* no room: it is not in the pass */
    }
    if (vertices->from_gpu || !made) {
        /* As the game has them */
        d3d12_draws_place_t place;
        if (!d3d12_draws_read(draws, (uint64_t)(size_t)draw->indices, 0, bytes, draw->index_size,
                              D3D12_RESOURCE_STATE_INDEX_BUFFER, &place, needs_submit)) {
            return 0;
        }
        view.BufferLocation = place.gpu_address;
        view.SizeInBytes = (UINT)bytes;
        view.Format = index_size == 2u ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
        d3d12_draw_state_indices(&draws->state, draws->list, &view);
        return 1;
    }
    to = d3d12_stream_buffer_take(&draws->stream, &draws->device, bytes, 4u, &offset, needs_submit);
    if (!to) {
        return 0;
    }
    d3d12_draws_make_indices(draw, vertices, indices, (uint32_t*)to);
    view.BufferLocation = draws->stream.gpu_address + offset;
    view.SizeInBytes = (UINT)bytes;
    view.Format = index_size == 2u ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
    d3d12_draw_state_indices(&draws->state, draws->list, &view);
    return 1;
}

/* --- A draw --- */

/* Whether the draw samples the depth target it is tested against, and writes nothing to it */
static int d3d12_draws_depth_is_read(const d3d12_draw_t* draw) {
    const d3d12_pipeline_key_t* const key = &draw->key;
    unsigned i;
    uint32_t n;
    if (((key->depth_control & 2u) && (key->depth_control & 4u)) ||
        ((key->depth_control & 1u) && (key->stencil_ref_mask_front & 0xff0000u)) ||
        draw->depth_clears != 0) {
        return 0;
    }
    for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
        for (n = 0; draw->stages[i].shader && n < draw->stages[i].image_count; n++) {
            const uint64_t address = draw->stages[i].images[n].address;
            if (address != 0 &&
                (address == draw->depth.address || address == draw->depth.stencil_address)) {
                return 1;
            }
        }
    }
    return 0;
}

/* The same by where the game's memory has it, which is one place for depth and colour */
static uint32_t d3d12_draws_layer_at_memory(const d3d12_drawn_target_t* target, uint64_t address,
                                            int* is_there) {
    uint32_t layer;
    for (layer = 0; layer < target->layers; layer++) {
        if (d3d12_draws_layer_memory(target, layer) == address) {
            *is_there = 1;
            return layer;
        }
    }
    *is_there = 0;
    return 0;
}

/* What was drawn since into other targets of the same memory, which have another number of layers
 * or begin at another of them, or are of another format, is copied into @target before it is drawn
 * into. Nothing of the draw is set yet. Returns 0 with *@needs_submit. */
static int d3d12_draws_layers_carry(d3d12_draws_t* draws, d3d12_drawn_target_t* target,
                                    int* needs_submit) {
    const d3d12_image_desc_t* const desc = &target->image.desc;
    /* (what memory had is older than what was drawn over it elsewhere) */
    const uint32_t content =
        target->is_carry_due ? target->carry_content : d3d12_draws_content(target);
    const uint32_t planes =
        (desc->usage & D3D12_IMAGE_DEPTH) && liverpool_d3d12_stencil_view_format(
                                                 (DXGI_FORMAT)desc->format) != DXGI_FORMAT_UNKNOWN
            ? 2u
            : 1u;
    int any = 0;
    uint32_t layer;
    *needs_submit = 0;
    if (target->cleared) {
        return 1; /* before it is drawn into */
    }
    layer = d3d12_draws_resumed(draws, target);
    any = layer != 0;
    for (; layer < target->layers; layer++) {
        const uint64_t address = target->address + (uint64_t)layer * target->layer_bytes;
        const uint64_t memory = d3d12_draws_layer_memory(target, layer);
        d3d12_drawn_target_t* newest = NULL;
        uint32_t newest_layer = 0;
        uint32_t plane;
        uint32_t i;
        for (i = 0; i < draws->target_count; i++) {
            d3d12_drawn_target_t* const other = &draws->targets[i];
            const d3d12_image_desc_t* const have = &other->image.desc;
            const int is_same = have->format == desc->format &&
                                ((have->usage ^ desc->usage) & D3D12_IMAGE_DEPTH) == 0;
            int is_there;
            uint32_t at;
            if (other == target || (other->layers == 1u && target->layers == 1u) ||
                (!other->cleared && d3d12_draws_content(other) <= content) ||
                !d3d12_draws_is_alias(target, other)) {
                continue;
            }
            at = is_same ? d3d12_draws_layer_at(other, address, &is_there)
                         : d3d12_draws_layer_at_memory(other, memory, &is_there);
            if (!is_there) {
                continue;
            }
            if (!other->cleared && draws->textures.host) {
                d3d12_textures_look(&draws->textures, &other->memory);
                if (other->memory.is_dirty || other->memory_buffer) {
                    continue; /* memory is newer, and was read */
                }
            }
            if (!newest || d3d12_draws_content(other) > d3d12_draws_content(newest)) {
                newest = other;
                newest_layer = at;
            }
        }
        if (!newest) {
            continue;
        }
        if (newest->cleared) {
            d3d12_draws_clear_pending(draws, newest);
        }
        newest->last_mark = 0;
        newest->used_frame = draws->frame;
        any = 1;
        if (newest->image.desc.format != desc->format) {
            if (d3d12_draws_copy_over(draws, &newest->image, newest_layer, &target->image, layer,
                                      needs_submit)) {
                draws->twins_copied++;
            } else if (*needs_submit) {
                d3d12_draws_resume_at(draws, target, layer);
                return 0;
            }
            continue;
        }
        d3d12_image_transition(&newest->image, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
        for (plane = 0; plane < planes; plane++) {
            D3D12_TEXTURE_COPY_LOCATION from;
            D3D12_TEXTURE_COPY_LOCATION to;
            memset(&from, 0, sizeof(from));
            from.pResource = newest->image.resource;
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            from.SubresourceIndex = newest_layer + plane * newest->layers;
            to = from;
            to.pResource = target->image.resource;
            to.SubresourceIndex = layer + plane * target->layers;
            ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &to, 0, 0, 0, &from, NULL);
        }
    }
    target->resume_layer = 0;
    if (any) {
        target->filled_draw = draws->draw_count;
        target->single_draw = target->written_draw - 1u;
        d3d12_draws_target_settle(draws, target);
    }
    return 1;
}

/* Its targets, found or made, in the state to be drawn into, and bound. Returns 0 when there is
 * one there can not be, or with *@needs_submit. The draw is counted, and begun, here. */
static int d3d12_draws_bind_targets(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                    int* needs_submit) {
    D3D12_CPU_DESCRIPTOR_HANDLE views[D3D12_PIPELINE_TARGETS + 1u];
    uint32_t numbers[D3D12_PIPELINE_TARGETS + 1u];
    const d3d12_pipeline_key_t* const key = &draw->key;
    const uint32_t samples = key->sample_count ? key->sample_count : 1u;
    const int has_depth = key->depth_format != DXGI_FORMAT_UNKNOWN && draw->depth.address != 0;
    D3D12_CPU_DESCRIPTOR_HANDLE* const depth_view = &views[D3D12_PIPELINE_TARGETS];
    const uint32_t depth_clears = draw->depth_clears;
    int clears_all = 0; /* by what is beside the depth */
    int depth_is_read = 0;
    uint32_t i;
    memset(views, 0, sizeof(views));
    d3d12_draws_target_room(draws);
    for (i = 0; i < key->target_count; i++) {
        numbers[i] = D3D12_DRAWS_TARGETS;
        views[i] = d3d12_descriptor_pool_handle(&draws->colour_views, draws->no_target_view);
        if (draw->targets[i].address == 0 || key->target_formats[i] == DXGI_FORMAT_UNKNOWN) {
            continue;
        }
        numbers[i] = d3d12_draws_target(draws, &draw->targets[i], key->target_formats[i], samples,
                                        0, 0.0f, 1);
        if (numbers[i] == D3D12_DRAWS_TARGETS) {
            return 0;
        }
    }
    numbers[D3D12_PIPELINE_TARGETS] = D3D12_DRAWS_TARGETS;
    if (has_depth) {
        numbers[D3D12_PIPELINE_TARGETS] = d3d12_draws_target(
            draws, &draw->depth, key->depth_format, samples, 1, draw->depth_clear_value, 1);
        if (numbers[D3D12_PIPELINE_TARGETS] == D3D12_DRAWS_TARGETS) {
            return 0;
        }
    }
    if (!d3d12_draws_begin(draws)) {
        return 0;
    }
    draws->draw_count++;
    d3d12_draws_begin_use(draws);
    draws->is_pass_smaller = 0;
    for (i = 0; i < key->target_count; i++) {
        if (numbers[i] != D3D12_DRAWS_TARGETS &&
            !d3d12_draws_target_refresh(draws, &draws->targets[numbers[i]], needs_submit)) {
            return 0;
        }
    }
    if (has_depth) {
        d3d12_drawn_target_t* const target = &draws->targets[numbers[D3D12_PIPELINE_TARGETS]];
        if ((draw->depth_clears & D3D12_DRAW_CLEAR_DEPTH) && !draw->clears_part) {
            /* What there was is not wanted */
            if (target->is_new) {
                d3d12_draws_target_nought(draws, target);
            }
            target->filled_draw = draws->draw_count;
            d3d12_draws_target_settle(draws, target);
        } else if (!d3d12_draws_target_refresh(draws, target, needs_submit)) {
            return 0;
        }
    }
    for (i = 0; draws->targets_layered != 0 && i <= D3D12_PIPELINE_TARGETS; i++) {
        if ((i < key->target_count || i == D3D12_PIPELINE_TARGETS) &&
            numbers[i] != D3D12_DRAWS_TARGETS &&
            !d3d12_draws_layers_carry(draws, &draws->targets[numbers[i]], needs_submit)) {
            return 0;
        }
    }
    if (has_depth) {
        depth_is_read = !draws->targets[numbers[D3D12_PIPELINE_TARGETS]].cleared &&
                        d3d12_draws_depth_is_read(draw);
    }
    for (i = 0; i <= D3D12_PIPELINE_TARGETS; i++) {
        d3d12_drawn_target_t* target;
        const int is_depth = i == D3D12_PIPELINE_TARGETS;
        if ((!is_depth && i >= key->target_count) || numbers[i] == D3D12_DRAWS_TARGETS) {
            continue;
        }
        target = &draws->targets[numbers[i]];
        target->last_mark = 0;
        target->last_draw = draws->draw_count;
        target->drawn_frame = draws->frame;
        target->is_carry_due = 0;
        draws->is_pass_smaller |= d3d12_draws_is_smaller(target);
        if (is_depth) {
            d3d12_draws_target_stencil(draws, target, draw->depth.stencil_address);
            target->clear_depth = draw->depth_clear_value;
            if (depth_is_read) {
                d3d12_image_transition(
                    &target->image, draws->list,
                    (D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_DRAWS_SAMPLED));
                views[i] =
                    d3d12_descriptor_pool_handle(&draws->depth_views, target->view_read_only);
                continue;
            }
        } else {
            target->number_format = key->target_number_formats[i];
            memcpy(target->clear_colour, draw->targets[i].clear_colour,
                   sizeof(target->clear_colour));
        }
        target->written_draw = draws->draw_count;
        if (!is_depth && draws->brought.resource) {
            d3d12_draws_note_result(draws, target, 0);
        }
        d3d12_image_transition(&target->image, draws->list,
                               is_depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE
                                        : D3D12_RESOURCE_STATE_RENDER_TARGET);
        views[i] = d3d12_descriptor_pool_handle(
            is_depth ? &draws->depth_views : &draws->colour_views, target->view);
    }
    for (i = 0; i < key->target_count; i++) {
        d3d12_drawn_target_t* const target =
            numbers[i] != D3D12_DRAWS_TARGETS ? &draws->targets[numbers[i]] : NULL;
        if (target && target->cleared) {
            target->cleared = 0;
            d3d12_draws_target_settle(draws, target);
            ID3D12GraphicsCommandList_ClearRenderTargetView(draws->list, views[i],
                                                            draw->targets[i].clear_colour, 0, NULL);
        }
    }
    if (has_depth && draws->targets[numbers[D3D12_PIPELINE_TARGETS]].cleared) {
        draws->targets[numbers[D3D12_PIPELINE_TARGETS]].cleared = 0;
        clears_all = 1;
    }
    if (!draws->bound_any || draws->bound_target_count != key->target_count ||
        draws->bound_depth != has_depth || memcmp(draws->bound_views, views, sizeof(views)) != 0) {
        ID3D12GraphicsCommandList_OMSetRenderTargets(draws->list, key->target_count,
                                                     key->target_count ? views : NULL, FALSE,
                                                     has_depth ? depth_view : NULL);
        memcpy(draws->bound_views, views, sizeof(views));
        draws->bound_target_count = key->target_count;
        draws->bound_depth = has_depth;
        draws->bound_any = 1;
    }
    if (has_depth && clears_all) {
        ID3D12GraphicsCommandList_ClearDepthStencilView(
            draws->list, *depth_view, D3D12_CLEAR_FLAG_DEPTH, draw->depth_clear_value, 0, 0, NULL);
    }
    if (has_depth && depth_clears != 0) {
        const int stencil = (depth_clears & D3D12_DRAW_CLEAR_STENCIL) &&
                            liverpool_d3d12_stencil_view_format((DXGI_FORMAT)key->depth_format) !=
                                DXGI_FORMAT_UNKNOWN;
        const unsigned flags =
            ((depth_clears & D3D12_DRAW_CLEAR_DEPTH) ? D3D12_CLEAR_FLAG_DEPTH : 0u) |
            (stencil ? D3D12_CLEAR_FLAG_STENCIL : 0u);
        amdgpu_area_t area = draw->clear_area;
        D3D12_RECT rect;
        if (draw->clears_part &&
            d3d12_draws_is_smaller(&draws->targets[numbers[D3D12_PIPELINE_TARGETS]])) {
            amdgpu_area_scale(&area, draws->render_width, draws->frame_width);
        }
        rect.left = area.left;
        rect.top = area.top;
        rect.right = area.right;
        rect.bottom = area.bottom;
        if (flags != 0) {
            ID3D12GraphicsCommandList_ClearDepthStencilView(
                draws->list, *depth_view, (D3D12_CLEAR_FLAGS)flags, draw->depth_clear_value,
                (UINT8)draw->stencil_clear_value, draw->clears_part ? 1u : 0u,
                draw->clears_part ? &rect : NULL);
        }
    }
    return 1;
}

/* The draw's pipeline: ready, or why not. @may_wait: made while the draw waits, where that is how
 * they are made. */
static int d3d12_draws_find_pipeline(d3d12_draws_t* draws, const d3d12_draw_t* draw, int may_wait,
                                     const d3d12_pipeline_t** pipeline) {
    d3d12_pipeline_key_t key;
    d3d12_pipeline_cache_entry_t* entry;
    uint64_t hash;
    memcpy(&key, &draw->key, sizeof(key));
    d3d12_pipeline_key_reduce(&key);
    hash = d3d12_pipeline_key_hash(&key, 0);
    d3d12_pipeline_maker_file(&draws->maker);
    entry = d3d12_pipeline_cache_find(&draws->pipelines, &key, hash, 0);
    if (!entry) {
        const d3d12_shader_t* shaders[D3D12_PIPELINE_STAGES];
        unsigned i;
        entry = d3d12_pipeline_cache_add(&draws->pipelines, &key, hash, 0);
        if (!entry) {
            return D3D12_DRAW_PIPELINE_FAILED;
        }
        for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
            shaders[i] = draw->stages[i].shader;
        }
        d3d12_pipeline_maker_ask(&draws->maker, entry, shaders, NULL);
        if (draws->waits_for_pipelines && may_wait) {
            d3d12_pipeline_maker_finish(&draws->maker);
        }
    }
    if (entry->entry_state == D3D12_PIPELINE_ENTRY_READY &&
        entry->refusals < D3D12_DRAWS_REFUSALS) {
        *pipeline = &entry->pipeline;
        return D3D12_DRAWN;
    }
    return entry->entry_state == D3D12_PIPELINE_ENTRY_PENDING ? D3D12_DRAW_PIPELINE_WAITED
                                                              : D3D12_DRAW_PIPELINE_FAILED;
}

/* What can be said of a draw before anything is done for it */
static int d3d12_draws_refuse(const d3d12_draw_t* draw, const d3d12_draws_arguments_t* arguments) {
    if (!draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader) {
        return D3D12_DRAW_NOTHING;
    }
    if (arguments) {
        return draw->index_size != 0 && draw->vertex_count == 0 ? D3D12_DRAW_NOTHING : D3D12_DRAWN;
    }
    return draw->vertex_count == 0 || draw->instance_count == 0 ? D3D12_DRAW_NOTHING : D3D12_DRAWN;
}

/* From the first of the arguments made anew to the end of the last */
static uint64_t d3d12_draws_remade_bytes(const d3d12_draws_arguments_t* arguments) {
    return (uint64_t)(arguments->remade_count - 1u) * arguments->stride + arguments->bytes;
}

/* All the memory shaders write that the draw has a hand in (d3d12_draws_gather) */
static int d3d12_draws_gather_all(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                  const d3d12_draws_vertices_t* vertices, int* needs_submit) {
    const d3d12_draws_arguments_t* const arguments = vertices->arguments;
    /* Which vertices the GPU will find it has to read is not known, so all of them are read
     * once and kept there */
    const int use = arguments ? D3D12_BUFFERS_KEEP : D3D12_BUFFERS_READ;
    unsigned i;
    *needs_submit = 0;
    for (i = 0; i < 2u * D3D12_PIPELINE_STAGES; i++) {
        if (!d3d12_draws_gather(draws, &draw->stages[i % D3D12_PIPELINE_STAGES],
                                i < D3D12_PIPELINE_STAGES, needs_submit)) {
            return 0;
        }
    }
    for (i = 0; i < draw->attribute_count && !*needs_submit; i++) {
        if (draw->attributes[i].size != 0) {
            d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                              draw->attributes[i].address, draw->attributes[i].size, use,
                              needs_submit);
        }
    }
    if (vertices->from_gpu && draw->indices && !*needs_submit) {
        d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                          (uint64_t)(size_t)draw->indices,
                          (uint64_t)draw->vertex_count * draw->index_size, use, needs_submit);
    }
    if (arguments && arguments->remade_count != 0 && !*needs_submit) {
        /* (a shader is to read them) */
        d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                          arguments->remade_from, d3d12_draws_remade_bytes(arguments), use,
                          needs_submit);
    } else if (arguments && !*needs_submit) {
        d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                          arguments->address, (uint64_t)arguments->count * arguments->bytes,
                          D3D12_BUFFERS_READ, needs_submit);
    }
    if (arguments && arguments->count_address != 0 && !*needs_submit) {
        d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                          arguments->count_address, 4u,
                          arguments->remade_count != 0 ? use : D3D12_BUFFERS_READ, needs_submit);
    }
    for (i = 0; i < D3D12_PIPELINE_STAGES && !*needs_submit; i++) {
        d3d12_draws_say_written(draws, &draw->stages[i]);
    }
    return *needs_submit == 0;
}

/* The buffer @address, @size is in, which d3d12_draws_gather_all gave it, and how far on: NULL
 * if it could not be given one */
static d3d12_buffer_t* d3d12_draws_gathered(d3d12_draws_t* draws, uint64_t address, uint64_t size,
                                            uint64_t* at, int* needs_submit) {
    d3d12_buffer_t* const buffer =
        d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream, address,
                          size, D3D12_BUFFERS_READ, needs_submit);
    *at = buffer ? address - buffer->begin : 0;
    return buffer;
}

/* What of the draw the GPU makes anew is recorded being made, before anything of it is set.
 * Returns 0 as d3d12_draws_read does. */
static int d3d12_draws_remake(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                              d3d12_draws_vertices_t* vertices, int* needs_submit) {
    d3d12_draws_arguments_t* const arguments = vertices->arguments;
    const int rewrite = d3d12_draws_rewrite(draw);
    const int is_made = arguments && arguments->remade_count != 0;
    d3d12_kernel_batch_t batch;
    d3d12_buffer_t* game = NULL;
    uint64_t game_at = 0;
    uint64_t to = 0;
    *needs_submit = 0;
    if (!is_made && vertices->remade_limit == 0) {
        return 1;
    }
    batch.device = &draws->device;
    batch.list = draws->list;
    batch.stream = &draws->stream;
    batch.descriptors = &draws->descriptors;
    batch.buffers = &draws->buffers;
    if (is_made) {
        game = d3d12_draws_gathered(draws, arguments->remade_from,
                                    d3d12_draws_remade_bytes(arguments), &game_at, needs_submit);
        if (!game) {
            return 0;
        }
    }
    draws->pipeline = NULL; /* not set after this */
    if (is_made && arguments->remade_batch != draws->textures.batch + 1u) {
        /* All of the draw's at once, and again for those left when the batch ends before them */
        d3d12_remake_draws_t remade;
        memset(&remade, 0, sizeof(remade));
        remade.buffer = game;
        remade.at = game_at;
        remade.stride = arguments->stride;
        remade.count = arguments->remade_count;
        remade.index_size = draw->index_size;
        remade.rewrite = rewrite;
        remade.limit = vertices->remade_limit != 0 ? vertices->remade_limit
                       : draw->index_size != 0     ? draw->vertex_count
                                                   : 0xffffffffu;
        if (arguments->count_address != 0) {
            remade.counts = d3d12_draws_gathered(draws, arguments->count_address, 4u,
                                                 &remade.counts_at, needs_submit);
            if (!remade.counts) {
                return 0;
            }
        }
        if (!d3d12_remake_arguments(&draws->remake, &batch, &remade, &to, needs_submit)) {
            return 0;
        }
        arguments->remade_at = to;
        arguments->remade_batch = draws->textures.batch + 1u;
    }
    if (vertices->remade_limit == 0) {
        return 1;
    }
    if (is_made && draw->index_size == 0 && rewrite == LIVERPOOL_D3D12_REWRITE_QUAD_LIST) {
        if (!d3d12_remake_quads(&draws->remake, &batch, needs_submit)) {
            return 0;
        }
        vertices->remade_indices = draws->remake.quads_address;
    } else {
        d3d12_remake_indices_t remade;
        memset(&remade, 0, sizeof(remade));
        remade.index_size = draw->index_size;
        remade.cuts = draw->key.strip_cut != D3D12_PIPELINE_STRIP_CUT_NONE;
        remade.add = vertices->index_add;
        remade.rewrite = rewrite;
        remade.limit = vertices->remade_limit;
        if (draw->index_size != 0) {
            remade.buffer = d3d12_draws_gathered(draws, (uint64_t)(size_t)draw->indices,
                                                 (uint64_t)draw->vertex_count * draw->index_size,
                                                 &remade.at, needs_submit);
            if (!remade.buffer) {
                return 0;
            }
        }
        if (is_made) {
            remade.arguments = game;
            remade.arguments_at = game_at + (uint64_t)arguments->remade_number * arguments->stride;
        }
        if (!d3d12_remake_indices(&draws->remake, &batch, &remade, &to, needs_submit)) {
            return 0;
        }
        vertices->remade_indices = draws->buffers.scratch.gpu_address + to;
    }
    return 1;
}

/* What the GPU reads the arguments from, and how many there are. Returns 0 as d3d12_draws_read
 * does. */
static int d3d12_draws_put_arguments(d3d12_draws_t* draws, const d3d12_draws_arguments_t* arguments,
                                     d3d12_draws_place_t* place, d3d12_draws_place_t* count,
                                     int* needs_submit) {
    memset(count, 0, sizeof(*count));
    if (arguments->remade_count != 0) {
        *needs_submit = 0;
        place->resource = draws->buffers.scratch.resource;
        place->offset =
            arguments->remade_at + (uint64_t)arguments->remade_number * D3D12_REMAKE_STRIDE;
        place->gpu_address = draws->buffers.scratch.gpu_address + place->offset;
        d3d12_buffers_use(&draws->buffers, &draws->buffers.scratch,
                          D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        return 1; /* those there are not draw nothing: the number is not looked at again */
    }
    return d3d12_draws_read(draws, arguments->address, 0,
                            (uint64_t)arguments->count * arguments->bytes, 4u,
                            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, place, needs_submit) &&
           (arguments->count_address == 0 ||
            d3d12_draws_read(draws, arguments->count_address, 0, 4u, 4u,
                             D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, count, needs_submit));
}

static int d3d12_draws_record(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                              const d3d12_pipeline_t* pipeline, d3d12_draws_vertices_t* vertices,
                              int* needs_submit) {
    d3d12_draws_place_t arguments;
    d3d12_draws_place_t count;
    uint32_t counted_slot = 0;
    int is_counted;
    unsigned i;
    if (!d3d12_draws_bind_targets(draws, draw, needs_submit)) {
        return *needs_submit ? D3D12_DRAW_TOO_LARGE : D3D12_DRAW_NO_TARGET;
    }
    if (draws->is_pass_smaller) {
        amdgpu_viewport_t viewports[AMDGPU_VIEWPORTS_MAX];
        memcpy(viewports, draw->viewports, draw->viewport_count * sizeof(viewports[0]));
        amdgpu_viewports_scale(viewports, draw->viewport_count, draws->render_width,
                               draws->frame_width);
        d3d12_draw_state_viewports(&draws->state, viewports, draw->viewport_count);
    }
    if (!d3d12_draws_gather_all(draws, draw, vertices, needs_submit) ||
        !d3d12_draws_remake(draws, draw, vertices, needs_submit)) {
        return D3D12_DRAW_TOO_LARGE;
    }
    if (draws->pipeline != pipeline) {
        if (!draws->pipeline || draws->pipeline->root_signature != pipeline->root_signature) {
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(draws->list,
                                                               pipeline->root_signature);
            d3d12_stage_tables_unbound(&draws->stage_tables);
        }
        ID3D12GraphicsCommandList_SetPipelineState(draws->list, pipeline->state);
        draws->pipeline = pipeline;
    }
    for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
        if (draw->stages[i].shader &&
            !d3d12_draws_tables(draws, pipeline, i, &draw->stages[i], 0, needs_submit)) {
            return D3D12_DRAW_TOO_LARGE;
        }
    }
    if (!d3d12_draws_put_vertices(draws, draw, vertices, needs_submit) ||
        (vertices->indexed && !d3d12_draws_put_indices(draws, draw, vertices, needs_submit)) ||
        (vertices->arguments && !d3d12_draws_put_arguments(draws, vertices->arguments, &arguments,
                                                           &count, needs_submit))) {
        return D3D12_DRAW_TOO_LARGE;
    }
    if (pipeline->info.wants_alpha_constant) {
        float alpha[4];
        for (i = 0; i < 4; i++) {
            alpha[i] = draw->blend_constants[3];
        }
        d3d12_draw_state_blend_factor(&draws->state, alpha);
    } else {
        d3d12_draw_state_blend_factor(&draws->state, draw->blend_constants);
    }
    d3d12_draw_state_stencil_ref(&draws->state, draw->stencil_ref);
    d3d12_draw_state_depth_bounds(&draws->state, draws->device.caps.depth_bounds &&
                                                         d3d12_pipeline_has_depth_bounds(&draw->key)
                                                     ? draw->depth_bounds
                                                     : NULL);
    d3d12_draw_state_topology(&draws->state, (uint32_t)d3d12_draws_topology(draw));
    d3d12_draw_state_commit(&draws->state, draws->list);
    d3d12_draws_ready(draws);
    is_counted = d3d12_counting_begin(&draws->counting, draws->list, &counted_slot);
    {
        d3d12_draws_work_note_t work;
        const d3d12_draw_target_t* shown = &draw->depth;
        memset(&work, 0, sizeof(work));
        work.shaders[0] = draw->key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX];
        work.shaders[1] = draw->key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL];
        work.amounts[0] = vertices->index_count;
        work.amounts[1] = draw->instance_count;
        work.amounts[2] = vertices->arguments ? vertices->arguments->count : 1u;
        work.work_kind = (uint8_t)((vertices->indexed ? D3D12_DRAWS_WORK_INDEXED : 0u) |
                                   (vertices->arguments ? D3D12_DRAWS_WORK_ARGUMENTS : 0u) |
                                   (vertices->arguments && vertices->arguments->remade_count != 0
                                        ? D3D12_DRAWS_WORK_REMADE
                                        : 0u));
        for (i = 0; i < D3D12_PIPELINE_TARGETS; i++) {
            if (draw->targets[i].address != 0) {
                if (work.target_count == 0) {
                    shown = &draw->targets[i];
                }
                work.target_count++;
            }
        }
        work.target_width = (uint16_t)(shown->width < 0xFFFFu ? shown->width : 0xFFFFu);
        work.target_height = (uint16_t)(shown->height < 0xFFFFu ? shown->height : 0xFFFFu);
        d3d12_device_note(&draws->device, draws->list, 0, d3d12_draws_batch_work(draws, &work),
                          work.shaders[0], work.shaders[1]);
    }
    if (vertices->arguments) {
        ID3D12GraphicsCommandList_ExecuteIndirect(draws->list,
                                                  vertices->indexed ? draws->indexed_signature
                                                  : vertices->arguments->remade_count != 0
                                                      ? draws->remade_signature
                                                      : draws->draw_signature,
                                                  vertices->arguments->count, arguments.resource,
                                                  arguments.offset, count.resource, count.offset);
    } else if (vertices->indexed) {
        ID3D12GraphicsCommandList_DrawIndexedInstanced(draws->list, vertices->index_count,
                                                       draw->instance_count, 0, vertices->base,
                                                       draw->first_instance);
    } else {
        ID3D12GraphicsCommandList_DrawInstanced(draws->list, vertices->index_count,
                                                draw->instance_count, 0, draw->first_instance);
    }
    if (is_counted) {
        d3d12_counting_end(&draws->counting, draws->list, counted_slot);
    }
    d3d12_draws_done(draws);
    return D3D12_DRAWN;
}

/* What was told of the game's memory since is known before anything is read of it */
static void d3d12_draws_look(d3d12_draws_t* draws) {
    if (draws->textures.host) {
        d3d12_textures_update(&draws->textures);
    }
}

/* --- Motion vectors (d3d12_motion.h) --- */

/* One of the core's own pipelines: found, or asked for and never waited for. NULL without room. */
static d3d12_pipeline_cache_entry_t* d3d12_draws_own_entry(d3d12_draws_t* draws,
                                                           const d3d12_pipeline_key_t* key,
                                                           const d3d12_shader_t* const* shaders) {
    const uint64_t hash = d3d12_pipeline_key_hash(key, 0);
    d3d12_pipeline_cache_entry_t* entry =
        d3d12_pipeline_cache_find(&draws->pipelines, key, hash, 0);
    if (!entry) {
        entry = d3d12_pipeline_cache_add(&draws->pipelines, key, hash, 0);
        if (entry) {
            d3d12_pipeline_maker_ask(&draws->maker, entry, shaders, NULL);
        }
    }
    return entry;
}

/* What was drawn into @from as a colour of one sample, into the target as the depth of its several
 * (D3D12_PASS_SPREAD): the rows are copied into the scratch buffer, a band of them at a time, and
 * drawn from there, so that every format goes the same way. Returns 0 when there is no pipeline
 * for it yet, or with *@needs_submit. */
static int d3d12_draws_spread(d3d12_draws_t* draws, d3d12_drawn_target_t* from,
                              d3d12_drawn_target_t* target, int* needs_submit) {
    d3d12_buffer_t* const scratch = &draws->buffers.scratch;
    const d3d12_image_desc_t* const desc = &target->image.desc;
    const d3d12_shader_t* const shader = draws->passes.shaders[D3D12_PASS_SPREAD];
    const D3D12_CPU_DESCRIPTOR_HANDLE view =
        d3d12_descriptor_pool_handle(&draws->depth_views, target->view);
    const d3d12_shader_t* shaders[D3D12_PIPELINE_STAGES];
    const d3d12_pipeline_t* pipeline;
    d3d12_pipeline_cache_entry_t* entry;
    d3d12_pipeline_key_t key;
    d3d12_image_upload_t rows;
    D3D12_VIEWPORT viewport;
    uint32_t band;
    uint32_t done;
    *needs_submit = 0;
    d3d12_pipeline_key_init(&key);
    key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = d3d12_passes_hash(D3D12_PASS_VERTEX);
    key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = d3d12_passes_hash(D3D12_PASS_SPREAD);
    key.logic_op = LIVERPOOL_LOGIC_COPY;
    key.sample_count = desc->sample_count;
    key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    key.depth_clip_enable = 1;
    key.depth_format = desc->format;
    key.depth_present = 1;
    key.stencil_present = (uint8_t)d3d12_draws_has_stencil(target);
    key.depth_control = (1u << 1) | (1u << 2) | (7u << 4); /* on, written, always */
    memset(shaders, 0, sizeof(shaders));
    shaders[D3D12_PIPELINE_STAGE_VERTEX] = draws->passes.shaders[D3D12_PASS_VERTEX];
    shaders[D3D12_PIPELINE_STAGE_PIXEL] = shader;
    entry = d3d12_draws_own_entry(draws, &key, shaders);
    if (entry && entry->entry_state == D3D12_PIPELINE_ENTRY_PENDING && draws->waits_for_pipelines) {
        d3d12_pipeline_maker_finish(&draws->maker);
    }
    draws->is_own_pending = entry && entry->entry_state == D3D12_PIPELINE_ENTRY_PENDING;
    if (!entry || entry->entry_state != D3D12_PIPELINE_ENTRY_READY ||
        d3d12_image_upload_layout(&from->image, &draws->device, 0, 0, &rows) == 0) {
        return 0;
    }
    pipeline = &entry->pipeline;
    band = draws->spread_most / rows.row_pitch;
    band = band ? band : 1u;
    viewport.TopLeftX = viewport.TopLeftY = 0.0f;
    viewport.Width = (float)desc->width;
    viewport.Height = (float)desc->height;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    /* From the last rows up: a software GPU (llvmpipe) draws the samples of a row above the scissor
     * too, which are those of the next band then */
    for (done = d3d12_draws_resumed(draws, target); done < desc->height; done += band) {
        const uint32_t lines = desc->height - done < band ? desc->height - done : band;
        const uint32_t top = desc->height - done - lines;
        const uint64_t bytes = (uint64_t)rows.row_pitch * lines;
        D3D12_TEXTURE_COPY_LOCATION source;
        D3D12_TEXTURE_COPY_LOCATION to;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu;
        D3D12_GPU_DESCRIPTOR_HANDLE gpu;
        d3d12_draws_place_t words_place;
        d3d12_draws_place_t place;
        uint32_t words[4];
        D3D12_RECT scissor;
        D3D12_BOX box;
        uint32_t i;
        uint64_t at = 0;
        words[0] = rows.row_pitch / 4u;
        words[1] = top;
        words[2] = desc->sample_count;
        words[3] = liverpool_d3d12_texel_bits((DXGI_FORMAT)desc->format) == 16u;
        if (!d3d12_buffers_room(&draws->buffers, &draws->device, bytes,
                                D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &at, needs_submit) ||
            !d3d12_descriptor_ring_take(
                &draws->descriptors, &draws->device,
                pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_descriptors, &cpu,
                &gpu, needs_submit) ||
            !d3d12_draws_read(draws, (uint64_t)(size_t)words, 1, sizeof(words),
                              D3D12_DRAWS_BUFFER_ALIGNMENT, D3D12_DRAWS_SAMPLED, &words_place,
                              needs_submit)) {
            d3d12_draws_resume_at(draws, target, *needs_submit ? done : 0);
            return 0;
        }
        memset(&source, 0, sizeof(source));
        source.pResource = from->image.resource;
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        memset(&to, 0, sizeof(to));
        to.pResource = scratch->resource;
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint = rows.placed;
        to.PlacedFootprint.Offset = at;
        to.PlacedFootprint.Footprint.Height = lines;
        memset(&box, 0, sizeof(box));
        box.top = top;
        box.right = desc->width;
        box.bottom = top + lines;
        box.back = 1;
        d3d12_image_transition(&from->image, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
        d3d12_buffers_transition(scratch, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
        ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &to, 0, 0, 0, &source, &box);
        d3d12_buffers_transition(scratch, draws->list, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        place.resource = scratch->resource;
        place.offset = at;
        place.gpu_address = 0;
        for (i = 0; i < shader->resource_count; i++) {
            const int is_rows = shader->resources[i].lower == 1u;
            D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
            descriptor.ptr =
                cpu.ptr + (size_t)pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].offsets[i] *
                              draws->descriptors.stride;
            d3d12_draws_raw_view(draws, is_rows ? &place : &words_place,
                                 is_rows ? (uint32_t)bytes : (uint32_t)sizeof(words), descriptor);
        }
        scissor.left = 0;
        scissor.top = (LONG)top;
        scissor.right = (LONG)desc->width;
        scissor.bottom = (LONG)(top + lines);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(draws->list, pipeline->root_signature);
        ID3D12GraphicsCommandList_SetPipelineState(draws->list, pipeline->state);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
            draws->list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_table, gpu);
        ID3D12GraphicsCommandList_OMSetRenderTargets(draws->list, 0, NULL, FALSE, &view);
        ID3D12GraphicsCommandList_RSSetViewports(draws->list, 1, &viewport);
        ID3D12GraphicsCommandList_RSSetScissorRects(draws->list, 1, &scissor);
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(draws->list,
                                                         D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12GraphicsCommandList_DrawInstanced(draws->list, 3, 1, 0, 0);
        d3d12_draws_unset(draws); /* nothing of it is the draw's */
    }
    return 1;
}

/* The motion pass's pipeline for the draws of @entry: with the game's state for which pixels it
 * covers and at what depth, and drawn where the depth is equal. Asked for, never waited for. */
static const d3d12_pipeline_cache_entry_t* d3d12_draws_motion_entry(
    d3d12_draws_t* draws, d3d12_pipeline_cache_entry_t* entry) {
    const d3d12_pipeline_key_t* const game = &entry->key;
    const d3d12_shader_t* shaders[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_key_t key;
    if (entry->motion_entry) {
        return entry->motion_entry;
    }
    d3d12_pipeline_key_init(&key);
    key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = d3d12_passes_hash(D3D12_PASS_MOTION_VERTEX);
    key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = d3d12_passes_hash(D3D12_PASS_MOTION);
    key.target_count = 1;
    key.target_formats[0] = D3D12_MOTION_FORMAT;
    key.target_number_formats[0] = LIVERPOOL_NUMBER_FLOAT;
    key.target_write_masks[0] = 3;
    key.logic_op = LIVERPOOL_LOGIC_COPY;
    key.depth_format = game->depth_format;
    key.depth_present = 1;
    key.stencil_present = game->stencil_present;
    key.sample_count = 1;
    key.primitive_type = game->primitive_type;
    key.depth_clip_enable = game->depth_clip_enable;
    key.polygon_control = game->polygon_control;
    key.depth_control = 2u | 2u << 4; /* tested, not written, equal */
    key.depth_bias = game->depth_bias;
    key.depth_bias_clamp = game->depth_bias_clamp;
    key.depth_bias_slope = game->depth_bias_slope;
    key.strip_cut = game->strip_cut;
    memset(shaders, 0, sizeof(shaders));
    shaders[D3D12_PIPELINE_STAGE_VERTEX] = draws->passes.shaders[D3D12_PASS_MOTION_VERTEX];
    shaders[D3D12_PIPELINE_STAGE_PIXEL] = draws->passes.shaders[D3D12_PASS_MOTION];
    entry->motion_entry = d3d12_draws_own_entry(draws, &key, shaders);
    return entry->motion_entry;
}

/* The draw is noted for the motion pass, if it is one into the frame's depth target whose vertices
 * are known: NULL when it is not, and what it stores then goes nowhere */
static d3d12_motion_draw_t* d3d12_draws_motion_note(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                                    const d3d12_pipeline_t* pipeline,
                                                    const d3d12_draws_vertices_t* vertices) {
    d3d12_pipeline_cache_entry_t* const entry =
        (d3d12_pipeline_cache_entry_t*)(void*)((char*)(size_t)pipeline -
                                               offsetof(d3d12_pipeline_cache_entry_t, pipeline));
    const d3d12_pipeline_cache_entry_t* motion_entry;
    d3d12_motion_draw_t* noted;
    uint64_t mesh;
    if (!draws->motion.is_on || draw->depth.address == 0 ||
        draw->depth.address != draws->motion.depth_address || vertices->from_gpu ||
        (draw->key.depth_control & 6u) != 6u) {
        return NULL;
    }
    motion_entry = d3d12_draws_motion_entry(draws, entry);
    if (!motion_entry) {
        return NULL;
    }
    /* Which mesh it is: its buffers and where in them it starts */
    mesh = draw_match_signature(
        draw->attribute_count ? draw->attributes[0].address : 0, (uint64_t)(size_t)draw->indices,
        (uint64_t)draw->vertex_offset << 32 | vertices->first, vertices->count, 0);
    /* The vertex's number is that of the index, which has the draw's offset where it is added */
    noted =
        d3d12_motion_note(&draws->motion,
                          draw_match_signature(draw->key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX],
                                               draw->key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL],
                                               mesh, draw->vertex_count, draw->instance_count),
                          vertices->first - draw->vertex_offset + vertices->index_add,
                          vertices->count, vertices->index_count, draw->instance_count);
    if (noted) {
        noted->entry = motion_entry;
        noted->topology = d3d12_draws_topology(draw);
    }
    return noted;
}

int d3d12_draws_motion(d3d12_draws_t* draws, int on) {
    if (on && !draws->motion.positions && !d3d12_motion_create(&draws->motion, &draws->device)) {
        return 0;
    }
    if (on && !draws->depth_entry) {
        d3d12_pipeline_key_t key;
        const d3d12_shader_t* shaders[D3D12_PIPELINE_STAGES];
        d3d12_pipeline_key_init(&key);
        key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = d3d12_passes_hash(D3D12_PASS_VERTEX);
        key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = d3d12_passes_hash(D3D12_PASS_DEPTH);
        key.target_count = 1;
        key.target_formats[0] = DXGI_FORMAT_R32_FLOAT;
        key.target_number_formats[0] = LIVERPOOL_NUMBER_FLOAT;
        key.target_write_masks[0] = 1;
        key.logic_op = LIVERPOOL_LOGIC_COPY;
        key.sample_count = 1;
        key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
        key.depth_clip_enable = 1;
        memset(shaders, 0, sizeof(shaders));
        shaders[D3D12_PIPELINE_STAGE_VERTEX] = draws->passes.shaders[D3D12_PASS_VERTEX];
        shaders[D3D12_PIPELINE_STAGE_PIXEL] = draws->passes.shaders[D3D12_PASS_DEPTH];
        draws->depth_entry = d3d12_draws_own_entry(draws, &key, shaders);
    }
    d3d12_motion_turn(&draws->motion, on);
    return draws->motion.is_on;
}

uint64_t d3d12_draws_motion_depth(const d3d12_draws_t* draws) {
    return draws->motion.is_on ? draws->motion.depth_address : 0;
}

d3d12_drawn_target_t* d3d12_draws_motion_pick(d3d12_draws_t* draws, uint32_t width,
                                              uint32_t height) {
    const uint64_t address = d3d12_motion_pick(&draws->motion, width, height);
    d3d12_drawn_target_t* found = NULL;
    uint32_t i;
    for (i = 0; address != 0 && i < draws->target_count; i++) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        if (target->address == address && (target->image.desc.usage & D3D12_IMAGE_DEPTH) &&
            target->width == width && target->height >= height &&
            target->image.desc.sample_count == 1 &&
            (!found ||
             draws->draw_count - target->last_draw < draws->draw_count - found->last_draw)) {
            found = target;
        }
    }
    return found;
}

/* A noted draw drawn again: what it reads, as its table. Returns 0 with *@needs_submit. */
static int d3d12_draws_motion_table(d3d12_draws_t* draws, const d3d12_motion_draw_t* noted,
                                    const d3d12_pipeline_t* pipeline, int* needs_submit) {
    const d3d12_shader_t* const shader = draws->passes.shaders[D3D12_PASS_MOTION_VERTEX];
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    struct {
        uint32_t lowest;
        uint32_t count;
        float half_width;
        float half_height;
    } words;
    uint32_t i;
    if (!d3d12_descriptor_ring_take(
            &draws->descriptors, &draws->device,
            pipeline->layout.stages[D3D12_PIPELINE_STAGE_VERTEX].resource_descriptors, &cpu, &gpu,
            needs_submit)) {
        return 0;
    }
    words.lowest = noted->lowest;
    words.count = noted->count;
    words.half_width = noted->viewport.Width * 0.5f;
    words.half_height = noted->viewport.Height * -0.5f;
    for (i = 0; i < shader->resource_count; i++) {
        D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
        d3d12_draws_place_t place;
        uint32_t bytes = noted->places * D3D12_MOTION_PLACE_BYTES;
        descriptor.ptr =
            cpu.ptr + (size_t)pipeline->layout.stages[D3D12_PIPELINE_STAGE_VERTEX].offsets[i] *
                          draws->descriptors.stride;
        place.resource = draws->motion.positions;
        place.offset = (uint64_t)(shader->resources[i].lower == 1u ? noted->now : noted->before) *
                       D3D12_MOTION_PLACE_BYTES;
        if (shader->resources[i].lower == 0) {
            bytes = sizeof(words);
            if (!d3d12_draws_read(draws, (uint64_t)(size_t)&words, 1, sizeof(words),
                                  D3D12_DRAWS_BUFFER_ALIGNMENT, D3D12_DRAWS_SAMPLED, &place,
                                  needs_submit)) {
                return 0;
            }
        }
        d3d12_draws_raw_view(draws, &place, bytes, descriptor);
    }
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        draws->list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_VERTEX].resource_table, gpu);
    return 1;
}

int d3d12_draws_motion_make(d3d12_draws_t* draws, d3d12_drawn_target_t* depth, d3d12_image_t* image,
                            D3D12_CPU_DESCRIPTOR_HANDLE view) {
    static const float nought[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    d3d12_motion_t* const motion = &draws->motion;
    const D3D12_CPU_DESCRIPTOR_HANDLE depth_view =
        d3d12_descriptor_pool_handle(&draws->depth_views, depth->view_read_only);
    const d3d12_pipeline_t* bound = NULL;
    const int is_known = motion->is_on && motion->is_usable && motion->match.has_before;
    int is_begun = 0;
    uint32_t made = 0;
    uint32_t left_out = 0; /* for a pipeline that is not there yet */
    uint32_t i = 0;
    d3d12_pipeline_maker_file(&draws->maker);
    if (!d3d12_draws_list(draws)) {
        return 0;
    }
    d3d12_image_transition(image, draws->list, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_ClearRenderTargetView(draws->list, view, nought, 0, NULL);
    while (is_known && i < motion->draw_count) {
        const d3d12_motion_draw_t* const noted = &motion->draws[i];
        const d3d12_pipeline_t* const pipeline = &noted->entry->pipeline;
        int needs_submit = 0;
        if (noted->entry->entry_state != D3D12_PIPELINE_ENTRY_READY || noted->vertex_count == 0) {
            left_out += noted->entry->entry_state != D3D12_PIPELINE_ENTRY_READY;
            i++;
            continue;
        }
        if (!is_begun) {
            if (!d3d12_draws_list(draws)) {
                return 0;
            }
            is_begun = 1;
            bound = NULL;
            d3d12_motion_use(motion, draws->list, D3D12_MOTION_LIST_READ);
            d3d12_image_transition(
                &depth->image, draws->list,
                (D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_DRAWS_SAMPLED));
            depth->last_mark = 0;
            ID3D12GraphicsCommandList_OMSetRenderTargets(draws->list, 1, &view, FALSE, &depth_view);
        }
        if (pipeline != bound) {
            /* They are all of one root signature's shape, but each has its own */
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(draws->list,
                                                               pipeline->root_signature);
            ID3D12GraphicsCommandList_SetPipelineState(draws->list, pipeline->state);
            bound = pipeline;
        }
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(draws->list, noted->topology);
        if (!d3d12_draws_motion_table(draws, noted, pipeline, &needs_submit)) {
            if (!needs_submit) {
                break;
            }
            d3d12_draws_submit(draws);
            is_begun = 0;
            continue;
        }
        ID3D12GraphicsCommandList_RSSetViewports(draws->list, 1, &noted->viewport);
        ID3D12GraphicsCommandList_RSSetScissorRects(draws->list, 1, &noted->scissor);
        if (noted->indices.SizeInBytes != 0) {
            ID3D12GraphicsCommandList_IASetIndexBuffer(draws->list, &noted->indices);
            ID3D12GraphicsCommandList_DrawIndexedInstanced(draws->list, noted->vertex_count,
                                                           noted->instance_count, 0, 0, 0);
        } else {
            ID3D12GraphicsCommandList_DrawInstanced(draws->list, noted->vertex_count,
                                                    noted->instance_count, 0, 0);
        }
        made++;
        i++;
    }
    d3d12_draws_unset(draws);
    /* A few standing still for a frame or two are not worth starting over for; all are, for
     * want of a pipeline or of any that was there the frame before */
    return is_known &&
           (made != 0 ? motion->match.matched != 0 : left_out + motion->draws_without == 0);
}

int d3d12_draws_depth_make(d3d12_draws_t* draws, d3d12_drawn_target_t* depth, d3d12_image_t* image,
                           D3D12_CPU_DESCRIPTOR_HANDLE view) {
    const d3d12_pipeline_cache_entry_t* const entry = draws->depth_entry;
    const d3d12_pipeline_t* pipeline;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    d3d12_image_view_desc_t desc;
    D3D12_VIEWPORT viewport;
    D3D12_RECT scissor;
    int needs_submit = 0;
    d3d12_pipeline_maker_file(&draws->maker);
    if (!entry || entry->entry_state != D3D12_PIPELINE_ENTRY_READY) {
        return 0;
    }
    pipeline = &entry->pipeline;
    if (!d3d12_descriptor_ring_take(&draws->descriptors, &draws->device, 1, &cpu, &gpu,
                                    &needs_submit)) {
        if (!needs_submit) {
            return 0;
        }
        d3d12_draws_submit(draws);
        if (!d3d12_descriptor_ring_take(&draws->descriptors, &draws->device, 1, &cpu, &gpu,
                                        &needs_submit)) {
            return 0;
        }
    }
    if (!d3d12_draws_list(draws)) {
        return 0;
    }
    memset(&desc, 0, sizeof(desc));
    desc.view_kind = D3D12_IMAGE_VIEW_2D;
    desc.mip_count = 1;
    desc.layer_count = 1;
    d3d12_image_view_sampled(&depth->image, &draws->device, &desc, cpu);
    d3d12_image_transition(
        &depth->image, draws->list,
        (D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_DRAWS_SAMPLED));
    depth->last_mark = 0;
    d3d12_image_transition(image, draws->list, D3D12_RESOURCE_STATE_RENDER_TARGET);
    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    viewport.Width = (float)image->desc.width;
    viewport.Height = (float)image->desc.height;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    scissor.left = 0;
    scissor.top = 0;
    scissor.right = (LONG)image->desc.width;
    scissor.bottom = (LONG)image->desc.height;
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(draws->list, pipeline->root_signature);
    ID3D12GraphicsCommandList_SetPipelineState(draws->list, pipeline->state);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        draws->list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_table, gpu);
    ID3D12GraphicsCommandList_OMSetRenderTargets(draws->list, 1, &view, FALSE, NULL);
    ID3D12GraphicsCommandList_RSSetViewports(draws->list, 1, &viewport);
    ID3D12GraphicsCommandList_RSSetScissorRects(draws->list, 1, &scissor);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(draws->list, pipeline->info.topology);
    ID3D12GraphicsCommandList_DrawInstanced(draws->list, 3, 1, 0, 0);
    d3d12_draws_unset(draws);
    return 1;
}

/* As many layers of each target as all of them have, where the last shader before the rasterizer
 * says which it draws into: else the first is all there is to a target */
static void d3d12_draws_layers_wanted(d3d12_draw_t* draw) {
    const d3d12_shader_t* last = draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader;
    uint32_t layers = D3D12_DRAWS_TARGET_LAYERS;
    int says = 0;
    uint32_t i;
    if (draw->stages[D3D12_PIPELINE_STAGE_DOMAIN].shader) {
        last = draw->stages[D3D12_PIPELINE_STAGE_DOMAIN].shader;
    }
    if (draw->stages[D3D12_PIPELINE_STAGE_GEOMETRY].shader) {
        last = draw->stages[D3D12_PIPELINE_STAGE_GEOMETRY].shader;
    }
    for (i = 0; draw->pass == D3D12_DRAW_PASS_NONE && last && i < last->output_count; i++) {
        says |= last->outputs[i].semantic == DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX;
    }
    for (i = 0; says && i < draw->key.target_count; i++) {
        if (draw->targets[i].address != 0 && draw->targets[i].layers < layers) {
            layers = draw->targets[i].layers;
        }
    }
    if (draw->depth.address != 0 && draw->key.depth_format != DXGI_FORMAT_UNKNOWN &&
        draw->depth.layers < layers) {
        layers = draw->depth.layers;
    }
    if (!says || layers == 0) {
        layers = 1;
    }
    for (i = 0; i < D3D12_PIPELINE_TARGETS; i++) {
        draw->targets[i].layers = layers;
    }
    draw->depth.layers = layers;
    draw->depth_to.layers = layers;
}

static int d3d12_draws_try(d3d12_draws_t* draws, d3d12_draw_t* draw,
                           d3d12_draws_arguments_t* arguments) {
    const d3d12_pipeline_t* pipeline = NULL;
    d3d12_draws_vertices_t vertices;
    int result = d3d12_draws_refuse(draw, arguments);
    int again;
    if (result != D3D12_DRAWN) {
        return result;
    }
    draw->key.vertex_input_count = draw->attribute_count < D3D12_PIPELINE_VERTEX_INPUTS
                                       ? draw->attribute_count
                                       : D3D12_PIPELINE_VERTEX_INPUTS;
    if (draw->key.strip_cut == D3D12_PIPELINE_STRIP_CUT_16 && d3d12_draws_numbers_offset(draw)) {
        /* Its indices are made 32 bits wide */
        draw->key.strip_cut = D3D12_PIPELINE_STRIP_CUT_32;
    }
    d3d12_vertex_inputs_key(draw->attributes, draw->key.vertex_input_count, draw->step_rate_0,
                            draw->step_rate_1, draw->key.vertex_inputs);
    result = d3d12_draws_find_pipeline(draws, draw, !draw->stores_positions, &pipeline);
    if (result != D3D12_DRAWN) {
        return result;
    }
    if (pipeline->info.culls_everything) {
        return D3D12_DRAW_NOTHING;
    }
    d3d12_draws_layers_wanted(draw);
    d3d12_draws_look(draws);
    result = d3d12_draws_find_vertices(draws, draw, arguments, &vertices);
    if (result != D3D12_DRAWN) {
        return result;
    }
    if (!d3d12_draws_begin(draws)) {
        return D3D12_DRAW_LOST;
    }
    d3d12_draw_state_viewports(&draws->state, draw->viewports, draw->viewport_count);
    if (draws->state.viewports_y_turned !=
        (draw->turns_y && draw->viewport_count ? (1u << draw->viewport_count) - 1u : 0u)) {
        return D3D12_DRAW_TURNED;
    }
    draws->motion_draw =
        draw->stores_positions ? d3d12_draws_motion_note(draws, draw, pipeline, &vertices) : NULL;
    /* What a draw takes of the rings it takes whole in one batch: when the batch has had all
     * there is, it is given to the GPU and the draw begun again in the next. Its textures stay
     * read, as far as they were: many large ones met at once can take several. */
    for (again = 0; again < D3D12_DRAWS_BATCHES; again++) {
        int needs_submit = 0;
        result = d3d12_draws_record(draws, draw, pipeline, &vertices, &needs_submit);
        if (draws->is_own_pending) {
            /* What it is drawn over can not be brought there yet: it would be lost under it */
            draws->is_own_pending = 0;
            result = D3D12_DRAW_PIPELINE_WAITED;
            break;
        }
        if (result != D3D12_DRAW_TOO_LARGE || !needs_submit) {
            break;
        }
        d3d12_draws_submit(draws);
        if (!d3d12_draws_begin(draws)) {
            result = D3D12_DRAW_LOST;
            break;
        }
    }
    if (draws->motion_draw) {
        if (result == D3D12_DRAWN) {
            /* The viewport as it was set, of a smaller frame too */
            draws->motion_draw->viewport = draws->state.viewports[0];
            draws->motion_draw->scissor = draws->state.scissors[0];
        } else {
            d3d12_motion_forget(&draws->motion, draws->motion_draw);
        }
        draws->motion_draw = NULL;
    }
    if (result == D3D12_DRAWN && draws->motion.is_on && draw->depth_clears == 0 &&
        draw->key.depth_format != DXGI_FORMAT_UNKNOWN && draw->key.sample_count <= 1) {
        draws->motion.draws_without += draw->without_positions != 0;
        d3d12_motion_depth_draw(&draws->motion, draw->depth.address, draw->depth.width,
                                draw->depth.height, draw->key.depth_control);
    }
    return result;
}

static void d3d12_draws_words(const d3d12_draws_t* draws, uint32_t* to, uint64_t address,
                              uint32_t count) {
    if (draws->copy) {
        draws->copy(to, address, (uint64_t)count * 4u);
    } else {
        memcpy(to, (const void*)(size_t)address, (size_t)count * 4u);
    }
}

/* Whether the vertex shader is to be told where an indirect draw starts */
static int d3d12_draws_reads_start(const d3d12_draw_t* draw) {
    const d3d12_draw_stage_t* const stage = &draw->stages[D3D12_PIPELINE_STAGE_VERTEX];
    uint32_t i;
    for (i = 0; i < stage->buffer_count; i++) {
        if (stage->buffers[i].is_draw_start) {
            return 1;
        }
    }
    return 0;
}

/* One of an indirect draw's, whose arguments are in memory now, made as a draw is that never
 * was indirect: only the vertices it reads are looked at */
static int d3d12_draws_indirect_known(d3d12_draws_t* draws, d3d12_draw_t* draw, uint64_t address) {
    const void* const indices = draw->indices;
    const uint32_t index_count = draw->vertex_count;
    uint32_t words[5];
    uint32_t start[2];
    int result;
    memset(words, 0, sizeof(words));
    if (draw->index_size != 0) {
        d3d12_draws_words(draws, words, address, 5u);
        if (words[2] >= index_count) {
            return D3D12_DRAW_NOTHING;
        }
        draw->indices = (const uint8_t*)indices + (size_t)words[2] * draw->index_size;
        draw->vertex_count = words[0] < index_count - words[2] ? words[0] : index_count - words[2];
        draw->vertex_offset = words[3];
        draw->first_instance = words[4];
    } else {
        d3d12_draws_words(draws, words, address, 4u);
        draw->vertex_count = words[0];
        draw->vertex_offset = words[2];
        draw->first_instance = words[3];
    }
    draw->instance_count = words[1];
    start[0] = draw->vertex_offset;
    start[1] = draw->first_instance;
    draws->draw_start.data = start;
    draws->draw_start.is_host = 1;
    result = d3d12_draws_try(draws, draw, NULL);
    draws->draw_start.data = NULL;
    draw->indices = indices;
    draw->vertex_count = index_count;
    return result;
}

/* An indirect draw. Where the arguments are the CPU's, and there is one draw or they have to be
 * made one by one, they are looked at here; else the GPU reads them, all at once if it can, and
 * makes them anew first where Direct3D 12 does not draw them as they are (d3d12_remake.h). */
static int d3d12_draws_indirect(d3d12_draws_t* draws, d3d12_draw_t* draw) {
    const uint32_t bytes = draw->index_size != 0 ? 20u : 16u;
    const int reads_start = d3d12_draws_reads_start(draw);
    d3d12_draws_arguments_t arguments;
    int result = D3D12_DRAW_NOTHING;
    int is_apart;
    int is_known;
    int is_remade;
    int rewrite;
    uint32_t count = draw->arguments_count;
    uint32_t i;
    d3d12_draws_look(draws);
    memset(&arguments, 0, sizeof(arguments));
    arguments.bytes = bytes;
    arguments.count_address = draw->count_address;
    if (draw->count_address != 0 &&
        !d3d12_buffers_gpu_wrote(&draws->buffers, draw->count_address, 4u)) {
        uint32_t there = 0;
        d3d12_draws_words(draws, &there, draw->count_address, 1u);
        count = there < count ? there : count;
        arguments.count_address = 0;
    }
    if (count == 0) {
        draws->results[D3D12_DRAW_NOTHING]++;
        return D3D12_DRAW_NOTHING;
    }
    is_known = arguments.count_address == 0 &&
               !d3d12_buffers_gpu_wrote(&draws->buffers, draw->arguments_address,
                                        (uint64_t)(count - 1u) * draw->arguments_stride + bytes);
    rewrite = d3d12_draws_rewrite(draw);
    if (is_known) {
        is_remade = 0;
        is_apart = count > 1u && (reads_start || draw->arguments_stride != bytes ||
                                  rewrite != LIVERPOOL_D3D12_REWRITE_NONE);
    } else {
        is_remade = rewrite != LIVERPOOL_D3D12_REWRITE_NONE ||
                    (count > 1u && (reads_start ? arguments.count_address != 0
                                                : draw->arguments_stride != bytes));
        /* Quads without indices all have the same ones */
        is_apart = count > 1u && (reads_start || (rewrite != LIVERPOOL_D3D12_REWRITE_NONE &&
                                                  (draw->index_size != 0 ||
                                                   rewrite != LIVERPOOL_D3D12_REWRITE_QUAD_LIST)));
    }
    if (is_remade) {
        if (count > D3D12_REMAKE_DRAWS_MAX ||
            ((draw->arguments_address | draw->arguments_stride | arguments.count_address) & 3u)) {
            draws->results[D3D12_DRAW_ARGUMENTS]++;
            return D3D12_DRAW_ARGUMENTS;
        }
        arguments.remade_count = count;
        arguments.remade_from = draw->arguments_address;
        arguments.stride = draw->arguments_stride;
    }
    memset(&draws->draw_start, 0, sizeof(draws->draw_start));
    draws->draw_start.bytes = 8u;
    arguments.count = is_apart ? 1u : count;
    for (i = 0; i < (is_apart ? count : 1u); i++) {
        int made;
        arguments.address = draw->arguments_address + (uint64_t)i * draw->arguments_stride;
        arguments.remade_number = i;
        if (is_known && (is_apart || count == 1u)) {
            made = d3d12_draws_indirect_known(draws, draw, arguments.address);
        } else {
            draws->draw_start.data =
                (const void*)(size_t)(arguments.address + (draw->index_size != 0 ? 12u : 8u));
            draws->draw_start.is_host = 0;
            made = d3d12_draws_try(draws, draw, &arguments);
        }
        draws->results[made]++;
        if (made == D3D12_DRAWN) {
            draw->depth_clears = 0; /* once, before the first */
        }
        if (made == D3D12_DRAW_PIPELINE_WAITED && result != D3D12_DRAWN) {
            /* It may be there by the next of them, and part of the draw would be made */
            return made;
        }
        result = result == D3D12_DRAWN ? result : made;
    }
    return result;
}

/* --- The console's own passes over its targets --- */

/* All of the target was written, by what has just been counted as a draw */
static void d3d12_draws_passed(d3d12_draws_t* draws, d3d12_drawn_target_t* target) {
    d3d12_draws_target_settle(draws, target);
    target->cleared = 0;
    target->last_mark = 0;
    target->last_draw = draws->draw_count;
    target->written_draw = draws->draw_count;
    target->drawn_frame = draws->frame;
    target->used_frame = draws->frame;
}

/* The same place of both, from the corner: @from has as many samples as @to, or they are of
 * one size */
static void d3d12_draws_pass_copy(d3d12_draws_t* draws, d3d12_image_t* from, d3d12_image_t* to) {
    d3d12_image_transition(from, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d12_image_transition(to, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
    if (from->desc.width == to->desc.width && from->desc.height == to->desc.height &&
        from->desc.depth_or_layers == to->desc.depth_or_layers) {
        ID3D12GraphicsCommandList_CopyResource(draws->list, to->resource, from->resource);
    } else {
        D3D12_TEXTURE_COPY_LOCATION source;
        D3D12_TEXTURE_COPY_LOCATION destination;
        D3D12_BOX box;
        memset(&source, 0, sizeof(source));
        memset(&destination, 0, sizeof(destination));
        source.pResource = from->resource;
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        destination.pResource = to->resource;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        memset(&box, 0, sizeof(box));
        box.right = from->desc.width < to->desc.width ? from->desc.width : to->desc.width;
        box.bottom = from->desc.height < to->desc.height ? from->desc.height : to->desc.height;
        box.back = 1;
        ID3D12GraphicsCommandList_CopyTextureRegion(draws->list, &destination, 0, 0, 0, &source,
                                                    &box);
    }
}

/* A pass that takes a draw: sample @sample of what was drawn at @address, by @shader, into
 * the draw's target @number */
static int d3d12_draws_pass_sample(d3d12_draws_t* draws, const d3d12_draw_t* pass, uint32_t number,
                                   uint64_t address, const d3d12_drawn_target_t* from,
                                   unsigned number_format, uint32_t shader) {
    d3d12_draw_image_t image;
    d3d12_draw_buffer_t buffer;
    d3d12_draw_t draw;
    uint32_t words[4];
    memset(words, 0, sizeof(words));
    words[0] = pass->pass_sample % from->image.desc.sample_count;
    memset(&buffer, 0, sizeof(buffer));
    buffer.data = words;
    buffer.bytes = sizeof(words);
    buffer.is_host = 1;
    memset(&image, 0, sizeof(image));
    image.address = address;
    image.width = from->width;
    image.height = from->height;
    image.format = from->image.desc.format;
    image.number_format = (uint8_t)number_format;
    image.mip_count = 1;
    image.is_plain = 1;
    image.layer_count = 1;
    image.swizzle[0] = LIVERPOOL_SWIZZLE_RED;
    image.swizzle[1] = LIVERPOOL_SWIZZLE_GREEN;
    image.swizzle[2] = LIVERPOOL_SWIZZLE_BLUE;
    image.swizzle[3] = LIVERPOOL_SWIZZLE_ALPHA;
    memset(&draw, 0, sizeof(draw));
    d3d12_pipeline_key_init(&draw.key);
    draw.key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = d3d12_passes_hash(D3D12_PASS_VERTEX);
    draw.key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = d3d12_passes_hash(shader);
    draw.key.target_count = 1;
    draw.key.target_formats[0] = pass->key.target_formats[number];
    draw.key.target_number_formats[0] = pass->key.target_number_formats[number];
    draw.key.target_write_masks[0] =
        pass->pass == D3D12_DRAW_PASS_RESOLVE ? 0xf : pass->key.target_write_masks[number];
    draw.key.logic_op = LIVERPOOL_LOGIC_COPY;
    draw.key.sample_count = 1;
    draw.key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    draw.key.depth_clip_enable = 1;
    draw.stages[D3D12_PIPELINE_STAGE_VERTEX].shader = draws->passes.shaders[D3D12_PASS_VERTEX];
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].shader = draws->passes.shaders[shader];
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].buffers = &buffer;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].buffer_count = 1;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &image;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
    draw.targets[0] = pass->targets[number];
    draw.viewports[0].y = (float)draw.targets[0].height;
    draw.viewports[0].width = (float)draw.targets[0].width;
    draw.viewports[0].height = -(float)draw.targets[0].height;
    draw.viewports[0].max_depth = 1.0f;
    draw.viewports[0].scissor_width = draw.targets[0].width;
    draw.viewports[0].scissor_height = draw.targets[0].height;
    draw.viewport_count = 1;
    draw.vertex_count = 3;
    draw.instance_count = 1;
    return d3d12_draws_try(draws, &draw, NULL);
}

static int d3d12_draws_pass_clear(d3d12_draws_t* draws, const d3d12_draw_t* draw) {
    const d3d12_draw_target_t* const wanted = &draw->targets[0];
    uint32_t i;
    if (wanted->address == 0 || wanted->meta_address == 0 ||
        draw->key.target_formats[0] == DXGI_FORMAT_UNKNOWN) {
        return D3D12_DRAW_NOTHING;
    }
    if (!d3d12_draws_latest(draws, wanted->address, 0)) {
        /* Cleared, and not drawn into yet: made so */
        d3d12_draws_target_room(draws);
        i = d3d12_draws_target(draws, wanted, draw->key.target_formats[0], draw->key.sample_count,
                               0, 0.0f, 0);
        if (i == D3D12_DRAWS_TARGETS) {
            return D3D12_DRAW_NO_TARGET;
        }
        draws->draw_count++;
        draws->targets[i].number_format = draw->key.target_number_formats[0];
        d3d12_draws_passed(draws, &draws->targets[i]);
        return D3D12_DRAWN;
    }
    if (!d3d12_draws_begin(draws)) {
        return D3D12_DRAW_LOST;
    }
    for (i = 0; i < draws->target_count; i++) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        if (target->address == wanted->address && target->cleared &&
            !(target->image.desc.usage & D3D12_IMAGE_DEPTH)) {
            memcpy(target->clear_colour, wanted->clear_colour, sizeof(target->clear_colour));
            target->last_mark = 0;
            target->used_frame = draws->frame;
            d3d12_draws_clear_pending(draws, target);
        }
    }
    return D3D12_DRAWN;
}

static int d3d12_draws_pass_resolve(d3d12_draws_t* draws, const d3d12_draw_t* draw) {
    const uint16_t format = draw->key.target_formats[1];
    d3d12_drawn_target_t* from;
    d3d12_drawn_target_t* to;
    d3d12_image_t* source;
    uint32_t number;
    d3d12_draws_target_room(draws);
    from = d3d12_draws_latest(draws, draw->targets[0].address, 0);
    if (!from || draw->targets[1].address == 0 ||
        draw->targets[1].address == draw->targets[0].address || format == DXGI_FORMAT_UNKNOWN) {
        return D3D12_DRAW_NOTHING;
    }
    source = &from->image;
    if (source->desc.sample_count > 1 && !d3d12_draws_resolves(draws, source->desc.format)) {
        /* Whole numbers have no mean: the first sample */
        const unsigned component = d3d12_draws_number_class(from->number_format);
        if (component != d3d12_draws_number_class(draw->key.target_number_formats[1])) {
            return D3D12_DRAW_NOTHING;
        }
        return d3d12_draws_pass_sample(draws, draw, 1u, from->address, from, from->number_format,
                                       d3d12_passes_colour(component));
    }
    if (liverpool_d3d12_typeless_format((DXGI_FORMAT)source->desc.format) !=
        liverpool_d3d12_typeless_format((DXGI_FORMAT)format)) {
        return D3D12_DRAW_NOTHING;
    }
    number = d3d12_draws_target(draws, &draw->targets[1], format, 1u, 0, 0.0f, 0);
    if (number == D3D12_DRAWS_TARGETS) {
        return D3D12_DRAW_NO_TARGET;
    }
    if (!d3d12_draws_begin(draws)) {
        return D3D12_DRAW_LOST;
    }
    to = &draws->targets[number];
    if (source->desc.sample_count > 1 && source->desc.width == to->image.desc.width &&
        source->desc.height == to->image.desc.height) {
        if (from->cleared) {
            d3d12_draws_clear_pending(draws, from);
        }
        d3d12_draws_resolve_image(draws, source, &to->image);
    } else {
        source = d3d12_draws_single(draws, from);
        if (!source) {
            return D3D12_DRAW_NO_TARGET;
        }
        d3d12_draws_pass_copy(draws, source, &to->image);
    }
    draws->draw_count++;
    from->last_mark = 0;
    from->used_frame = draws->frame;
    to->number_format = draw->key.target_number_formats[1];
    memcpy(to->clear_colour, draw->targets[1].clear_colour, sizeof(to->clear_colour));
    d3d12_draws_passed(draws, to);
    return D3D12_DRAWN;
}

static int d3d12_draws_pass_depth_to_colour(d3d12_draws_t* draws, const d3d12_draw_t* draw) {
    const d3d12_drawn_target_t* from;
    d3d12_draws_target_room(draws);
    from = d3d12_draws_latest(draws, draw->depth.address, 1);
    if (!from || from->image.desc.sample_count <= 1 || draw->targets[0].address == 0 ||
        draw->key.target_formats[0] == DXGI_FORMAT_UNKNOWN ||
        (draw->pass_stencil && from->stencil_address == 0)) {
        return D3D12_DRAW_NOTHING;
    }
    return d3d12_draws_pass_sample(
        draws, draw, 0, draw->pass_stencil ? from->stencil_address : from->address, from,
        draw->pass_stencil ? LIVERPOOL_NUMBER_UINT : LIVERPOOL_NUMBER_FLOAT,
        d3d12_passes_plane(draw->pass_stencil != 0,
                           d3d12_draws_number_class(draw->key.target_number_formats[0])));
}

static int d3d12_draws_pass_depth_copy(d3d12_draws_t* draws, const d3d12_draw_t* draw) {
    d3d12_draw_target_t wanted = draw->depth_to;
    d3d12_drawn_target_t* from;
    d3d12_drawn_target_t* to;
    uint32_t number;
    d3d12_draws_target_room(draws);
    from = d3d12_draws_latest(draws, draw->depth.address, 1);
    if (!from || wanted.address == 0 || wanted.address == draw->depth.address) {
        return D3D12_DRAW_NOTHING;
    }
    wanted.width = from->width;
    wanted.height = from->height;
    number = d3d12_draws_target(draws, &wanted, from->image.desc.format,
                                from->image.desc.sample_count, 1, draw->depth_clear_value, 0);
    if (number == D3D12_DRAWS_TARGETS) {
        return D3D12_DRAW_NO_TARGET;
    }
    if (!d3d12_draws_begin(draws)) {
        return D3D12_DRAW_LOST;
    }
    if (from->cleared) {
        d3d12_draws_clear_pending(draws, from);
    }
    to = &draws->targets[number];
    d3d12_draws_pass_copy(draws, &from->image, &to->image);
    draws->draw_count++;
    from->last_mark = 0;
    from->used_frame = draws->frame;
    d3d12_draws_target_stencil(draws, to, wanted.stencil_address);
    to->clear_depth = draw->depth_clear_value;
    d3d12_draws_passed(draws, to);
    return D3D12_DRAWN;
}

static int d3d12_draws_pass(d3d12_draws_t* draws, const d3d12_draw_t* draw) {
    /* What was told of the game's memory is known first, as before a draw */
    d3d12_draws_look(draws);
    switch (draw->pass) {
    case D3D12_DRAW_PASS_CLEAR:
        return d3d12_draws_pass_clear(draws, draw);
    case D3D12_DRAW_PASS_RESOLVE:
        return d3d12_draws_pass_resolve(draws, draw);
    case D3D12_DRAW_PASS_DEPTH_TO_COLOUR:
        return d3d12_draws_pass_depth_to_colour(draws, draw);
    case D3D12_DRAW_PASS_DEPTH_COPY:
        return d3d12_draws_pass_depth_copy(draws, draw);
    default:
        return D3D12_DRAW_NOTHING;
    }
}

int d3d12_draws_draw(d3d12_draws_t* draws, d3d12_draw_t* draw) {
    int result;
    draws->is_busy = 1;
    draw->key.sample_count = (uint8_t)liverpool_d3d12_sample_count(
        draw->key.sample_count ? draw->key.sample_count : 1u, draws->sample_counts);
    if (draw->pass != D3D12_DRAW_PASS_NONE) {
        d3d12_draws_layers_wanted(draw); /* the first */
        result = d3d12_draws_pass(draws, draw);
        draws->results[result]++;
    } else if (draw->arguments_address != 0) {
        result = d3d12_draws_indirect(draws, draw);
    } else {
        result = d3d12_draws_try(draws, draw, NULL);
        /* (one that stores its positions is made without meanwhile, and counted then) */
        if (!draw->stores_positions || result != D3D12_DRAW_PIPELINE_WAITED) {
            draws->results[result]++;
        }
    }
    draws->is_busy = 0;
    if (draws->is_apart || draws->device.is_lost) {
        d3d12_draws_check(draws, &draw->key, 0, draw->key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX],
                          draw->key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL]);
    }
    return result;
}

/* --- A dispatch --- */

static int d3d12_draws_find_compute(d3d12_draws_t* draws, const d3d12_dispatch_t* dispatch,
                                    const d3d12_pipeline_t** pipeline) {
    d3d12_pipeline_cache_entry_t* entry;
    d3d12_pipeline_key_t key;
    uint64_t hash;
    d3d12_pipeline_key_compute(&key, dispatch->shader_hash);
    hash = d3d12_pipeline_key_hash(&key, 1);
    d3d12_pipeline_maker_file(&draws->maker);
    entry = d3d12_pipeline_cache_find(&draws->pipelines, &key, hash, 1);
    if (!entry) {
        const d3d12_shader_t* shaders[D3D12_PIPELINE_STAGES];
        entry = d3d12_pipeline_cache_add(&draws->pipelines, &key, hash, 1);
        if (!entry) {
            return D3D12_DRAW_PIPELINE_FAILED;
        }
        memset((void*)shaders, 0, sizeof(shaders));
        shaders[0] = dispatch->stage.shader;
        d3d12_pipeline_maker_ask(&draws->maker, entry, shaders, NULL);
    }
    if (entry->entry_state == D3D12_PIPELINE_ENTRY_PENDING) {
        /* What a dispatch makes is used by what follows, and is often made once: it is not left
         * out while its pipeline is made, as a draw is */
        d3d12_pipeline_maker_finish(&draws->maker);
    }
    if (entry->entry_state != D3D12_PIPELINE_ENTRY_READY ||
        entry->refusals >= D3D12_DRAWS_REFUSALS) {
        return D3D12_DRAW_PIPELINE_FAILED;
    }
    *pipeline = &entry->pipeline;
    return D3D12_DRAWN;
}

static int d3d12_draws_record_dispatch(d3d12_draws_t* draws, const d3d12_dispatch_t* dispatch,
                                       const d3d12_pipeline_t* pipeline, int* needs_submit) {
    const uint64_t at = dispatch->groups_address;
    const int from_gpu = at != 0 && d3d12_buffers_gpu_wrote(&draws->buffers, at, 12);
    d3d12_draws_place_t place;
    uint32_t groups[3];
    d3d12_draws_begin_use(draws);
    if (!d3d12_draws_gather(draws, &dispatch->stage, 1, needs_submit) ||
        !d3d12_draws_gather(draws, &dispatch->stage, 0, needs_submit)) {
        return D3D12_DRAW_TOO_LARGE;
    }
    memcpy(groups, dispatch->groups, sizeof(groups));
    if (from_gpu) {
        /* The gathered can take in the arguments' place, but nothing after this changes it */
        d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream, at, 12, 0,
                          needs_submit);
        if (*needs_submit) {
            return D3D12_DRAW_TOO_LARGE;
        }
    } else if (at != 0) {
        d3d12_draws_words(draws, groups, at, 3u);
    }
    if (!from_gpu && (groups[0] == 0 || groups[1] == 0 || groups[2] == 0)) {
        return D3D12_DRAW_NOTHING;
    }
    if (groups[0] > D3D12_DRAWS_GROUPS_MAX || groups[1] > D3D12_DRAWS_GROUPS_MAX ||
        groups[2] > D3D12_DRAWS_GROUPS_MAX) {
        return D3D12_DRAW_NOTHING; /* the device would be lost by it */
    }
    d3d12_draws_say_written(draws, &dispatch->stage);
    ID3D12GraphicsCommandList_SetComputeRootSignature(draws->list, pipeline->root_signature);
    ID3D12GraphicsCommandList_SetPipelineState(draws->list, pipeline->state);
    draws->pipeline = NULL; /* the draws' is not set any more */
    if (!d3d12_draws_tables(draws, pipeline, 0, &dispatch->stage, 1, needs_submit)) {
        return D3D12_DRAW_TOO_LARGE;
    }
    if (from_gpu && !d3d12_draws_read(draws, at, 0, 12, 4u, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                      &place, needs_submit)) {
        return D3D12_DRAW_TOO_LARGE;
    }
    d3d12_draws_ready(draws);
    {
        d3d12_draws_work_note_t work;
        memset(&work, 0, sizeof(work));
        work.shaders[0] = dispatch->shader_hash;
        work.work_kind =
            (uint8_t)(D3D12_DRAWS_WORK_COMPUTE | (from_gpu ? D3D12_DRAWS_WORK_ARGUMENTS : 0u));
        if (!from_gpu) {
            memcpy(work.amounts, groups, sizeof(work.amounts));
        }
        d3d12_device_note(&draws->device, draws->list, 1, d3d12_draws_batch_work(draws, &work),
                          work.shaders[0], 0);
    }
    if (from_gpu) {
        ID3D12GraphicsCommandList_ExecuteIndirect(draws->list, draws->dispatch_signature, 1,
                                                  place.resource, place.offset, NULL, 0);
    } else {
        ID3D12GraphicsCommandList_Dispatch(draws->list, groups[0], groups[1], groups[2]);
    }
    d3d12_draws_done(draws);
    return D3D12_DRAWN;
}

int d3d12_draws_dispatch(d3d12_draws_t* draws, const d3d12_dispatch_t* dispatch) {
    const d3d12_pipeline_t* pipeline = NULL;
    int result = dispatch->stage.shader ? d3d12_draws_find_compute(draws, dispatch, &pipeline)
                                        : D3D12_DRAW_NOTHING;
    int again;
    draws->is_busy = 1;
    if (result == D3D12_DRAWN) {
        d3d12_draws_look(draws);
        d3d12_draws_target_room(draws);
        draws->draw_count++;
        for (again = 0; again < D3D12_DRAWS_BATCHES; again++) {
            int needs_submit = 0;
            if (!d3d12_draws_begin(draws)) {
                result = D3D12_DRAW_LOST;
                break;
            }
            result = d3d12_draws_record_dispatch(draws, dispatch, pipeline, &needs_submit);
            if (result != D3D12_DRAW_TOO_LARGE || !needs_submit) {
                break;
            }
            d3d12_draws_submit(draws);
        }
    }
    draws->is_busy = 0;
    draws->dispatch_results[result]++;
    if (draws->is_apart || draws->device.is_lost) {
        d3d12_pipeline_key_t key;
        d3d12_pipeline_key_compute(&key, dispatch->shader_hash);
        d3d12_draws_check(draws, &key, 1, dispatch->shader_hash, 0);
    }
    return result;
}

void d3d12_draws_dispatch_left_out(d3d12_draws_t* draws, int result) {
    if (result >= 0 && result < D3D12_DRAW_RESULTS) {
        draws->dispatch_results[result]++;
    }
}

/* --- The emulated GPU's own fills and copies --- */

int d3d12_draws_gds(d3d12_draws_t* draws, const void* memory, uint32_t bytes) {
    if (!d3d12_buffers_own(&draws->buffers, &draws->device, (uint64_t)(size_t)memory, bytes)) {
        return 0;
    }
    draws->gds = (uint64_t)(size_t)memory;
    return 1;
}

/* The buffer of @address, @size, for a copy; the batch given to the GPU when it is full */
static d3d12_buffer_t* d3d12_draws_copy_buffer(d3d12_draws_t* draws, uint64_t address,
                                               uint64_t size, int is_written) {
    int again;
    for (again = 0; again < D3D12_DRAWS_BATCHES; again++) {
        int needs_submit = 0;
        d3d12_buffer_t* const buffer =
            d3d12_draws_begin(draws)
                ? d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                                    address, size, is_written, &needs_submit)
                : NULL;
        if (buffer || !needs_submit) {
            return buffer;
        }
        d3d12_draws_submit(draws);
    }
    return NULL;
}

/* A piece of the upload buffer to copy from, the same */
static void* d3d12_draws_copy_room(d3d12_draws_t* draws, uint64_t size, uint64_t* offset) {
    int needs_submit = 0;
    void* room =
        d3d12_stream_buffer_take(&draws->stream, &draws->device, size, 256u, offset, &needs_submit);
    if (!room && needs_submit) {
        d3d12_draws_submit(draws);
        room = d3d12_draws_begin(draws)
                   ? d3d12_stream_buffer_take(&draws->stream, &draws->device, size, 256u, offset,
                                              &needs_submit)
                   : NULL;
    }
    return room;
}

static void d3d12_draws_fill_it(d3d12_draws_t* draws, uint64_t address, uint32_t bytes,
                                uint32_t value) {
    uint32_t done = 0;
    bytes &= ~3u;
    d3d12_draws_look(draws);
    if (bytes == 0 || !d3d12_buffers_has(&draws->buffers, address, bytes)) {
        return;
    }
    d3d12_draws_buffer_written(draws, address, bytes);
    while (done < bytes) {
        const uint32_t piece =
            bytes - done < D3D12_DRAWS_PIECE_BYTES ? bytes - done : D3D12_DRAWS_PIECE_BYTES;
        d3d12_buffer_t* const to = d3d12_draws_copy_buffer(draws, address, bytes, 1);
        uint64_t offset = 0;
        uint32_t* const room = to ? (uint32_t*)d3d12_draws_copy_room(draws, piece, &offset) : NULL;
        uint32_t i;
        if (!room) {
            return;
        }
        for (i = 0; i < piece / 4u; i++) {
            room[i] = value;
        }
        d3d12_buffers_transition(to, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
        ID3D12GraphicsCommandList_CopyBufferRegion(draws->list, to->resource,
                                                   address - to->begin + done,
                                                   draws->stream.resource, offset, piece);
        done += piece;
    }
}

static int d3d12_draws_copy_it(d3d12_draws_t* draws, uint64_t to, uint64_t from, uint32_t bytes) {
    uint32_t done = 0;
    int from_gpu;
    d3d12_draws_look(draws);
    if (bytes == 0) {
        return 1;
    }
    from_gpu = d3d12_buffers_gpu_wrote(&draws->buffers, from, bytes);
    if (!from_gpu && !d3d12_buffers_has(&draws->buffers, to, bytes)) {
        return 1;
    }
    d3d12_draws_buffer_written(draws, to, bytes);
    while (done < bytes) {
        const uint32_t piece =
            bytes - done < D3D12_DRAWS_PIECE_BYTES ? bytes - done : D3D12_DRAWS_PIECE_BYTES;
        d3d12_buffer_t* target;
        d3d12_buffer_t* source;
        uint64_t offset = 0;
        if (!d3d12_draws_copy_buffer(draws, to, bytes, 1)) {
            return !from_gpu;
        }
        if (from_gpu) {
            int needs_submit = 0;
            source = d3d12_draws_copy_buffer(draws, from, bytes, 0);
            target = d3d12_draws_copy_buffer(draws, to, bytes, 1); /* it may have been moved */
            if (!source || !target) {
                return 0;
            }
            offset = from - source->begin + done;
            if (source == target) {
                /* A buffer is not copied to from itself */
                source = d3d12_buffers_aside(&draws->buffers, &draws->device, draws->list, source,
                                             offset, piece, &offset, &needs_submit);
                if (!source && needs_submit) {
                    d3d12_draws_submit(draws);
                    continue;
                }
                if (!source) {
                    return 0;
                }
            }
            d3d12_buffers_transition(source, draws->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
            d3d12_buffers_transition(target, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
            ID3D12GraphicsCommandList_CopyBufferRegion(draws->list, target->resource,
                                                       to - target->begin + done, source->resource,
                                                       offset, piece);
        } else {
            void* const room = d3d12_draws_copy_room(draws, piece, &offset);
            target = d3d12_draws_copy_buffer(draws, to, bytes, 1);
            if (!room || !target) {
                return 1;
            }
            if (draws->copy && from != draws->gds) {
                draws->copy(room, from + done, piece);
            } else {
                memcpy(room, (const void*)(size_t)(from + done), piece);
            }
            d3d12_buffers_transition(target, draws->list, D3D12_RESOURCE_STATE_COPY_DEST);
            ID3D12GraphicsCommandList_CopyBufferRegion(draws->list, target->resource,
                                                       to - target->begin + done,
                                                       draws->stream.resource, offset, piece);
        }
        done += piece;
    }
    return !from_gpu;
}

void d3d12_draws_fill(d3d12_draws_t* draws, uint64_t address, uint32_t bytes, uint32_t value) {
    draws->is_busy = 1;
    d3d12_draws_fill_it(draws, address, bytes, value);
    draws->is_busy = 0;
}

int d3d12_draws_copy(d3d12_draws_t* draws, uint64_t to, uint64_t from, uint32_t bytes) {
    int is_in_memory;
    draws->is_busy = 1;
    is_in_memory = d3d12_draws_copy_it(draws, to, from, bytes);
    draws->is_busy = 0;
    if (!is_in_memory && draws->gds != 0 && to - draws->gds < D3D12_LANDING_WINDOW) {
        draws->gds_is_new = 1;
    }
    return is_in_memory;
}

/* --- Brought back --- */

/* --- What the game reads of what was drawn --- */

/* Room for the small ones, and for all */
#define D3D12_DRAWS_RESULTS_BYTES ((uint64_t)1024 * 1024)
#define D3D12_DRAWS_RESULTS_BYTES_ALL ((uint64_t)32 * 1024 * 1024)

int d3d12_draws_results(d3d12_draws_t* draws,
                        void (*write)(uint64_t address, const void* from, uint64_t size),
                        int are_all) {
    draws->results_are_all = are_all;
    return d3d12_results_create(&draws->brought, &draws->device,
                                are_all ? D3D12_DRAWS_RESULTS_BYTES_ALL : D3D12_DRAWS_RESULTS_BYTES,
                                write);
}

/* The batch is given to the GPU and waited for, and what it copied out written */
static void d3d12_draws_write_results(d3d12_draws_t* draws) {
    uint32_t i;
    d3d12_device_wait(&draws->device, d3d12_draws_submit(draws));
    d3d12_results_write(&draws->brought);
    for (i = 0; i < draws->target_count; i++) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        if (target->is_result != D3D12_DRAWS_RESULT_TAKEN) {
            continue;
        }
        target->is_result = D3D12_DRAWS_RESULT_NONE;
        /* Memory has what the target has: it is not the game that wrote it */
        target->memory.is_dirty = 1;
        d3d12_draws_target_settle(draws, target);
        if (draws->buffers.count != 0) {
            /* A shader that reads that memory as a buffer finds it too */
            d3d12_buffers_written(&draws->buffers, target->memory.desc.address,
                                  target->memory.desc.bytes);
        }
    }
}

void d3d12_draws_bring_results(d3d12_draws_t* draws) {
    uint32_t i;
    if (draws->results_wanted == 0) {
        return;
    }
    draws->results_wanted = 0;
    d3d12_textures_update(&draws->textures); /* what the game has written by now */
    for (i = 0; i < draws->target_count; i++) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        int again;
        if (target->is_result != D3D12_DRAWS_RESULT_WANTED) {
            continue;
        }
        target->is_result = D3D12_DRAWS_RESULT_NONE;
        d3d12_textures_look(&draws->textures, &target->memory);
        if (target->memory.is_dirty || target->memory_buffer || d3d12_draws_is_smaller(target)) {
            continue; /* something newer was written there, or it is not what the game asked for */
        }
        for (again = 0; again < 2; again++) {
            if (!d3d12_draws_begin(draws)) {
                break;
            }
            if (target->cleared) {
                d3d12_draws_clear_pending(draws, target);
            }
            if (d3d12_results_take(&draws->brought, &draws->device, draws->list, &target->image,
                                   &target->memory.desc)) {
                target->last_mark = 0;
                target->is_result = D3D12_DRAWS_RESULT_TAKEN;
                break;
            }
            d3d12_draws_write_results(draws); /* room for it */
        }
    }
    if (draws->brought.count != 0) {
        d3d12_draws_write_results(draws);
    }
}

int d3d12_draws_readbacks(d3d12_draws_t* draws, const d3d12_landing_host_t* host) {
    d3d12_landing_destroy(&draws->landing);
    if (d3d12_landing_create(&draws->landing, &draws->device, &draws->buffers, host)) {
        return 1;
    }
    d3d12_landing_create(&draws->landing, &draws->device, &draws->buffers, NULL);
    return 0;
}

/* What was copied out up to @mark lands; 0: the batch being recorded, which is given to the GPU
 * for it */
static void d3d12_draws_land_at(d3d12_draws_t* draws, uint64_t mark) {
    if (mark == 0) {
        mark = d3d12_draws_submit(draws);
    }
    if (d3d12_device_completed(&draws->device) < mark) {
        draws->landing.waits++;
        d3d12_device_wait(&draws->device, mark);
    }
    d3d12_landing_land(&draws->landing, &draws->device);
}

void d3d12_draws_land(d3d12_draws_t* draws, uint64_t address, uint64_t size) {
    const uint64_t none = ~(uint64_t)0;
    uint64_t window = address & ~(D3D12_LANDING_WINDOW - 1u);
    uint64_t mark = none;
    /* (Busy: it is this thread that touches it, in the middle of a draw) */
    while (!draws->is_busy && draws->landing.counts && window < address + size) {
        ID3D12GraphicsCommandList* const list = d3d12_draws_begin(draws);
        if (!list) {
            break;
        }
        if (d3d12_landing_is_wanted(&draws->landing, window, 1)) {
            d3d12_landing_note(&draws->landing, window);
            if (!d3d12_landing_take(&draws->landing, list, window, &mark)) {
                /* Every slot is taken: all of them land, and it goes on */
                d3d12_draws_land_at(draws, 0);
                mark = none;
                continue;
            }
        }
        window += D3D12_LANDING_WINDOW;
    }
    if (mark != none) {
        d3d12_draws_land_at(draws, mark);
    }
    /* It goes on whatever came of it, and is not stopped there again */
    if (draws->landing.host && draws->landing.host->watch_reads) {
        draws->landing.host->watch_reads(address, size, 0);
    }
}

void d3d12_draws_read_gds(d3d12_draws_t* draws, void* memory, uint32_t bytes) {
    int needs_submit = 0;
    d3d12_buffer_t* buffer;
    uint32_t slot;
    if (!draws->gds_is_new || !d3d12_draws_begin(draws)) {
        return;
    }
    buffer = d3d12_buffers_get(&draws->buffers, &draws->device, draws->list, &draws->stream,
                               draws->gds, bytes, D3D12_BUFFERS_READ, &needs_submit);
    if (!buffer) {
        return;
    }
    slot = d3d12_landing_copy(&draws->landing, draws->list, buffer, 0, bytes);
    if (slot == ~0u) {
        d3d12_draws_land_at(draws, 0);
        if (!d3d12_draws_begin(draws)) {
            return;
        }
        slot = d3d12_landing_copy(&draws->landing, draws->list, buffer, 0, bytes);
    }
    if (slot != ~0u) {
        d3d12_device_wait(&draws->device, d3d12_draws_submit(draws));
        d3d12_landing_read(&draws->landing, slot, memory, bytes);
        draws->gds_is_new = 0;
    }
}

void d3d12_draws_left_out(d3d12_draws_t* draws, int result) {
    if (result >= 0 && result < D3D12_DRAW_RESULTS) {
        draws->results[result]++;
    }
}

int d3d12_draws_has_meta(const d3d12_draws_t* draws) {
    uint32_t i;
    for (i = 0; i < draws->target_count; i++) {
        if (draws->targets[i].meta_address != 0) {
            return 1;
        }
    }
    return 0;
}

int d3d12_draws_is_meta(const d3d12_draws_t* draws, uint64_t address) {
    uint32_t i;
    for (i = 0; address != 0 && i < draws->target_count; i++) {
        if (draws->targets[i].meta_address == address) {
            return 1;
        }
    }
    return 0;
}

static int d3d12_draws_fill_stencil_it(d3d12_draws_t* draws, uint64_t address, uint64_t bytes,
                                       uint32_t word) {
    const uint32_t value = word & 0xffu;
    int found = 0;
    uint32_t i;
    if (address == 0 || word != value * 0x01010101u) {
        return 0;
    }
    for (i = 0; i < draws->target_count; i++) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        /* (one that holds nothing yet gets a stencil of nought with its depth) */
        if (target->stencil_address != address || target->is_new ||
            !d3d12_draws_has_stencil(target) || bytes < (uint64_t)target->width * target->height) {
            continue;
        }
        if (!found) {
            if (!d3d12_draws_begin(draws)) {
                return 0;
            }
            draws->draw_count++;
        }
        found = 1;
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        ID3D12GraphicsCommandList_ClearDepthStencilView(
            draws->list, d3d12_descriptor_pool_handle(&draws->depth_views, target->view),
            D3D12_CLEAR_FLAG_STENCIL, 0.0f, (UINT8)value, 0, NULL);
        target->last_mark = 0;
        target->used_frame = draws->frame;
        if (!target->has_twin) {
            /* Newer than what was copied of it (beside another in its memory, newer than that
             * one's depth it is not) */
            target->filled_draw = draws->draw_count;
        }
    }
    return found;
}

int d3d12_draws_fill_stencil(d3d12_draws_t* draws, uint64_t address, uint64_t bytes,
                             uint32_t word) {
    int found;
    draws->is_busy = 1;
    found = d3d12_draws_fill_stencil_it(draws, address, bytes, word);
    draws->is_busy = 0;
    return found;
}

int d3d12_draws_written(d3d12_draws_t* draws, uint64_t address, int is_clear) {
    int found = 0;
    uint32_t i;
    for (i = 0; address != 0 && i < draws->target_count; i++) {
        if (draws->targets[i].meta_address == address) {
            draws->targets[i].cleared = is_clear;
            found = 1;
        }
    }
    return found;
}

void d3d12_draws_describe(const d3d12_draws_t* draws, char* text, size_t size) {
    static const char* const names[D3D12_DRAW_RESULTS] = {"drawn",
                                                          "nothing to draw",
                                                          "pipeline being made",
                                                          "no pipeline",
                                                          "indices made by a shader",
                                                          "turned over",
                                                          "no target",
                                                          "too large",
                                                          "no list",
                                                          "arguments made by a shader",
                                                          "special",
                                                          "shader waited",
                                                          "shader refused",
                                                          "stages"};
    size_t at = 0;
    int any_dispatch = 0;
    unsigned i;
    if (size == 0) {
        return;
    }
    text[0] = 0;
    for (i = 0; i < D3D12_DRAW_RESULTS && at + 64u < size; i++) {
        if (draws->results[i] != 0) {
            at +=
                (size_t)sprintf(text + at, "%s%s %lu", at ? ", " : "Direct3D 12 draws: ", names[i],
                                (unsigned long)draws->results[i]);
        }
    }
    for (i = 0; i < D3D12_DRAW_RESULTS && at + 64u < size; i++) {
        if (draws->dispatch_results[i] != 0) {
            at +=
                (size_t)sprintf(text + at, "%s%s %lu",
                                any_dispatch ? ", " : "; dispatches: ", i == 0 ? "made" : names[i],
                                (unsigned long)draws->dispatch_results[i]);
            any_dispatch = 1;
        }
    }
}

d3d12_drawn_target_t* d3d12_draws_picture_at(d3d12_draws_t* draws, uint64_t address,
                                             const void* group) {
    const d3d12_textures_host_t* const host = draws->textures.host;
    d3d12_drawn_target_t* target;
    int again;
    d3d12_draws_look(draws);
    target = d3d12_draws_target_at(draws, address);
    if (!target && host && host->describe_shown) {
        d3d12_draw_target_t wanted;
        d3d12_texture_desc_t desc;
        uint32_t number;
        memset(&desc, 0, sizeof(desc));
        if (!host->describe_shown(group, address, &desc) || desc.bytes == 0) {
            return NULL;
        }
        memset(&wanted, 0, sizeof(wanted));
        wanted.address = address;
        wanted.width = desc.image.width;
        wanted.height = desc.image.height;
        d3d12_draws_target_room(draws);
        number = d3d12_draws_target(draws, &wanted, desc.image.format, 1, 0, 0.0f, 1);
        if (number == D3D12_DRAWS_TARGETS) {
            return NULL;
        }
        target = &draws->targets[number];
        d3d12_draws_target_lies(draws, target, &desc);
    }
    for (again = 0; target && again < D3D12_DRAWS_BATCHES; again++) {
        int needs_submit = 0;
        if (!d3d12_draws_begin(draws) || d3d12_draws_target_refresh(draws, target, &needs_submit)) {
            break;
        }
        d3d12_draws_submit(draws);
    }
    return target;
}

int d3d12_draws_show(d3d12_draws_t* draws, d3d12_drawn_target_t* from,
                     D3D12_CPU_DESCRIPTOR_HANDLE view, uint32_t width, uint32_t height,
                     uint32_t game_height, int is_blue_first) {
    static const uint8_t blue_first[4] = {LIVERPOOL_SWIZZLE_BLUE, LIVERPOOL_SWIZZLE_GREEN,
                                          LIVERPOOL_SWIZZLE_RED, LIVERPOOL_SWIZZLE_ALPHA};
    const d3d12_pipeline_t* const pipeline = &draws->show_pipeline;
    ID3D12GraphicsCommandList* list;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    D3D12_GPU_DESCRIPTOR_HANDLE sampler_gpu;
    D3D12_SAMPLER_DESC sampler;
    D3D12_VIEWPORT viewport;
    D3D12_RECT scissor;
    d3d12_image_view_desc_t view_desc;
    d3d12_image_t* image;
    int needs_submit = 0;
    if (!d3d12_descriptor_ring_take(&draws->descriptors, &draws->device, 1, &cpu, &gpu,
                                    &needs_submit)) {
        if (!needs_submit) {
            return 0;
        }
        d3d12_draws_submit(draws);
        if (!d3d12_descriptor_ring_take(&draws->descriptors, &draws->device, 1, &cpu, &gpu,
                                        &needs_submit)) {
            return 0;
        }
    }
    memset(&sampler, 0, sizeof(sampler));
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    if (!d3d12_sampler_tables_get(&draws->samplers, &draws->device, &sampler, 1, &sampler_gpu)) {
        const uint64_t mark = d3d12_draws_submit(draws);
        d3d12_device_wait(&draws->device, mark);
        d3d12_sampler_tables_reset(&draws->samplers);
        if (!d3d12_sampler_tables_get(&draws->samplers, &draws->device, &sampler, 1,
                                      &sampler_gpu)) {
            return 0;
        }
    }
    list = d3d12_draws_list(draws);
    image = list ? d3d12_draws_single(draws, from) : NULL;
    if (!image) {
        return 0;
    }
    memset(&view_desc, 0, sizeof(view_desc));
    view_desc.view_kind = D3D12_IMAGE_VIEW_2D;
    view_desc.mip_count = 1;
    view_desc.layer_count = 1;
    /* As it is stored: what is shown is not made linear on the way */
    view_desc.format = d3d12_draws_plain_format(from->image.desc.format);
    if (is_blue_first) {
        view_desc.component_mapping = liverpool_d3d12_component_mapping(blue_first, NULL);
    }
    d3d12_image_view_sampled(image, &draws->device, &view_desc, cpu);
    from->last_mark = 0;
    d3d12_image_transition(image, list, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    viewport.Width = (float)width;
    viewport.Height = (float)height;
    if (from->height > game_height && from->height < game_height + 64u) {
        /* The console rounds a target up to whole tiles: what is past the picture is cut off */
        viewport.Height = width == from->image.desc.width
                              ? (float)from->image.desc.height
                              : (float)height * (float)from->height / (float)game_height;
    }
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    scissor.left = 0;
    scissor.top = 0;
    scissor.right = (LONG)width;
    scissor.bottom = (LONG)height;
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, pipeline->root_signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline->state);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_table, gpu);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_table, sampler_gpu);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &view, FALSE, NULL);
    ID3D12GraphicsCommandList_RSSetViewports(list, 1, &viewport);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &scissor);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    /* Nothing of it is the draws' */
    d3d12_draws_unset(draws);
    return 1;
}
