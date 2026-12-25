/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/spirv/spirv_writer.h"

#include <compat/intrinsics.h>

#include "common/c_bridge.h"
#include "shader_recompiler/ir/ir_names.h"

/* The most passes one run of a shader may make, over all the loops it is counted in. A game's
 * loop often ends on a value read from memory; fed stale data it can go round billions of times,
 * which ends in a GPU timeout and a lost device. Real content stays far below this, so cutting
 * the loops short spoils one frame at worst instead of ending the session. */
#define LOOP_PASSES_MAX 0x40000u

#define IN(op, first, last) ((op) >= DXIL_IR_OP_##first && (op) <= DXIL_IR_OP_##last)

void spirv_begin_block(spirv_writer_t* writer, uint32_t label) {
    writer->last_label = spv_AddLabel(writer->spv, label);
}

/* --- Loops that could go round for ever --- */

/* What a shader reads from memory, or what the command buffer gave it */
static int reads_memory(uint32_t op) {
    switch (op) {
    case DXIL_IR_OP_ReadConst:
    case DXIL_IR_OP_ReadConstBuffer:
    case DXIL_IR_OP_GetUserData:
    case DXIL_IR_OP_GetAttribute:
    case DXIL_IR_OP_GetTessGenericAttribute:
    case DXIL_IR_OP_ReadTcsGenericOuputAttribute:
    case DXIL_IR_OP_DataAppend:
    case DXIL_IR_OP_DataConsume:
        return 1;
    default:
        return IN(op, LoadSharedU16, SharedAtomicCmpSwap64) ||
               IN(op, LoadBufferU8, LoadBufferFormatF32) ||
               IN(op, BufferAtomicIAdd32, BufferAtomicFCmpSwap32) ||
               IN(op, ImageSampleRaw, ImageAtomicCmpSwap32);
    }
}

/* Whether @value depends on something read from memory. Those with @seen as their mark do not. */
static int comes_from_memory(ir_inst_pool_t* pool, ir_scratch_list_t* left, ir_value_t value,
                             uint32_t seen) {
    ir_inst_t* inst = ir_value_inst(value);
    uint32_t i;

    left->item_count = 0;
    if (inst && inst->mark != seen) {
        inst->mark = seen;
        ir_scratch_push(pool, left, inst);
    }
    while (left->item_count) {
        inst = (ir_inst_t*)ir_scratch_pop(left);
        if (reads_memory(inst->op)) {
            return 1;
        }
        for (i = 0; i < inst->num_args; i++) {
            ir_inst_t* const from = ir_arg_inst(&inst->args[i]);

            if (from && from->mark != seen) {
                from->mark = seen;
                ir_scratch_push(pool, left, from);
            }
        }
    }
    return 0;
}

/* Marks the blocks behind the loops whose passes are counted with the number it gives. A loop
 * that only counts, like a blur's fixed number of taps, is left as it is: the counter and the
 * extra way out would keep the driver from unrolling it. */
static uint32_t find_counted_loops(ir_inst_pool_t* pool, const ir_syntax_node_t* nodes,
                                   uint32_t node_count) {
    const uint32_t counted = ir_inst_pool_new_mark(pool);
    uint32_t seen = ir_inst_pool_new_mark(pool);
    ir_scratch_list_t left;
    uint32_t i;

    memset(&left, 0, sizeof(left));
    for (i = 0; i < node_count; i++) {
        const ir_syntax_node_t* const node = &nodes[i];
        ir_block_t* behind;
        ir_value_t condition;

        if (node->type == DXIL_IR_NODE_REPEAT) {
            behind = node->data.repeat.merge;
            condition = node->data.repeat.cond;
        } else if (node->type == DXIL_IR_NODE_BREAK) {
            behind = node->data.break_node.merge;
            condition = node->data.break_node.cond;
        } else {
            continue;
        }
        if (behind->visit_mark != counted && comes_from_memory(pool, &left, condition, seen)) {
            behind->visit_mark = counted;
            /* It stopped there: what it had seen by then was not all looked at */
            seen = ir_inst_pool_new_mark(pool);
        }
    }
    return counted;
}

static uint32_t loop_counter(spirv_writer_t* writer) {
    if (!writer->loop_counter) {
        writer->loop_counter = spv_AddGlobalVariable(
            writer->spv,
            spv_TypePointer(writer->spv, SpvStorageClassPrivate, writer->type_ids[SPIRV_TYPE_U32]),
            SpvStorageClassPrivate, writer->zero_u32_id);
    }
    return writer->loop_counter;
}

/* --- Phis --- */

/* A phi's values may be made behind it, in a loop: they are put in at the end */
static void write_phi(spirv_writer_t* writer, ir_inst_t* phi) {
    /* Its type is its flags */
    const uint32_t place = phi->flags ? (uint32_t)compat_ctz((unsigned)phi->flags) : 0;
    ir_inst_pool_t* const pool = phi->pool;
    void** const blocks = ir_inst_phi_blocks(phi);
    uint32_t* const labels =
        (uint32_t*)ir_scratch_take(pool, (phi->num_args + 1) * sizeof(uint32_t));
    uint32_t i;

    if (place < SPIRV_TYPE_U1 || place >= SPIRV_TYPE_COUNT || !writer->type_ids[place]) {
        c_unreachable(__FILE__, __LINE__, "write_phi", "no phi of this type");
        return;
    }
    for (i = 0; i < phi->num_args; i++) {
        labels[i] = ((const ir_block_t*)blocks[i])->block_definition;
    }
    phi->definition =
        spv_DeferredOpPhi(writer->spv, writer->type_ids[place], labels, phi->num_args);
    if (phi->num_args) {
        ir_scratch_push(pool, &writer->phis, phi);
    }
}

/* spv_phi_patch_fn: a phi's next value, and the last block of those it comes from */
static void finish_phi(void* user, uint32_t index, uint32_t parent, uint32_t* value,
                       uint32_t* last_parent) {
    spirv_writer_t* const writer = (spirv_writer_t*)user;
    const ir_inst_t* const phi = (const ir_inst_t*)writer->phis.items[writer->phi_index];

    (void)parent;
    *value = spirv_operand(writer, phi, index);
    *last_parent = ((const ir_block_t*)ir_inst_phi_blocks(phi)[index])->block_last_label;
    writer->phi_index += index + 1 == phi->num_args;
}

/* --- Code --- */

static void write_block(spirv_writer_t* writer, ir_block_t* block) {
    list_hook_t* hook;

    spirv_begin_block(writer, block->block_definition);
    for (hook = block->inst_list.next; hook != &block->inst_list; hook = hook->next) {
        ir_inst_t* const inst = ir_inst_of(hook);

        if (inst->op == DXIL_IR_OP_Phi) {
            write_phi(writer, inst);
        } else if (!spirv_write_inst(writer, inst)) {
            c_unreachable(__FILE__, __LINE__, "write_block", ir_op_name(inst->op));
        }
    }
    block->block_last_label = writer->last_label;
}

void spirv_write_code(spirv_writer_t* writer, const ir_syntax_node_t* nodes, uint32_t node_count,
                      ir_block_t* const* blocks, uint32_t block_count) {
    spv_module_t* const spv = writer->spv;
    ir_inst_pool_t* const pool = blocks[0]->pool;
    const uint32_t word = writer->type_ids[SPIRV_TYPE_U32];
    const uint32_t truth = writer->type_ids[SPIRV_TYPE_U1];
    const uint32_t counted = find_counted_loops(pool, nodes, node_count);
    int is_in_block = 0;
    uint32_t i;

    memset(&writer->phis, 0, sizeof(writer->phis));
    writer->phi_index = 0;
    writer->loop_counter = 0;
    for (i = 0; i < block_count; i++) {
        blocks[i]->block_definition = spv_OpLabel(spv);
    }
    for (i = 0; i < node_count; i++) {
        const ir_syntax_node_t* const node = &nodes[i];

        switch (node->type) {
        case DXIL_IR_NODE_BLOCK:
            if (is_in_block) {
                spv_OpBranch(spv, node->data.block->block_definition);
            }
            write_block(writer, node->data.block);
            break;
        case DXIL_IR_NODE_IF: {
            const uint32_t behind = node->data.if_node.merge->block_definition;

            spv_OpSelectionMerge(spv, behind, SpvSelectionControlMaskNone);
            spv_OpBranchConditional(spv,
                                    spirv_value(writer, node->data.if_node.cond.value_type,
                                                node->data.if_node.cond.value_bits),
                                    node->data.if_node.body->block_definition, behind);
            break;
        }
        case DXIL_IR_NODE_END_IF:
            if (is_in_block) {
                spv_OpBranch(spv, node->data.end_if.merge->block_definition);
            }
            break;
        case DXIL_IR_NODE_LOOP:
            if (node->data.loop.merge->visit_mark == counted) {
                /* The loop's first block runs once a pass */
                const uint32_t counter = loop_counter(writer);
                const uint32_t passes = spv_OpLoad(spv, word, counter);

                spv_OpStore(spv, counter,
                            spv_OpIAdd(spv, word, passes, spirv_constant_u32(writer, 1)));
            }
            spv_OpLoopMerge(spv, node->data.loop.merge->block_definition,
                            node->data.loop.continue_block->block_definition,
                            SpvLoopControlMaskNone);
            spv_OpBranch(spv, node->data.loop.body->block_definition);
            break;
        case DXIL_IR_NODE_BREAK:
            spv_OpBranchConditional(spv,
                                    spirv_value(writer, node->data.break_node.cond.value_type,
                                                node->data.break_node.cond.value_bits),
                                    node->data.break_node.merge->block_definition,
                                    node->data.break_node.skip->block_definition);
            break;
        case DXIL_IR_NODE_REPEAT: {
            uint32_t goes_on = spirv_value(writer, node->data.repeat.cond.value_type,
                                           node->data.repeat.cond.value_bits);

            if (node->data.repeat.merge->visit_mark == counted) {
                const uint32_t passes = spv_OpLoad(spv, word, loop_counter(writer));
                const uint32_t is_within = spv_OpULessThan(
                    spv, truth, passes, spirv_constant_u32(writer, LOOP_PASSES_MAX));

                goes_on = spv_OpLogicalAnd(spv, truth, goes_on, is_within);
            }
            spv_OpBranchConditional(spv, goes_on, node->data.repeat.loop_header->block_definition,
                                    node->data.repeat.merge->block_definition);
            break;
        }
        case DXIL_IR_NODE_RETURN:
            spv_OpReturn(spv);
            break;
        case DXIL_IR_NODE_UNREACHABLE:
            spv_OpUnreachable(spv);
            break;
        default:
            c_unreachable(__FILE__, __LINE__, "spirv_write_code", "no such node");
            break;
        }
        is_in_block = node->type == DXIL_IR_NODE_BLOCK;
    }
    spv_module_patch_phis(spv, finish_phi, writer);
}
