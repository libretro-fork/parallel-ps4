/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_INSTANCE_MAKE_H
#define VK_INSTANCE_MAKE_H

/* Making the Vulkan instance: the version the loader has, the layers asked
 * for that are there (validation, crash diagnostics), the debug utils and the
 * layers' settings, and the instance itself. No surface: the frontend
 * presents the picture. Vulkan's functions come from the caller. */

#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* @version is null for a loader of Vulkan 1.0, which has none */
typedef struct vk_instance_fns {
    PFN_vkEnumerateInstanceVersion version;
    PFN_vkEnumerateInstanceLayerProperties layers;
    PFN_vkEnumerateInstanceExtensionProperties extensions;
    PFN_vkCreateInstance create;
} vk_instance_fns_t;

typedef struct vk_instance_wishes {
    /* The Vulkan version that has to be there */
    uint32_t api_version;
    int wants_validation;
    int wants_crash_diagnostic;
    /* What the validation layer is to check */
    int validates_core;
    int validates_sync;
    int validates_gpu;
    /* Where the crash diagnostic layer writes */
    const char* crash_path;
} vk_instance_wishes_t;

/* What can be asked for */
#define VK_INSTANCE_LAYER_VALIDATION 0
#define VK_INSTANCE_LAYER_CRASH_DIAGNOSTIC 1
#define VK_INSTANCE_LAYERS 2
#define VK_INSTANCE_EXT_DEBUG_UTILS 0
#define VK_INSTANCE_EXT_LAYER_SETTINGS 1
#define VK_INSTANCE_EXTS 2

/* How the making went */
#define VK_INSTANCE_MADE 0
#define VK_INSTANCE_NO_VERSION 1 /* the loader would not say its version: @result */
#define VK_INSTANCE_TOO_OLD 2    /* it has less than the version wanted: @api_version */
#define VK_INSTANCE_REFUSED 3    /* the instance was not made: @result */

typedef struct vk_instance_made {
    /* The loader's version, which the instance is made for */
    uint32_t api_version;
    VkResult result;
    /* What it is made with, in the order asked for */
    const char* layers[VK_INSTANCE_LAYERS];
    uint32_t layer_count;
    const char* extensions[VK_INSTANCE_EXTS];
    uint32_t extension_count;
    int has_debug_utils;
    /* Bits, at 1 << VK_INSTANCE_LAYER_*: the layers asked for that are not there, and the
     * ones of them that are there without settings to give them */
    uint32_t layers_missing;
    uint32_t layers_unsettable;
    /* The lists that could not be read: bit 0 the layers, bit 1 the loader's extensions */
    uint32_t lists_unread;
} vk_instance_made_t;

/* The name of layer @layer, and of extension @extension */
const char* vk_instance_layer_name(uint32_t layer);
const char* vk_instance_ext_name(uint32_t extension);

/* Makes the instance into *@instance as @wishes has it, and says in @made
 * what with. Returns VK_INSTANCE_MADE or what went wrong. */
int vk_instance_make(const vk_instance_fns_t* fns, const vk_instance_wishes_t* wishes,
                     vk_instance_made_t* made, VkInstance* instance);

#ifdef __cplusplus
}
#endif

#endif /* VK_INSTANCE_MAKE_H */
