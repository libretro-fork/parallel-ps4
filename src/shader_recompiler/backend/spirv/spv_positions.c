/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <spirv/unified1/spirv.h>

#include "shader_recompiler/backend/spirv/spv_positions.h"

#define PLACE_BYTES 16u /* four floats */

static uint32_t positions_int(spv_module_t* m, uint32_t bits) {
    uint32_t w[2];
    w[0] = bits;
    w[1] = 0;
    return spv_module_decl(m, SpvOpTypeInt, 0, w, 2);
}

static uint32_t positions_float4(spv_module_t* m) {
    uint32_t w[2];
    w[0] = 32;
    w[0] = spv_module_decl(m, SpvOpTypeFloat, 0, w, 1);
    w[1] = 4;
    return spv_module_decl(m, SpvOpTypeVector, 0, w, 2);
}

static uint32_t positions_pointer(spv_module_t* m, uint32_t storage, uint32_t type) {
    uint32_t w[2];
    w[0] = storage;
    w[1] = type;
    return spv_module_decl(m, SpvOpTypePointer, 0, w, 2);
}

static uint32_t positions_u32(spv_module_t* m, uint32_t value) {
    return spv_module_decl(m, SpvOpConstant, positions_int(m, 32), &value, 1);
}

static uint32_t positions_op(spv_module_t* m, uint32_t op, uint32_t type, uint32_t a, uint32_t b) {
    uint32_t w[2];
    w[0] = a;
    w[1] = b;
    return spv_module_result(m, op, type, w, 2);
}

static uint32_t positions_member(spv_module_t* m, uint32_t block, uint32_t member, uint32_t type) {
    const uint32_t pointer = positions_pointer(m, SpvStorageClassPushConstant, type);
    const uint32_t at = positions_op(m, SpvOpAccessChain, pointer, block, positions_u32(m, member));
    return spv_module_result(m, SpvOpLoad, type, &at, 1);
}

void spv_positions_enable(spv_module_t* m) {
    spv_module_capability(m, SpvCapabilityInt64);
    spv_module_capability(m, SpvCapabilityPhysicalStorageBufferAddresses);
    spv_module_extension(m, "SPV_KHR_physical_storage_buffer");
}

void spv_positions_push_types(spv_module_t* m, uint32_t types[SPV_POSITIONS_PUSH_MEMBERS]) {
    const uint32_t u32 = positions_int(m, 32);
    types[0] = positions_int(m, 64);
    types[1] = u32;
    types[2] = u32;
    types[3] = u32;
    types[4] = u32;
}

uint32_t spv_positions_place(spv_module_t* m, uint32_t run, uint32_t vertex, uint32_t instance,
                             uint32_t count, uint32_t* inside) {
    const uint32_t u32 = positions_int(m, 32);
    const uint32_t u64 = positions_int(m, 64);
    const uint32_t boolean = spv_module_decl(m, SpvOpTypeBool, 0, NULL, 0);
    const uint32_t pointer =
        positions_pointer(m, SpvStorageClassPhysicalStorageBuffer, positions_float4(m));
    const uint32_t within = positions_op(m, SpvOpULessThan, boolean, vertex, count);
    uint32_t place, wide, shift[2], pick[3];
    /* instance * count + vertex + 1, or the spare one */
    place = positions_op(m, SpvOpIMul, u32, instance, count);
    place = positions_op(m, SpvOpIAdd, u32, place, vertex);
    place = positions_op(m, SpvOpIAdd, u32, place, positions_u32(m, 1));
    pick[0] = within;
    pick[1] = place;
    pick[2] = positions_u32(m, 0);
    place = spv_module_result(m, SpvOpSelect, u32, pick, 3);
    wide = spv_module_result(m, SpvOpUConvert, u64, &place, 1);
    shift[0] = PLACE_BYTES;
    shift[1] = 0;
    wide = positions_op(m, SpvOpIMul, u64, wide, spv_module_decl(m, SpvOpConstant, u64, shift, 2));
    wide = positions_op(m, SpvOpIAdd, u64, run, wide);
    if (inside) {
        *inside = within;
    }
    return spv_module_result(m, SpvOpConvertUToPtr, pointer, &wide, 1);
}

void spv_positions_store(spv_module_t* m, uint32_t block, uint32_t member, uint32_t vertex_index,
                         uint32_t instance_index, uint32_t position) {
    const uint32_t u32 = positions_int(m, 32);
    const uint32_t run = positions_member(m, block, member, positions_int(m, 64));
    const uint32_t base_vertex = positions_member(m, block, member + 1, u32);
    const uint32_t base_instance = positions_member(m, block, member + 2, u32);
    const uint32_t count = positions_member(m, block, member + 3, u32);
    uint32_t vertex, instance, words[4];
    vertex = spv_module_result(m, SpvOpLoad, u32, &vertex_index, 1);
    instance = spv_module_result(m, SpvOpLoad, u32, &instance_index, 1);
    vertex = positions_op(m, SpvOpISub, u32, vertex, base_vertex);
    instance = positions_op(m, SpvOpISub, u32, instance, base_instance);
    words[0] = spv_positions_place(m, run, vertex, instance, count, NULL);
    words[1] = spv_module_result(m, SpvOpLoad, positions_float4(m), &position, 1);
    words[2] = SpvMemoryAccessAlignedMask;
    words[3] = PLACE_BYTES;
    spv_module_op(m, SPV_SEC_CODE, SpvOpStore, words, 4);
}
