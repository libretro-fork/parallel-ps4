/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_patch_*: the operands of an instruction, for what its descriptor turned out to be */

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/resources.h"

#define NO_VALUE ir_value(IR_VALUE_NONE, 0)

static ir_value_t zero_f32(void) {
    return ir_value(IR_VALUE_F32, 0);
}

static ir_value_t with_flags(ir_value_t made, uint64_t flags) {
    ir_value_inst(made)->flags = flags;
    return made;
}

static void set_arg(ir_inst_t* inst, uint32_t index, ir_value_t value) {
    ir_inst_set_arg(inst, index, value.value_type, value.value_bits);
}

/* --- Buffers --- */

static int is_number(ir_value_t value, uint32_t number) {
    return value.value_type == IR_VALUE_U32 && value.value_bits == number;
}

static ir_value_t add(ir_place_t place, ir_value_t a, ir_value_t b) {
    return is_number(a, 0) ? b : is_number(b, 0) ? a : ir_make_2(place, DXIL_IR_OP_IAdd32, a, b);
}

static ir_value_t multiply(ir_place_t place, ir_value_t a, uint32_t factor) {
    if (factor == 0 || is_number(a, 0)) {
        return ir_value_u32(0);
    }
    return factor == 1 ? a : ir_make_2(place, DXIL_IR_OP_IMul32, a, ir_value_u32(factor));
}

/* How far a byte address is shifted for the unit an instruction counts its buffer in */
static uint32_t address_shift(const ir_inst_t* inst, uint32_t data_format) {
    switch (inst->op) {
    case DXIL_IR_OP_LoadBufferU8:
    case DXIL_IR_OP_StoreBufferU8:
        return 0;
    case DXIL_IR_OP_LoadBufferU16:
    case DXIL_IR_OP_StoreBufferU16:
        return 1;
    case DXIL_IR_OP_LoadBufferU64:
    case DXIL_IR_OP_StoreBufferU64:
    case DXIL_IR_OP_BufferAtomicIAdd64:
    case DXIL_IR_OP_BufferAtomicSMax64:
    case DXIL_IR_OP_BufferAtomicSMin64:
    case DXIL_IR_OP_BufferAtomicUMax64:
    case DXIL_IR_OP_BufferAtomicUMin64:
        return 3;
    case DXIL_IR_OP_LoadBufferFormatF32:
    case DXIL_IR_OP_StoreBufferFormatF32:
        return data_format == IR_FORMAT_8                                    ? 0
               : data_format == IR_FORMAT_8_8 || data_format == IR_FORMAT_16 ? 1
                                                                             : 2;
    default:
        return 2;
    }
}

/* Where in the buffer an instruction reads or writes, in the unit it counts in. Its operand is
 * the index, the offset and the offset of a scalar register. */
static ir_value_t buffer_address(ir_inst_t* inst, const ir_buffer_view_t* view) {
    const ir_place_t place = ir_place_before(inst);
    const ir_inst_t* const operands = ir_arg_inst(&inst->args[1]);
    const uint32_t inst_offset = IR_BUFFER_INST_OFFSET(inst->flags);
    const uint32_t shift = address_shift(inst, view->format.data_format);
    const uint32_t mask = ((uint32_t)1 << shift) - 1;
    const int has_index = (inst->flags & IR_BUFFER_INDEX) != 0;
    const ir_value_t scalar_offset = ir_arg_value(operands, 2);
    ir_value_t index = has_index ? ir_arg_value(operands, 0) : ir_value_u32(0);
    ir_value_t offset = ir_value_u32(inst_offset);
    ir_value_t address;

    if (scalar_offset.value_type == IR_VALUE_U32) {
        offset = ir_value_u32(inst_offset + (uint32_t)scalar_offset.value_bits);
    } else {
        offset = add(place, offset, scalar_offset);
    }
    if (inst->flags & IR_BUFFER_OFFSET) {
        offset = add(place, offset, ir_arg_value(operands, 1));
    }
    /* What is a whole number of units each way needs no shift */
    if (has_index && offset.value_type == IR_VALUE_U32 && !view->is_swizzled &&
        !view->adds_thread_id && ((view->stride | (uint32_t)offset.value_bits) & mask) == 0) {
        return add(place, multiply(place, index, view->stride >> shift),
                   ir_value_u32((uint32_t)offset.value_bits >> shift));
    }
    if (view->adds_thread_id) {
        index = add(place, index, ir_make_0(place, DXIL_IR_OP_LaneId));
    }
    if (view->is_swizzled) {
        /* The buffer is in blocks of index_stride records, whose elements lie together */
        const ir_value_t index_stride = ir_value_u32(view->index_stride);
        const ir_value_t element_size = ir_value_u32(view->element_size);
        const ir_value_t block = ir_make_2(place, DXIL_IR_OP_UDiv32, index, index_stride);
        const ir_value_t record = ir_make_2(place, DXIL_IR_OP_UMod32, index, index_stride);
        const ir_value_t element = ir_make_2(place, DXIL_IR_OP_UDiv32, offset, element_size);
        const ir_value_t byte = ir_make_2(place, DXIL_IR_OP_UMod32, offset, element_size);
        const ir_value_t blocks = add(place, multiply(place, block, view->stride),
                                      multiply(place, element, view->element_size));

        address = add(place, multiply(place, blocks, view->index_stride),
                      add(place, multiply(place, record, view->element_size), byte));
    } else {
        address = add(place, multiply(place, index, view->stride), offset);
    }
    if (shift == 0) {
        return address;
    }
    return ir_make_2(place, DXIL_IR_OP_ShiftRightLogical32, address, ir_value_u32(shift));
}

int ir_patch_buffer(ir_inst_t* inst, uint32_t binding, const ir_buffer_view_t* view) {
    const int is_formatted =
        inst->op == DXIL_IR_OP_LoadBufferFormatF32 || inst->op == DXIL_IR_OP_StoreBufferFormatF32;

    ir_inst_set_arg(inst, 0, IR_VALUE_U32, binding);
    /* A constant buffer's address is in words already */
    if (inst->op != DXIL_IR_OP_ReadConstBuffer &&
        !(is_formatted && view->format.data_format == IR_FORMAT_INVALID)) {
        set_arg(inst, 1, buffer_address(inst, view));
    }
    return !is_formatted || ir_lower_buffer_format(inst, &view->format);
}

/* --- Images --- */

/* The coordinates of a kind of image: how many, how many of them a texture's size divides (not
 * an array's layer), and how many offsets and derivatives each way go with them */
typedef struct image_shape {
    uint8_t coord_count;
    uint8_t axis_count;
    uint8_t offset_count;
    uint8_t gradient_count;
} image_shape_t;

static const image_shape_t* image_shape(uint32_t view_type) {
    static const image_shape_t shapes[8] = {
        {1, 1, 1, 1}, /* 1D */
        {2, 2, 2, 2}, /* 2D */
        {3, 3, 3, 3}, /* 3D */
        {3, 2, 2, 2}, /* cube: x, y, face */
        {2, 1, 1, 1}, /* 1D array */
        {3, 2, 2, 2}, /* 2D array */
        {2, 2, 2, 2}, /* 2D of several samples */
        {3, 2, 2, 2}  /* and an array of those */
    };

    return view_type >= IR_IMAGE_1D && view_type <= IR_IMAGE_2D_MSAA_ARRAY
               ? &shapes[view_type - IR_IMAGE_1D]
               : NULL;
}

static int has_samples(uint32_t view_type) {
    return view_type == IR_IMAGE_2D_MSAA || view_type == IR_IMAGE_2D_MSAA_ARRAY;
}

/* One to three numbers, as the vector of them where they are more than one */
static ir_value_t vector_of(ir_place_t place, const ir_value_t* numbers, uint32_t count,
                            int is_float) {
    if (count == 1) {
        return numbers[0];
    }
    if (count == 2) {
        return ir_make_2(place,
                         is_float ? DXIL_IR_OP_CompositeConstructF32x2
                                  : DXIL_IR_OP_CompositeConstructU32x2,
                         numbers[0], numbers[1]);
    }
    return ir_make_3(
        place, is_float ? DXIL_IR_OP_CompositeConstructF32x3 : DXIL_IR_OP_CompositeConstructU32x3,
        numbers[0], numbers[1], numbers[2]);
}

/* A sample's address registers, read one after another: three vectors of four, and one more */
typedef struct address_reader {
    ir_place_t place;
    const ir_inst_t* inst;
    uint32_t next;
} address_reader_t;

static ir_value_t next_address(address_reader_t* reader) {
    const uint32_t index = reader->next++;

    return index < 12 ? ir_vector_component(reader->place,
                                            ir_arg_value(reader->inst, 2 + index / 4), index % 4)
                      : ir_arg_value(reader->inst, 5);
}

/* The offsets are whole numbers of six bits with a sign, a byte each */
static ir_value_t sample_offset(address_reader_t* reader, uint32_t count) {
    ir_value_t packed = next_address(reader);
    ir_value_t offsets[3];
    const ir_inst_t* const inst = ir_value_inst(packed);
    uint32_t i;

    if (inst) {
        if (inst->op == DXIL_IR_OP_BitCastF32U32) {
            packed = ir_arg_value(inst, 0);
        } else if (ir_inst_result_type(inst) == IR_VALUE_F32) {
            packed = ir_make_1(reader->place, DXIL_IR_OP_BitCastU32F32, packed);
        }
    }
    for (i = 0; i < count; i++) {
        if (ir_value_inst(packed)) {
            offsets[i] = ir_make_3(reader->place, DXIL_IR_OP_BitFieldSExtract, packed,
                                   ir_value_u32(i * 8), ir_value_u32(6));
        } else {
            const uint32_t bits = (uint32_t)packed.value_bits >> (i * 8) & 0x3F;

            offsets[i] = ir_value_u32((bits ^ 0x20) - 0x20);
        }
    }
    return vector_of(reader->place, offsets, count, 0);
}

/* The coordinates as the host samples by: parts of the size, or texels of an image of several
 * samples */
static ir_value_t sample_coords(address_reader_t* reader, const ir_image_view_t* view,
                                const image_shape_t* shape) {
    const ir_place_t place = reader->place;
    const int is_msaa = has_samples(view->view_type);
    const int is_unnormalized =
        view->is_unnormalized || (reader->inst->flags & IR_TEXTURE_IS_UNNORMALIZED);
    ir_value_t size = NO_VALUE;
    ir_value_t coords[3];
    uint32_t i;

    if (is_msaa != is_unnormalized) {
        size = with_flags(ir_make_3(place, DXIL_IR_OP_ImageQueryDimensions,
                                    ir_arg_value(reader->inst, 0), ir_value_u32(0),
                                    ir_value(IR_VALUE_U1, 0)),
                          reader->inst->flags);
    }
    for (i = 0; i < shape->coord_count; i++) {
        coords[i] = next_address(reader);
    }
    for (i = 0; i < shape->coord_count; i++) {
        if (size.value_type != IR_VALUE_NONE && i < shape->axis_count) {
            const ir_value_t along = ir_make_1(
                place, DXIL_IR_OP_ConvertF32U32,
                ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x4, size, ir_value_u32(i)));

            coords[i] = ir_make_2(place, is_msaa ? DXIL_IR_OP_FPMul32 : DXIL_IR_OP_FPDiv32,
                                  coords[i], along);
        }
        if (is_msaa) {
            coords[i] = ir_make_1(place, DXIL_IR_OP_ConvertU32F32, coords[i]);
        }
    }
    return vector_of(place, coords, shape->coord_count, !is_msaa);
}

static ir_value_t make_6(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b, ir_value_t c,
                         ir_value_t d, ir_value_t e, ir_value_t f) {
    ir_inst_t* const inst = ir_block_insert(place.block, place.before, op, 6);

    ir_arg_init(&inst->args[0], a.value_type, a.value_bits);
    ir_arg_init(&inst->args[1], b.value_type, b.value_bits);
    ir_arg_init(&inst->args[2], c.value_type, c.value_bits);
    ir_arg_init(&inst->args[3], d.value_type, d.value_bits);
    ir_arg_init(&inst->args[4], e.value_type, e.value_bits);
    ir_arg_init(&inst->args[5], f.value_type, f.value_bits);
    return ir_value_of(inst);
}

static ir_value_t make_5(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b, ir_value_t c,
                         ir_value_t d, ir_value_t e) {
    ir_inst_t* const inst = ir_block_insert(place.block, place.before, op, 5);

    ir_arg_init(&inst->args[0], a.value_type, a.value_bits);
    ir_arg_init(&inst->args[1], b.value_type, b.value_bits);
    ir_arg_init(&inst->args[2], c.value_type, c.value_bits);
    ir_arg_init(&inst->args[3], d.value_type, d.value_bits);
    ir_arg_init(&inst->args[4], e.value_type, e.value_bits);
    return ir_value_of(inst);
}

static void replace_with_zeroes(ir_inst_t* inst) {
    ir_inst_replace_with_value(inst,
                               ir_make_4(ir_place_before(inst), DXIL_IR_OP_CompositeConstructF32x4,
                                         zero_f32(), zero_f32(), zero_f32(), zero_f32()));
}

/* The address registers come in this order: offset, bias, reference, derivatives, coordinates,
 * level, least level ("VGPR Usage" in the Sea Islands instruction set) */
static int patch_sample(ir_inst_t* inst, const ir_image_view_t* view) {
    const image_shape_t* const shape = image_shape(view->view_type);
    const uint32_t flags = (uint32_t)inst->flags;
    const ir_value_t handle = ir_arg_value(inst, 0);
    ir_value_t offset = NO_VALUE;
    ir_value_t bias = NO_VALUE;
    ir_value_t reference = NO_VALUE;
    ir_value_t level = NO_VALUE;
    ir_value_t level_clamp = NO_VALUE;
    ir_value_t gradients[2];
    ir_value_t coords;
    ir_value_t texel;
    address_reader_t reader;
    uint32_t i;

    if (!shape || ((flags & IR_TEXTURE_HAS_LOD) && (flags & IR_TEXTURE_HAS_LOD_CLAMP))) {
        return 0;
    }
    reader.place = ir_place_before(inst);
    reader.inst = inst;
    reader.next = 0;
    if (flags & IR_TEXTURE_IS_LEVEL_QUERY) {
        if (has_samples(view->view_type)) {
            replace_with_zeroes(inst); /* it has the one level */
            return 1;
        }
        coords = sample_coords(&reader, view, shape);
        texel = ir_make_2(reader.place, DXIL_IR_OP_ImageQueryLod, handle, coords);
        ir_inst_replace_with_value(inst, with_flags(texel, flags));
        return 1;
    }
    if (flags & IR_TEXTURE_HAS_OFFSET) {
        offset = sample_offset(&reader, shape->offset_count);
    }
    if (flags & IR_TEXTURE_HAS_BIAS) {
        bias = next_address(&reader);
    }
    if (flags & IR_TEXTURE_IS_DEPTH) {
        reference = next_address(&reader);
    }
    gradients[0] = gradients[1] = NO_VALUE;
    if (flags & IR_TEXTURE_HAS_DERIVATIVES) {
        ir_value_t numbers[2][3];

        for (i = 0; i < 2u * shape->gradient_count; i++) {
            numbers[i / shape->gradient_count][i % shape->gradient_count] = next_address(&reader);
        }
        for (i = 0; i < 2; i++) {
            gradients[i] = vector_of(reader.place, numbers[i], shape->gradient_count, 1);
        }
    }
    coords = sample_coords(&reader, view, shape);
    if (flags & IR_TEXTURE_HAS_LOD) {
        level = next_address(&reader);
    } else if (flags & IR_TEXTURE_FORCE_LEVEL_0) {
        level = zero_f32();
    }
    if (flags & IR_TEXTURE_HAS_LOD_CLAMP) {
        level_clamp = next_address(&reader);
    }
    if (has_samples(view->view_type)) {
        texel = ir_make_4(reader.place, DXIL_IR_OP_ImageRead, handle, coords, NO_VALUE,
                          ir_value_u32(0));
    } else if (flags & IR_TEXTURE_IS_GATHER) {
        texel = flags & IR_TEXTURE_IS_DEPTH
                    ? ir_make_4(reader.place, DXIL_IR_OP_ImageGatherDref, handle, coords, offset,
                                reference)
                    : ir_make_3(reader.place, DXIL_IR_OP_ImageGather, handle, coords, offset);
    } else if (flags & IR_TEXTURE_HAS_DERIVATIVES) {
        texel = make_6(reader.place, DXIL_IR_OP_ImageGradient, handle, coords, gradients[0],
                       gradients[1], offset, level_clamp);
    } else if (flags & IR_TEXTURE_IS_DEPTH) {
        texel = level.value_type != IR_VALUE_NONE
                    ? make_5(reader.place, DXIL_IR_OP_ImageSampleDrefExplicitLod, handle, coords,
                             reference, level, offset)
                    : make_5(reader.place, DXIL_IR_OP_ImageSampleDrefImplicitLod, handle, coords,
                             reference, bias, offset);
    } else {
        texel = level.value_type != IR_VALUE_NONE
                    ? ir_make_4(reader.place, DXIL_IR_OP_ImageSampleExplicitLod, handle, coords,
                                level, offset)
                    : ir_make_4(reader.place, DXIL_IR_OP_ImageSampleImplicitLod, handle, coords,
                                bias, offset);
    }
    with_flags(texel, flags);
    ir_inst_replace_with_value(inst, view->is_degamma
                                         ? ir_force_degamma(reader.place, texel)
                                         : ir_format_read(reader.place, texel, &view->format, 0));
    return 1;
}

int ir_patch_image(ir_inst_t* inst, const ir_image_view_t* view) {
    const image_shape_t* const shape = image_shape(view->view_type);
    const ir_place_t place = ir_place_before(inst);
    const int is_msaa = has_samples(view->view_type);
    ir_value_t address;
    ir_value_t numbers[3];
    ir_value_t level = NO_VALUE;
    ir_value_t sample = NO_VALUE;
    uint32_t after; /* the component behind the coordinates */
    uint32_t i;

    if (inst->op == DXIL_IR_OP_ImageQueryDimensions) {
        return 1;
    }
    if (inst->op == DXIL_IR_OP_ImageSampleRaw) {
        return patch_sample(inst, view);
    }
    if (!shape) {
        return 0;
    }
    address = ir_arg_value(inst, 1);
    after = shape->coord_count;
    if (is_msaa) {
        if (inst->flags & IR_TEXTURE_HAS_LOD) {
            /* Level 0 of an image that has no more comes before the sample */
            const ir_value_t named = ir_vector_component(place, address, after);

            if (!is_number(named, 0) || after == 3) {
                return 0;
            }
            inst->flags &= ~(uint64_t)IR_TEXTURE_HAS_LOD;
            after++;
        }
        if (inst->op == DXIL_IR_OP_ImageRead || inst->op == DXIL_IR_OP_ImageWrite) {
            sample = ir_vector_component(place, address, after);
        }
    } else if ((inst->flags & IR_TEXTURE_HAS_LOD) && !view->is_one_level &&
               (inst->op == DXIL_IR_OP_ImageRead || inst->op == DXIL_IR_OP_ImageWrite)) {
        level = ir_vector_component(place, address, after);
    }
    for (i = 0; i < shape->coord_count; i++) {
        numbers[i] = ir_vector_component(place, address, i);
    }
    set_arg(inst, 1,
            vector_of(place, numbers, shape->coord_count,
                      ir_inst_result_type(ir_value_inst(address)) == IR_VALUE_F32X4));
    if (inst->op == DXIL_IR_OP_ImageRead) {
        ir_value_t texel;
        ir_inst_t* read;

        /* Another read in its place, whose result is what this one's users are given in the
         * end, made something of */
        read = ir_value_inst(ir_make_4(place, DXIL_IR_OP_ImageRead, ir_arg_value(inst, 0),
                                       ir_arg_value(inst, 1), level, sample));
        read->flags = inst->flags;
        texel = ir_format_read(place, ir_value_of(read), &view->format, view->is_storage);
        ir_inst_replace_with_value(inst, texel);
    } else if (inst->op == DXIL_IR_OP_ImageWrite) {
        const ir_value_t texel =
            ir_format_write(place, ir_arg_value(inst, 4), &view->format, view->is_storage);

        if (texel.value_type == IR_VALUE_NONE) {
            return 0;
        }
        set_arg(inst, 2, level);
        set_arg(inst, 3, sample);
        set_arg(inst, 4, texel);
    }
    return 1;
}

int ir_image_constant_level(const ir_inst_t* inst, uint32_t view_type, uint32_t* level) {
    const image_shape_t* const shape = image_shape(view_type);
    const ir_inst_t* const address = ir_arg_inst(&inst->args[1]);

    if (!shape || shape->coord_count > 3 ||
        (address->op != DXIL_IR_OP_CompositeConstructU32x4 &&
         address->op != DXIL_IR_OP_CompositeConstructF32x4) ||
        address->args[shape->coord_count].value_type == IR_VALUE_INST) {
        return 0;
    }
    *level = (uint32_t)address->args[shape->coord_count].value_bits;
    return 1;
}

int ir_patch_fmask(ir_inst_t* inst, uint32_t width, uint32_t height) {
    const ir_place_t place = ir_place_before(inst);

    if (inst->op == DXIL_IR_OP_ImageSampleRaw && (inst->flags & IR_TEXTURE_IS_LEVEL_QUERY)) {
        replace_with_zeroes(inst);
        return 1;
    }
    switch (inst->op) {
    case DXIL_IR_OP_ImageRead:
    case DXIL_IR_OP_ImageSampleRaw:
        /* Four components, as the read it stands for has: with two, a user's .z or .w was
         * invalid SPIR-V (VUID-VkShaderModuleCreateInfo-pCode-08737) */
        ir_inst_replace_with_value(inst, ir_make_4(place, DXIL_IR_OP_CompositeConstructF32x4,
                                                   ir_value(IR_VALUE_F32, 0x76543210u),
                                                   ir_value(IR_VALUE_F32, 0xFEDCBA98u), zero_f32(),
                                                   zero_f32()));
        return 1;
    case DXIL_IR_OP_ImageQueryDimensions:
        ir_inst_replace_with_value(inst, ir_make_4(place, DXIL_IR_OP_CompositeConstructU32x4,
                                                   ir_value_u32(width), ir_value_u32(height),
                                                   ir_value_u32(1), ir_value_u32(1)));
        return 1;
    default:
        return 0;
    }
}

/* --- The memory all of the GPU shares --- */

static int is_same_value(ir_value_t a, ir_value_t b) {
    return a.value_type == b.value_type && a.value_bits == b.value_bits;
}

/* Of a count of the running lanes below this one, in the lower half of the wave or the upper:
 * what it is added to. No value if it is no such count. */
static ir_value_t lane_count_base(ir_value_t value, int is_upper, ir_value_t exec) {
    const ir_inst_t* const count = ir_value_inst(value);
    const ir_inst_t* half;
    const ir_inst_t* halves;
    const ir_inst_t* lanes;

    if (!count || count->op != DXIL_IR_OP_MaskedBitCount32 ||
        count->args[2].value_bits != (uint64_t)is_upper) {
        return NO_VALUE;
    }
    half = ir_arg_inst(&count->args[0]);
    if (!half || half->op != DXIL_IR_OP_CompositeExtractU32x2 ||
        half->args[1].value_bits != (uint64_t)is_upper) {
        return NO_VALUE;
    }
    halves = ir_arg_inst(&half->args[0]);
    lanes =
        halves && halves->op == DXIL_IR_OP_UnpackUint2x32 ? ir_arg_inst(&halves->args[0]) : NULL;
    if (!lanes || lanes->op != DXIL_IR_OP_Ballot ||
        (!is_upper && !is_same_value(ir_arg_value(lanes, 0), exec))) {
        return NO_VALUE;
    }
    return ir_arg_value(count, 1);
}

/* Takes the count out of an addition of it to what an append or a consume gave */
static void drop_lane_count(ir_inst_t* sum, uint32_t operand, ir_value_t exec) {
    const ir_value_t upper = lane_count_base(ir_arg_value(sum, operand), 0, exec);

    if (upper.value_type == IR_VALUE_INST && is_number(lane_count_base(upper, 1, exec), 0)) {
        ir_inst_set_arg(sum, operand, IR_VALUE_U32, 0);
    }
}

/* The console's lanes are all given the same number by an append, and each adds how many lanes
 * are below it. The host's are each given one of their own, so nothing is to be added:
 *     ds_append vX; v_mbcnt_hi vY, exec_hi, vX; v_mbcnt_lo idx, exec_lo, vY
 *     v_mbcnt_hi vY, exec_hi, 0; v_mbcnt_lo vZ, exec_lo, vY; ds_append vX; v_add idx, vX, vZ
 * and of a consume the same with subtractions, 1 taken off before or after. */
static void remove_lane_counts(ir_inst_t* inst) {
    const ir_value_t exec = ir_arg_value(inst, 1);
    ir_arg_t* use = inst->uses;

    while (use) {
        ir_inst_t* const user = ir_arg_user(use);
        const uint32_t operand = use->operand;

        use = use->next_use;
        if (user->op == DXIL_IR_OP_MaskedBitCount32) {
            ir_arg_t* next = user->uses;

            if (operand != 1 ||
                lane_count_base(ir_value_of(user), 1, exec).value_type == IR_VALUE_NONE) {
                continue;
            }
            while (next) {
                ir_inst_t* const lower = ir_arg_user(next);

                next = next->next_use;
                if (is_same_value(lane_count_base(ir_value_of(lower), 0, exec),
                                  ir_value_of(user))) {
                    ir_inst_replace_with_inst(lower, inst);
                }
            }
        } else if (user->op == DXIL_IR_OP_IAdd32 || user->op == DXIL_IR_OP_ISub32) {
            if (ir_arg_inst(&user->args[1 - operand])) {
                drop_lane_count(user, 1 - operand, exec);
            } else {
                ir_arg_t* next;

                for (next = user->uses; next; next = next->next_use) {
                    ir_inst_t* const sum = ir_arg_user(next);

                    if (sum->op == DXIL_IR_OP_IAdd32 || sum->op == DXIL_IR_OP_ISub32) {
                        drop_lane_count(sum, 1 - next->operand, exec);
                    }
                }
            }
        }
    }
}

#define ATOMIC_CASE(name, bytes)                                                                   \
    case DXIL_IR_OP_SharedAtomic##name:                                                            \
        op = DXIL_IR_OP_BufferAtomic##name;                                                        \
        byte_count = bytes;                                                                        \
        break
#define ACCESS_CASE(shared, buffer, bytes)                                                         \
    case DXIL_IR_OP_##shared:                                                                      \
        op = DXIL_IR_OP_##buffer;                                                                  \
        byte_count = bytes;                                                                        \
        break

uint32_t ir_patch_global_share(ir_inst_t* inst, uint32_t binding) {
    ir_value_t operands[4];
    uint32_t count = 0;
    uint32_t op;
    uint32_t byte_count;
    uint32_t i;

    switch (inst->op) {
        ACCESS_CASE(DataAppend, BufferAtomicIAdd32, 4);
        ACCESS_CASE(DataConsume, BufferAtomicISub32, 4);
        ACCESS_CASE(LoadSharedU16, LoadBufferU16, 2);
        ACCESS_CASE(LoadSharedU32, LoadBufferU32, 4);
        ACCESS_CASE(LoadSharedU64, LoadBufferU64, 8);
        ACCESS_CASE(WriteSharedU16, StoreBufferU16, 2);
        ACCESS_CASE(WriteSharedU32, StoreBufferU32, 4);
        ACCESS_CASE(WriteSharedU64, StoreBufferU64, 8);
        ATOMIC_CASE(IAdd32, 4);
        ATOMIC_CASE(IAdd64, 8);
        ATOMIC_CASE(ISub32, 4);
        ATOMIC_CASE(SMin32, 4);
        ATOMIC_CASE(SMin64, 8);
        ATOMIC_CASE(UMin32, 4);
        ATOMIC_CASE(UMin64, 8);
        ATOMIC_CASE(SMax32, 4);
        ATOMIC_CASE(SMax64, 8);
        ATOMIC_CASE(UMax32, 4);
        ATOMIC_CASE(UMax64, 8);
        ATOMIC_CASE(Inc32, 4);
        ATOMIC_CASE(Dec32, 4);
        ATOMIC_CASE(And32, 4);
        ATOMIC_CASE(Or32, 4);
        ATOMIC_CASE(Xor32, 4);
        ATOMIC_CASE(CmpSwap32, 4);
    default:
        return 0;
    }
    operands[count++] = ir_value_u32(binding);
    if (inst->op == DXIL_IR_OP_DataAppend || inst->op == DXIL_IR_OP_DataConsume) {
        /* Their address is in words */
        remove_lane_counts(inst);
        operands[count++] = ir_arg_value(inst, 0);
        operands[count++] = ir_value_u32(1);
    } else {
        operands[count++] =
            ir_make_2(ir_place_before(inst), DXIL_IR_OP_ShiftRightLogical32, ir_arg_value(inst, 0),
                      ir_value_u32(byte_count == 8 ? 3 : byte_count / 2));
        for (i = 1; i < inst->num_args; i++) {
            operands[count++] = ir_arg_value(inst, i);
        }
    }
    ir_inst_clear_args(inst);
    ir_inst_replace_op(inst, op, count);
    for (i = 0; i < count; i++) {
        set_arg(inst, i, operands[i]);
    }
    inst->flags = 0;
    return byte_count == 8 ? IR_VALUE_U64 : byte_count == 2 ? IR_VALUE_U16 : IR_VALUE_U32;
}
