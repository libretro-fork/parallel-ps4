/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What a program begins with (gcn_program.c): made for random draws of every stage, run for one
 * lane, and next to it which register the console has put what into. Then what a fetch shader
 * loads, which unit each instruction is given to, and the branch at a block's end. */

#define TEST_NAME "gcn_program_test"
#include "ir_lane_run.h"
#include "shader_recompiler/frontend/gcn_cfg.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

#define ROUNDS 20000
#define SMOOTH GCN_QUALIFIER_SMOOTH
#define FLAT_ON_SCREEN GCN_QUALIFIER_NO_PERSPECTIVE

/* --- The host --- */

/* The draw: the first vertex and instance, and which of its own these are */
typedef struct draw {
    uint32_t firsts[2];
    uint32_t numbers[2];
    int has_firsts[2]; /* the host's numbers have the draw's first in them */
    uint32_t user_data[16];
} draw_t;

static draw_t draw;

/* What the host gives for @attribute. All but the numbers above is any word. */
static uint32_t given(uint32_t attribute, uint32_t component) {
    switch (attribute) {
    case IR_ATTRIBUTE_VERTEX_ID:
        return draw.numbers[0] + (draw.has_firsts[0] ? draw.firsts[0] : 0);
    case IR_ATTRIBUTE_INSTANCE_ID:
        return draw.numbers[1] + (draw.has_firsts[1] ? draw.firsts[1] : 0);
    case IR_ATTRIBUTE_BASE_VERTEX:
        return draw.firsts[0];
    case IR_ATTRIBUTE_BASE_INSTANCE:
        return draw.firsts[1];
    case IR_ATTRIBUTE_IS_FRONT_FACE:
        return draw.user_data[3] & 1;
    case IR_ATTRIBUTE_SAMPLE_MASK:
        return draw.user_data[6];
    case IR_ATTRIBUTE_IS_HELPER:
        return draw.user_data[4] & 1;
    default:
        return bits_of((float)(attribute * 16 + component) + 0.25f) ^ (draw.user_data[5] & 0xFF);
    }
}

static int run_other(const ir_inst_t* inst, const result_t* x, result_t* out, state_t* state) {
    const uint32_t a = (uint32_t)x[0].v[0];
    const uint32_t b = (uint32_t)x[1].v[0];

    switch (inst->op) {
    case DXIL_IR_OP_Prologue:
        event(state, '>');
        return 1;
    case DXIL_IR_OP_GetUserData:
        out->v[0] = draw.user_data[a & 15];
        return a < 16;
    case DXIL_IR_OP_GetAttribute:
        out->v[0] = given(a, b);
        return x[2].v[0] == 0;
    case DXIL_IR_OP_GetAttributeU32:
    case DXIL_IR_OP_GetAttributeU1:
        out->v[0] = given(a, b);
        return 1;
    case DXIL_IR_OP_UDiv32:
        out->v[0] = b ? a / b : 0;
        return b != 0;
    case DXIL_IR_OP_FPRecip32:
        out->v[0] = number_bits(1 / float_of(a));
        return 1;
    case DXIL_IR_OP_SelectF32:
        out->v[0] = a ? b : x[2].v[0];
        return 1;
    case DXIL_IR_OP_LogicalNot:
        out->v[0] = !a;
        return 1;
    case DXIL_IR_OP_ConditionRef:
        out->v[0] = a;
        return 1;
    default:
        return 0;
    }
}

/* Some function of the number and the conversion */
static float converted(float number, uint32_t conversion) {
    return conversion ? number * (float)(conversion + 2) : number;
}

ir_value_t ir_convert_read(ir_place_t place, ir_value_t number, uint32_t conversion) {
    return conversion ? ir_make_2(place, DXIL_IR_OP_FPMul32, number,
                                  ir_value(IR_VALUE_F32, bits_of((float)(conversion + 2))))
                      : number;
}

/* --- The units --- */

static char units[64];
static uint32_t unit_count;
static uint32_t unit_address;

static int called(const gcn_translator_t* by, char unit) {
    units[unit_count++] = unit;
    unit_address = by->next_address;
    return unit != 'x';
}

int gcn_translate_scalar(const gcn_translator_t* by, const gcn_inst_t* inst) {
    (void)inst;
    return called(by, 's');
}

int gcn_translate_vector(const gcn_translator_t* by, const gcn_inst_t* inst) {
    /* One it does not know */
    return called(by, inst->opcode == GCN_V_TRIG_PREOP_F64 ? 'x' : 'v');
}

int gcn_translate_memory(const gcn_translator_t* by, const gcn_inst_t* inst) {
    (void)inst;
    return called(by, 'm');
}

int gcn_translate_interpolation(const gcn_translator_t* by, const gcn_inst_t* inst) {
    (void)inst;
    return called(by, 'i');
}

int gcn_translate_data_share(const gcn_translator_t* by, const gcn_inst_t* inst) {
    (void)inst;
    return called(by, 'd');
}

int gcn_translate_export(const gcn_translator_t* by, const gcn_inst_t* inst) {
    (void)inst;
    return called(by, 'e');
}

/* --- What the console puts where --- */

static state_t wanted;
static uint32_t next_scalar;
static uint32_t next_vector;

static void want_scalar(uint32_t word) {
    wanted.scalar[next_scalar++] = word;
}

static void want_vector(uint32_t word) {
    wanted.vector[next_vector++] = word;
}

static void console_vertex(const gcn_start_t* start) {
    uint32_t instance = draw.numbers[1];
    uint32_t vertex = draw.numbers[0];

    if (start->vertex_register != GCN_NO_REGISTER) {
        wanted.scalar[start->vertex_register] = draw.firsts[0];
    }
    if (start->instance_register != GCN_NO_REGISTER) {
        wanted.scalar[start->instance_register] = draw.firsts[1];
    }
    /* The fetch shader's own additions */
    if (start->fetch && start->fetch->vertex_offset_sgpr >= 0) {
        vertex += wanted.scalar[start->fetch->vertex_offset_sgpr];
    }
    if (start->fetch && start->fetch->instance_offset_sgpr >= 0) {
        instance += wanted.scalar[start->fetch->instance_offset_sgpr];
    }
    want_vector(vertex);
    if (start->is_local) {
        if (start->input_count >= 1) {
            wanted.vector[1] = 0;
        }
    } else {
        if (start->input_count >= 1) {
            wanted.vector[1] = start->step_rates[0] ? instance / start->step_rates[0] : 0;
        }
        if (start->input_count >= 2) {
            wanted.vector[2] = start->step_rates[1] ? instance / start->step_rates[1] : 0;
        }
    }
    if (start->input_count >= 3) {
        wanted.vector[3] = instance;
    }
}

static uint8_t wanted_qualifiers[GCN_BARYCENTRIC_REGISTERS][2];

/* @count registers of one way to interpolate */
static void want_barycentric(const gcn_start_t* start, uint32_t bit, uint32_t attribute,
                             uint32_t count, uint8_t how, uint8_t where) {
    uint32_t i;

    for (i = 0; start->pixel_registers & bit && i < count; i++) {
        wanted_qualifiers[next_vector][0] = how;
        wanted_qualifiers[next_vector][1] = where;
        if (translator.pixel->reads_vertices) {
            wanted.vector[next_vector] = given(attribute, i);
        }
        next_vector++;
    }
}

static void want_input(const gcn_start_t* start, uint32_t bit, uint32_t word) {
    if (start->pixel_registers & bit) {
        want_vector(start->pixel_enabled & bit ? word : 0);
    }
}

static void console_pixel(const gcn_start_t* start) {
    const int is_front = (int)given(IR_ATTRIBUTE_IS_FRONT_FACE, 0);
    const uint32_t mask = given(IR_ATTRIBUTE_SAMPLE_MASK, 0);
    uint32_t coverage = 1;

    memset(wanted_qualifiers, 0, sizeof(wanted_qualifiers));
    want_barycentric(start, 0x01, 84, 2, SMOOTH, GCN_QUALIFIER_SAMPLE);
    want_barycentric(start, 0x02, 82, 2, SMOOTH, GCN_QUALIFIER_NONE);
    want_barycentric(start, 0x04, 83, 2, SMOOTH, GCN_QUALIFIER_CENTROID);
    want_barycentric(start, 0x08, 85, 3, SMOOTH, GCN_QUALIFIER_NONE);
    want_barycentric(start, 0x10, 81, 2, FLAT_ON_SCREEN, GCN_QUALIFIER_SAMPLE);
    want_barycentric(start, 0x20, 79, 2, FLAT_ON_SCREEN, GCN_QUALIFIER_NONE);
    want_barycentric(start, 0x40, 80, 2, FLAT_ON_SCREEN, GCN_QUALIFIER_CENTROID);
    if (start->pixel_registers & 0x80) {
        next_vector++;
    }
    want_input(start, 0x100, given(IR_ATTRIBUTE_PIXEL_PLACE, 0));
    want_input(start, 0x200, given(IR_ATTRIBUTE_PIXEL_PLACE, 1));
    want_input(start, 0x400, given(IR_ATTRIBUTE_PIXEL_PLACE, 2));
    want_input(start, 0x800, number_bits(1 / float_of(given(IR_ATTRIBUTE_PIXEL_PLACE, 3))));
    want_input(start, 0x1000,
               start->front_is_bits ? (uint32_t)is_front : bits_of(is_front ? 1.0f : -1.0f));
    want_input(start, 0x2000, given(IR_ATTRIBUTE_PACKED_ANCILLARY, 0));
    if (start->sample_count >= 16) {
        coverage = mask & 0xFFFF;
    } else if (start->sample_count > 1) {
        coverage = mask % (1u << start->sample_count);
    }
    want_input(start, 0x4000, given(IR_ATTRIBUTE_IS_HELPER, 0) ? 0 : coverage);
}

static void console_geometry(const gcn_start_t* start) {
    uint32_t vertices = 1;

    switch (start->primitive_type) {
    case 2: /* lines, strips of them */
    case 3:
        vertices = 2;
        break;
    case 4: /* triangles, strips, rectangles */
    case 6:
    case 17:
        vertices = 3;
        break;
    case 10: /* lines with neighbours */
    case 11:
        vertices = 4;
        break;
    case 12: /* triangles with neighbours */
    case 13:
        vertices = 6;
        break;
    default:
        break;
    }
    wanted.vector[0] = 0;
    wanted.vector[1] = vertices > 1 ? 1 : wanted.vector[1];
    wanted.vector[2] = given(IR_ATTRIBUTE_PRIMITIVE_ID, 0);
    wanted.vector[3] = vertices > 2 ? 2 : wanted.vector[3];
    wanted.vector[4] = vertices > 3 ? 3 : wanted.vector[4];
    wanted.vector[5] = vertices > 4 ? 4 : wanted.vector[5];
    wanted.vector[6] = vertices > 5 ? 5 : wanted.vector[6];
}

static void console(const gcn_start_t* start) {
    uint32_t i;

    next_scalar = 0;
    next_vector = 0;
    wanted.exec = 1;
    for (i = 0; i < start->user_data_count; i++) {
        want_scalar(draw.user_data[i]);
    }
    switch (start->start_stage) {
    case GCN_STAGE_VERTEX:
        console_vertex(start);
        break;
    case GCN_STAGE_PIXEL:
        console_pixel(start);
        break;
    case GCN_STAGE_HULL:
        want_vector(given(IR_ATTRIBUTE_PRIMITIVE_ID, 0));
        want_vector(given(IR_ATTRIBUTE_PACKED_HULL_INVOCATION, 0));
        if (start->has_off_chip) {
            want_scalar(given(IR_ATTRIBUTE_OFF_CHIP_BASE, 0));
        }
        want_scalar(given(IR_ATTRIBUTE_TESS_FACTORS_BASE, 0));
        break;
    case GCN_STAGE_DOMAIN:
        want_vector(given(IR_ATTRIBUTE_TESS_POINT_U, 0));
        want_vector(given(IR_ATTRIBUTE_TESS_POINT_V, 0));
        want_vector(0);
        want_vector(given(IR_ATTRIBUTE_PRIMITIVE_ID, 0));
        break;
    case GCN_STAGE_GEOMETRY:
        console_geometry(start);
        break;
    default:
        for (i = 0; i < 3; i++) {
            want_vector(given(IR_ATTRIBUTE_LOCAL_INVOCATION_ID, i));
            if (start->group_registers[i]) {
                want_scalar(given(IR_ATTRIBUTE_WORKGROUP_ID, i));
            }
        }
        break;
    }
}

/* --- Draws --- */

/* The registers the draw's first vertex (0) or instance (1) is in: that the GPU puts it into, and
 * that the fetch shader adds it from */
static void pick_first(gcn_start_t* start, gcn_fetch_t* fetch, uint32_t which) {
    const uint32_t number = which * 8 + next_random() % 8;
    uint32_t* const user = which ? &start->instance_register : &start->vertex_register;
    int8_t* const added = which ? &fetch->instance_offset_sgpr : &fetch->vertex_offset_sgpr;

    if (next_random() & 1) {
        *added = (int8_t)number;
        if (start->is_indirect && next_random() & 1) {
            *user = number;
        } else {
            /* The game has put it there itself */
            draw.user_data[number] = draw.firsts[which];
        }
    } else if (start->is_indirect && next_random() & 1) {
        *user = number;
    } else if (!start->is_indirect) {
        /* Nothing knows of it: there is none */
        draw.firsts[which] = 0;
    }
    /* Where the host counts from the draw's first its indices still have a direct draw's */
    draw.has_firsts[which] = !start->counts_from_draw || (!which && !start->is_indirect);
}

static void test_starts(void) {
    static gcn_pixel_stage_t pixel;
    static const uint32_t primitives[14] = {0, 1, 2, 3, 4, 5, 6, 9, 10, 11, 12, 13, 17, 21};
    uint32_t round;
    uint32_t i;

    for (round = 0; round < ROUNDS; round++) {
        gcn_start_t start_of;
        gcn_fetch_t fetch;
        state_t state;
        char what[64];
        ir_inst_t* first;

        memset(&start_of, 0, sizeof(start_of));
        memset(&fetch, 0, sizeof(fetch));
        fetch.vertex_offset_sgpr = -1;
        fetch.instance_offset_sgpr = -1;
        start_of.start_stage = round % 6;
        start_of.user_data_count = next_random() % 17;
        start_of.vertex_register = GCN_NO_REGISTER;
        start_of.instance_register = GCN_NO_REGISTER;
        for (i = 0; i < 16; i++) {
            draw.user_data[i] = interesting();
        }
        for (i = 0; i < 2; i++) {
            draw.firsts[i] = next_random() % 1000;
            draw.numbers[i] = next_random() % 5000;
            start_of.step_rates[i] = next_random() % 4;
        }
        if (start_of.start_stage == GCN_STAGE_VERTEX) {
            start_of.user_data_count = 16;
            start_of.input_count = next_random() % 4;
            start_of.is_local = next_random() % 3 == 0;
            start_of.is_indirect = next_random() & 1;
            start_of.counts_from_draw = next_random() & 1;
            pick_first(&start_of, &fetch, 0);
            pick_first(&start_of, &fetch, 1);
            start_of.fetch = &fetch;
            if (fetch.vertex_offset_sgpr < 0 && fetch.instance_offset_sgpr < 0 &&
                next_random() & 1) {
                start_of.fetch = NULL;
            }
        }
        start_of.pixel_registers = next_random() & 0x7FFF;
        start_of.pixel_enabled = next_random() & next_random() ? next_random() : 0xFFFF;
        start_of.sample_count = next_random() % 18;
        start_of.front_is_bits = next_random() & 1;
        start_of.has_off_chip = next_random() & 1;
        start_of.primitive_type = primitives[next_random() % 14];
        for (i = 0; i < 3; i++) {
            start_of.group_registers[i] = next_random() & 1;
        }

        fill(&state);
        wanted = state;
        start();
        translator.pixel = start_of.start_stage == GCN_STAGE_PIXEL ? &pixel : NULL;
        pixel.reads_vertices = next_random() & 1;
        memset(pixel.register_qualifiers, 0xAA, sizeof(pixel.register_qualifiers));
        gcn_describe_pixel(&pixel, start_of.pixel_registers);
        /* What the block has already comes behind */
        ir_make_0(translator.place, DXIL_IR_OP_Barrier);
        gcn_translate_start(&translator, block, &start_of);
        first = ir_inst_of(block->inst_list.next);
        if (first->op != DXIL_IR_OP_Prologue) {
            printf(TEST_NAME ": the program begins with %s\n", ir_op_name(first->op));
            failures++;
        }
        console(&start_of);
        strcpy(wanted.events, ">b");
        run_block(&state);
        sprintf(what, "stage %u, inputs %04x of %04x", start_of.start_stage,
                start_of.pixel_enabled & 0xFFFF, start_of.pixel_registers);
        is_same(&state, &wanted, what);
        if (start_of.start_stage == GCN_STAGE_PIXEL &&
            memcmp(pixel.register_qualifiers, wanted_qualifiers, sizeof(wanted_qualifiers))) {
            printf(TEST_NAME ": %s: other qualifiers\n", what);
            failures++;
        }
    }
}

/* An indirect draw whose fetch shader adds another register than the GPU fills */
static void test_wrong_first(void) {
    gcn_start_t start_of;
    gcn_fetch_t fetch;
    uint32_t which;

    for (which = 0; which < 2; which++) {
        memset(&start_of, 0, sizeof(start_of));
        memset(&fetch, 0, sizeof(fetch));
        start_of.start_stage = GCN_STAGE_VERTEX;
        start_of.is_indirect = 1;
        start_of.vertex_register = 2;
        start_of.instance_register = 3;
        start_of.fetch = &fetch;
        fetch.vertex_offset_sgpr = which ? 2 : 4;
        fetch.instance_offset_sgpr = which ? 4 : 3;
        start();
        is_refusing = 1;
        if (!setjmp(refused)) {
            gcn_translate_start(&translator, block, &start_of);
            printf(TEST_NAME ": the wrong first number was taken\n");
            failures++;
        }
        is_refusing = 0;
    }
}

/* --- Fetch shaders --- */

static void test_fetches(void) {
    static gcn_fetch_t fetch;
    static gcn_vertex_format_t formats[GCN_FETCH_ATTRIBUTES_MAX];
    uint32_t round;
    uint32_t i;
    uint32_t k;

    for (round = 0; round < ROUNDS; round++) {
        state_t state;
        uint32_t behind = 0;
        uint32_t one = 0;

        fetch.num_attributes = round % 40 ? next_random() % 6 : GCN_FETCH_ATTRIBUTES_MAX;
        fetch.num_ones = next_random() % 5;
        for (i = 0; i < fetch.num_ones; i++) {
            behind += next_random() % 3;
            behind = behind > fetch.num_attributes ? fetch.num_attributes : behind;
            fetch.ones[i].attributes = (uint8_t)behind;
            fetch.ones[i].vgpr = (uint8_t)(next_random() % NUM_VECTOR);
        }
        for (i = 0; i < fetch.num_attributes; i++) {
            fetch.attributes[i].dest_vgpr = (uint8_t)(next_random() % (NUM_VECTOR - 3));
            fetch.attributes[i].num_elements = (uint8_t)(next_random() % 4 + 1);
            formats[i].number_conversion = next_random() % 3;
            for (k = 0; k < 4; k++) {
                formats[i].selectors[k] =
                    (uint8_t)(next_random() % 3 ? IR_SELECT_COMPONENT + next_random() % 4
                                                : next_random() % 2 * IR_SELECT_ONE);
            }
        }
        draw.user_data[5] = 0;
        fill(&state);
        wanted = state;
        for (i = 0; i < fetch.num_attributes; i++) {
            for (; one < fetch.num_ones && fetch.ones[one].attributes == i; one++) {
                wanted.vector[fetch.ones[one].vgpr] = bits_of(1);
            }
            for (k = 0; k < fetch.attributes[i].num_elements; k++) {
                const uint32_t from = formats[i].selectors[k];
                float number = from == IR_SELECT_ONE ? 1.0f : 0.0f;

                if (from >= IR_SELECT_COMPONENT) {
                    number = converted(
                        float_of(given(IR_ATTRIBUTE_PARAMETER_0 + i, from - IR_SELECT_COMPONENT)),
                        formats[i].number_conversion);
                }
                wanted.vector[fetch.attributes[i].dest_vgpr + k] = bits_of(number);
            }
        }
        for (; one < fetch.num_ones; one++) {
            wanted.vector[fetch.ones[one].vgpr] = bits_of(1);
        }
        start();
        gcn_translate_fetch(&translator, &fetch, formats);
        run_block(&state);
        is_same(&state, &wanted, "a fetch shader");
    }
}

/* --- Code --- */

static void test_code(void) {
    static const struct {
        uint8_t category;
        char unit;
    } kinds[9] = {{GCN_CATEGORY_SCALAR_ALU, 's'},    {GCN_CATEGORY_SCALAR_MEMORY, 's'},
                  {GCN_CATEGORY_FLOW_CONTROL, 's'},  {GCN_CATEGORY_VECTOR_ALU, 'v'},
                  {GCN_CATEGORY_VECTOR_MEMORY, 'm'}, {GCN_CATEGORY_VECTOR_INTERPOLATION, 'i'},
                  {GCN_CATEGORY_DATA_SHARE, 'd'},    {GCN_CATEGORY_EXPORT, 'e'},
                  {GCN_CATEGORY_DEBUG_PROFILE, 0}};
    static gcn_inst_t insts[9];
    uint32_t round;
    uint32_t i;

    for (round = 0; round < 1000; round++) {
        const uint32_t call = next_random() % 10; /* 9: there is none */
        char units_wanted[16];
        uint32_t address = 0x100;
        uint32_t address_wanted = 0;
        uint32_t count = 0;

        memset(insts, 0, sizeof(insts));
        for (i = 0; i < 9; i++) {
            const uint32_t kind = next_random() % 9;

            insts[i].category = kinds[kind].category;
            insts[i].opcode = GCN_S_MOV_B32;
            insts[i].length = next_random() & 1 ? 4 : 8;
            address += insts[i].length;
            if (i < call && kinds[kind].unit) {
                units_wanted[count++] = kinds[kind].unit;
                address_wanted = address;
            }
        }
        if (call < 9) {
            insts[call].opcode = GCN_S_SWAPPC_B64;
        }
        start();
        unit_count = 0;
        unit_address = 0;
        gcn_begin_block(&translator, block, 0x100);
        if (gcn_translate_code(&translator, insts, 9) != call || unit_count != count ||
            memcmp(units, units_wanted, count) || unit_address != address_wanted ||
            translator.has_failed) {
            printf(TEST_NAME ": code before call %u: %.*s\n", call, (int)unit_count, units);
            failures++;
        }
    }
    insts[0].opcode = GCN_V_TRIG_PREOP_F64;
    insts[0].category = GCN_CATEGORY_VECTOR_ALU;
    gcn_translate_inst(&translator, insts);
    if (!translator.has_failed) {
        printf(TEST_NAME ": an instruction no unit knows was not noted\n");
        failures++;
    }
    translator.has_failed = 0;
}

static void test_ends(void) {
    uint32_t round;

    for (round = 0; round < 2000; round++) {
        const uint32_t condition = round & 7;
        state_t state;
        uint32_t is_taken;

        fill(&state);
        start();
        gcn_end_block(&translator, condition);
        run_block(&state);
        if (condition == GCN_COND_TRUE || condition == GCN_COND_FALSE) {
            if (block->branch_cond.value_type != IR_VALUE_NONE) {
                printf(TEST_NAME ": a condition where there is none\n");
                failures++;
            }
            continue;
        }
        /* The registers of the one lane there is */
        is_taken = condition == GCN_COND_SCC0 || condition == GCN_COND_SCC1    ? state.scc
                   : condition == GCN_COND_VCCZ || condition == GCN_COND_VCCNZ ? state.vcc[0] & 1
                                                                               : state.exec;
        is_taken ^=
            condition == GCN_COND_SCC0 || condition == GCN_COND_VCCZ || condition == GCN_COND_EXECZ;
        if (ir_value_inst(block->branch_cond)->op != DXIL_IR_OP_ConditionRef ||
            results[ir_value_inst(block->branch_cond)->definition].v[0] != is_taken) {
            printf(TEST_NAME ": condition %u is not %u\n", condition, is_taken);
            failures++;
        }
    }
}

int main(void) {
    test_starts();
    test_wrong_first();
    test_fetches();
    test_code();
    test_ends();
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("gcn_program_test: %d failed\n", failures);
        return 1;
    }
    printf("gcn_program_test: ok\n");
    return 0;
}
