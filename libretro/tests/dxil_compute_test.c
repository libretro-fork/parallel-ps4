/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What translated compute shaders (dxil_emit.c) work out on a Direct3D 12 device: programs laid
 * flat by hand are translated, run, and what they stored is held to this file's own arithmetic.
 * One does every operation that is more than one of DXIL's, on numbers with the awkward ones
 * among them; one has its group's threads share memory, wait for each other and change words
 * in single steps; one looks at the lanes. A Direct3D 12 that takes no DXIL skips it. */

#define COBJMACROS
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "video_core/renderer_d3d12/d3d12_device.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"

#define THREADS 64u
#define IN_WORDS 4u
#define OUT_WORDS 128u
#define OUT_BYTES (THREADS * OUT_WORDS * 4u)

static int failures;

static void check(int ok, const char* what, unsigned long thread) {
    if (!ok && failures++ < 40) {
        printf("dxil_compute_test: %s (thread %lu)\n", what, thread);
    }
}

/* A program being put together, in one block */
static dxil_ir_value_t args[4096];
static dxil_ir_inst_t insts[1024];
static dxil_ir_block_t blocks[1];
static dxil_ir_node_t nodes[2];
static dxil_ir_program_t program;

static dxil_ir_value_t value_of(uint32_t type, uint64_t payload) {
    dxil_ir_value_t v;
    v.type = type;
    v.reserved = 0;
    v.payload = payload;
    return v;
}

#define INST(index) value_of(DXIL_IR_TYPE_OPAQUE, index)
#define U1(v) value_of(DXIL_IR_TYPE_U1, v)
#define U32(v) value_of(DXIL_IR_TYPE_U32, v)
#define F32(bits) value_of(DXIL_IR_TYPE_F32, bits)
#define T_U1 DXIL_IR_TYPE_U1
#define T_U8 DXIL_IR_TYPE_U8
#define T_U16 DXIL_IR_TYPE_U16
#define T_U32 DXIL_IR_TYPE_U32
#define T_U64 DXIL_IR_TYPE_U64
#define T_F32 DXIL_IR_TYPE_F32
#define T_NONE DXIL_IR_TYPE_VOID

static uint32_t add(unsigned opcode, uint32_t type, unsigned count, ...) {
    dxil_ir_inst_t* const inst = &insts[program.inst_count];
    va_list list;
    unsigned i;
    inst->opcode = (uint16_t)opcode;
    inst->arg_count = (uint16_t)count;
    inst->type = type;
    inst->first_arg = program.arg_count;
    inst->flags = 0;
    va_start(list, count);
    for (i = 0; i < count; i++) {
        args[program.arg_count++] = va_arg(list, dxil_ir_value_t);
    }
    va_end(list);
    return program.inst_count++;
}

#define ADD1(op, type, a) add(DXIL_IR_OP_##op, type, 1, a)
#define ADD2(op, type, a, b) add(DXIL_IR_OP_##op, type, 2, a, b)
#define ADD3(op, type, a, b, c) add(DXIL_IR_OP_##op, type, 3, a, b, c)
#define ADD4(op, type, a, b, c, d) add(DXIL_IR_OP_##op, type, 4, a, b, c, d)

static uint32_t thread_index;
static uint32_t out_base;
static uint32_t out_count;

static void begin(uint32_t shared_memory_size) {
    memset(&program, 0, sizeof(program));
    program.stage = DXIL_SHADER_COMPUTE;
    program.nodes = nodes;
    program.blocks = blocks;
    program.insts = insts;
    program.args = args;
    program.group_size[0] = THREADS;
    program.group_size[1] = 1;
    program.group_size[2] = 1;
    program.shared_memory_size = shared_memory_size;
    program.user_data_buffer = DXIL_IR_NO_BUFFER;
    thread_index =
        ADD2(GetAttributeU32, T_U32,
             value_of(DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX), U32(0));
    out_base = ADD2(IMul32, T_U32, INST(thread_index), U32(OUT_WORDS));
    out_count = 0;
}

static void end(void) {
    memset(nodes, 0, sizeof(nodes));
    nodes[0].type = DXIL_IR_NODE_BLOCK;
    nodes[1].type = DXIL_IR_NODE_RETURN;
    program.node_count = 2;
    blocks[0].first_inst = 0;
    blocks[0].inst_count = program.inst_count;
    program.block_count = 1;
}

/* The thread's next word of what is stored; its place in the thread's */
static uint32_t store(uint32_t inst, uint32_t type) {
    dxil_ir_value_t value = INST(inst);
    if (out_count >= OUT_WORDS) {
        printf("dxil_compute_test: more stored than there is room for\n");
        exit(1);
    }
    if (type == T_F32) {
        value = INST(ADD1(BitCastU32F32, T_U32, value));
    } else if (type == T_U1) {
        value = INST(ADD3(SelectU32, T_U32, value, U32(1), U32(0)));
    }
    ADD3(StoreBufferU32, T_NONE, U32(1), INST(ADD2(IAdd32, T_U32, INST(out_base), U32(out_count))),
         value);
    return out_count++;
}

/* ---- running one ---- */

static d3d12_device_t device;
static uint32_t inputs[THREADS * IN_WORDS];
static uint32_t results[OUT_BYTES / 4u];

static ID3D12Resource* make_buffer(D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state,
                                   D3D12_RESOURCE_FLAGS flags, UINT64 size) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource* resource = NULL;
    memset(&heap, 0, sizeof(heap));
    heap.Type = type;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    if (FAILED(ID3D12Device_CreateCommittedResource(device.device, &heap, D3D12_HEAP_FLAG_NONE,
                                                    &desc, state, NULL, &IID_ID3D12Resource,
                                                    (void**)&resource))) {
        return NULL;
    }
    return resource;
}

static void write_out(const char* dir, const char* name, const void* bytes, size_t size) {
    char path[512];
    FILE* file;
    if (!dir || strlen(dir) + strlen(name) + 2 > sizeof(path)) {
        return;
    }
    sprintf(path, "%s/%s", dir, name);
    file = fopen(path, "wb");
    if (file) {
        fwrite(bytes, 1, size, file);
        fclose(file);
    }
}

/* Translates the program. Its container's size, 0 if it was refused. */
static size_t translate(const char* name, const char* dir, unsigned char** container,
                        dxil_emit_result_t* result) {
    dxil_limits_t limits;
    size_t storage_size;
    size_t room;
    void* storage;
    void* scratch;
    dxil_module_t* module;
    size_t size = 0;
    dxil_emit_limits(&program, &limits);
    storage_size = dxil_module_storage(&limits);
    room = dxil_emit_container_room(&program);
    storage = malloc(storage_size);
    scratch = malloc(dxil_emit_scratch_size(&program));
    *container = (unsigned char*)malloc(room);
    if (!storage || !scratch || !*container) {
        printf("dxil_compute_test: no memory\n");
        exit(1);
    }
    module = dxil_module_init(storage, storage_size, &limits);
    if (!module ||
        !dxil_emit(&program, module, scratch, dxil_emit_scratch_size(&program), result)) {
        printf("dxil_compute_test: %s refused at instruction %u, opcode %u\n", name,
               (unsigned)result->refused_inst, (unsigned)result->refused_opcode);
        failures++;
    } else {
        size = dxil_shader_write(*container, room, &result->shader, module);
        if (!size) {
            printf("dxil_compute_test: %s makes no container\n", name);
            failures++;
        } else {
            write_out(dir, name, *container, size);
        }
    }
    free(scratch);
    free(storage);
    return size;
}

/* Runs the program on one group and gives what it stored in results. 0 if it did not run. */
static int run(const char* name) {
    static dxil_emit_result_t emitted;
    unsigned char* container = NULL;
    const size_t size = translate(name, NULL, &container, &emitted);
    D3D12_ROOT_PARAMETER parameters[2];
    D3D12_ROOT_SIGNATURE_DESC root_desc;
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc;
    D3D12_RESOURCE_BARRIER barrier;
    ID3D12RootSignature* root = NULL;
    ID3D12PipelineState* pipeline = NULL;
    ID3D12Resource* input = NULL;
    ID3D12Resource* output = NULL;
    ID3D12Resource* readback = NULL;
    ID3D12CommandAllocator* allocator = NULL;
    ID3D12GraphicsCommandList* list = NULL;
    ID3D12CommandList* lists[1];
    D3D12_RANGE range;
    void* mapped = NULL;
    int ran = 0;
    HRESULT hr = E_FAIL;

    if (!size) {
        free(container);
        return 0;
    }
    /* The input in t0, what is stored in u1, both raw buffers: root descriptors do */
    memset(parameters, 0, sizeof(parameters));
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[1].Descriptor.ShaderRegister = 1;
    memset(&root_desc, 0, sizeof(root_desc));
    root_desc.NumParameters = 2;
    root_desc.pParameters = parameters;
    root = d3d12_pipeline_root_signature_create(&device, &root_desc);
    memset(&desc, 0, sizeof(desc));
    desc.pRootSignature = root;
    desc.CS.pShaderBytecode = container;
    desc.CS.BytecodeLength = size;
    if (root) {
        hr = ID3D12Device_CreateComputePipelineState(device.device, &desc, &IID_ID3D12PipelineState,
                                                     (void**)&pipeline);
    }
    if (FAILED(hr)) {
        printf("dxil_compute_test: no pipeline of %s (0x%08lx)\n", name, (unsigned long)hr);
        failures++;
        goto done;
    }
    input = make_buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                        D3D12_RESOURCE_FLAG_NONE, sizeof(inputs));
    output = make_buffer(D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, OUT_BYTES);
    readback = make_buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                           D3D12_RESOURCE_FLAG_NONE, OUT_BYTES);
    if (!input || !output || !readback || FAILED(ID3D12Resource_Map(input, 0, NULL, &mapped)) ||
        FAILED(ID3D12Device_CreateCommandAllocator(device.device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                   &IID_ID3D12CommandAllocator,
                                                   (void**)&allocator)) ||
        FAILED(ID3D12Device_CreateCommandList(device.device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                              allocator, pipeline, &IID_ID3D12GraphicsCommandList,
                                              (void**)&list))) {
        printf("dxil_compute_test: no buffers or list\n");
        failures++;
        goto done;
    }
    memcpy(mapped, inputs, sizeof(inputs));
    ID3D12Resource_Unmap(input, 0, NULL);
    ID3D12GraphicsCommandList_SetComputeRootSignature(list, root);
    ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(
        list, 0, ID3D12Resource_GetGPUVirtualAddress(input));
    ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(
        list, 1, ID3D12Resource_GetGPUVirtualAddress(output));
    ID3D12GraphicsCommandList_Dispatch(list, 1, 1, 1);
    memset(&barrier, 0, sizeof(barrier));
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = output;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, readback, 0, output, 0, OUT_BYTES);
    if (FAILED(ID3D12GraphicsCommandList_Close(list))) {
        failures++;
        goto done;
    }
    lists[0] = (ID3D12CommandList*)list;
    ID3D12CommandQueue_ExecuteCommandLists(device.queue, 1, lists);
    d3d12_device_wait(&device, d3d12_device_mark(&device));
    range.Begin = 0;
    range.End = OUT_BYTES;
    if (SUCCEEDED(ID3D12Resource_Map(readback, 0, &range, &mapped))) {
        memcpy(results, mapped, sizeof(results));
        range.End = 0;
        ID3D12Resource_Unmap(readback, 0, &range);
        ran = 1;
    }
done:
    if (list) {
        ID3D12GraphicsCommandList_Release(list);
    }
    if (allocator) {
        ID3D12CommandAllocator_Release(allocator);
    }
    if (readback) {
        ID3D12Resource_Release(readback);
    }
    if (output) {
        ID3D12Resource_Release(output);
    }
    if (input) {
        ID3D12Resource_Release(input);
    }
    if (pipeline) {
        ID3D12PipelineState_Release(pipeline);
    }
    if (root) {
        ID3D12RootSignature_Release(root);
    }
    free(container);
    return ran;
}

#define RESULT(thread, place) results[(thread) * OUT_WORDS + (place)]

/* ---- the numbers ---- */

static float as_float(uint32_t bits) {
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static uint32_t as_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/* A float a GPU has to give an exact answer for: no NaN, and not so small that it may be
 * taken for nothing */
static int is_plain(uint32_t bits) {
    const uint32_t exponent = bits >> 23 & 0xffu;
    return exponent != 255 && (exponent != 0 || (bits & 0x7fffffffu) == 0);
}

static int near_float(uint32_t got, float expected, float relative) {
    const float value = as_float(got);
    const float allowed = (float)fabs(expected) * relative + 1e-37f;
    return value == expected || fabs(value - expected) <= allowed;
}

static uint32_t top_bit(uint32_t value) {
    uint32_t i;
    for (i = 32; i-- != 0;) {
        if (value >> i & 1) {
            return i;
        }
    }
    return 0xffffffffu;
}

static uint32_t low_bit(uint32_t value) {
    uint32_t i;
    for (i = 0; i < 32; i++) {
        if (value >> i & 1) {
            return i;
        }
    }
    return 0xffffffffu;
}

static uint32_t bit_count(uint32_t value) {
    uint32_t count = 0;
    for (; value; value &= value - 1) {
        count++;
    }
    return count;
}

/* Three floats a half can be nearest to are told apart by at most one in the last place:
 * which way it rounds is the device's */
static uint32_t half_of(float value) {
    const uint32_t bits = as_bits(value);
    const uint32_t sign = bits >> 16 & 0x8000u;
    const float size = (float)fabs(value);
    int exponent;
    if (size >= 65504.f) {
        return sign | (size == 65504.f ? 0x7bffu : 0x7c00u);
    }
    if (size < 6.103515625e-05f) {
        return sign | (uint32_t)(size * 16777216.f);
    }
    exponent = (int)(bits >> 23 & 0xffu) - 127 + 15;
    return sign | (uint32_t)exponent << 10 | (bits >> 13 & 0x3ffu);
}

static float half_to_float(uint32_t half) {
    const uint32_t exponent = half >> 10 & 31u;
    const float mantissa = (float)(half & 0x3ffu);
    const float size =
        exponent == 0 ? mantissa / 16777216.f : (float)ldexp(1024.f + mantissa, (int)exponent - 25);
    return half & 0x8000u ? -size : size;
}

static int near_word(uint32_t got, uint32_t expected) {
    return got == expected || got == expected + 1 || got + 1 == expected;
}

/* To the nearest whole number, the even one of two */
static float round_even(float value) {
    const double below = floor(value);
    const double past = value - below;
    const int up = past > 0.5 || (past == 0.5 && fmod(below, 2.0) != 0.0);
    return (float)(up ? below + 1.0 : below);
}

static uint32_t normalized(float value, int is_signed, unsigned bits) {
    const float largest = (float)((1u << (is_signed ? bits - 1 : bits)) - 1u);
    const float least = is_signed ? -1.f : 0.f;
    const float clamped = value < least ? least : value > 1.f ? 1.f : value;
    const float whole = round_even(clamped * largest);
    const uint32_t word = is_signed ? (uint32_t)(int32_t)whole : (uint32_t)whole;
    return bits == 32 ? word : word & ((1u << bits) - 1u);
}

static float from_normalized(uint32_t word, int is_signed, unsigned at, unsigned bits) {
    const uint32_t field = word >> at & ((1u << bits) - 1u);
    const float largest = (float)((1u << (is_signed ? bits - 1 : bits)) - 1u);
    float value = (float)field;
    if (is_signed) {
        value = (float)((int32_t)(field << (32 - bits)) >> (32 - bits)) / largest;
        return value < -1.f ? -1.f : value;
    }
    return value / largest;
}

static uint32_t random_state = 12345;

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

static void make_inputs(void) {
    static const uint32_t awkward[] = {0u,          1u,          0xffffffffu, 0x80000000u,
                                       0x7fffffffu, 0x3f800000u, 0xbf800000u, 0x7f800000u,
                                       0x3f000000u, 0x00800000u, 0x7f7fffffu, 0x477fe000u};
    unsigned i;
    for (i = 0; i < THREADS * IN_WORDS; i++) {
        const unsigned thread = i / IN_WORDS;
        if (thread < 12) {
            inputs[i] = awkward[(thread + i % IN_WORDS * 5) % 12];
        } else if (thread < 32) {
            inputs[i] = next_random() >> next_random() % 32;
        } else {
            /* Floats from -2 to 2, and some up to 4000 */
            const float value = (float)((int)(next_random() >> 12) - 524288) / 262144.f;
            inputs[i] = as_bits(thread < 56 ? value : value * 2000.f);
        }
    }
}

/* ---- the operations ---- */

static const unsigned packs[][3] = {
    /* the opcode; signed; the layout: 0 two of 16, 1 four of 8, 2 three of 10 and one of 2 */
    {DXIL_IR_OP_PackUnorm2x16, 0, 0},       {DXIL_IR_OP_PackSnorm2x16, 1, 0},
    {DXIL_IR_OP_PackUnorm4x8, 0, 1},        {DXIL_IR_OP_PackSnorm4x8, 1, 1},
    {DXIL_IR_OP_PackUnorm2_10_10_10, 0, 2}, {DXIL_IR_OP_PackSnorm2_10_10_10, 1, 2}};
static const unsigned integer_packs[][3] = {{DXIL_IR_OP_PackUint2x16, 0, 0},
                                            {DXIL_IR_OP_PackSint4x8, 1, 1},
                                            {DXIL_IR_OP_PackUint2_10_10_10, 0, 2}};
static const unsigned unpacks[][3] = {{DXIL_IR_OP_UnpackUnorm2_10_10_10, 0, 2},
                                      {DXIL_IR_OP_UnpackSnorm2_10_10_10, 1, 2},
                                      {DXIL_IR_OP_UnpackUint2_10_10_10, 0, 2},
                                      {DXIL_IR_OP_UnpackSint2_10_10_10, 1, 2}};
static const unsigned layouts[3][4] = {{16, 16, 0, 0}, {8, 8, 8, 8}, {10, 10, 10, 2}};

enum {
    AT_REVERSE,
    AT_COUNT,
    AT_LOW,
    AT_HIGH,
    AT_SIGNED_HIGH,
    AT_MUL_HIGH,
    AT_SIGNED_CLAMP,
    AT_CLAMP,
    AT_INSERT,
    AT_EXTRACT,
    AT_FLOAT_CLAMP,
    AT_SATURATE,
    AT_LDEXP,
    AT_FREXP,
    AT_FREXP_EXPONENT,
    AT_POWER,
    AT_HALVES,
    AT_SMALL_FLOATS,
    AT_FROM_SMALL,
    AT_PACKS = AT_FROM_SMALL + 3,
    AT_INTEGER_PACKS = AT_PACKS + 6,
    AT_UNPACKS = AT_INTEGER_PACKS + 3,
    AT_WIDE = AT_UNPACKS + 16
};

static void stored_at(uint32_t place, uint32_t wanted) {
    if (place != wanted) {
        printf("dxil_compute_test: stored at %u, not %u\n", (unsigned)place, (unsigned)wanted);
        exit(1);
    }
}

static void build_operations(void) {
    uint32_t in, a, b, c, d, fa, pair, triple, all, x;
    unsigned i;
    unsigned k;
    begin(0);
    in = ADD2(LoadBufferU32x4, DXIL_IR_TYPE_U32X4, U32(0),
              INST(ADD2(IMul32, T_U32, INST(thread_index), U32(IN_WORDS))));
    a = ADD2(CompositeExtractU32x4, T_U32, INST(in), U32(0));
    b = ADD2(CompositeExtractU32x4, T_U32, INST(in), U32(1));
    c = ADD2(CompositeExtractU32x4, T_U32, INST(in), U32(2));
    d = ADD2(CompositeExtractU32x4, T_U32, INST(in), U32(3));
    fa = ADD1(BitCastF32U32, T_F32, INST(a));
    b = ADD2(IAdd32, T_U32, INST(b), U32(0));
    pair = ADD2(CompositeConstructF32x2, DXIL_IR_TYPE_F32X2, INST(fa),
                INST(ADD1(BitCastF32U32, T_F32, INST(b))));
    x = ADD1(BitCastF32U32, T_F32, INST(c));
    triple = ADD3(CompositeConstructF32x3, DXIL_IR_TYPE_F32X3, INST(fa),
                  INST(ADD1(BitCastF32U32, T_F32, INST(b))), INST(x));
    all = ADD4(CompositeConstructF32x4, DXIL_IR_TYPE_F32X4, INST(fa),
               INST(ADD1(BitCastF32U32, T_F32, INST(b))), INST(x),
               INST(ADD1(BitCastF32U32, T_F32, INST(d))));

    stored_at(store(ADD1(BitReverse32, T_U32, INST(a)), T_U32), AT_REVERSE);
    stored_at(store(ADD1(BitCount32, T_U32, INST(a)), T_U32), AT_COUNT);
    store(ADD1(FindILsb32, T_U32, INST(a)), T_U32);
    store(ADD1(FindUMsb32, T_U32, INST(a)), T_U32);
    store(ADD1(FindSMsb32, T_U32, INST(a)), T_U32);
    stored_at(store(ADD2(SMulHi, T_U32, INST(a), INST(b)), T_U32), AT_MUL_HIGH);
    store(ADD3(SClamp32, T_U32, INST(a), U32(0xffffff00u), U32(100)), T_U32);
    store(ADD3(UClamp32, T_U32, INST(a), U32(7), U32(0x80000001u)), T_U32);
    store(ADD4(BitFieldInsert32, T_U32, INST(a), INST(b),
               INST(ADD2(BitwiseAnd32, T_U32, INST(c), U32(31))), U32(9)),
          T_U32);
    stored_at(store(ADD3(BitFieldSExtract, T_U32, INST(a), U32(0),
                         INST(ADD2(UMin32, T_U32, INST(d), U32(32)))),
                    T_U32),
              AT_EXTRACT);
    store(ADD3(FPClamp32, T_F32, INST(fa), F32(0xbf000000u), F32(0x3fa00000u)), T_F32);
    store(ADD3(FPClamp32, T_F32, INST(fa), F32(0), F32(0x3f800000u)), T_F32);
    store(ADD2(FPLdexp, T_F32, INST(fa),
               INST(ADD2(ISub32, T_U32, INST(ADD2(BitwiseAnd32, T_U32, INST(b), U32(255))),
                         U32(128)))),
          T_F32);
    store(ADD1(FPFrexpSig32, T_F32, INST(fa)), T_F32);
    store(ADD1(FPFrexpExp32, T_U32, INST(fa)), T_U32);
    stored_at(
        store(ADD2(FPPow, T_F32, INST(ADD1(FPAbs32, T_F32, INST(fa))), F32(0x3fd9999au)), T_F32),
        AT_POWER);
    store(ADD1(PackHalf2x16, T_U32, INST(pair)), T_U32);
    stored_at(store(ADD1(PackUfloat10_11_11, T_U32, INST(triple)), T_U32), AT_SMALL_FLOATS);
    x = ADD1(UnpackUfloat10_11_11, DXIL_IR_TYPE_F32X3, INST(a));
    for (k = 0; k < 3; k++) {
        store(ADD2(CompositeExtractF32x3, T_F32, INST(x), U32(k)), T_F32);
    }
    for (i = 0; i < 6; i++) {
        k = store(add(packs[i][0], T_U32, 1, packs[i][2] ? INST(all) : INST(pair)), T_U32);
        stored_at(k, AT_PACKS + i);
    }
    for (i = 0; i < 3; i++) {
        k = store(add(integer_packs[i][0], T_U32, 1, integer_packs[i][2] ? INST(all) : INST(pair)),
                  T_U32);
        stored_at(k, AT_INTEGER_PACKS + i);
    }
    for (i = 0; i < 4; i++) {
        x = add(unpacks[i][0], DXIL_IR_TYPE_F32X4, 1, INST(a));
        for (k = 0; k < 4; k++) {
            store(ADD2(CompositeExtractF32x4, T_F32, INST(x), U32(k)), T_F32);
        }
    }
    x = ADD1(PackUint2x32, T_U64,
             INST(ADD2(CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, INST(a), INST(b))));
    stored_at(store(ADD1(BitCount64, T_U32, INST(x)), T_U32), AT_WIDE);
    store(ADD1(FindILsb64, T_U32, INST(x)), T_U32);
    store(ADD1(FindUMsb64, T_U32, INST(x)), T_U32);
    x = ADD1(UnpackUint2x32, DXIL_IR_TYPE_U32X2,
             INST(ADD4(BitFieldInsert64, T_U64, INST(x), value_of(T_U64, 1),
                       INST(ADD2(BitwiseAnd32, T_U32, INST(c), U32(63))), U32(3))));
    store(ADD2(CompositeExtractU32x2, T_U32, INST(x), U32(0)), T_U32);
    store(ADD2(CompositeExtractU32x2, T_U32, INST(x), U32(1)), T_U32);
    end();
}

static void check_operations(void) {
    unsigned t;
    for (t = 0; t < THREADS; t++) {
        const uint32_t* const in = &inputs[t * IN_WORDS];
        const uint32_t a = in[0];
        const uint32_t b = in[1];
        const float fa = as_float(a);
        const uint32_t* const got = &RESULT(t, 0);
        uint32_t expected;
        unsigned i;
        unsigned k;
        for (expected = 0, i = 0; i < 32; i++) {
            expected |= (a >> i & 1) << (31 - i);
        }
        check(got[AT_REVERSE] == expected, "bits turned round", t);
        check(got[AT_COUNT] == bit_count(a), "bits counted", t);
        check(got[AT_LOW] == low_bit(a), "the lowest bit", t);
        check(got[AT_HIGH] == top_bit(a), "the highest bit", t);
        check(got[AT_SIGNED_HIGH] == top_bit(a >> 31 ? ~a : a), "the highest unlike the sign", t);
        check(got[AT_MUL_HIGH] ==
                  (uint32_t)((uint64_t)((int64_t)(int32_t)a * (int64_t)(int32_t)b) >> 32),
              "the upper half of a signed product", t);
        check(got[AT_SIGNED_CLAMP] == (uint32_t)((int32_t)a < -256  ? -256
                                                 : (int32_t)a > 100 ? 100
                                                                    : (int32_t)a),
              "a signed clamp", t);
        check(got[AT_CLAMP] == (a < 7 ? 7 : a > 0x80000001u ? 0x80000001u : a), "a clamp", t);
        expected = 0x1ffu << (in[2] & 31);
        check(got[AT_INSERT] == ((a & ~expected) | (b << (in[2] & 31) & expected)),
              "a bit field put in", t);
        k = in[3] < 32 ? in[3] : 32;
        expected = k == 0 ? 0 : (uint32_t)((int32_t)(a << (32 - k)) >> (32 - k));
        check(got[AT_EXTRACT] == expected, "a bit field of a width known only here", t);
        if (is_plain(a)) {
            int exponent = 0;
            float part = fa;
            check(as_float(got[AT_FLOAT_CLAMP]) == (fa < -0.5f   ? -0.5f
                                                    : fa > 1.25f ? 1.25f
                                                                 : fa),
                  "a float's clamp", t);
            check(as_float(got[AT_SATURATE]) == (fa < 0.f   ? 0.f
                                                 : fa > 1.f ? 1.f
                                                            : fa),
                  "a clamp from nought to one", t);
            if (fa != 0.f) {
                part = (float)frexp(fa, &exponent);
            }
            check(as_float(got[AT_FREXP]) == part && got[AT_FREXP_EXPONENT] == (uint32_t)exponent,
                  "a float's fraction and exponent", t);
            part = (float)ldexp(fa, (int)(b & 255) - 128);
            if (is_plain(as_bits(part)) && part != 0.f) {
                check(as_float(got[AT_LDEXP]) == part, "a float times a power of two", t);
            }
            if (fabs(fa) > 1e-10f && fabs(fa) < 1e10f) {
                check(near_float(got[AT_POWER], (float)pow(fabs(fa), 1.7f), 1e-4f), "a power", t);
            }
        } else if (a == 0x7f800000u) {
            check(got[AT_FREXP] == a && got[AT_FREXP_EXPONENT] == 0, "an infinity's parts", t);
        } else if ((a & 0x7fffffffu) > 0x7f800000u) {
            check(as_float(got[AT_FLOAT_CLAMP]) == -0.5f && got[AT_SATURATE] == 0,
                  "a NaN clamped to the least", t);
        }
        /* The formats, of floats a half can hold */
        for (i = 0, k = 1; i < 4; i++) {
            k = k && is_plain(in[i]) && fabs(as_float(in[i])) < 65000.f;
        }
        if (k) {
            const uint32_t small[3] = {got[AT_SMALL_FLOATS] & 0x7ff,
                                       got[AT_SMALL_FLOATS] >> 11 & 0x7ff,
                                       got[AT_SMALL_FLOATS] >> 22};
            check(near_word(got[AT_HALVES] & 0xffffu, half_of(fa)) &&
                      near_word(got[AT_HALVES] >> 16, half_of(as_float(b))),
                  "two halves", t);
            for (i = 0; i < 3; i++) {
                const float value = as_float(in[i]);
                check(near_word(small[i], value <= 0.f ? 0 : half_of(value) >> (i < 2 ? 4 : 5)),
                      "11, 11 and 10 bits of float", t);
            }
            for (i = 0; i < 6; i++) {
                const unsigned* const bits = layouts[packs[i][2]];
                unsigned at = 0;
                expected = 0;
                for (k = 0; k < 4 && bits[k]; k++) {
                    expected |= normalized(as_float(in[k]), (int)packs[i][1], bits[k]) << at;
                    at += bits[k];
                }
                check(got[AT_PACKS + i] == expected, "normalized values packed", t * 10 + i);
            }
        }
        for (i = 0; i < 3; i++) {
            const unsigned* const bits = layouts[integer_packs[i][2]];
            unsigned at = 0;
            int plain = 1;
            expected = 0;
            for (k = 0; k < 4 && bits[k]; k++) {
                /* A NaN's bits, and a very small number's, need not go through a float */
                plain = plain && is_plain(in[k]);
                expected |= (in[k] & ((1u << bits[k]) - 1u)) << at;
                at += bits[k];
            }
            check(!plain || got[AT_INTEGER_PACKS + i] == expected, "whole numbers packed", t);
        }
        for (i = 0; i < 3; i++) {
            const uint32_t field = i < 2 ? a >> (11 * i) & 0x7ff : a >> 22;
            const uint32_t half = field << (i < 2 ? 4 : 5);
            if ((half >> 10) != 31) {
                check(as_float(got[AT_FROM_SMALL + i]) == half_to_float(half),
                      "a float of 11 or 10 bits", t);
            }
        }
        for (i = 0; i < 4; i++) {
            unsigned at = 0;
            for (k = 0; k < 4; k++) {
                const unsigned bits = layouts[2][k];
                const uint32_t word = got[AT_UNPACKS + i * 4 + k];
                const uint32_t field = a >> at & ((1u << bits) - 1u);
                if (i < 2) {
                    check(near_float(word, from_normalized(a, (int)unpacks[i][1], at, bits), 1e-6f),
                          "normalized values taken apart", t);
                } else {
                    expected =
                        i == 2 ? field : (uint32_t)((int32_t)(field << (32 - bits)) >> (32 - bits));
                    check(!is_plain(expected) || word == expected, "whole numbers taken apart", t);
                }
                at += bits;
            }
        }
        check(got[AT_WIDE] == bit_count(a) + bit_count(b), "64 bits counted", t);
        expected = a ? low_bit(a) : b ? low_bit(b) + 32 : 0xffffffffu;
        check(got[AT_WIDE + 1] == expected, "the lowest of 64 bits", t);
        expected = b ? top_bit(b) + 32 : top_bit(a);
        check(got[AT_WIDE + 2] == expected, "the highest of 64 bits", t);
        {
            const uint64_t both = (uint64_t)b << 32 | a;
            const unsigned first = in[2] & 63;
            const uint64_t mask = (uint64_t)7 << first;
            const uint64_t wide = (both & ~mask) | ((uint64_t)1 << first & mask);
            check(got[AT_WIDE + 3] == (uint32_t)wide && got[AT_WIDE + 4] == (uint32_t)(wide >> 32),
                  "a bit field put in 64 bits", t);
        }
    }
}

/* ---- shared memory ---- */

#define COUNTERS 256u
#define NARROW 512u
#define WIDE 1024u
#define BYTES_AT 100u /* a word of each thread's, written a byte and 16 bits at a time */

static uint32_t shared_place(uint32_t base, uint32_t thread, uint32_t size) {
    return ADD2(IAdd32, T_U32, INST(ADD2(IMul32, T_U32, INST(thread), U32(size))), U32(base));
}

static void build_shared(void) {
    const uint32_t none = 0;
    uint32_t next, x, t;
    begin(WIDE + THREADS * 8u);
    t = thread_index;
    next = ADD2(BitwiseAnd32, T_U32, INST(ADD2(IAdd32, T_U32, INST(t), U32(1))), U32(THREADS - 1));
    ADD2(WriteSharedU32, T_NONE, INST(shared_place(0, t, 4)),
         INST(ADD2(IMul32, T_U32, INST(t), U32(7))));
    ADD2(WriteSharedU32, T_NONE,
         INST(shared_place(COUNTERS, ADD2(BitwiseAnd32, T_U32, INST(t), U32(15)), 4)), U32(none));
    x = ADD1(ConvertU16U32, T_U16, INST(ADD2(IMul32, T_U32, INST(t), U32(1000))));
    ADD2(WriteSharedU16, T_NONE, INST(shared_place(NARROW, t, 2)), INST(x));
    x = ADD1(PackUint2x32, T_U64,
             INST(ADD2(CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, INST(t),
                       INST(ADD1(BitwiseNot32, T_U32, INST(t))))));
    ADD2(WriteSharedU64, T_NONE, INST(shared_place(WIDE, t, 8)), INST(x));
    add(DXIL_IR_OP_Barrier, T_NONE, 0);
    store(ADD1(LoadSharedU32, T_U32, INST(shared_place(0, next, 4))), T_U32);
    store(ADD1(ConvertU32U16, T_U32,
               INST(ADD1(LoadSharedU16, T_U16, INST(shared_place(NARROW, next, 2))))),
          T_U32);
    x = ADD1(UnpackUint2x32, DXIL_IR_TYPE_U32X2,
             INST(ADD1(LoadSharedU64, T_U64, INST(shared_place(WIDE, next, 8)))));
    store(ADD2(CompositeExtractU32x2, T_U32, INST(x), U32(0)), T_U32);
    store(ADD2(CompositeExtractU32x2, T_U32, INST(x), U32(1)), T_U32);
    /* What each was before, of the two that say something thread by thread */
    store(ADD1(SharedAtomicInc32, T_U32, U32(COUNTERS)), T_U32);
    store(ADD3(SharedAtomicCmpSwap32, T_U32, U32(COUNTERS + 4),
               INST(ADD2(IAdd32, T_U32, INST(t), U32(1))), U32(0)),
          T_U32);
    ADD2(SharedAtomicIAdd32, T_U32, U32(COUNTERS + 8), INST(t));
    ADD2(SharedAtomicISub32, T_U32, U32(COUNTERS + 12), INST(t));
    ADD2(SharedAtomicSMin32, T_U32, U32(COUNTERS + 16),
         INST(ADD2(ISub32, T_U32, INST(t), U32(20))));
    ADD2(SharedAtomicSMax32, T_U32, U32(COUNTERS + 20),
         INST(ADD2(ISub32, T_U32, INST(t), U32(20))));
    ADD2(SharedAtomicUMax32, T_U32, U32(COUNTERS + 24), INST(ADD2(ISub32, T_U32, U32(3), INST(t))));
    ADD2(SharedAtomicOr32, T_U32, U32(COUNTERS + 28),
         INST(ADD2(ShiftLeftLogical32, T_U32, U32(1),
                   INST(ADD2(BitwiseAnd32, T_U32, INST(t), U32(15))))));
    ADD2(SharedAtomicXor32, T_U32, U32(COUNTERS + 32), INST(t));
    ADD1(SharedAtomicDec32, T_U32, U32(COUNTERS + 36));
    add(DXIL_IR_OP_WorkgroupMemoryBarrier, T_NONE, 0);
    add(DXIL_IR_OP_Barrier, T_NONE, 0);
    ADD2(SharedAtomicAnd32, T_U32, U32(COUNTERS + 28), U32(0xff0fu));
    add(DXIL_IR_OP_Barrier, T_NONE, 0);
    store(ADD1(LoadSharedU32, T_U32,
               INST(shared_place(COUNTERS, ADD2(BitwiseAnd32, T_U32, INST(t), U32(15)), 4))),
          T_U32);
    /* A word of the buffer: 16 bits by this thread, and the two bytes above by the next */
    x = ADD2(IAdd32, T_U32, INST(out_base), U32(BYTES_AT));
    ADD3(StoreBufferU32, T_NONE, U32(1), INST(x), U32(0xffffffffu));
    add(DXIL_IR_OP_DeviceMemoryBarrier, T_NONE, 0);
    add(DXIL_IR_OP_Barrier, T_NONE, 0);
    ADD3(StoreBufferU16, T_NONE, U32(1), INST(ADD2(IMul32, T_U32, INST(x), U32(2))),
         INST(ADD1(ConvertU16U32, T_U16, INST(ADD2(IMul32, T_U32, INST(t), U32(300))))));
    x = ADD2(IAdd32, T_U32, INST(ADD2(IMul32, T_U32, INST(next), U32(OUT_WORDS))), U32(BYTES_AT));
    ADD3(StoreBufferU8, T_NONE, U32(1), INST(shared_place(2, x, 4)),
         INST(ADD1(ConvertU8U32, T_U8, INST(t))));
    ADD3(StoreBufferU8, T_NONE, U32(1), INST(shared_place(3, x, 4)), value_of(T_U8, 0xa5));
    end();
}

static void check_shared(void) {
    uint32_t turns[2] = {0, 0};
    uint32_t winner = 0;
    unsigned t;
    unsigned i;
    for (t = 0; t < THREADS; t++) {
        const uint32_t next = (t + 1) % THREADS;
        const uint32_t before = (t + THREADS - 1) % THREADS;
        check(RESULT(t, 0) == next * 7, "the next thread's word", t);
        check(RESULT(t, 1) == next * 1000 % 65536, "the next thread's 16 bits", t);
        check(RESULT(t, 2) == next && RESULT(t, 3) == ~next, "the next thread's 64 bits", t);
        check(RESULT(t, 4) < THREADS && !(turns[RESULT(t, 4) / 32 % 2] >> RESULT(t, 4) % 32 & 1),
              "a number of its own from counting up", t);
        turns[RESULT(t, 4) / 32 % 2] |= 1u << RESULT(t, 4) % 32;
        if (RESULT(t, 5) == 0) {
            check(winner == 0, "one thread alone finds what it looks for", t);
            winner = t + 1;
        }
        check(RESULT(t, BYTES_AT) == ((t * 300 % 65536) | before << 16 | 0xa5000000u),
              "a word written by two threads", t);
    }
    check(winner != 0, "a thread finds what it looks for", 0);
    for (i = 0; i < 10; i++) {
        /* The sum of the threads' numbers is 2016 */
        static const uint32_t left[10] = {THREADS, 0,           2016,    0u - 2016u, 0u - 20u,
                                          43,      0xffffffffu, 0xff0fu, 0,          0u - THREADS};
        check(RESULT(i, 6) == (i == 1 ? winner : left[i]), "what the threads left", i);
    }
}

/* ---- lanes ---- */

static void build_lanes(void) {
    uint32_t condition, ballot, t;
    begin(0);
    t = thread_index;
    condition =
        ADD2(IEqual32, T_U1,
             INST(ADD2(BitwiseAnd32, T_U32, INST(ADD2(IMul32, T_U32, INST(t), U32(5))), U32(12))),
             U32(4));
    ballot = ADD1(Ballot, T_U64, INST(condition));
    store(ADD1(ReadFirstLane, T_U32, INST(t)), T_U32);
    store(add(DXIL_IR_OP_LaneId, T_U32, 0), T_U32);
    store(ADD1(InverseBallot, T_U1, INST(ballot)), T_U1);
    store(ADD1(BitCount64, T_U32, INST(ballot)), T_U32);
    store(ADD1(BallotFindLsb, T_U32, INST(ballot)), T_U32);
    store(ADD1(GroupAny, T_U1, INST(condition)), T_U1);
    store(ADD3(WriteLane, T_U32, INST(t), U32(1000), U32(2)), T_U32);
    end();
}

static void check_lanes(void) {
    unsigned t;
    unsigned i;
    for (t = 0; t < THREADS; t++) {
        uint32_t count = 0;
        uint32_t least = 0xffffffffu;
        for (i = 0; i < THREADS; i++) {
            if (RESULT(i, 0) == RESULT(t, 0) && (i * 5 & 12) == 4) {
                count++;
                least = RESULT(i, 1) < least ? RESULT(i, 1) : least;
            }
        }
        check(RESULT(t, 2) == ((t * 5 & 12) == 4 ? 1u : 0u), "this lane's bit of a ballot", t);
        check(RESULT(t, 3) == count, "the lanes counted", t);
        check(RESULT(t, 4) == least, "the first of the lanes", t);
        check(RESULT(t, 5) == (count ? 1u : 0u), "any lane at all", t);
        check(RESULT(t, 6) == (RESULT(t, 1) == 2 ? 1000 : t), "one lane's value written", t);
    }
}

/* Arithmetic on doubles is only translated: what a device gives is the console's to say */
static void build_doubles(void) {
    uint32_t x, y;
    begin(0);
    x = ADD1(PackDouble2x32, DXIL_IR_TYPE_F64,
             INST(ADD2(CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, INST(thread_index),
                       U32(0x40080000u))));
    y = ADD3(FPFma64, DXIL_IR_TYPE_F64, INST(x), INST(x), INST(x));
    y = ADD1(FPRecip64, DXIL_IR_TYPE_F64, INST(ADD1(FPAbs64, DXIL_IR_TYPE_F64, INST(y))));
    y = ADD2(FPMax64, DXIL_IR_TYPE_F64, INST(y),
             INST(ADD1(FPSaturate64, DXIL_IR_TYPE_F64, INST(x))));
    y = ADD3(FPClamp64, DXIL_IR_TYPE_F64, INST(y), INST(x), INST(x));
    store(ADD1(FPIsNan64, T_U1, INST(y)), T_U1);
    store(ADD1(FPIsInf64, T_U1, INST(y)), T_U1);
    x = ADD1(UnpackDouble2x32, DXIL_IR_TYPE_U32X2, INST(y));
    store(ADD2(CompositeExtractU32x2, T_U32, INST(x), U32(0)), T_U32);
    store(ADD2(CompositeExtractU32x2, T_U32, INST(x), U32(1)), T_U32);
    end();
}

static void check_doubles(void) {
    unsigned t;
    for (t = 0; t < THREADS; t++) {
        check(RESULT(t, 0) == 0 && RESULT(t, 1) == 0 && RESULT(t, 2) == t &&
                  RESULT(t, 3) == 0x40080000u,
              "a double's two words", t);
    }
}

typedef struct test_program {
    const char* name;
    void (*build)(void);
    void (*look)(void);
} test_program_t;

static const test_program_t programs[] = {
    {"operations_cs.dxil", build_operations, check_operations},
    {"shared_cs.dxil", build_shared, check_shared},
    {"ballot_cs.dxil", build_lanes, check_lanes},
    {"doubles_cs.dxil", build_doubles, check_doubles}};

/* With a folder: the containers are written there, for the validator, and nothing is run */
int main(int argc, char** argv) {
    char why[128];
    unsigned i;
    make_inputs();
    if (argc > 1) {
        for (i = 0; i < 4; i++) {
            static dxil_emit_result_t emitted;
            unsigned char* container = NULL;
            programs[i].build();
            translate(programs[i].name, argv[1], &container, &emitted);
            free(container);
        }
        if (failures == 0) {
            printf("dxil_compute_test: ok, translated\n");
        }
        return failures != 0;
    }
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("dxil_compute_test: skipped, %s\n", why);
        return 0;
    }
    for (i = 0; i < 4; i++) {
        if ((i == 2 && !device.caps.wave_ops) || (i == 3 && !device.caps.doubles)) {
            printf("dxil_compute_test: this device has nothing for %s\n", programs[i].name);
            continue;
        }
        programs[i].build();
        if (run(programs[i].name)) {
            programs[i].look();
        }
    }
    d3d12_device_destroy(&device);
    if (failures) {
        printf("dxil_compute_test: %d wrong\n", failures);
        return 1;
    }
    printf("dxil_compute_test: ok\n");
    return 0;
}
