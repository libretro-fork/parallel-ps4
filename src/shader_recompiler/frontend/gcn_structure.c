/* SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The algorithm is the one of
 *   Taming Control Flow: A Structured Approach to Eliminating Goto Statements.
 *   Ana M. Erosa and Laurie J. Hendren
 *   http://citeseerx.ist.psu.edu/viewdoc/download?doi=10.1.1.42.1485&rep=rep1&type=pdf */

#include "shader_recompiler/frontend/gcn_structure.h"

#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"

#define GCN_STMT_CHUNK 512

struct gcn_stmt_chunk {
    gcn_stmt_chunk_t* next;
    gcn_stmt_t stmts[GCN_STMT_CHUNK];
};

static gcn_stmt_t* gcn_stmt_new(gcn_structure_t* structure, gcn_stmt_type_t type) {
    gcn_stmt_t* stmt;

    if (!structure->current || structure->current_used == GCN_STMT_CHUNK) {
        gcn_stmt_chunk_t* next = structure->current ? structure->current->next : structure->chunks;
        if (!next) {
            next = (gcn_stmt_chunk_t*)malloc(sizeof(*next));
            if (!next) {
                c_unreachable(__FILE__, __LINE__, "gcn_stmt_new", "out of memory");
            }
            next->next = NULL;
            if (structure->current) {
                structure->current->next = next;
            } else {
                structure->chunks = next;
            }
        }
        structure->current = next;
        structure->current_used = 0;
    }
    stmt = &structure->current->stmts[structure->current_used++];
    memset(stmt, 0, sizeof(*stmt));
    stmt->type = type;
    return stmt;
}

/* An expression of @op and, for an or, @cond */
static gcn_stmt_t* gcn_stmt_expr(gcn_structure_t* structure, gcn_stmt_type_t type, gcn_stmt_t* op,
                                 gcn_stmt_t* cond) {
    gcn_stmt_t* expr = gcn_stmt_new(structure, type);

    expr->op = op;
    expr->cond = cond;
    return expr;
}

static gcn_stmt_t* gcn_stmt_variable(gcn_structure_t* structure, uint32_t id) {
    gcn_stmt_t* variable = gcn_stmt_new(structure, GCN_STMT_VARIABLE);

    variable->id = id;
    return variable;
}

/* Makes @stmt a child of @parent, before @before or, where that is null, the last */
static void gcn_stmt_insert(gcn_stmt_t* parent, gcn_stmt_t* before, gcn_stmt_t* stmt) {
    gcn_stmt_t* prev = before ? before->prev : parent->last;

    stmt->up = parent;
    stmt->prev = prev;
    stmt->next = before;
    if (prev) {
        prev->next = stmt;
    } else {
        parent->first = stmt;
    }
    if (before) {
        before->prev = stmt;
    } else {
        parent->last = stmt;
    }
}

/* Takes @stmt out of its parent, whom it still names after */
static void gcn_stmt_remove(gcn_stmt_t* stmt) {
    if (stmt->prev) {
        stmt->prev->next = stmt->next;
    } else {
        stmt->up->first = stmt->next;
    }
    if (stmt->next) {
        stmt->next->prev = stmt->prev;
    } else {
        stmt->up->last = stmt->prev;
    }
}

/* Makes the siblings from @first to before @end (null: all that follow) the children of
 * @to, which has none */
static void gcn_stmt_take(gcn_stmt_t* to, gcn_stmt_t* first, gcn_stmt_t* end) {
    gcn_stmt_t* from;
    gcn_stmt_t* last;
    gcn_stmt_t* stmt;

    if (first == end) {
        return;
    }
    from = first->up;
    last = end ? end->prev : from->last;
    if (first->prev) {
        first->prev->next = end;
    } else {
        from->first = end;
    }
    if (end) {
        end->prev = first->prev;
    } else {
        from->last = first->prev;
    }
    first->prev = NULL;
    last->next = NULL;
    to->first = first;
    to->last = last;
    for (stmt = first; stmt; stmt = stmt->next) {
        stmt->up = to;
    }
}

static gcn_stmt_t* gcn_stmt_set_variable(gcn_structure_t* structure, uint32_t id,
                                         gcn_stmt_t* value) {
    gcn_stmt_t* set = gcn_stmt_new(structure, GCN_STMT_SET_VARIABLE);

    set->id = id;
    set->op = value;
    return set;
}

static gcn_stmt_t* gcn_stmt_goto(gcn_structure_t* structure, gcn_stmt_t* cond, gcn_stmt_t* label) {
    gcn_stmt_t* jump = gcn_stmt_new(structure, GCN_STMT_GOTO);

    jump->op = label;
    jump->cond = cond;
    return jump;
}

static unsigned gcn_stmt_level(const gcn_stmt_t* stmt) {
    unsigned level = 0;

    for (stmt = stmt->up; stmt; stmt = stmt->up) {
        level++;
    }
    return level;
}

/* The parent of @stmt or the one of those around it that is a sibling of @sibling's */
static gcn_stmt_t* gcn_stmt_beside(const gcn_stmt_t* sibling, gcn_stmt_t* stmt) {
    while (stmt->up != sibling->up) {
        stmt = stmt->up;
    }
    return stmt;
}

/* Whether @left comes before its sibling @right */
static int gcn_stmt_before(const gcn_stmt_t* left, const gcn_stmt_t* right) {
    /* From both at once: as long as the shorter way takes */
    const gcn_stmt_t* after_left = left;
    const gcn_stmt_t* after_right = right;

    for (;;) {
        if (!after_right) {
            return 1; /* @left is not from @right on */
        }
        if (!after_left) {
            return 0;
        }
        if (after_right == left) {
            return 0;
        }
        if (after_left == right) {
            return 1;
        }
        after_left = after_left->next;
        after_right = after_right->next;
    }
}

/* Whether one of the two is a sibling of the other, or of something around it */
static int gcn_stmt_related(const gcn_stmt_t* a, unsigned a_level, const gcn_stmt_t* b,
                            unsigned b_level) {
    for (; a_level > b_level; a_level--) {
        a = a->up;
    }
    for (; b_level > a_level; b_level--) {
        b = b->up;
    }
    return a->up == b->up;
}

/* A goto out of the if or loop it is in: it sets the label's variable there, and what is
 * left of the children is gone past if it is set; the goto itself comes after */
static gcn_stmt_t* gcn_goto_outward(gcn_structure_t* structure, gcn_stmt_t* jump) {
    gcn_stmt_t* parent = jump->up;
    gcn_stmt_t* label = jump->op;
    const uint32_t id = label->id;
    gcn_stmt_t* out;

    gcn_stmt_insert(parent, jump, gcn_stmt_set_variable(structure, id, jump->cond));
    if (parent->type == GCN_STMT_IF) {
        gcn_stmt_t* cond =
            gcn_stmt_expr(structure, GCN_STMT_NOT, gcn_stmt_variable(structure, id), NULL);
        gcn_stmt_t* rest = gcn_stmt_expr(structure, GCN_STMT_IF, NULL, cond);
        gcn_stmt_take(rest, jump->next, NULL);
        gcn_stmt_insert(parent, jump, rest);
    } else if (parent->type == GCN_STMT_LOOP) {
        gcn_stmt_insert(
            parent, jump,
            gcn_stmt_expr(structure, GCN_STMT_BREAK, NULL, gcn_stmt_variable(structure, id)));
    } else {
        c_unreachable(__FILE__, __LINE__, "gcn_goto_outward", "a goto out of the shader");
    }
    gcn_stmt_remove(jump);
    out = gcn_stmt_goto(structure, gcn_stmt_variable(structure, id), label);
    gcn_stmt_insert(parent->up, parent->next, out);
    return out;
}

/* A goto into the if or loop its label is in, which comes after it: what is between is gone
 * past if the label's variable is set, and an if is entered if it is */
static gcn_stmt_t* gcn_goto_inward(gcn_structure_t* structure, gcn_stmt_t* jump) {
    gcn_stmt_t* parent = jump->up;
    gcn_stmt_t* label = jump->op;
    gcn_stmt_t* around = gcn_stmt_beside(jump, label);
    gcn_stmt_t* variable = gcn_stmt_variable(structure, label->id);
    gcn_stmt_t* in;

    gcn_stmt_insert(parent, jump, gcn_stmt_set_variable(structure, label->id, jump->cond));
    if (jump->next != around) {
        gcn_stmt_t* cond = gcn_stmt_expr(structure, GCN_STMT_NOT, variable, NULL);
        gcn_stmt_t* between = gcn_stmt_expr(structure, GCN_STMT_IF, NULL, cond);
        gcn_stmt_take(between, jump->next, around);
        gcn_stmt_insert(parent, jump, between);
    }
    gcn_stmt_remove(jump);

    if (around->type == GCN_STMT_IF) {
        around->cond = gcn_stmt_expr(structure, GCN_STMT_OR, variable, around->cond);
    } else if (around->type != GCN_STMT_LOOP) {
        c_unreachable(__FILE__, __LINE__, "gcn_goto_inward", "a label in no if or loop");
    }
    in = gcn_stmt_goto(structure, variable, label);
    gcn_stmt_insert(around, around->first, in);
    return in;
}

/* A goto back to before what its label is in: a loop from there on, with the goto first in
 * it. (The variable is false the first time.) */
static gcn_stmt_t* gcn_goto_lift(gcn_structure_t* structure, gcn_stmt_t* jump) {
    gcn_stmt_t* parent = jump->up;
    gcn_stmt_t* label = jump->op;
    gcn_stmt_t* variable = gcn_stmt_variable(structure, label->id);
    gcn_stmt_t* loop = gcn_stmt_expr(structure, GCN_STMT_LOOP, NULL, variable);
    gcn_stmt_t* stmt;

    gcn_stmt_take(loop, gcn_stmt_beside(jump, label), jump);
    for (stmt = loop->first; stmt; stmt = stmt->next) {
        if (stmt->type == GCN_STMT_BREAK) {
            c_unreachable(__FILE__, __LINE__, "gcn_goto_lift", "a loop around a break");
        }
    }
    gcn_stmt_insert(parent, jump, loop);
    stmt = gcn_stmt_goto(structure, variable, label);
    gcn_stmt_insert(loop, loop->first, stmt);
    gcn_stmt_insert(loop, NULL, gcn_stmt_set_variable(structure, label->id, jump->cond));
    gcn_stmt_remove(jump);
    return stmt;
}

static void gcn_goto_eliminate(gcn_structure_t* structure, gcn_stmt_t* jump) {
    gcn_stmt_t* label = jump->op;
    const unsigned label_level = gcn_stmt_level(label);
    unsigned level = gcn_stmt_level(jump);
    gcn_stmt_t* around;

    while (!gcn_stmt_related(jump, level, label, label_level)) {
        jump = gcn_goto_outward(structure, jump);
        level--;
    }
    if (level > label_level) {
        while (level > label_level) {
            jump = gcn_goto_outward(structure, jump);
            level--;
        }
    } else {
        /* Backwards to a sibling is a lift too */
        if (gcn_stmt_before(gcn_stmt_beside(jump, label), jump)) {
            /* Both are a level further in now */
            jump = gcn_goto_lift(structure, jump);
        }
        while (level < label_level) {
            jump = gcn_goto_inward(structure, jump);
            level++;
        }
    }

    /* They are siblings now */
    if (jump->next != label) {
        if (gcn_stmt_before(jump, label)) {
            around = gcn_stmt_expr(structure, GCN_STMT_IF, NULL,
                                   gcn_stmt_expr(structure, GCN_STMT_NOT, jump->cond, NULL));
            gcn_stmt_take(around, jump->next, label);
        } else {
            around = gcn_stmt_expr(structure, GCN_STMT_LOOP, NULL, jump->cond);
            gcn_stmt_take(around, label, jump);
        }
        gcn_stmt_insert(jump->up, jump, around);
    }
    gcn_stmt_remove(jump);
}

void gcn_structure_build(gcn_structure_t* structure, gcn_cfg_t* cfg) {
    gcn_stmt_t* root = &structure->root;
    gcn_stmt_t* no;
    gcn_stmt_t* yes;
    gcn_stmt_t* last_goto = NULL; /* each has the one before it as its first child */
    gcn_block_t* block;
    uint32_t num_labels = 0;

    structure->current = NULL;
    structure->current_used = 0;
    memset(root, 0, sizeof(*root));
    root->type = GCN_STMT_FUNCTION;
    no = gcn_stmt_new(structure, GCN_STMT_FALSE);
    yes = gcn_stmt_new(structure, GCN_STMT_TRUE);

    for (block = cfg->first; block; block = block->next) {
        gcn_stmt_t* label = gcn_stmt_new(structure, GCN_STMT_LABEL);
        label->id = num_labels++;
        gcn_stmt_insert(root, NULL, label);
        block->label = label;
    }
    for (block = cfg->first; block; block = block->next) {
        gcn_stmt_t* label = (gcn_stmt_t*)block->label;
        gcn_stmt_t* before = label->next;
        gcn_stmt_t* cond = yes;
        gcn_stmt_t* stmt;

        /* The variable is false at the start of the shader, and again once at the label */
        gcn_stmt_insert(root, root->first, gcn_stmt_set_variable(structure, label->id, no));
        gcn_stmt_insert(root, before, gcn_stmt_set_variable(structure, label->id, no));
        stmt = gcn_stmt_new(structure, GCN_STMT_CODE);
        stmt->block = block->ir_block;
        gcn_stmt_insert(root, before, stmt);
        if (block->exits) {
            gcn_stmt_insert(root, before, gcn_stmt_new(structure, GCN_STMT_RETURN));
            continue;
        }
        if (block->cond != GCN_COND_TRUE) {
            cond = gcn_stmt_new(structure, GCN_STMT_BLOCK_COND);
            cond->block = block->ir_block;
        }
        stmt = gcn_stmt_goto(structure, cond, (gcn_stmt_t*)block->branch_true->label);
        gcn_stmt_insert(root, before, stmt);
        stmt->first = last_goto;
        last_goto = stmt;
        if (cond != yes) {
            stmt = gcn_stmt_goto(structure, yes, (gcn_stmt_t*)block->branch_false->label);
            gcn_stmt_insert(root, before, stmt);
            stmt->first = last_goto;
            last_goto = stmt;
        }
    }
    while (last_goto) {
        gcn_stmt_t* jump = last_goto;
        last_goto = jump->first;
        jump->first = NULL;
        gcn_goto_eliminate(structure, jump);
    }
}

void gcn_structure_free(gcn_structure_t* structure) {
    gcn_stmt_chunk_t* chunk = structure->chunks;

    while (chunk) {
        gcn_stmt_chunk_t* next = chunk->next;
        free(chunk);
        chunk = next;
    }
    memset(structure, 0, sizeof(*structure));
}

gcn_stmt_t* gcn_structure_insert_code(gcn_structure_t* structure, gcn_stmt_t* sibling,
                                      struct ir_block* block) {
    gcn_stmt_t* code = gcn_stmt_new(structure, GCN_STMT_CODE);

    code->block = block;
    gcn_stmt_insert(sibling->up, sibling->next, code);
    return code;
}

gcn_stmt_t* gcn_structure_next_code(gcn_stmt_t* stmt) {
    for (; stmt; stmt = stmt->next) {
        switch (stmt->type) {
        case GCN_STMT_CODE:
            return stmt;
        case GCN_STMT_IF:
        case GCN_STMT_LOOP:
        case GCN_STMT_BREAK:
        case GCN_STMT_RETURN:
            return NULL;
        default:
            break;
        }
    }
    return NULL;
}
