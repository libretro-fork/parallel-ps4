/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/translate/gcn_translate.h"

#include <stdio.h>

#include "common/c_bridge.h"
#include "common/enum_names.h"
#include "shader_recompiler/ir/ir_names.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

/* An export's fields */
#define EXPORT_MASK(inst) ((uint32_t)(inst)->control & 15u)
#define EXPORT_TARGET(inst) ((uint32_t)((inst)->control >> 4) & 63u)
#define EXPORT_IS_COMPRESSED(inst) ((inst)->control >> 10 & 1u)
#define EXPORT_HAS_LANES(inst) ((inst)->control >> 12 & 1u) /* EXEC says which lanes are left */

/* liverpool_export_format (liverpool_values.h) */
enum export_format {
    EXPORT_ZERO,
    EXPORT_R_32,
    EXPORT_GR_32,
    EXPORT_AR_32,
    EXPORT_ABGR_FP16,
    EXPORT_ABGR_UNORM16,
    EXPORT_ABGR_SNORM16,
    EXPORT_ABGR_UINT16,
    EXPORT_ABGR_SINT16,
    EXPORT_ABGR_32
};

static ir_value_t float_value(uint32_t bits) {
    return ir_value(IR_VALUE_F32, bits);
}

static void no_format(uint32_t format) {
    char message[64];

    sprintf(message, "Unexpected export format %u", (unsigned)format);
    c_unreachable(__FILE__, __LINE__, "gcn_export", message);
}

/* --- Exports --- */

static void set_attribute(const gcn_translator_t* translator, uint32_t attribute, ir_value_t value,
                          uint32_t component) {
    ir_make_3(translator->place, DXIL_IR_OP_SetAttribute, ir_value(IR_VALUE_ATTRIBUTE, attribute),
              value, ir_value_u32(component));
}

/* The components a pixel shader's export of @format has, each a register, or two halves of one
 * for the compressed. IR_VALUE_NONE for those it has not. */
static void read_components(const gcn_translator_t* translator, const gcn_inst_t* inst,
                            uint32_t format, uint32_t mask, ir_value_t* components) {
    /* AmdGpu::NumberFormat of the halves, from EXPORT_ABGR_FP16 on */
    static const uint8_t half_formats[5] = {7, 0, 1, 4, 5};
    static const uint8_t word_masks[10] = {0, 1, 3, 9, 0, 0, 0, 0, 0, 15};
    const ir_place_t place = translator->place;
    uint32_t i;

    for (i = 0; i < 4; i++) {
        components[i] = ir_value(IR_VALUE_NONE, 0);
    }
    if (EXPORT_IS_COMPRESSED(inst)) {
        if (format < EXPORT_ABGR_FP16 || format > EXPORT_ABGR_SINT16) {
            no_format(format);
            return;
        }
        for (i = 0; i < 4; i += 2) {
            if (mask >> i & 1) {
                const ir_value_t halves =
                    ir_make_unpack_16_16(place, half_formats[format - EXPORT_ABGR_FP16],
                                         gcn_vector_register(translator, inst->src[i / 2].code));

                components[i] = ir_make_extract(place, halves, 0);
                components[i + 1] = ir_make_extract(place, halves, 1);
            }
        }
        return;
    }
    if (format > EXPORT_ABGR_32 || !word_masks[format]) {
        no_format(format);
        return;
    }
    mask &= word_masks[format];
    for (i = 0; i < 4; i++) {
        if (mask >> i & 1) {
            components[i] = gcn_vector_float(translator, inst->src[i].code);
        }
    }
}

static void export_color(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const gcn_pixel_stage_t* const pixel = translator->pixel;
    const uint32_t attribute = EXPORT_TARGET(inst);
    const gcn_color_target_t* const target =
        &pixel->targets[pixel->has_dual_source && attribute == 1 ? 0 : attribute];
    ir_value_t components[4];
    uint32_t i;

    *pixel->target_mask |= (uint8_t)(1u << attribute);
    if (target->export_format == EXPORT_ZERO || !EXPORT_MASK(inst)) {
        return;
    }
    read_components(translator, inst, target->export_format, EXPORT_MASK(inst), components);
    for (i = 0; i < 4; i++) {
        ir_value_t value = components[target->component_from[i]];

        if (value.value_type == IR_VALUE_NONE) {
            continue;
        }
        value = ir_convert_write(translator->place, value, target->number_conversion);
        if (value.value_type == IR_VALUE_NONE) {
            c_unreachable(__FILE__, __LINE__, "export_color",
                          "nothing is written as sRGB by a shader");
        }
        if (target->rounds_up) {
            /* By 1 / 127500 */
            value =
                ir_make_2(translator->place, DXIL_IR_OP_FPSub32, value, float_value(0x37039605u));
        }
        set_attribute(translator, attribute, value, i);
    }
}

/* Depth, stencil and the samples covered: each is a component */
static void export_depth(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    static const uint8_t attributes[4] = {IR_ATTRIBUTE_DEPTH, IR_ATTRIBUTE_STENCIL_REFERENCE,
                                          IR_ATTRIBUTE_SAMPLE_MASK, IR_ATTRIBUTE_NULL};
    const gcn_pixel_stage_t* const pixel = translator->pixel;
    const int is_compressed = EXPORT_IS_COMPRESSED(inst) != 0;
    ir_value_t components[4];
    uint32_t i;

    if (!EXPORT_MASK(inst)) {
        return;
    }
    read_components(translator, inst, pixel->depth_format,
                    is_compressed ? EXPORT_MASK(inst) : EXPORT_MASK(inst) & pixel->depth_mask,
                    components);
    for (i = 0; i < (is_compressed ? 3u : 4u); i++) {
        if (components[i].value_type != IR_VALUE_NONE) {
            set_attribute(translator, attributes[i], components[i], 0);
        }
    }
}

static void export_position(const gcn_translator_t* translator, uint32_t attribute,
                            uint32_t component, ir_value_t value) {
    char name[IR_NAME_ROOM];

    if (attribute != IR_ATTRIBUTE_POSITION_0) {
        const uint32_t output =
            translator->position_outputs[(attribute - IR_ATTRIBUTE_POSITION_0 - 1) * 4 + component];
        /* The last stage before the pixels has to set these. If that is the host's tessellation,
         * put in to draw rectangles, there is no way there yet: they are left out. */
        const int is_for_last = output == IR_OUTPUT_POINT_SIZE ||
                                output == IR_OUTPUT_RENDER_TARGET_INDEX ||
                                output == IR_OUTPUT_VIEWPORT_INDEX;

        if (output == IR_OUTPUT_NONE || (is_for_last && translator->is_before_tessellation)) {
            c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "export_position",
                  "The %c component of %s (%s) is not passed on, skipping", "xyzw"[component],
                  ir_attribute_name(attribute, name, sizeof(name)),
                  enum_name(&enum_names_Shader_Output, (int64_t)output));
            return;
        }
    }
    if (!ir_export_position(translator->place, attribute, component, value,
                            translator->position_outputs)) {
        char message[IR_NAME_ROOM + 48];

        sprintf(message, "Unhandled output on the %c component of %s", "xyzw"[component],
                ir_attribute_name(attribute, name, sizeof(name)));
        c_unreachable(__FILE__, __LINE__, "export_position", message);
    }
}

int gcn_translate_export(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const uint32_t attribute = EXPORT_TARGET(inst);
    uint32_t i;

    if (translator->pixel) {
        if (EXPORT_HAS_LANES(inst)) {
            ir_make_1(
                place, DXIL_IR_OP_DiscardCond,
                ir_make_1(place, DXIL_IR_OP_LogicalNot, ir_make_0(place, DXIL_IR_OP_GetExec)));
        }
        if (attribute <= IR_ATTRIBUTE_RENDER_TARGET_7) {
            export_color(translator, inst);
            return 1;
        }
        if (attribute == IR_ATTRIBUTE_DEPTH) {
            export_depth(translator, inst);
            return 1;
        }
    } else if (attribute <= IR_ATTRIBUTE_DEPTH) {
        c_unreachable(__FILE__, __LINE__, "gcn_translate_export",
                      "an export to a target from a stage that has none");
    }
    if (EXPORT_IS_COMPRESSED(inst)) {
        c_unreachable(__FILE__, __LINE__, "gcn_translate_export",
                      "a compressed export to something that is no render target");
    }
    for (i = 0; i < 4; i++) {
        if (EXPORT_MASK(inst) >> i & 1) {
            const ir_value_t value = gcn_vector_float(translator, inst->src[i].code);

            if (attribute >= IR_ATTRIBUTE_POSITION_0 && attribute <= IR_ATTRIBUTE_POSITION_3) {
                export_position(translator, attribute, i, value);
            } else {
                set_attribute(translator, attribute, value, i);
            }
        }
    }
    return 1;
}

/* --- Inputs --- */

/* An input's component, as the host interpolates it or at one of the three vertices */
static ir_value_t input_value(const gcn_translator_t* translator, uint32_t input,
                              uint32_t component, uint32_t vertex) {
    return ir_make_3(translator->place, DXIL_IR_OP_GetAttribute,
                     ir_value(IR_VALUE_ATTRIBUTE, IR_ATTRIBUTE_PARAMETER_0 + input),
                     ir_value_u32(component), ir_value_u32(vertex));
}

static void set_qualifiers(const gcn_pixel_stage_t* pixel, uint32_t input, uint32_t primary) {
    pixel->input_qualifiers[input][0] = (uint8_t)primary;
}

/* No vertex shader gives an input that has a default, unless it is flat as well: it is 0, 0, 0, 0,
 * or 0, 0, 0, 1, or 1, 1, 1, 0, or 1, 1, 1, 1 */
static int is_by_default(uint32_t described) {
    return (described & (GCN_INPUT_IS_DEFAULT | GCN_INPUT_IS_FLAT)) == GCN_INPUT_IS_DEFAULT;
}

static ir_value_t default_value(uint32_t described, uint32_t component) {
    const uint32_t value = GCN_INPUT_DEFAULT_VALUE(described);

    return float_value((component == 3 ? value & 1 : value >> 1) ? 0x3F800000u : 0);
}

/* The way of an input from the first vertex to another, times the operand, added to @start */
static void add_way(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t input,
                    uint32_t component, uint32_t vertex, ir_value_t* start) {
    const ir_place_t place = translator->place;
    const ir_value_t first = input_value(translator, input, component, 0);
    const ir_value_t way = ir_make_2(place, DXIL_IR_OP_FPSub32,
                                     input_value(translator, input, component, vertex), first);
    const ir_value_t weight = gcn_source(translator, &inst->src[0], IR_VALUE_F32);

    gcn_store(translator, &inst->dst[0],
              ir_make_3(place, DXIL_IR_OP_FPFma32, way, weight, start ? *start : first));
}

/* V_INTERP_P1_F32 and then V_INTERP_P2_F32 make an input's value of those at the vertices, with
 * the pixel's place between them for the operands. A host does it itself: the second then takes
 * its value, by the registers the operand is of. */
static void interpolate(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t input,
                        uint32_t component) {
    const gcn_pixel_stage_t* const pixel = translator->pixel;
    const uint32_t described = pixel->inputs[input];
    const int is_second = inst->opcode == GCN_V_INTERP_P2_F32;

    if (is_by_default(described)) {
        if (is_second) {
            gcn_store(translator, &inst->dst[0], default_value(described, component));
        }
        return;
    }
    if (is_second && (described & GCN_INPUT_IS_FLAT)) {
        c_unreachable(__FILE__, __LINE__, "interpolate", "a flat input is interpolated");
    }
    if (!pixel->is_by_hand) {
        const uint32_t from = inst->src[0].code;

        if (!is_second) {
            return;
        }
        if (from >= GCN_BARYCENTRIC_REGISTERS || !pixel->register_qualifiers[from][0]) {
            c_unreachable(__FILE__, __LINE__, "interpolate",
                          "an input is interpolated by a register that says nothing of where");
        }
        pixel->input_qualifiers[input][0] = pixel->register_qualifiers[from][0];
        pixel->input_qualifiers[input][1] = pixel->register_qualifiers[from][1];
        gcn_store(translator, &inst->dst[0], input_value(translator, input, component, 0));
        return;
    }
    if (is_second) {
        ir_value_t start = gcn_source(translator, &inst->dst[0], IR_VALUE_F32);

        add_way(translator, inst, input, component, 2, &start);
        set_qualifiers(pixel, input, GCN_QUALIFIER_PER_VERTEX);
    } else {
        add_way(translator, inst, input, component, 1, NULL);
    }
}

/* An input at the first vertex (2), or its way from there to the second (0) or the third (1) */
static void read_vertex(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t input,
                        uint32_t component) {
    const gcn_pixel_stage_t* const pixel = translator->pixel;
    const uint32_t which = inst->src[0].code;
    const uint32_t described = pixel->inputs[input];
    ir_value_t value;

    if (which <= 2 && is_by_default(described)) {
        gcn_store(translator, &inst->dst[0],
                  which == 2 ? default_value(described, component) : float_value(0));
        return;
    }
    if (which > 2 || (!(described & GCN_INPUT_IS_FLAT) && which != 2 && !pixel->reads_vertices)) {
        char message[48];

        sprintf(message, "Unexpected V_INTERP_MOV_F32 of %u", (unsigned)which);
        c_unreachable(__FILE__, __LINE__, "read_vertex", message);
    }
    if (!pixel->reads_vertices ||
        (pixel->prefers_flat && which == 2 && (described & GCN_INPUT_IS_FLAT) &&
         pixel->input_qualifiers[input][0] != GCN_QUALIFIER_PER_VERTEX)) {
        set_qualifiers(pixel, input, GCN_QUALIFIER_FLAT);
        gcn_store(translator, &inst->dst[0], input_value(translator, input, component, 0));
        return;
    }
    set_qualifiers(pixel, input, GCN_QUALIFIER_PER_VERTEX);
    value = input_value(translator, input, component, (which + 1) % 3);
    if (which != 2 && (described & (GCN_INPUT_IS_DEFAULT | GCN_INPUT_IS_FLAT)) !=
                          (GCN_INPUT_IS_DEFAULT | GCN_INPUT_IS_FLAT)) {
        value = ir_make_2(translator->place, DXIL_IR_OP_FPSub32, value,
                          input_value(translator, input, component, 0));
    }
    gcn_store(translator, &inst->dst[0], value);
}

int gcn_translate_interpolation(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const uint32_t component = (uint32_t)(inst->control >> 8) & 3u;
    const uint32_t input = (uint32_t)(inst->control >> 10) & 63u;

    if (inst->opcode < GCN_V_INTERP_P1_F32 || inst->opcode > GCN_V_INTERP_MOV_F32) {
        return 0;
    }
    if (!translator->pixel || input >= 32) {
        c_unreachable(__FILE__, __LINE__, "gcn_translate_interpolation",
                      translator->pixel ? "there is no such input"
                                        : "only a pixel shader has inputs to interpolate");
    }
    if (inst->opcode == GCN_V_INTERP_MOV_F32) {
        read_vertex(translator, inst, input, component);
    } else {
        interpolate(translator, inst, input, component);
    }
    return 1;
}
