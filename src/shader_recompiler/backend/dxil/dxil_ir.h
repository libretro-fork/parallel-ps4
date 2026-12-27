/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A shader's IR laid flat for C: the program the recompiler has made (gcn_program_t, after its
 * passes), as arrays a C89 backend walks without knowing the C++ it came from. The recompiler
 * fills one in a single pass over the program; nothing here owns memory.
 *
 * Numbers are the IR's own: an opcode is DXIL_IR_OP_* (dxil_ir_opcodes.h, made from the IR's
 * list), a type is IR_VALUE_*'s bits, a syntax node's kind is ir_block.h's, an
 * attribute is IR_ATTRIBUTE_* (passes/stages.h). */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_IR_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_IR_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "shader_recompiler/backend/dxil/dxil_container.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/backend/dxil/dxil_parts.h"

RETRO_BEGIN_DECLS

/* A value's type: IR_VALUE_* */
#define DXIL_IR_TYPE_VOID 0u
#define DXIL_IR_TYPE_OPAQUE (1u << 0) /* an instruction's result */
#define DXIL_IR_TYPE_SCALAR_REG (1u << 1) /* a register of the console's, by its number */
#define DXIL_IR_TYPE_ATTRIBUTE (1u << 4)
#define DXIL_IR_TYPE_PATCH (1u << 5) /* one of a patch's numbers (DXIL_IR_PATCH_*) */
#define DXIL_IR_TYPE_U1 (1u << 6)
#define DXIL_IR_TYPE_U8 (1u << 7)
#define DXIL_IR_TYPE_U16 (1u << 8)
#define DXIL_IR_TYPE_U32 (1u << 9)
#define DXIL_IR_TYPE_U64 (1u << 10)
#define DXIL_IR_TYPE_F16 (1u << 11)
#define DXIL_IR_TYPE_F32 (1u << 12)
#define DXIL_IR_TYPE_F64 (1u << 13)
#define DXIL_IR_TYPE_U32X2 (1u << 14)
#define DXIL_IR_TYPE_U32X3 (1u << 15)
#define DXIL_IR_TYPE_U32X4 (1u << 16)
#define DXIL_IR_TYPE_F16X2 (1u << 17)
#define DXIL_IR_TYPE_F16X3 (1u << 18)
#define DXIL_IR_TYPE_F16X4 (1u << 19)
#define DXIL_IR_TYPE_F32X2 (1u << 20)
#define DXIL_IR_TYPE_F32X3 (1u << 21)
#define DXIL_IR_TYPE_F32X4 (1u << 22)
#define DXIL_IR_TYPE_F64X2 (1u << 23)
#define DXIL_IR_TYPE_F64X3 (1u << 24)
#define DXIL_IR_TYPE_F64X4 (1u << 25)

/* IR_ATTRIBUTE_*, the ones named here */
#define DXIL_IR_ATTRIBUTE_RENDER_TARGET0 0u /* to 7 */
#define DXIL_IR_ATTRIBUTE_DEPTH 8u
#define DXIL_IR_ATTRIBUTE_NULL 9u /* an output that is none */
#define DXIL_IR_ATTRIBUTE_POSITION0 12u
#define DXIL_IR_ATTRIBUTE_PARAM0 32u /* to 63 */
#define DXIL_IR_ATTRIBUTE_CLIP_DISTANCE 64u /* eight numbers, and of the next */
#define DXIL_IR_ATTRIBUTE_CULL_DISTANCE 65u
#define DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX 66u
#define DXIL_IR_ATTRIBUTE_VIEWPORT_INDEX 67u
#define DXIL_IR_ATTRIBUTE_PRIMITIVE_ID 69u
#define DXIL_IR_ATTRIBUTE_POINT_SIZE 93u
#define DXIL_IR_ATTRIBUTE_VERTEX_ID 68u
#define DXIL_IR_ATTRIBUTE_INSTANCE_ID 70u
#define DXIL_IR_ATTRIBUTE_IS_FRONT_FACE 71u
#define DXIL_IR_ATTRIBUTE_GLOBAL_INVOCATION_ID 73u /* a compute shader's four */
#define DXIL_IR_ATTRIBUTE_WORKGROUP_ID 74u
#define DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_ID 76u
#define DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX 77u
#define DXIL_IR_ATTRIBUTE_FRAG_COORD 78u
#define DXIL_IR_ATTRIBUTE_SAMPLE_INDEX 72u
#define DXIL_IR_ATTRIBUTE_WORKGROUP_INDEX 75u
#define DXIL_IR_ATTRIBUTE_BARY_COORD_PULL_MODEL 85u
#define DXIL_IR_ATTRIBUTE_INVOCATION_ID 86u
#define DXIL_IR_ATTRIBUTE_PATCH_VERTICES 87u
#define DXIL_IR_ATTRIBUTE_TESS_POINT_U 88u /* and V */
#define DXIL_IR_ATTRIBUTE_PACKED_HULL_INVOCATION 90u
#define DXIL_IR_ATTRIBUTE_OFF_CHIP_BASE 91u /* and the factors' */
#define DXIL_IR_ATTRIBUTE_STENCIL_REFERENCE 94u
#define DXIL_IR_ATTRIBUTE_SAMPLE_MASK 95u
#define DXIL_IR_ATTRIBUTE_IS_HELPER 100u
#define DXIL_IR_ATTRIBUTE_PACKED_ANCILLARY 96u
#define DXIL_IR_ATTRIBUTE_SUBGROUP_LT_MASK 97u
#define DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP 79u /* then its centroid and sample forms */
#define DXIL_IR_ATTRIBUTE_BARY_COORD_SMOOTH 82u   /* and the same three */

/* A patch's numbers: how much its four edges are divided, its inside both ways, and those the
 * hull shader hands the domain shader for the whole patch */
#define DXIL_IR_PATCH_LEVEL_INSIDE 4u
#define DXIL_IR_PATCH_COMPONENT_0 6u

/* An operand: an instruction's result (type OPAQUE, @payload the instruction's place in the
 * program's instructions), or a value of its own (@payload its bits: a float's as it is
 * stored, an attribute's number). In a phi, where a value comes from is given as a value too:
 * type VOID, @payload the block. */
typedef struct dxil_ir_value {
    uint32_t type;
    uint32_t reserved;
    uint64_t payload;
} dxil_ir_value_t;

typedef struct dxil_ir_inst {
    uint16_t opcode;    /* enum dxil_ir_opcode */
    uint16_t arg_count; /* a phi's: a block and a value for each way in */
    uint32_t type;      /* what it gives, with a phi's worked out from what goes in */
    uint32_t first_arg; /* its operands' place in the program's operands */
    uint32_t flags;     /* the instruction's flags word, as the IR has it */
} dxil_ir_inst_t;

typedef struct dxil_ir_block {
    uint32_t first_inst;
    uint32_t inst_count;
} dxil_ir_block_t;

/* A syntax node's kind */
enum dxil_ir_node_type {
    DXIL_IR_NODE_BLOCK = 0,
    DXIL_IR_NODE_IF = 1,
    DXIL_IR_NODE_END_IF = 2,
    DXIL_IR_NODE_LOOP = 3,
    DXIL_IR_NODE_REPEAT = 4,
    DXIL_IR_NODE_BREAK = 5,
    DXIL_IR_NODE_RETURN = 6,
    DXIL_IR_NODE_UNREACHABLE = 7
};

/* A node of the program's structure, in order. The blocks each kind names:
 *   BLOCK    @block: its instructions run here
 *   IF       @block the body, @merge where both ways meet again; @condition
 *   END_IF   @merge
 *   LOOP     @block the body, @other the block that continues, @merge the way out
 *   REPEAT   @block the loop's header, @merge the way out; @condition to go round again
 *   BREAK    @merge the way out, @other where to go on; @condition to leave */
typedef struct dxil_ir_node {
    uint32_t type; /* enum dxil_ir_node_type */
    uint32_t block;
    uint32_t merge;
    uint32_t other;
    dxil_ir_value_t condition;
} dxil_ir_node_t;

/* What the console's image was before it became the texture bound for it. The program's
 * coordinates are the console's, so the translator turns them into the bound texture's:
 *   FROM_1D        a 2D texture one texel high: (x) is (x, 0)
 *   FROM_1D_ARRAY  a 2D array one texel high: (x, layer) is (x, 0, layer)
 *   FROM_CUBE      a 2D array of the six faces: the console's cube arithmetic gives a
 *                  sample's place on a face from 1 to 2 and the face in the third number,
 *                  which become 0 to 1 and the layer; whole coordinates are as they are */
enum dxil_ir_image_lowered {
    DXIL_IR_IMAGE_AS_IT_IS = 0,
    DXIL_IR_IMAGE_FROM_1D = 1,
    DXIL_IR_IMAGE_FROM_1D_ARRAY = 2,
    DXIL_IR_IMAGE_FROM_CUBE = 3
};

/* An image the program names by its place here: what kind the texture bound for it is (enum
 * dxil_resource_kind's textures) and what its texels are read as (enum dxil_signature_type).
 * A sampling instruction's first operand is an image's place in its low 16 bits and a
 * sampler's above. */
typedef struct dxil_ir_image {
    uint8_t kind;
    uint8_t component;
    uint8_t written; /* the program writes it too */
    uint8_t lowered; /* enum dxil_ir_image_lowered */
} dxil_ir_image_t;

typedef struct dxil_ir_program {
    enum dxil_shader_kind stage;
    const dxil_ir_node_t* nodes;
    uint32_t node_count;
    const dxil_ir_block_t* blocks;
    uint32_t block_count;
    const dxil_ir_inst_t* insts;
    uint32_t inst_count;
    const dxil_ir_value_t* args;
    uint32_t arg_count;
    const dxil_ir_image_t* images;
    uint32_t image_count;
    /* A compute shader's: how many threads a group is, each way */
    uint32_t group_size[3];
    /* And the bytes of memory the group shares, 0 if none */
    uint32_t shared_memory_size;
    /* Which of the program's buffers holds the console's user data registers and the
     * constants read through them, a word each (the recompiler's flat buffer);
     * DXIL_IR_NO_BUFFER if it has none */
    uint32_t user_data_buffer;
    /* A geometry shader's: what it is given (enum dxil_ir_geometry_input), what it gives
     * (enum dxil_ir_geometry_output), the most vertices one run gives, and how many times
     * it is run for each primitive */
    uint32_t geometry_input;
    uint32_t geometry_output;
    uint32_t geometry_max_vertices;
    uint32_t geometry_instances;
    /* Direct3D wants what a stage reads written by the stage before it, where the console leaves
     * it to be anything: the parameters, a bit each, a geometry shader reads and that stage does
     * not write (they are 0), and those the pixel shader reads and it does not write itself
     * (which it gives as 0): a geometry shader's; a domain and a vertex shader have extra ones
     * too. A domain shader's absent fours of numbers for the whole patch. */
    uint32_t absent_parameters;
    uint32_t extra_parameters;
    uint32_t absent_patches;
    /* A hull shader's and a domain shader's, in DXIL's numbers: what is divided (enum
     * dxil_ir_tess_domain), and how (a hull shader's: enum dxil_ir_tess_partitioning), into
     * what (dxil_ir_tess_output); the points of a patch given, and given on; how many
     * parameters of each point there are of the two */
    uint32_t tess_domain;
    uint32_t tess_partitioning;
    uint32_t tess_output;
    uint32_t tess_points_in;
    uint32_t tess_points_out;
    uint32_t tess_parameters_in;
    uint32_t tess_parameters_out;
    /* The console runs the hull shader once for all its points (a point's own number is nought
     * to it but where its points are handed on) */
    uint32_t tess_one_thread;
    /* What is done to a vertex, domain or geometry shader's position before the rasterizer has it
     * (DXIL_IR_POSITION_*, in the order of their bits), and for DXIL_IR_POSITION_WINDOW the
     * buffer that holds four floats: x's scale and offset, then y's */
    uint32_t position_changes;
    uint32_t position_buffer;
    /* For DXIL_IR_POSITION_STORED, a vertex shader's: the number of two buffers of its own, one
     * read and one written. The first has two words, the lowest vertex number of the draw and how
     * many there are from it on. The second is the draw's run (spv_positions.h): four floats a
     * place, the first place spare, then one a vertex, instance after instance. */
    uint32_t position_run;
    /* The game's frame may be drawn smaller than it takes it to be, and the program counts in its
     * pixels (spirv_scale.h): the number of the buffer that says how much, plus one; 0: it is not.
     * Its words: the smaller images' size for the game's, one over that, and the game's pixels
     * for one of the target's, floats; one of nought; and the images that are smaller, a bit
     * each by their place. */
    uint32_t scale_buffer;
    /* What a pixel shader's targets hold, two bits each from the first on: 0 for floats,
     * otherwise DXIL_SIGNATURE_UINT32 or DXIL_SIGNATURE_SINT32. The program gives the bits of
     * whole numbers as floats. */
    uint32_t target_types;
    uint32_t pixel_ways; /* and DXIL_IR_PIXEL_* */
    /* How each of its parameters is interpolated: DXIL_INTERPOLATION_*, or
     * DXIL_IR_INPUT_PER_VERTEX; nought where nothing says it, which is linear, or per vertex in a
     * program that takes the weights */
    uint8_t input_ways[32];
    /* The parameter of the stage before that each of a pixel shader's parameters is, and one:
     * nought where it is the one of its own number */
    uint8_t input_parameters[32];
} dxil_ir_program_t;

/* It is not: the program reads it at the vertices */
#define DXIL_IR_INPUT_PER_VERTEX 8u

/* The depth and stencil tests are before a pixel shader, which does not run where they fail. Not
 * for one that writes what they test. */
#define DXIL_IR_PIXEL_TESTED_BEFORE 1u
/* The device takes no stencil value from a shader: what this one gives is left out */
#define DXIL_IR_PIXEL_NO_STENCIL 2u

/* The program's depths run from -w to w: made nought to w, which is all Direct3D has */
#define DXIL_IR_POSITION_DEPTH_FROM_MINUS_W 1u
/* Its x and y are not in clip space (clipping off): each times its scale, plus w times its
 * offset */
#define DXIL_IR_POSITION_WINDOW 2u
/* Its viewport has y running down, which Direct3D has no viewport for: y turned over */
#define DXIL_IR_POSITION_TURN_Y 4u
/* And then, as the rasterizer has it, it is stored for the motion vectors */
#define DXIL_IR_POSITION_STORED 8u

#define DXIL_IR_NO_BUFFER 0xffffffffu

enum dxil_ir_tess_domain {
    DXIL_IR_TESS_DOMAIN_ISOLINE = 1,
    DXIL_IR_TESS_DOMAIN_TRIANGLE = 2,
    DXIL_IR_TESS_DOMAIN_QUAD = 3
};

enum dxil_ir_tess_partitioning {
    DXIL_IR_TESS_PARTITIONING_INTEGER = 1,
    DXIL_IR_TESS_PARTITIONING_POW2 = 2,
    DXIL_IR_TESS_PARTITIONING_ODD = 3,
    DXIL_IR_TESS_PARTITIONING_EVEN = 4
};

enum dxil_ir_tess_output {
    DXIL_IR_TESS_OUTPUT_POINT = 1,
    DXIL_IR_TESS_OUTPUT_LINE = 2,
    DXIL_IR_TESS_OUTPUT_TRIANGLE_CW = 3,
    DXIL_IR_TESS_OUTPUT_TRIANGLE_CCW = 4
};

/* DXIL's numbers for a geometry shader's primitives */
enum dxil_ir_geometry_input {
    DXIL_IR_GEOMETRY_INPUT_POINT = 1,
    DXIL_IR_GEOMETRY_INPUT_LINE = 2,
    DXIL_IR_GEOMETRY_INPUT_TRIANGLE = 3,
    DXIL_IR_GEOMETRY_INPUT_LINE_ADJACENCY = 6,
    DXIL_IR_GEOMETRY_INPUT_TRIANGLE_ADJACENCY = 7
};

enum dxil_ir_geometry_output {
    DXIL_IR_GEOMETRY_OUTPUT_POINT_LIST = 1,
    DXIL_IR_GEOMETRY_OUTPUT_LINE_STRIP = 3,
    DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP = 5
};

RETRO_END_DECLS

#endif
