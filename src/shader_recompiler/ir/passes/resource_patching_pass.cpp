// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/resource.h"
#include "video_core/amdgpu/resource.h"

namespace Shader::Optimization {
namespace {

// resources.h has the numbers of these
static_assert(u32(SharpFetchPostOp::BitwiseOrDw1WithImm) == IR_FIXUP_OR_WORD_1 &&
              u32(SharpFetchPostOp::ClearAnisoRatioAndThreshold) == IR_FIXUP_NO_ANISO);
static_assert(u32(SharpFetch<AmdGpu::Image>::Summary::Invalid) == IR_FETCH_INVALID &&
              UNKNOWN_LOCATION == IR_FETCH_UNKNOWN);
static_assert(u32(AmdGpu::DataFormat::Format2_10_10_10) == IR_FORMAT_2_10_10_10 &&
              u32(AmdGpu::DataFormat::Format32_32_32_32) == IR_FORMAT_32_32_32_32);
static_assert(u32(AmdGpu::NumberFormat::Float) == IR_NUMBER_FLOAT &&
              u32(AmdGpu::NumberConversion::SrgbToNorm) == IR_CONVERT_SRGB_TO_NORM);
static_assert(u32(AmdGpu::ImageType::Color1D) == IR_IMAGE_1D &&
              u32(AmdGpu::ImageType::Color2DMsaaArray) == IR_IMAGE_2D_MSAA_ARRAY);

/// The types a buffer is used as by @inst
IR::Type BufferDataType(const ir_inst_t& inst, const Profile& profile) {
    switch (static_cast<IR::Opcode>(inst.op)) {
    case IR::Opcode::LoadBufferU8:
    case IR::Opcode::StoreBufferU8:
        return IR::Type::U8;
    case IR::Opcode::LoadBufferU16:
    case IR::Opcode::StoreBufferU16:
        return IR::Type::U16;
    case IR::Opcode::LoadBufferU64:
    case IR::Opcode::StoreBufferU64:
    case IR::Opcode::BufferAtomicIAdd64:
    case IR::Opcode::BufferAtomicSMax64:
    case IR::Opcode::BufferAtomicSMin64:
    case IR::Opcode::BufferAtomicUMax64:
    case IR::Opcode::BufferAtomicUMin64:
        return IR::Type::U64;
    case IR::Opcode::BufferAtomicFMax32:
    case IR::Opcode::BufferAtomicFMin32:
        return profile.supports_buffer_fp32_atomic_min_max ? IR::Type::F32 : IR::Type::U32;
    case IR::Opcode::LoadBufferFormatF32:
    case IR::Opcode::StoreBufferFormatF32:
        // Formatted buffer loads can use a variety of types.
        return IR::Type::U32 | IR::Type::F32 | IR::Type::U16 | IR::Type::U8;
    default:
        return IR::Type::U32;
    }
}

class Descriptors {
public:
    explicit Descriptors(Info& info_)
        : info{info_}, buffer_resources{info_.buffers}, image_resources{info_.images},
          sampler_resources{info_.samplers}, fmask_resources(info_.fmasks) {}

    u32 Add(const BufferResource& desc) {
        const u32 index{Add(buffer_resources, desc, [&desc](const auto& existing) {
            return desc.sharp_fetch == existing.sharp_fetch && desc.post_op == existing.post_op &&
                   desc.post_op_dw1_mask == existing.post_op_dw1_mask &&
                   desc.buffer_type == existing.buffer_type;
        })};
        Shader::BufferResource& buffer = buffer_resources[index];
        buffer.used_types |= desc.used_types;
        buffer.is_written |= desc.is_written;
        buffer.is_formatted |= desc.is_formatted;
        return index;
    }

    u32 Add(const ImageResource& desc) {
        const u32 index{Add(image_resources, desc, [&desc](const auto& existing) {
            return desc.sharp_fetch == existing.sharp_fetch && desc.is_array == existing.is_array &&
                   desc.mip_fallback_mode == existing.mip_fallback_mode &&
                   desc.constant_mip_index == existing.constant_mip_index &&
                   desc.post_op == existing.post_op;
        })};
        Shader::ImageResource& image = image_resources[index];
        image.is_atomic |= desc.is_atomic;
        image.is_atomic_on_bits |= desc.is_atomic_on_bits;
        image.is_written |= desc.is_written;
        return index;
    }

    u32 Add(const SamplerResource& desc) {
        const auto same = [&desc](const auto& existing) {
            return desc.sharp_fetch == existing.sharp_fetch && desc.post_op == existing.post_op &&
                   desc.post_op_tsharp_dw3_off == existing.post_op_tsharp_dw3_off &&
                   desc.is_depth == existing.is_depth;
        };
        // Reads that name their level and reads that do not are kept apart, each with a
        // binding of the sampler: only the second kind's may be given a bias
        const auto same_lod = [&same, &desc](const auto& existing) {
            return same(existing) && (desc.lod == existing.lod || desc.lod == SamplerLod::Any ||
                                      existing.lod == SamplerLod::Any);
        };
        const bool full = sampler_resources.size() == NUM_SAMPLERS;
        const u32 index{full && std::ranges::none_of(sampler_resources, same_lod)
                            ? Add(sampler_resources, desc, same)
                            : Add(sampler_resources, desc, same_lod)};
        SamplerLod& lod = sampler_resources[index].lod;
        if (lod == SamplerLod::Any) {
            lod = desc.lod;
        } else if (desc.lod != SamplerLod::Any && desc.lod != lod) {
            // No room for another: one for both, without a bias
            lod = SamplerLod::Named;
        }
        return index;
    }

    u32 Add(const FMaskResource& desc) {
        u32 index = Add(fmask_resources, desc, [&desc](const auto& existing) {
            return desc.sharp_idx == existing.sharp_idx;
        });
        return index;
    }

private:
    template <typename Descriptors, typename Descriptor, typename Func>
    static u32 Add(Descriptors& descriptors, const Descriptor& desc, Func&& pred) {
        const auto it{std::ranges::find_if(descriptors, pred)};
        if (it != descriptors.end()) {
            return static_cast<u32>(std::distance(descriptors.begin(), it));
        }
        descriptors.push_back(desc);
        return static_cast<u32>(descriptors.size()) - 1;
    }

    const Info& info;
    BufferResourceList& buffer_resources;
    ImageResourceList& image_resources;
    SamplerResourceList& sampler_resources;
    FMaskResourceList& fmask_resources;
};

/// Where the words of a descriptor are in the flat buffer
template <typename T>
SharpFetch<T> FindSharp(const ir_sharp_t& sharp) {
    ir_sharp_fetch_t found;
    ir_sharp_find(&sharp, &found);
    if (found.summary == IR_FETCH_INVALID) {
        LOG_ERROR(Render_Recompiler, "A descriptor of the shader's cannot be read ahead");
    }
    SharpFetch<T> fetch{};
    fetch.summary = static_cast<SharpFetch<T>::Summary>(found.summary);
    std::copy_n(found.immediates, fetch.immediates.size(), fetch.immediates.begin());
    std::copy_n(found.offsets, fetch.offsets.size(), fetch.offsets.begin());
    fetch.load_mask = found.load_mask;
    return fetch;
}

ir_format_t Format(u32 data_format, u32 number_format, AmdGpu::NumberConversion conversion,
                   const AmdGpu::CompMapping& swizzle) {
    return {
        .data_format = data_format,
        .number_format = number_format,
        .conversion = u32(conversion),
        .selectors = {u8(swizzle.r), u8(swizzle.g), u8(swizzle.b), u8(swizzle.a)},
    };
}

void PatchBuffer(const ir_resource_t& resource, Info& info, Descriptors& descriptors,
                 const Profile& profile) {
    ir_inst_t* const inst = resource.user;
    const ir_sharp_t& sharp = resource.sharps[0];
    const bool is_formatted = inst->op == u32(IR::Opcode::LoadBufferFormatF32) ||
                              inst->op == u32(IR::Opcode::StoreBufferFormatF32);
    const BufferResource desc{
        .sharp_fetch = FindSharp<AmdGpu::Buffer>(sharp),
        .used_types = BufferDataType(*inst, profile),
        .buffer_type = BufferType::Guest,
        .is_written = (resource.access & IR_ACCESS_WRITES) != 0,
        .is_formatted = is_formatted,
        .post_op = static_cast<SharpFetchPostOp>(sharp.fixup),
        .post_op_dw1_mask = sharp.fixup_number,
        .post_op_dw2_shift = sharp.fixup_number,
    };
    const u32 binding = descriptors.Add(desc);
    ir_buffer_view_t view{};
    // The address of a constant buffer's word is there already
    if (inst->op != u32(IR::Opcode::ReadConstBuffer)) {
        const AmdGpu::Buffer buffer = desc.GetSharp(info);
        IR::BufferInstInfo flags;
        flags.raw = inst->flags;
        const AmdGpu::DataFormat own_format = flags.inst_data_fmt;
        if (own_format != AmdGpu::DataFormat::FormatInvalid) {
            const AmdGpu::NumberFormat own_number = flags.inst_num_fmt;
            const AmdGpu::DataFormat data_format = AmdGpu::RemapDataFormat(own_format);
            view.format =
                Format(u32(data_format), u32(AmdGpu::RemapNumberFormat(own_number, data_format)),
                       AmdGpu::MapNumberConversion(own_number, own_format),
                       AmdGpu::RemapSwizzle(own_format, AmdGpu::IdentityMapping));
        } else if (is_formatted) {
            view.format = Format(u32(buffer.GetDataFmt()), u32(buffer.GetNumberFmt()),
                                 buffer.GetNumberConversion(), buffer.DstSelect());
        }
        view.stride = buffer.stride;
        view.is_swizzled = buffer.swizzle_enable;
        if (view.is_swizzled) {
            view.index_stride = buffer.GetIndexStride();
            view.element_size = buffer.GetElementSize();
        }
        view.adds_thread_id = buffer.add_tid_enable;
        ASSERT_MSG(!view.adds_thread_id || info.sw_stage == SwStage::Compute,
                   "Thread ID buffer addressing is not supported outside of compute.");
    }
    ASSERT_MSG(ir_patch_buffer(inst, binding, &view), "Unsupported buffer format %s, %s",
               AmdGpu::NameOf(static_cast<AmdGpu::DataFormat>(view.format.data_format)),
               AmdGpu::NameOf(static_cast<AmdGpu::NumberFormat>(view.format.number_format)));
}

/// Gives an image and its sampler their bindings: what becomes of the instruction depends on
/// all the uses the image has (PatchImageArgs)
void BindImage(ir_resource_t& resource, Info& info, Descriptors& descriptors,
               const Profile& profile) {
    ir_inst_t* const inst = resource.user;
    const ir_sharp_t& sharp = resource.sharps[0];
    IR::TextureInstInfo flags;
    flags.raw = static_cast<u32>(inst->flags);
    const bool is_written = (resource.access & IR_ACCESS_WRITES) != 0;
    const bool is_atomic = (resource.access & IR_ACCESS_ATOMIC) != 0;
    const bool is_float_atomic = inst->op == u32(IR::Opcode::ImageAtomicFMin32) ||
                                 inst->op == u32(IR::Opcode::ImageAtomicFMax32);
    ImageResource image_res = {
        .sharp_fetch = FindSharp<AmdGpu::Image>(sharp),
        .is_depth = bool(flags.is_depth),
        .is_atomic = is_atomic,
        .is_atomic_on_bits =
            is_atomic && !(is_float_atomic && profile.supports_image_fp32_atomic_min_max),
        .is_array = bool(flags.is_array),
        .is_written = is_written,
        .is_r128 = bool(flags.is_r128),
        .post_op = static_cast<SharpFetchPostOp>(sharp.fixup),
    };
    const AmdGpu::Image image = image_res.GetSharp(info);

    if (AmdGpu::IsFmask(image.GetDataFmt())) {
        const bool is_query = inst->op == u32(IR::Opcode::ImageQueryDimensions);
        ASSERT_MSG(
            ir_patch_fmask(inst, static_cast<u32>(image.width), static_cast<u32>(image.height)),
            "FMask storage instructions are not supported");
        if (is_query) {
            // Tracked for the specialization
            descriptors.Add(FMaskResource{
                .sharp_idx = sharp.sources[0] ? SharpLocation(ir_flat_offset(sharp.sources[0]))
                                              : UNKNOWN_LOCATION,
            });
        }
        resource.access = 0; // Nothing is left of it
        return;
    }

    // A host without levels in its storage reads and writes gets the one level bound that a
    // constant names, or all of them as an array. A read of what is not written is a fetch,
    // which has a level everywhere.
    if (flags.has_lod && is_written && !profile.supports_image_load_store_lod) {
        u32 level = 0;
        if (ir_image_constant_level(inst, u32(image.GetViewType(image_res.is_array)), &level)) {
            image_res.mip_fallback_mode = MipStorageFallbackMode::ConstantIndex;
            image_res.constant_mip_index = level;
        } else {
            image_res.mip_fallback_mode = MipStorageFallbackMode::DynamicIndex;
        }
    }
    u32 binding = descriptors.Add(image_res);
    if (resource.sharp_count == 2) {
        const ir_sharp_t& sampler = resource.sharps[1];
        const u32 lod_source =
            sampler.lod_source ? ir_flat_offset(sampler.lod_source) : IR_FETCH_UNKNOWN;
        // Where the image's levels cannot be read, the sampler keeps its anisotropy
        const bool is_dropped =
            sampler.fixup == IR_FIXUP_NO_ANISO_ONE_LEVEL && lod_source == IR_FETCH_UNKNOWN;
        binding |= descriptors.Add(SamplerResource{
                       .sharp_fetch = FindSharp<AmdGpu::Sampler>(sampler),
                       .post_op = is_dropped ? SharpFetchPostOp::None
                                             : static_cast<SharpFetchPostOp>(sampler.fixup),
                       .post_op_tsharp_dw3_off = SharpLocation(lod_source),
                       .is_depth = bool(flags.is_depth), // true for the _C (compare) opcodes
                       .lod = flags.has_lod ? SamplerLod::Named
                              : flags.force_level0 || flags.is_gather || flags.is_depth ||
                                      flags.is_level_query || info.hw_stage != HwStage::Fragment
                                  ? SamplerLod::Any
                                  : SamplerLod::Automatic,
                   })
                   << 16;
    }
    ir_inst_set_arg(inst, 0, IR_VALUE_U32, binding);
}

void PatchImageArgs(const ir_resource_t& resource, const Info& info) {
    ir_inst_t* const inst = resource.user;
    const u32 binding = static_cast<u32>(inst->args[0].value_bits);
    const ImageResource& image_res = info.images[binding & 0xFFFF];
    const AmdGpu::Image image = image_res.GetSharp(info);
    ir_image_view_t view{
        .format = Format(u32(image.GetDataFmt()), u32(image.GetNumberFmt()),
                         image.GetNumberConversion(), image.DstSelect()),
        .view_type = u32(image.GetViewType(image_res.is_array)),
        .is_storage = image_res.is_written,
        .is_one_level = image_res.mip_fallback_mode == MipStorageFallbackMode::ConstantIndex,
        .is_unnormalized = false,
        .is_degamma = false,
    };
    if (resource.sharp_count == 2) {
        const AmdGpu::Sampler sampler = info.samplers[binding >> 16].GetSharp(info);
        view.is_unnormalized = bool(sampler.force_unnormalized);
        view.is_degamma =
            sampler.force_degamma && image.GetNumberFmt() != AmdGpu::NumberFormat::Srgb;
    }
    ASSERT_MSG(ir_patch_image(inst, &view), "Unsupported use of an image: %s, %s",
               ir_op_name(inst->op),
               AmdGpu::NameOf(static_cast<AmdGpu::ImageType>(view.view_type)));
}

void PatchGlobalShare(ir_inst_t* inst, Info& info, Descriptors& descriptors) {
    const u32 binding = descriptors.Add(BufferResource{
        .used_types = IR::Type::U32,
        .buffer_type = BufferType::GdsBuffer,
        .is_written = true,
    });
    const u32 types = ir_patch_global_share(inst, binding);
    ASSERT_MSG(types != 0, "Unexpected opcode %s", ir_op_name(inst->op));
    info.buffers[binding].used_types |= static_cast<IR::Type>(types);
}

} // Anonymous namespace

void ResourcePatchingPass(Info& info, ir_resource_t* resources, const Profile& profile) {
    Descriptors descriptors{info};
    for (ir_resource_t* resource = resources; resource; resource = resource->next) {
        if (resource->access & IR_ACCESS_BUFFER) {
            PatchBuffer(*resource, info, descriptors, profile);
        } else if (resource->access & IR_ACCESS_IMAGE) {
            BindImage(*resource, info, descriptors, profile);
        }
    }
    for (ir_resource_t* resource = resources; resource; resource = resource->next) {
        if (resource->access & IR_ACCESS_IMAGE) {
            PatchImageArgs(*resource, info);
        } else if (resource->access & IR_ACCESS_GLOBAL_SHARE) {
            PatchGlobalShare(resource->user, info, descriptors);
        }
    }
}

} // namespace Shader::Optimization
