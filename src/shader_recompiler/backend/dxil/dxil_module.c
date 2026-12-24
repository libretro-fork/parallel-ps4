/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_bitstream.h"
#include "shader_recompiler/backend/dxil/dxil_module.h"

/* A value handle: which table in the top bits, the place in it below */
#define VALUE_FUNCTION 0x20000000u
#define VALUE_CONSTANT 0x40000000u
#define VALUE_INSTRUCTION 0x60000000u
#define VALUE_GLOBAL 0x80000000u
#define VALUE_KIND 0xe0000000u
#define VALUE_INDEX 0x1fffffffu

enum type_kind {
    TYPE_VOID,
    TYPE_INT,
    TYPE_FLOAT,
    TYPE_POINTER,
    TYPE_ARRAY,
    TYPE_STRUCT,
    TYPE_FUNCTION,
    TYPE_VECTOR
};

enum constant_kind { CONSTANT_INT, CONSTANT_FLOAT, CONSTANT_UNDEF, CONSTANT_NULL, CONSTANT_WORDS };

enum metadata_kind { METADATA_STRING, METADATA_VALUE, METADATA_NODE };

enum inst_kind {
    INST_CALL,
    INST_BINOP,
    INST_CAST,
    INST_COMPARE,
    INST_SELECT,
    INST_EXTRACT,
    INST_PHI,
    INST_ELEMENT,
    INST_LOAD,
    INST_STORE,
    INST_ATOMIC,
    INST_ATOMIC_COMPARE,
    INST_RET,
    INST_BRANCH,
    INST_BRANCH_IF
};

typedef struct module_type {
    uint32_t kind;
    uint32_t a;        /* bits; what is pointed to; the element; a function's result */
    uint32_t b;        /* an array's count; a named struct's name, as a place in the text; a
                        * pointer's address space */
    uint32_t name_len; /* nonzero: a named struct */
    uint32_t first;    /* members or parameters, in type_members */
    uint32_t count;
} module_type_t;

typedef struct module_function {
    uint32_t type;
    uint32_t name;
    uint32_t name_len;
    uint32_t defined;
    uint32_t has_body;
    uint32_t first; /* its instructions */
    uint32_t end;
    uint32_t blocks;
    uint32_t attributes; /* enum dxil_function_attribute */
} module_function_t;

typedef struct module_constant {
    uint64_t value;
    uint32_t type;
    uint32_t kind;
} module_constant_t;

typedef struct module_metadata {
    uint32_t kind;
    uint32_t a; /* a string's text; a value; a node's first operand */
    uint32_t b; /* a string's length; a node's count */
} module_metadata_t;

typedef struct module_named {
    uint32_t name;
    uint32_t name_len;
    uint32_t first;
    uint32_t count;
} module_named_t;

typedef struct module_inst {
    uint32_t kind;
    uint32_t sub;  /* the operation of a binop, cast or compare */
    uint32_t type; /* its result's, DXIL_NONE if it has none */
    uint32_t first;
    uint32_t count;
} module_inst_t;

struct dxil_module {
    dxil_limits_t limits;
    /* The tables, in the storage after this */
    module_constant_t* constants;
    module_type_t* types;
    uint32_t* type_members;
    module_function_t* functions;
    uint32_t* constant_slots; /* constants by hash: a place in the table plus one, 0 empty */
    module_metadata_t* metadata;
    uint32_t* metadata_operands;
    module_named_t* named;
    module_inst_t* insts;
    uint32_t* operands;
    uint32_t* labels;  /* the block a label was placed as, DXIL_NONE until then */
    uint32_t* numbers; /* scratch for the writer: an instruction's value number */
    char* text;
    uint32_t constant_slot_count; /* a power of two */
    uint32_t type_count;
    uint32_t type_member_count;
    uint32_t function_count;
    uint32_t constant_count;
    uint32_t metadata_count;
    uint32_t metadata_operand_count;
    uint32_t named_count;
    uint32_t inst_count;
    uint32_t operand_count;
    uint32_t label_count;
    uint32_t text_count;
    uint32_t body;       /* the function whose body is being given, DXIL_NONE: none */
    uint32_t block_open; /* the block being written has not been ended */
    uint32_t bodies;     /* functions whose body is done: the next has to be at or after it */
    /* The memory a group shares, if there is any: its type, DXIL_NONE for none */
    uint32_t shared_type;
    uint32_t shared_name;
    uint32_t shared_name_len;
    uint32_t shared_count; /* 1 when there is, which is how many globals come before the
                            * functions among the values' numbers */
    /* For the writer: the attribute list (from 1) of each combination of attributes in use */
    uint8_t attribute_lists[16];
    int failed;
};

static size_t align8(size_t size) {
    return (size + 7) & ~(size_t)7;
}

static uint32_t slots_for(uint32_t constants) {
    uint32_t slots = 16;
    while (slots < constants * 2u && slots < 0x40000000u) {
        slots <<= 1;
    }
    return slots;
}

/* The tables one after another; @module NULL only sizes them */
static size_t layout(dxil_module_t* module, const dxil_limits_t* limits) {
    char* const base = (char*)module;
    const uint32_t slots = slots_for(limits->constants);
    uint64_t at = align8(sizeof(dxil_module_t));
#define TABLE(field, type, count)                                                                  \
    if (module) {                                                                                  \
        module->field = (type*)(base + (size_t)at);                                                \
    }                                                                                              \
    at = (at + (uint64_t)(count) * sizeof(type) + 7) & ~(uint64_t)7
    TABLE(constants, module_constant_t, limits->constants);
    TABLE(types, module_type_t, limits->types);
    TABLE(type_members, uint32_t, limits->type_members);
    TABLE(functions, module_function_t, limits->functions);
    TABLE(constant_slots, uint32_t, slots);
    TABLE(metadata, module_metadata_t, limits->metadata);
    TABLE(metadata_operands, uint32_t, limits->metadata_operands);
    TABLE(named, module_named_t, limits->named);
    TABLE(insts, module_inst_t, limits->instructions);
    TABLE(operands, uint32_t, limits->operands);
    TABLE(labels, uint32_t, limits->labels);
    TABLE(numbers, uint32_t, limits->instructions);
    TABLE(text, char, limits->text);
#undef TABLE
    if (at > (uint64_t)(~(size_t)0) / 2) {
        return 0;
    }
    return (size_t)at;
}

size_t dxil_module_storage(const dxil_limits_t* limits) {
    /* The handles keep 29 bits for a place in a table */
    if (limits->functions > VALUE_INDEX || limits->constants > VALUE_INDEX ||
        limits->instructions > VALUE_INDEX) {
        return 0;
    }
    return layout(NULL, limits);
}

dxil_module_t* dxil_module_init(void* storage, size_t size, const dxil_limits_t* limits) {
    dxil_module_t* const module = (dxil_module_t*)storage;
    const size_t needed = dxil_module_storage(limits);
    if (!storage || needed == 0 || size < needed) {
        return NULL;
    }
    module->limits = *limits;
    module->constant_slot_count = slots_for(limits->constants);
    layout(module, limits);
    dxil_module_reset(module);
    return module;
}

void dxil_module_reset(dxil_module_t* module) {
    module->type_count = 0;
    module->type_member_count = 0;
    module->function_count = 0;
    module->constant_count = 0;
    module->metadata_count = 0;
    module->metadata_operand_count = 0;
    module->named_count = 0;
    module->inst_count = 0;
    module->operand_count = 0;
    module->label_count = 0;
    module->text_count = 0;
    module->body = DXIL_NONE;
    module->block_open = 0;
    module->bodies = 0;
    module->shared_type = DXIL_NONE;
    module->shared_name = 0;
    module->shared_name_len = 0;
    module->shared_count = 0;
    module->failed = 0;
    memset(module->constant_slots, 0, (size_t)module->constant_slot_count * sizeof(uint32_t));
}

int dxil_module_ok(const dxil_module_t* module) {
    return !module->failed;
}

static uint32_t fail(dxil_module_t* module) {
    module->failed = 1;
    return DXIL_NONE;
}

static int type_valid(const dxil_module_t* module, dxil_type_t type) {
    return type < module->type_count;
}

/* Text kept for a name or a string: its place, DXIL_NONE if the text table is full */
static uint32_t keep_text(dxil_module_t* module, const char* text, size_t length) {
    const uint32_t at = module->text_count;
    if (length > module->limits.text - at) {
        return fail(module);
    }
    if (length != 0) {
        memcpy(module->text + at, text, length);
    }
    module->text_count = at + (uint32_t)length;
    return at;
}

/* Types */

static dxil_type_t type_find(const dxil_module_t* module, uint32_t kind, uint32_t a, uint32_t b,
                             const dxil_type_t* members, unsigned count) {
    uint32_t i;
    for (i = 0; i < module->type_count; i++) {
        const module_type_t* const type = &module->types[i];
        if (type->kind == kind && type->a == a && type->b == b && type->count == count &&
            type->name_len == 0 &&
            (count == 0 || memcmp(module->type_members + type->first, members,
                                  count * sizeof(uint32_t)) == 0)) {
            return i;
        }
    }
    return DXIL_NONE;
}

static dxil_type_t type_make(dxil_module_t* module, uint32_t kind, uint32_t a, uint32_t b,
                             const dxil_type_t* members, unsigned count, int find) {
    module_type_t* type;
    dxil_type_t found;
    unsigned i;
    if (module->failed) {
        return DXIL_NONE;
    }
    for (i = 0; i < count; i++) {
        if (!type_valid(module, members[i])) {
            return fail(module);
        }
    }
    if (find) {
        found = type_find(module, kind, a, b, members, count);
        if (found != DXIL_NONE) {
            return found;
        }
    }
    if (module->type_count >= module->limits.types ||
        count > module->limits.type_members - module->type_member_count) {
        return fail(module);
    }
    type = &module->types[module->type_count];
    type->kind = kind;
    type->a = a;
    type->b = b;
    type->name_len = 0;
    type->first = module->type_member_count;
    type->count = count;
    if (count != 0) {
        memcpy(module->type_members + type->first, members, count * sizeof(uint32_t));
        module->type_member_count += count;
    }
    return module->type_count++;
}

dxil_type_t dxil_type_void(dxil_module_t* module) {
    return type_make(module, TYPE_VOID, 0, 0, NULL, 0, 1);
}

dxil_type_t dxil_type_int(dxil_module_t* module, unsigned bits) {
    if (bits != 1 && bits != 8 && bits != 16 && bits != 32 && bits != 64) {
        return fail(module);
    }
    return type_make(module, TYPE_INT, bits, 0, NULL, 0, 1);
}

dxil_type_t dxil_type_float(dxil_module_t* module, unsigned bits) {
    if (bits != 16 && bits != 32 && bits != 64) {
        return fail(module);
    }
    return type_make(module, TYPE_FLOAT, bits, 0, NULL, 0, 1);
}

dxil_type_t dxil_type_pointer(dxil_module_t* module, dxil_type_t to) {
    if (module->failed || !type_valid(module, to)) {
        return fail(module);
    }
    return type_make(module, TYPE_POINTER, to, 0, NULL, 0, 1);
}

/* The address space of the memory a group shares */
#define GROUP_ADDRESS_SPACE 3u

dxil_type_t dxil_type_group_pointer(dxil_module_t* module, dxil_type_t to) {
    if (module->failed || !type_valid(module, to)) {
        return fail(module);
    }
    return type_make(module, TYPE_POINTER, to, GROUP_ADDRESS_SPACE, NULL, 0, 1);
}

dxil_type_t dxil_type_array(dxil_module_t* module, dxil_type_t of, uint32_t count) {
    if (module->failed || !type_valid(module, of)) {
        return fail(module);
    }
    return type_make(module, TYPE_ARRAY, of, count, NULL, 0, 1);
}

dxil_type_t dxil_type_vector(dxil_module_t* module, dxil_type_t of, uint32_t count) {
    if (module->failed || !type_valid(module, of) || count == 0) {
        return fail(module);
    }
    return type_make(module, TYPE_VECTOR, of, count, NULL, 0, 1);
}

dxil_type_t dxil_type_struct(dxil_module_t* module, const char* name, const dxil_type_t* members,
                             unsigned count) {
    dxil_type_t type;
    size_t length;
    uint32_t text;
    if (!name) {
        return type_make(module, TYPE_STRUCT, 0, 0, members, count, 1);
    }
    length = strlen(name);
    if (module->failed || length == 0) {
        return fail(module);
    }
    text = keep_text(module, name, length);
    type = type_make(module, TYPE_STRUCT, 0, 0, members, count, 0);
    if (type == DXIL_NONE) {
        return DXIL_NONE;
    }
    module->types[type].b = text;
    module->types[type].name_len = (uint32_t)length;
    return type;
}

dxil_type_t dxil_type_function(dxil_module_t* module, dxil_type_t result,
                               const dxil_type_t* parameters, unsigned count) {
    if (module->failed || !type_valid(module, result)) {
        return fail(module);
    }
    return type_make(module, TYPE_FUNCTION, result, 0, parameters, count, 1);
}

/* Functions */

dxil_value_t dxil_function(dxil_module_t* module, const char* name, dxil_type_t type,
                           int defined) {
    module_function_t* function;
    const size_t length = name ? strlen(name) : 0;
    uint32_t text;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (length == 0 || !type_valid(module, type) || module->types[type].kind != TYPE_FUNCTION ||
        (defined && module->types[type].count != 0) ||
        module->function_count >= module->limits.functions) {
        return fail(module);
    }
    text = keep_text(module, name, length);
    if (text == DXIL_NONE) {
        return DXIL_NONE;
    }
    function = &module->functions[module->function_count];
    function->type = type;
    function->name = text;
    function->name_len = (uint32_t)length;
    function->defined = defined != 0;
    function->has_body = 0;
    function->first = 0;
    function->end = 0;
    function->blocks = 0;
    function->attributes = 0;
    return VALUE_FUNCTION | module->function_count++;
}

dxil_value_t dxil_group_shared(dxil_module_t* module, const char* name, dxil_type_t type) {
    const size_t length = name ? strlen(name) : 0;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (length == 0 || !type_valid(module, type) || module->types[type].kind != TYPE_ARRAY ||
        module->shared_count != 0 || dxil_type_group_pointer(module, type) == DXIL_NONE) {
        return fail(module);
    }
    module->shared_name = keep_text(module, name, length);
    if (module->shared_name == DXIL_NONE) {
        return DXIL_NONE;
    }
    module->shared_name_len = (uint32_t)length;
    module->shared_type = type;
    module->shared_count = 1;
    return VALUE_GLOBAL;
}

void dxil_function_attributes(dxil_module_t* module, dxil_value_t function, unsigned attributes) {
    if (module->failed) {
        return;
    }
    if ((function & VALUE_KIND) != VALUE_FUNCTION ||
        (function & VALUE_INDEX) >= module->function_count || attributes > 15 ||
        (attributes & (DXIL_FUNCTION_READNONE | DXIL_FUNCTION_READONLY)) ==
            (DXIL_FUNCTION_READNONE | DXIL_FUNCTION_READONLY)) {
        fail(module);
        return;
    }
    module->functions[function & VALUE_INDEX].attributes = attributes;
}

/* Constants */

static uint32_t constant_hash(uint32_t type, uint32_t kind, uint64_t value) {
    uint64_t h = value * 0x9e3779b97f4a7c15ull;
    h ^= ((uint64_t)type << 8 | kind) * 0xc2b2ae3d27d4eb4full;
    return (uint32_t)(h >> 32);
}

static dxil_value_t constant_make(dxil_module_t* module, dxil_type_t type, uint32_t kind,
                                  uint64_t value) {
    uint32_t slot;
    module_constant_t* constant;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!type_valid(module, type)) {
        return fail(module);
    }
    slot = constant_hash(type, kind, value) & (module->constant_slot_count - 1);
    /* The slots are twice the constants at least: an empty one is always met */
    while (module->constant_slots[slot] != 0) {
        constant = &module->constants[module->constant_slots[slot] - 1];
        if (constant->value == value && constant->type == type && constant->kind == kind) {
            return VALUE_CONSTANT | (module->constant_slots[slot] - 1);
        }
        slot = (slot + 1) & (module->constant_slot_count - 1);
    }
    if (module->constant_count >= module->limits.constants) {
        return fail(module);
    }
    constant = &module->constants[module->constant_count];
    constant->value = value;
    constant->type = type;
    constant->kind = kind;
    module->constant_slots[slot] = module->constant_count + 1;
    return VALUE_CONSTANT | module->constant_count++;
}

dxil_value_t dxil_const_int(dxil_module_t* module, dxil_type_t type, uint64_t value) {
    unsigned bits;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!type_valid(module, type) || module->types[type].kind != TYPE_INT) {
        return fail(module);
    }
    /* One constant a value: kept sign-extended from the type's width, whatever was above it */
    bits = module->types[type].a;
    if (bits < 64) {
        value &= ((uint64_t)1 << bits) - 1;
        if (bits > 1 && (value >> (bits - 1)) != 0) {
            value |= ~(((uint64_t)1 << bits) - 1);
        }
    }
    return constant_make(module, type, CONSTANT_INT, value);
}

dxil_value_t dxil_const_float(dxil_module_t* module, dxil_type_t type, uint64_t bits) {
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!type_valid(module, type) || module->types[type].kind != TYPE_FLOAT) {
        return fail(module);
    }
    if (module->types[type].a < 64) {
        bits &= ((uint64_t)1 << module->types[type].a) - 1;
    }
    return constant_make(module, type, CONSTANT_FLOAT, bits);
}

dxil_value_t dxil_const_undef(dxil_module_t* module, dxil_type_t type) {
    return constant_make(module, type, CONSTANT_UNDEF, 0);
}

dxil_value_t dxil_const_null(dxil_module_t* module, dxil_type_t type) {
    return constant_make(module, type, CONSTANT_NULL, 0);
}

static int value_valid(const dxil_module_t* module, dxil_value_t value) {
    const uint32_t index = value & VALUE_INDEX;
    switch (value & VALUE_KIND) {
    case VALUE_FUNCTION:
        return index < module->function_count;
    case VALUE_CONSTANT:
        return index < module->constant_count;
    case VALUE_GLOBAL:
        return index < module->shared_count;
    case VALUE_INSTRUCTION:
        /* Only of the body being written: another function's results are not this one's */
        return module->body != DXIL_NONE && index >= module->functions[module->body].first &&
               index < module->inst_count && module->insts[index].type != DXIL_NONE;
    default:
        return 0;
    }
}

dxil_type_t dxil_value_type(dxil_module_t* module, dxil_value_t value) {
    const uint32_t index = value & VALUE_INDEX;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!value_valid(module, value)) {
        return fail(module);
    }
    switch (value & VALUE_KIND) {
    case VALUE_FUNCTION:
        return dxil_type_pointer(module, module->functions[index].type);
    case VALUE_CONSTANT:
        return module->constants[index].type;
    case VALUE_GLOBAL:
        return dxil_type_group_pointer(module, module->shared_type);
    default:
        return module->insts[index].type;
    }
}

static unsigned type_wide(const dxil_module_t* module, uint32_t type) {
    if (type == DXIL_NONE || type >= module->type_count) {
        return 0;
    }
    if (module->types[type].kind == TYPE_INT && module->types[type].a == 64) {
        return DXIL_MODULE_COMPUTES_INT64;
    }
    if (module->types[type].kind == TYPE_FLOAT && module->types[type].a == 64) {
        return DXIL_MODULE_COMPUTES_DOUBLE;
    }
    return 0;
}

unsigned dxil_module_computes(const dxil_module_t* module) {
    unsigned computes = 0;
    uint32_t i;
    uint32_t n;
    for (i = 0; i < module->inst_count; i++) {
        const module_inst_t* const inst = &module->insts[i];
        unsigned wide = type_wide(module, inst->type);
        /* The operands that are values: of a call all after the function, of a phi every
         * other one, of an extract and a conditional branch the first, of a branch none */
        uint32_t first = 0;
        uint32_t count = inst->count;
        uint32_t step = 1;
        switch (inst->kind) {
        case INST_CALL:
            first = 1;
            break;
        case INST_PHI:
            step = 2;
            break;
        case INST_EXTRACT:
        case INST_BRANCH_IF:
            count = 1;
            break;
        case INST_BRANCH:
            count = 0;
            break;
        default:
            break;
        }
        for (n = first; n < count; n += step) {
            const uint32_t value = module->operands[inst->first + n];
            const uint32_t index = value & VALUE_INDEX;
            if (value == DXIL_NONE) {
                continue;
            }
            if ((value & VALUE_KIND) == VALUE_CONSTANT) {
                if (index < module->constant_count) {
                    wide |= type_wide(module, module->constants[index].type);
                }
            } else if ((value & VALUE_KIND) == VALUE_INSTRUCTION && index < module->inst_count) {
                wide |= type_wide(module, module->insts[index].type);
            }
        }
        computes |= wide;
        if ((wide & DXIL_MODULE_COMPUTES_DOUBLE) &&
            ((inst->kind == INST_BINOP && inst->sub == (uint32_t)DXIL_SDIV) ||
             (inst->kind == INST_CAST &&
              (inst->sub == (uint32_t)DXIL_FPTOUI || inst->sub == (uint32_t)DXIL_FPTOSI ||
               inst->sub == (uint32_t)DXIL_UITOFP || inst->sub == (uint32_t)DXIL_SITOFP)))) {
            computes |= DXIL_MODULE_COMPUTES_DOUBLE_EXTENSION;
        }
    }
    return computes;
}

/* Metadata */

static dxil_md_t metadata_make(dxil_module_t* module, uint32_t kind, uint32_t a, uint32_t b) {
    module_metadata_t* metadata;
    if (module->metadata_count >= module->limits.metadata) {
        fail(module);
        return 0;
    }
    metadata = &module->metadata[module->metadata_count];
    metadata->kind = kind;
    metadata->a = a;
    metadata->b = b;
    return ++module->metadata_count;
}

dxil_md_t dxil_md_string(dxil_module_t* module, const char* text, size_t length) {
    uint32_t at;
    if (module->failed) {
        return 0;
    }
    at = keep_text(module, text, length);
    if (at == DXIL_NONE) {
        return 0;
    }
    return metadata_make(module, METADATA_STRING, at, (uint32_t)length);
}

dxil_md_t dxil_md_value(dxil_module_t* module, dxil_value_t value) {
    if (module->failed) {
        return 0;
    }
    /* A function or a constant: an instruction's result is no module-level metadata. The
     * function's type, a pointer, is made now, so that the writer adds no type. */
    if ((value & VALUE_KIND) == VALUE_INSTRUCTION || !value_valid(module, value) ||
        dxil_value_type(module, value) == DXIL_NONE) {
        fail(module);
        return 0;
    }
    return metadata_make(module, METADATA_VALUE, value, 0);
}

static int metadata_operands_keep(dxil_module_t* module, const dxil_md_t* operands,
                                  unsigned count) {
    unsigned i;
    if (count > module->limits.metadata_operands - module->metadata_operand_count) {
        fail(module);
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (operands[i] > module->metadata_count) {
            fail(module);
            return 0;
        }
    }
    if (count != 0) {
        memcpy(module->metadata_operands + module->metadata_operand_count, operands,
               count * sizeof(uint32_t));
    }
    module->metadata_operand_count += count;
    return 1;
}

dxil_md_t dxil_md_node(dxil_module_t* module, const dxil_md_t* operands, unsigned count) {
    const uint32_t first = module->metadata_operand_count;
    if (module->failed || !metadata_operands_keep(module, operands, count)) {
        return 0;
    }
    return metadata_make(module, METADATA_NODE, first, count);
}

void dxil_md_named(dxil_module_t* module, const char* name, const dxil_md_t* operands,
                   unsigned count) {
    const uint32_t first = module->metadata_operand_count;
    const size_t length = name ? strlen(name) : 0;
    module_named_t* named;
    unsigned i;
    uint32_t text;
    if (module->failed) {
        return;
    }
    if (length == 0 || module->named_count >= module->limits.named) {
        fail(module);
        return;
    }
    /* A named node's operands are nodes, none of them null */
    for (i = 0; i < count; i++) {
        if (operands[i] == 0 || operands[i] > module->metadata_count ||
            module->metadata[operands[i] - 1].kind != METADATA_NODE) {
            fail(module);
            return;
        }
    }
    text = keep_text(module, name, length);
    if (text == DXIL_NONE || !metadata_operands_keep(module, operands, count)) {
        return;
    }
    named = &module->named[module->named_count++];
    named->name = text;
    named->name_len = (uint32_t)length;
    named->first = first;
    named->count = count;
}

/* Bodies */

void dxil_body_begin(dxil_module_t* module, dxil_value_t function) {
    const uint32_t index = function & VALUE_INDEX;
    module_function_t* body;
    if (module->failed) {
        return;
    }
    if ((function & VALUE_KIND) != VALUE_FUNCTION || index >= module->function_count ||
        module->body != DXIL_NONE || index < module->bodies) {
        fail(module);
        return;
    }
    body = &module->functions[index];
    if (!body->defined || body->has_body) {
        fail(module);
        return;
    }
    body->first = module->inst_count;
    body->blocks = 1;
    module->body = index;
    module->block_open = 1;
}

void dxil_body_end(dxil_module_t* module) {
    module_function_t* body;
    uint32_t i;
    uint32_t j;
    if (module->failed) {
        return;
    }
    if (module->body == DXIL_NONE || module->block_open) {
        fail(module);
        return;
    }
    body = &module->functions[module->body];
    /* Every phi has all its incoming values */
    for (i = body->first; i < module->inst_count; i++) {
        if (module->insts[i].kind == INST_PHI) {
            for (j = 0; j < module->insts[i].count; j++) {
                if (module->operands[module->insts[i].first + j] == DXIL_NONE) {
                    fail(module);
                    return;
                }
            }
        }
    }
    body->end = module->inst_count;
    body->has_body = 1;
    module->bodies = module->body + 1;
    module->body = DXIL_NONE;
}

dxil_label_t dxil_label(dxil_module_t* module) {
    if (module->failed) {
        return DXIL_NONE;
    }
    if (module->body == DXIL_NONE || module->label_count >= module->limits.labels) {
        return fail(module);
    }
    module->labels[module->label_count] = DXIL_NONE;
    return module->label_count++;
}

void dxil_label_place(dxil_module_t* module, dxil_label_t label) {
    if (module->failed) {
        return;
    }
    if (module->body == DXIL_NONE || module->block_open || label >= module->label_count ||
        module->labels[label] != DXIL_NONE) {
        fail(module);
        return;
    }
    module->labels[label] = module->functions[module->body].blocks++;
    module->block_open = 1;
}

/* An instruction with room for @count operands, NULL if it cannot be had */
static module_inst_t* inst_make(dxil_module_t* module, uint32_t kind, uint32_t sub, uint32_t type,
                                unsigned count) {
    module_inst_t* inst;
    if (module->body == DXIL_NONE || !module->block_open ||
        module->inst_count >= module->limits.instructions ||
        count > module->limits.operands - module->operand_count) {
        fail(module);
        return NULL;
    }
    inst = &module->insts[module->inst_count++];
    inst->kind = kind;
    inst->sub = sub;
    inst->type = type;
    inst->first = module->operand_count;
    inst->count = count;
    module->operand_count += count;
    return inst;
}

static dxil_value_t inst_value(const dxil_module_t* module, const module_inst_t* inst) {
    return inst->type == DXIL_NONE ? DXIL_NONE
                                   : VALUE_INSTRUCTION | (uint32_t)(inst - module->insts);
}

static int label_valid(const dxil_module_t* module, dxil_label_t label) {
    return label < module->label_count;
}

dxil_value_t dxil_inst_call(dxil_module_t* module, dxil_value_t function,
                            const dxil_value_t* arguments, unsigned count) {
    const module_type_t* type;
    module_inst_t* inst;
    uint32_t result;
    unsigned i;
    if (module->failed) {
        return DXIL_NONE;
    }
    if ((function & VALUE_KIND) != VALUE_FUNCTION || !value_valid(module, function)) {
        return fail(module);
    }
    type = &module->types[module->functions[function & VALUE_INDEX].type];
    if (type->count != count) {
        return fail(module);
    }
    for (i = 0; i < count; i++) {
        if (!value_valid(module, arguments[i]) ||
            dxil_value_type(module, arguments[i]) != module->type_members[type->first + i]) {
            return fail(module);
        }
    }
    result = module->types[type->a].kind == TYPE_VOID ? DXIL_NONE : type->a;
    inst = inst_make(module, INST_CALL, 0, result, count + 1);
    if (!inst) {
        return DXIL_NONE;
    }
    module->operands[inst->first] = function;
    if (count != 0) {
        memcpy(module->operands + inst->first + 1, arguments, count * sizeof(uint32_t));
    }
    return inst_value(module, inst);
}

dxil_value_t dxil_inst_binop(dxil_module_t* module, enum dxil_binop op, dxil_value_t a,
                             dxil_value_t b) {
    module_inst_t* inst;
    dxil_type_t type;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!value_valid(module, a) || !value_valid(module, b)) {
        return fail(module);
    }
    type = dxil_value_type(module, a);
    if (type != dxil_value_type(module, b) || (unsigned)op > DXIL_XOR ||
        (module->types[type].kind != TYPE_INT && module->types[type].kind != TYPE_FLOAT)) {
        return fail(module);
    }
    inst = inst_make(module, INST_BINOP, (uint32_t)op, type, 2);
    if (!inst) {
        return DXIL_NONE;
    }
    module->operands[inst->first] = a;
    module->operands[inst->first + 1] = b;
    return inst_value(module, inst);
}

dxil_value_t dxil_inst_cast(dxil_module_t* module, enum dxil_cast op, dxil_value_t value,
                            dxil_type_t to) {
    module_inst_t* inst;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!value_valid(module, value) || !type_valid(module, to) || (unsigned)op > DXIL_BITCAST) {
        return fail(module);
    }
    inst = inst_make(module, INST_CAST, (uint32_t)op, to, 1);
    if (!inst) {
        return DXIL_NONE;
    }
    module->operands[inst->first] = value;
    return inst_value(module, inst);
}

dxil_value_t dxil_inst_compare(dxil_module_t* module, enum dxil_compare op, dxil_value_t a,
                               dxil_value_t b) {
    module_inst_t* inst;
    dxil_type_t bit;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!value_valid(module, a) || !value_valid(module, b) ||
        dxil_value_type(module, a) != dxil_value_type(module, b)) {
        return fail(module);
    }
    bit = dxil_type_int(module, 1);
    if (bit == DXIL_NONE) {
        return DXIL_NONE;
    }
    inst = inst_make(module, INST_COMPARE, (uint32_t)op, bit, 2);
    if (!inst) {
        return DXIL_NONE;
    }
    module->operands[inst->first] = a;
    module->operands[inst->first + 1] = b;
    return inst_value(module, inst);
}

dxil_value_t dxil_inst_select(dxil_module_t* module, dxil_value_t condition, dxil_value_t a,
                              dxil_value_t b) {
    module_inst_t* inst;
    dxil_type_t type;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!value_valid(module, condition) || !value_valid(module, a) || !value_valid(module, b)) {
        return fail(module);
    }
    type = dxil_value_type(module, a);
    if (type != dxil_value_type(module, b) ||
        dxil_value_type(module, condition) != dxil_type_int(module, 1)) {
        return fail(module);
    }
    inst = inst_make(module, INST_SELECT, 0, type, 3);
    if (!inst) {
        return DXIL_NONE;
    }
    module->operands[inst->first] = condition;
    module->operands[inst->first + 1] = a;
    module->operands[inst->first + 2] = b;
    return inst_value(module, inst);
}

dxil_value_t dxil_inst_extract(dxil_module_t* module, dxil_value_t aggregate, unsigned member) {
    const module_type_t* type;
    module_inst_t* inst;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!value_valid(module, aggregate)) {
        return fail(module);
    }
    type = &module->types[dxil_value_type(module, aggregate)];
    if (type->kind != TYPE_STRUCT || member >= type->count) {
        return fail(module);
    }
    inst = inst_make(module, INST_EXTRACT, 0, module->type_members[type->first + member], 2);
    if (!inst) {
        return DXIL_NONE;
    }
    module->operands[inst->first] = aggregate;
    module->operands[inst->first + 1] = member;
    return inst_value(module, inst);
}

dxil_value_t dxil_inst_phi(dxil_module_t* module, dxil_type_t type, unsigned count) {
    module_inst_t* inst;
    unsigned i;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!type_valid(module, type) || count == 0 || count > 0x7fffffu) {
        return fail(module);
    }
    inst = inst_make(module, INST_PHI, 0, type, count * 2);
    if (!inst) {
        return DXIL_NONE;
    }
    for (i = 0; i < count * 2; i++) {
        module->operands[inst->first + i] = DXIL_NONE;
    }
    return inst_value(module, inst);
}

void dxil_phi_set(dxil_module_t* module, dxil_value_t phi, unsigned index, dxil_value_t value,
                  dxil_label_t from) {
    module_inst_t* inst;
    if (module->failed) {
        return;
    }
    if ((phi & VALUE_KIND) != VALUE_INSTRUCTION || !value_valid(module, phi) ||
        !value_valid(module, value) ||
        (from != DXIL_LABEL_ENTRY && !label_valid(module, from))) {
        fail(module);
        return;
    }
    inst = &module->insts[phi & VALUE_INDEX];
    if (inst->kind != INST_PHI || index >= inst->count / 2 ||
        dxil_value_type(module, value) != inst->type) {
        fail(module);
        return;
    }
    module->operands[inst->first + index * 2] = value;
    module->operands[inst->first + index * 2 + 1] = from;
}

dxil_value_t dxil_inst_element(dxil_module_t* module, dxil_value_t shared, dxil_value_t index) {
    module_inst_t* inst;
    dxil_type_t pointer;
    dxil_type_t word;
    dxil_value_t zero;
    if (module->failed) {
        return DXIL_NONE;
    }
    if ((shared & VALUE_KIND) != VALUE_GLOBAL || !value_valid(module, shared) ||
        !value_valid(module, index)) {
        return fail(module);
    }
    word = dxil_type_int(module, 32);
    pointer = dxil_type_group_pointer(module, module->types[module->shared_type].a);
    zero = dxil_const_int(module, word, 0);
    if (module->failed || dxil_value_type(module, index) != word) {
        return fail(module);
    }
    inst = inst_make(module, INST_ELEMENT, 0, pointer, 3);
    if (!inst) {
        return DXIL_NONE;
    }
    module->operands[inst->first] = shared;
    module->operands[inst->first + 1] = zero;
    module->operands[inst->first + 2] = index;
    return inst_value(module, inst);
}

/* What @pointer points to, if it is a pointer into the group's memory; DXIL_NONE if not */
static dxil_type_t group_pointed(dxil_module_t* module, dxil_value_t pointer) {
    dxil_type_t type;
    if (module->failed || !value_valid(module, pointer)) {
        return DXIL_NONE;
    }
    type = dxil_value_type(module, pointer);
    if (type == DXIL_NONE || module->types[type].kind != TYPE_POINTER ||
        module->types[type].b != GROUP_ADDRESS_SPACE) {
        return DXIL_NONE;
    }
    return module->types[type].a;
}

static dxil_value_t inst_of_pointer(dxil_module_t* module, uint32_t kind, uint32_t sub,
                                    dxil_type_t type, const dxil_value_t* operands,
                                    unsigned count) {
    module_inst_t* const inst = inst_make(module, kind, sub, type, count);
    if (!inst) {
        return DXIL_NONE;
    }
    memcpy(module->operands + inst->first, operands, count * sizeof(uint32_t));
    return inst_value(module, inst);
}

/* Whether @value can be put where @pointer points */
static int group_takes(dxil_module_t* module, dxil_value_t pointer, dxil_value_t value) {
    const dxil_type_t of = group_pointed(module, pointer);
    return of != DXIL_NONE && value_valid(module, value) &&
           dxil_value_type(module, value) == of;
}

dxil_value_t dxil_inst_load(dxil_module_t* module, dxil_value_t pointer) {
    const dxil_type_t of = group_pointed(module, pointer);
    if (of == DXIL_NONE) {
        return fail(module);
    }
    return inst_of_pointer(module, INST_LOAD, 0, of, &pointer, 1);
}

void dxil_inst_store(dxil_module_t* module, dxil_value_t pointer, dxil_value_t value) {
    dxil_value_t operands[2];
    if (!group_takes(module, pointer, value)) {
        fail(module);
        return;
    }
    operands[0] = pointer;
    operands[1] = value;
    inst_of_pointer(module, INST_STORE, 0, DXIL_NONE, operands, 2);
}

dxil_value_t dxil_inst_atomic(dxil_module_t* module, enum dxil_atomic_rmw op,
                              dxil_value_t pointer, dxil_value_t value) {
    dxil_value_t operands[2];
    if (!group_takes(module, pointer, value) || (unsigned)op > DXIL_RMW_UNSIGNED_MIN) {
        return fail(module);
    }
    operands[0] = pointer;
    operands[1] = value;
    return inst_of_pointer(module, INST_ATOMIC, (uint32_t)op, dxil_value_type(module, value),
                           operands, 2);
}

dxil_value_t dxil_inst_atomic_compare(dxil_module_t* module, dxil_value_t pointer,
                                      dxil_value_t compare, dxil_value_t value) {
    dxil_type_t members[2];
    dxil_value_t operands[3];
    dxil_type_t both;
    if (!group_takes(module, pointer, value) || !group_takes(module, pointer, compare)) {
        return fail(module);
    }
    /* What was there, and whether it was what was looked for */
    members[0] = dxil_value_type(module, value);
    members[1] = dxil_type_int(module, 1);
    both = dxil_type_struct(module, NULL, members, 2);
    operands[0] = pointer;
    operands[1] = compare;
    operands[2] = value;
    if (both == DXIL_NONE) {
        return DXIL_NONE;
    }
    return dxil_inst_extract(
        module, inst_of_pointer(module, INST_ATOMIC_COMPARE, 0, both, operands, 3), 0);
}

void dxil_inst_ret(dxil_module_t* module, dxil_value_t value) {
    const module_type_t* type;
    module_inst_t* inst;
    if (module->failed) {
        return;
    }
    if (module->body == DXIL_NONE) {
        fail(module);
        return;
    }
    type = &module->types[module->functions[module->body].type];
    if (value == DXIL_NONE ? module->types[type->a].kind != TYPE_VOID
                           : (!value_valid(module, value) ||
                              dxil_value_type(module, value) != type->a)) {
        fail(module);
        return;
    }
    inst = inst_make(module, INST_RET, 0, DXIL_NONE, value == DXIL_NONE ? 0 : 1);
    if (!inst) {
        return;
    }
    if (value != DXIL_NONE) {
        module->operands[inst->first] = value;
    }
    module->block_open = 0;
}

void dxil_inst_branch(dxil_module_t* module, dxil_label_t to) {
    module_inst_t* inst;
    if (module->failed) {
        return;
    }
    if (!label_valid(module, to)) {
        fail(module);
        return;
    }
    inst = inst_make(module, INST_BRANCH, 0, DXIL_NONE, 1);
    if (!inst) {
        return;
    }
    module->operands[inst->first] = to;
    module->block_open = 0;
}

void dxil_inst_branch_if(dxil_module_t* module, dxil_value_t condition, dxil_label_t if_true,
                         dxil_label_t if_false) {
    module_inst_t* inst;
    if (module->failed) {
        return;
    }
    if (!value_valid(module, condition) || !label_valid(module, if_true) ||
        !label_valid(module, if_false) ||
        dxil_value_type(module, condition) != dxil_type_int(module, 1)) {
        fail(module);
        return;
    }
    inst = inst_make(module, INST_BRANCH_IF, 0, DXIL_NONE, 3);
    if (!inst) {
        return;
    }
    module->operands[inst->first] = condition;
    module->operands[inst->first + 1] = if_true;
    module->operands[inst->first + 2] = if_false;
    module->block_open = 0;
}

/* Writing. The numbers are LLVM 3.7's (llvm/Bitcode/LLVMBitCodes.h). */

#define BLOCK_MODULE 8u
#define BLOCK_PARAMATTR 9u
#define BLOCK_PARAMATTR_GROUP 10u
#define BLOCK_CONSTANTS 11u
#define BLOCK_FUNCTION 12u
#define BLOCK_VALUE_SYMTAB 14u
#define BLOCK_METADATA 15u
#define BLOCK_TYPE 17u

#define MODULE_VERSION 1u
#define MODULE_TRIPLE 2u
#define MODULE_DATALAYOUT 3u
#define MODULE_GLOBALVAR 7u
#define MODULE_FUNCTION 8u

#define PARAMATTR_CODE_ENTRY 2u
#define PARAMATTR_GRP_CODE_ENTRY 3u
#define ATTR_KIND_NO_DUPLICATE 12u
#define ATTR_KIND_NO_UNWIND 18u
#define ATTR_KIND_READ_NONE 20u
#define ATTR_KIND_READ_ONLY 21u

#define TYPE_CODE_NUMENTRY 1u
#define TYPE_CODE_VOID 2u
#define TYPE_CODE_FLOAT 3u
#define TYPE_CODE_DOUBLE 4u
#define TYPE_CODE_INTEGER 7u
#define TYPE_CODE_POINTER 8u
#define TYPE_CODE_HALF 10u
#define TYPE_CODE_ARRAY 11u
#define TYPE_CODE_VECTOR 12u
#define TYPE_CODE_STRUCT_ANON 18u
#define TYPE_CODE_STRUCT_NAME 19u
#define TYPE_CODE_STRUCT_NAMED 20u
#define TYPE_CODE_FUNCTION 21u

#define CONSTANT_CODE_SETTYPE 1u
#define CONSTANT_CODE_NULL 2u
#define CONSTANT_CODE_UNDEF 3u
#define CONSTANT_CODE_INTEGER 4u
#define CONSTANT_CODE_FLOAT 6u
#define CONSTANT_CODE_DATA 22u

#define METADATA_CODE_STRING 1u
#define METADATA_CODE_VALUE 2u
#define METADATA_CODE_NODE 3u
#define METADATA_CODE_NAME 4u
#define METADATA_CODE_NAMED_NODE 10u

#define VST_CODE_ENTRY 1u

#define FUNC_CODE_DECLAREBLOCKS 1u
#define FUNC_CODE_BINOP 2u
#define FUNC_CODE_CAST 3u
#define FUNC_CODE_RET 10u
#define FUNC_CODE_BR 11u
#define FUNC_CODE_PHI 16u
#define FUNC_CODE_LOAD 20u
#define FUNC_CODE_EXTRACTVAL 26u
#define FUNC_CODE_CMP2 28u
#define FUNC_CODE_VSELECT 29u
#define FUNC_CODE_CALL 34u
#define FUNC_CODE_ATOMICRMW 38u
#define FUNC_CODE_GEP 43u
#define FUNC_CODE_STORE 44u
#define FUNC_CODE_CMPXCHG 46u

#define ALIGN_FOUR 3u        /* the log of the alignment, and one */
#define ORDERING_SEQCST 6u   /* as DXC has its atomics: one order for all of them */
#define SCOPE_CROSS_THREAD 1u

#define CALL_EXPLICIT_TYPE 0x8000u /* the callee's function type is in the record */

static const char module_triple[] = "dxil-ms-dx";
static const char module_datalayout[] =
    "e-m:e-p:32:32-i1:32-i8:32-i16:32-i32:32-i64:64-f16:32-f32:32-f64:64-n8:16:32:64";

/* An UNABBREV_RECORD in pieces: the abbreviation id (3), its code, the operand count, then
 * that many operands, each a VBR6 */
static void record_begin(dxil_bits_t* bits, unsigned code, uint32_t count) {
    dxil_bits_fixed(bits, 3, bits->width);
    dxil_bits_vbr(bits, code, 6);
    dxil_bits_vbr(bits, count, 6);
}

static void record_operand(dxil_bits_t* bits, uint64_t operand) {
    dxil_bits_vbr(bits, operand, 6);
}

static void write_types(const dxil_module_t* module, dxil_bits_t* bits) {
    uint64_t ops[2];
    uint32_t i;
    uint32_t j;
    dxil_bits_enter(bits, BLOCK_TYPE, 4);
    ops[0] = module->type_count;
    dxil_bits_record(bits, TYPE_CODE_NUMENTRY, ops, 1);
    for (i = 0; i < module->type_count; i++) {
        const module_type_t* const type = &module->types[i];
        switch (type->kind) {
        case TYPE_VOID:
            dxil_bits_record(bits, TYPE_CODE_VOID, NULL, 0);
            break;
        case TYPE_INT:
            ops[0] = type->a;
            dxil_bits_record(bits, TYPE_CODE_INTEGER, ops, 1);
            break;
        case TYPE_FLOAT:
            dxil_bits_record(bits,
                             type->a == 16   ? TYPE_CODE_HALF
                             : type->a == 32 ? TYPE_CODE_FLOAT
                                             : TYPE_CODE_DOUBLE,
                             NULL, 0);
            break;
        case TYPE_POINTER:
            ops[0] = type->a;
            ops[1] = type->b; /* the address space */
            dxil_bits_record(bits, TYPE_CODE_POINTER, ops, 2);
            break;
        case TYPE_ARRAY:
            ops[0] = type->b;
            ops[1] = type->a;
            dxil_bits_record(bits, TYPE_CODE_ARRAY, ops, 2);
            break;
        case TYPE_VECTOR:
            ops[0] = type->b;
            ops[1] = type->a;
            dxil_bits_record(bits, TYPE_CODE_VECTOR, ops, 2);
            break;
        case TYPE_STRUCT:
            if (type->name_len != 0) {
                dxil_bits_record_text(bits, TYPE_CODE_STRUCT_NAME, module->text + type->b,
                                      type->name_len);
            }
            record_begin(bits,
                         type->name_len != 0 ? TYPE_CODE_STRUCT_NAMED : TYPE_CODE_STRUCT_ANON,
                         type->count + 1);
            record_operand(bits, 0); /* not packed */
            for (j = 0; j < type->count; j++) {
                record_operand(bits, module->type_members[type->first + j]);
            }
            break;
        default:
            record_begin(bits, TYPE_CODE_FUNCTION, type->count + 2);
            record_operand(bits, 0); /* not variadic */
            record_operand(bits, type->a);
            for (j = 0; j < type->count; j++) {
                record_operand(bits, module->type_members[type->first + j]);
            }
            break;
        }
    }
    dxil_bits_exit(bits);
}

/* The attributes in use, each combination once: a group that says what it holds, and a list
 * of that one group, which is what a function names. Numbered from 1 in the order the
 * functions first use them. */
static void write_attributes(dxil_module_t* module, dxil_bits_t* bits) {
    uint8_t order[16];
    uint32_t count = 0;
    uint32_t i;
    memset(module->attribute_lists, 0, sizeof(module->attribute_lists));
    for (i = 0; i < module->function_count; i++) {
        const uint32_t attributes = module->functions[i].attributes;
        if (attributes != 0 && module->attribute_lists[attributes] == 0) {
            order[count] = (uint8_t)attributes;
            module->attribute_lists[attributes] = (uint8_t)++count;
        }
    }
    if (count == 0) {
        return;
    }
    dxil_bits_enter(bits, BLOCK_PARAMATTR_GROUP, 3);
    for (i = 0; i < count; i++) {
        /* The group, what it is on (the function itself), then each attribute as a kind (0:
         * one that is only a name) and which */
        uint64_t ops[10];
        unsigned n = 0;
        ops[n++] = i + 1;
        ops[n++] = 0xffffffffu;
        if (order[i] & DXIL_FUNCTION_NODUPLICATE) {
            ops[n++] = 0;
            ops[n++] = ATTR_KIND_NO_DUPLICATE;
        }
        if (order[i] & DXIL_FUNCTION_NOUNWIND) {
            ops[n++] = 0;
            ops[n++] = ATTR_KIND_NO_UNWIND;
        }
        if (order[i] & DXIL_FUNCTION_READNONE) {
            ops[n++] = 0;
            ops[n++] = ATTR_KIND_READ_NONE;
        }
        if (order[i] & DXIL_FUNCTION_READONLY) {
            ops[n++] = 0;
            ops[n++] = ATTR_KIND_READ_ONLY;
        }
        dxil_bits_record(bits, PARAMATTR_GRP_CODE_ENTRY, ops, n);
    }
    dxil_bits_exit(bits);
    dxil_bits_enter(bits, BLOCK_PARAMATTR, 3);
    for (i = 0; i < count; i++) {
        uint64_t group = i + 1;
        dxil_bits_record(bits, PARAMATTR_CODE_ENTRY, &group, 1);
    }
    dxil_bits_exit(bits);
}

/* The memory a group shares: a global that is declared, not given anything to begin with */
static void write_shared(const dxil_module_t* module, dxil_bits_t* bits) {
    uint64_t ops[6];
    if (module->shared_count == 0) {
        return;
    }
    ops[0] = module->shared_type;
    ops[1] = GROUP_ADDRESS_SPACE << 2 | 2; /* the type is what it holds; not a constant */
    ops[2] = 0;                            /* no initial value */
    ops[3] = 0;                            /* external */
    ops[4] = ALIGN_FOUR;
    ops[5] = 0; /* no section */
    dxil_bits_record(bits, MODULE_GLOBALVAR, ops, 6);
}

static void write_functions(const dxil_module_t* module, dxil_bits_t* bits) {
    /* The type, the calling convention (C), whether it is a declaration, the linkage
     * (external), its attribute list (0: none), and then what a shader's functions have none
     * of: alignment, section, visibility, GC, unnamed_addr, prologue data, DLL storage class,
     * comdat, prefix data, personality. A reader wants the fields there. */
    uint64_t ops[15];
    uint32_t i;
    memset(ops, 0, sizeof(ops));
    for (i = 0; i < module->function_count; i++) {
        const module_function_t* const function = &module->functions[i];
        ops[0] = function->type;
        ops[2] = !function->defined;
        ops[4] = module->attribute_lists[function->attributes];
        dxil_bits_record(bits, MODULE_FUNCTION, ops, 15);
    }
}

/* A value signed the way the format has it: the sign in the low bit */
static uint64_t signed_vbr(uint64_t value) {
    if ((value >> 63) != 0) {
        return ((0 - value) << 1) | 1;
    }
    return value << 1;
}

dxil_value_t dxil_const_words(dxil_module_t* module, const uint32_t* words, uint32_t count) {
    dxil_type_t type;
    uint32_t first;
    if (module->failed) {
        return DXIL_NONE;
    }
    if (!words || count == 0 || count > module->limits.operands - module->operand_count) {
        return fail(module);
    }
    type = dxil_type_array(module, dxil_type_int(module, 32), count);
    if (type == DXIL_NONE) {
        return DXIL_NONE;
    }
    first = module->operand_count;
    memcpy(module->operands + first, words, (size_t)count * sizeof(uint32_t));
    module->operand_count += count;
    /* Where its words are and how many: no two are the same constant */
    return constant_make(module, type, CONSTANT_WORDS, (uint64_t)first << 32 | count);
}

static void write_constants(const dxil_module_t* module, dxil_bits_t* bits) {
    uint32_t type = DXIL_NONE;
    uint64_t op;
    uint32_t i;
    uint32_t j;
    if (module->constant_count == 0) {
        return;
    }
    dxil_bits_enter(bits, BLOCK_CONSTANTS, 4);
    /* In the table's order, which is the order of their value numbers; the type is said
     * again whenever it changes */
    for (i = 0; i < module->constant_count; i++) {
        const module_constant_t* const constant = &module->constants[i];
        if (constant->type != type) {
            type = constant->type;
            op = type;
            dxil_bits_record(bits, CONSTANT_CODE_SETTYPE, &op, 1);
        }
        switch (constant->kind) {
        case CONSTANT_INT:
            op = signed_vbr(constant->value);
            dxil_bits_record(bits, CONSTANT_CODE_INTEGER, &op, 1);
            break;
        case CONSTANT_FLOAT:
            op = constant->value;
            dxil_bits_record(bits, CONSTANT_CODE_FLOAT, &op, 1);
            break;
        case CONSTANT_UNDEF:
            dxil_bits_record(bits, CONSTANT_CODE_UNDEF, NULL, 0);
            break;
        case CONSTANT_WORDS:
            record_begin(bits, CONSTANT_CODE_DATA, (uint32_t)constant->value);
            for (j = 0; j < (uint32_t)constant->value; j++) {
                record_operand(bits, module->operands[(uint32_t)(constant->value >> 32) + j]);
            }
            break;
        default:
            dxil_bits_record(bits, CONSTANT_CODE_NULL, NULL, 0);
            break;
        }
    }
    dxil_bits_exit(bits);
}

/* A module's value's number: the shared memory first, the functions, then the constants */
static uint32_t global_number(const dxil_module_t* module, dxil_value_t value) {
    if ((value & VALUE_KIND) == VALUE_GLOBAL) {
        return value & VALUE_INDEX;
    }
    if ((value & VALUE_KIND) == VALUE_FUNCTION) {
        return module->shared_count + (value & VALUE_INDEX);
    }
    return module->shared_count + module->function_count + (value & VALUE_INDEX);
}

/* The type of a function or a constant, with nothing made: dxil_md_value made the pointer */
static uint32_t global_type(const dxil_module_t* module, dxil_value_t value) {
    if ((value & VALUE_KIND) == VALUE_FUNCTION) {
        return type_find(module, TYPE_POINTER, module->functions[value & VALUE_INDEX].type, 0,
                         NULL, 0);
    }
    return module->constants[value & VALUE_INDEX].type;
}

static void write_metadata(const dxil_module_t* module, dxil_bits_t* bits) {
    uint64_t ops[2];
    uint32_t i;
    uint32_t j;
    if (module->metadata_count == 0 && module->named_count == 0) {
        return;
    }
    dxil_bits_enter(bits, BLOCK_METADATA, 3);
    for (i = 0; i < module->metadata_count; i++) {
        const module_metadata_t* const metadata = &module->metadata[i];
        switch (metadata->kind) {
        case METADATA_STRING:
            dxil_bits_record_text(bits, METADATA_CODE_STRING, module->text + metadata->a,
                                  metadata->b);
            break;
        case METADATA_VALUE:
            ops[0] = global_type(module, metadata->a);
            ops[1] = global_number(module, metadata->a);
            dxil_bits_record(bits, METADATA_CODE_VALUE, ops, 2);
            break;
        default:
            /* Each operand a metadata's number plus one, 0 for null: what the handles are */
            record_begin(bits, METADATA_CODE_NODE, metadata->b);
            for (j = 0; j < metadata->b; j++) {
                record_operand(bits, module->metadata_operands[metadata->a + j]);
            }
            break;
        }
    }
    for (i = 0; i < module->named_count; i++) {
        const module_named_t* const named = &module->named[i];
        dxil_bits_record_text(bits, METADATA_CODE_NAME, module->text + named->name,
                              named->name_len);
        record_begin(bits, METADATA_CODE_NAMED_NODE, named->count);
        for (j = 0; j < named->count; j++) {
            record_operand(bits, module->metadata_operands[named->first + j] - 1);
        }
    }
    dxil_bits_exit(bits);
}

static void write_symbols(const dxil_module_t* module, dxil_bits_t* bits) {
    uint32_t i;
    uint32_t j;
    if (module->function_count == 0) {
        return;
    }
    dxil_bits_enter(bits, BLOCK_VALUE_SYMTAB, 4);
    if (module->shared_count != 0) {
        record_begin(bits, VST_CODE_ENTRY, module->shared_name_len + 1);
        record_operand(bits, 0);
        for (j = 0; j < module->shared_name_len; j++) {
            record_operand(bits, (unsigned char)module->text[module->shared_name + j]);
        }
    }
    for (i = 0; i < module->function_count; i++) {
        const module_function_t* const function = &module->functions[i];
        record_begin(bits, VST_CODE_ENTRY, function->name_len + 1);
        record_operand(bits, module->shared_count + i);
        for (j = 0; j < function->name_len; j++) {
            record_operand(bits, (unsigned char)module->text[function->name + j]);
        }
    }
    dxil_bits_exit(bits);
}

/* A value's number inside a body: a global's, or the instruction's own */
static uint32_t value_number(const dxil_module_t* module, dxil_value_t value) {
    if ((value & VALUE_KIND) == VALUE_INSTRUCTION) {
        return module->numbers[value & VALUE_INDEX];
    }
    return global_number(module, value);
}

/* Writes one body. Returns 0 if it cannot be: a label never placed, or a value used before
 * the instruction that makes it by anything but a phi. */
static int write_body(dxil_module_t* module, dxil_bits_t* bits,
                      const module_function_t* function) {
    uint64_t ops[8];
    const uint32_t globals =
        module->shared_count + module->function_count + module->constant_count;
    uint32_t next = globals;
    uint32_t i;
    uint32_t j;
    /* The numbers first: a phi may name a value made after it */
    for (i = function->first; i < function->end; i++) {
        if (module->insts[i].type != DXIL_NONE) {
            module->numbers[i] = next++;
        }
    }
    next = globals;
    dxil_bits_enter(bits, BLOCK_FUNCTION, 4);
    ops[0] = function->blocks;
    dxil_bits_record(bits, FUNC_CODE_DECLAREBLOCKS, ops, 1);
    for (i = function->first; i < function->end; i++) {
        const module_inst_t* const inst = &module->insts[i];
        const uint32_t* const operand = module->operands + inst->first;
        /* Operands are given as how far back from this instruction's number they are */
#define BACK(value) ((uint64_t)(next - value_number(module, (value))))
        if (inst->kind != INST_PHI) {
            const unsigned values =
                inst->kind == INST_CALL        ? inst->count
                : inst->kind == INST_EXTRACT   ? 1
                : inst->kind == INST_BRANCH    ? 0
                : inst->kind == INST_BRANCH_IF ? 1
                                               : inst->count;
            for (j = 0; j < values; j++) {
                if (value_number(module, operand[j]) >= next) {
                    return 0;
                }
            }
        }
        switch (inst->kind) {
        case INST_CALL:
            record_begin(bits, FUNC_CODE_CALL, inst->count + 3);
            record_operand(bits, 0); /* no attributes */
            record_operand(bits, CALL_EXPLICIT_TYPE);
            record_operand(bits, module->functions[operand[0] & VALUE_INDEX].type);
            for (j = 0; j < inst->count; j++) {
                record_operand(bits, BACK(operand[j]));
            }
            break;
        case INST_BINOP:
            ops[0] = BACK(operand[0]);
            ops[1] = BACK(operand[1]);
            ops[2] = inst->sub;
            dxil_bits_record(bits, FUNC_CODE_BINOP, ops, 3);
            break;
        case INST_CAST:
            ops[0] = BACK(operand[0]);
            ops[1] = inst->type;
            ops[2] = inst->sub;
            dxil_bits_record(bits, FUNC_CODE_CAST, ops, 3);
            break;
        case INST_COMPARE:
            ops[0] = BACK(operand[0]);
            ops[1] = BACK(operand[1]);
            ops[2] = inst->sub;
            dxil_bits_record(bits, FUNC_CODE_CMP2, ops, 3);
            break;
        case INST_SELECT:
            ops[0] = BACK(operand[1]);
            ops[1] = BACK(operand[2]);
            ops[2] = BACK(operand[0]);
            dxil_bits_record(bits, FUNC_CODE_VSELECT, ops, 3);
            break;
        case INST_EXTRACT:
            ops[0] = BACK(operand[0]);
            ops[1] = operand[1];
            dxil_bits_record(bits, FUNC_CODE_EXTRACTVAL, ops, 2);
            break;
        case INST_PHI:
            record_begin(bits, FUNC_CODE_PHI, inst->count + 1);
            record_operand(bits, inst->type);
            for (j = 0; j < inst->count; j += 2) {
                uint32_t block = 0;
                if (operand[j + 1] != DXIL_LABEL_ENTRY) {
                    block = module->labels[operand[j + 1]];
                    if (block == DXIL_NONE) {
                        return 0;
                    }
                }
                /* Forward or back, so signed */
                record_operand(bits, signed_vbr((uint64_t)next -
                                                (uint64_t)value_number(module, operand[j])));
                record_operand(bits, block);
            }
            break;
        case INST_ELEMENT:
            ops[0] = 0; /* nothing promised of the place being within bounds */
            ops[1] = module->shared_type;
            ops[2] = BACK(operand[0]);
            ops[3] = BACK(operand[1]);
            ops[4] = BACK(operand[2]);
            dxil_bits_record(bits, FUNC_CODE_GEP, ops, 5);
            break;
        case INST_LOAD:
            ops[0] = BACK(operand[0]);
            ops[1] = inst->type;
            ops[2] = ALIGN_FOUR;
            ops[3] = 0; /* not volatile, here and below */
            dxil_bits_record(bits, FUNC_CODE_LOAD, ops, 4);
            break;
        case INST_STORE:
            ops[0] = BACK(operand[0]);
            ops[1] = BACK(operand[1]);
            ops[2] = ALIGN_FOUR;
            ops[3] = 0;
            dxil_bits_record(bits, FUNC_CODE_STORE, ops, 4);
            break;
        case INST_ATOMIC:
            ops[0] = BACK(operand[0]);
            ops[1] = BACK(operand[1]);
            ops[2] = inst->sub;
            ops[3] = 0;
            ops[4] = ORDERING_SEQCST;
            ops[5] = SCOPE_CROSS_THREAD;
            dxil_bits_record(bits, FUNC_CODE_ATOMICRMW, ops, 6);
            break;
        case INST_ATOMIC_COMPARE:
            ops[0] = BACK(operand[0]);
            ops[1] = BACK(operand[1]);
            ops[2] = BACK(operand[2]);
            ops[3] = 0;
            ops[4] = ORDERING_SEQCST;
            ops[5] = SCOPE_CROSS_THREAD;
            ops[6] = ORDERING_SEQCST; /* also when it is not what was looked for */
            ops[7] = 0;               /* it does not fail for nothing */
            dxil_bits_record(bits, FUNC_CODE_CMPXCHG, ops, 8);
            break;
        case INST_RET:
            if (inst->count != 0) {
                ops[0] = BACK(operand[0]);
            }
            dxil_bits_record(bits, FUNC_CODE_RET, ops, inst->count);
            break;
        case INST_BRANCH:
            ops[0] = module->labels[operand[0]];
            if (ops[0] == DXIL_NONE) {
                return 0;
            }
            dxil_bits_record(bits, FUNC_CODE_BR, ops, 1);
            break;
        case INST_BRANCH_IF:
            ops[0] = module->labels[operand[1]];
            ops[1] = module->labels[operand[2]];
            ops[2] = BACK(operand[0]);
            if (ops[0] == DXIL_NONE || ops[1] == DXIL_NONE) {
                return 0;
            }
            dxil_bits_record(bits, FUNC_CODE_BR, ops, 3);
            break;
        default:
            return 0;
        }
#undef BACK
        if (inst->type != DXIL_NONE) {
            next++;
        }
    }
    dxil_bits_exit(bits);
    return 1;
}

size_t dxil_module_write(dxil_module_t* module, void* out, size_t capacity) {
    dxil_bits_t bits;
    uint64_t version = 1; /* operands relative to the instruction */
    uint32_t i;
    if (module->failed || module->body != DXIL_NONE) {
        return 0;
    }
    /* A function said to be defined has its body */
    for (i = 0; i < module->function_count; i++) {
        if (module->functions[i].defined && !module->functions[i].has_body) {
            return 0;
        }
    }
    dxil_bits_init(&bits, out, capacity);
    dxil_bits_fixed(&bits, 0xdec04342u, 32); /* 'B' 'C' 0xC0DE */
    dxil_bits_enter(&bits, BLOCK_MODULE, 3);
    dxil_bits_record(&bits, MODULE_VERSION, &version, 1);
    write_attributes(module, &bits);
    write_types(module, &bits);
    dxil_bits_record_text(&bits, MODULE_TRIPLE, module_triple, sizeof(module_triple) - 1);
    dxil_bits_record_text(&bits, MODULE_DATALAYOUT, module_datalayout,
                          sizeof(module_datalayout) - 1);
    write_shared(module, &bits);
    write_functions(module, &bits);
    write_constants(module, &bits);
    write_metadata(module, &bits);
    write_symbols(module, &bits);
    for (i = 0; i < module->function_count; i++) {
        if (module->functions[i].has_body && !write_body(module, &bits, &module->functions[i])) {
            return 0;
        }
    }
    dxil_bits_exit(&bits);
    if (!dxil_bits_ok(&bits)) {
        return 0;
    }
    return dxil_bits_size(&bits);
}
