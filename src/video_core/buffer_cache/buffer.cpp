// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <stdlib.h>

#include "common/assert.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_memory.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace VideoCore {

const char* BufferTypeName(MemoryType type) {
    switch (type) {
    case MemoryType::HostUncached:
        return "HostUncached";
    case MemoryType::HostCached:
        return "HostCached";
    case MemoryType::Stream:
        return "Stream";
    case MemoryType::DeviceLocal:
        return "DeviceLocal";
    case MemoryType::Sparse:
        return "Sparse";
    default:
        return "Invalid";
    }
}

[[nodiscard]] Vulkan::MemoryUsage MemoryUsageOf(MemoryType type) {
    switch (type) {
    case MemoryType::HostUncached:
        return Vulkan::MemoryUsage::Upload;
    case MemoryType::HostCached:
        return Vulkan::MemoryUsage::Download;
    case MemoryType::Stream:
        return Vulkan::MemoryUsage::Stream;
    case MemoryType::DeviceLocal:
    default:
        return Vulkan::MemoryUsage::DeviceLocal;
    }
}

UniqueBuffer::UniqueBuffer(VkDevice device_, Vulkan::MemoryAllocator* allocator_)
    : device{device_}, allocator{allocator_} {}

UniqueBuffer::~UniqueBuffer() {
    Destroy();
}

void UniqueBuffer::Destroy() {
    if (borrowed) {
        borrowed = false;
    } else if (allocation) {
        allocator->DestroyBuffer(buffer, allocation);
    } else if (buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(device, buffer, nullptr);
    }
    buffer = VK_NULL_HANDLE;
    allocation = nullptr;
    bda_addr = 0;
}

void UniqueBuffer::Create(VkBufferCreateInfo& buffer_ci, MemoryType mem_type) {
    const bool with_bda = (buffer_ci.usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0;
    if (mem_type != MemoryType::Sparse) {
        // A buffer with a device address gets memory of its own, as it did under VMA
        const Vulkan::MemoryUsage usage = MemoryUsageOf(mem_type);
        VkBuffer created = VK_NULL_HANDLE;
        VkResult result =
            allocator->CreateBuffer(buffer_ci, usage, with_bda, true, created, allocation);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
            LOG_WARNING(Render_Vulkan, "Allocating buffer of size %" PRIu64 " bytes over budget.",
                        buffer_ci.size);
            result =
                allocator->CreateBuffer(buffer_ci, usage, with_bda, false, created, allocation);
        }
        ASSERT_MSG(result == VK_SUCCESS, "Failed allocating buffer with error %s",
                   Vulkan::ResultName(result));
        buffer = created;
    } else {
        // The libretro core's Buffer sets the flags itself where the device has no sparse
        // residency
        if (!(buffer_ci.flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT)) {
            buffer_ci.flags |=
                VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
        }
        const VkResult result = vkCreateBuffer(device, &buffer_ci, nullptr, &buffer);
        ASSERT_MSG(result == VK_SUCCESS, "Failed to create sparse buffer: %s",
                   Vulkan::ResultName(result));
    }

    if (with_bda) {
        VkBufferDeviceAddressInfo bda_info{};
        bda_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        bda_info.buffer = buffer;
        bda_addr = vkGetBufferDeviceAddress(device, &bda_info);
        ASSERT_MSG(bda_addr != 0, "Failed to get buffer device address");
    }
}

Buffer::Buffer(const Vulkan::Instance& instance, VAddr cpu_addr_, u64 size_bytes_,
               MemoryType mem_type_, const char* debug_name)
    : cpu_addr{cpu_addr_}, size_bytes{size_bytes_}, mem_type{mem_type_},
      buffer{instance.GetDevice(), instance.GetAllocator()} {

    VkBufferCreateInfo buffer_ci{};
    buffer_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_ci.size = size_bytes;
    buffer_ci.usage = AllFlags;
    buffer_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    // A device without sparse buffers (Intel Gen9 under Mesa) gets arenas fully backed by
    // memory of their own, made when the buffer cache first needs them
    if (mem_type == MemoryType::Sparse && !instance.IsSparseBindingSupported()) {
        mem_type = MemoryType::DeviceLocal;
    }
    if (mem_type == MemoryType::Sparse && !instance.IsSparseResidencyBufferSupported()) {
        buffer_ci.flags |= VK_BUFFER_CREATE_SPARSE_BINDING_BIT;
    }
    buffer.Create(buffer_ci, mem_type);

    const VkDevice device = instance.GetDevice();
    if (debug_name && debug_name[0]) {
        Vulkan::SetObjectName(device, Handle(), "%s", debug_name);
    } else {
        Vulkan::SetObjectName(device, Handle(), "Buffer 0x%" PRIxPTR ":0x%zx", cpu_addr,
                              size_bytes);
    }

    if (mem_type != MemoryType::Sparse) {
        // Lent by the heap: the block's one mapping, at this buffer's offset
        if (buffer.allocation->mapped) {
            mapped_data = static_cast<u8*>(buffer.allocation->mapped);
        }
        is_coherent = buffer.allocation->flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }
}

Buffer::Buffer(const Vulkan::Instance& instance, VkBuffer handle, u64 size_bytes_,
               const char* debug_name)
    : size_bytes{size_bytes_}, buffer{instance.GetDevice(), instance.GetAllocator()} {
    buffer.buffer = handle;
    buffer.borrowed = true;
    Vulkan::SetObjectName(instance.GetDevice(), Handle(), "%s", debug_name);
}

void Buffer::Flush(u64 offset, u64 size) {
    if (!mapped_data || is_coherent) {
        return;
    }
    buffer.allocator->Flush(buffer.allocation, offset, size);
}

void Buffer::Invalidate(u64 offset, u64 size) {
    if (!mapped_data || is_coherent) {
        return;
    }
    buffer.allocator->Invalidate(buffer.allocation, offset, size);
}

StreamBuffer::StreamBuffer(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler_,
                           MemoryType mem_type, u64 size_bytes)
    : Buffer{instance, 0, size_bytes, mem_type}, scheduler{scheduler_} {
    // Mapped memory that is not coherent is flushed by whole atoms
    const bool made = stream_ring_init(
        &ring, size_bytes, mapped_data && !is_coherent ? instance.NonCoherentAtomSize() : 0);
    ASSERT_MSG(made, "Out of memory making a stream buffer's watches");
    Vulkan::SetObjectName(instance.GetDevice(), Handle(), "StreamBuffer(%s):0x%" PRIx64,
                          BufferTypeName(mem_type), size_bytes);
}

StreamBuffer::~StreamBuffer() {
    stream_ring_free(&ring);
}

bool StreamBuffer::PrepareMap(u64 size, u64 alignment, bool allow_wait) {
    if (!stream_ring_begin(&ring, size, alignment)) {
        return false;
    }
    // What the GPU may still read where the region is to go, oldest first
    u64 tick = 0;
    while (stream_ring_blocked(&ring, &tick)) {
        if (!scheduler.IsFree(tick) && !allow_wait) {
            return false;
        }
        scheduler.Wait(tick);
        stream_ring_passed(&ring);
    }
    return true;
}

u8* StreamBuffer::Map(u64 size, u64* out_offset, u64 alignment, bool allow_wait) {
    if (!PrepareMap(size, alignment, allow_wait)) {
        *out_offset = 0;
        return nullptr;
    }
    *out_offset = ring.offset;
    return mapped_data ? mapped_data + ring.offset : nullptr;
}

void StreamBuffer::Commit() {
    if (mem_type == MemoryType::HostCached) {
        Invalidate(ring.offset, ring.mapped_size);
    } else {
        Flush(ring.offset, ring.mapped_size);
    }
    AdvanceAndWatch();
}

bool StreamBuffer::Reserve(u64 size, u64* out_offset, u64 alignment, bool allow_wait) {
    if (!PrepareMap(size, alignment, allow_wait)) {
        return false;
    }
    *out_offset = ring.offset;
    AdvanceAndWatch();
    return true;
}

void StreamBuffer::AdvanceAndWatch() {
    const bool watched = stream_ring_advance(&ring, scheduler.CurrentTick());
    ASSERT_MSG(watched, "Out of memory growing a stream buffer's watches");
}

} // namespace VideoCore
