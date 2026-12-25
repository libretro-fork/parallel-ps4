/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The fetch shader's parser (gcn_fetch.c): made-up attributes written as the code that loads
 * them, in either order a game's library writes it, have to be found again. And what no fetch
 * shader does is refused, without a word read past the end. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/frontend/gcn_fetch.h"

#define ROUNDS 20000

#define S_WAITCNT 0xBF8C0000u
#define S_SETPC 0xBE802000u
#define S_LOAD_DWORDX4 0xC0800000u
#define BUFFER_LOAD_FORMAT 0xE0002000u
#define TBUFFER_LOAD_FORMAT 0xE8002000u
#define V_MOV_ONE 0x7E0002F2u
#define V_ADD_I32 0x4A000000u

static uint32_t random_state = 5;
static int failures;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("gcn_fetch_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    c_unreachable(file, line, func, msg);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state >> 4;
}

static void check(int ok, const char* what) {
    if (!ok && failures++ < 10) {
        printf("gcn_fetch_test: %s\n", what);
    }
}

static uint32_t load_vsharp(const gcn_fetch_attribute_t* attribute, uint32_t registers) {
    return S_LOAD_DWORDX4 | registers << 15 | (uint32_t)attribute->sgpr_base / 2 << 9 | 1u << 8 |
           attribute->dword_offset;
}

static uint32_t load_elements(uint32_t* words, const gcn_fetch_attribute_t* attribute,
                              uint32_t registers, int is_typed) {
    const uint32_t op = attribute->num_elements - 1u;

    words[0] = attribute->inst_offset;
    words[0] |= is_typed ? TBUFFER_LOAD_FORMAT | op << 16 | (uint32_t)attribute->data_format << 19 |
                               (uint32_t)attribute->num_format << 23
                         : BUFFER_LOAD_FORMAT | op << 18;
    words[1] = 0x80000000u | registers / 4 << 16 | (uint32_t)attribute->dest_vgpr << 8 |
               attribute->instance_data;
    return 2;
}

static void make_attributes(gcn_fetch_t* fetch, int is_typed) {
    uint32_t i;

    memset(fetch, 0, sizeof(*fetch));
    fetch->vertex_offset_sgpr = (int8_t)(next_random() % 3 ? -1 : (int)(next_random() % 16));
    fetch->instance_offset_sgpr = (int8_t)(next_random() % 3 ? -1 : (int)(next_random() % 16));
    fetch->num_attributes = next_random() % (GCN_FETCH_ATTRIBUTES_MAX + 1);
    for (i = 0; i < fetch->num_attributes; i++) {
        gcn_fetch_attribute_t* const attribute = &fetch->attributes[i];
        attribute->inst_offset = (uint16_t)(next_random() % 0x1000);
        attribute->dest_vgpr = (uint8_t)next_random();
        attribute->num_elements = (uint8_t)(1 + next_random() % 4);
        attribute->sgpr_base = (uint8_t)(next_random() % 52 * 2);
        attribute->dword_offset = (uint8_t)next_random();
        attribute->instance_data = (uint8_t)(next_random() % 4);
        attribute->data_format = is_typed ? (uint8_t)(next_random() % 16) : 0;
        attribute->num_format = is_typed ? (uint8_t)(next_random() % 8) : 0;
    }
}

static uint32_t write_code(uint32_t* words, gcn_fetch_t* fetch, int is_typed) {
    /* All V#s first, as many as there are registers for, or each by its attribute */
    const int is_apart = fetch->num_attributes <= 25 && next_random() % 2;
    uint32_t count = 0;
    uint32_t i;

    if (fetch->vertex_offset_sgpr >= 0) {
        words[count++] = V_ADD_I32 | (uint32_t)fetch->vertex_offset_sgpr;
    }
    if (fetch->instance_offset_sgpr >= 0) {
        words[count++] = V_ADD_I32 | 3u << 17 | 3u << 9 | (uint32_t)fetch->instance_offset_sgpr;
    }
    for (i = 0; is_apart && i < fetch->num_attributes; i++) {
        words[count++] = load_vsharp(&fetch->attributes[i], i * 4);
    }
    words[count++] = S_WAITCNT | 0x7Fu;
    for (i = 0; i < fetch->num_attributes; i++) {
        if (!is_apart) {
            words[count++] = load_vsharp(&fetch->attributes[i], 100);
            words[count++] = S_WAITCNT | 0x7Fu;
        }
        count +=
            load_elements(&words[count], &fetch->attributes[i], is_apart ? i * 4 : 100, is_typed);
        if (next_random() % 4 == 0 && fetch->num_ones < GCN_FETCH_ATTRIBUTES_MAX) {
            gcn_fetch_one_t* const one = &fetch->ones[fetch->num_ones++];
            one->vgpr = (uint8_t)next_random();
            one->attributes = (uint8_t)(i + 1);
            words[count++] = V_MOV_ONE | (uint32_t)one->vgpr << 17;
        }
    }
    words[count++] = S_SETPC;
    fetch->size = count * 4;
    return count;
}

static void test_found_again(void) {
    int round;

    for (round = 0; round < ROUNDS && !failures; round++) {
        const int is_typed = (int)(next_random() % 2);
        uint32_t words[GCN_FETCH_WORDS_MAX];
        uint32_t* exact;
        gcn_fetch_t wanted;
        gcn_fetch_t found;
        uint32_t count;
        uint32_t cut;

        make_attributes(&wanted, is_typed);
        count = write_code(words, &wanted, is_typed);
        /* Memory of just that size: a word read past it is found */
        exact = (uint32_t*)malloc(count * sizeof(*exact));
        memcpy(exact, words, count * sizeof(*exact));
        memset(&found, 0xEE, sizeof(found));
        check(!gcn_fetch_parse(&found, exact, GCN_FETCH_WORDS_MAX), "a fetch shader is refused");
        check(gcn_fetch_is_equal(&found, &wanted) && found.size == wanted.size,
              "its attributes are not those written");
        check(!wanted.num_attributes ||
                  memcmp(found.attributes, wanted.attributes,
                         wanted.num_attributes * sizeof(wanted.attributes[0])) == 0,
              "an attribute is not the one written");
        /* Any part of it does not end */
        cut = next_random() % count;
        exact = (uint32_t*)realloc(exact, (cut ? cut : 1) * sizeof(*exact));
        check(gcn_fetch_parse(&found, exact, cut) != NULL, "half a fetch shader is taken");
        free(exact);

        /* One thing changed is another */
        found = wanted;
        switch (next_random() % 6) {
        case 0:
            found.vertex_offset_sgpr ^= 1;
            break;
        case 1:
            found.instance_offset_sgpr ^= 1;
            break;
        case 2:
            if (!found.num_attributes--) {
                continue;
            }
            break;
        case 3:
            if (!found.num_ones--) {
                continue;
            }
            break;
        case 4:
            if (!found.num_attributes) {
                continue;
            }
            found.attributes[found.num_attributes - 1].inst_offset ^= 0x100;
            break;
        default:
            if (!found.num_ones) {
                continue;
            }
            found.ones[found.num_ones - 1].vgpr ^= 1;
            break;
        }
        check(!gcn_fetch_is_equal(&found, &wanted), "two that differ are equal");
    }
}

/* Code is known again, without a look past the end of what is there */
static void test_known(void) {
    uint32_t words[GCN_FETCH_WORDS_MAX];
    gcn_fetch_t fetch;
    uint32_t* exact;
    uint32_t count;
    uint32_t i;

    do {
        make_attributes(&fetch, 0);
        count = write_code(words, &fetch, 0);
    } while (count < 20);
    exact = malloc(count * sizeof(*exact));
    memcpy(exact, words, count * sizeof(*exact));
    check(gcn_fetch_is_code(words, count, exact), "code is not known again");
    for (i = 0; i < count; i++) {
        exact[i] ^= 0x100u;
        check(!gcn_fetch_is_code(words, count, exact), "other code is taken for it");
        exact[i] ^= 0x100u;
    }
    free(exact);
    exact = malloc(8 * sizeof(*exact));
    memcpy(exact, words, 8 * sizeof(*exact));
    exact[7] = S_SETPC;
    check(!gcn_fetch_is_code(words, count, exact), "shorter code is taken for it");
    free(exact);
}

static void test_refused(void) {
    static const uint32_t wrong[] = {
        0xBE800300u,                    /* s_mov_b32 */
        0xBF820000u,                    /* s_branch */
        S_LOAD_DWORDX4 + (1u << 22),    /* s_load_dwordx8 */
        V_ADD_I32 | 16u,                /* a register that is no user data's */
        V_ADD_I32 | 2u << 17 | 2u << 9, /* of v2 */
        V_ADD_I32 | 3u << 17,           /* v3 = v0 + */
        V_ADD_I32 + (1u << 25),         /* v_sub_i32 */
        0x7E0002F3u,                    /* v_mov_b32 v0, -1.0 */
        0x7E0004F2u,                    /* v_readfirstlane_b32 */
        BUFFER_LOAD_FORMAT | 4u << 18,  /* a store */
        TBUFFER_LOAD_FORMAT | 4u << 16,
        0xF0000000u, /* an image's */
        0x80000000u  /* s_add_u32 */
    };
    uint32_t words[128];
    gcn_fetch_t fetch;
    uint32_t i;

    for (i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
        words[0] = S_WAITCNT;
        words[1] = wrong[i];
        words[2] = S_WAITCNT;
        words[3] = S_SETPC;
        if (!gcn_fetch_parse(&fetch, words, 4)) {
            printf("gcn_fetch_test: %08lx is taken\n", (unsigned long)wrong[i]);
            failures++;
        }
    }
    for (i = 0; i <= GCN_FETCH_ATTRIBUTES_MAX; i++) {
        words[i * 2] = BUFFER_LOAD_FORMAT;
        words[i * 2 + 1] = 0;
    }
    words[i * 2] = S_SETPC;
    check(gcn_fetch_parse(&fetch, words, i * 2 + 1) != NULL, "33 attributes are taken");
    check(!gcn_fetch_parse(&fetch, words + 2, i * 2 - 1), "32 attributes are refused");
    for (i = 0; i <= GCN_FETCH_ATTRIBUTES_MAX; i++) {
        words[i] = V_MOV_ONE;
    }
    words[i] = S_SETPC;
    check(gcn_fetch_parse(&fetch, words, i + 1) != NULL, "33 registers are taken");
    check(!gcn_fetch_parse(&fetch, words + 1, i), "32 registers are refused");
}

int main(void) {
    test_found_again();
    test_known();
    test_refused();
    if (failures) {
        return 1;
    }
    printf("gcn_fetch_test: ok\n");
    return 0;
}
