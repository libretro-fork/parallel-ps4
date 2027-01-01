// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <stdio.h>
#include <string.h>

#include <dynamic/dylib.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "core/emulator_settings.h"
#include "video_core/renderer_vulkan/vk_instance_make.h"
#include "video_core/renderer_vulkan/vk_platform.h"

namespace Vulkan {

static VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilsCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT* callback_data, void* user_data) {
    (void)type;
    (void)user_data;
    Common::Log::Level level{};
    switch (severity) {
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT:
        level = Common::Log::Level::Error;
        break;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT:
        level = Common::Log::Level::Info;
        break;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT:
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT:
        level = Common::Log::Level::Debug;
        break;
    default:
        level = Common::Log::Level::Info;
    }

    LOG_GENERIC(Render_Vulkan, level, "%s: %s",
                callback_data->pMessageIdName ? callback_data->pMessageIdName : "<null>",
                callback_data->pMessage ? callback_data->pMessage : "<null>");

    return VK_FALSE;
}

/// Loads the Vulkan loader of the system, which the frontend's own Vulkan comes from
static PFN_vkGetInstanceProcAddr LoadVulkan() {
    static constexpr const char* names[] = {
#if defined(_WIN32)
        "vulkan-1.dll",
#elif defined(__APPLE__)
        "libvulkan.dylib",
        "libvulkan.1.dylib",
        "libMoltenVK.dylib",
#else
        "libvulkan.so",
        "libvulkan.so.1",
#endif
    };
    // Kept loaded for as long as the core is
    for (const char* name : names) {
        const dylib_t lib = dylib_load(name);
        if (lib) {
            const PFN_vkGetInstanceProcAddr get_instance_proc_addr =
                reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                    dylib_proc(lib, "vkGetInstanceProcAddr"));
            if (get_instance_proc_addr) {
                return get_instance_proc_addr;
            }
            dylib_close(lib);
        }
    }
    return nullptr;
}

VkInstance CreateInstance(bool enable_validation, bool enable_crash_diagnostic,
                          bool* out_debug_utils) {
    LOG_INFO(Render_Vulkan, "Creating vulkan instance");

    // The Vulkan the frontend's environment provides; the core brings none of its own.
    static const PFN_vkGetInstanceProcAddr get_instance_proc_addr = LoadVulkan();
    ASSERT_MSG(get_instance_proc_addr, "No Vulkan loader to be found");
    vulkan_symbol_wrapper_init(get_instance_proc_addr);
    ASSERT_MSG(vulkan_symbol_wrapper_load_global_symbols(),
               "Failed to load Vulkan's global entry points");

    // The layers and extensions that are there of those wanted, and the instance
    // (vk_instance_make.h)
    const vk_instance_fns_t fns = {
        vkEnumerateInstanceVersion,
        vkEnumerateInstanceLayerProperties,
        vkEnumerateInstanceExtensionProperties,
        vkCreateInstance,
    };
    vk_instance_wishes_t wishes{};
    wishes.api_version = TargetVulkanApiVersion;
    wishes.wants_validation = enable_validation;
    wishes.wants_crash_diagnostic = enable_crash_diagnostic;
    wishes.validates_core = emu_settings_get_vkvalidation_core_enabled();
    wishes.validates_sync = emu_settings_get_vkvalidation_sync_enabled();
    wishes.validates_gpu = emu_settings_get_vkvalidation_gpu_enabled();
    wishes.crash_path = Common::FS::GetUserPathUTF8(Common::FS::PathType::LogDir);
    vk_instance_made_t made;
    VkInstance instance = VK_NULL_HANDLE;
    const int how = vk_instance_make(&fns, &wishes, &made, &instance);
    ASSERT_MSG(how != VK_INSTANCE_NO_VERSION, "Failed to query Vulkan API version: %s",
               ResultName(made.result));
    ASSERT_MSG(how != VK_INSTANCE_TOO_OLD,
               "Vulkan %u.%u is required, but only %u.%u is supported by instance!",
               VK_VERSION_MAJOR(TargetVulkanApiVersion), VK_VERSION_MINOR(TargetVulkanApiVersion),
               VK_VERSION_MAJOR(made.api_version), VK_VERSION_MINOR(made.api_version));
    if (made.lists_unread & 1u) {
        LOG_ERROR(Render_Vulkan, "Failed to query the instance's layers");
    }
    if (made.lists_unread & 2u) {
        LOG_ERROR(Render_Vulkan, "Failed to query the instance's extensions");
    }
    for (u32 layer = 0; layer < VK_INSTANCE_LAYERS; ++layer) {
        if (made.layers_missing & (1u << layer)) {
            LOG_INFO(Render_Vulkan, "Requested layer %s is not available",
                     vk_instance_layer_name(layer));
        }
        if (made.layers_unsettable & (1u << layer)) {
            LOG_ERROR(Render_Vulkan, "Settings for layer %s not available.",
                      vk_instance_layer_name(layer));
        }
    }
    for (u32 i = 0; i < made.extension_count; ++i) {
        LOG_INFO(Render_Vulkan, "Enabled instance extension: %s", made.extensions[i]);
    }
    for (u32 i = 0; i < made.layer_count; ++i) {
        LOG_INFO(Render_Vulkan, "Enabled instance layer: %s", made.layers[i]);
    }
    ASSERT_MSG(how == VK_INSTANCE_MADE, "Failed to create instance: %s", ResultName(made.result));
    *out_debug_utils = made.has_debug_utils != 0;

    ASSERT_MSG(vulkan_symbol_wrapper_load_core_instance_symbols(instance),
               "Failed to load Vulkan's instance entry points");
    vulkan_symbol_wrapper_load_extended_symbols(instance, VK_NULL_HANDLE);
    if (*out_debug_utils) {
        // The debug utils' own, which the wrapper leaves to whoever enables them
        VULKAN_SYMBOL_WRAPPER_LOAD_INSTANCE_EXTENSION_SYMBOL(instance,
                                                             vkCreateDebugUtilsMessengerEXT);
        VULKAN_SYMBOL_WRAPPER_LOAD_INSTANCE_EXTENSION_SYMBOL(instance,
                                                             vkDestroyDebugUtilsMessengerEXT);
        VULKAN_SYMBOL_WRAPPER_LOAD_INSTANCE_EXTENSION_SYMBOL(instance,
                                                             vkSetDebugUtilsObjectNameEXT);
    }
    return instance;
}

VkDebugUtilsMessengerEXT CreateDebugCallback(VkInstance instance) {
    const VkDebugUtilsMessengerCreateInfoEXT msg_ci = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = DebugUtilsCallback,
    };
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    if (!vkCreateDebugUtilsMessengerEXT) {
        LOG_ERROR(Render_Vulkan, "No debug utils for the validation layers' messages");
        return messenger;
    }
    const VkResult result = vkCreateDebugUtilsMessengerEXT(instance, &msg_ci, nullptr, &messenger);
    ASSERT_MSG(result == VK_SUCCESS, "Failed to create debug callback: %s", ResultName(result));
    return messenger;
}

void SetObjectNameV(VkDevice device, VkObjectType type, u64 handle, const char* format,
                    va_list args) {
    if (!vkSetDebugUtilsObjectNameEXT) {
        return;
    }
    char name[256];
    vsnprintf(name, sizeof(name), format, args);
    const VkDebugUtilsObjectNameInfoEXT name_info = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        .objectType = type,
        .objectHandle = handle,
        .pObjectName = name,
    };
    const VkResult result = vkSetDebugUtilsObjectNameEXT(device, &name_info);
    if (result != VK_SUCCESS) {
        LOG_DEBUG(Render_Vulkan, "Could not set object debug name: %s", ResultName(result));
    }
}

} // namespace Vulkan
