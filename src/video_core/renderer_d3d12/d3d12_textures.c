/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_lookup.h"
#include "video_core/renderer_d3d12/d3d12_textures.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>

#include "video_core/amdgpu/detile.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

/* What is watched, at the least */
#define D3D12_TEXTURES_PAGE ((uint64_t)4096)
/* Writes told of and not looked at yet. More than that and every texture is looked at. */
#define D3D12_TEXTURES_WRITES 4096u
/* Not drawn with for this many frames, a texture is let go; with too many of them, the ones
 * not drawn with for longest, a few a frame, but none the GPU may still be busy with */
#define D3D12_TEXTURES_FRAMES 1800u
#define D3D12_TEXTURES_FRAMES_FULL 4u
#define D3D12_TEXTURES_DROPS 16u

#define D3D12_TEXTURES_NONE 0xFFFFFFFFu

/* D3D12_FEATURE_D3D12_OPTIONS8, whose data is one BOOL: whether a compressed image's first
 * level can end within a block. Not every header has it yet. */
#define D3D12_TEXTURES_OPTIONS8 ((D3D12_FEATURE)36)

typedef struct d3d12_texture_write {
    uint64_t address;
    uint64_t size;
    uint32_t is_gone;
} d3d12_texture_write_t;

/* --- Made and let go --- */

int d3d12_textures_create(d3d12_textures_t* textures, d3d12_device_t* device,
                          const d3d12_textures_host_t* host, uint64_t budget) {
    BOOL unaligned = FALSE;
    memset(textures, 0, sizeof(*textures));
    textures->host = host;
    textures->budget = budget;
    textures->textures = (d3d12_texture_t*)calloc(D3D12_TEXTURES_MAX, sizeof(*textures->textures));
    textures->begins = (uint64_t*)calloc(D3D12_TEXTURES_MAX, sizeof(uint64_t));
    textures->ends = (uint64_t*)calloc(D3D12_TEXTURES_MAX, sizeof(uint64_t));
    textures->words =
        (d3d12_texture_words_t*)calloc(D3D12_TEXTURES_WORDS, sizeof(*textures->words));
    textures->retired =
        (d3d12_texture_retired_t*)calloc(D3D12_TEXTURES_RETIRED, sizeof(*textures->retired));
    if (!mpsc_ring_init(&textures->writes, D3D12_TEXTURES_WRITES, sizeof(d3d12_texture_write_t)) ||
        !textures->textures || !textures->begins || !textures->ends || !textures->words ||
        !textures->retired) {
        d3d12_textures_destroy(textures);
        return 0;
    }
    textures->unaligned_blocks =
        SUCCEEDED(ID3D12Device_CheckFeatureSupport(device->device, D3D12_TEXTURES_OPTIONS8,
                                                   &unaligned, sizeof(unaligned))) &&
        unaligned;
    return 1;
}

void d3d12_textures_destroy(d3d12_textures_t* textures) {
    uint32_t i;
    for (i = 0; textures->retired && i < textures->retired_count; i++) {
        ID3D12Resource_Release(textures->retired[i].resource);
    }
    for (i = 0; textures->textures && i < textures->count; i++) {
        d3d12_image_destroy(&textures->textures[i].image);
    }
    mpsc_ring_free(&textures->writes);
    free(textures->retired);
    free(textures->words);
    free(textures->ends);
    free(textures->begins);
    free(textures->textures);
    memset(textures, 0, sizeof(*textures));
}

/* Its image is released once the GPU is done with it. Its pages stay watched: another texture
 * may be there too, and a write to one is then told of once, for nothing. */
static int d3d12_textures_drop(d3d12_textures_t* textures, uint32_t number) {
    d3d12_texture_t* const texture = &textures->textures[number];
    if (texture->image.resource) {
        if (textures->retired_count == D3D12_TEXTURES_RETIRED) {
            return 0;
        }
        textures->retired[textures->retired_count].resource = texture->image.resource;
        textures->retired[textures->retired_count].mark = 0;
        textures->retired_count++;
        textures->bytes -= texture->desc.bytes;
    }
    textures->written_version += texture->written_number != 0;
    memset(texture, 0, sizeof(*texture));
    textures->begins[number] = 0;
    textures->ends[number] = 0;
    return 1;
}

/* The texture not drawn with for longest, and at least @frames of them */
static uint32_t d3d12_textures_oldest(const d3d12_textures_t* textures, uint32_t frame,
                                      uint32_t frames) {
    uint32_t oldest = D3D12_TEXTURES_NONE;
    uint32_t i;
    for (i = 0; i < textures->count; i++) {
        const uint32_t age = frame - textures->textures[i].used_frame;
        if (textures->ends[i] != 0 && age >= frames) {
            frames = age + 1u;
            oldest = i;
        }
    }
    return oldest;
}

void d3d12_textures_commit(d3d12_textures_t* textures, uint64_t mark) {
    uint32_t i;
    for (i = textures->retired_count; i-- > 0 && textures->retired[i].mark == 0;) {
        textures->retired[i].mark = mark;
    }
    textures->batch++;
}

void d3d12_textures_frame(d3d12_textures_t* textures, d3d12_device_t* device, uint32_t frame) {
    uint32_t done = 0;
    uint32_t i;
    /* In the order they were retired, so in that of their marks */
    while (done < textures->retired_count && textures->retired[done].mark != 0 &&
           d3d12_device_reached(device, textures->retired[done].mark)) {
        ID3D12Resource_Release(textures->retired[done].resource);
        done++;
    }
    if (done != 0) {
        textures->retired_count -= done;
        memmove(textures->retired, textures->retired + done,
                textures->retired_count * sizeof(*textures->retired));
    }
    if ((frame & 63u) != 0 && textures->bytes <= textures->budget) {
        return;
    }
    for (i = 0; i < D3D12_TEXTURES_DROPS; i++) {
        const uint32_t oldest =
            d3d12_textures_oldest(textures, frame,
                                  textures->bytes > textures->budget ? D3D12_TEXTURES_FRAMES_FULL
                                                                     : D3D12_TEXTURES_FRAMES);
        if (oldest == D3D12_TEXTURES_NONE || !d3d12_textures_drop(textures, oldest)) {
            break;
        }
    }
}

/* --- What the game writes --- */

static void d3d12_textures_tell(d3d12_textures_t* textures, uint64_t address, uint64_t size,
                                uint32_t is_gone) {
    d3d12_texture_write_t write;
    write.address = address;
    write.size = size;
    write.is_gone = is_gone;
    if (size != 0 && !mpsc_ring_put(&textures->writes, &write)) {
        retro_atomic_store_release_int(&textures->writes_lost, 1);
    }
}

void d3d12_textures_written(d3d12_textures_t* textures, uint64_t address, uint64_t size) {
    d3d12_textures_tell(textures, address, size, 0);
}

void d3d12_textures_gone(d3d12_textures_t* textures, uint64_t address, uint64_t size) {
    d3d12_textures_tell(textures, address, size, 1);
}

/* The pages that are the texture's alone are watched no more once it is known to be written:
 * a game that writes all of it is stopped at the first page, not at each. Another texture of
 * the same bytes is then not watched either, so it is taken as written too. */
void d3d12_textures_unwatch(d3d12_textures_t* textures, uint64_t begin, uint64_t end) {
    uint32_t i;
    begin = (begin + D3D12_TEXTURES_PAGE - 1) & ~(D3D12_TEXTURES_PAGE - 1);
    end &= ~(D3D12_TEXTURES_PAGE - 1);
    if (begin >= end) {
        return;
    }
    textures->host->watch(begin, end - begin, 0);
    if (textures->tell) {
        textures->tell(textures->tell_ctx, begin, end - begin, 0);
    }
    for (i = 0; i < textures->count; i++) {
        if (textures->begins[i] < end && textures->ends[i] > begin) {
            textures->textures[i].is_dirty = 1;
        }
    }
}

void d3d12_textures_update(d3d12_textures_t* textures) {
    d3d12_texture_write_t write;
    uint32_t i;
    while (mpsc_ring_take(&textures->writes, &write)) {
        const uint64_t end = write.address + write.size;
        const uint64_t page = write.address & ~(D3D12_TEXTURES_PAGE - 1);
        const uint64_t page_end = (end + D3D12_TEXTURES_PAGE - 1) & ~(D3D12_TEXTURES_PAGE - 1);
        if (textures->tell) {
            textures->tell(textures->tell_ctx, write.address, write.size, (int)write.is_gone);
        }
        for (i = 0; i < textures->count; i++) {
            if (textures->begins[i] >= page_end || textures->ends[i] <= page) {
                continue;
            }
            if (textures->begins[i] >= end || textures->ends[i] <= write.address) {
                textures->textures[i].is_doubtful = 1;
            } else if (!textures->textures[i].is_dirty) {
                textures->textures[i].is_dirty = 1;
                if (!write.is_gone) {
                    d3d12_textures_unwatch(textures, textures->begins[i], textures->ends[i]);
                }
            }
        }
    }
    if (retro_atomic_load_acquire_int(&textures->writes_lost) != 0 &&
        retro_atomic_exchange_int(&textures->writes_lost, 0) != 0) {
        for (i = 0; i < textures->count; i++) {
            textures->textures[i].is_dirty = 1;
        }
        if (textures->tell) {
            textures->tell(textures->tell_ctx, 0, ~(uint64_t)0, 0);
        }
    }
}

/* --- A texture --- */

/* Its bytes in the pages it shares at its two ends: what of them can be read, from the start
 * of it at @memory, @there bytes */
static uint64_t d3d12_textures_edges(const d3d12_texture_desc_t* desc, const uint8_t* memory,
                                     uint64_t there) {
    const uint64_t in_first = desc->address & (D3D12_TEXTURES_PAGE - 1);
    const uint64_t bytes = there < desc->bytes ? there : desc->bytes;
    const uint64_t in_last = (desc->address + bytes) & (D3D12_TEXTURES_PAGE - 1);
    uint64_t head = in_first ? D3D12_TEXTURES_PAGE - in_first : 0;
    uint64_t tail = in_last;
    if (head > bytes) {
        head = bytes;
    }
    if (tail > bytes - head) {
        tail = bytes - head;
    }
    return xxh3_64_pair(memory, (size_t)head, memory + (bytes - tail), (size_t)tail, 0);
}

static int d3d12_textures_is_same(d3d12_textures_t* textures, d3d12_texture_t* texture) {
    const d3d12_texture_desc_t* const desc = &texture->desc;
    const uint64_t last = desc->address + desc->bytes - 1u;
    uint64_t there = 0;
    const uint8_t* memory;
    /* Watched again first: a write from here on is told of */
    texture->is_doubtful = 0;
    textures->host->watch(desc->address, 1, 1);
    textures->host->watch(last, 1, 1);
    memory = (const uint8_t*)textures->host->lend(desc->address, desc->bytes, &there);
    return memory && d3d12_textures_edges(desc, memory, there) == texture->edge_hash;
}

/* A level of a layer, from @memory of which @there is there, to where the upload has it */
static int d3d12_textures_read(const d3d12_texture_desc_t* desc, const uint8_t* memory,
                               uint64_t there, uint32_t mip, uint32_t layer,
                               const d3d12_image_upload_t* upload) {
    const d3d12_texture_level_t* const level = &desc->levels[mip];
    const uint32_t texel_bytes = desc->texel_bits / 8u;
    const size_t slice_pitch = (size_t)upload->row_pitch * upload->row_count;
    uint32_t z;
    if (desc->is_tiled) {
        detile_t tiling;
        detile_level_t from;
        if (!detile_init(&tiling, desc->texel_bits, desc->is_macro_tiled, desc->tiling,
                         desc->bank_swizzle)) {
            return 0;
        }
        tiling.is_turned = desc->is_turned;
        from.pitch = level->pitch;
        from.height = level->height;
        /* (from where the first of all layers would be: it wraps, and back again) */
        from.offset = level->offset - (uint64_t)desc->first_layer * level->layer_bytes;
        from.is_micro = (int)(desc->micro_tiled_levels >> mip & 1u);
        for (z = 0; z < upload->slice_count; z++) {
            detile_slice(&tiling, &from,
                         desc->image.dimensions == 3 ? z : desc->first_layer + layer, memory, there,
                         upload->row_bytes / texel_bytes, upload->row_count,
                         upload->texels + z * slice_pitch, upload->row_pitch);
        }
        return 1;
    }
    for (z = 0; z < upload->slice_count; z++) {
        const uint64_t row_bytes = (uint64_t)level->pitch * texel_bytes;
        uint64_t at = level->offset + (uint64_t)(desc->image.dimensions == 3 ? z : layer) *
                                          row_bytes * level->height;
        uint32_t y;
        for (y = 0; y < upload->row_count; y++, at += row_bytes) {
            uint8_t* const to = upload->texels + z * slice_pitch + (size_t)y * upload->row_pitch;
            uint64_t whole = at < there ? there - at : 0;
            if (whole > row_bytes) {
                whole = row_bytes;
            }
            if (whole > upload->row_bytes) {
                whole = upload->row_bytes;
            }
            if (desc->is_turned) {
                detile_turn(to, memory + at, (uint32_t)whole / 2u);
            } else {
                memcpy(to, memory + at, (size_t)whole);
            }
            memset(to + whole, 0, upload->row_bytes - (size_t)whole);
        }
    }
    return 1;
}

int d3d12_textures_image(d3d12_textures_t* textures, d3d12_device_t* device,
                         d3d12_texture_t* texture) {
    if (!texture->image.resource) {
        d3d12_image_desc_t made = texture->desc.image;
        if (texture->is_written) {
            made.usage |= D3D12_IMAGE_WRITTEN | D3D12_IMAGE_MUTABLE;
        }
        if (!d3d12_image_create(&texture->image, device, &made)) {
            texture->is_refused = 1;
            return 0;
        }
        textures->bytes += texture->desc.bytes;
    }
    return 1;
}

void d3d12_textures_filled(d3d12_textures_t* textures, d3d12_texture_t* texture) {
    const d3d12_texture_desc_t* const desc = &texture->desc;
    texture->is_doubtful = 0;
    texture->fills++;
    memset(texture->level_numbers, 0, sizeof(texture->level_numbers));
    texture->next_part =
        desc->image.mip_count * (desc->image.dimensions == 3 ? 1u : desc->image.depth_or_layers);
    if (texture->is_dirty) {
        uint64_t there = 0;
        const uint8_t* memory;
        texture->is_dirty = 0;
        textures->host->watch(desc->address, desc->bytes, 1);
        memory = (const uint8_t*)textures->host->lend(desc->address, desc->bytes, &there);
        texture->edge_hash = memory ? d3d12_textures_edges(desc, memory, there) : 0;
    }
}

static int d3d12_textures_fill(d3d12_textures_t* textures, d3d12_device_t* device,
                               ID3D12GraphicsCommandList* list, d3d12_stream_buffer_t* stream,
                               d3d12_texture_t* texture, int* needs_submit) {
    const d3d12_texture_desc_t* const desc = &texture->desc;
    const uint32_t layers = desc->image.dimensions == 3 ? 1u : desc->image.depth_or_layers;
    const uint32_t parts = desc->image.mip_count * layers;
    uint64_t there = 0;
    const uint8_t* memory;
    ID3D12GraphicsCommandList* before = NULL;
    if (!texture->is_dirty && texture->next_part == parts) {
        return 1;
    }
    memory = (const uint8_t*)textures->host->lend(desc->address, desc->bytes, &there);
    if (!memory) {
        return 0; /* not there yet: looked for again the next time */
    }
    if (!d3d12_textures_image(textures, device, texture)) {
        return 0;
    }
    if (texture->is_dirty) {
        /* Watched, and only then read: what is written from here on is told of */
        texture->is_dirty = 0;
        texture->is_doubtful = 0;
        texture->next_part = 0;
        texture->fills++;
        memset(texture->level_numbers, 0, sizeof(texture->level_numbers));
        textures->host->watch(desc->address, desc->bytes, 1);
        texture->edge_hash = d3d12_textures_edges(desc, memory, there);
        textures->uploads++;
    }
    if (textures->before && texture->used_batch != textures->batch) {
        before = textures->before(textures->before_ctx);
        list = before ? before : list;
    }
    while (texture->next_part < parts) {
        const uint32_t mip = texture->next_part % desc->image.mip_count;
        const uint32_t layer = texture->next_part / desc->image.mip_count;
        d3d12_image_upload_t upload;
        if (before && textures->untile && desc->is_tiled && there >= desc->bytes) {
            const int untiled = textures->untile(textures->before_ctx, texture, list, memory, mip,
                                                 layer, needs_submit);
            if (untiled < 0) {
                return 0;
            }
            if (untiled) {
                texture->next_part++;
                textures->untiled++;
                continue;
            }
        }
        if (!d3d12_image_upload_begin(&texture->image, device, stream, mip, layer, &upload,
                                      needs_submit)) {
            texture->is_refused = (uint8_t)(*needs_submit == 0);
            return 0;
        }
        if (!d3d12_textures_read(desc, memory, there, mip, layer, &upload)) {
            texture->is_refused = 1;
            return 0;
        }
        d3d12_image_upload_end(&texture->image, list, stream, &upload);
        texture->next_part++;
    }
    if (before) {
        /* As most draws want it, and there rather than between them */
        d3d12_image_transition(
            &texture->image, list,
            (D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
    }
    return 1;
}

void d3d12_textures_look(d3d12_textures_t* textures, d3d12_texture_t* texture) {
    if (texture->is_doubtful && !texture->is_dirty && !d3d12_textures_is_same(textures, texture)) {
        texture->is_dirty = 1;
    }
}

int d3d12_textures_refill(d3d12_textures_t* textures, d3d12_device_t* device,
                          ID3D12GraphicsCommandList* list, d3d12_stream_buffer_t* stream,
                          d3d12_texture_t* texture, int* needs_submit) {
    *needs_submit = 0;
    return d3d12_textures_fill(textures, device, list, stream, texture, needs_submit);
}

/* Whether shaders wrote what @desc describes into @texture: the same picture under another
 * number format, or fewer of its levels */
static int d3d12_textures_is_picture(const d3d12_texture_t* texture,
                                     const d3d12_texture_desc_t* desc) {
    const d3d12_image_desc_t* const have = &texture->desc.image;
    const d3d12_image_desc_t* const want = &desc->image;
    return texture->is_written && have->width == want->width && have->height == want->height &&
           have->dimensions == want->dimensions && have->mip_count >= want->mip_count &&
           have->depth_or_layers >= want->depth_or_layers &&
           liverpool_d3d12_typeless_format((DXGI_FORMAT)have->format) ==
               liverpool_d3d12_typeless_format((DXGI_FORMAT)want->format) &&
           texture->desc.is_tiled == desc->is_tiled;
}

/* The texture is made one that shaders can write, with what it holds */
static int d3d12_textures_make_written(d3d12_textures_t* textures, d3d12_device_t* device,
                                       ID3D12GraphicsCommandList* list, uint32_t number) {
    d3d12_texture_t* const texture = &textures->textures[number];
    d3d12_image_desc_t desc = texture->image.desc;
    d3d12_image_t made;
    uint32_t i;
    if (!(desc.usage & D3D12_IMAGE_WRITTEN)) {
        desc.usage |= D3D12_IMAGE_WRITTEN | D3D12_IMAGE_MUTABLE;
        if (textures->retired_count == D3D12_TEXTURES_RETIRED ||
            !d3d12_image_create(&made, device, &desc)) {
            return 0;
        }
        d3d12_image_transition(&texture->image, list, D3D12_RESOURCE_STATE_COPY_SOURCE);
        d3d12_image_transition(&made, list, D3D12_RESOURCE_STATE_COPY_DEST);
        ID3D12GraphicsCommandList_CopyResource(list, made.resource, texture->image.resource);
        textures->retired[textures->retired_count].resource = texture->image.resource;
        textures->retired[textures->retired_count].mark = 0;
        textures->retired_count++;
        texture->image = made;
    }
    if (!texture->is_written || texture->written_number == 0) {
        texture->is_written = 1;
        textures->written_count++;
        /* Others made of the same memory hold what is there no more */
        for (i = 0; i < textures->count; i++) {
            if (i != number && textures->begins[i] == texture->desc.address &&
                textures->ends[i] != 0) {
                d3d12_textures_drop(textures, i);
            }
        }
    }
    return 1;
}

uint32_t d3d12_textures_last_written(d3d12_textures_t* textures, uint64_t address) {
    d3d12_textures_asked_t* const asked =
        &textures->asked[(address >> 8 ^ address >> 16) & (D3D12_TEXTURES_ASKED - 1u)];
    uint32_t last = 0;
    uint32_t i;
    if (textures->written_count == 0) {
        return 0;
    }
    if (asked->address == address && asked->version == textures->written_version) {
        return asked->last;
    }
    for (i = 0; (i = d3d12_lookup_next(textures->begins, textures->ends, textures->count, address,
                                       address, i)) < textures->count;
         i++) {
        if (textures->begins[i] == address && textures->textures[i].written_number > last) {
            last = textures->textures[i].written_number;
        }
    }
    asked->address = address;
    asked->version = textures->written_version;
    asked->last = last;
    return last;
}

/* The place of the texture @desc describes, taken for it if it has none */
static uint32_t d3d12_textures_place(d3d12_textures_t* textures, const d3d12_texture_desc_t* desc,
                                     uint32_t frame) {
    uint32_t free_place = D3D12_TEXTURES_NONE;
    d3d12_texture_t* texture;
    uint32_t i;
    for (i = 0; i < textures->count; i++) {
        if (textures->begins[i] == desc->address && textures->ends[i] != 0 &&
            (memcmp(&textures->textures[i].desc, desc, sizeof(*desc)) == 0 ||
             d3d12_textures_is_picture(&textures->textures[i], desc))) {
            return i;
        }
        if (textures->ends[i] == 0) {
            free_place = i;
        }
    }
    if (free_place == D3D12_TEXTURES_NONE) {
        if (textures->count < D3D12_TEXTURES_MAX) {
            free_place = textures->count++;
        } else {
            free_place = d3d12_textures_oldest(textures, frame, D3D12_TEXTURES_FRAMES_FULL);
            if (free_place == D3D12_TEXTURES_NONE || !d3d12_textures_drop(textures, free_place)) {
                return D3D12_TEXTURES_NONE;
            }
        }
    }
    texture = &textures->textures[free_place];
    memset(texture, 0, sizeof(*texture));
    texture->desc = *desc;
    texture->serial = ++textures->next_serial;
    texture->used_batch = textures->batch - 1u;
    texture->is_dirty = 1;
    textures->begins[free_place] = desc->address;
    textures->ends[free_place] = desc->address + desc->bytes;
    return free_place;
}

d3d12_texture_t* d3d12_textures_find(d3d12_textures_t* textures, const uint64_t words[4],
                                     uint32_t frame) {
    d3d12_texture_words_t* const known =
        &textures->words[xxh3_64(words, 32, 0) & (D3D12_TEXTURES_WORDS - 1u)];
    d3d12_texture_t* texture = NULL;
    if (known->number != 0 && memcmp(known->words, words, 32) == 0) {
        if (known->number == D3D12_TEXTURES_NONE) {
            return NULL;
        }
        texture = &textures->textures[known->number - 1u];
        if (texture->serial != known->serial) {
            texture = NULL;
        }
    }
    if (!texture) {
        d3d12_texture_desc_t desc;
        uint32_t place = D3D12_TEXTURES_NONE;
        memset(&desc, 0, sizeof(desc));
        memcpy(known->words, words, 32);
        known->number = D3D12_TEXTURES_NONE;
        known->serial = 0;
        if (!textures->host->describe(words, &desc) || desc.bytes == 0) {
            return NULL;
        }
        if (desc.is_block && !textures->unaligned_blocks) {
            /* The first level in whole blocks, as Direct3D 12 had it until lately */
            desc.image.width = (desc.image.width + 3u) & ~3u;
            desc.image.height = (desc.image.height + 3u) & ~3u;
        }
        place = d3d12_textures_place(textures, &desc, frame);
        if (place == D3D12_TEXTURES_NONE) {
            known->number = 0;
            return NULL;
        }
        texture = &textures->textures[place];
        known->number = place + 1u;
        known->serial = texture->serial;
    }
    texture->used_frame = frame;
    return texture;
}

d3d12_texture_t* d3d12_textures_of(d3d12_image_t* image) {
    return (d3d12_texture_t*)(void*)((char*)image - offsetof(d3d12_texture_t, image));
}

d3d12_image_t* d3d12_textures_get(d3d12_textures_t* textures, d3d12_device_t* device,
                                  ID3D12GraphicsCommandList* list, d3d12_stream_buffer_t* stream,
                                  const uint64_t words[4], uint32_t frame, uint32_t written_number,
                                  int* needs_submit) {
    return d3d12_textures_get_found(textures, device, list, stream,
                                    d3d12_textures_find(textures, words, frame), written_number,
                                    needs_submit);
}

d3d12_image_t* d3d12_textures_get_found(d3d12_textures_t* textures, d3d12_device_t* device,
                                        ID3D12GraphicsCommandList* list,
                                        d3d12_stream_buffer_t* stream, d3d12_texture_t* texture,
                                        uint32_t written_number, int* needs_submit) {
    *needs_submit = 0;
    if (!texture || texture->is_refused) {
        return NULL;
    }
    d3d12_textures_look(textures, texture);
    if (written_number != 0 && !texture->image.resource) {
        texture->is_written = 1; /* made so at once */
    }
    if (textures->fill) {
        const int filled = textures->fill(textures->fill_ctx, texture, needs_submit);
        if (filled < 0) {
            return NULL;
        }
    }
    if (!d3d12_textures_fill(textures, device, list, stream, texture, needs_submit)) {
        return NULL;
    }
    if (written_number != 0) {
        if (!d3d12_textures_make_written(textures, device, list,
                                         (uint32_t)(texture - textures->textures))) {
            return NULL;
        }
        textures->written_version += texture->written_number != written_number;
        texture->written_number = written_number;
        textures->written_last = written_number;
    }
    texture->used_batch = textures->batch;
    return &texture->image;
}
