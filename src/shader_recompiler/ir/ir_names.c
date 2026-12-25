/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/ir_names.h"

#include <stdio.h>
#include <string.h>

#include <compat/strl.h>

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"

const char* ir_op_name(uint32_t op) {
#define IR_OP_NAME(name, type) #name,
    static const char* const names[] = {DXIL_IR_OPCODES(IR_OP_NAME) "?"};
#undef IR_OP_NAME

    return names[op < DXIL_IR_OP_COUNT ? op : DXIL_IR_OP_COUNT];
}

const char* ir_type_name(uint32_t type, char* name, size_t room) {
    /* By their bits */
    static const char* const names[] = {
        "Opaque", "ScalarReg", "VectorReg", "VirtualReg", "Attribute", "Patch",        "U1",
        "U8",     "U16",       "U32",       "U64",        "F16",       "F32",          "F64",
        "U32x2",  "U32x3",     "U32x4",     "F16x2",      "F16x3",     "F16x4",        "F32x2",
        "F32x3",  "F32x4",     "F64x2",     "F64x3",      "F64x4",     "StringLiteral"};
    uint32_t i;

    if (type == 0) {
        return "Void";
    }
    name[0] = 0;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (type >> i & 1u) {
            if (type >> i == 1u && !name[0]) {
                return names[i];
            }
            if (name[0]) {
                strlcat(name, "|", room);
            }
            strlcat(name, names[i], room);
        }
    }
    return name;
}

static const char* numbered(const char* what, uint32_t number, char* name, size_t room) {
    char digits[16];

    sprintf(digits, "%u", (unsigned)number);
    strlcpy(name, what, room);
    strlcat(name, digits, room);
    return name;
}

typedef struct attribute_name {
    uint32_t attribute;
    const char* name;
} attribute_name_t;

static const attribute_name_t attribute_names[] = {{8, "Depth"},
                                                   {9, "Null"},
                                                   {64, "ClipDistance"},
                                                   {65, "CullDistance"},
                                                   {66, "RenderTargetIndex"},
                                                   {67, "ViewportIndex"},
                                                   {68, "VertexId"},
                                                   {69, "PrimitiveId"},
                                                   {70, "InstanceId"},
                                                   {71, "IsFrontFace"},
                                                   {72, "SampleIndex"},
                                                   {73, "GlobalInvocationId"},
                                                   {74, "WorkgroupId"},
                                                   {75, "WorkgroupIndex"},
                                                   {76, "LocalInvocationId"},
                                                   {77, "LocalInvocationIndex"},
                                                   {78, "FragCoord"},
                                                   {79, "BaryCoordNoPersp"},
                                                   {80, "BaryCoordNoPerspCentroid"},
                                                   {81, "BaryCoordNoPerspSample"},
                                                   {82, "BaryCoordSmooth"},
                                                   {83, "BaryCoordSmoothCentroid"},
                                                   {84, "BaryCoordSmoothSample"},
                                                   {85, "BaryCoordPullModel"},
                                                   {86, "InvocationId"},
                                                   {87, "PatchVertices"},
                                                   {88, "TessellationEvaluationPointU"},
                                                   {89, "TessellationEvaluationPointV"},
                                                   {90, "PackedHullInvocationInfo"},
                                                   {91, "OffChipLdsBase"},
                                                   {92, "TessFactorsBufferBase"},
                                                   {93, "PointSize"},
                                                   {94, "StencilRef"},
                                                   {95, "SampleMask"},
                                                   {96, "PackedAncillary"},
                                                   {97, "SubgroupLtMask"},
                                                   {98, "BaseVertex"},
                                                   {99, "BaseInstance"},
                                                   {100, "IsHelperInvocation"}};

const char* ir_attribute_name(uint32_t attribute, char* name, size_t room) {
    size_t i;

    if (attribute < 8) {
        return numbered("RenderTarget", attribute, name, room);
    }
    if (attribute >= 12 && attribute < 16) {
        return numbered("Position", attribute - 12, name, room);
    }
    if (attribute >= 32 && attribute < 64) {
        return numbered("Param", attribute - 32, name, room);
    }
    for (i = 0; i < sizeof(attribute_names) / sizeof(attribute_names[0]); i++) {
        if (attribute_names[i].attribute == attribute) {
            return attribute_names[i].name;
        }
    }
    numbered("<reserved attribute ", attribute, name, room);
    strlcat(name, ">", room);
    return name;
}

const char* ir_patch_name(uint32_t patch, char* name, size_t room) {
    static const char* const names[] = {"TessellationLodLeft",      "TessellationLodTop",
                                        "TessellationLodRight",     "TessellationLodBottom",
                                        "TessellationLodInteriorU", "TessellationLodInteriorV"};

    return patch < 6 ? names[patch] : numbered("Component", patch - 6, name, room);
}
