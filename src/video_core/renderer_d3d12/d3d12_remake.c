/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_remake.h"

#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

/* The programs' buffers */
#define REMAKE_GAME 0u /* the arguments, or the indices */
#define REMAKE_SAYS 1u /* how many draws there are; or the arguments, which say how many indices   \
                        */
#define REMAKE_TABLE 2u
#define REMAKE_MADE 3u

/* The tables. First what both have: the game's draw is of @LIMIT indices at most, and its first
 * is not looked at when the mask is nought. Places are in words but for indices', in bytes. */
#define REMAKE_LIMIT 0u
#define REMAKE_FIRST_MASK 1u
/* The arguments' */
#define REMAKE_FROM 2u
#define REMAKE_STRIDE 3u
#define REMAKE_COUNT_AT 4u
#define REMAKE_LEAST 5u /* of fewer indices there is nothing */
#define REMAKE_LESS 6u  /* n becomes (n - this) / that * that + that */
#define REMAKE_DIVIDE 7u
#define REMAKE_TIMES 8u
#define REMAKE_MORE 9u
#define REMAKE_WORDS 10u /* 3: which of the game's words the last are, and their masks */
#define REMAKE_MASKS 13u
#define REMAKE_COUNT 16u
#define REMAKE_ARGUMENTS_WORDS 17u
/* The indices': index i is of the game's (i / GROUP) * STEPS[i % GROUP] + PLACES[i % GROUP] */
#define REMAKE_BYTES 2u
#define REMAKE_SAYS_AT 3u
#define REMAKE_GROUP 4u
#define REMAKE_ADD 5u
#define REMAKE_CUT 6u
#define REMAKE_STEPS 7u
#define REMAKE_PLACES 13u
#define REMAKE_ALL 19u /* 3: arguments that say all of them */
#define REMAKE_INDICES_WORDS 22u

#define REMAKE_THREADS 64u

/* --- The shaders --- */

#define REMAKE_ADD_UP(x, y) d3d12_kernel_op(b, DXIL_IR_OP_IAdd32, (x), (y))
#define REMAKE_TAKE(x, y) d3d12_kernel_op(b, DXIL_IR_OP_ISub32, (x), (y))
#define REMAKE_MUL(x, y) d3d12_kernel_op(b, DXIL_IR_OP_IMul32, (x), (y))
#define REMAKE_DIV(x, y) d3d12_kernel_op(b, DXIL_IR_OP_UDiv32, (x), (y))
#define REMAKE_MOD(x, y) d3d12_kernel_op(b, DXIL_IR_OP_UMod32, (x), (y))
#define REMAKE_AND(x, y) d3d12_kernel_op(b, DXIL_IR_OP_BitwiseAnd32, (x), (y))
#define REMAKE_LEFT(x, y) d3d12_kernel_op(b, DXIL_IR_OP_ShiftLeftLogical32, (x), (y))
#define REMAKE_RIGHT(x, y) d3d12_kernel_op(b, DXIL_IR_OP_ShiftRightLogical32, (x), (y))
#define REMAKE_LESS_THAN(x, y) d3d12_kernel_is(b, DXIL_IR_OP_ULessThan32, (x), (y))
#define REMAKE_IF(is, x, y) d3d12_kernel_select(b, (is), (x), (y))
#define REMAKE_LOAD(buffer, at) d3d12_kernel_load(b, (buffer), (at))
#define REMAKE_OF(word) d3d12_kernel_load(b, REMAKE_TABLE, d3d12_kernel_word(word))
#define REMAKE_WORD(word) d3d12_kernel_word(word)

/* How many indices the draw is of that there are, and the first, whose arguments are at word @at
 * of buffer @buffer */
static dxil_ir_value_t remake_count(d3d12_kernel_builder_t* b, uint32_t buffer, dxil_ir_value_t at,
                                    dxil_ir_value_t* first) {
    const dxil_ir_value_t limit = REMAKE_OF(REMAKE_LIMIT);
    const dxil_ir_value_t count = REMAKE_LOAD(buffer, at);
    dxil_ir_value_t left;
    *first = REMAKE_AND(REMAKE_LOAD(buffer, REMAKE_ADD_UP(at, REMAKE_WORD(2))),
                        REMAKE_OF(REMAKE_FIRST_MASK));
    left = REMAKE_IF(REMAKE_LESS_THAN(*first, limit), REMAKE_TAKE(limit, *first), REMAKE_WORD(0));
    return REMAKE_IF(REMAKE_LESS_THAN(count, left), count, left);
}

/* A thread makes one draw's */
static void remake_arguments_program(d3d12_kernel_builder_t* b) {
    dxil_ir_value_t number;
    dxil_ir_value_t from;
    dxil_ir_value_t to;
    dxil_ir_value_t count;
    dxil_ir_value_t made;
    dxil_ir_value_t first;
    uint32_t i;
    d3d12_kernel_begin(b);
    number = d3d12_kernel_thread(b, 0);
    from = REMAKE_ADD_UP(REMAKE_MUL(number, REMAKE_OF(REMAKE_STRIDE)), REMAKE_OF(REMAKE_FROM));
    to = REMAKE_MUL(number, REMAKE_WORD(D3D12_REMAKE_STRIDE / 4u));
    count = remake_count(b, REMAKE_GAME, from, &first);
    made = REMAKE_DIV(REMAKE_TAKE(count, REMAKE_OF(REMAKE_LESS)), REMAKE_OF(REMAKE_DIVIDE));
    made = REMAKE_ADD_UP(REMAKE_MUL(made, REMAKE_OF(REMAKE_TIMES)), REMAKE_OF(REMAKE_MORE));
    made = REMAKE_IF(REMAKE_LESS_THAN(count, REMAKE_OF(REMAKE_LEAST)), REMAKE_WORD(0), made);
    d3d12_kernel_store(b, REMAKE_MADE, to, made);
    /* The instances, of a draw there is */
    made = REMAKE_LOAD(REMAKE_GAME, REMAKE_ADD_UP(from, REMAKE_WORD(1)));
    made = REMAKE_IF(REMAKE_LESS_THAN(number, REMAKE_LOAD(REMAKE_SAYS, REMAKE_OF(REMAKE_COUNT_AT))),
                     made, REMAKE_WORD(0));
    d3d12_kernel_store(b, REMAKE_MADE, REMAKE_ADD_UP(to, REMAKE_WORD(1)), made);
    for (i = 0; i < 3; i++) {
        made = REMAKE_LOAD(REMAKE_GAME, REMAKE_ADD_UP(from, REMAKE_OF(REMAKE_WORDS + i)));
        made = REMAKE_AND(made, REMAKE_OF(REMAKE_MASKS + i));
        d3d12_kernel_store(b, REMAKE_MADE, REMAKE_ADD_UP(to, REMAKE_WORD(2u + i)), made);
    }
}

/* A thread makes one index. @kind: of no indices, of 16 bits, of 32. */
static void remake_indices_program(d3d12_kernel_builder_t* b, unsigned kind) {
    dxil_ir_value_t number;
    dxil_ir_value_t group;
    dxil_ir_value_t part;
    dxil_ir_value_t place;
    dxil_ir_value_t index;
    dxil_ir_value_t count;
    dxil_ir_value_t first;
    d3d12_kernel_begin(b);
    number = d3d12_kernel_thread(b, 0);
    count = remake_count(b, REMAKE_SAYS, REMAKE_OF(REMAKE_SAYS_AT), &first);
    group = REMAKE_DIV(number, REMAKE_OF(REMAKE_GROUP));
    part = REMAKE_MOD(number, REMAKE_OF(REMAKE_GROUP));
    place = REMAKE_MUL(group,
                       REMAKE_LOAD(REMAKE_TABLE, REMAKE_ADD_UP(part, REMAKE_WORD(REMAKE_STEPS))));
    place = REMAKE_ADD_UP(
        place, REMAKE_LOAD(REMAKE_TABLE, REMAKE_ADD_UP(part, REMAKE_WORD(REMAKE_PLACES))));
    /* Past the last is the first again, where a line is closed; for the others it is not drawn */
    place = REMAKE_IF(REMAKE_LESS_THAN(place, count), place, REMAKE_WORD(0));
    index = place;
    if (kind != 0) {
        dxil_ir_value_t at = REMAKE_LEFT(REMAKE_ADD_UP(first, place), REMAKE_WORD(kind));
        at = REMAKE_ADD_UP(at, REMAKE_OF(REMAKE_BYTES));
        index = REMAKE_LOAD(REMAKE_GAME, REMAKE_RIGHT(at, REMAKE_WORD(2)));
        if (kind == 1) {
            index =
                REMAKE_RIGHT(index, REMAKE_LEFT(REMAKE_AND(at, REMAKE_WORD(2)), REMAKE_WORD(3)));
            index = REMAKE_AND(index, REMAKE_WORD(0xffffu));
        }
    }
    index = REMAKE_IF(d3d12_kernel_is(b, DXIL_IR_OP_IEqual32, index, REMAKE_OF(REMAKE_CUT)),
                      REMAKE_WORD(0xffffffffu), REMAKE_ADD_UP(index, REMAKE_OF(REMAKE_ADD)));
    d3d12_kernel_store(b, REMAKE_MADE, number, index);
}

int d3d12_remake_create(d3d12_remake_t* remake, d3d12_device_t* device) {
    d3d12_kernel_builder_t* const b = (d3d12_kernel_builder_t*)malloc(sizeof(*b));
    unsigned kind;
    int made = b != NULL;
    memset(remake, 0, sizeof(*remake));
    if (made) {
        remake_arguments_program(b);
        made = d3d12_kernel_create(&remake->arguments, b, device, REMAKE_THREADS);
    }
    for (kind = 0; made && kind < 3; kind++) {
        remake_indices_program(b, kind);
        made = d3d12_kernel_create(&remake->indices[kind], b, device, REMAKE_THREADS);
    }
    free(b);
    if (!made) {
        d3d12_remake_destroy(remake);
    }
    return made;
}

void d3d12_remake_destroy(d3d12_remake_t* remake) {
    unsigned kind;
    d3d12_kernel_destroy(&remake->arguments);
    for (kind = 0; kind < 3; kind++) {
        d3d12_kernel_destroy(&remake->indices[kind]);
    }
    if (remake->quads) {
        ID3D12Resource_Release(remake->quads);
    }
    memset(remake, 0, sizeof(*remake));
}

/* --- Running them --- */

/* The table's room, and the buffers' views begun with it */
static uint32_t* remake_table(const d3d12_kernel_batch_t* batch, uint32_t words,
                              d3d12_kernel_buffer_t* used, int* needs_submit) {
    uint64_t at = 0;
    uint32_t* const table = (uint32_t*)d3d12_stream_buffer_take(
        batch->stream, batch->device, (uint64_t)words * 4u, 256u, &at, needs_submit);
    if (!table) {
        return NULL;
    }
    memset(used, 0, D3D12_KERNEL_BUFFERS * sizeof(*used));
    used[REMAKE_TABLE].resource = batch->stream->resource;
    used[REMAKE_TABLE].at = at;
    used[REMAKE_TABLE].bytes = (uint64_t)words * 4u;
    used[REMAKE_SAYS] = used[REMAKE_TABLE]; /* until there is something else that says it */
    return table;
}

/* All of @buffer read by the shader */
static void remake_reads(const d3d12_kernel_batch_t* batch, d3d12_buffer_t* buffer,
                         d3d12_kernel_buffer_t* used) {
    d3d12_buffers_transition(buffer, batch->list, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    used->resource = buffer->resource;
    used->at = 0;
    used->bytes = buffer->end - buffer->begin;
}

/* @bytes of the scratch buffer to be written */
static int remake_writes(const d3d12_kernel_batch_t* batch, uint64_t bytes, uint64_t* to,
                         d3d12_kernel_buffer_t* used, int* needs_submit) {
    if (!d3d12_buffers_room(batch->buffers, batch->device, bytes, 256u, to, needs_submit)) {
        return 0;
    }
    d3d12_buffers_transition(&batch->buffers->scratch, batch->list,
                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    used->resource = batch->buffers->scratch.resource;
    used->at = *to;
    used->bytes = bytes;
    used->is_written = 1;
    return 1;
}

int d3d12_remake_arguments(d3d12_remake_t* remake, const d3d12_kernel_batch_t* batch,
                           const d3d12_remake_draws_t* draws, uint64_t* to, int* needs_submit) {
    /* What becomes of a count (liverpool_d3d12_rewrite_count), by REMAKE_LEAST on */
    static const uint8_t counts[5][5] = {
        {0, 0, 1, 1, 0}, {3, 2, 1, 3, 0}, {4, 0, 4, 6, 0}, {0, 0, 1, 1, 0}, {2, 0, 1, 1, 1}};
    const int is_remade = draws->rewrite != LIVERPOOL_D3D12_REWRITE_NONE &&
                          draws->rewrite != LIVERPOOL_D3D12_REWRITE_RECT_LIST;
    d3d12_kernel_buffer_t used[D3D12_KERNEL_BUFFERS];
    uint32_t* const table = remake_table(batch, REMAKE_ARGUMENTS_WORDS, used, needs_submit);
    uint32_t i;
    if (!table || !remake_writes(batch, (uint64_t)draws->count * D3D12_REMAKE_STRIDE, to,
                                 &used[REMAKE_MADE], needs_submit)) {
        return 0;
    }
    table[REMAKE_LIMIT] = draws->limit;
    table[REMAKE_FIRST_MASK] = draws->index_size != 0 ? 0xffffffffu : 0u;
    table[REMAKE_FROM] = (uint32_t)(draws->at / 4u);
    table[REMAKE_STRIDE] = draws->stride / 4u;
    table[REMAKE_COUNT_AT] = draws->counts ? (uint32_t)(draws->counts_at / 4u) : REMAKE_COUNT;
    table[REMAKE_COUNT] = draws->count;
    for (i = 0; i < 5; i++) {
        table[REMAKE_LEAST + i] = counts[draws->rewrite][i];
    }
    /* Without indices: the first vertex and the first instance. They come one word later where
     * there are indices after. */
    for (i = 0; i < 3; i++) {
        const uint32_t word = draws->index_size == 0 && is_remade ? i + 1u : i + 2u;
        const int is_there = !(i == 0 && is_remade) && word < (draws->index_size != 0 ? 5u : 4u);
        table[REMAKE_WORDS + i] = is_there ? word : 0u;
        table[REMAKE_MASKS + i] = is_there ? 0xffffffffu : 0u;
    }
    remake_reads(batch, draws->buffer, &used[REMAKE_GAME]);
    if (draws->counts) {
        remake_reads(batch, draws->counts, &used[REMAKE_SAYS]);
    }
    if (!d3d12_kernel_set(&remake->arguments, batch, used, needs_submit)) {
        return 0;
    }
    ID3D12GraphicsCommandList_Dispatch(batch->list,
                                       (draws->count + REMAKE_THREADS - 1u) / REMAKE_THREADS, 1, 1);
    return 1;
}

/* The table filled in, the sources read, and the dispatch; where it goes is in @used */
static int remake_indices_run(d3d12_remake_t* remake, const d3d12_kernel_batch_t* batch,
                              const d3d12_remake_indices_t* indices, uint32_t* table,
                              d3d12_kernel_buffer_t* used, int* needs_submit) {
    /* The corners of a quad's triangles, and of a fan's: of the fan's the last is the first
     * vertex always (liverpool_d3d12_rewrite_indices) */
    static const uint8_t quad[2][6] = {{4, 4, 4, 4, 4, 4}, {0, 1, 2, 0, 2, 3}};
    static const uint8_t fan[2][6] = {{1, 1, 0, 0, 0, 0}, {1, 2, 0, 0, 0, 0}};
    static const uint8_t same[2][6] = {{1, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0}};
    const uint8_t(*const made)[6] = indices->rewrite == LIVERPOOL_D3D12_REWRITE_QUAD_LIST ? quad
                                    : indices->rewrite == LIVERPOOL_D3D12_REWRITE_FAN     ? fan
                                                                                          : same;
    const uint32_t count = liverpool_d3d12_rewrite_count(indices->rewrite, indices->limit);
    const unsigned kind = indices->index_size == 0 ? 0u : indices->index_size == 2u ? 1u : 2u;
    uint32_t i;
    table[REMAKE_LIMIT] = indices->limit;
    table[REMAKE_FIRST_MASK] = indices->index_size != 0 ? 0xffffffffu : 0u;
    table[REMAKE_BYTES] = (uint32_t)indices->at;
    table[REMAKE_SAYS_AT] =
        indices->arguments ? (uint32_t)(indices->arguments_at / 4u) : (uint32_t)REMAKE_ALL;
    table[REMAKE_GROUP] = made == quad ? 6u : made == fan ? 3u : 1u;
    table[REMAKE_ADD] = indices->add;
    table[REMAKE_CUT] = indices->cuts && kind == 1u ? 0xffffu : 0xffffffffu;
    for (i = 0; i < 6; i++) {
        table[REMAKE_STEPS + i] = made[0][i];
        table[REMAKE_PLACES + i] = made[1][i];
    }
    table[REMAKE_ALL] = indices->limit;
    table[REMAKE_ALL + 1u] = 1u;
    table[REMAKE_ALL + 2u] = 0u;
    if (indices->buffer) {
        remake_reads(batch, indices->buffer, &used[REMAKE_GAME]);
    }
    if (indices->arguments) {
        remake_reads(batch, indices->arguments, &used[REMAKE_SAYS]);
    }
    if (!d3d12_kernel_set(&remake->indices[kind], batch, used, needs_submit)) {
        return 0;
    }
    ID3D12GraphicsCommandList_Dispatch(batch->list, (count + REMAKE_THREADS - 1u) / REMAKE_THREADS,
                                       1, 1);
    return 1;
}

int d3d12_remake_indices(d3d12_remake_t* remake, const d3d12_kernel_batch_t* batch,
                         const d3d12_remake_indices_t* indices, uint64_t* to, int* needs_submit) {
    const uint32_t count = liverpool_d3d12_rewrite_count(indices->rewrite, indices->limit);
    d3d12_kernel_buffer_t used[D3D12_KERNEL_BUFFERS];
    uint32_t* const table = remake_table(batch, REMAKE_INDICES_WORDS, used, needs_submit);
    return table &&
           remake_writes(batch, (uint64_t)count * 4u, to, &used[REMAKE_MADE], needs_submit) &&
           remake_indices_run(remake, batch, indices, table, used, needs_submit);
}

int d3d12_remake_quads(d3d12_remake_t* remake, const d3d12_kernel_batch_t* batch,
                       int* needs_submit) {
    const uint64_t bytes = (uint64_t)D3D12_REMAKE_QUAD_VERTICES / 4u * 6u * 4u;
    d3d12_kernel_buffer_t used[D3D12_KERNEL_BUFFERS];
    d3d12_remake_indices_t indices;
    d3d12_buffer_t made;
    uint32_t* table;
    *needs_submit = 0;
    if (remake->quads) {
        return 1;
    }
    table = remake_table(batch, REMAKE_INDICES_WORDS, used, needs_submit);
    if (!table) {
        return 0;
    }
    memset(&made, 0, sizeof(made));
    made.resource = d3d12_buffers_resource(batch->device, bytes);
    if (!made.resource) {
        return 0;
    }
    made.state = D3D12_RESOURCE_STATE_COMMON;
    memset(&indices, 0, sizeof(indices));
    indices.rewrite = LIVERPOOL_D3D12_REWRITE_QUAD_LIST;
    indices.limit = D3D12_REMAKE_QUAD_VERTICES;
    d3d12_buffers_transition(&made, batch->list, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    used[REMAKE_MADE].resource = made.resource;
    used[REMAKE_MADE].bytes = bytes;
    used[REMAKE_MADE].is_written = 1;
    if (!remake_indices_run(remake, batch, &indices, table, used, needs_submit)) {
        /* The list names it: it is let go of with the batch */
        d3d12_buffers_retire(batch->buffers, made.resource);
        return 0;
    }
    d3d12_buffers_transition(&made, batch->list, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    remake->quads = made.resource;
    remake->quads_address = ID3D12Resource_GetGPUVirtualAddress(made.resource);
    return 1;
}
