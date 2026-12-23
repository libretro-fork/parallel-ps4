// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The handle to an image's memory that the core is sent, in the emulator's process (see
// gpu_frames.h). A file of its own, as on Windows it takes Vulkan's Win32 declarations and so
// windows.h, which the renderer's files do without.

#include <cstdint>

#if defined(_WIN32)
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#if defined(__linux__)
#include <unistd.h>
#endif

#include "libretro_bridge.h"

namespace Libretro {

bool ExportImageMemory(void* device, std::uint64_t memory, void* get_device_proc_addr,
                       std::uint64_t& handle) {
    const auto get_device_function = reinterpret_cast<PFN_vkGetDeviceProcAddr>(get_device_proc_addr);
    const VkDevice vk_device = static_cast<VkDevice>(device);
    const VkDeviceMemory vk_memory = reinterpret_cast<VkDeviceMemory>(memory);
    if (!get_device_function) {
        return false;
    }
#if defined(_WIN32)
    const auto get_handle = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
        get_device_function(vk_device, "vkGetMemoryWin32HandleKHR"));
    VkMemoryGetWin32HandleInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    info.memory = vk_memory;
    info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    HANDLE exported = nullptr;
    if (!get_handle || get_handle(vk_device, &info, &exported) != VK_SUCCESS || !exported) {
        return false;
    }
    handle = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(exported));
    return true;
#elif defined(__linux__)
    const auto get_fd = reinterpret_cast<PFN_vkGetMemoryFdKHR>(
        get_device_function(vk_device, "vkGetMemoryFdKHR"));
    VkMemoryGetFdInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
    info.memory = vk_memory;
    info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    int fd = -1;
    if (!get_fd || get_fd(vk_device, &info, &fd) != VK_SUCCESS || fd < 0) {
        return false;
    }
    handle = static_cast<std::uint64_t>(fd);
    return true;
#else
    (void)vk_device;
    (void)vk_memory;
    (void)handle;
    return false;
#endif
}

bool ImportDirect3D12Image(void* device, std::uint64_t image, std::uint64_t handle,
                           void* get_device_proc_addr, std::uint64_t* memory) {
#if defined(_WIN32)
    const auto get = reinterpret_cast<PFN_vkGetDeviceProcAddr>(get_device_proc_addr);
    const VkDevice vk_device = static_cast<VkDevice>(device);
    const VkImage vk_image = reinterpret_cast<VkImage>(image);
    const HANDLE nt_handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(handle));
    if (!get) {
        return false;
    }
    const auto handle_properties = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(
        get(vk_device, "vkGetMemoryWin32HandlePropertiesKHR"));
    const auto image_requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
        get(vk_device, "vkGetImageMemoryRequirements"));
    const auto allocate =
        reinterpret_cast<PFN_vkAllocateMemory>(get(vk_device, "vkAllocateMemory"));
    const auto release = reinterpret_cast<PFN_vkFreeMemory>(get(vk_device, "vkFreeMemory"));
    const auto bind =
        reinterpret_cast<PFN_vkBindImageMemory>(get(vk_device, "vkBindImageMemory"));
    if (!handle_properties || !image_requirements || !allocate || !release || !bind) {
        return false;
    }
    VkMemoryWin32HandlePropertiesKHR properties{};
    properties.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR;
    if (handle_properties(vk_device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, nt_handle,
                          &properties) != VK_SUCCESS) {
        return false;
    }
    VkMemoryRequirements requirements{};
    image_requirements(vk_device, vk_image, &requirements);
    const std::uint32_t types = properties.memoryTypeBits & requirements.memoryTypeBits;
    if (types == 0) {
        return false;
    }
    std::uint32_t type = 0;
    while ((types & (1u << type)) == 0) {
        ++type;
    }
    // An image of Direct3D 12's is the whole of its memory
    VkMemoryDedicatedAllocateInfo dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.image = vk_image;
    VkImportMemoryWin32HandleInfoKHR import{};
    import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    import.pNext = &dedicated;
    import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    import.handle = nt_handle;
    VkMemoryAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.pNext = &import;
    info.allocationSize = requirements.size;
    info.memoryTypeIndex = type;
    VkDeviceMemory imported = VK_NULL_HANDLE;
    if (allocate(vk_device, &info, nullptr, &imported) != VK_SUCCESS) {
        return false;
    }
    if (bind(vk_device, vk_image, imported, 0) != VK_SUCCESS) {
        release(vk_device, imported, nullptr);
        return false;
    }
    *memory = reinterpret_cast<std::uint64_t>(imported);
    return true;
#else
    (void)device;
    (void)image;
    (void)handle;
    (void)get_device_proc_addr;
    (void)memory;
    return false;
#endif
}

void CloseImageMemory(std::uint64_t handle) {
#if defined(_WIN32)
    CloseHandle(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(handle)));
#elif defined(__linux__)
    close(static_cast<int>(handle));
#else
    (void)handle;
#endif
}

} // namespace Libretro
