/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The DXIL module builder: types and constants made once, functions, metadata, bodies with
 * branches and phis, the tables running out, and the bitcode written, walked here block by
 * block by a reader of the test's own.
 *
 * With a directory as its argument it writes the modules there (vs.bc, flow.bc), for LLVM's
 * llvm-dis to read: run.sh does that where the tool is installed and looks for the lines the
 * modules have to come out as. Those copies have one entry of the data layout changed
 * (for_llvm). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_module.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("dxil_module_test: %s\n", what);
        failures++;
    }
}

/* The test's own reader of the bitstream */
typedef struct reader {
    const unsigned char* in;
    size_t bits;
    size_t bit;
    int bad;
} reader_t;

static unsigned long read_fixed(reader_t* r, unsigned width) {
    unsigned long value = 0;
    unsigned i;
    if (r->bit + width > r->bits) {
        r->bad = 1;
        return 0;
    }
    for (i = 0; i < width; i++) {
        if (r->in[r->bit >> 3] & (1u << (r->bit & 7))) {
            value |= 1ul << i;
        }
        r->bit++;
    }
    return value;
}

static unsigned long read_vbr(reader_t* r, unsigned width) {
    unsigned long value = 0;
    unsigned shift = 0;
    for (;;) {
        const unsigned long chunk = read_fixed(r, width);
        if (shift < 64) {
            value |= (chunk & ((1ul << (width - 1)) - 1)) << shift;
        }
        if (r->bad || !(chunk & (1ul << (width - 1)))) {
            return value;
        }
        shift += width - 1;
    }
}

#define BLOCK_IDS 32
typedef struct walk {
    unsigned blocks[BLOCK_IDS];  /* how many of each block */
    unsigned records[BLOCK_IDS]; /* records in blocks of each id */
    size_t layout_at;            /* the bit the data layout's first character is at */
    unsigned long layout_length;
} walk_t;

/* A block's contents up to its END_BLOCK: every record unabbreviated, every nested block's
 * length the words it really takes */
static void walk_block(reader_t* r, unsigned id, unsigned width, walk_t* walk, unsigned depth) {
    if (depth > 4) {
        r->bad = 1;
    }
    while (!r->bad) {
        const unsigned long abbrev = read_fixed(r, width);
        if (abbrev == 0) {
            r->bit = (r->bit + 31) & ~(size_t)31;
            return;
        } else if (abbrev == 1) {
            const unsigned long inner = read_vbr(r, 8);
            const unsigned long inner_width = read_vbr(r, 4);
            unsigned long words;
            size_t start;
            r->bit = (r->bit + 31) & ~(size_t)31;
            words = read_fixed(r, 32);
            start = r->bit;
            if (inner >= BLOCK_IDS || inner_width < 2 || inner_width > 8) {
                r->bad = 1;
                return;
            }
            walk->blocks[inner]++;
            walk_block(r, (unsigned)inner, (unsigned)inner_width, walk, depth + 1);
            if (r->bit != start + words * 32) {
                r->bad = 1;
            }
        } else if (abbrev == 3) {
            unsigned long count;
            const unsigned long code = read_vbr(r, 6);
            count = read_vbr(r, 6);
            if (id == 8 && code == 3) {
                walk->layout_at = r->bit;
                walk->layout_length = count;
            }
            while (count-- != 0 && !r->bad) {
                (void)read_vbr(r, 6);
            }
            walk->records[id]++;
        } else {
            r->bad = 1;
        }
    }
}

static int walk_module(const unsigned char* data, size_t size, walk_t* walk) {
    reader_t r;
    memset(walk, 0, sizeof(*walk));
    r.in = data;
    r.bits = size * 8;
    r.bit = 0;
    r.bad = 0;
    if (size < 8 || (size & 3) != 0 || read_fixed(&r, 32) != 0xdec04342ul) {
        return 0;
    }
    if (read_fixed(&r, 2) != 1 || read_vbr(&r, 8) != 8 || read_vbr(&r, 4) != 3) {
        return 0;
    }
    r.bit = (r.bit + 31) & ~(size_t)31;
    if (read_fixed(&r, 32) != (size - 12) / 4) {
        return 0;
    }
    walk->blocks[8]++;
    walk_block(&r, 8, 3, walk, 0);
    return !r.bad && r.bit == r.bits;
}

static const dxil_limits_t limits = {32, 64, 8, 64, 64, 128, 8, 64, 256, 8, 512};
static const dxil_limits_t tiny = {4, 4, 1, 2, 2, 4, 1, 2, 4, 1, 16};

static void* storage_for(const dxil_limits_t* l, size_t* size) {
    void* storage;
    *size = dxil_module_storage(l);
    storage = malloc(*size);
    if (!storage) {
        printf("dxil_module_test: no memory\n");
        exit(1);
    }
    return storage;
}

/* The module as LLVM's own tools will read it. DXIL's data layout has i8 aligned to 32 bits,
 * as Direct3D's compilers want it, and a current LLVM refuses that outright. So the copy
 * given to llvm-dis has that one entry changed, in place, from "i8:32" to "i8:08": every
 * character of the layout is two VBR6 chunks, so nothing moves. The module the core writes is
 * not touched. */
static int for_llvm(unsigned char* data, size_t size) {
    static const char dxil_layout[] = "e-m:e-p:32:32-i1:32-i8:32-";
    walk_t walk;
    reader_t r;
    unsigned i;
    size_t bit;
    static const char patch[2] = {'0', '8'};
    if (!walk_module(data, size, &walk) || walk.layout_length < sizeof(dxil_layout) - 1) {
        return 0;
    }
    r.in = data;
    r.bits = size * 8;
    r.bit = walk.layout_at;
    r.bad = 0;
    for (i = 0; i < sizeof(dxil_layout) - 1; i++) {
        if (read_vbr(&r, 6) != (unsigned long)dxil_layout[i] || r.bit != walk.layout_at + (i + 1) * 12) {
            return 0;
        }
    }
    /* The "32" of "i8:32" */
    bit = walk.layout_at + 23 * 12;
    for (i = 0; i < 2; i++) {
        const unsigned value = ((unsigned)patch[i] & 31) | 32 | ((unsigned)patch[i] >> 5) << 6;
        unsigned b;
        for (b = 0; b < 12; b++, bit++) {
            data[bit >> 3] = (unsigned char)((data[bit >> 3] & ~(1u << (bit & 7))) |
                                             (((value >> b) & 1u) << (bit & 7)));
        }
    }
    return 1;
}

static void save(const char* dir, const char* name, const unsigned char* data, size_t size) {
    char path[512];
    FILE* file;
    if (!dir || strlen(dir) + strlen(name) + 2 > sizeof(path)) {
        return;
    }
    sprintf(path, "%s/%s", dir, name);
    file = fopen(path, "wb");
    if (!file || fwrite(data, 1, size, file) != size) {
        printf("dxil_module_test: could not write %s\n", path);
        failures++;
    }
    if (file) {
        fclose(file);
    }
}

/* A vertex shader that stores a constant position: what the smallest real shader is made of */
static size_t build_vertex(dxil_module_t* m, unsigned char* out, size_t capacity) {
    dxil_type_t t_void = dxil_type_void(m);
    dxil_type_t t_i32 = dxil_type_int(m, 32);
    dxil_type_t t_i8 = dxil_type_int(m, 8);
    dxil_type_t t_float = dxil_type_float(m, 32);
    dxil_type_t t_main = dxil_type_function(m, t_void, NULL, 0);
    dxil_type_t store_params[5];
    dxil_type_t t_store;
    dxil_value_t store;
    dxil_value_t entry;
    dxil_value_t args[5];
    dxil_md_t ops[5];
    dxil_md_t node;
    static const uint32_t position[4] = {0xbf000000u, 0x3f000000u, 0u, 0x3f800000u};
    unsigned i;

    store_params[0] = t_i32;
    store_params[1] = t_i32;
    store_params[2] = t_i32;
    store_params[3] = t_i8;
    store_params[4] = t_float;
    t_store = dxil_type_function(m, t_void, store_params, 5);
    store = dxil_function(m, "dx.op.storeOutput.f32", t_store, 0);
    entry = dxil_function(m, "main", t_main, 1);

    dxil_body_begin(m, entry);
    for (i = 0; i < 4; i++) {
        args[0] = dxil_const_int(m, t_i32, 5); /* the operation: StoreOutput */
        args[1] = dxil_const_int(m, t_i32, 0); /* the output's id */
        args[2] = dxil_const_int(m, t_i32, 0); /* its row */
        args[3] = dxil_const_int(m, t_i8, i);  /* its column */
        args[4] = dxil_const_float(m, t_float, position[i]);
        check(dxil_inst_call(m, store, args, 5) == DXIL_NONE, "vertex: a void call has no value");
    }
    dxil_inst_ret(m, DXIL_NONE);
    dxil_body_end(m);

    ops[0] = dxil_md_value(m, dxil_const_int(m, t_i32, 1));
    ops[1] = dxil_md_value(m, dxil_const_int(m, t_i32, 2));
    node = dxil_md_node(m, ops, 2);
    dxil_md_named(m, "dx.version", &node, 1);
    ops[0] = dxil_md_string(m, "vs", 2);
    ops[1] = dxil_md_value(m, dxil_const_int(m, t_i32, 6));
    ops[2] = dxil_md_value(m, dxil_const_int(m, t_i32, 2));
    node = dxil_md_node(m, ops, 3);
    dxil_md_named(m, "dx.shaderModel", &node, 1);
    ops[0] = dxil_md_value(m, entry);
    ops[1] = dxil_md_string(m, "main", 4);
    ops[2] = 0;
    ops[3] = 0;
    ops[4] = 0;
    node = dxil_md_node(m, ops, 5);
    dxil_md_named(m, "dx.entryPoints", &node, 1);
    return dxil_module_write(m, out, capacity);
}

/* Arithmetic, a diamond with a phi, a loop whose phi names a value made after it, a select, a
 * cast and a struct's member */
static size_t build_flow(dxil_module_t* m, unsigned char* out, size_t capacity) {
    dxil_type_t t_i32 = dxil_type_int(m, 32);
    dxil_type_t t_float = dxil_type_float(m, 32);
    dxil_type_t members[2];
    dxil_type_t t_pair;
    dxil_value_t src;
    dxil_value_t fsrc;
    dxil_value_t two;
    dxil_value_t calc;
    dxil_value_t loop;
    dxil_value_t a, b, c, d, e, p, f, g, h, s, t, u, v, i, n;
    dxil_label_t l_true, l_false, l_merge, l_loop, l_exit;

    members[0] = t_i32;
    members[1] = t_float;
    t_pair = dxil_type_struct(m, "pair", members, 2);
    src = dxil_function(m, "src", dxil_type_function(m, t_i32, NULL, 0), 0);
    fsrc = dxil_function(m, "fsrc", dxil_type_function(m, t_float, NULL, 0), 0);
    two = dxil_function(m, "two", dxil_type_function(m, t_pair, NULL, 0), 0);
    calc = dxil_function(m, "calc", dxil_type_function(m, t_i32, NULL, 0), 1);
    loop = dxil_function(m, "loop", dxil_type_function(m, t_i32, NULL, 0), 1);

    dxil_body_begin(m, calc);
    l_true = dxil_label(m);
    l_false = dxil_label(m);
    l_merge = dxil_label(m);
    a = dxil_inst_call(m, src, NULL, 0);
    b = dxil_inst_binop(m, DXIL_ADD, a, dxil_const_int(m, t_i32, 5));
    c = dxil_inst_compare(m, DXIL_ICMP_SLT, b, dxil_const_int(m, t_i32, 10));
    dxil_inst_branch_if(m, c, l_true, l_false);
    dxil_label_place(m, l_true);
    d = dxil_inst_binop(m, DXIL_MUL, b, dxil_const_int(m, t_i32, 3));
    dxil_inst_branch(m, l_merge);
    dxil_label_place(m, l_false);
    e = dxil_inst_binop(m, DXIL_SUB, b, dxil_const_int(m, t_i32, (uint64_t)-7));
    dxil_inst_branch(m, l_merge);
    dxil_label_place(m, l_merge);
    p = dxil_inst_phi(m, t_i32, 2);
    dxil_phi_set(m, p, 0, d, l_true);
    dxil_phi_set(m, p, 1, e, l_false);
    f = dxil_inst_call(m, fsrc, NULL, 0);
    g = dxil_inst_binop(m, DXIL_ADD, f, dxil_const_float(m, t_float, 0x3fc00000u));
    h = dxil_inst_cast(m, DXIL_FPTOSI, g, t_i32);
    s = dxil_inst_select(m, c, p, h);
    t = dxil_inst_call(m, two, NULL, 0);
    u = dxil_inst_extract(m, t, 0);
    v = dxil_inst_binop(m, DXIL_XOR, s, u);
    dxil_inst_ret(m, v);
    dxil_body_end(m);

    dxil_body_begin(m, loop);
    l_loop = dxil_label(m);
    l_exit = dxil_label(m);
    dxil_inst_branch(m, l_loop);
    dxil_label_place(m, l_loop);
    i = dxil_inst_phi(m, t_i32, 2);
    n = dxil_inst_binop(m, DXIL_ADD, i, dxil_const_int(m, t_i32, 1));
    dxil_phi_set(m, i, 0, dxil_const_int(m, t_i32, 0), DXIL_LABEL_ENTRY);
    dxil_phi_set(m, i, 1, n, l_loop);
    c = dxil_inst_compare(m, DXIL_ICMP_ULT, n, dxil_const_int(m, t_i32, 8));
    dxil_inst_branch_if(m, c, l_loop, l_exit);
    dxil_label_place(m, l_exit);
    dxil_inst_ret(m, n);
    dxil_body_end(m);
    return dxil_module_write(m, out, capacity);
}

int main(int argc, char** argv) {
    static unsigned char out[4096];
    static unsigned char again[4096];
    const char* const dir = argc > 1 ? argv[1] : NULL;
    size_t storage_size;
    void* storage = storage_for(&limits, &storage_size);
    dxil_module_t* m;
    walk_t walk;
    size_t size;
    size_t size_again;

    check(dxil_module_init(storage, storage_size - 1, &limits) == NULL,
          "storage a byte short is refused");
    m = dxil_module_init(storage, storage_size, &limits);
    check(m != NULL, "the module is laid out");

    /* Made once */
    check(dxil_type_int(m, 32) == dxil_type_int(m, 32), "the same type twice is one type");
    check(dxil_type_int(m, 32) != dxil_type_int(m, 8), "two widths are two types");
    check(dxil_type_pointer(m, dxil_type_int(m, 32)) == dxil_type_pointer(m, dxil_type_int(m, 32)),
          "the same pointer twice is one type");
    check(dxil_const_int(m, dxil_type_int(m, 32), 5) == dxil_const_int(m, dxil_type_int(m, 32), 5),
          "the same constant twice is one constant");
    check(dxil_const_int(m, dxil_type_int(m, 32), 5) != dxil_const_int(m, dxil_type_int(m, 8), 5),
          "the same value of two types is two constants");
    check(dxil_const_int(m, dxil_type_int(m, 8), 0xff) ==
              dxil_const_int(m, dxil_type_int(m, 8), (uint64_t)-1),
          "an integer is kept by its bits at its own width");
    check(dxil_const_float(m, dxil_type_float(m, 32), 0) !=
              dxil_const_null(m, dxil_type_float(m, 32)),
          "zero and null are told apart");
    check(dxil_module_ok(m), "all of that leaves the module ok");
    check(dxil_type_int(m, 7) == DXIL_NONE && !dxil_module_ok(m), "a width DXIL lacks fails");

    /* The vertex shader */
    dxil_module_reset(m);
    size = build_vertex(m, out, sizeof(out));
    check(dxil_module_ok(m) && size != 0 && (size & 3) == 0, "vertex: written");
    check(walk_module(out, size, &walk), "vertex: the stream walks to its end");
    check(walk.blocks[17] == 1 && walk.blocks[11] == 1 && walk.blocks[15] == 1 &&
              walk.blocks[14] == 1 && walk.blocks[12] == 1,
          "vertex: one block each of types, constants, metadata, names and one body");
    /* version, triple, data layout, two functions */
    check(walk.records[8] == 5, "vertex: the module's own records");
    /* DECLAREBLOCKS, four calls, ret */
    check(walk.records[12] == 6, "vertex: the body's records");
    check(walk.records[14] == 2, "vertex: two names");
    check(for_llvm(out, size), "vertex: the data layout is found where it is expected");
    save(dir, "vs.bc", out, size);
    dxil_module_reset(m);
    size = build_vertex(m, out, sizeof(out));
    /* The same again in the same storage: the same bytes */
    dxil_module_reset(m);
    size_again = build_vertex(m, again, sizeof(again));
    check(size_again == size && memcmp(out, again, size) == 0,
          "vertex: built again after a reset, byte for byte the same");
    check(dxil_module_write(m, again, size - 4) == 0, "vertex: too small a buffer is refused");

    /* Control flow */
    dxil_module_reset(m);
    size = build_flow(m, out, sizeof(out));
    check(dxil_module_ok(m) && size != 0, "flow: written");
    check(walk_module(out, size, &walk), "flow: the stream walks to its end");
    check(walk.blocks[12] == 2, "flow: two bodies");
    /* calc: DECLAREBLOCKS + 17; loop: DECLAREBLOCKS + 6 */
    check(walk.records[12] == 18 + 7, "flow: the bodies' records");
    check(for_llvm(out, size), "flow: the data layout is found where it is expected");
    save(dir, "flow.bc", out, size);

    /* What cannot be written */
    dxil_module_reset(m);
    {
        dxil_type_t t_void = dxil_type_void(m);
        dxil_value_t f = dxil_function(m, "f", dxil_type_function(m, t_void, NULL, 0), 1);
        dxil_label_t never;
        check(dxil_module_write(m, out, sizeof(out)) == 0, "a defined function with no body");
        dxil_body_begin(m, f);
        check(dxil_module_write(m, out, sizeof(out)) == 0, "a body still open");
        never = dxil_label(m);
        dxil_inst_branch(m, never);
        dxil_body_end(m);
        check(dxil_module_ok(m), "a branch to a label not placed yet is taken");
        check(dxil_module_write(m, out, sizeof(out)) == 0, "but not written");
    }
    dxil_module_reset(m);
    {
        dxil_type_t t_void = dxil_type_void(m);
        dxil_value_t f = dxil_function(m, "f", dxil_type_function(m, t_void, NULL, 0), 1);
        dxil_body_begin(m, f);
        dxil_body_end(m);
        check(!dxil_module_ok(m), "a body that ends with its block open fails");
    }
    dxil_module_reset(m);
    {
        dxil_type_t t_i32 = dxil_type_int(m, 32);
        dxil_type_t t_float = dxil_type_float(m, 32);
        dxil_value_t f = dxil_function(m, "f", dxil_type_function(m, t_i32, NULL, 0), 1);
        dxil_body_begin(m, f);
        check(dxil_inst_binop(m, DXIL_ADD, dxil_const_int(m, t_i32, 1),
                              dxil_const_float(m, t_float, 0)) == DXIL_NONE &&
                  !dxil_module_ok(m),
              "operands of two types fail");
        dxil_inst_ret(m, dxil_const_int(m, t_i32, 0));
        dxil_body_end(m);
        check(dxil_module_write(m, out, sizeof(out)) == 0, "and a failed module is not written");
    }
    dxil_module_reset(m);
    {
        dxil_type_t t_void = dxil_type_void(m);
        dxil_type_t t_i32 = dxil_type_int(m, 32);
        dxil_value_t f = dxil_function(m, "f", dxil_type_function(m, t_void, NULL, 0), 1);
        dxil_body_begin(m, f);
        dxil_inst_ret(m, dxil_const_int(m, t_i32, 0));
        check(!dxil_module_ok(m), "a value returned from a function of none fails");
    }
    free(storage);

    /* Tables that run out */
    storage = storage_for(&tiny, &storage_size);
    m = dxil_module_init(storage, storage_size, &tiny);
    {
        dxil_type_t t_i32 = dxil_type_int(m, 32);
        check(dxil_const_int(m, t_i32, 1) != DXIL_NONE && dxil_const_int(m, t_i32, 2) != DXIL_NONE,
              "two constants fit two");
        check(dxil_const_int(m, t_i32, 2) != DXIL_NONE && dxil_module_ok(m),
              "one of them again is no new constant");
        check(dxil_const_int(m, t_i32, 3) == DXIL_NONE && !dxil_module_ok(m),
              "a third does not, and the module is marked");
        check(dxil_type_int(m, 8) == DXIL_NONE, "nothing is made after that");
        dxil_module_reset(m);
        check(dxil_module_ok(m) && dxil_type_int(m, 8) != DXIL_NONE, "until it is reset");
        check(dxil_function(m, "a_name_longer_than_the_text", dxil_type_function(m, dxil_type_void(m), NULL, 0), 0) == DXIL_NONE,
              "a name the text table cannot hold fails");
    }
    free(storage);

    if (failures) {
        return 1;
    }
    printf("dxil_module_test: ok\n");
    return 0;
}
