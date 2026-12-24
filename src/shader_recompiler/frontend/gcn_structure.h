/* SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_STRUCTURE_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_STRUCTURE_H

/* A shader's control flow graph as statements within statements: ifs and loops, no gotos.
 * What structured_control_flow.cpp then makes the shader's blocks of. */

#include "shader_recompiler/frontend/gcn_cfg.h"

RETRO_BEGIN_DECLS

typedef enum gcn_stmt_type {
    GCN_STMT_CODE = 0, /* block: a block's code */
    GCN_STMT_GOTO,     /* to the label op, if cond. None are left at the end */
    GCN_STMT_LABEL,    /* id */
    GCN_STMT_IF,       /* the children, if cond */
    GCN_STMT_LOOP,     /* the children, then again if cond */
    GCN_STMT_BREAK,    /* out of the loop, if cond */
    GCN_STMT_RETURN,
    GCN_STMT_FUNCTION,     /* the root: the children */
    GCN_STMT_SET_VARIABLE, /* goto variable id = op */
    /* Expressions, in no tree: */
    GCN_STMT_FALSE,
    GCN_STMT_TRUE,
    GCN_STMT_BLOCK_COND, /* what the branch at the end of block asks for */
    GCN_STMT_NOT,        /* op */
    GCN_STMT_OR,         /* op or cond */
    GCN_STMT_VARIABLE    /* goto variable id */
} gcn_stmt_type_t;

typedef struct gcn_stmt {
    struct gcn_stmt* prev; /* the siblings; null at either end */
    struct gcn_stmt* next;
    struct gcn_stmt* up;    /* what it is a child of */
    struct gcn_stmt* first; /* the children */
    struct gcn_stmt* last;
    struct gcn_stmt* op;
    struct gcn_stmt* cond;
    gcn_ir_block_t* block;
    uint32_t id;
    gcn_stmt_type_t type;
} gcn_stmt_t;

typedef struct gcn_stmt_chunk gcn_stmt_chunk_t;

/* Statements, in storage kept from one shader to the next */
typedef struct gcn_structure {
    gcn_stmt_t root;
    gcn_stmt_chunk_t* chunks;
    gcn_stmt_chunk_t* current;
    size_t current_used;
} gcn_structure_t;

/* Fills @structure (zeroed before its first use) from @cfg, whose blocks have their
 * ir_blocks. Its statements are good until the next one is built. */
void gcn_structure_build(gcn_structure_t* structure, gcn_cfg_t* cfg);
void gcn_structure_free(gcn_structure_t* structure);

/* A statement @block's code is, put after @sibling */
gcn_stmt_t* gcn_structure_insert_code(gcn_structure_t* structure, gcn_stmt_t* sibling,
                                      gcn_ir_block_t* block);

/* The code gone on to from @stmt or one after it before anything else is, or null */
gcn_stmt_t* gcn_structure_next_code(gcn_stmt_t* stmt);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_STRUCTURE_H */
