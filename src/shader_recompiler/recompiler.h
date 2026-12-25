/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_RECOMPILER_H
#define SHADPS4_SHADER_RECOMPILER_RECOMPILER_H

/* A shader of the console's as the recompiler's program, which the back ends make the host's
 * code of. */

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/spirv/spv_module.h"
#include "shader_recompiler/frontend/gcn_syntax.h"
#include "shader_recompiler/gcn_info.h"
#include "shader_recompiler/profile.h"

RETRO_BEGIN_DECLS

/* What translations are made in: kept from one to the next with its storage, so that a shader
 * like those before it takes nothing from the heap. One thread's at a time. */
typedef struct gcn_pools {
    ir_inst_pool_t inst_pool; /* the program: its instructions, blocks and lists */
    gcn_inst_list_t gcn_insts;
    gcn_cfg_t gcn_cfg;
    gcn_structure_t gcn_structure;
    srt_program_t srt; /* what the shader reads through its user data, for the walker */
    spv_module_t spv;  /* what the SPIR-V back end writes into, which resets it */
    /* Copies @size bytes at a game's address by the memory behind it. What is not there reads as
     * zeros: a translation is on the compiler thread, which must not wait for a page the GPU has
     * written (common/backing_lend.h). */
    void (*read_game)(uint64_t address, void* out, size_t size);
} gcn_pools_t;

void gcn_pools_init(gcn_pools_t* pools,
                    void (*read_game)(uint64_t address, void* out, size_t size));
void gcn_pools_free(gcn_pools_t* pools);

/* All of it is in the pools' memory, until their next translation */
typedef struct gcn_program {
    const gcn_info_t* info;
    const ir_syntax_node_t* syntax_nodes; /* none until its ifs and loops are found */
    ir_block_t* const* blocks;
    ir_block_t* const* post_order; /* each block after those it leads to */
    uint32_t node_count;
    uint32_t block_count;
    uint32_t post_order_count;
    uint32_t next_register; /* of those that take the place of phis */
} gcn_program_t;

/* Fills in @program and @info for the @word_count words of @code. Of @runtime only what the
 * tessellation's constants say is added to. A discovery (gcn_snapshot_t) may stop before the end:
 * then the program is not to be used. Code that is no shader stops the emulator. */
void gcn_translate_program(gcn_program_t* program, gcn_pools_t* pools, const uint32_t* code,
                           size_t word_count, gcn_info_t* info, gcn_runtime_info_t* runtime,
                           const shader_profile_t* host);

/* --- program_dump.c --- */

/* Fills in @flat (dxil_ir.h) from a program translated to the end, with what the stage's
 * description says of its images. What it points at is in the scratch memory of the program's
 * pool. */
void gcn_flatten_program(dxil_ir_program_t* flat, const gcn_program_t* program,
                         const gcn_runtime_info_t* runtime);

/* With the option to dump shaders on: the program as text, in files named after its shader with
 * @kind behind. With @runtime it is a finished one, which is kept as gcn_flatten_program has it
 * too (tools/dxil_ir_text.c puts that through a back end without the game), and with what the
 * DXIL translator makes of it: a container, or a line on what stopped it. */
void gcn_dump_program(const gcn_program_t* program, const char* kind,
                      const gcn_runtime_info_t* runtime);

/* Puts such a file's path into the GCN_DUMP_PATH_ROOM bytes at @path, <stage>_0x<hash>.<kind>, and
 * makes its folder. 0 if there is no room for it. And writes @size bytes to it. */
#define GCN_DUMP_PATH_ROOM 2048u
int gcn_dump_path(char* path, const gcn_info_t* info, const char* kind, const char* suffix);
void gcn_dump_file(const gcn_info_t* info, const char* kind, const char* suffix, const void* bytes,
                   size_t size);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_RECOMPILER_H */
