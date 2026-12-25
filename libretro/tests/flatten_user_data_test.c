/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Reads through the user data done ahead of a draw (flatten_user_data.h): a small program's are
 * given their places, its walker is run, and each place has what the table has at that time. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "common/run_once.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/flatten_user_data.h"

#define USER_DATA 16u

static ir_inst_pool_t pool;
static ir_block_t block;
static ir_block_t* blocks[1];
static srt_program_t program;
static int failures;
static int times_made;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("flatten_user_data_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    c_unreachable(file, line, func, msg);
}

static void check(int is_right, const char* what) {
    if (!is_right) {
        printf("flatten_user_data_test: %s\n", what);
        failures++;
    }
}

static void on_made(void) {
    times_made++;
}

static ir_value_t make(uint32_t op, ir_value_t a, ir_value_t b) {
    ir_place_t place;

    place.block = &block;
    place.before = &block.inst_list;
    return op == DXIL_IR_OP_GetUserData ? ir_make_1(place, op, a) : ir_make_2(place, op, a, b);
}

/* A pointer in registers 2 and 3 to a table whose first two words point to another. @offset: of
 * the word read from that. */
static ir_inst_t* make_program(uint32_t offset, ir_inst_t** first_read) {
    ir_value_t low;
    ir_value_t high;
    ir_value_t table;

    ir_inst_pool_reset(&pool);
    ir_block_init(&block, &pool);
    blocks[0] = &block;
    low = make(DXIL_IR_OP_GetUserData, ir_value(IR_VALUE_SCALAR_REG, 2), ir_value_u32(0));
    high = make(DXIL_IR_OP_GetUserData, ir_value(IR_VALUE_SCALAR_REG, 3), ir_value_u32(0));
    table = make(DXIL_IR_OP_CompositeConstructU32x2, low, high);
    low = make(DXIL_IR_OP_ReadConst, table, ir_value_u32(0));
    high = make(DXIL_IR_OP_ReadConst, table, ir_value_u32(1));
    *first_read = ir_value_inst(make(DXIL_IR_OP_ReadConst, table, ir_value_u32(5)));
    table = make(DXIL_IR_OP_CompositeConstructU32x2, low, high);
    return ir_value_inst(make(DXIL_IR_OP_ReadConst, table, ir_value_u32(offset)));
}

int main(int argc, char** argv) {
    static uint32_t first[8];
    static uint32_t second[8];
    uint64_t pointer = (uint64_t)(uintptr_t)second;
    uint32_t user_data[USER_DATA];
    uint32_t flat[64];
    const srt_walker_t* walker;
    const srt_walker_t* other;
    ir_inst_t* first_read;
    ir_inst_t* read;
    uint32_t words;

    run_once_setup();
    srt_shared_walkers_setup(on_made);
    memset(&pool, 0, sizeof(pool));
    memset(&program, 0, sizeof(program));
    memset(user_data, 0, sizeof(user_data));
    memcpy(first, &pointer, sizeof(pointer));
    first[5] = 1234;
    second[3] = 777;
    pointer = (uint64_t)(uintptr_t)first;
    memcpy(&user_data[2], &pointer, sizeof(pointer));

    read = make_program(3, &first_read);
    check(!ir_flatten_user_data(blocks, 1, &program, USER_DATA, &walker, &words), "a program");
    check(walker && times_made == 1, "no walker for it");
    if (!walker) {
        return 1;
    }
    check(words > USER_DATA && words <= 64 && read->flags >= USER_DATA && read->flags < words &&
              first_read->flags >= USER_DATA && first_read->flags < words &&
              read->flags != first_read->flags,
          "where the words are");
    memset(flat, 0xEE, sizeof(flat));
    srt_walker_run(walker, user_data, flat);
    check(flat[first_read->flags] == 1234 && flat[read->flags] == 777, "what is read");
    check(flat[0] == 0xEEEEEEEEu && flat[words] == 0xEEEEEEEEu, "what is written besides");
    second[3] = 778;
    srt_walker_run(walker, user_data, flat);
    check(flat[read->flags] == 778, "what is read later");
    /* A null table's are 0 */
    memset(first, 0, 8);
    srt_walker_run(walker, user_data, flat);
    check(flat[first_read->flags] == 1234 && flat[read->flags] == 0, "a null table");

    /* The same reads have the same walker, others another; also from a file */
    make_program(3, &first_read);
    check(!ir_flatten_user_data(blocks, 1, &program, USER_DATA, &other, &words) &&
              other == walker &&
              srt_shared_walker(walker->walker_made, walker->walker_size) == walker,
          "the same walker");
    make_program(4, &first_read);
    check(!ir_flatten_user_data(blocks, 1, &program, USER_DATA, &other, &words) && other &&
              other != walker && times_made == 1,
          "another walker");

    /* Nothing to read */
    ir_inst_pool_reset(&pool);
    ir_block_init(&block, &pool);
    make(DXIL_IR_OP_GetUserData, ir_value(IR_VALUE_SCALAR_REG, 2), ir_value_u32(0));
    check(!ir_flatten_user_data(blocks, 1, &program, USER_DATA, &other, &words) && !other &&
              words == USER_DATA,
          "a program that reads nothing");
    check(!ir_flatten_user_data(blocks, 0, &program, USER_DATA, &other, &words) && !other,
          "no program");

    if (argc > 1) {
        char line[128];
        FILE* file;
        int has_return = 0;

        srt_walker_dump(walker, argv[1]);
        file = fopen(argv[1], "r");
        while (file && fgets(line, sizeof(line), file)) {
            has_return = strncmp(line, "ret", 3) == 0;
        }
        if (file) {
            fclose(file);
        }
        check(has_return, "the walker as text");
    }
    srt_program_free(&program);
    ir_inst_pool_free(&pool);
    if (failures) {
        return 1;
    }
    printf("flatten_user_data_test: ok\n");
    return 0;
}
