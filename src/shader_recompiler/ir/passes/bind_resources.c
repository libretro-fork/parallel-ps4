/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* gcn_bind_resources: a shader's buffers, images and samplers, each once however many of its
 * instructions use it, and those instructions made for what their descriptors say. */

#include <stdio.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/gcn_sharp.h"
#include "shader_recompiler/ir/ir_names.h"

/* The types a buffer is used as by an instruction */
static uint32_t types_of(uint32_t op, const gcn_binding_info_t* info) {
    switch (op) {
    case DXIL_IR_OP_LoadBufferU8:
    case DXIL_IR_OP_StoreBufferU8:
        return IR_VALUE_U8;
    case DXIL_IR_OP_LoadBufferU16:
    case DXIL_IR_OP_StoreBufferU16:
        return IR_VALUE_U16;
    case DXIL_IR_OP_LoadBufferFormatF32:
    case DXIL_IR_OP_StoreBufferFormatF32:
        /* Which of them is the format's to say */
        return IR_VALUE_U32 | IR_VALUE_F32 | IR_VALUE_U16 | IR_VALUE_U8;
    case DXIL_IR_OP_BufferAtomicFMax32:
    case DXIL_IR_OP_BufferAtomicFMin32:
        return info->has_buffer_float_extremes ? IR_VALUE_F32 : IR_VALUE_U32;
    case DXIL_IR_OP_LoadBufferU64:
    case DXIL_IR_OP_StoreBufferU64:
    case DXIL_IR_OP_BufferAtomicIAdd64:
    case DXIL_IR_OP_BufferAtomicSMax64:
    case DXIL_IR_OP_BufferAtomicSMin64:
    case DXIL_IR_OP_BufferAtomicUMax64:
    case DXIL_IR_OP_BufferAtomicUMin64:
        return IR_VALUE_U64;
    default:
        return IR_VALUE_U32;
    }
}

static void find_sharp(const ir_sharp_t* sharp, ir_sharp_fetch_t* fetch) {
    ir_sharp_find(sharp, fetch);
    if (fetch->summary == IR_FETCH_INVALID) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "find_sharp",
              "A descriptor of the shader's cannot be read ahead");
    }
}

static void find_sharp4(const ir_sharp_t* sharp, gcn_sharp4_t* found) {
    ir_sharp_fetch_t fetch;

    find_sharp(sharp, &fetch);
    found->summary = fetch.summary;
    memcpy(found->immediates, fetch.immediates, sizeof(found->immediates));
    memcpy(found->offsets, fetch.offsets, sizeof(found->offsets));
    found->load_mask = fetch.load_mask;
}

static void find_sharp8(const ir_sharp_t* sharp, gcn_sharp8_t* found) {
    ir_sharp_fetch_t fetch;

    find_sharp(sharp, &fetch);
    found->summary = fetch.summary;
    memcpy(found->immediates, fetch.immediates, sizeof(found->immediates));
    memcpy(found->offsets, fetch.offsets, sizeof(found->offsets));
    found->load_mask = fetch.load_mask;
}

/* --- Lists. The resources are zeroed before they are filled in, so that their padding is the
 * same too: their sharps can be compared as they lie. --- */

static void check_room(uint32_t count, uint32_t most, const char* what) {
    if (count == most) {
        c_unreachable(__FILE__, __LINE__, "gcn_bind_resources", what);
    }
}

static uint32_t add_buffer(gcn_resources_t* resources, const gcn_buffer_resource_t* buffer) {
    gcn_buffer_resource_t* same;
    uint32_t i;

    for (i = 0; i < resources->buffer_count; i++) {
        same = &resources->buffers[i];
        if (!memcmp(&same->sharp, &buffer->sharp, sizeof(buffer->sharp)) &&
            same->fixup == buffer->fixup && same->fixup_number == buffer->fixup_number &&
            same->buffer_kind == buffer->buffer_kind) {
            same->used_types |= buffer->used_types;
            same->is_written |= buffer->is_written;
            same->is_formatted |= buffer->is_formatted;
            same->depends_on |= buffer->depends_on;
            return i;
        }
    }
    check_room(resources->buffer_count, GCN_BUFFERS_MAX, "A shader has too many buffers");
    resources->buffers[resources->buffer_count] = *buffer;
    return resources->buffer_count++;
}

static uint32_t add_image(gcn_resources_t* resources, const gcn_image_resource_t* image) {
    gcn_image_resource_t* same;
    uint32_t i;

    for (i = 0; i < resources->image_count; i++) {
        same = &resources->images[i];
        if (!memcmp(&same->sharp, &image->sharp, sizeof(image->sharp)) &&
            same->is_array == image->is_array && same->level_binding == image->level_binding &&
            same->constant_level == image->constant_level && same->fixup == image->fixup) {
            same->is_atomic |= image->is_atomic;
            same->is_atomic_on_bits |= image->is_atomic_on_bits;
            same->is_written |= image->is_written;
            return i;
        }
    }
    check_room(resources->image_count, GCN_IMAGES_MAX, "A shader has too many images");
    resources->images[resources->image_count] = *image;
    return resources->image_count++;
}

/* Reads that name their level and reads that do not are kept apart, each with a binding of the
 * sampler, while there is room: only the second kind's may be given a bias */
static uint32_t add_sampler(gcn_resources_t* resources, const gcn_sampler_resource_t* sampler) {
    const uint32_t count = resources->sampler_count;
    uint32_t found = count;
    gcn_sampler_resource_t* same;
    uint32_t i;

    for (i = 0; i < count; i++) {
        same = &resources->samplers[i];
        if (memcmp(&same->sharp, &sampler->sharp, sizeof(sampler->sharp)) ||
            same->fixup != sampler->fixup || same->image_word_3 != sampler->image_word_3 ||
            same->is_depth != sampler->is_depth) {
            continue;
        }
        if (same->level_kind == sampler->level_kind || same->level_kind == GCN_LEVEL_ANY ||
            sampler->level_kind == GCN_LEVEL_ANY) {
            if (same->level_kind == GCN_LEVEL_ANY) {
                same->level_kind = sampler->level_kind;
            }
            return i;
        }
        if (found == count) {
            found = i; /* the first of the other kind */
        }
    }
    if (count == GCN_SAMPLERS_MAX && found < count) {
        /* No room for another: one for both, without a bias */
        resources->samplers[found].level_kind = GCN_LEVEL_NAMED;
        return found;
    }
    check_room(count, GCN_SAMPLERS_MAX, "A shader has too many samplers");
    resources->samplers[count] = *sampler;
    return resources->sampler_count++;
}

/* A table of samples: the shader is made again for an image in its place, or one of another size
 * if that is asked for. One too many goes without. */
static void add_fmask(gcn_resources_t* resources, const ir_sharp_t* sharp, int is_measured) {
    const uint32_t at = sharp->sources[0] ? ir_flat_offset(sharp->sources[0]) : IR_FETCH_UNKNOWN;
    uint32_t i;

    for (i = 0; i < resources->fmask_count; i++) {
        if (resources->fmasks[i].sharp_at == at) {
            resources->fmasks[i].is_measured |= (uint8_t)is_measured;
            return;
        }
    }
    if (i < GCN_FMASKS_MAX) {
        resources->fmasks[i].sharp_at = (uint16_t)at;
        resources->fmasks[i].is_measured = (uint8_t)is_measured;
        resources->fmask_count++;
    }
}

/* --- Instructions --- */

static void set_format(ir_format_t* format, uint32_t data_format, uint32_t number_format,
                       uint32_t selectors) {
    uint32_t i;

    format->data_format = gcn_map_data_format(data_format);
    format->number_format = gcn_map_number_format(number_format, data_format);
    format->conversion = gcn_map_conversion(number_format, data_format);
    selectors = gcn_map_selectors(data_format, selectors);
    for (i = 0; i < 4; i++) {
        format->selectors[i] = (uint8_t)(selectors >> i * 3 & 7u);
    }
}

static void bind_buffer(gcn_resources_t* resources, const ir_resource_t* use,
                        const gcn_binding_info_t* info) {
    ir_inst_t* const inst = use->user;
    const ir_sharp_t* const sharp = &use->sharps[0];
    gcn_buffer_resource_t buffer;
    ir_buffer_view_t view;
    uint32_t own_format = 0;
    uint32_t binding;

    memset(&buffer, 0, sizeof(buffer));
    find_sharp4(sharp, &buffer.sharp);
    buffer.used_types = types_of(inst->op, info);
    buffer.buffer_kind = GCN_BUFFER_GUEST;
    buffer.is_written = (use->access & IR_ACCESS_WRITES) != 0;
    buffer.is_formatted =
        inst->op == DXIL_IR_OP_LoadBufferFormatF32 || inst->op == DXIL_IR_OP_StoreBufferFormatF32;
    buffer.fixup = (uint8_t)sharp->fixup;
    buffer.fixup_number = sharp->fixup_number;
    /* The address of a constant buffer's word is there already: nothing is left to its V# */
    if (inst->op != DXIL_IR_OP_ReadConstBuffer) {
        own_format = (uint32_t)(inst->flags >> IR_BUFFER_INST_DATA_FORMAT) & 15u;
        buffer.depends_on =
            (uint8_t)(GCN_DEPENDS_ON_LAYOUT |
                      (inst->flags & IR_BUFFER_INDEX ? GCN_DEPENDS_ON_STRIDE : 0) |
                      (buffer.is_formatted && !own_format ? GCN_DEPENDS_ON_FORMAT : 0));
    }
    binding = add_buffer(resources, &buffer);

    memset(&view, 0, sizeof(view));
    if (buffer.depends_on) {
        uint32_t words[4];

        gcn_buffer_sharp(&buffer, info->flat, info->program_base, words);
        if (own_format) {
            set_format(&view.format, own_format,
                       (uint32_t)(inst->flags >> IR_BUFFER_INST_NUMBER_FORMAT) & 7u,
                       GCN_SELECTORS_IDENTITY);
        } else if (buffer.is_formatted) {
            set_format(&view.format, GCN_BUFFER_DATA_FORMAT(words), GCN_BUFFER_NUMBER_FORMAT(words),
                       GCN_BUFFER_SELECTORS(words));
        }
        view.stride = GCN_BUFFER_STRIDE(words);
        view.is_swizzled = (int)GCN_BUFFER_IS_SWIZZLED(words);
        if (view.is_swizzled) {
            view.index_stride = 8u << GCN_BUFFER_INDEX_STRIDE(words);
            view.element_size = 2u << GCN_BUFFER_ELEMENT_SIZE(words);
        }
        view.adds_thread_id = (int)GCN_BUFFER_ADDS_THREAD(words);
        C_ASSERT_MSG(!view.adds_thread_id || info->is_compute, "bind_buffer",
                     "Thread ID buffer addressing is not supported outside of compute.");
    }
    if (!ir_patch_buffer(inst, binding, &view)) {
        char text[96];

        sprintf(text, "Unsupported buffer format: data %u, numbers %u",
                (unsigned)view.format.data_format, (unsigned)view.format.number_format);
        c_unreachable(__FILE__, __LINE__, "bind_buffer", text);
    }
}

/* Gives an image and its sampler their bindings. What becomes of the instruction depends on all
 * the uses the image has (patch_image). */
static void bind_image(gcn_resources_t* resources, ir_resource_t* use,
                       const gcn_binding_info_t* info) {
    ir_inst_t* const inst = use->user;
    const ir_sharp_t* const sharp = &use->sharps[0];
    const uint32_t flags = (uint32_t)inst->flags;
    const int is_float_extreme =
        inst->op == DXIL_IR_OP_ImageAtomicFMin32 || inst->op == DXIL_IR_OP_ImageAtomicFMax32;
    gcn_image_resource_t image;
    uint32_t words[8];
    uint32_t binding;

    memset(&image, 0, sizeof(image));
    find_sharp8(sharp, &image.sharp);
    image.is_depth = (flags & IR_TEXTURE_IS_DEPTH) != 0;
    image.is_atomic = (use->access & IR_ACCESS_ATOMIC) != 0;
    image.is_atomic_on_bits =
        image.is_atomic && !(is_float_extreme && info->has_image_float_extremes);
    image.is_array = (flags & IR_TEXTURE_IS_ARRAY) != 0;
    image.is_written = (use->access & IR_ACCESS_WRITES) != 0;
    image.is_r128 = (flags & IR_TEXTURE_IS_R128) != 0;
    image.fixup = (uint8_t)sharp->fixup;
    gcn_image_sharp(&image, info->flat, words);

    if (gcn_is_fmask(GCN_IMAGE_DATA_FORMAT(words))) {
        const int is_query = inst->op == DXIL_IR_OP_ImageQueryDimensions;

        C_ASSERT_MSG(ir_patch_fmask(inst, GCN_IMAGE_WIDTH(words), GCN_IMAGE_HEIGHT(words)),
                     "bind_image", "FMask storage instructions are not supported");
        add_fmask(resources, sharp, is_query);
        use->access = 0; /* nothing is left of it */
        return;
    }

    /* A host without levels in its storage reads and writes gets the one level bound that a
     * constant names, or all of them as an array. A read of what is not written is a fetch,
     * which has a level everywhere. */
    if (flags & IR_TEXTURE_HAS_LOD && image.is_written && !info->has_storage_levels) {
        uint32_t level = 0;

        if (ir_image_constant_level(inst, gcn_image_view(words, image.is_array), &level)) {
            image.level_binding = GCN_LEVEL_CONSTANT;
            image.constant_level = (uint8_t)level;
        } else {
            image.level_binding = GCN_LEVELS_ARRAY;
        }
    }
    binding = add_image(resources, &image);
    if (use->sharp_count == 2) {
        const ir_sharp_t* const source = &use->sharps[1];
        gcn_sampler_resource_t sampler;

        memset(&sampler, 0, sizeof(sampler));
        find_sharp4(source, &sampler.sharp);
        sampler.image_word_3 =
            (uint16_t)(source->lod_source ? ir_flat_offset(source->lod_source) : IR_FETCH_UNKNOWN);
        /* Where the image's levels cannot be read, the sampler keeps its anisotropy */
        sampler.fixup =
            source->fixup == IR_FIXUP_NO_ANISO_ONE_LEVEL && sampler.image_word_3 == IR_FETCH_UNKNOWN
                ? IR_FIXUP_NONE
                : (uint8_t)source->fixup;
        sampler.is_depth = image.is_depth; /* it compares */
        sampler.level_kind = flags & IR_TEXTURE_HAS_LOD ? GCN_LEVEL_NAMED
                             : flags & (IR_TEXTURE_FORCE_LEVEL_0 | IR_TEXTURE_IS_GATHER |
                                        IR_TEXTURE_IS_DEPTH | IR_TEXTURE_IS_LEVEL_QUERY) ||
                                     !info->is_pixel
                                 ? GCN_LEVEL_ANY
                                 : GCN_LEVEL_AUTOMATIC;
        binding |= add_sampler(resources, &sampler) << 16;
    }
    ir_inst_set_arg(inst, 0, IR_VALUE_U32, binding);
}

static void patch_image(const gcn_resources_t* resources, const ir_resource_t* use,
                        const gcn_binding_info_t* info) {
    ir_inst_t* const inst = use->user;
    const uint32_t binding = (uint32_t)inst->args[0].value_bits;
    const gcn_image_resource_t* const image = &resources->images[binding & 0xFFFFu];
    ir_image_view_t view;
    uint32_t words[8];

    gcn_image_sharp(image, info->flat, words);
    set_format(&view.format, GCN_IMAGE_DATA_FORMAT(words), GCN_IMAGE_NUMBER_FORMAT(words),
               GCN_IMAGE_SELECTORS(words));
    view.view_type = gcn_image_view(words, image->is_array);
    view.is_storage = image->is_written;
    view.is_one_level = image->level_binding == GCN_LEVEL_CONSTANT;
    view.is_unnormalized = 0;
    view.is_degamma = 0;
    if (use->sharp_count == 2) {
        gcn_sampler_sharp(&resources->samplers[binding >> 16], info->flat, words);
        view.is_unnormalized = (int)GCN_SAMPLER_IS_UNNORMALIZED(words);
        view.is_degamma =
            GCN_SAMPLER_IS_DEGAMMA(words) && view.format.number_format != GCN_NUMBER_SRGB;
    }
    if (!ir_patch_image(inst, &view)) {
        char text[96];

        sprintf(text, "Unsupported use of an image: %.48s, view %u", ir_op_name(inst->op),
                (unsigned)view.view_type);
        c_unreachable(__FILE__, __LINE__, "patch_image", text);
    }
}

static void bind_global_share(gcn_resources_t* resources, ir_inst_t* inst) {
    const gcn_buffer_resource_t buffer = gcn_own_buffer(GCN_BUFFER_GLOBAL_SHARE, IR_VALUE_U32, 1);
    const uint32_t binding = add_buffer(resources, &buffer);
    const uint32_t types = ir_patch_global_share(inst, binding);
    C_ASSERT_MSG(types, "bind_global_share", "An instruction the global share has none of");
    resources->buffers[binding].used_types |= types;
}

void gcn_bind_resources(gcn_resources_t* resources, ir_resource_t* uses,
                        const gcn_binding_info_t* info) {
    ir_resource_t* use;

    for (use = uses; use; use = use->next) {
        if (use->access & IR_ACCESS_BUFFER) {
            bind_buffer(resources, use, info);
        } else if (use->access & IR_ACCESS_IMAGE) {
            bind_image(resources, use, info);
        }
    }
    for (use = uses; use; use = use->next) {
        if (use->access & IR_ACCESS_IMAGE) {
            patch_image(resources, use, info);
        } else if (use->access & IR_ACCESS_GLOBAL_SHARE) {
            bind_global_share(resources, use->user);
        }
    }
}
