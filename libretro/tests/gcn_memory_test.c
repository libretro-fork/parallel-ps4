/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What a shader does with memory, images, exports and inputs (gcn_data_share.c, gcn_memory.c,
 * gcn_export.c). Each instruction is made as code, decoded and translated, and what came of it
 * run for one lane, with registers of random contents. Every access of memory is noted with all
 * it was given; next to it, the same notes are made straight from the instruction's bits, as the
 * manual has them. The notes and all registers have to be the same. */

#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

#define TEST_NAME "gcn_memory_test"
#include "ir_lane_run.h"

/* --- Notes --- */

#define NOTE_WRITE 0xFFFF0000u /* and how many bytes, of shared memory */
#define MAX_NOTES 8
#define MAX_WORDS 32

typedef struct note {
    uint32_t op;
    uint32_t count;
    uint64_t flags;
    uint64_t words[MAX_WORDS];
} note_t;

typedef struct notes {
    note_t all[MAX_NOTES];
    uint32_t count;
} notes_t;

static notes_t made_notes;
static notes_t wanted_notes;

static note_t* add_note(notes_t* notes, uint32_t op, uint64_t flags) {
    note_t* const note = &notes->all[notes->count++];

    if (notes->count > MAX_NOTES) {
        printf("gcn_memory_test: too many accesses\n");
        exit(1);
    }
    memset(note, 0, sizeof(*note));
    note->op = op;
    note->flags = flags;
    return note;
}

static void add_word(note_t* note, uint64_t word) {
    note->words[note->count++] = word;
}

/* What the access gives that was noted as number @which */
static uint32_t given(uint32_t which, uint32_t component) {
    return (which * 4 + component + 1) * 0x9E3779B1u ^ 0x5A5A;
}

/* A byte of shared memory, the workgroup's or the GPU's */
static uint32_t shared_byte(uint32_t is_global, uint32_t address) {
    return ((address + is_global * 77u) * 0x9E3779B1u >> 13) & 0xFF;
}

static uint64_t shared_bytes(uint32_t is_global, uint32_t address, uint32_t count) {
    uint64_t value = 0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        value |= (uint64_t)shared_byte(is_global, address + i) << (i * 8);
    }
    return value;
}

static void note_write(notes_t* notes, uint32_t is_global, uint32_t address, uint32_t count,
                       uint64_t value) {
    note_t* const note = add_note(notes, NOTE_WRITE + count, is_global);

    add_word(note, address);
    add_word(note, value);
}

static uint32_t components_of(uint32_t type) {
    switch (type) {
    case IR_VALUE_NONE:
        return 0;
    case IR_VALUE_U32X2:
    case IR_VALUE_F32X2:
        return 2;
    case IR_VALUE_U32X3:
    case IR_VALUE_F32X3:
        return 3;
    case IR_VALUE_U32X4:
    case IR_VALUE_F32X4:
        return 4;
    default:
        return 1;
    }
}

static int run_other(const ir_inst_t* inst, const result_t* x, result_t* out, state_t* state) {
    const uint32_t a = (uint32_t)x[0].v[0];
    const uint32_t is_global = (uint32_t)inst->flags & 1;
    note_t* note;
    uint32_t i;
    uint32_t k;

    switch (inst->op) {
    case DXIL_IR_OP_CompositeConstructU32x3:
    case DXIL_IR_OP_CompositeConstructF32x4:
        for (i = 0; i < inst->num_args; i++) {
            out->v[i] = x[i].v[0];
        }
        return 1;
    case DXIL_IR_OP_CompositeExtractU32x3:
    case DXIL_IR_OP_CompositeExtractU32x4:
    case DXIL_IR_OP_CompositeExtractF32x4:
        out->v[0] = x[0].v[x[1].v[0]];
        return 1;
    case DXIL_IR_OP_ConvertS32S8:
        out->v[0] = (uint32_t)sign_extend(a, 8);
        return 1;
    case DXIL_IR_OP_ConvertS32S16:
        out->v[0] = (uint32_t)sign_extend(a, 16);
        return 1;
    case DXIL_IR_OP_ConvertU32U8:
        out->v[0] = a & 0xFF;
        return 1;
    case DXIL_IR_OP_ConvertU16U32:
        out->v[0] = a & 0xFFFF;
        return 1;
    case DXIL_IR_OP_ConvertU8U32:
        out->v[0] = a & 0xFF;
        return 1;
    case DXIL_IR_OP_FPSub32:
        out->v[0] = bits_of(float_of(x[0].v[0]) - float_of(x[1].v[0]));
        return 1;
    case DXIL_IR_OP_FPFma32:
        out->v[0] = bits_of(float_of(x[0].v[0]) * float_of(x[1].v[0]) + float_of(x[2].v[0]));
        return 1;
    case DXIL_IR_OP_LogicalNot:
        out->v[0] = !a;
        return 1;
    case DXIL_IR_OP_UnpackUnorm2x16:
    case DXIL_IR_OP_UnpackSnorm2x16:
    case DXIL_IR_OP_UnpackUint2x16:
    case DXIL_IR_OP_UnpackSint2x16:
        /* Told apart is enough */
        out->v[0] = (a & 0xFFFF) + inst->op * 0x10001u;
        out->v[1] = (a >> 16) + inst->op * 0x10003u;
        return 1;
    case DXIL_IR_OP_LaneId:
        out->v[0] = state->scalar[NUM_SCALAR - 1] & 63;
        return 1;
    /* The host has these at whole addresses of their size */
    case DXIL_IR_OP_LoadSharedU16:
        out->v[0] = shared_bytes(is_global, a & ~1u, 2);
        return 1;
    case DXIL_IR_OP_LoadSharedU32:
        out->v[0] = shared_bytes(is_global, a & ~3u, 4);
        return 1;
    case DXIL_IR_OP_LoadSharedU64:
        out->v[0] = shared_bytes(is_global, a & ~7u, 8);
        return 1;
    case DXIL_IR_OP_WriteSharedU16:
        note_write(&made_notes, is_global, a & ~1u, 2, x[1].v[0]);
        return 1;
    case DXIL_IR_OP_WriteSharedU32:
        note_write(&made_notes, is_global, a & ~3u, 4, x[1].v[0]);
        return 1;
    case DXIL_IR_OP_WriteSharedU64:
        note_write(&made_notes, is_global, a & ~7u, 8, x[1].v[0]);
        return 1;
    case DXIL_IR_OP_ImageHandle:
        /* The eight words: they are noted with what it is used for */
        for (i = 0; i < 4; i++) {
            out->v[i] = x[0].v[i] | x[1].v[i] << 32;
        }
        return 1;
    case DXIL_IR_OP_QuadBroadcast:
    case DXIL_IR_OP_Shuffle:
    case DXIL_IR_OP_ShuffleXor:
    case DXIL_IR_OP_ReadFirstLane:
    case DXIL_IR_OP_ReadLane:
    case DXIL_IR_OP_WriteLane:
    case DXIL_IR_OP_DataAppend:
    case DXIL_IR_OP_DataConsume:
    case DXIL_IR_OP_DeviceMemoryBarrier:
    case DXIL_IR_OP_DiscardCond:
    case DXIL_IR_OP_GetAttribute:
    case DXIL_IR_OP_SetAttribute:
        break;
    default:
        if ((inst->op < DXIL_IR_OP_SharedAtomicIAdd32 ||
             inst->op > DXIL_IR_OP_SharedAtomicCmpSwap64) &&
            (inst->op < DXIL_IR_OP_LoadBufferU8 || inst->op > DXIL_IR_OP_BufferAtomicFCmpSwap32) &&
            (inst->op < DXIL_IR_OP_ImageSampleRaw || inst->op > DXIL_IR_OP_ImageAtomicCmpSwap32)) {
            return 0;
        }
        break;
    }
    note = add_note(&made_notes, inst->op, inst->flags);
    for (i = 0; i < inst->num_args; i++) {
        const ir_value_t value = ir_arg_value(inst, i);
        const ir_inst_t* const from = ir_value_inst(value);
        const uint32_t count =
            from && from->op == DXIL_IR_OP_ImageHandle ? 4 : components_of(ir_value_type_of(value));

        for (k = 0; k < count; k++) {
            add_word(note, x[i].v[k]);
        }
    }
    for (k = 0; k < 4; k++) {
        out->v[k] = given(made_notes.count - 1, k);
    }
    if (ir_inst_result_type(inst) == IR_VALUE_U64) {
        out->v[0] |= out->v[1] << 32;
    } else if (ir_inst_result_type(inst) == IR_VALUE_U8) {
        out->v[0] &= 0xFF;
    } else if (ir_inst_result_type(inst) == IR_VALUE_U16) {
        out->v[0] &= 0xFFFF;
    }
    return 1;
}

/* For the exports: the parts that are tested elsewhere */
ir_value_t ir_convert_write(ir_place_t place, ir_value_t number, uint32_t conversion) {
    return conversion ? ir_make_2(place, DXIL_IR_OP_FPMul32, number,
                                  ir_value(IR_VALUE_F32, bits_of((float)conversion)))
                      : number;
}

int ir_export_position(ir_place_t place, uint32_t attribute, uint32_t component, ir_value_t value,
                       const uint8_t* outputs) {
    ir_make_3(
        place, DXIL_IR_OP_SetAttribute, ir_value(IR_VALUE_ATTRIBUTE, attribute), value,
        ir_value_u32(component +
                     (attribute > 12 ? 100u * outputs[(attribute - 13) * 4 + component] : 0)));
    return 1;
}

/* --- Running both --- */

static gcn_pixel_stage_t pixel;
static gcn_spilled_t spilled;
static uint16_t inputs[32];
static uint8_t qualifiers[32][2];
static uint8_t target_mask;
static uint8_t position_outputs[12];

static state_t state;
static state_t wanted;

/* Makes registers, translates @words and runs what came of it, with the notes. Gives what the
 * translator did. The reference works on wanted and wanted_notes afterwards. */
static int run_code(const uint32_t* words, gcn_inst_t* inst) {
    memset(inst, 0, sizeof(*inst));
    gcn_decode(words, words + 2, inst);
    memset(&made_notes, 0, sizeof(made_notes));
    memset(&wanted_notes, 0, sizeof(wanted_notes));
    start();
    wanted = state;
    return 1;
}

static int translate(const gcn_inst_t* inst,
                     int (*function)(const gcn_translator_t*, const gcn_inst_t*)) {
    const int is_known = function(&translator, inst);

    run_block(&state);
    return is_known;
}

static void compare(const char* name, const uint32_t* words) {
    uint32_t i;
    uint32_t k;

    is_same(&state, &wanted, name);
    if (made_notes.count != wanted_notes.count) {
        if (failures++ < 12) {
            printf("gcn_memory_test: %s: %u accesses, not %u\n", name, made_notes.count,
                   wanted_notes.count);
        }
        return;
    }
    for (i = 0; i < made_notes.count; i++) {
        const note_t* const is = &made_notes.all[i];
        const note_t* const should = &wanted_notes.all[i];

        if (is->op != should->op || is->flags != should->flags || is->count != should->count) {
            if (failures++ < 12) {
                printf("gcn_memory_test: %s (%08x %08x): %s flags %x of %u, not %s flags %x of "
                       "%u\n",
                       name, words[0], words[1],
                       is->op < DXIL_IR_OP_COUNT ? ir_op_name(is->op) : "", (unsigned)is->flags,
                       is->count, should->op < DXIL_IR_OP_COUNT ? ir_op_name(should->op) : "",
                       (unsigned)should->flags, should->count);
            }
            return;
        }
        for (k = 0; k < is->count; k++) {
            if (is->words[k] != should->words[k]) {
                if (failures++ < 12) {
                    printf("gcn_memory_test: %s (%08x %08x): operand word %u is %x, not %x\n", name,
                           words[0], words[1], k, (unsigned)is->words[k],
                           (unsigned)should->words[k]);
                }
                return;
            }
        }
    }
}

/* --- Data share --- */

typedef struct ds_atomic {
    uint32_t number;
    uint32_t op;
    uint32_t wide_op;
} ds_atomic_t;

#define ATOMIC(number, name)                                                                       \
    {number, DXIL_IR_OP_SharedAtomic##name##32, DXIL_IR_OP_SharedAtomic##name##64}
static const ds_atomic_t ds_atomics[12] = {ATOMIC(0, IAdd), ATOMIC(1, ISub), ATOMIC(3, Inc),
                                           ATOMIC(4, Dec),  ATOMIC(5, SMin), ATOMIC(6, SMax),
                                           ATOMIC(7, UMin), ATOMIC(8, UMax), ATOMIC(9, And),
                                           ATOMIC(10, Or),  ATOMIC(11, Xor), ATOMIC(16, CmpSwap)};

/* How many bytes the parts are, how many parts, and what the offsets are counted in (0: there
 * is one offset, of 16 bits) */
typedef struct ds_access {
    uint32_t number;
    uint32_t bytes;
    uint32_t parts;
    uint32_t step;
    int is_write;
    int is_signed;
} ds_access_t;

static const ds_access_t ds_accesses[] = {
    {13, 4, 1, 0, 1, 0},    {14, 4, 2, 4, 1, 0},   {15, 4, 2, 256, 1, 0}, {31, 2, 1, 0, 1, 0},
    {54, 4, 1, 0, 0, 0},    {55, 4, 2, 4, 0, 0},   {56, 4, 2, 256, 0, 0}, {57, 1, 1, 0, 0, 1},
    {58, 1, 1, 0, 0, 0},    {59, 2, 1, 0, 0, 1},   {60, 2, 1, 0, 0, 0},   {77, 8, 1, 0, 1, 0},
    {78, 8, 2, 8, 1, 0},    {79, 8, 2, 512, 1, 0}, {118, 8, 1, 0, 0, 0},  {119, 8, 2, 8, 0, 0},
    {120, 8, 2, 512, 0, 0}, {222, 4, 3, 0, 1, 0},  {223, 4, 4, 0, 1, 0},  {254, 4, 3, 0, 0, 0},
    {255, 4, 4, 0, 0, 0}};

static uint64_t vector_64(uint32_t from) {
    return wanted.vector[from] | (uint64_t)wanted.vector[from + 1] << 32;
}

static void run_ds_atomic(const ds_atomic_t* which, int is_wide, int gives, uint32_t offset,
                          uint32_t is_global, const uint32_t* registers) {
    note_t* const note = add_note(&wanted_notes, is_wide ? which->wide_op : which->op, is_global);
    const uint64_t first = is_wide ? vector_64(registers[1]) : wanted.vector[registers[1]];
    const uint64_t second = is_wide ? vector_64(registers[2]) : wanted.vector[registers[2]];

    add_word(note, wanted.vector[registers[0]] + offset);
    if (which->number == 16) {
        add_word(note, second);
        add_word(note, first);
    } else if (which->number != 3 && which->number != 4) {
        add_word(note, first);
    }
    if (gives) {
        wanted.vector[registers[3]] = given(0, 0);
        if (is_wide) {
            wanted.vector[registers[3] + 1] = given(0, 1);
        }
    }
}

static void run_ds_access(const ds_access_t* which, uint32_t offset, uint32_t is_global,
                          const uint32_t* registers) {
    const uint32_t address = wanted.vector[registers[0]];
    uint64_t values[4];
    uint32_t i;
    uint32_t to = registers[3];

    for (i = 0; i < which->parts; i++) {
        const uint32_t at =
            address + (which->step ? (offset >> (i * 8) & 0xFF) * which->step : offset + i * 4);

        if (which->is_write) {
            const uint32_t from = which->step ? registers[1 + i] : registers[1] + i;
            const uint64_t value = which->bytes == 8 ? vector_64(from) : wanted.vector[from];

            note_write(&wanted_notes, is_global, at, which->bytes,
                       which->bytes == 2 ? value & 0xFFFF : value);
        } else {
            values[i] = shared_bytes(is_global, at, which->bytes);
        }
    }
    for (i = 0; i < which->parts && !which->is_write; i++) {
        wanted.vector[to++] = which->is_signed ? (uint32_t)sign_extend(values[i], which->bytes * 8)
                                               : (uint32_t)values[i];
        if (which->bytes == 8) {
            wanted.vector[to++] = (uint32_t)(values[i] >> 32);
        }
    }
}

/* The lane DS_SWIZZLE_B32 reads: the sum of what it says for each bit */
static uint32_t swizzled(uint32_t offset, uint32_t lane) {
    if (offset & 0x8000) {
        return (lane & ~3u) + (offset >> (lane & 3) * 2 & 3);
    }
    return (lane & ~31u) +
           ((((lane & 31) & (offset & 31)) | (offset >> 5 & 31)) ^ (offset >> 10 & 31));
}

static void test_data_share(void) {
    uint32_t known = 0;
    uint32_t number;

    for (number = 0; number < 256; number++) {
        const ds_atomic_t* found_atomic = NULL;
        const ds_access_t* access = NULL;
        const int is_counter = number == 61 || number == 62;
        int round;
        size_t i;

        for (i = 0; i < 12 && number < 128; i++) {
            if (ds_atomics[i].number == (number & 31)) {
                found_atomic = &ds_atomics[i];
            }
        }
        for (i = 0; i < sizeof(ds_accesses) / sizeof(ds_accesses[0]); i++) {
            if (ds_accesses[i].number == number) {
                access = &ds_accesses[i];
            }
        }
        if (!(gcn_encoding_formats[GCN_ENC_DS].count > number &&
              gcn_encoding_formats[GCN_ENC_DS].formats[number] & GCN_FORMAT_VALID)) {
            continue;
        }
        for (round = 0; round < 1500 && failures < 12; round++) {
            const uint32_t is_global = next_random() & 1;
            const uint32_t size = access ? access->bytes : 1;
            uint32_t offset = next_random() % 4 ? next_random() & 0xFFFF : 0;
            uint32_t registers[4];
            uint32_t words[2];
            gcn_inst_t inst;
            char name[24];
            int is_known;

            sprintf(name, "DS %u", number);
            for (i = 0; i < 4; i++) {
                registers[i] = next_random() % (NUM_VECTOR - 4);
            }
            if (access && !access->step) {
                offset &= ~(size - 1);
            }
            words[0] = 0x36u << 26 | number << 18 | is_global << 17 | offset;
            words[1] = registers[0] | registers[1] << 8 | registers[2] << 16 | registers[3] << 24;
            fill(&state);
            state.vector[registers[0]] = (next_random() & 0xFFFF) * size;
            run_code(words, &inst);
            is_known = translate(&inst, gcn_translate_data_share);
            if (is_known != (found_atomic || access || is_counter || number == 53)) {
                printf("gcn_memory_test: %s is%s translated\n", name, is_known ? "" : " not");
                failures++;
                break;
            }
            if (!is_known) {
                break;
            }
            known += round == 0;
            if (access) {
                run_ds_access(access, offset, is_global, registers);
            } else if (found_atomic) {
                run_ds_atomic(found_atomic, number >> 6 & 1, number >> 5 & 1, offset, is_global,
                              registers);
            } else if (is_counter) {
                note_t* const note =
                    add_note(&wanted_notes,
                             number == 62 ? DXIL_IR_OP_DataAppend : DXIL_IR_OP_DataConsume, 0);

                add_word(note, ((wanted.m0 >> 16) + offset) >> 2);
                add_word(note, wanted.exec);
                wanted.vector[registers[3]] = given(0, 0);
            } else {
                /* Whichever way it is done: from which lane it comes */
                const uint32_t lane = wanted.scalar[NUM_SCALAR - 1] & 63;
                note_t* const made = &made_notes.all[0];
                const uint32_t from =
                    made->op == DXIL_IR_OP_QuadBroadcast ? (lane & ~3u) + (uint32_t)made->words[1]
                    : made->op == DXIL_IR_OP_ShuffleXor  ? lane ^ (uint32_t)made->words[1]
                                                         : (uint32_t)made->words[1];

                if (made_notes.count != 1 || from != swizzled(offset, lane) ||
                    made->words[0] != wanted.vector[registers[0]]) {
                    printf("gcn_memory_test: swizzle %04x of lane %u gives %u's, not %u's\n",
                           offset, lane, from, swizzled(offset, lane));
                    failures++;
                }
                wanted_notes = made_notes;
                wanted.vector[registers[3]] = given(0, 0);
            }
            compare(name, words);
        }
    }
    printf("gcn_memory_test: %u instructions on shared memory\n", known);
}

static void test_spills(void) {
    gcn_inst_t inst;
    uint32_t words[2];
    uint32_t values[8];
    int round;

    translator.pixel = &pixel;
    translator.spilled = &spilled;
    for (round = 0; round < 200 && failures < 12; round++) {
        uint32_t i;

        memset(&spilled, 0, sizeof(spilled));
        spilled.next_register = 14;
        fill(&state);
        for (i = 0; i < 16; i++) {
            /* Eight writes in some order of slots, then as many reads */
            const uint32_t slot = (i * 5 + (uint32_t)round) % 8;
            const uint32_t reg = next_random() % 14;

            words[0] = 0x36u << 26 | (i < 8 ? 13u : 54u) << 18 | slot * 768;
            words[1] = i < 8 ? reg << 8 : reg << 24;
            if (i < 8) {
                values[slot] = state.vector[reg];
            }
            run_code(words, &inst);
            translate(&inst, gcn_translate_data_share);
            if (i >= 8 && state.vector[reg] != values[slot]) {
                printf("gcn_memory_test: a spilled register came back another\n");
                failures++;
            }
        }
    }
    words[0] = 0x36u << 26 | 13u << 18 | 4;
    words[1] = 0;
    gcn_decode(words, words + 2, &inst);
    is_refusing = 1;
    if (!setjmp(refused)) {
        gcn_translate_data_share(&translator, &inst);
        printf("gcn_memory_test: a part of a register was spilled\n");
        failures++;
    }
    is_refusing = 0;
    translator.pixel = NULL;
    translator.spilled = NULL;
}

/* --- Buffers --- */

typedef struct memory_op {
    uint32_t number; /* the opcode */
    uint32_t op;
    uint32_t words; /* registers of data */
    uint32_t kind;
} memory_op_t;

enum { LOAD, LOAD_SIGNED, LOAD_FORMAT, STORE, STORE_FORMAT, CHANGE, CHANGE_WIDE, COMPARE, COUNT };

static const memory_op_t mubuf_ops[] = {{0, DXIL_IR_OP_LoadBufferFormatF32, 1, LOAD_FORMAT},
                                        {1, DXIL_IR_OP_LoadBufferFormatF32, 2, LOAD_FORMAT},
                                        {2, DXIL_IR_OP_LoadBufferFormatF32, 3, LOAD_FORMAT},
                                        {3, DXIL_IR_OP_LoadBufferFormatF32, 4, LOAD_FORMAT},
                                        {4, DXIL_IR_OP_StoreBufferFormatF32, 1, STORE_FORMAT},
                                        {5, DXIL_IR_OP_StoreBufferFormatF32, 2, STORE_FORMAT},
                                        {6, DXIL_IR_OP_StoreBufferFormatF32, 3, STORE_FORMAT},
                                        {7, DXIL_IR_OP_StoreBufferFormatF32, 4, STORE_FORMAT},
                                        {8, DXIL_IR_OP_LoadBufferU8, 1, LOAD},
                                        {9, DXIL_IR_OP_LoadBufferU8, 1, LOAD_SIGNED},
                                        {10, DXIL_IR_OP_LoadBufferU16, 1, LOAD},
                                        {11, DXIL_IR_OP_LoadBufferU16, 1, LOAD_SIGNED},
                                        {12, DXIL_IR_OP_LoadBufferU32, 1, LOAD},
                                        {13, DXIL_IR_OP_LoadBufferU32x2, 2, LOAD},
                                        {14, DXIL_IR_OP_LoadBufferU32x4, 4, LOAD},
                                        {15, DXIL_IR_OP_LoadBufferU32x3, 3, LOAD},
                                        {24, DXIL_IR_OP_StoreBufferU8, 1, STORE},
                                        {26, DXIL_IR_OP_StoreBufferU16, 1, STORE},
                                        {28, DXIL_IR_OP_StoreBufferU32, 1, STORE},
                                        {29, DXIL_IR_OP_StoreBufferU32x2, 2, STORE},
                                        {30, DXIL_IR_OP_StoreBufferU32x4, 4, STORE},
                                        {31, DXIL_IR_OP_StoreBufferU32x3, 3, STORE},
                                        {48, DXIL_IR_OP_BufferAtomicSwap32, 1, CHANGE},
                                        {49, DXIL_IR_OP_BufferAtomicCmpSwap32, 2, COMPARE},
                                        {50, DXIL_IR_OP_BufferAtomicIAdd32, 1, CHANGE},
                                        {51, DXIL_IR_OP_BufferAtomicISub32, 1, CHANGE},
                                        {53, DXIL_IR_OP_BufferAtomicSMin32, 1, CHANGE},
                                        {54, DXIL_IR_OP_BufferAtomicUMin32, 1, CHANGE},
                                        {55, DXIL_IR_OP_BufferAtomicSMax32, 1, CHANGE},
                                        {56, DXIL_IR_OP_BufferAtomicUMax32, 1, CHANGE},
                                        {57, DXIL_IR_OP_BufferAtomicAnd32, 1, CHANGE},
                                        {58, DXIL_IR_OP_BufferAtomicOr32, 1, CHANGE},
                                        {59, DXIL_IR_OP_BufferAtomicXor32, 1, CHANGE},
                                        {60, DXIL_IR_OP_BufferAtomicInc32, 0, COUNT},
                                        {61, DXIL_IR_OP_BufferAtomicDec32, 0, COUNT},
                                        {62, DXIL_IR_OP_BufferAtomicFCmpSwap32, 2, COMPARE},
                                        {63, DXIL_IR_OP_BufferAtomicFMin32, 1, CHANGE},
                                        {64, DXIL_IR_OP_BufferAtomicFMax32, 1, CHANGE},
                                        {82, DXIL_IR_OP_BufferAtomicIAdd64, 2, CHANGE_WIDE},
                                        {85, DXIL_IR_OP_BufferAtomicSMin64, 2, CHANGE_WIDE},
                                        {86, DXIL_IR_OP_BufferAtomicUMin64, 2, CHANGE_WIDE},
                                        {87, DXIL_IR_OP_BufferAtomicSMax64, 2, CHANGE_WIDE},
                                        {88, DXIL_IR_OP_BufferAtomicUMax64, 2, CHANGE_WIDE}};

static const memory_op_t* find_op(const memory_op_t* ops, size_t count, uint32_t number) {
    size_t i;

    for (i = 0; i < count; i++) {
        if (ops[i].number == number) {
            return &ops[i];
        }
    }
    return NULL;
}

static void run_buffer(const memory_op_t* which, const uint32_t* words, int is_typed) {
    const uint32_t has_offset = words[0] >> 12 & 1;
    const uint32_t has_index = words[0] >> 13 & 1;
    const uint32_t is_coherent = words[0] >> 14 & 1;
    const uint32_t address = words[1] & 0xFF;
    const uint32_t data = words[1] >> 8 & 0xFF;
    const uint32_t sharp = (words[1] >> 16 & 31) * 4;
    uint64_t flags = has_index | has_offset << 1 | (words[0] & 0xFFF) << 2 |
                     (words[1] >> 22 & 1) << 14 | is_coherent << 15;
    note_t* note;
    uint32_t i;

    if (which->kind == LOAD_FORMAT || which->kind == STORE_FORMAT) {
        flags |= 1u << 16;
        if (is_typed) {
            flags |= (words[0] >> 19 & 15) << 17 | (words[0] >> 23 & 7) << 21;
        }
    }
    note = add_note(&wanted_notes, which->op, flags);
    for (i = 0; i < 4; i++) {
        add_word(note, wanted.scalar[sharp + i]);
    }
    add_word(note, has_index ? wanted.vector[address] : 0);
    add_word(note, has_offset ? wanted.vector[address + has_index] : 0);
    add_word(note, read_32(&wanted, words[1] >> 24, 0));
    switch (which->kind) {
    case LOAD:
    case LOAD_SIGNED:
    case LOAD_FORMAT:
        for (i = 0; i < which->words; i++) {
            const uint32_t bits = which->op == DXIL_IR_OP_LoadBufferU8    ? 8
                                  : which->op == DXIL_IR_OP_LoadBufferU16 ? 16
                                                                          : 32;
            const uint32_t value = given(0, i);

            wanted.vector[data + i] = bits == 32 ? value
                                      : which->kind == LOAD_SIGNED
                                          ? (uint32_t)sign_extend(value, bits)
                                          : value & ((1u << bits) - 1);
        }
        break;
    case STORE:
        for (i = 0; i < which->words; i++) {
            add_word(note, which->op == DXIL_IR_OP_StoreBufferU8    ? wanted.vector[data] & 0xFF
                           : which->op == DXIL_IR_OP_StoreBufferU16 ? wanted.vector[data] & 0xFFFF
                                                                    : wanted.vector[data + i]);
        }
        break;
    case STORE_FORMAT:
        for (i = 0; i < 4; i++) {
            add_word(note, i < which->words ? wanted.vector[data + i] : 0);
        }
        break;
    case CHANGE_WIDE:
        add_word(note, vector_64(data));
        if (is_coherent) {
            wanted.vector[data] = given(0, 0);
            wanted.vector[data + 1] = given(0, 1);
        }
        break;
    default:
        for (i = 0; i < which->words; i++) {
            add_word(note, wanted.vector[data + i]);
        }
        if (is_coherent) {
            wanted.vector[data] = given(0, 0);
        }
        break;
    }
}

static void test_buffers(void) {
    uint32_t known = 0;
    uint32_t number;

    /* MTBUF's eight behind MUBUF's 128 */
    for (number = 0; number < 136; number++) {
        const int is_typed = number >= 128;
        const uint32_t encoding = is_typed ? GCN_ENC_MTBUF : GCN_ENC_MUBUF;
        const uint32_t own = is_typed ? number - 128 : number;
        const memory_op_t* const which =
            find_op(mubuf_ops, sizeof(mubuf_ops) / sizeof(mubuf_ops[0]), own);
        const int is_barrier = number == 112 || number == 113;
        int round;

        if (!(gcn_encoding_formats[encoding].count > own &&
              gcn_encoding_formats[encoding].formats[own] & GCN_FORMAT_VALID)) {
            continue;
        }
        for (round = 0; round < 1000 && failures < 12; round++) {
            static const uint8_t offsets[5] = {128, 129, 192, 193, 124};
            uint32_t words[2];
            gcn_inst_t inst;
            char name[24];
            int is_known;

            sprintf(name, "%s %u", is_typed ? "MTBUF" : "MUBUF", own);
            words[0] = is_typed ? 0x3Au << 26 | (next_random() & 0x7F) << 19 | own << 16
                                : 0x38u << 26 | own << 18;
            words[0] |= next_random() & 0x7FFF;
            words[1] =
                next_random() % 20 | next_random() % 20 << 8 | next_random() % 25 << 16 |
                (next_random() & 1) << 22 |
                (uint32_t)(next_random() % 2 ? next_random() % 24 : offsets[next_random() % 5])
                    << 24;
            fill(&state);
            run_code(words, &inst);
            is_known = translate(&inst, gcn_translate_memory);
            if (is_known != (which || is_barrier)) {
                printf("gcn_memory_test: %s is%s translated\n", name, is_known ? "" : " not");
                failures++;
                break;
            }
            if (!is_known) {
                break;
            }
            known += round == 0;
            if (is_barrier) {
                add_note(&wanted_notes, DXIL_IR_OP_DeviceMemoryBarrier, 0);
            } else {
                run_buffer(which, words, is_typed);
            }
            compare(name, words);
        }
    }
    printf("gcn_memory_test: %u instructions on buffers\n", known);
}

/* --- Images --- */

static const memory_op_t image_atomic_ops[] = {{15, DXIL_IR_OP_ImageAtomicExchange32, 1, CHANGE},
                                               {16, DXIL_IR_OP_ImageAtomicCmpSwap32, 2, COMPARE},
                                               {17, DXIL_IR_OP_ImageAtomicIAdd32, 1, CHANGE},
                                               {18, DXIL_IR_OP_ImageAtomicIAdd32, 1, CHANGE},
                                               {20, DXIL_IR_OP_ImageAtomicSMin32, 1, CHANGE},
                                               {21, DXIL_IR_OP_ImageAtomicUMin32, 1, CHANGE},
                                               {22, DXIL_IR_OP_ImageAtomicSMax32, 1, CHANGE},
                                               {23, DXIL_IR_OP_ImageAtomicUMax32, 1, CHANGE},
                                               {24, DXIL_IR_OP_ImageAtomicAnd32, 1, CHANGE},
                                               {25, DXIL_IR_OP_ImageAtomicOr32, 1, CHANGE},
                                               {26, DXIL_IR_OP_ImageAtomicXor32, 1, CHANGE},
                                               {27, DXIL_IR_OP_ImageAtomicInc32, 1, CHANGE},
                                               {28, DXIL_IR_OP_ImageAtomicDec32, 1, CHANGE},
                                               {30, DXIL_IR_OP_ImageAtomicFMin32, 1, CHANGE},
                                               {31, DXIL_IR_OP_ImageAtomicFMax32, 1, CHANGE}};

/* What the names of the samples and gathers say, by opcode from 32 on: the letters behind
 * IMAGE_SAMPLE_ or IMAGE_GATHER4_. NULL: not translated. */
static const char* const sample_names[] = {
    /*  32 */ "",   NULL, "D",  NULL, "L",   "B",   NULL, "LZ",
    /*  40 */ "C",  NULL, NULL, NULL, "CL",  "CB",  NULL, "CLZ",
    /*  48 */ "O",  NULL, "DO", NULL, "LO",  "BO",  NULL, "LZO",
    /*  56 */ "CO", NULL, NULL, NULL, "CLO", "CBO", NULL, "CLZO",
    /*  64 */ "",   NULL, NULL, NULL, "L",   NULL,  NULL, "LZ",
    /*  72 */ "C",  NULL, NULL, NULL, "CL",  NULL,  NULL, "CLZ",
    /*  80 */ "O",  NULL, NULL, NULL, "LO",  NULL,  NULL, "LZO",
    /*  88 */ "CO", NULL, NULL, NULL, "CLO", NULL,  NULL, "CLZO",
    /*  96 */ "",   NULL, NULL, NULL, NULL,  NULL,  NULL, NULL,
    /* 104 */ "D"};

static void add_handle(note_t* note, const uint32_t* words) {
    const uint32_t sharp = (words[1] >> 16 & 31) * 4;
    uint32_t i;

    for (i = 0; i < 4; i++) {
        add_word(note, wanted.scalar[sharp + i] |
                           (words[0] >> 15 & 1 ? 0 : (uint64_t)wanted.scalar[sharp + 4 + i] << 32));
    }
}

static void run_image(uint32_t number, const uint32_t* words) {
    const uint32_t mask = words[0] >> 8 & 15;
    const uint32_t address = words[1] & 0xFF;
    uint32_t data = words[1] >> 8 & 0xFF;
    const memory_op_t* const change =
        find_op(image_atomic_ops, sizeof(image_atomic_ops) / sizeof(image_atomic_ops[0]), number);
    uint64_t flags = (words[0] >> 14 & 1) << 9 | (words[0] >> 15 & 1) << 12;
    note_t* note;
    uint32_t i;

    if (change || number == 14 || number < 10) {
        flags |= number == 1 || number == 9 ? 1u << 4 : 0;
        note = add_note(&wanted_notes,
                        change         ? change->op
                        : number == 14 ? DXIL_IR_OP_ImageQueryDimensions
                        : number < 2   ? DXIL_IR_OP_ImageRead
                                       : DXIL_IR_OP_ImageWrite,
                        flags);
        add_handle(note, words);
        for (i = 0; i < (number == 14 ? 1u : 4u); i++) {
            add_word(note, wanted.vector[address + i]);
        }
        if (change) {
            add_word(note, number == 18 ? 0u - wanted.vector[data] : wanted.vector[data]);
            if (change->kind == COMPARE) {
                add_word(note, wanted.vector[data + 1]);
            }
            if (words[0] >> 13 & 1) {
                wanted.vector[data] = given(0, 0);
            }
            return;
        }
        if (number == 14) {
            add_word(note, mask >> 3);
        }
        for (i = 0; i < 4; i++) {
            if (number == 8 || number == 9) {
                add_word(note, mask >> i & 1 ? wanted.vector[data++] : 0);
            } else if (mask >> i & 1) {
                wanted.vector[data++] = given(0, i);
            }
        }
        return;
    }
    {
        const char* const name = sample_names[number - 32];
        const int is_gather = number >= 64 && number < 96;
        const int compares = name[0] == 'C';
        const int is_level = number == 96;
        const uint32_t sampler = (words[1] >> 21 & 31) * 4;
        uint32_t count = 4;

        flags |= compares | (words[0] >> 12 & 1) << 10;
        flags |= is_level ? 1u << 13 : 0;
        count += (uint32_t)compares;
        if (strchr(name, 'B')) {
            flags |= 1u << 1;
            count++;
        }
        if (strstr(name, "LZ")) {
            flags |= 1u << 3;
        } else if (strchr(name, 'L')) {
            flags |= 1u << 4;
        }
        if (strchr(name, 'O')) {
            flags |= 1u << 5;
            count++;
        }
        if (strchr(name, 'D')) {
            flags |= 1u << 8;
            count += 6;
        }
        if (is_gather) {
            flags |= 1u << 11 | (mask == 8 ? 3u : mask >> 1) << 6;
        }
        note = add_note(&wanted_notes, DXIL_IR_OP_ImageSampleRaw, flags);
        add_handle(note, words);
        for (i = 0; i < 4; i++) {
            add_word(note, wanted.scalar[sampler + i]);
        }
        for (i = 0; i < 13; i++) {
            add_word(note, i < count ? wanted.vector[address + i] : 0);
        }
        for (i = 0; i < 4; i++) {
            if (is_gather) {
                wanted.vector[data++] = given(0, i);
            } else if (mask >> i & 1 && !(is_level && i > 1)) {
                wanted.vector[data++] = compares ? i == 3 ? 0x3F800000u : given(0, 0) : given(0, i);
            }
        }
    }
}

static void test_images(void) {
    uint32_t known = 0;
    uint32_t number;

    for (number = 0; number < 128; number++) {
        const int is_sample = number >= 32 && number <= 104 && sample_names[number - 32];
        const int is_translated =
            is_sample || number < 2 || number == 8 || number == 9 || number == 14 ||
            find_op(image_atomic_ops, sizeof(image_atomic_ops) / sizeof(image_atomic_ops[0]),
                    number);
        int round;

        if (!(gcn_encoding_formats[GCN_ENC_MIMG].count > number &&
              gcn_encoding_formats[GCN_ENC_MIMG].formats[number] & GCN_FORMAT_VALID)) {
            continue;
        }
        for (round = 0; round < 1000 && failures < 12; round++) {
            const int is_gather = number >= 64 && number < 96;
            uint32_t mask = next_random() & 15;
            uint32_t words[2];
            gcn_inst_t inst;
            char name[24];
            int is_known;

            sprintf(name, "MIMG %u", number);
            if (is_gather) {
                mask = 1u << (is_sample && sample_names[number - 32][0] == 'C' ? 0
                                                                               : next_random() % 4);
            }
            words[0] = 0x3Cu << 26 | number << 18 | (next_random() & 0xF000) | mask << 8;
            words[1] = next_random() % 11 | next_random() % 20 << 8 | next_random() % 24 << 16 |
                       next_random() % 25 << 21;
            fill(&state);
            run_code(words, &inst);
            is_known = translate(&inst, gcn_translate_memory);
            if (is_known != is_translated) {
                printf("gcn_memory_test: %s is%s translated\n", name, is_known ? "" : " not");
                failures++;
                break;
            }
            if (!is_known) {
                break;
            }
            known += round == 0;
            run_image(number, words);
            compare(name, words);
        }
    }
    printf("gcn_memory_test: %u instructions on images\n", known);
}

/* --- Exports and inputs --- */

/* What the harness makes of a half in a format, as run_other has it */
static uint32_t half_value(uint32_t format, uint32_t word, uint32_t which) {
    static const uint32_t ops[4] = {DXIL_IR_OP_UnpackUnorm2x16, DXIL_IR_OP_UnpackSnorm2x16,
                                    DXIL_IR_OP_UnpackUint2x16, DXIL_IR_OP_UnpackSint2x16};
    const uint32_t half = which ? word >> 16 : word & 0xFFFF;

    return format == 4 ? bits_of_half(half)
                       : half + ops[format - 5] * (which ? 0x10003u : 0x10001u);
}

/* The components of a pixel shader's export, and which there are */
static uint32_t exported(const uint32_t* words, uint32_t format, uint32_t mask, uint32_t* values) {
    uint32_t has = 0;
    uint32_t i;

    for (i = 0; i < 4; i++) {
        if (words[0] >> 10 & 1) {
            if (mask >> (i & 2) & 1) {
                values[i] =
                    half_value(format, wanted.vector[words[1] >> (i / 2 * 8) & 0xFF], i & 1);
                has |= 1u << i;
            }
        } else if (mask >> i & 1 &&
                   (format == 9 || i == 0 || (format == 2 && i == 1) || (format == 3 && i == 3))) {
            values[i] = wanted.vector[words[1] >> (i * 8) & 0xFF];
            has |= 1u << i;
        }
    }
    return has;
}

static void want_attribute(uint32_t attribute, uint32_t value, uint32_t component) {
    note_t* const note = add_note(&wanted_notes, DXIL_IR_OP_SetAttribute, 0);

    add_word(note, attribute);
    add_word(note, value);
    add_word(note, component);
}

static void run_export(const uint32_t* words, int is_pixel) {
    const uint32_t target = words[0] >> 4 & 63;
    const uint32_t mask = words[0] & 15;
    uint32_t values[4];
    uint32_t has;
    uint32_t i;

    if (is_pixel && words[0] >> 12 & 1) {
        add_word(add_note(&wanted_notes, DXIL_IR_OP_DiscardCond, 0), !wanted.exec);
    }
    if (is_pixel && target < 8) {
        const gcn_color_target_t* const color =
            &pixel.targets[target == 1 && pixel.has_dual_source ? 0 : target];

        if (!color->export_format || !mask) {
            return;
        }
        has = exported(words, color->export_format, mask, values);
        for (i = 0; i < 4; i++) {
            const uint32_t from = color->component_from[i];
            uint32_t value;

            if (!(has >> from & 1)) {
                continue;
            }
            value = values[from];
            if (color->number_conversion) {
                value = bits_of(float_of(value) * (float)color->number_conversion);
            }
            if (color->rounds_up) {
                value = bits_of(float_of(value) - 1.f / 127500.f);
            }
            want_attribute(target, value, i);
        }
    } else if (is_pixel && target == 8) {
        static const uint32_t attributes[4] = {8, 94, 95, 9};

        if (!mask) {
            return;
        }
        has = exported(words, pixel.depth_format,
                       words[0] >> 10 & 1 ? mask : mask & pixel.depth_mask, values);
        for (i = 0; i < 4; i++) {
            if (has >> i & 1 && !(i == 3 && words[0] >> 10 & 1)) {
                want_attribute(attributes[i], values[i], 0);
            }
        }
    } else {
        for (i = 0; i < 4; i++) {
            if (mask >> i & 1) {
                const uint32_t output =
                    target > 12 && target < 16 ? position_outputs[(target - 13) * 4 + i] : 1000;

                if (output == 0 || (translator.is_before_tessellation &&
                                    (output == 1 || output == 5 || output == 6))) {
                    continue;
                }
                want_attribute(target, wanted.vector[words[1] >> (i * 8) & 0xFF],
                               i + (output == 1000 ? 0 : output * 100));
            }
        }
    }
}

static void test_exports(void) {
    int round;

    for (round = 0; round < 60000 && failures < 12; round++) {
        static const uint8_t vertex_targets[6] = {12, 13, 14, 15, 32, 63};
        const int is_pixel = (int)(next_random() & 1);
        const int is_compressed = is_pixel && next_random() & 1;
        uint32_t target = is_pixel ? next_random() % 9 : vertex_targets[next_random() % 6];
        uint32_t words[2];
        gcn_inst_t inst;
        uint32_t i;
        uint32_t k;

        /* A format of the kind the export is; and no floats where they are worked with, as what
         * is made of one that is no number can differ */
        for (i = 0; i < 8; i++) {
            static const uint8_t whole[5] = {0, 1, 2, 3, 9};

            pixel.targets[i].export_format =
                (uint8_t)(is_compressed ? 4 + next_random() % 5 : whole[next_random() % 5]);
            pixel.targets[i].number_conversion = (uint8_t)(next_random() % 7);
            pixel.targets[i].rounds_up = next_random() & 1;
            for (k = 0; k < 4; k++) {
                pixel.targets[i].component_from[k] = (uint8_t)(next_random() & 3);
            }
        }
        pixel.depth_format = is_compressed ? 4 + next_random() % 5 : 1 + next_random() % 3;
        pixel.depth_mask = next_random() & 15;
        pixel.has_dual_source = (int)(next_random() & 1);
        for (i = 0; i < 12; i++) {
            position_outputs[i] = (uint8_t)(next_random() % 23);
        }
        words[0] = 0x3Eu << 26 | (is_pixel ? next_random() & 0x1800 : 0) |
                   (uint32_t)is_compressed << 10 | target << 4 | (next_random() & 15);
        words[1] = 0;
        for (i = 0; i < 4; i++) {
            words[1] |= next_random() % NUM_VECTOR << (i * 8);
        }
        fill(&state);
        for (i = 0; i < NUM_VECTOR; i++) {
            state.vector[i] = is_compressed ? next_random() & 0x3FFF3FFF
                                            : bits_of((float)(next_random() % 5000) / 64.0f);
        }
        translator.pixel = is_pixel ? &pixel : NULL;
        translator.position_outputs = position_outputs;
        translator.is_before_tessellation = !is_pixel && next_random() & 1;
        pixel.target_mask = &target_mask;
        target_mask = 0;
        run_code(words, &inst);
        translate(&inst, gcn_translate_export);
        run_export(words, is_pixel);
        compare("EXP", words);
        if (target_mask != (is_pixel && target < 8 ? 1u << target : 0)) {
            printf("gcn_memory_test: targets %x for %u\n", target_mask, target);
            failures++;
        }
    }
    translator.pixel = NULL;
    translator.is_before_tessellation = 0;
}

static uint32_t want_input(uint32_t input, uint32_t component, uint32_t vertex) {
    note_t* const note = add_note(&wanted_notes, DXIL_IR_OP_GetAttribute, 0);

    add_word(note, 32 + input);
    add_word(note, component);
    add_word(note, vertex);
    return 0;
}

/* What input_value gives by its operands is not known before its place among the notes is: both
 * runs are compared by the vertices read, and the result by working it out from what was given */
static float vertex_value(uint32_t vertex) {
    uint32_t i;

    for (i = 0; i < made_notes.count; i++) {
        if (made_notes.all[i].words[2] == vertex) {
            return float_of(given(i, 0));
        }
    }
    failures++;
    printf("gcn_memory_test: vertex %u is not read\n", vertex);
    return 0;
}

static void test_inputs(void) {
    static const float defaults[4][4] = {{0, 0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1, 0}, {1, 1, 1, 1}};
    int round;

    translator.pixel = &pixel;
    pixel.inputs = inputs;
    pixel.input_qualifiers = qualifiers;
    for (round = 0; round < 60000 && failures < 12; round++) {
        const uint32_t number = next_random() % 3;
        const uint32_t input = next_random() % 32;
        const uint32_t component = next_random() & 3;
        const uint32_t from = number == 2 ? next_random() % 3 : next_random() % 16;
        const uint32_t to = next_random() % NUM_VECTOR;
        const uint32_t bits = next_random() & 0x1FF;
        const int is_default = bits >> 5 & 1;
        const int is_flat = bits >> 6 & 1;
        uint8_t primary = 0;
        uint8_t second = 0;
        uint32_t words[2];
        gcn_inst_t inst;

        pixel.is_by_hand = (int)(next_random() & 1);
        pixel.reads_vertices = (int)(next_random() & 1);
        if ((number == 1 && is_flat) ||
            (number == 2 && !is_flat && !is_default && from != 2 && !pixel.reads_vertices)) {
            continue; /* the emulator stops at these */
        }
        inputs[input] = (uint16_t)bits;
        pixel.register_qualifiers[from][0] = (uint8_t)(1 + next_random() % 2);
        pixel.register_qualifiers[from][1] = (uint8_t)(next_random() % 7);
        memset(qualifiers, 0, sizeof(qualifiers));
        words[0] = 0x32u << 26 | to << 18 | number << 16 | input << 10 | component << 8 | from;
        words[1] = 0;
        fill(&state);
        state.vector[to] = bits_of((float)(next_random() % 5000) / 64.0f);
        state.vector[from] = bits_of((float)(next_random() % 5000) / 64.0f);
        run_code(words, &inst);
        translate(&inst, gcn_translate_interpolation);
        if (number < 2 && is_default && !is_flat) {
            if (number == 1) {
                wanted.vector[to] = bits_of(defaults[bits >> 7][component]);
            }
        } else if (number < 2 && !pixel.is_by_hand) {
            if (number == 1) {
                want_input(input, component, 0);
                wanted.vector[to] = given(0, 0);
                primary = pixel.register_qualifiers[from][0];
                second = pixel.register_qualifiers[from][1];
            }
        } else if (number < 2) {
            const float first = vertex_value(0);
            const float start_at = number ? float_of(wanted.vector[to]) : first;

            wanted.vector[to] = bits_of(
                (vertex_value(number + 1) - first) * float_of(wanted.vector[from]) + start_at);
            want_input(input, component, 0);
            want_input(input, component, number + 1);
            primary = number ? GCN_QUALIFIER_PER_VERTEX : 0;
        } else if (is_default && !is_flat) {
            wanted.vector[to] = from == 2 ? bits_of(defaults[bits >> 7][component]) : 0;
        } else if (!pixel.reads_vertices) {
            want_input(input, component, 0);
            wanted.vector[to] = given(0, 0);
            primary = GCN_QUALIFIER_FLAT;
        } else {
            const uint32_t vertex = from == 2 ? 0 : from + 1;

            want_input(input, component, vertex);
            wanted.vector[to] = given(0, 0);
            if (from != 2 && !(is_default && is_flat)) {
                want_input(input, component, 0);
                wanted.vector[to] = bits_of(float_of(given(0, 0)) - float_of(given(1, 0)));
            }
            primary = GCN_QUALIFIER_PER_VERTEX;
        }
        compare("VINTRP", words);
        if (qualifiers[input][0] != primary || qualifiers[input][1] != second) {
            printf("gcn_memory_test: input %u is interpolated as %u, %u and not %u, %u\n", input,
                   qualifiers[input][0], qualifiers[input][1], primary, second);
            failures++;
        }
    }
    translator.pixel = NULL;
}

int main(void) {
    test_data_share();
    test_spills();
    test_buffers();
    test_images();
    test_exports();
    test_inputs();
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("gcn_memory_test: %d failed\n", failures);
        return 1;
    }
    printf("gcn_memory_test: ok\n");
    return 0;
}
