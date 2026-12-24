/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The console's hull and domain shaders exchange everything in the memory of a workgroup, which
 * holds many patches:
 *     what the hull shader reads: the control points of patch 0, of patch 1, ...
 *     the control points it writes: those of patch 0, of patch 1, ...
 *     what it writes for each patch: of patch 0, of patch 1, ...
 * A hull shader that leaves its control points as they are has them where it reads them
 * (passthrough), and the part in the middle is not there.
 *
 * The shaders work the addresses out themselves, with sizes the driver gives in a buffer of
 * constants (the numbers of enum tess_constant). About so:
 *     read:      patch * input stride * points + point * input stride + attribute * 16 + ...
 *     written:   patches * input stride * points
 *                + patch * output size + point * output stride + attribute * 16 + ...
 *     per patch: patches * input stride * points + patches * output size
 *                + patch * size per patch + attribute * 16 + ...
 * but as the compiler liked it, so there is no pattern to match. What tells the parts from each
 * other is which constants went into an address: "patches", or the ready sums the driver has
 * too (where the part written begins, and that of the patches), skip a part each.
 *
 * A host's shader only sees its own patch. So the patch's number becomes 0 (the translator's
 * and this file's doing), and so does what skips a part: what is left counts within the patch,
 * and dividing that by the stride gives the point, the rest the attribute. A point written is
 * always the thread's own.
 *
 * The tessellation factors go to a buffer of their own, whose offset the hardware gives. */

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

/* TessellationDataConstantBuffer's words */
enum tess_constant {
    TESS_INPUT_STRIDE,
    TESS_OUTPUT_STRIDE,
    TESS_PATCH_COUNT,
    TESS_OUTPUT_BASE,
    TESS_PATCH_SIZE,
    TESS_PATCH_BASE,
    TESS_OUTPUT_SIZE,
    TESS_OFF_CHIP_THRESHOLD,
    TESS_FIRST_EDGE_FACTOR,
    TESS_CONSTANT_COUNT
};

/* The parts of the memory: how many of them an address skips */
enum tess_region { REGION_INPUT, REGION_OUTPUT, REGION_PATCH };

#define TOO_MANY_REGIONS "An address past the parts of the tessellation's memory"

static int is_shared_access(const ir_inst_t* inst) {
    return inst->op == DXIL_IR_OP_LoadSharedU32 || inst->op == DXIL_IR_OP_LoadSharedU64 ||
           inst->op == DXIL_IR_OP_WriteSharedU32 || inst->op == DXIL_IR_OP_WriteSharedU64;
}

static int is_constant(const ir_arg_t* arg, uint32_t number) {
    return arg->value_type == IR_VALUE_U32 && arg->value_bits == number;
}

/* The operand @index of the operand's instruction, if that is a @op */
static const ir_arg_t* operand_of(const ir_arg_t* arg, uint32_t op, uint32_t index) {
    const ir_inst_t* const inst = arg ? ir_arg_inst(arg) : NULL;

    return inst && inst->op == op ? &inst->args[index] : NULL;
}

/* --- The driver's constants --- */

/* Where the V# is that a read of a constant buffer goes through. 0 if that is not where the
 * driver puts the tessellation's. */
static int find_sharp(const ir_inst_t* read, ir_tess_sharp_t* sharp) {
    const ir_arg_t* const word = operand_of(&read->args[0], DXIL_IR_OP_CompositeConstructU32x4, 0);
    const ir_arg_t* reg = operand_of(word, DXIL_IR_OP_GetUserData, 0);
    const ir_arg_t* offset;

    if (reg) {
        sharp->pointer_register = IR_TESS_NO_POINTER;
        sharp->word_offset = (uint32_t)reg->value_bits;
        return 1;
    }
    offset = operand_of(word, DXIL_IR_OP_ReadConst, 1);
    reg = operand_of(operand_of(operand_of(word, DXIL_IR_OP_ReadConst, 0),
                                DXIL_IR_OP_CompositeConstructU32x2, 0),
                     DXIL_IR_OP_GetUserData, 0);
    if (!reg || offset->value_type != IR_VALUE_U32) {
        return 0;
    }
    sharp->pointer_register = (uint32_t)reg->value_bits;
    sharp->word_offset = (uint32_t)offset->value_bits;
    return 1;
}

/* The nearest read of such a constant that @address is worked out with */
static int find_sharp_of_address(ir_inst_pool_t* pool, ir_inst_t* address, ir_tess_sharp_t* sharp) {
    const uint32_t mark = ir_inst_pool_new_mark(pool);
    ir_scratch_list_t queue = {NULL, 0, 0};
    uint32_t next;

    address->mark = mark;
    ir_scratch_push(pool, &queue, address);
    for (next = 0; next < queue.item_count; next++) {
        const ir_inst_t* const inst = (const ir_inst_t*)queue.items[next];
        uint32_t i;

        if (inst->op == DXIL_IR_OP_ReadConstBuffer && find_sharp(inst, sharp)) {
            return 1;
        }
        for (i = inst->num_args; i-- > 0;) {
            ir_inst_t* const operand = ir_arg_inst(&inst->args[i]);

            if (operand && operand->mark != mark) {
                operand->mark = mark;
                ir_scratch_push(pool, &queue, operand);
            }
        }
    }
    return 0;
}

const char* ir_find_tess_constants(ir_block_t* const* blocks, uint32_t count,
                                   ir_tess_sharp_t* sharp) {
    ir_tess_sharp_t other;
    int is_found = 0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        ir_block_t* const block = blocks[i];
        list_hook_t* hook;

        for (hook = block->inst_list.next; hook != &block->inst_list; hook = hook->next) {
            const ir_inst_t* const inst = ir_inst_of(hook);
            ir_inst_t* const address = is_shared_access(inst) ? ir_arg_inst(&inst->args[0]) : NULL;
            int is_one;

            if (!address) {
                continue;
            }
            is_one = find_sharp_of_address(block->pool, address, &other);
            ir_scratch_reset(block->pool);
            if (!is_one) {
                continue;
            }
            if (is_found && (other.pointer_register != sharp->pointer_register ||
                             other.word_offset != sharp->word_offset)) {
                return "The tessellation's constants are read through two V#s";
            }
            *sharp = other;
            is_found = 1;
            break; /* one of a block will do */
        }
    }
    return is_found ? NULL : "No access is worked out with the tessellation's constants";
}

/* --- Which part of the memory an access is for --- */

/* A phi that a walk went through, and by which of its operands the first walk did */
typedef struct seen_phi {
    struct seen_phi* next;
    const ir_inst_t* phi;
    uint32_t operand;
    uint32_t last_walk;
} seen_phi_t;

/* A place on the way from a constant to the accesses: the uses that are left to go to */
typedef struct walk_step {
    const ir_arg_t* use;
    int is_ambiguous;
} walk_step_t;

typedef struct region_walk {
    ir_inst_pool_t* pool;
    seen_phi_t* phis;
    walk_step_t* steps;
    uint32_t step_count;
    uint32_t step_capacity;
    uint32_t walk_number;
} region_walk_t;

static void push_step(region_walk_t* walk, const ir_arg_t* use, int is_ambiguous) {
    if (walk->step_count == walk->step_capacity) {
        const uint32_t capacity = walk->step_capacity ? walk->step_capacity * 2 : 64;
        walk_step_t* const steps =
            (walk_step_t*)ir_scratch_take(walk->pool, capacity * sizeof(walk_step_t));
        uint32_t i;

        for (i = 0; i < walk->step_count; i++) {
            steps[i] = walk->steps[i];
        }
        walk->steps = steps;
        walk->step_capacity = capacity;
    }
    walk->steps[walk->step_count].use = use;
    walk->steps[walk->step_count++].is_ambiguous = is_ambiguous;
}

/* Whether the walk has to go on behind a phi: once a walk. One that another walk came to by
 * another operand is of an address that is in one part or in another. */
static int enter_phi(region_walk_t* walk, const ir_inst_t* phi, uint32_t operand,
                     int* is_ambiguous) {
    seen_phi_t* seen = walk->phis;

    while (seen && seen->phi != phi) {
        seen = seen->next;
    }
    if (!seen) {
        seen = (seen_phi_t*)ir_scratch_take(walk->pool, sizeof(*seen));
        seen->next = walk->phis;
        seen->phi = phi;
        seen->operand = operand;
        walk->phis = seen;
    } else if (seen->last_walk == walk->walk_number) {
        return 0;
    } else if (seen->operand != operand) {
        *is_ambiguous = 1;
    }
    seen->last_walk = walk->walk_number;
    return 1;
}

/* Goes from a constant to every access whose address it goes into, by every way there is: the
 * number of patches skips a part for each way. The access counts them in its flags. */
static const char* count_regions(region_walk_t* walk, const ir_inst_t* constant, uint32_t skipped) {
    walk->walk_number++;
    walk->step_count = 0;
    push_step(walk, constant->uses, 0);
    while (walk->step_count) {
        walk_step_t* const step = &walk->steps[walk->step_count - 1];
        const ir_arg_t* const use = step->use;
        int is_ambiguous = step->is_ambiguous;
        ir_inst_t* user;

        if (!use) {
            walk->step_count--;
            continue;
        }
        step->use = use->next_use;
        user = ir_arg_user(use);
        if (is_shared_access(user) && use->operand == 0) {
            if (is_ambiguous) {
                return "An access that is in one part of the tessellation's memory or another";
            }
            user->flags += skipped;
        } else if (user->op != DXIL_IR_OP_Phi ||
                   enter_phi(walk, user, use->operand, &is_ambiguous)) {
            push_step(walk, user->uses, is_ambiguous);
        }
    }
    return NULL;
}

static const char* resolve_constant(region_walk_t* walk, ir_inst_t* read,
                                    const ir_tess_info_t* info) {
    const char* wrong;

    if (read->args[1].value_type != IR_VALUE_U32) {
        return "A constant of the tessellation's only the shader knows which";
    }
    switch ((uint32_t)read->args[1].value_bits) {
    case TESS_INPUT_STRIDE:
        if (!info->is_hull) {
            return "A domain shader that asks for the hull shader's input";
        }
        ir_inst_replace_with(read, IR_VALUE_U32, info->input_stride);
        return NULL;
    case TESS_OUTPUT_STRIDE:
        ir_inst_replace_with(read, IR_VALUE_U32, info->output_stride);
        return NULL;
    case TESS_PATCH_COUNT:
    case TESS_OUTPUT_BASE:
        wrong = count_regions(walk, read, 1);
        break;
    case TESS_PATCH_BASE:
        wrong = count_regions(walk, read, 2);
        break;
    case TESS_PATCH_SIZE:
    case TESS_OUTPUT_SIZE:
    case TESS_OFF_CHIP_THRESHOLD:
    case TESS_FIRST_EDGE_FACTOR:
        return NULL; /* read where the driver has them */
    default:
        return "A read past the end of the tessellation's constants";
    }
    if (!wrong) {
        ir_inst_replace_with(read, IR_VALUE_U32, 0);
    }
    return wrong;
}

/* A hull shader's register with the number of the patch in bits 0 to 7 and the control point's
 * in 8 to 12 */
static void resolve_invocation(ir_inst_t* inst, const ir_tess_info_t* info) {
    const ir_arg_t* const attribute = operand_of(&inst->args[0], DXIL_IR_OP_GetAttributeU32, 0);

    if (!attribute || attribute->value_bits != IR_ATTRIBUTE_PACKED_HULL_INVOCATION) {
        return;
    }
    if (is_constant(&inst->args[1], 0) && is_constant(&inst->args[2], 8)) {
        ir_inst_replace_with(inst, IR_VALUE_U32, 0);
    } else if (is_constant(&inst->args[1], 8) && is_constant(&inst->args[2], 5)) {
        /* In a passthrough shader (Bloodborne's) it is part of the addresses of what is written
         * for the patch, where it makes no sense */
        ir_inst_replace_with_value(
            inst, info->is_passthrough ? ir_value_u32(0)
                                       : ir_make_attribute_u32(ir_place_before(inst),
                                                               IR_ATTRIBUTE_INVOCATION_ID, 0));
    }
}

const char* ir_resolve_tess_constants(ir_block_t* const* blocks, uint32_t count,
                                      const ir_tess_sharp_t* sharp, const ir_tess_info_t* info) {
    region_walk_t walk = {NULL, NULL, NULL, 0, 0, 0};
    const char* wrong = NULL;
    uint32_t i;

    for (i = 0; i < count && !wrong; i++) {
        list_hook_t* hook;

        walk.pool = blocks[i]->pool;
        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list && !wrong;
             hook = hook->next) {
            ir_inst_t* const inst = ir_inst_of(hook);
            ir_tess_sharp_t own;

            if (inst->op == DXIL_IR_OP_ReadConstBuffer && find_sharp(inst, &own) &&
                own.pointer_register == sharp->pointer_register &&
                own.word_offset == sharp->word_offset) {
                wrong = resolve_constant(&walk, inst, info);
            } else if (info->is_hull && inst->op == DXIL_IR_OP_BitFieldUExtract) {
                resolve_invocation(inst, info);
            }
        }
    }
    if (walk.pool) {
        ir_scratch_reset(walk.pool);
    }
    return wrong;
}

/* --- Inputs and outputs --- */

/* Whether the value is a multiple of @stride however the program runs */
static int is_multiple(const ir_arg_t* value, uint32_t stride) {
    const ir_inst_t* const inst = ir_arg_inst(value);

    if (!inst) {
        return value->value_type == IR_VALUE_U32 && value->value_bits % stride == 0;
    }
    if (inst->op == DXIL_IR_OP_IMul32) {
        return is_multiple(&inst->args[0], stride) || is_multiple(&inst->args[1], stride);
    }
    /* The 24 bits a multiplication of the console's takes */
    return (inst->op == DXIL_IR_OP_BitFieldUExtract || inst->op == DXIL_IR_OP_BitFieldSExtract) &&
           is_constant(&inst->args[1], 0) && is_constant(&inst->args[2], 24) &&
           is_multiple(&inst->args[0], stride);
}

static int has_multiple(const ir_arg_t* sum, uint32_t stride) {
    const ir_inst_t* const inst = ir_arg_inst(sum);

    if (inst && inst->op == DXIL_IR_OP_IAdd32) {
        return has_multiple(&inst->args[0], stride) || has_multiple(&inst->args[1], stride);
    }
    return is_multiple(sum, stride);
}

/* @so_far and what is added up to @sum, but for multiples of @stride */
static ir_value_t add_rest(ir_place_t place, ir_value_t so_far, const ir_arg_t* sum,
                           uint32_t stride) {
    const ir_inst_t* const inst = ir_arg_inst(sum);
    ir_value_t value;

    if (inst && inst->op == DXIL_IR_OP_IAdd32) {
        so_far = add_rest(place, so_far, &inst->args[0], stride);
        return add_rest(place, so_far, &inst->args[1], stride);
    }
    if (is_multiple(sum, stride)) {
        return so_far;
    }
    value = ir_value(sum->value_type, sum->value_bits);
    return so_far.value_type == IR_VALUE_NONE ? value
                                              : ir_make_2(place, DXIL_IR_OP_IAdd32, so_far, value);
}

/* Where in a control point an address is: the attribute, and its component. The address is
 * operand 0 of @access, and @word words more. */
static void find_component(ir_place_t place, const ir_inst_t* access, uint32_t word,
                           uint32_t stride, ir_value_t* attribute, ir_value_t* component) {
    const ir_arg_t* const address = &access->args[0];
    ir_value_t rest = has_multiple(address, stride)
                          ? add_rest(place, ir_value(IR_VALUE_NONE, 0), address, stride)
                          : ir_value(address->value_type, address->value_bits);

    if (rest.value_type == IR_VALUE_NONE) {
        rest = ir_value_u32(0);
    }
    if (word) {
        rest = ir_make_2(place, DXIL_IR_OP_IAdd32, rest, ir_value_u32(word * 4));
    }
    rest = ir_make_2(place, DXIL_IR_OP_UMod32, rest, ir_value_u32(stride));
    *attribute = ir_make_2(place, DXIL_IR_OP_ShiftRightLogical32, rest, ir_value_u32(4));
    *component = ir_make_2(place, DXIL_IR_OP_ShiftRightLogical32,
                           ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, rest, ir_value_u32(0xF)),
                           ir_value_u32(2));
}

/* The part an access is for, or REGION_PATCH + 1 */
static uint32_t region_of(const ir_inst_t* access, const ir_tess_info_t* info) {
    const uint32_t skipped = (uint32_t)access->flags;

    if (skipped && info->is_hull && info->is_passthrough) {
        return REGION_PATCH; /* the one in the middle is not there */
    }
    return skipped <= REGION_PATCH ? skipped : REGION_PATCH + 1;
}

static ir_value_t patch_of(uint32_t component) {
    return ir_value(IR_VALUE_PATCH, IR_PATCH_COMPONENT_0 + component);
}

/* Which component of the patch's an address is. IR_PATCH_COMPONENTS: none that can be told. */
static uint32_t patch_component(const ir_inst_t* access, uint32_t word) {
    uint32_t component;

    if (access->args[0].value_type != IR_VALUE_U32) {
        return IR_PATCH_COMPONENTS;
    }
    component = (uint32_t)access->args[0].value_bits / 4 + word;
    return component < IR_PATCH_COMPONENTS ? component : IR_PATCH_COMPONENTS;
}

#define NO_PATCH_COMPONENT "A number for the whole patch at an address only the shader knows"

/* A read of one of the patch's numbers the shader works out which: all there are, and that one
 * of them */
static ir_value_t choose_patch_component(ir_place_t place, const ir_inst_t* access, uint32_t word,
                                         uint32_t component_count) {
    ir_value_t which =
        ir_make_2(place, DXIL_IR_OP_ShiftRightLogical32, ir_arg_value(access, 0), ir_value_u32(2));
    ir_value_t chosen = ir_value(IR_VALUE_F32, 0);
    uint32_t i;

    if (word) {
        which = ir_make_2(place, DXIL_IR_OP_IAdd32, which, ir_value_u32(word));
    }
    if (component_count > IR_PATCH_COMPONENTS) {
        component_count = IR_PATCH_COMPONENTS;
    }
    for (i = 0; i < component_count; i++) {
        const ir_value_t number = ir_make_1(place, DXIL_IR_OP_GetPatch, patch_of(i));

        chosen = ir_make_3(place, DXIL_IR_OP_SelectF32,
                           ir_make_2(place, DXIL_IR_OP_IEqual32, which, ir_value_u32(i)), number,
                           chosen);
    }
    return chosen;
}

static const char* lower_load(ir_inst_t* inst, const ir_tess_info_t* info) {
    const ir_place_t place = ir_place_before(inst);
    const uint32_t region = region_of(inst, info);
    const uint32_t stride = region == REGION_INPUT ? info->input_stride : info->output_stride;
    const uint32_t word_count = inst->op == DXIL_IR_OP_LoadSharedU64 ? 2 : 1;
    ir_value_t words[2];
    uint32_t i;

    if (region > REGION_PATCH) {
        return TOO_MANY_REGIONS;
    }
    if (region == REGION_INPUT && !info->is_hull) {
        return "A domain shader that reads the hull shader's input";
    }
    if (region != REGION_PATCH && stride == 0) {
        return "Control points without a size";
    }
    for (i = 0; i < word_count; i++) {
        ir_value_t number;

        if (region == REGION_PATCH) {
            const uint32_t component = patch_component(inst, i);

            number = component < IR_PATCH_COMPONENTS
                         ? ir_make_1(place, DXIL_IR_OP_GetPatch, patch_of(component))
                         : choose_patch_component(place, inst, i, info->patch_words);
        } else {
            ir_value_t attribute;
            ir_value_t component;
            ir_value_t point = ir_arg_value(inst, 0);

            if (i) {
                point = ir_make_2(place, DXIL_IR_OP_IAdd32, point, ir_value_u32(i * 4));
            }
            point = ir_make_2(place, DXIL_IR_OP_UDiv32, point, ir_value_u32(stride));
            find_component(place, inst, i, stride, &attribute, &component);
            number = ir_make_3(place,
                               region == REGION_OUTPUT && info->is_hull
                                   ? DXIL_IR_OP_ReadTcsGenericOuputAttribute
                                   : DXIL_IR_OP_GetTessGenericAttribute,
                               point, attribute, component);
        }
        words[i] = ir_make_1(place, DXIL_IR_OP_BitCastU32F32, number);
    }
    ir_inst_replace_with_value(
        inst, word_count == 1 ? words[0]
                              : ir_make_1(place, DXIL_IR_OP_PackUint2x32,
                                          ir_make_2(place, DXIL_IR_OP_CompositeConstructU32x2,
                                                    words[0], words[1])));
    return NULL;
}

static const char* lower_store(ir_inst_t* inst, const ir_tess_info_t* info) {
    const ir_place_t place = ir_place_before(inst);
    const uint32_t region = region_of(inst, info);
    const uint32_t word_count = inst->op == DXIL_IR_OP_WriteSharedU64 ? 2 : 1;
    ir_value_t data = ir_arg_value(inst, 1);
    uint32_t i;

    if (region > REGION_PATCH) {
        return TOO_MANY_REGIONS;
    }
    if (region == REGION_INPUT) {
        return "A hull shader that writes its input";
    }
    if (region == REGION_OUTPUT && info->output_stride == 0) {
        return "Control points without a size";
    }
    if (word_count == 2) {
        data = ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, data);
    }
    for (i = 0; i < word_count; i++) {
        const ir_value_t number =
            ir_make_1(place, DXIL_IR_OP_BitCastF32U32,
                      word_count == 1 ? data
                                      : ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x2, data,
                                                  ir_value_u32(i)));

        if (region == REGION_PATCH) {
            const uint32_t component = patch_component(inst, i);

            if (component == IR_PATCH_COMPONENTS) {
                return NO_PATCH_COMPONENT;
            }
            ir_make_2(place, DXIL_IR_OP_SetPatch, patch_of(component), number);
        } else {
            ir_value_t attribute;
            ir_value_t component;

            /* The back end adds which control point: the thread's */
            find_component(place, inst, i, info->output_stride, &attribute, &component);
            ir_make_3(place, DXIL_IR_OP_SetTcsGenericAttribute, number, attribute, component);
        }
    }
    ir_inst_replace_op(inst, DXIL_IR_OP_Void, 0);
    return NULL;
}

/* The factors lie one after another: of the outer edges, then of the inside, as many as the
 * domain has of each */
static const char* lower_factors(ir_inst_t* inst, const ir_tess_info_t* info) {
    const ir_place_t place = ir_place_before(inst);
    const ir_inst_t* const address = ir_arg_inst(&inst->args[1]);
    const uint32_t word_count = inst->op - DXIL_IR_OP_StoreBufferU32 + 1;
    const ir_inst_t* const vector = ir_arg_inst(&inst->args[2]);
    uint32_t first;
    uint32_t i;

    if (!is_constant(&address->args[0], 0) || address->args[1].value_type != IR_VALUE_U32) {
        return "Tessellation factors at an address only the shader knows";
    }
    if (word_count > 1 && (!vector || (vector->op != DXIL_IR_OP_CompositeConstructU32x2 &&
                                       vector->op != DXIL_IR_OP_CompositeConstructU32x3 &&
                                       vector->op != DXIL_IR_OP_CompositeConstructU32x4))) {
        return "Tessellation factors that are no numbers put together";
    }
    first = (IR_BUFFER_INST_OFFSET(inst->flags) + (uint32_t)address->args[1].value_bits) / 4;
    if (first + word_count > info->outer_count + info->inner_count) {
        return "More tessellation factors than the domain has";
    }
    for (i = 0; i < word_count; i++) {
        const uint32_t factor = first + i;
        const uint32_t patch = factor < info->outer_count
                                   ? factor
                                   : IR_PATCH_LEVEL_INSIDE + factor - info->outer_count;
        const ir_value_t bits = word_count == 1 ? ir_arg_value(inst, 2) : ir_arg_value(vector, i);

        ir_make_2(place, DXIL_IR_OP_SetPatch, ir_value(IR_VALUE_PATCH, patch),
                  ir_make_1(place, DXIL_IR_OP_BitCastF32U32, bits));
    }
    ir_inst_replace_op(inst, DXIL_IR_OP_Void, 0);
    return NULL;
}

static int is_factor_store(const ir_inst_t* inst) {
    const ir_arg_t* attribute;

    if (inst->op != DXIL_IR_OP_StoreBufferU32 && inst->op != DXIL_IR_OP_StoreBufferU32x2 &&
        inst->op != DXIL_IR_OP_StoreBufferU32x3 && inst->op != DXIL_IR_OP_StoreBufferU32x4) {
        return 0;
    }
    attribute = operand_of(operand_of(&inst->args[1], DXIL_IR_OP_CompositeConstructU32x3, 2),
                           DXIL_IR_OP_GetAttributeU32, 0);
    return attribute && attribute->value_bits == IR_ATTRIBUTE_TESS_FACTORS_BASE;
}

/* Gives the control points on as they came. The hull shader's own code is for the whole patch,
 * and does the same in every thread. */
static void copy_control_point(ir_block_t* first, uint32_t stride) {
    const ir_place_t place = ir_after_prologue(first);
    const ir_value_t point = ir_make_attribute_u32(place, IR_ATTRIBUTE_INVOCATION_ID, 0);
    uint32_t i;

    for (i = 0; i < (stride + 15) / 16 * 4; i++) {
        const ir_value_t attribute = ir_value_u32(i / 4);
        const ir_value_t component = ir_value_u32(i % 4);

        ir_make_3(place, DXIL_IR_OP_SetTcsGenericAttribute,
                  ir_make_3(place, DXIL_IR_OP_GetTessGenericAttribute, point, attribute, component),
                  attribute, component);
    }
}

const char* ir_lower_tessellation(ir_block_t* const* blocks, uint32_t count,
                                  const ir_tess_info_t* info) {
    const char* wrong = NULL;
    uint32_t i;

    for (i = 0; i < count && !wrong; i++) {
        list_hook_t* hook;

        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list && !wrong;
             hook = hook->next) {
            ir_inst_t* const inst = ir_inst_of(hook);

            if (inst->op == DXIL_IR_OP_LoadSharedU32 || inst->op == DXIL_IR_OP_LoadSharedU64) {
                wrong = lower_load(inst, info);
            } else if (!info->is_hull) {
                continue;
            } else if (is_shared_access(inst)) {
                wrong = lower_store(inst, info);
            } else if (is_factor_store(inst)) {
                wrong = lower_factors(inst, info);
            }
        }
    }
    if (!wrong && info->is_hull && info->is_passthrough) {
        copy_control_point(blocks[0], info->input_stride);
    }
    return wrong;
}
