/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/stages.h"

#define CLIP_PLANES 6u

ir_place_t ir_after_prologue(ir_block_t* first) {
    list_hook_t* const list = &first->inst_list;
    list_hook_t* hook = list->next;
    ir_place_t place;

    while (hook != list && ir_inst_of(hook)->op != DXIL_IR_OP_Prologue) {
        hook = hook->next;
    }
    place.block = first;
    /* Behind the instruction after it too, which sets the lanes running */
    place.before = hook == list || hook->next == list ? hook : hook->next->next;
    return place;
}

void ir_lower_clip_planes(ir_block_t* const* blocks, uint32_t count, uint32_t enabled_mask,
                          uint32_t binding) {
    ir_value_t position[4];
    ir_place_t place;
    uint32_t plane;
    uint32_t i;

    /* The last position that is set, and behind that */
    memset(position, 0, sizeof(position));
    place.block = NULL;
    place.before = NULL;
    for (i = 0; i < count; i++) {
        list_hook_t* hook;

        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list; hook = hook->next) {
            const ir_inst_t* const inst = ir_inst_of(hook);

            if (inst->op == DXIL_IR_OP_SetAttribute &&
                inst->args[0].value_bits == IR_ATTRIBUTE_POSITION_0) {
                position[inst->args[2].value_bits & 3] = ir_arg_value(inst, 1);
                place.block = blocks[i];
                place.before = hook->next;
            }
        }
    }
    for (i = 0; i < 4; i++) {
        if (position[i].value_type == IR_VALUE_NONE) {
            return;
        }
    }
    for (plane = 0; plane < CLIP_PLANES; plane++) {
        ir_value_t equation;
        ir_value_t distance;

        if (!(enabled_mask >> plane & 1)) {
            continue;
        }
        /* Four words each */
        equation = ir_make_2(place, DXIL_IR_OP_LoadBufferF32x4, ir_value_u32(binding),
                             ir_value_u32(plane * 4));
        distance = ir_value(IR_VALUE_NONE, 0);
        for (i = 0; i < 4; i++) {
            const ir_value_t factor =
                ir_make_2(place, DXIL_IR_OP_CompositeExtractF32x4, equation, ir_value_u32(i));

            distance = i == 0 ? ir_make_2(place, DXIL_IR_OP_FPMul32, position[i], factor)
                              : ir_make_3(place, DXIL_IR_OP_FPFma32, position[i], factor, distance);
        }
        ir_make_3(place, DXIL_IR_OP_SetAttribute,
                  ir_value(IR_VALUE_ATTRIBUTE, IR_ATTRIBUTE_CLIP_DISTANCE), distance,
                  ir_value_u32(plane));
    }
}

int ir_lower_draw_start(ir_block_t* const* blocks, uint32_t count, uint32_t binding) {
    int is_needed = 0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        list_hook_t* hook;

        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list; hook = hook->next) {
            ir_inst_t* const inst = ir_inst_of(hook);

            if (inst->op != DXIL_IR_OP_GetAttributeU32 ||
                (inst->args[0].value_bits != IR_ATTRIBUTE_BASE_VERTEX &&
                 inst->args[0].value_bits != IR_ATTRIBUTE_BASE_INSTANCE)) {
                continue;
            }
            /* The read in its place, and its result for the same users */
            ir_inst_set_arg(inst, 1, IR_VALUE_U32,
                            inst->args[0].value_bits == IR_ATTRIBUTE_BASE_INSTANCE);
            ir_inst_set_arg(inst, 0, IR_VALUE_U32, binding);
            ir_inst_replace_op(inst, DXIL_IR_OP_LoadBufferU32, 2);
            is_needed = 1;
        }
    }
    return is_needed;
}

void ir_discard_by_distances(ir_block_t* first, uint32_t attribute, uint32_t count) {
    const ir_place_t place = ir_after_prologue(first);
    uint32_t i;

    for (i = 0; i < count; i++) {
        const ir_value_t distance =
            ir_make_3(place, DXIL_IR_OP_GetAttribute, ir_value(IR_VALUE_ATTRIBUTE, attribute),
                      ir_value_u32(i), ir_value_u32(0));

        ir_make_1(
            place, DXIL_IR_OP_DiscardCond,
            ir_make_2(place, DXIL_IR_OP_FPOrdLessThan32, distance, ir_value(IR_VALUE_F32, 0)));
    }
}
