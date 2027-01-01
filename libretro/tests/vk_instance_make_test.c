/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Making the Vulkan instance (video_core/renderer_vulkan/vk_instance_make.h)
 * with a loader made up for it. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_instance_make.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("vk_instance_make_test: line %d: %s\n", __LINE__, #what);                       \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* The made-up loader */
static uint32_t loader_version;
static VkResult loader_version_result;
static const char* loader_layers[4];
static uint32_t loader_layer_count;
static VkResult loader_layers_result;
static const char* loader_exts[4];
static uint32_t loader_ext_count;
static VkResult loader_exts_result;
/* The layers whose own list has the settings extension, by name */
static const char* settable_layers[2];
static VkResult loader_create_result;
static int loader_instance;

/* What it was asked to make */
static uint32_t asked_creates;
static uint32_t asked_api;
static uint32_t asked_layer_count;
static const char* asked_layers[4];
static uint32_t asked_ext_count;
static const char* asked_exts[4];
static uint32_t asked_setting_count;
static VkBool32 asked_core, asked_sync, asked_submit_sync, asked_gpu, asked_barriers;
static const char* asked_path;

static VkResult VKAPI_CALL loader_get_version(uint32_t* version) {
    *version = loader_version;
    return loader_version_result;
}

static VkResult VKAPI_CALL loader_get_layers(uint32_t* count, VkLayerProperties* out) {
    uint32_t i;

    if (loader_layers_result != VK_SUCCESS) {
        return loader_layers_result;
    }
    if (!out) {
        *count = loader_layer_count;
        return VK_SUCCESS;
    }
    CHECK(*count == loader_layer_count);
    for (i = 0; i < loader_layer_count; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        strcpy(out[i].layerName, loader_layers[i]);
    }
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL loader_get_exts(const char* layer, uint32_t* count,
                                           VkExtensionProperties* out) {
    int is_settable = 0;
    uint32_t have;
    uint32_t i;

    if (!layer && loader_exts_result != VK_SUCCESS) {
        return loader_exts_result;
    }
    for (i = 0; layer && i < 2; i++) {
        is_settable |= settable_layers[i] && strcmp(settable_layers[i], layer) == 0;
    }
    have = layer ? (is_settable ? 2u : 1u) : loader_ext_count;
    if (!out) {
        *count = have;
        return VK_SUCCESS;
    }
    CHECK(*count == have);
    for (i = 0; i < have; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        if (!layer) {
            strcpy(out[i].extensionName, loader_exts[i]);
        } else {
            strcpy(out[i].extensionName, i == 0 ? "VK_EXT_tooling_info" : "VK_EXT_layer_settings");
        }
    }
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL loader_create(const VkInstanceCreateInfo* info,
                                         const VkAllocationCallbacks* allocator,
                                         VkInstance* instance) {
    const VkLayerSettingsCreateInfoEXT* const settings =
        (const VkLayerSettingsCreateInfoEXT*)info->pNext;
    uint32_t i;

    asked_creates++;
    CHECK(allocator == 0);
    CHECK(info->sType == VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    CHECK(info->pApplicationInfo->sType == VK_STRUCTURE_TYPE_APPLICATION_INFO);
    CHECK(strcmp(info->pApplicationInfo->pApplicationName, "shadPS4") == 0);
    asked_api = info->pApplicationInfo->apiVersion;
    asked_layer_count = info->enabledLayerCount;
    for (i = 0; i < asked_layer_count && i < 4; i++) {
        asked_layers[i] = info->ppEnabledLayerNames[i];
    }
    asked_ext_count = info->enabledExtensionCount;
    for (i = 0; i < asked_ext_count && i < 4; i++) {
        asked_exts[i] = info->ppEnabledExtensionNames[i];
    }
    CHECK(settings && settings->sType == VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT);
    CHECK(settings->pNext == 0);
    asked_setting_count = settings->settingCount;
    for (i = 0; i < settings->settingCount; i++) {
        const VkLayerSettingEXT* const setting = &settings->pSettings[i];
        const int is_validation = strcmp(setting->pLayerName, "VK_LAYER_KHRONOS_validation") == 0;

        CHECK(setting->valueCount == 1);
        CHECK(is_validation || strcmp(setting->pLayerName, "lunarg_crash_diagnostic") == 0);
        if (setting->type == VK_LAYER_SETTING_TYPE_STRING_EXT) {
            CHECK(strcmp(setting->pSettingName, "output_path") == 0);
            asked_path = *(const char* const*)setting->pValues;
        } else {
            const VkBool32 value = *(const VkBool32*)setting->pValues;

            CHECK(setting->type == VK_LAYER_SETTING_TYPE_BOOL32_EXT);
            if (strcmp(setting->pSettingName, "validate_core") == 0) {
                asked_core = value;
            } else if (strcmp(setting->pSettingName, "validate_sync") == 0) {
                asked_sync = value;
            } else if (strcmp(setting->pSettingName, "syncval_submit_time_validation") == 0) {
                asked_submit_sync = value;
            } else if (strcmp(setting->pSettingName, "gpuav_enable") == 0) {
                asked_gpu = value;
            } else if (strcmp(setting->pSettingName, "sync_after_commands") == 0) {
                asked_barriers = value;
            } else {
                CHECK(strncmp(setting->pSettingName, "gpuav_", 6) == 0);
            }
        }
    }
    if (loader_create_result == VK_SUCCESS) {
        *instance = (VkInstance)&loader_instance;
    }
    return loader_create_result;
}

static void loader_is_plain(void) {
    loader_version = VK_API_VERSION_1_4;
    loader_version_result = VK_SUCCESS;
    loader_layers[0] = "VK_LAYER_MESA_device_select";
    loader_layers[1] = "VK_LAYER_LUNARG_crash_diagnostic";
    loader_layers[2] = "VK_LAYER_KHRONOS_validation";
    loader_layer_count = 3;
    loader_layers_result = VK_SUCCESS;
    loader_exts[0] = "VK_KHR_surface";
    loader_exts[1] = "VK_EXT_debug_utils";
    loader_ext_count = 2;
    loader_exts_result = VK_SUCCESS;
    settable_layers[0] = "VK_LAYER_KHRONOS_validation";
    settable_layers[1] = "VK_LAYER_LUNARG_crash_diagnostic";
    loader_create_result = VK_SUCCESS;
    asked_creates = 0;
}

int main(void) {
    vk_instance_fns_t fns;
    vk_instance_wishes_t wishes;
    vk_instance_made_t made;
    VkInstance instance = 0;

    fns.version = loader_get_version;
    fns.layers = loader_get_layers;
    fns.extensions = loader_get_exts;
    fns.create = loader_create;
    memset(&wishes, 0, sizeof(wishes));
    wishes.api_version = VK_API_VERSION_1_3;
    wishes.crash_path = "/logs";

    /* Nothing asked for: no layer, the debug utils, and the loader's version */
    loader_is_plain();
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(instance == (VkInstance)&loader_instance);
    CHECK(made.api_version == VK_API_VERSION_1_4 && asked_api == VK_API_VERSION_1_4);
    CHECK(made.layer_count == 0 && asked_layer_count == 0);
    CHECK(made.extension_count == 1 && asked_ext_count == 1 && made.has_debug_utils);
    CHECK(strcmp(asked_exts[0], "VK_EXT_debug_utils") == 0);
    CHECK(made.layers_missing == 0 && made.layers_unsettable == 0 && made.lists_unread == 0);
    CHECK(asked_setting_count == 12);
    CHECK(asked_core == VK_FALSE && asked_sync == VK_FALSE && asked_gpu == VK_FALSE);
    CHECK(asked_barriers == VK_TRUE);
    CHECK(strcmp(asked_path, "/logs") == 0);

    /* Both layers, in the order asked for, with their settings */
    wishes.wants_validation = 1;
    wishes.wants_crash_diagnostic = 1;
    wishes.validates_core = 1;
    wishes.validates_sync = 7;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(made.layer_count == 2 && asked_layer_count == 2);
    CHECK(strcmp(asked_layers[0], "VK_LAYER_KHRONOS_validation") == 0);
    CHECK(strcmp(asked_layers[1], "VK_LAYER_LUNARG_crash_diagnostic") == 0);
    CHECK(made.extension_count == 2 && asked_ext_count == 2);
    CHECK(strcmp(asked_exts[1], "VK_EXT_layer_settings") == 0);
    CHECK(asked_core == VK_TRUE && asked_sync == VK_TRUE && asked_submit_sync == VK_TRUE);
    CHECK(asked_gpu == VK_FALSE);
    wishes.validates_gpu = 1;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(asked_gpu == VK_TRUE);

    /* A layer that is not there is left out and said; the other stays */
    loader_layer_count = 2;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(made.layer_count == 1 && asked_layer_count == 1);
    CHECK(strcmp(asked_layers[0], "VK_LAYER_LUNARG_crash_diagnostic") == 0);
    CHECK(made.layers_missing == 1u << VK_INSTANCE_LAYER_VALIDATION);
    CHECK(made.extension_count == 2);
    loader_layer_count = 3;
    /* A layer without settings: said; the extension is enabled for the one that has them */
    settable_layers[1] = 0;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(made.layer_count == 2 && made.extension_count == 2);
    CHECK(made.layers_unsettable == 1u << VK_INSTANCE_LAYER_CRASH_DIAGNOSTIC);
    settable_layers[0] = 0;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(made.layer_count == 2 && made.extension_count == 1 && asked_ext_count == 1);
    CHECK(made.layers_unsettable == 3u);
    /* A layer not asked for is not asked about */
    wishes.wants_crash_diagnostic = 0;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(made.layer_count == 1 && made.layers_unsettable == 1u);
    wishes.wants_crash_diagnostic = 1;

    /* Lists that cannot be read: nothing of them, and the instance is still made */
    loader_is_plain();
    loader_layers_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(made.layer_count == 0 && asked_layer_count == 0 && (made.lists_unread & 1u));
    CHECK(made.extension_count == 1);
    loader_is_plain();
    loader_exts_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(!made.has_debug_utils && (made.lists_unread & 2u));
    CHECK(made.layer_count == 2 && made.extension_count == 1);
    CHECK(strcmp(made.extensions[0], "VK_EXT_layer_settings") == 0);
    /* A loader without the debug utils */
    loader_is_plain();
    loader_ext_count = 1;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(!made.has_debug_utils && made.lists_unread == 0 && made.extension_count == 1);

    /* The version: too old, not said, and a loader of 1.0 that has no way to say it */
    loader_is_plain();
    loader_version = VK_API_VERSION_1_2;
    instance = 0;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_TOO_OLD);
    CHECK(made.api_version == VK_API_VERSION_1_2 && asked_creates == 0 && instance == 0);
    loader_version = VK_API_VERSION_1_4;
    loader_version_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_NO_VERSION);
    CHECK(made.result == VK_ERROR_OUT_OF_HOST_MEMORY && asked_creates == 0);
    loader_version_result = VK_SUCCESS;
    fns.version = 0;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_TOO_OLD);
    CHECK(made.api_version == VK_API_VERSION_1_0);
    wishes.api_version = VK_API_VERSION_1_0;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_MADE);
    CHECK(asked_api == VK_API_VERSION_1_0);
    fns.version = loader_get_version;
    wishes.api_version = VK_API_VERSION_1_3;

    /* A loader that refuses */
    loader_is_plain();
    loader_create_result = VK_ERROR_INCOMPATIBLE_DRIVER;
    instance = 0;
    CHECK(vk_instance_make(&fns, &wishes, &made, &instance) == VK_INSTANCE_REFUSED);
    CHECK(made.result == VK_ERROR_INCOMPATIBLE_DRIVER && instance == 0 && asked_creates == 1);

    CHECK(strcmp(vk_instance_layer_name(VK_INSTANCE_LAYER_VALIDATION),
                 "VK_LAYER_KHRONOS_validation") == 0);
    CHECK(vk_instance_layer_name(VK_INSTANCE_LAYERS) == 0);
    CHECK(strcmp(vk_instance_ext_name(VK_INSTANCE_EXT_LAYER_SETTINGS), "VK_EXT_layer_settings") ==
          0);
    CHECK(vk_instance_ext_name(VK_INSTANCE_EXTS) == 0);

    if (failures) {
        printf("vk_instance_make_test: %d did not pass\n", failures);
        return 1;
    }
    printf("vk_instance_make_test: all passed\n");
    return 0;
}
