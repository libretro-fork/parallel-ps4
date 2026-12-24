/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_MODULE_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_MODULE_H

/* A DXIL module: an LLVM 3.7 module, built in storage the caller gives and
 * written as bitcode.
 *
 * DXIL is a subset of LLVM IR: scalar types, functions that are either
 * declared (the dx.op.* operations a shader calls) or defined with no
 * parameters (a shader's entry), constants, a small set of instructions,
 * and metadata that says what the shader is. That subset is what this
 * builds. What goes in is kept in tables (types, functions, constants,
 * metadata, instructions) and numbered when the module is written, as the
 * format numbers things in an order of its own: functions, then constants,
 * then each function's instructions.
 *
 * Nothing is allocated. dxil_module_init lays the tables out in the
 * caller's storage, each as large as the limits say; a table that runs out
 * marks the module failed (dxil_module_ok), and every call after that does
 * nothing and returns DXIL_NONE. dxil_module_reset empties the tables for
 * the next shader in the same storage.
 *
 * Equal types and equal constants are made once: asking again gives the
 * same handle. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define DXIL_NONE 0xffffffffu

typedef uint32_t dxil_type_t;  /* a type's place in its table */
typedef uint32_t dxil_value_t; /* a function, a constant or an instruction's result */
typedef uint32_t dxil_md_t;    /* a metadata node or string; 0 is null */
typedef uint32_t dxil_label_t; /* a basic block that can be branched to */

typedef struct dxil_module dxil_module_t;

/* How many of each the tables hold */
typedef struct dxil_limits {
    uint32_t types;
    uint32_t type_members; /* struct members and function parameters, all types together */
    uint32_t functions;
    uint32_t constants;
    uint32_t metadata;
    uint32_t metadata_operands; /* node operands, named nodes' included */
    uint32_t named;             /* named metadata */
    uint32_t instructions;
    uint32_t operands; /* instruction operands */
    uint32_t labels;
    uint32_t text; /* bytes of names and strings */
} dxil_limits_t;

/* The bytes of storage tables of these sizes take, 0 if that overflows */
size_t dxil_module_storage(const dxil_limits_t* limits);
/* Lays a module out in @storage (aligned for a uint64_t). NULL if @size is too small. */
dxil_module_t* dxil_module_init(void* storage, size_t size, const dxil_limits_t* limits);
void dxil_module_reset(dxil_module_t* module);
/* Nonzero while no table has run out and no call was given something it cannot take */
int dxil_module_ok(const dxil_module_t* module);

/* Types */
dxil_type_t dxil_type_void(dxil_module_t* module);
dxil_type_t dxil_type_int(dxil_module_t* module, unsigned bits);   /* 1, 8, 16, 32, 64 */
dxil_type_t dxil_type_float(dxil_module_t* module, unsigned bits); /* 16, 32, 64 */
dxil_type_t dxil_type_pointer(dxil_module_t* module, dxil_type_t to);
/* A pointer into the memory a compute shader's group shares */
dxil_type_t dxil_type_group_pointer(dxil_module_t* module, dxil_type_t to);
dxil_type_t dxil_type_array(dxil_module_t* module, dxil_type_t of, uint32_t count);
/* DXIL computes with no vectors; one is only what a resource's type says it holds */
dxil_type_t dxil_type_vector(dxil_module_t* module, dxil_type_t of, uint32_t count);
/* @name NULL: a literal struct, the same members giving the same type. Named: one type a
 * name. */
dxil_type_t dxil_type_struct(dxil_module_t* module, const char* name, const dxil_type_t* members,
                             unsigned count);
dxil_type_t dxil_type_function(dxil_module_t* module, dxil_type_t result,
                               const dxil_type_t* parameters, unsigned count);

/* A function of type @type (a function type). @defined: it gets a body (dxil_body_begin),
 * and then takes no parameters; else it is a declaration. */
dxil_value_t dxil_function(dxil_module_t* module, const char* name, dxil_type_t type,
                           int defined);

/* Memory the threads of a compute shader's group share, of type @type (an array): its value
 * is a pointer to it. A module has one at most. */
dxil_value_t dxil_group_shared(dxil_module_t* module, const char* name, dxil_type_t type);

/* What a function promises, any of these together: a reader may then drop or merge calls to
 * it. The dx.op functions have theirs given by the operation. */
enum dxil_function_attribute {
    DXIL_FUNCTION_NOUNWIND = 1,
    DXIL_FUNCTION_READNONE = 2, /* reads no memory: its result is its arguments' alone */
    DXIL_FUNCTION_READONLY = 4, /* writes no memory */
    DXIL_FUNCTION_NODUPLICATE = 8 /* a call of it must stay the one call it is */
};
void dxil_function_attributes(dxil_module_t* module, dxil_value_t function, unsigned attributes);

/* Constants. An integer's @value is its bits, sign-extended to 64 for a negative one. */
dxil_value_t dxil_const_int(dxil_module_t* module, dxil_type_t type, uint64_t value);
/* A float's @bits are its IEEE encoding at its own width (16, 32 or 64 bits) */
dxil_value_t dxil_const_float(dxil_module_t* module, dxil_type_t type, uint64_t bits);
dxil_value_t dxil_const_undef(dxil_module_t* module, dxil_type_t type);
/* Zero of any type */
dxil_value_t dxil_const_null(dxil_module_t* module, dxil_type_t type);
/* @count 32-bit words as one constant, an array of i32: what metadata carries a table in. The
 * words are kept, and count against the limit of instruction operands. */
dxil_value_t dxil_const_words(dxil_module_t* module, const uint32_t* words, uint32_t count);

/* The type of a value; a function's is the pointer to its function type */
dxil_type_t dxil_value_type(dxil_module_t* module, dxil_value_t value);

/* What the code written so far computes with beyond 32 bits, which a shader has to say of
 * itself: an instruction that gives or takes a 64-bit integer, one that gives or takes a
 * double, and of those with doubles one that divides or converts to or from an integer. */
#define DXIL_MODULE_COMPUTES_INT64 1u
#define DXIL_MODULE_COMPUTES_DOUBLE 2u
#define DXIL_MODULE_COMPUTES_DOUBLE_EXTENSION 4u
unsigned dxil_module_computes(const dxil_module_t* module);

/* Metadata */
dxil_md_t dxil_md_string(dxil_module_t* module, const char* text, size_t length);
dxil_md_t dxil_md_value(dxil_module_t* module, dxil_value_t value); /* a function or constant */
dxil_md_t dxil_md_node(dxil_module_t* module, const dxil_md_t* operands, unsigned count);
void dxil_md_named(dxil_module_t* module, const char* name, const dxil_md_t* operands,
                   unsigned count);

/* A function's body: from dxil_body_begin, which opens its entry block, to dxil_body_end.
 * Bodies are given in the order their functions were made. */
void dxil_body_begin(dxil_module_t* module, dxil_value_t function);
void dxil_body_end(dxil_module_t* module);
/* A block to branch to: made, branched to from anywhere in the body, and placed once, after
 * the instruction that ends the block before it */
dxil_label_t dxil_label(dxil_module_t* module);
void dxil_label_place(dxil_module_t* module, dxil_label_t label);

enum dxil_binop {
    DXIL_ADD = 0, /* the float forms by the operands' type */
    DXIL_SUB = 1,
    DXIL_MUL = 2,
    DXIL_UDIV = 3,
    DXIL_SDIV = 4, /* and the float divide */
    DXIL_UREM = 5,
    DXIL_SREM = 6, /* and the float remainder */
    DXIL_SHL = 7,
    DXIL_LSHR = 8,
    DXIL_ASHR = 9,
    DXIL_AND = 10,
    DXIL_OR = 11,
    DXIL_XOR = 12
};

enum dxil_cast {
    DXIL_TRUNC = 0,
    DXIL_ZEXT = 1,
    DXIL_SEXT = 2,
    DXIL_FPTOUI = 3,
    DXIL_FPTOSI = 4,
    DXIL_UITOFP = 5,
    DXIL_SITOFP = 6,
    DXIL_FPTRUNC = 7,
    DXIL_FPEXT = 8,
    DXIL_BITCAST = 11
};

enum dxil_compare {
    DXIL_FCMP_OEQ = 1,
    DXIL_FCMP_OGT = 2,
    DXIL_FCMP_OGE = 3,
    DXIL_FCMP_OLT = 4,
    DXIL_FCMP_OLE = 5,
    DXIL_FCMP_ONE = 6,
    DXIL_FCMP_ORD = 7,
    DXIL_FCMP_UNO = 8,
    DXIL_FCMP_UEQ = 9,
    DXIL_FCMP_UGT = 10,
    DXIL_FCMP_UGE = 11,
    DXIL_FCMP_ULT = 12,
    DXIL_FCMP_ULE = 13,
    DXIL_FCMP_UNE = 14,
    DXIL_ICMP_EQ = 32,
    DXIL_ICMP_NE = 33,
    DXIL_ICMP_UGT = 34,
    DXIL_ICMP_UGE = 35,
    DXIL_ICMP_ULT = 36,
    DXIL_ICMP_ULE = 37,
    DXIL_ICMP_SGT = 38,
    DXIL_ICMP_SGE = 39,
    DXIL_ICMP_SLT = 40,
    DXIL_ICMP_SLE = 41
};

/* Instructions, appended to the block being written. One with a result returns it; a call of
 * a function that returns nothing, and the ones that end a block, return DXIL_NONE. */
dxil_value_t dxil_inst_call(dxil_module_t* module, dxil_value_t function,
                            const dxil_value_t* arguments, unsigned count);
dxil_value_t dxil_inst_binop(dxil_module_t* module, enum dxil_binop op, dxil_value_t a,
                             dxil_value_t b);
dxil_value_t dxil_inst_cast(dxil_module_t* module, enum dxil_cast op, dxil_value_t value,
                            dxil_type_t to);
dxil_value_t dxil_inst_compare(dxil_module_t* module, enum dxil_compare op, dxil_value_t a,
                               dxil_value_t b);
dxil_value_t dxil_inst_select(dxil_module_t* module, dxil_value_t condition, dxil_value_t a,
                              dxil_value_t b);
/* A member of a struct value (what a dx.op that returns several things returns) */
dxil_value_t dxil_inst_extract(dxil_module_t* module, dxil_value_t aggregate, unsigned member);
/* A phi of @count incoming values, each set with dxil_phi_set before the body ends */
dxil_value_t dxil_inst_phi(dxil_module_t* module, dxil_type_t type, unsigned count);
void dxil_phi_set(dxil_module_t* module, dxil_value_t phi, unsigned index, dxil_value_t value,
                  dxil_label_t from);
/* The entry block as a phi's source: the one block that has no label */
#define DXIL_LABEL_ENTRY 0xfffffffeu
/* Element @index of the group's shared memory: a pointer, to load from, store to or change in
 * one step. The atomic ones give what was there; @op's numbers are LLVM's. */
enum dxil_atomic_rmw {
    DXIL_RMW_EXCHANGE = 0,
    DXIL_RMW_ADD = 1,
    DXIL_RMW_SUB = 2,
    DXIL_RMW_AND = 3,
    DXIL_RMW_OR = 5,
    DXIL_RMW_XOR = 6,
    DXIL_RMW_SIGNED_MAX = 7,
    DXIL_RMW_SIGNED_MIN = 8,
    DXIL_RMW_UNSIGNED_MAX = 9,
    DXIL_RMW_UNSIGNED_MIN = 10
};
dxil_value_t dxil_inst_element(dxil_module_t* module, dxil_value_t shared, dxil_value_t index);
dxil_value_t dxil_inst_load(dxil_module_t* module, dxil_value_t pointer);
void dxil_inst_store(dxil_module_t* module, dxil_value_t pointer, dxil_value_t value);
dxil_value_t dxil_inst_atomic(dxil_module_t* module, enum dxil_atomic_rmw op,
                              dxil_value_t pointer, dxil_value_t value);
/* @value put there only if @compare was */
dxil_value_t dxil_inst_atomic_compare(dxil_module_t* module, dxil_value_t pointer,
                                      dxil_value_t compare, dxil_value_t value);
void dxil_inst_ret(dxil_module_t* module, dxil_value_t value); /* DXIL_NONE: returns nothing */
void dxil_inst_branch(dxil_module_t* module, dxil_label_t to);
void dxil_inst_branch_if(dxil_module_t* module, dxil_value_t condition, dxil_label_t if_true,
                         dxil_label_t if_false);

/* Writes the module as bitcode into @out. Returns its size (a multiple of 4), or 0 when the
 * module is not ok, a body is open, a label was branched to and never placed, or it does not
 * fit @capacity. */
size_t dxil_module_write(dxil_module_t* module, void* out, size_t capacity);

RETRO_END_DECLS

#endif
