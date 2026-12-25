#!/bin/sh
# SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Writes src/shader_recompiler/backend/dxil/dxil_ir_opcodes.h to standard output: the IR's
# opcodes (src/shader_recompiler/ir/opcodes.inc) as one list a C89 file can take, each with its
# result type, in the list's order, which is the order of their numbers. The header is kept in
# the tree; the test suite runs this and fails if the two differ. Run from the tree's top:
#
#   sh tools/gen_dxil_ir_opcodes.sh > src/shader_recompiler/backend/dxil/dxil_ir_opcodes.h
set -e
cat <<'HEAD'
/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The IR's opcodes for C: made from src/shader_recompiler/ir/opcodes.inc by
 * tools/gen_dxil_ir_opcodes.sh, not written by hand. X(name, result type), in the order of
 * their numbers; and after it the same list with each opcode's operands. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_IR_OPCODES_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_IR_OPCODES_H

/* clang-format off */
#define DXIL_IR_OPCODES(X) \
HEAD
sed -n 's/^OPCODE(\([A-Za-z0-9_]*\), *\([A-Za-z0-9_]*\),.*/    X(\1, \2) \\/p' \
    src/shader_recompiler/ir/opcodes.inc
cat <<'MIDDLE'
    /* the end of the list */

/* What each takes: X(name, how many operands, their six types, Void past the last) */
#define DXIL_IR_OPCODE_OPERANDS(X) \
MIDDLE
awk -F'[(),]' '/^OPCODE\(/ {
    name = $2; gsub(/ /, "", name)
    n = 0
    for (i = 4; i <= NF; i++) { g = $i; gsub(/ /, "", g); if (g != "" && g != "Void") t[n++] = g }
    line = "    X(" name ", " n
    for (i = 0; i < 6; i++) line = line ", " (i < n ? t[i] : "Void")
    print line ") \\"
}' src/shader_recompiler/ir/opcodes.inc
cat <<'TAIL'
    /* the end of the list */
/* clang-format on */

enum dxil_ir_opcode {
#define DXIL_IR_OPCODE_NUMBER(name, type) DXIL_IR_OP_##name,
    DXIL_IR_OPCODES(DXIL_IR_OPCODE_NUMBER)
#undef DXIL_IR_OPCODE_NUMBER
    DXIL_IR_OP_COUNT
};

#endif
TAIL
