/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/translate/gcn_translate.h"

#include <stdio.h>
#include <string.h>

#include "common/c_bridge.h"
#include "common/enum_names.h"
#include "shader_recompiler/frontend/gcn_cfg.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

#define FLOAT_ONE 0x3F800000u
#define FLOAT_MINUS_ONE 0xBF800000u

/* --- Code --- */

void gcn_translate_inst(gcn_translator_t* translator, const gcn_inst_t* inst) {
    int is_known = 1;

    switch (inst->category) {
    case GCN_CATEGORY_SCALAR_ALU:
    case GCN_CATEGORY_SCALAR_MEMORY:
    case GCN_CATEGORY_FLOW_CONTROL:
        is_known = gcn_translate_scalar(translator, inst);
        break;
    case GCN_CATEGORY_VECTOR_ALU:
        is_known = gcn_translate_vector(translator, inst);
        break;
    case GCN_CATEGORY_VECTOR_MEMORY:
        is_known = gcn_translate_memory(translator, inst);
        break;
    case GCN_CATEGORY_VECTOR_INTERPOLATION:
        is_known = gcn_translate_interpolation(translator, inst);
        break;
    case GCN_CATEGORY_DATA_SHARE:
        is_known = gcn_translate_data_share(translator, inst);
        break;
    case GCN_CATEGORY_EXPORT:
        is_known = gcn_translate_export(translator, inst);
        break;
    case GCN_CATEGORY_DEBUG_PROFILE:
        break;
    default:
        is_known = 0;
        break;
    }
    if (!is_known) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "gcn_translate_inst",
              "Unknown opcode %s (%u, category = %s)",
              enum_name(&enum_names_Shader_Gcn_Opcode, (int64_t)inst->opcode),
              (unsigned)inst->opcode,
              enum_name(&enum_names_Shader_Gcn_InstCategory, (int64_t)inst->category));
        translator->has_failed = 1;
    }
}

void gcn_begin_block(gcn_translator_t* translator, ir_block_t* block, uint32_t address) {
    translator->place.block = block;
    translator->place.before = block->inst_list.next;
    translator->next_address = address;
}

size_t gcn_translate_code(gcn_translator_t* translator, const gcn_inst_t* insts, size_t count) {
    size_t i;

    for (i = 0; i < count && insts[i].opcode != GCN_S_SWAPPC_B64; i++) {
        translator->next_address += insts[i].length;
        gcn_translate_inst(translator, &insts[i]);
    }
    return i;
}

void gcn_end_block(const gcn_translator_t* translator, uint32_t condition) {
    if (condition != GCN_COND_TRUE && condition != GCN_COND_FALSE) {
        translator->place.block->branch_cond =
            ir_make_1(translator->place, DXIL_IR_OP_ConditionRef,
                      ir_make_branch_taken(translator->place, condition));
    }
}

/* --- Registers --- */

/* The next registers to be filled */
typedef struct filler {
    const gcn_translator_t* translator;
    uint32_t next_scalar;
    uint32_t next_vector;
} filler_t;

static void add_scalar(filler_t* filler, ir_value_t value) {
    gcn_set_scalar_register(filler->translator, filler->next_scalar++, value);
}

static void add_vector(filler_t* filler, ir_value_t value) {
    gcn_set_vector_register(filler->translator, filler->next_vector++, value);
}

/* What the host's shader is given: whole numbers, floats, or a condition */
static ir_value_t given_word(const gcn_translator_t* translator, uint32_t attribute,
                             uint32_t component) {
    return ir_make_attribute_u32(translator->place, attribute, component);
}

static ir_value_t given_float(const gcn_translator_t* translator, uint32_t attribute,
                              uint32_t component) {
    return ir_make_3(translator->place, DXIL_IR_OP_GetAttribute,
                     ir_value(IR_VALUE_ATTRIBUTE, attribute), ir_value_u32(component),
                     ir_value_u32(0));
}

static ir_value_t given_condition(const gcn_translator_t* translator, uint32_t attribute) {
    return ir_make_2(translator->place, DXIL_IR_OP_GetAttributeU1,
                     ir_value(IR_VALUE_ATTRIBUTE, attribute), ir_value_u32(0));
}

/* --- Vertices --- */

void gcn_translate_fetch(const gcn_translator_t* translator, const gcn_fetch_t* fetch,
                         const gcn_vertex_format_t* formats) {
    uint32_t one = 0;
    uint32_t i;

    for (i = 0; i <= fetch->num_attributes; i++) {
        const gcn_fetch_attribute_t* const attribute = &fetch->attributes[i];
        uint32_t element;

        /* The registers it sets to 1.0, in its order among the loads */
        while (one < fetch->num_ones && fetch->ones[one].attributes <= i) {
            gcn_set_vector_register(translator, fetch->ones[one++].vgpr,
                                    ir_value(IR_VALUE_F32, FLOAT_ONE));
        }
        if (i == fetch->num_attributes) {
            break;
        }
        for (element = 0; element < attribute->num_elements; element++) {
            const uint32_t selector = formats[i].selectors[element];
            ir_value_t value = ir_value(IR_VALUE_F32, selector == IR_SELECT_ONE ? FLOAT_ONE : 0);

            if (selector >= IR_SELECT_COMPONENT) {
                value = given_float(translator, IR_ATTRIBUTE_PARAMETER_0 + i,
                                    selector - IR_SELECT_COMPONENT);
                value = ir_convert_read(translator->place, value, formats[i].number_conversion);
            }
            gcn_set_vector_register(translator, attribute->dest_vgpr + element, value);
        }
    }
}

/* A vertex's or an instance's number as the console's program has it once its fetch shader ran.
 * It counts from the draw's first, whose own number the fetch shader adds to it if it does, from
 * @fetch_register: that addition is not among what is translated of a fetch shader. The host's
 * has the draw's first (@base) in it already, or never has. */
static ir_value_t vertex_number(const gcn_translator_t* translator, const gcn_start_t* start,
                                uint32_t attribute, uint32_t base, uint32_t user_register,
                                int fetch_register) {
    const ir_place_t place = translator->place;
    const int is_vertex = attribute == IR_ATTRIBUTE_VERTEX_ID;
    const ir_value_t number = given_word(translator, attribute, 0);

    if (start->counts_from_draw) {
        /* Where the others take the draw's first off there is nothing to take off. A direct
         * draw's first vertex is in its indices already. */
        return fetch_register != -1 && (start->is_indirect || !is_vertex)
                   ? ir_make_2(place, DXIL_IR_OP_IAdd32, number,
                               gcn_scalar_register(translator, (uint32_t)fetch_register))
                   : number;
    }
    if (start->is_indirect && fetch_register == -1) {
        return ir_make_2(place, DXIL_IR_OP_ISub32, number, given_word(translator, base, 0));
    }
    if (user_register != GCN_NO_REGISTER && (uint32_t)fetch_register != user_register) {
        c_unreachable(__FILE__, __LINE__, "vertex_number",
                      is_vertex ? "the fetch shader of an indirect draw adds another first vertex"
                                : "the fetch shader of an indirect draw adds another first "
                                  "instance");
    }
    return number;
}

static ir_value_t divided(const gcn_translator_t* translator, ir_value_t instance, uint32_t rate) {
    return !rate ? ir_value_u32(0)
           : rate == 1
               ? instance
               : ir_make_2(translator->place, DXIL_IR_OP_UDiv32, instance, ir_value_u32(rate));
}

static void start_vertex(filler_t* filler, const gcn_start_t* start) {
    const gcn_translator_t* const translator = filler->translator;
    ir_value_t vertex;
    ir_value_t instance;

    if (start->vertex_register != GCN_NO_REGISTER) {
        gcn_set_scalar_register(translator, start->vertex_register,
                                given_word(translator, IR_ATTRIBUTE_BASE_VERTEX, 0));
    }
    if (start->instance_register != GCN_NO_REGISTER) {
        gcn_set_scalar_register(translator, start->instance_register,
                                given_word(translator, IR_ATTRIBUTE_BASE_INSTANCE, 0));
    }
    vertex =
        vertex_number(translator, start, IR_ATTRIBUTE_VERTEX_ID, IR_ATTRIBUTE_BASE_VERTEX,
                      start->vertex_register, start->fetch ? start->fetch->vertex_offset_sgpr : -1);
    instance = vertex_number(translator, start, IR_ATTRIBUTE_INSTANCE_ID,
                             IR_ATTRIBUTE_BASE_INSTANCE, start->instance_register,
                             start->fetch ? start->fetch->instance_offset_sgpr : -1);
    add_vector(filler, vertex);
    if (start->is_local) {
        /* The patch's number among those that run together, and one that is not known */
        if (start->input_count > 0) {
            add_vector(filler, ir_value_u32(0));
        }
        filler->next_vector += start->input_count > 1;
    } else {
        if (start->input_count > 0) {
            add_vector(filler, divided(translator, instance, start->step_rates[0]));
        }
        if (start->input_count > 1) {
            add_vector(filler, divided(translator, instance, start->step_rates[1]));
        }
    }
    if (start->input_count > 2) {
        add_vector(filler, instance);
    }
}

/* --- Pixels --- */

/* The inputs that say where between the vertices a pixel is, by their bits in SPI_PS_INPUT_ADDR
 * from the first on */
typedef struct barycentric {
    uint8_t attribute;
    uint8_t register_count;
    uint8_t qualifiers[2];
} barycentric_t;

static const barycentric_t barycentrics[8] = {
    {IR_ATTRIBUTE_BARYCENTRIC_SMOOTH + 2, 2, {GCN_QUALIFIER_SMOOTH, GCN_QUALIFIER_SAMPLE}},
    {IR_ATTRIBUTE_BARYCENTRIC_SMOOTH, 2, {GCN_QUALIFIER_SMOOTH, GCN_QUALIFIER_NONE}},
    {IR_ATTRIBUTE_BARYCENTRIC_SMOOTH + 1, 2, {GCN_QUALIFIER_SMOOTH, GCN_QUALIFIER_CENTROID}},
    {IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL, 3, {GCN_QUALIFIER_SMOOTH, GCN_QUALIFIER_NONE}},
    {IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE + 2,
     2,
     {GCN_QUALIFIER_NO_PERSPECTIVE, GCN_QUALIFIER_SAMPLE}},
    {IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE,
     2,
     {GCN_QUALIFIER_NO_PERSPECTIVE, GCN_QUALIFIER_NONE}},
    {IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE + 1,
     2,
     {GCN_QUALIFIER_NO_PERSPECTIVE, GCN_QUALIFIER_CENTROID}},
    /* Where a line's pattern is: nothing gives that */
    {0, 1, {GCN_QUALIFIER_NONE, GCN_QUALIFIER_NONE}}};

/* And the others' */
enum pixel_input {
    PIXEL_X = 8,
    PIXEL_Y,
    PIXEL_Z,
    PIXEL_W,
    PIXEL_IS_FRONT,
    PIXEL_ANCILLARY,
    PIXEL_COVERAGE,
    PIXEL_INPUTS
};

void gcn_describe_pixel(gcn_pixel_stage_t* pixel, uint32_t registers) {
    uint32_t to = 0;
    uint32_t i;
    uint32_t k;

    memset(pixel->register_qualifiers, 0, sizeof(pixel->register_qualifiers));
    for (i = 0; i < 8; i++) {
        for (k = 0; registers >> i & 1 && k < barycentrics[i].register_count; k++) {
            memcpy(pixel->register_qualifiers[to++], barycentrics[i].qualifiers, 2);
        }
    }
}

static ir_value_t pixel_input(const gcn_translator_t* translator, const gcn_start_t* start,
                              uint32_t which) {
    const ir_place_t place = translator->place;
    ir_value_t value;

    switch (which) {
    case PIXEL_IS_FRONT: {
        const uint32_t type = start->front_is_bits ? IR_VALUE_U32 : IR_VALUE_F32;

        return ir_make_select(place, given_condition(translator, IR_ATTRIBUTE_IS_FRONT_FACE),
                              ir_value(type, start->front_is_bits ? 1 : FLOAT_ONE),
                              ir_value(type, start->front_is_bits ? 0 : FLOAT_MINUS_ONE));
    }
    case PIXEL_ANCILLARY:
        return given_word(translator, IR_ATTRIBUTE_PACKED_ANCILLARY, 0);
    case PIXEL_COVERAGE: {
        const uint32_t count = start->sample_count > 16 ? 16 : start->sample_count;

        value = count > 1 ? ir_make_2(place, DXIL_IR_OP_BitwiseAnd32,
                                      given_word(translator, IR_ATTRIBUTE_SAMPLE_MASK, 0),
                                      ir_value_u32((1u << count) - 1))
                          : ir_value_u32(1);
        return ir_make_select(place, given_condition(translator, IR_ATTRIBUTE_IS_HELPER),
                              ir_value_u32(0), value);
    }
    default:
        value = given_float(translator, IR_ATTRIBUTE_PIXEL_PLACE, which - PIXEL_X);
        return which == PIXEL_W ? ir_make_1(place, DXIL_IR_OP_FPRecip32, value) : value;
    }
}

static void start_pixel(filler_t* filler, const gcn_start_t* start) {
    const gcn_translator_t* const translator = filler->translator;
    uint32_t i;
    uint32_t k;

    for (i = 0; i < PIXEL_INPUTS; i++) {
        if (!(start->pixel_registers >> i & 1)) {
            continue;
        }
        if (i >= PIXEL_X) {
            add_vector(filler, start->pixel_enabled >> i & 1 ? pixel_input(translator, start, i)
                                                             : ir_value_u32(0));
        } else if (barycentrics[i].attribute && translator->pixel->reads_vertices) {
            for (k = 0; k < barycentrics[i].register_count; k++) {
                add_vector(filler, given_float(translator, barycentrics[i].attribute, k));
            }
        } else {
            filler->next_vector += barycentrics[i].register_count;
        }
    }
}

/* --- The other stages --- */

static void start_hull(filler_t* filler, const gcn_start_t* start) {
    const gcn_translator_t* const translator = filler->translator;

    add_vector(filler, given_word(translator, IR_ATTRIBUTE_PRIMITIVE_ID, 0));
    /* The patch's number among those that run together, and from bit 8 on the control point's */
    add_vector(filler, given_word(translator, IR_ATTRIBUTE_PACKED_HULL_INVOCATION, 0));
    if (start->has_off_chip) {
        add_scalar(filler, given_word(translator, IR_ATTRIBUTE_OFF_CHIP_BASE, 0));
    }
    add_scalar(filler, given_word(translator, IR_ATTRIBUTE_TESS_FACTORS_BASE, 0));
}

static void start_domain(filler_t* filler) {
    const gcn_translator_t* const translator = filler->translator;

    add_vector(filler, given_float(translator, IR_ATTRIBUTE_TESS_POINT_U, 0));
    add_vector(filler, given_float(translator, IR_ATTRIBUTE_TESS_POINT_V, 0));
    /* The patch's number among those that run together, which only addresses are made of: what
     * they lead to is found another way (tessellation.c) */
    add_vector(filler, ir_value_u32(0));
    add_vector(filler, given_word(translator, IR_ATTRIBUTE_PRIMITIVE_ID, 0));
}

/* How many vertices the primitives of a type have: liverpool_primitive_type (liverpool_values.h) */
static uint32_t vertices_of(uint32_t primitive_type) {
    static const uint8_t counts[18] = {1, 1, 2, 2, 3, 1, 3, 1, 1, 1, 4, 4, 6, 6, 1, 1, 1, 3};

    return primitive_type < 18 ? counts[primitive_type] : 1;
}

/* Which vertex each register is of, by its place in the primitive */
static void start_geometry(const gcn_translator_t* translator, const gcn_start_t* start) {
    static const uint8_t registers[6] = {0, 1, 3, 4, 5, 6};
    uint32_t i = vertices_of(start->primitive_type);

    while (i--) {
        gcn_set_vector_register(translator, registers[i], ir_value_u32(i));
    }
    gcn_set_vector_register(translator, 2, given_word(translator, IR_ATTRIBUTE_PRIMITIVE_ID, 0));
}

static void start_compute(filler_t* filler, const gcn_start_t* start) {
    uint32_t i;

    for (i = 0; i < 3; i++) {
        add_vector(filler, given_word(filler->translator, IR_ATTRIBUTE_LOCAL_INVOCATION_ID, i));
    }
    for (i = 0; i < 3; i++) {
        if (start->group_registers[i]) {
            add_scalar(filler, given_word(filler->translator, IR_ATTRIBUTE_WORKGROUP_ID, i));
        }
    }
}

void gcn_translate_start(gcn_translator_t* translator, ir_block_t* first,
                         const gcn_start_t* start) {
    filler_t filler;
    uint32_t i;

    gcn_begin_block(translator, first, 0);
    ir_make_0(translator->place, DXIL_IR_OP_Prologue);
    ir_make_1(translator->place, DXIL_IR_OP_SetExec, ir_value(IR_VALUE_U1, 1));

    filler.translator = translator;
    filler.next_scalar = 0;
    filler.next_vector = 0;
    for (i = 0; i < start->user_data_count; i++) {
        add_scalar(&filler, ir_make_1(translator->place, DXIL_IR_OP_GetUserData,
                                      ir_value(IR_VALUE_SCALAR_REG, i)));
    }
    switch (start->start_stage) {
    case GCN_STAGE_VERTEX:
        start_vertex(&filler, start);
        break;
    case GCN_STAGE_PIXEL:
        start_pixel(&filler, start);
        break;
    case GCN_STAGE_HULL:
        start_hull(&filler, start);
        break;
    case GCN_STAGE_DOMAIN:
        start_domain(&filler);
        break;
    case GCN_STAGE_GEOMETRY:
        start_geometry(translator, start);
        break;
    case GCN_STAGE_COMPUTE:
        start_compute(&filler, start);
        break;
    default:
        c_unreachable(__FILE__, __LINE__, "gcn_translate_start", "Unknown shader stage");
        break;
    }
}
