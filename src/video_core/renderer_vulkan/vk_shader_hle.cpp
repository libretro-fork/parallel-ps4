// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <stddef.h>

#include "shader_recompiler/info.h"
#include "video_core/amdgpu/copy_dispatch.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_shader_hle.h"

namespace Vulkan {

// A batch's copies are handed to Vulkan as they are
static_assert(sizeof(amdgpu_copy_dispatch_copy_t) == sizeof(VkBufferCopy) &&
              offsetof(amdgpu_copy_dispatch_copy_t, src) == offsetof(VkBufferCopy, srcOffset) &&
              offsetof(amdgpu_copy_dispatch_copy_t, dst) == offsetof(VkBufferCopy, dstOffset) &&
              offsetof(amdgpu_copy_dispatch_copy_t, bytes) == offsetof(VkBufferCopy, size));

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
    ASSERT(GCN_BUFFER_STRIDE(ctl_buf_sharp.words) ==
           AMDGPU_COPY_DISPATCH_CONTROL_WORDS * sizeof(u32));
    const u32* const control = reinterpret_cast<const u32*>(
        static_cast<uintptr_t>(GCN_BUFFER_ADDRESS(ctl_buf_sharp.words)));
    const u32 groups = AMDGPU_COMPUTE_GROUPS(&cs_program, 0);
    const VAddr src_address = GCN_BUFFER_ADDRESS(src_buf_sharp.words);
    const VAddr dst_address = GCN_BUFFER_ADDRESS(dst_buf_sharp.words);

    // A batch at a time (copy_dispatch.h): nothing is allocated, whatever the dispatch's size
    amdgpu_copy_dispatch_batch_t batch;
    for (u32 at = 0; at < groups;) {
        at = amdgpu_copy_dispatch_take(control, at, groups, buf_stride, &batch);

        // Obtain buffers for the total source and destination ranges.
        u64 src_buf_offset = 0;
        const VideoCore::Buffer* src_buf = buffer_cache.ObtainBuffer(
            src_address + batch.src_first, batch.src_bytes, &src_buf_offset);
        u64 dst_buf_offset = 0;
        const VideoCore::Buffer* dst_buf = buffer_cache.ObtainBuffer(
            dst_address + batch.dst_first, batch.dst_bytes, &dst_buf_offset,
            VideoCore::ObtainBufferFlags::IgnoreStreamBuffer);

        // Apply found buffer base.
        for (u32 c = 0; c < batch.count; ++c) {
            batch.copies[c].src = batch.copies[c].src - batch.src_first + src_buf_offset;
            batch.copies[c].dst = batch.copies[c].dst - batch.dst_first + dst_buf_offset;
        }

        // Execute buffer copies.
        LOG_TRACE(Render_Vulkan, "HLE buffer copy: src_size = %llu, dst_size = %llu",
                  static_cast<unsigned long long>(batch.src_bytes),
                  static_cast<unsigned long long>(batch.dst_bytes));
        runtime.CopyBuffer(src_buf, dst_buf, reinterpret_cast<const VkBufferCopy*>(batch.copies),
                           batch.count);
    }

    // The written ranges, marked as the GPU's: those that touch or overlap made one, so a
    // dispatch of many copies into one stretch of memory marks it once, not once a copy.
    // Ranges with a gap between them stay apart (the gap is the CPU's).
    amdgpu_copy_dispatch_ranges_t ranges;
    amdgpu_copy_dispatch_ranges_init(&ranges);
    u64 begin;
    u64 end;
    for (u32 i = 0; i < groups; i++) {
        u64 written_begin;
        u64 written_end;
        amdgpu_copy_dispatch_written(control, i, buf_stride, dst_address, &written_begin,
                                     &written_end);
        if (amdgpu_copy_dispatch_ranges_add(&ranges, written_begin, written_end, &begin, &end)) {
            buffer_cache.MarkRegionAsGpuModified(begin, end - begin);
        }
    }
    while (amdgpu_copy_dispatch_ranges_take(&ranges, &begin, &end)) {
        buffer_cache.MarkRegionAsGpuModified(begin, end - begin);
    }

    return true;
}

bool ExecuteShaderHLE(const Shader::Info& info, const amdgpu_regs_t& regs,
                      const amdgpu_compute_regs_t& cs_program, Rasterizer& rasterizer) {
    switch (info.pgm_hash) {
    case AMDGPU_COPY_DISPATCH_HASH:
        return ExecuteCopyShaderHLE(info, cs_program, rasterizer);
    default:
        return false;
    }
}

} // namespace Vulkan
