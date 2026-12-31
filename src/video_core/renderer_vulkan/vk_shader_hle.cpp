// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>

#include "common/concepts.h"
#include "common/small_vector.h"
#include "shader_recompiler/info.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_shader_hle.h"

namespace Vulkan {

static constexpr u64 COPY_SHADER_HASH = 0xfefebf9f;

static bool ExecuteCopyShaderHLE(const Shader::Info& info, const amdgpu_compute_regs_t& cs_program,
                                 Rasterizer& rasterizer) {
    Vulkan::Runtime& runtime = rasterizer.GetRuntime();
    VideoCore::BufferCache& buffer_cache = rasterizer.GetBufferCache();

    // Copy shader defines three formatted buffers as inputs: control, source, and destination.
    const gcn_vsharp_t ctl_buf_sharp = info.Buffers()[0].GetSharp(info);
    const gcn_vsharp_t src_buf_sharp = info.Buffers()[1].GetSharp(info);
    const gcn_vsharp_t dst_buf_sharp = info.Buffers()[2].GetSharp(info);
    const u32 buf_stride = GCN_BUFFER_STRIDE(src_buf_sharp.words);
    ASSERT(buf_stride == GCN_BUFFER_STRIDE(dst_buf_sharp.words));

    struct CopyShaderControl {
        u32 dst_idx;
        u32 src_idx;
        u32 end;
    };
    static_assert(sizeof(CopyShaderControl) == 12);
    ASSERT(GCN_BUFFER_STRIDE(ctl_buf_sharp.words) == sizeof(CopyShaderControl));
    const CopyShaderControl* const ctl_buf =
        reinterpret_cast<const CopyShaderControl*>(GCN_BUFFER_ADDRESS(ctl_buf_sharp.words));

    // Kept from call to call: grown only by a dispatch with more copies than any before
    static Common::SmallVector<VkBufferCopy, 64> copies;
    copies.clear();
    copies.reserve(AMDGPU_COMPUTE_GROUPS(&cs_program, 0));

    for (u32 i = 0; i < AMDGPU_COMPUTE_GROUPS(&cs_program, 0); i++) {
        const CopyShaderControl& ctl = ctl_buf[i];
        VkBufferCopy copy;
        copy.srcOffset = ctl.src_idx * buf_stride;
        copy.dstOffset = ctl.dst_idx * buf_stride;
        copy.size = (ctl.end + 1) * buf_stride;
        copies.push_back(copy);
    }

    // Copies are grouped while each group's source and destination stay within 64 KiB: a
    // group's whole range is made current (uploaded where the CPU wrote) and marked, and the
    // copies of a dispatch are a few KiB each spread over tens of MiB. At 64 MiB a group took
    // in all that lay between them (Bloodborne's recomp: the copy shader's GPU time 1.5 ms a
    // frame then, 0.6 ms at 64 KiB, with no frame rate lost).
    static constexpr VkDeviceSize MaxDistanceForMerge = 64_KB;
    u32 batch_start = 0;
    u32 batch_end = 0;

    while (batch_end < copies.size()) {
        // Place first copy into the current batch
        const VkBufferCopy& copy = copies[batch_start];
        u64 src_offset_min = copy.srcOffset;
        u64 src_offset_max = copy.srcOffset + copy.size;
        u64 dst_offset_min = copy.dstOffset;
        u64 dst_offset_max = copy.dstOffset + copy.size;

        for (++batch_end; batch_end < copies.size(); batch_end++) {
            // Compute new src and dst bounds if we were to batch this copy
            const u64 src_offset = copies[batch_end].srcOffset;
            const u64 dst_offset = copies[batch_end].dstOffset;
            const u64 size = copies[batch_end].size;
            u64 new_src_offset_min = Common::Min(src_offset_min, src_offset);
            u64 new_src_offset_max = Common::Max(src_offset_max, src_offset + size);
            if (new_src_offset_max - new_src_offset_min > MaxDistanceForMerge) {
                break;
            }

            u64 new_dst_offset_min = Common::Min(dst_offset_min, dst_offset);
            u64 new_dst_offset_max = Common::Max(dst_offset_max, dst_offset + size);
            if (new_dst_offset_max - new_dst_offset_min > MaxDistanceForMerge) {
                break;
            }

            // We can batch this copy
            src_offset_min = new_src_offset_min;
            src_offset_max = new_src_offset_max;
            dst_offset_min = new_dst_offset_min;
            dst_offset_max = new_dst_offset_max;
        }

        // Obtain buffers for the total source and destination ranges.
        u64 src_buf_offset = 0;
        const VideoCore::Buffer* src_buf =
            buffer_cache.ObtainBuffer(GCN_BUFFER_ADDRESS(src_buf_sharp.words) + src_offset_min,
                                      src_offset_max - src_offset_min, &src_buf_offset);
        u64 dst_buf_offset = 0;
        const VideoCore::Buffer* dst_buf =
            buffer_cache.ObtainBuffer(GCN_BUFFER_ADDRESS(dst_buf_sharp.words) + dst_offset_min,
                                      dst_offset_max - dst_offset_min, &dst_buf_offset,
                                      VideoCore::ObtainBufferFlags::IgnoreStreamBuffer);

        // Apply found buffer base.
        VkBufferCopy* const vk_copies = copies.data() + batch_start;
        const u32 num_vk_copies = batch_end - batch_start;
        for (u32 c = 0; c < num_vk_copies; ++c) {
            vk_copies[c].srcOffset = vk_copies[c].srcOffset - src_offset_min + src_buf_offset;
            vk_copies[c].dstOffset = vk_copies[c].dstOffset - dst_offset_min + dst_buf_offset;
        }

        // Execute buffer copies.
        LOG_TRACE(Render_Vulkan, "HLE buffer copy: src_size = %llu, dst_size = %llu",
                  static_cast<unsigned long long>(src_offset_max - src_offset_min),
                  static_cast<unsigned long long>(dst_offset_max - dst_offset_min));
        runtime.CopyBuffer(src_buf, dst_buf, vk_copies, num_vk_copies);
        batch_start = batch_end;
    }

    // The written ranges, marked as the GPU's: those that touch or overlap made one, so a
    // dispatch of many copies into one stretch of memory marks it once, not once a copy.
    // Ranges with a gap between them stay apart (the gap is the CPU's).
    struct Range {
        VAddr start;
        VAddr end;
    };
    static Common::SmallVector<Range, 64> ranges;
    ranges.clear();
    for (u32 i = 0; i < AMDGPU_COMPUTE_GROUPS(&cs_program, 0); i++) {
        const VAddr dst_addr =
            GCN_BUFFER_ADDRESS(dst_buf_sharp.words) + (ctl_buf[i].dst_idx * buf_stride);
        const u32 size = (ctl_buf[i].end + 1) * buf_stride;
        ranges.push_back(Range{dst_addr, dst_addr + size});
    }
    std::sort(ranges.begin(), ranges.end(),
              [](const Range& a, const Range& b) { return a.start < b.start; });
    for (size_t i = 0; i < ranges.size();) {
        const VAddr start = ranges[i].start;
        VAddr end = ranges[i].end;
        for (++i; i < ranges.size() && ranges[i].start <= end; ++i) {
            end = Common::Max(end, ranges[i].end);
        }
        buffer_cache.MarkRegionAsGpuModified(start, end - start);
    }

    return true;
}

bool ExecuteShaderHLE(const Shader::Info& info, const amdgpu_regs_t& regs,
                      const amdgpu_compute_regs_t& cs_program, Rasterizer& rasterizer) {
    switch (info.pgm_hash) {
    case COPY_SHADER_HASH:
        return ExecuteCopyShaderHLE(info, cs_program, rasterizer);
    default:
        return false;
    }
}

} // namespace Vulkan
