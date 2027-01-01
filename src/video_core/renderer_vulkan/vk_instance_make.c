/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_instance_make.h"

static const char* const instance_layer_names[VK_INSTANCE_LAYERS] = {
    "VK_LAYER_KHRONOS_validation",
    "VK_LAYER_LUNARG_crash_diagnostic",
};

static const char* const instance_ext_names[VK_INSTANCE_EXTS] = {
    "VK_EXT_debug_utils",
    "VK_EXT_layer_settings",
};

/* What the crash diagnostic layer's settings call it */
#define INSTANCE_CRASH_SETTINGS "lunarg_crash_diagnostic"

const char* vk_instance_layer_name(uint32_t layer) {
    return layer < VK_INSTANCE_LAYERS ? instance_layer_names[layer] : 0;
}

const char* vk_instance_ext_name(uint32_t extension) {
    return extension < VK_INSTANCE_EXTS ? instance_ext_names[extension] : 0;
}

/* Whether the loader has layer @name: 1, 0, or -1 when the list cannot be read */
static int instance_has_layer(const vk_instance_fns_t* fns, const char* name) {
    VkLayerProperties* list;
    uint32_t count = 0;
    uint32_t i;
    int has = 0;

    if (fns->layers(&count, 0) != VK_SUCCESS || count == 0) {
        return -1;
    }
    list = (VkLayerProperties*)malloc(count * sizeof(*list));
    if (!list) {
        return -1;
    }
    if (fns->layers(&count, list) != VK_SUCCESS) {
        free(list);
        return -1;
    }
    for (i = 0; i < count && !has; i++) {
        has = strcmp(list[i].layerName, name) == 0;
    }
    free(list);
    return has;
}

/* Whether @layer, or the loader for a null one, has extension @name: 1, 0, or
 * -1 when the list cannot be read */
static int instance_has_ext(const vk_instance_fns_t* fns, const char* layer, const char* name) {
    VkExtensionProperties* list;
    uint32_t count = 0;
    uint32_t i;
    int has = 0;

    if (fns->extensions(layer, &count, 0) != VK_SUCCESS || count == 0) {
        return -1;
    }
    list = (VkExtensionProperties*)malloc(count * sizeof(*list));
    if (!list) {
        return -1;
    }
    if (fns->extensions(layer, &count, list) != VK_SUCCESS) {
        free(list);
        return -1;
    }
    for (i = 0; i < count && !has; i++) {
        has = strcmp(list[i].extensionName, name) == 0;
    }
    free(list);
    return has;
}

#define INSTANCE_SETTINGS 12

static void instance_setting(VkLayerSettingEXT* setting, const char* layer, const char* name,
                             VkLayerSettingTypeEXT type, const void* value) {
    setting->pLayerName = layer;
    setting->pSettingName = name;
    setting->type = type;
    setting->valueCount = 1;
    setting->pValues = value;
}

int vk_instance_make(const vk_instance_fns_t* fns, const vk_instance_wishes_t* wishes,
                     vk_instance_made_t* made, VkInstance* instance) {
    const char* const validation = instance_layer_names[VK_INSTANCE_LAYER_VALIDATION];
    VkLayerSettingEXT settings[INSTANCE_SETTINGS];
    VkLayerSettingsCreateInfoEXT settings_info;
    VkApplicationInfo application;
    VkInstanceCreateInfo info;
    VkBool32 validates_core = wishes->validates_core ? VK_TRUE : VK_FALSE;
    VkBool32 validates_sync = wishes->validates_sync ? VK_TRUE : VK_FALSE;
    VkBool32 validates_gpu = wishes->validates_gpu ? VK_TRUE : VK_FALSE;
    VkBool32 forces_barriers = VK_TRUE;
    const char* crash_path = wishes->crash_path;
    uint32_t layer;
    int has_settings = 0;
    int has;

    memset(made, 0, sizeof(*made));
    made->api_version = VK_API_VERSION_1_0;
    if (fns->version) {
        made->result = fns->version(&made->api_version);
        if (made->result != VK_SUCCESS) {
            return VK_INSTANCE_NO_VERSION;
        }
    }
    if (made->api_version < wishes->api_version) {
        return VK_INSTANCE_TOO_OLD;
    }

    for (layer = 0; layer < VK_INSTANCE_LAYERS; layer++) {
        if (!(layer == VK_INSTANCE_LAYER_VALIDATION ? wishes->wants_validation
                                                    : wishes->wants_crash_diagnostic)) {
            continue;
        }
        has = instance_has_layer(fns, instance_layer_names[layer]);
        if (has < 0) {
            /* None of them, then */
            made->lists_unread |= 1u;
            made->layer_count = 0;
            break;
        }
        if (has) {
            made->layers[made->layer_count++] = instance_layer_names[layer];
        } else {
            made->layers_missing |= 1u << layer;
        }
    }

    has = instance_has_ext(fns, 0, instance_ext_names[VK_INSTANCE_EXT_DEBUG_UTILS]);
    if (has < 0) {
        made->lists_unread |= 2u;
    } else if (has) {
        made->extensions[made->extension_count++] = instance_ext_names[VK_INSTANCE_EXT_DEBUG_UTILS];
        made->has_debug_utils = 1;
    }
    /* The settings, where a layer that is enabled takes them */
    for (layer = 0; layer < VK_INSTANCE_LAYERS; layer++) {
        uint32_t i;
        int is_enabled = 0;

        for (i = 0; i < made->layer_count; i++) {
            is_enabled |= made->layers[i] == instance_layer_names[layer];
        }
        if (!is_enabled) {
            continue;
        }
        if (instance_has_ext(fns, instance_layer_names[layer],
                             instance_ext_names[VK_INSTANCE_EXT_LAYER_SETTINGS]) > 0) {
            has_settings = 1;
        } else {
            made->layers_unsettable |= 1u << layer;
        }
    }
    if (has_settings) {
        made->extensions[made->extension_count++] =
            instance_ext_names[VK_INSTANCE_EXT_LAYER_SETTINGS];
    }

    instance_setting(&settings[0], validation, "validate_core", VK_LAYER_SETTING_TYPE_BOOL32_EXT,
                     &validates_core);
    instance_setting(&settings[1], validation, "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT,
                     &validates_sync);
    instance_setting(&settings[2], validation, "syncval_submit_time_validation",
                     VK_LAYER_SETTING_TYPE_BOOL32_EXT, &validates_sync);
    instance_setting(&settings[3], validation, "gpuav_enable", VK_LAYER_SETTING_TYPE_BOOL32_EXT,
                     &validates_gpu);
    instance_setting(&settings[4], validation, "gpuav_descriptor_checks",
                     VK_LAYER_SETTING_TYPE_BOOL32_EXT, &validates_gpu);
    instance_setting(&settings[5], validation, "gpuav_buffers_validation",
                     VK_LAYER_SETTING_TYPE_BOOL32_EXT, &validates_gpu);
    instance_setting(&settings[6], validation, "gpuav_indirect_draws_buffers",
                     VK_LAYER_SETTING_TYPE_BOOL32_EXT, &validates_gpu);
    instance_setting(&settings[7], validation, "gpuav_indirect_dispatches_buffers",
                     VK_LAYER_SETTING_TYPE_BOOL32_EXT, &validates_gpu);
    instance_setting(&settings[8], validation, "gpuav_indirect_trace_rays_buffers",
                     VK_LAYER_SETTING_TYPE_BOOL32_EXT, &validates_gpu);
    instance_setting(&settings[9], validation, "gpuav_buffer_copies",
                     VK_LAYER_SETTING_TYPE_BOOL32_EXT, &validates_gpu);
    instance_setting(&settings[10], INSTANCE_CRASH_SETTINGS, "output_path",
                     VK_LAYER_SETTING_TYPE_STRING_EXT, &crash_path);
    instance_setting(&settings[11], INSTANCE_CRASH_SETTINGS, "sync_after_commands",
                     VK_LAYER_SETTING_TYPE_BOOL32_EXT, &forces_barriers);

    memset(&settings_info, 0, sizeof(settings_info));
    settings_info.sType = VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT;
    settings_info.settingCount = INSTANCE_SETTINGS;
    settings_info.pSettings = settings;
    memset(&application, 0, sizeof(application));
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pApplicationName = "shadPS4";
    application.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    application.pEngineName = "shadPS4 Vulkan";
    application.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    application.apiVersion = made->api_version;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pNext = &settings_info;
    info.pApplicationInfo = &application;
    info.enabledLayerCount = made->layer_count;
    info.ppEnabledLayerNames = made->layers;
    info.enabledExtensionCount = made->extension_count;
    info.ppEnabledExtensionNames = made->extensions;
    made->result = fns->create(&info, 0, instance);
    return made->result == VK_SUCCESS ? VK_INSTANCE_MADE : VK_INSTANCE_REFUSED;
}
