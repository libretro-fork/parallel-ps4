/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_layers.h"

#include <stdlib.h>
#include <string.h>

int d3d12_layers_create(d3d12_layers_table_t* table) {
    table->layers = (d3d12_layers_t*)calloc(D3D12_LAYERS_TEXTURES, sizeof(*table->layers));
    return table->layers != NULL;
}

void d3d12_layers_destroy(d3d12_layers_table_t* table) {
    free(table->layers);
    table->layers = NULL;
}

uint32_t d3d12_layers_slice_bytes(const d3d12_texture_desc_t* desc) {
    const uint32_t depth = desc->image.depth_or_layers;
    const uint32_t texels = desc->levels[0].pitch * desc->levels[0].height;
    /* As many bytes as its rows of texels are: no slices woven into each other */
    return desc->image.dimensions == 3 && depth != 0 && desc->bytes % depth == 0 &&
                   desc->bytes / depth == (uint64_t)texels * desc->texel_bits / 8u
               ? desc->bytes / depth
               : 0;
}

uint32_t d3d12_layers_parts(const d3d12_texture_desc_t* desc) {
    const uint32_t parts = (uint32_t)desc->image.mip_count * desc->image.depth_or_layers;
    if (desc->image.sample_count > 1 || desc->is_block || parts < 2u ||
        parts > D3D12_LAYERS_PARTS) {
        return 0;
    }
    if (desc->image.dimensions == 3) {
        /* A volume of one level: its slices, where they lie one after the other. A game draws
         * into them as into layers and reads the volume (Unreal Engine's color grading table). */
        return desc->image.mip_count == 1 && d3d12_layers_slice_bytes(desc) != 0 ? parts : 0;
    }
    return desc->image.dimensions == 2 ? parts : 0;
}

uint32_t d3d12_layers_part(const d3d12_texture_desc_t* desc, uint64_t address, uint32_t width,
                           uint32_t height) {
    const uint32_t levels = desc->image.mip_count;
    const uint32_t layers = desc->image.depth_or_layers;
    const uint32_t numbered = (uint32_t)(address - desc->address) & 0xffu;
    uint64_t at;
    uint32_t mip;
    if (address < desc->address || address - desc->address >= desc->bytes) {
        return D3D12_LAYERS_PARTS;
    }
    at = address - desc->address - numbered;
    for (mip = 0; mip < levels; mip++) {
        const d3d12_texture_level_t* const level = &desc->levels[mip];
        const uint32_t across = desc->image.width >> mip;
        const uint32_t down = desc->image.height >> mip;
        const uint32_t apart =
            desc->image.dimensions == 3 ? d3d12_layers_slice_bytes(desc) : level->layer_bytes;
        uint32_t layer;
        if (apart == 0 || at < level->offset || at - level->offset >= (uint64_t)apart * layers ||
            (at - level->offset) % apart != 0) {
            continue;
        }
        layer = (uint32_t)((at - level->offset) / apart) + numbered;
        /* As wide as it is, or with the padding its rows have in memory */
        if (layer < layers && (width == (across ? across : 1u) || width == level->pitch) &&
            (height == (down ? down : 1u) || height == level->height)) {
            return mip + layer * levels;
        }
    }
    return D3D12_LAYERS_PARTS;
}

d3d12_layers_t* d3d12_layers_of(d3d12_layers_table_t* table, d3d12_texture_t* texture,
                                uint32_t targets_version, uint32_t frame) {
    d3d12_layers_t* found = &table->layers[texture->layers_place];
    uint32_t i;
    for (i = 0; found->texture_serial != texture->serial && i < D3D12_LAYERS_TEXTURES; i++) {
        d3d12_layers_t* const layers = &table->layers[i];
        /* A free one, or the one not asked for for longest */
        if (layers->texture_serial == texture->serial ||
            (found->texture_serial != 0 &&
             (layers->texture_serial == 0 ||
              frame - layers->used_frame > frame - found->used_frame))) {
            found = layers;
        }
    }
    texture->layers_place = (uint16_t)(found - table->layers);
    if (found->texture_serial != texture->serial) {
        memset(found, 0, sizeof(*found));
        found->texture_serial = texture->serial;
        found->texture_fills = texture->fills;
        found->targets_version = targets_version - 1u;
    }
    if (found->texture_fills != texture->fills) {
        memset(found->copied, 0, sizeof(found->copied));
        found->texture_fills = texture->fills;
    }
    if (found->targets_version != targets_version || found->has_twins) {
        found->targets_version = targets_version;
        found->drawn_parts = ~0u;
        found->has_twins = 0;
        found->is_stencil = 0;
        memset(found->targets, 0xff, sizeof(found->targets));
    }
    found->used_frame = frame;
    return found;
}
