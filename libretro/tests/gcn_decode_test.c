/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The decoder of the console's shader code (gcn_decode.c) and its control flow graph
 * (gcn_cfg.c). Some instructions and graphs are looked at one by one. The rest is held to
 * sums over many made-up instructions and shaders, taken when both gave what the C++ they
 * come from gave: a changed sum is a changed answer somewhere. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/frontend/gcn_cfg.h"
#include "shader_recompiler/frontend/gcn_decode.h"

static int failures;
static int refused;

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    (void)file;
    (void)line;
    (void)func;
    (void)msg;
    refused++;
}

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("gcn_decode_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

static void check(int ok, const char* what) {
    if (!ok) {
        printf("gcn_decode_test: %s\n", what);
        failures++;
    }
}

static uint32_t random_state = 0x12345678u;

static uint32_t next_random(void) {
    uint32_t bits = 0;
    int i;

    for (i = 0; i < 2; i++) {
        random_state = (random_state * 1103515245u + 12345u) & 0xFFFFFFFFu;
        bits = bits << 16 | random_state >> 16;
    }
    return bits;
}

static uint32_t sum_state;

static void sum(uint32_t value) {
    sum_state = ((sum_state ^ value) * 16777619u) & 0xFFFFFFFFu;
    sum_state ^= sum_state >> 13;
}

static void check_sum(uint32_t expected, const char* what) {
    if (sum_state != expected) {
        printf("gcn_decode_test: %s: the sum is 0x%08x, not 0x%08x\n", what, (unsigned)sum_state,
               (unsigned)expected);
        failures++;
    }
    sum_state = 0;
}

static void sum_operand(const gcn_operand_t* operand) {
    sum(operand->code);
    sum((uint32_t)operand->field | (uint32_t)operand->flags << 16 | (uint32_t)operand->omod << 24);
}

static void test_decode_all(void) {
    uint32_t words[4];
    uint32_t top;
    int round;
    int i;

    /* Every encoding and opcode is in the upper half of the first word but for some of the
     * scalar and vector ones, which the rounds get to */
    for (round = 0; round < 40; round++) {
        for (top = 0; top < 0x10000u; top++) {
            gcn_inst_t inst;
            const uint32_t* next;

            for (i = 0; i < 4; i++) {
                words[i] = next_random();
            }
            words[0] = top << 16 | (words[0] & 0xFFFFu);
            if (round >= 36) {
                /* The operand codes that take a word more */
                static const uint16_t special[4] = {249, 250, 255, 0xFFFF};
                words[0] =
                    (words[0] & (round == 39 ? 0xFFFF0000u : 0xFFFFFE00u)) | special[round - 36];
            }
            refused = 0;
            next = gcn_decode(words, words + 4, &inst);
            if (refused) {
                sum(0xBADu);
                continue;
            }
            if (inst.length != (next - words) * 4 ||
                gcn_inst_words(words[0]) != (unsigned)(next - words)) {
                printf("gcn_decode_test: 0x%08x is %u bytes, not %u words\n", (unsigned)words[0],
                       inst.length, gcn_inst_words(words[0]));
                failures++;
                return;
            }
            sum((uint32_t)inst.opcode | (uint32_t)inst.encoding << 16 |
                (uint32_t)inst.category << 24);
            sum((uint32_t)inst.length | (uint32_t)inst.src_count << 8 |
                (uint32_t)inst.dst_count << 16);
            sum((uint32_t)(inst.control & 0xFFFFFFFFu));
            sum((uint32_t)(inst.control >> 32));
            for (i = 0; i < GCN_MAX_SRC; i++) {
                sum_operand(&inst.src[i]);
            }
            for (i = 0; i < GCN_MAX_DST; i++) {
                sum_operand(&inst.dst[i]);
            }
        }
    }
    refused = 0;
    check_sum(0x36c333b0u, "decoding");
}

static void test_decode_some(void) {
    /* v_cvt_f32_ubyte1 -|v3| * 2 clamp, in the long form */
    static const uint32_t long_form[2] = {0xD0000000u | 402u << 17 | 1u << 11 | 1u << 8 | 7u,
                                          1u << 29 | 1u << 27 | 259u};
    /* s_add_u32 s0, 0x1234, 0x1234 */
    static const uint32_t twice[3] = {0x80000000u | 255u << 8 | 255u, 0x1234u, 0xDEADu};
    gcn_inst_t inst;

    refused = 0;
    check(gcn_decode(long_form, long_form + 2, &inst) == long_form + 2 && !refused,
          "the long form of v_cvt_f32_ubyte1 is refused");
    check(inst.category == GCN_CATEGORY_VECTOR_ALU && inst.opcode == GCN_OP_MAP_VOP1 + 18 &&
              inst.src_count == 1 && inst.src[0].field == GCN_FIELD_VGPR && inst.src[0].code == 3 &&
              inst.src[0].flags == (GCN_OPERAND_NEG | GCN_OPERAND_ABS) && inst.dst[0].code == 7 &&
              inst.dst[0].flags == GCN_OPERAND_CLAMP && gcn_omod_scale[inst.dst[0].omod] == 2.0f,
          "the long form of v_cvt_f32_ubyte1");
    check(gcn_decode(twice, twice + 3, &inst) == twice + 2 && inst.src[0].code == 0x1234u &&
              inst.src[1].code == 0x1234u && inst.length == 8,
          "a literal used twice");
    /* Cut short: what is not there is 0, and nothing past the end is given */
    check(gcn_decode(twice, twice + 1, &inst) == twice + 1 && inst.src[0].code == 0,
          "a literal cut off");
    check(gcn_decode(long_form, long_form + 1, &inst) == long_form + 1, "a second word cut off");
    refused = 0;
    gcn_decode(long_form + 1, long_form + 2, &inst); /* v_cndmask_b32: fine */
    check(!refused, "v_cndmask_b32 is refused");
    {
        static const uint32_t illegal = 0xFC000000u;
        gcn_decode(&illegal, &illegal + 1, &inst);
        check(refused == 1, "a word that is no instruction is not refused");
    }
}

static void test_writes_memory(void) {
    /* A literal that looks like a store; a load; the end */
    static const uint32_t reads[5] = {0xBE8003FFu, 0xE0700000u, 0xE0300000u, 0, 0xBF810000u};
    /* v_mov_b32; buffer_store_dword; the end */
    static const uint32_t writes[4] = {0x7E020280u, 0xE0700000u, 0, 0xBF810000u};

    check(!gcn_code_writes_memory(reads, 5), "a shader that only reads writes memory");
    check(gcn_code_writes_memory(writes, 4), "a store is not seen");
    check(!gcn_code_writes_memory(writes, 1), "a store after the end is seen");
}

static void sum_graph(const gcn_cfg_t* cfg) {
    const gcn_block_t* block;
    size_t count = 0;

    for (block = cfg->first; block; block = block->next) {
        sum(block->begin);
        sum(block->end);
        sum(block->begin_index);
        sum(block->end_index);
        sum(block->cond | block->num_predecessors << 8 | (uint32_t)block->exits << 31);
        sum(block->branch_true ? block->branch_true->begin : 0xFFFFFFFFu);
        sum(block->branch_false ? block->branch_false->begin : 0xFFFFFFFFu);
        count++;
    }
    check(count == cfg->num_blocks, "the graph's block count");
}

#define SHADER_MAX 60

static void test_graphs(gcn_inst_list_t* list, gcn_cfg_t* cfg) {
    int round;

    for (round = 0; round < 20000; round++) {
        uint32_t words[SHADER_MAX * 2 + 1];
        uint32_t starts[SHADER_MAX + 1];
        uint32_t branches[SHADER_MAX];
        const uint32_t count = 1 + next_random() % SHADER_MAX;
        const uint32_t branchy = next_random() % 25;
        uint32_t num_branches = 0;
        uint32_t size = 0;
        uint32_t i;

        for (i = 0; i < count; i++) {
            starts[i] = size;
            if (next_random() % 100 < branchy) {
                const uint32_t kind = next_random() % 8;
                branches[num_branches++] = size;
                words[size++] = 0xBF800000u | (kind < 6 ? 4 + kind : 2) << 16;
                continue;
            }
            switch (next_random() % 12) {
            case 0: /* s_and_saveexec_b64 s[2:3], vcc */
                words[size++] = 0xBE80246Au | 2u << 16;
                break;
            case 1: /* s_andn2_b64 exec, s[2:3], exec */
                words[size++] = 0x80000000u | 21u << 23 | 126u << 16 | 126u << 8 | 2u;
                break;
            case 2:
            case 3: /* s_mov_b64 exec, s[2:3] */
                words[size++] = 0xBE800402u | 126u << 16;
                break;
            case 4: /* v_cmpx_*_f32 vcc, v0, v1 */
                words[size++] = 0x7C000300u | (16 + next_random() % 16) << 17;
                break;
            case 5: /* s_endpgm */
                words[size++] = 0xBF810000u;
                break;
            case 6: /* s_add_u32 s3, literal, s4 */
                words[size++] = 0x800304FFu;
                words[size++] = next_random();
                break;
            case 7: /* v_readfirstlane_b32 s3, v1 */
                words[size++] = 0x7E060501u;
                break;
            case 8: /* buffer_load_dword */
                words[size++] = 0xE0300000u;
                words[size++] = 0;
                break;
            default: /* v_add_i32 */
                words[size++] = 0x4A040700u;
                break;
            }
        }
        starts[count] = size;
        words[size++] = 0xBF810000u;
        for (i = 0; i < num_branches; i++) {
            const uint32_t to = starts[next_random() % (count + 1)];
            words[branches[i]] |= (to - branches[i] - 1) & 0xFFFFu;
        }
        check(gcn_inst_list_decode(list, words, size) &&
                  gcn_cfg_build(cfg, list->insts, list->count, size),
              "no memory");
        sum_graph(cfg);
    }
    check(refused == 0, "a graph is refused");
    check_sum(0xcd0456c8u, "the graphs");
}

static void test_graph(gcn_inst_list_t* list, gcn_cfg_t* cfg) {
    /* 0  s_and_saveexec_b64 s[2:3], vcc
     * 4  v_add_i32
     * 8  s_mov_b64 exec, s[2:3]
     * 12 v_add_i32
     * 16 s_endpgm */
    static const uint32_t scope[5] = {0xBE82246Au, 0x4A040700u, 0xBEFE0402u, 0x4A040700u,
                                      0xBF810000u};
    /* s_getpc_b64 s[0:1]; s_add_u32 s0, s0, 12; s_addc_u32 s1, s1, 0; s_setpc_b64 s[0:1];
     * s_endpgm (gone over); s_endpgm */
    static const uint32_t jump[8] = {0xBE801F00u, 0x8000FF00u, 20u,        0x82018001u,
                                     0xBE802000u, 0xBF810000u, 0xBF810000u};
    /* s_branch to before the shader */
    static const uint32_t astray[2] = {0xBF82FF00u, 0xBF810000u};
    const gcn_block_t* block;

    gcn_inst_list_decode(list, scope, 5);
    gcn_cfg_build(cfg, list->insts, list->count, 5);
    block = cfg->first;
    check(cfg->num_blocks == 3 && block->cond == GCN_COND_EXECNZ && block->end_index == 0 &&
              block->branch_true == block->next && block->branch_false == block->next->next &&
              block->next->begin == 4 && block->next->end_index == 1 &&
              block->next->branch_true == block->next->next && block->next->next->begin == 8 &&
              block->next->next->exits && block->next->next->num_predecessors == 2,
          "a scope of its own");

    gcn_inst_list_decode(list, jump, 7);
    gcn_cfg_build(cfg, list->insts, list->count, 7);
    block = cfg->first;
    check(cfg->num_blocks == 2 && block->branch_true == block->next && block->next->begin == 24 &&
              block->next->exits,
          "a jump by s_setpc_b64");

    refused = 0;
    gcn_inst_list_decode(list, astray, 2);
    gcn_cfg_build(cfg, list->insts, list->count, 2);
    check(refused > 0, "a branch out of the shader is not refused");
    refused = 0;
}

int main(void) {
    gcn_inst_list_t list;
    gcn_cfg_t cfg;

    memset(&list, 0, sizeof(list));
    memset(&cfg, 0, sizeof(cfg));
    check(sizeof(gcn_inst_t) == 64 && sizeof(gcn_operand_t) == 8, "the size of an instruction");
    test_decode_all();
    test_decode_some();
    test_writes_memory();
    test_graph(&list, &cfg);
    test_graphs(&list, &cfg);
    gcn_cfg_free(&cfg);
    gcn_inst_list_free(&list);
    if (failures) {
        return 1;
    }
    printf("gcn_decode_test: ok\n");
    return 0;
}
