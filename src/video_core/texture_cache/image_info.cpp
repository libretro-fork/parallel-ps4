// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/videoout/buffer.h"
#include "shader_recompiler/resource.h"
#include "video_core/amdgpu/image_layout.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/texture_cache/image_info.h"

namespace VideoCore {

using namespace Vulkan;

static VkFormat ConvertPixelFormat(const VideoOutPixelFormat format) {
    switch (format) {
    case VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB:
    // Remaining formats are mapped to RGBA for internal consistency and changed to BGRA in the
    // frame image view.
    case VIDEO_OUT_PIXEL_FORMAT_A8R8G8B8_SRGB:
        return VK_FORMAT_R8G8B8A8_SRGB;
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10:
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10_SRGB:
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10_BT2020_PQ:
        return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format=%u", static_cast<u32>(format));
    return {};
}

static_assert(static_cast<u32>(AmdGpu::ImageType::Color1D) == IMAGE_SHAPE_1D &&
              static_cast<u32>(AmdGpu::ImageType::Color2D) == IMAGE_SHAPE_2D &&
              static_cast<u32>(AmdGpu::ImageType::Color3D) == IMAGE_SHAPE_3D);

static void LayOut(ImageInfo& info) {
    ASSERT_MSG(info.array_mode != AMDGPU_ARRAY_LINEAR_GENERAL,
               "Unhandled array mode: ArrayLinearGeneral");
    image_shape_lay_out(&info);
}

ImageInfo::ImageInfo(const BufferAttributeGroup& group, VAddr cpu_address) noexcept {
    Begin();
    const BufferAttribute& attrib = group.attrib;
    props = ImageProperties{
        .is_tiled = attrib.tiling_mode == VIDEO_OUT_TILING_MODE_TILE,
    };
    tile_mode = props.is_tiled ? AMDGPU_TILE_DISPLAY_2D_THIN : AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED;
    array_mode = amdgpu_tile_mode(tile_mode)->array_mode;
    pixel_format = ConvertPixelFormat(attrib.pixel_format);
    num_samples = 1;
    image_type = IMAGE_SHAPE_2D;
    size.width = attrib.width;
    size.height = attrib.height;
    size.depth = 1;
    pitch = attrib.tiling_mode == VIDEO_OUT_TILING_MODE_LINEAR ? size.width
                                                               : (size.width + 127) & (~127);
    num_bits = attrib.pixel_format != VIDEO_OUT_PIXEL_FORMAT_A16R16G16B16_FLOAT ? 32 : 64;
    ASSERT(num_bits == 32);
    // On a PS4 Pro the tiled display buffers use the alternate tiling, as the color buffers the
    // game renders into them do: without it the two are different images at one address, and
    // what the game drew was not what was shown (Shadow of the Colossus, as its PC port has it)
    alt_tile = Libraries::Kernel::sceKernelIsNeoMode() && props.is_tiled;

    guest_address = cpu_address;
    LayOut(*this);
}

ImageInfo::ImageInfo(const AmdGpu::ColorBuffer& buffer, AmdGpu::CbDbExtent hint) noexcept {
    Begin();
    props = ImageProperties{
        .is_tiled = buffer.IsTiled(),
    };
    tile_mode = buffer.GetTileMode();
    array_mode = amdgpu_tile_mode(tile_mode)->array_mode;
    pixel_format = LiverpoolToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
    num_samples = buffer.NumSamples();
    num_bits = NumBitsPerBlock(buffer.GetDataFmt());
    image_type = IMAGE_SHAPE_2D;
    size.width = hint.Valid() ? hint.width : buffer.Pitch();
    size.height = hint.Valid() ? hint.height : buffer.Height();
    size.depth = 1;
    pitch = buffer.Pitch();
    resources.layers = buffer.NumSlices();
    meta_info.cmask_addr = buffer.info.fast_clear ? buffer.CmaskAddress() : 0;
    meta_info.fmask_addr = buffer.info.compression ? buffer.FmaskAddress() : 0;

    guest_address = buffer.Address();
    if (props.is_tiled) {
        guest_size = buffer.GetColorSliceSize() * resources.layers;
        mips_layout[0] = MipInfo(guest_size, pitch, buffer.Height(), 0);
    } else {
        guest_size = image_layout_rows(pitch, size.height, num_bits, num_samples);
        guest_size *= resources.layers;
        mips_layout[0] = MipInfo(guest_size, pitch, size.height, 0);
    }
    alt_tile = Libraries::Kernel::sceKernelIsNeoMode() && buffer.info.alt_tile_mode;
}

ImageInfo::ImageInfo(const AmdGpu::DepthBuffer& buffer, u32 num_slices, VAddr htile_address,
                     AmdGpu::CbDbExtent hint, bool write_buffer) noexcept {
    Begin();
    tile_mode = buffer.GetTileMode();
    array_mode = amdgpu_tile_mode(tile_mode)->array_mode;
    pixel_format = LiverpoolToVK::DepthFormat(buffer.z_info.format, buffer.stencil_info.format);
    image_type = IMAGE_SHAPE_2D;
    props = ImageProperties{
        .is_tiled = buffer.IsTiled(),
        .is_depth = true,
        .has_stencil = buffer.stencil_info.format != AmdGpu::DepthBuffer::StencilFormat::Invalid,
    };
    num_samples = buffer.NumSamples();
    num_bits = buffer.NumBits();
    size.width = hint.Valid() ? hint.width : buffer.Pitch();
    size.height = hint.Valid() ? hint.height : buffer.Height();
    size.depth = 1;
    pitch = buffer.Pitch();
    resources.layers = num_slices;
    meta_info.htile_addr = buffer.z_info.tile_surface_enable ? htile_address : 0;

    stencil_addr = write_buffer ? buffer.StencilWriteAddress() : buffer.StencilAddress();
    if (props.has_stencil) {
        if (props.is_tiled) {
            stencil_size = buffer.GetStencilSliceSize() * resources.layers;
        } else {
            stencil_size = image_layout_rows(pitch, size.height, 8, num_samples);
            stencil_size *= resources.layers;
        }
    }

    if (buffer.z_info.format != AmdGpu::DepthBuffer::ZFormat::Invalid) {
        guest_address = write_buffer ? buffer.DepthWriteAddress() : buffer.DepthAddress();
        if (props.is_tiled) {
            guest_size = buffer.GetDepthSliceSize() * resources.layers;
            mips_layout[0] = MipInfo(guest_size, pitch, buffer.Height(), 0);
        } else {
            guest_size = image_layout_rows(pitch, size.height, num_bits, num_samples);
            guest_size *= resources.layers;
            mips_layout[0] = MipInfo(guest_size, pitch, size.height, 0);
        }
    } else {
        guest_address = stencil_addr;
        guest_size = stencil_size;
        mips_layout[0] =
            MipInfo(guest_size, pitch, props.is_tiled ? buffer.Height() : size.height, 0);
        num_bits = 8;
    }
}

ImageInfo::ImageInfo(const AmdGpu::Image& sharp, const Shader::ImageResource& desc) noexcept {
    Begin();
    const bool is_depth = desc.is_depth;
    const AmdGpu::Image image = sharp;
    const AmdGpu::DataFormat data_fmt = image.GetDataFmt();
    tile_mode = image.GetTileMode();
    array_mode = amdgpu_tile_mode(tile_mode)->array_mode;
    pixel_format = LiverpoolToVK::SurfaceFormat(data_fmt, image.GetNumberFmt());
    if (is_depth) {
        pixel_format = LiverpoolToVK::PromoteFormatToDepth(pixel_format);
    }
    image_type = static_cast<u32>(image.GetBaseType());
    props = ImageProperties{
        .is_volume = image_type == IMAGE_SHAPE_3D,
        .is_tiled = image.IsTiled(),
        .is_pow2 = static_cast<u32>(image.pow2pad),
        .is_block = AmdGpu::IsBlockCoded(data_fmt),
        .is_depth = is_depth,
    };
    size.width = image.width + 1;
    size.height = image.height + 1;
    size.depth = props.is_volume ? image.depth + 1 : 1;
    pitch = image.Pitch();
    resources.levels = image.NumLevels();
    resources.layers = image.NumLayers();
    num_samples = image.NumSamples();
    num_bits = NumBitsPerBlock(data_fmt);
    guest_address = image.Address();
    if (image.alt_tile_mode) {
        bank_swizzle = sharp.GetBankSwizzle();
        alt_tile = Libraries::Kernel::sceKernelIsNeoMode();
    }
    LayOut(*this);
}

} // namespace VideoCore
