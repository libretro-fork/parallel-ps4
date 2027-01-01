/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_DEVICE_MAKE_H
#define VK_DEVICE_MAKE_H

/* What a device is made with: the extensions that are enabled of those it
 * has, in one table, and the features that are enabled of those it says it
 * has, each extension's features linked only where the extension is. Then
 * the asking and the making themselves, through the functions the caller
 * hands over (vk_device_fns_t), so that a test can do both with a device of
 * its own. */

#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The extensions, in the order they are enabled */
enum {
    VK_DEVICE_EXT_SWAPCHAIN = 0,
    VK_DEVICE_EXT_PUSH_DESCRIPTOR,
    VK_DEVICE_EXT_VERTEX_ATTRIBUTE_DIVISOR,
    VK_DEVICE_EXT_ROBUSTNESS_2,
    /* (the ones before this one have to be there) */
    VK_DEVICE_EXT_MAINTENANCE_5,
    VK_DEVICE_EXT_MAINTENANCE_6,
    VK_DEVICE_EXT_MAINTENANCE_8,
    VK_DEVICE_EXT_FEEDBACK_LOOP_LAYOUT,
    VK_DEVICE_EXT_FEEDBACK_LOOP_DYNAMIC_STATE,
    VK_DEVICE_EXT_DEPTH_RANGE_UNRESTRICTED,
    VK_DEVICE_EXT_DYNAMIC_STATE_3,
    VK_DEVICE_EXT_CUSTOM_BORDER_COLOR,
    VK_DEVICE_EXT_DEPTH_CLIP_CONTROL,
    VK_DEVICE_EXT_DEPTH_CLIP_ENABLE,
    VK_DEVICE_EXT_VERTEX_INPUT_DYNAMIC_STATE,
    VK_DEVICE_EXT_LIST_RESTART,
    VK_DEVICE_EXT_AMD_EXPLICIT_VERTEX_PARAMETER,
    VK_DEVICE_EXT_FRAGMENT_SHADER_BARYCENTRIC,
    VK_DEVICE_EXT_PROVOKING_VERTEX,
    VK_DEVICE_EXT_SHADER_STENCIL_EXPORT,
    VK_DEVICE_EXT_AMD_IMAGE_LOAD_STORE_LOD,
    VK_DEVICE_EXT_AMD_GCN_SHADER,
    VK_DEVICE_EXT_AMD_TRINARY_MINMAX,
    VK_DEVICE_EXT_NV_FRAMEBUFFER_MIXED_SAMPLES,
    VK_DEVICE_EXT_SAMPLE_LOCATIONS,
    VK_DEVICE_EXT_AMD_MIXED_ATTACHMENT_SAMPLES,
    VK_DEVICE_EXT_SHADER_ATOMIC_FLOAT,
    VK_DEVICE_EXT_SHADER_ATOMIC_FLOAT_2,
    VK_DEVICE_EXT_WORKGROUP_MEMORY_EXPLICIT_LAYOUT,
    VK_DEVICE_EXT_IMAGE_2D_VIEW_OF_3D,
    VK_DEVICE_EXT_IMAGE_VIEW_MIN_LOD,
    VK_DEVICE_EXT_MEMORY_BUDGET,
    VK_DEVICE_EXT_DEVICE_FAULT,
    VK_DEVICE_EXT_NV_DEVICE_CHECKPOINTS,
    /* Memory another device or program can open: by file descriptor on Linux,
     * by NT handle on Windows, and not at all elsewhere */
    VK_DEVICE_EXT_EXTERNAL_MEMORY_EXPORT,
    VK_DEVICE_EXT_EXTERNAL_MEMORY_HOST,
    VK_DEVICE_EXT_SHADER_CLOCK,
    VK_DEVICE_EXT_COUNT
};

/* How many of them have to be there */
#define VK_DEVICE_EXT_REQUIRED 4

/* How an extension came out */
#define VK_DEVICE_EXT_LEFT 0u    /* not asked for: something said it is not wanted */
#define VK_DEVICE_EXT_MISSING 1u /* asked for, and the device has none */
#define VK_DEVICE_EXT_ENABLED 2u
/* The device has it, and it is not enabled for the one it goes with being missing */
#define VK_DEVICE_EXT_ALONE 3u

typedef struct vk_device_exts {
    /* (VK_DEVICE_EXT_ENABLED and the others, for each) */
    uint8_t outcomes[VK_DEVICE_EXT_COUNT];
    /* The names to make the device with, in the table's order */
    const char* names[VK_DEVICE_EXT_COUNT];
    uint32_t name_count;
} vk_device_exts_t;

/* What the table calls @ext; null where this platform has none for it */
const char* vk_device_ext_name(uint32_t ext);

/* Chooses among the @count extensions at @available. @driver_id is the
 * driver's (VkDriverId), @wants_sample_locations whether sample positions are
 * to be the game's. Returns nonzero when all that have to be there are. */
int vk_device_exts_choose(const VkExtensionProperties* available, uint32_t count,
                          uint32_t driver_id, int wants_sample_locations, vk_device_exts_t* exts);

/* Whether @exts has @ext enabled */
#define VK_DEVICE_EXT_IS(exts, ext) ((exts)->outcomes[ext] == VK_DEVICE_EXT_ENABLED)

/* What the device says it has, as the caller asked it */
typedef struct vk_device_has {
    VkPhysicalDeviceFeatures features;
    VkPhysicalDeviceVulkan11Features vk11;
    VkPhysicalDeviceVulkan12Features vk12;
    VkPhysicalDeviceVulkan13Features vk13;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT dynamic_state_3;
    VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT list_restart;
    VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT atomic_float2;
    VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR workgroup_layout;
    VkPhysicalDeviceImage2DViewOf3DFeaturesEXT view_2d_of_3d;
    VkPhysicalDeviceShaderClockFeaturesKHR shader_clock;
} vk_device_has_t;

/* What is enabled, linked from @features on */
typedef struct vk_device_enables {
    VkPhysicalDeviceFeatures2 features;
    VkPhysicalDeviceVulkan11Features vk11;
    VkPhysicalDeviceVulkan12Features vk12;
    VkPhysicalDeviceVulkan13Features vk13;
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border_color;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT dynamic_state_3;
    VkPhysicalDeviceDepthClipControlFeaturesEXT clip_control;
    VkPhysicalDeviceDepthClipEnableFeaturesEXT clip_enable;
    VkPhysicalDeviceRobustness2FeaturesEXT robustness2;
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vertex_input;
    VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT list_restart;
    VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR barycentric;
    VkPhysicalDeviceProvokingVertexFeaturesEXT provoking;
    VkPhysicalDeviceVertexAttributeDivisorFeatures divisor;
    VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5;
    VkPhysicalDeviceMaintenance6FeaturesKHR maintenance6;
    VkPhysicalDeviceMaintenance8FeaturesKHR maintenance8;
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT feedback_layout;
    VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT feedback_dynamic;
    VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT atomic_float2;
    VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR workgroup_layout;
    VkPhysicalDeviceImage2DViewOf3DFeaturesEXT view_2d_of_3d;
    VkPhysicalDeviceImageViewMinLodFeaturesEXT min_lod;
    VkPhysicalDeviceFaultFeaturesEXT fault;
    VkPhysicalDeviceShaderClockFeaturesKHR shader_clock;
} vk_device_enables_t;

/* Fills @enables with what is enabled of @has for a device made with @exts,
 * and links it: @enables->features is what VkDeviceCreateInfo::pNext is to
 * be. @enables is not to move afterwards. Returns how many structures are
 * linked behind the first. */
uint32_t vk_device_enables_link(vk_device_enables_t* enables, const vk_device_has_t* has,
                                const vk_device_exts_t* exts);

/* Vulkan's functions for asking a physical device and making a device of it.
 * @multisample may be null where VK_EXT_sample_locations is not enabled. */
typedef struct vk_device_fns {
    PFN_vkGetPhysicalDeviceFeatures2 features2;
    PFN_vkGetPhysicalDeviceProperties2 properties2;
    PFN_vkGetPhysicalDeviceMultisamplePropertiesEXT multisample;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties queue_families;
    PFN_vkCreateDevice create_device;
} vk_device_fns_t;

/* What a physical device answered, each structure without the chain it was
 * asked through */
typedef struct vk_device_asked {
    vk_device_has_t has;
    /* (all three of its features have to be there) */
    VkPhysicalDeviceRobustness2FeaturesEXT robustness2;
    VkPhysicalDeviceVulkan11Properties vk11_props;
    VkPhysicalDeviceVulkan12Properties vk12_props;
    VkPhysicalDeviceVulkan13Properties vk13_props;
    VkPhysicalDevicePushDescriptorPropertiesKHR push_descriptor_props;
} vk_device_asked_t;

/* Asks @physical_device for its features and properties, every structure at
 * once */
void vk_device_ask(const vk_device_fns_t* fns, VkPhysicalDevice physical_device,
                   vk_device_asked_t* asked);

/* The sample counts a grid is kept for: 1, 2, 4 and 8, at the count's bit */
#define VK_DEVICE_SAMPLE_GRIDS 4

/* Asks a device with VK_EXT_sample_locations where samples can be put. The
 * game's registers hold sixteenths of a pixel, anywhere in the pixel: for a
 * device that takes those, @grids gets the side of the block of pixels the
 * positions can vary over for 2, 4 and 8 samples (2 at most, and nought for a
 * count the device takes no positions for); @grids[0] and the grids of a
 * device that does not take them are left as they are. @props is what the
 * device said. */
void vk_device_ask_sample_locations(const vk_device_fns_t* fns, VkPhysicalDevice physical_device,
                                    uint32_t* grids,
                                    VkPhysicalDeviceSampleLocationsPropertiesEXT* props);

/* What memory of the host's has to be aligned to for a device with
 * VK_EXT_external_memory_host to import it */
VkDeviceSize vk_device_ask_host_alignment(const vk_device_fns_t* fns,
                                          VkPhysicalDevice physical_device);

/* The queue families looked at: one with more has the rest left out */
#define VK_DEVICE_QUEUE_FAMILIES 32

/* The queue family that draws, into *@family: the last one that does.
 * Returns how many families the device has when one draws, 0 when it has
 * none, and -1 when it has some and none draws. */
int vk_device_queue_family(const vk_device_fns_t* fns, VkPhysicalDevice physical_device,
                           uint32_t* family);

/* Makes the device: one queue of @family, the extensions of @exts and what
 * vk_device_enables_link enables of @has. */
VkResult vk_device_create(const vk_device_fns_t* fns, VkPhysicalDevice physical_device,
                          const vk_device_has_t* has, const vk_device_exts_t* exts, uint32_t family,
                          VkDevice* device);

#ifdef __cplusplus
}
#endif

#endif /* VK_DEVICE_MAKE_H */
