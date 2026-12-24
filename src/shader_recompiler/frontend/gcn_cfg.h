/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_CFG_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_CFG_H

/* The control flow graph of a shader: its instructions cut into blocks at the branches and
 * their targets, and again where the EXEC mask narrows and widens. */

#include "shader_recompiler/frontend/gcn_decode.h"

#ifdef __cplusplus
namespace Shader::IR {
class Block;
}
typedef Shader::IR::Block gcn_ir_block_t;
#else
typedef struct gcn_ir_block gcn_ir_block_t;
#endif

RETRO_BEGIN_DECLS

/* When a block goes to branch_true and not to branch_false: Shader::IR::Condition */
enum {
    GCN_COND_FALSE = 0,
    GCN_COND_TRUE,
    GCN_COND_SCC0,
    GCN_COND_SCC1,
    GCN_COND_VCCZ,
    GCN_COND_VCCNZ,
    GCN_COND_EXECZ,
    GCN_COND_EXECNZ
};

typedef struct gcn_block {
    struct gcn_block* next; /* in address order */
    struct gcn_block* branch_true;
    struct gcn_block* branch_false;
    gcn_ir_block_t* ir_block;  /* the translator's */
    void* label;               /* the structurizer's (structured_control_flow.cpp) */
    uint32_t begin;            /* the first byte's address in the code */
    uint32_t end;              /* the address after it */
    uint32_t begin_index;      /* the first instruction */
    uint32_t end_index;        /* the last one: before the first if there is none */
    uint32_t num_predecessors; /* the start of the shader is one of the first block */
    uint32_t cond;             /* GCN_COND_* */
    int exits;                 /* the shader ends here: no branch */
} gcn_block_t;

/* A graph, in storage kept from one shader to the next. The blocks stay where they are until
 * the next gcn_cfg_build. */
typedef struct gcn_cfg {
    gcn_block_t* first;
    size_t num_blocks; /* in the list */
    /* The storage: */
    gcn_block_t* blocks;
    size_t num_used;
    size_t blocks_capacity;
    uint32_t* words; /* by code word, then by instruction */
    size_t words_capacity;
} gcn_cfg_t;

/* Builds @cfg (zeroed before its first use) for the @num_insts instructions of a shader of
 * @num_words words. Code that branches where no block is stops the emulator. 0 if there is
 * no memory for it. */
int gcn_cfg_build(gcn_cfg_t* cfg, const gcn_inst_t* insts, size_t num_insts, size_t num_words);
void gcn_cfg_free(gcn_cfg_t* cfg);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_CFG_H */
