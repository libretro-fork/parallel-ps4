/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_vulkan/vk_device_make.h"

/* Slower at lists with a restart index for unrolling them, which games leave
 * on where nothing needs it (VK_DRIVER_ID_MESA_KOSMICKRISP) */
#define DEVICE_DRIVER_KOSMICKRISP ((uint32_t)VK_DRIVER_ID_MESA_KOSMICKRISP)

static const char* const device_ext_names[VK_DEVICE_EXT_COUNT] = {
    "VK_KHR_swapchain",
    "VK_KHR_push_descriptor",
    "VK_EXT_vertex_attribute_divisor",
    "VK_EXT_robustness2",
    "VK_KHR_maintenance5",
    "VK_KHR_maintenance6",
    "VK_KHR_maintenance8",
    "VK_EXT_attachment_feedback_loop_layout",
    "VK_EXT_attachment_feedback_loop_dynamic_state",
    "VK_EXT_depth_range_unrestricted",
    "VK_EXT_extended_dynamic_state3",
    "VK_EXT_custom_border_color",
    "VK_EXT_depth_clip_control",
    "VK_EXT_depth_clip_enable",
    "VK_EXT_vertex_input_dynamic_state",
    "VK_EXT_primitive_topology_list_restart",
    "VK_AMD_shader_explicit_vertex_parameter",
    "VK_KHR_fragment_shader_barycentric",
    "VK_EXT_provoking_vertex",
    "VK_EXT_shader_stencil_export",
    "VK_AMD_shader_image_load_store_lod",
    "VK_AMD_gcn_shader",
    "VK_AMD_shader_trinary_minmax",
    "VK_NV_framebuffer_mixed_samples",
    "VK_EXT_sample_locations",
    "VK_AMD_mixed_attachment_samples",
    "VK_EXT_shader_atomic_float",
    "VK_EXT_shader_atomic_float2",
    "VK_KHR_workgroup_memory_explicit_layout",
    "VK_EXT_image_2d_view_of_3d",
    "VK_EXT_image_view_min_lod",
    "VK_EXT_memory_budget",
    "VK_EXT_device_fault",
    "VK_NV_device_diagnostic_checkpoints",
#if defined(__linux__)
    "VK_KHR_external_memory_fd",
#elif defined(_WIN32)
    "VK_KHR_external_memory_win32",
#else
    0,
#endif
    "VK_EXT_external_memory_host",
    "VK_KHR_shader_clock",
};

const char* vk_device_ext_name(uint32_t ext) {
    return ext < VK_DEVICE_EXT_COUNT ? device_ext_names[ext] : 0;
}

static int device_has_ext(const VkExtensionProperties* available, uint32_t count,
                          const char* name) {
    uint32_t i;

    for (i = 0; i < count; i++) {
        if (strcmp(available[i].extensionName, name) == 0) {
            return 1;
        }
    }
    return 0;
}

int vk_device_exts_choose(const VkExtensionProperties* available, uint32_t count,
                          uint32_t driver_id, int wants_sample_locations, vk_device_exts_t* exts) {
    uint32_t ext;
    int has_required = 1;

    memset(exts, 0, sizeof(*exts));
    for (ext = 0; ext < VK_DEVICE_EXT_COUNT; ext++) {
        const char* const name = device_ext_names[ext];
        int is_wanted = name != 0;

        if (ext == VK_DEVICE_EXT_LIST_RESTART) {
            is_wanted = driver_id != DEVICE_DRIVER_KOSMICKRISP;
        } else if (ext == VK_DEVICE_EXT_FRAGMENT_SHADER_BARYCENTRIC) {
            /* (AMD's says where in the triangle a pixel is, and is used where it is there) */
            is_wanted = !VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_AMD_EXPLICIT_VERTEX_PARAMETER);
        } else if (ext == VK_DEVICE_EXT_SAMPLE_LOCATIONS) {
            is_wanted = wants_sample_locations != 0;
        } else if (ext == VK_DEVICE_EXT_FEEDBACK_LOOP_DYNAMIC_STATE) {
            /* (of the two, both or neither) */
            is_wanted = VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_FEEDBACK_LOOP_LAYOUT);
        }
        if (!is_wanted) {
            continue;
        }
        if (!device_has_ext(available, count, name)) {
            exts->outcomes[ext] = VK_DEVICE_EXT_MISSING;
            has_required &= ext >= VK_DEVICE_EXT_REQUIRED;
            if (ext == VK_DEVICE_EXT_FEEDBACK_LOOP_DYNAMIC_STATE) {
                /* The layout's was the last one taken */
                exts->outcomes[VK_DEVICE_EXT_FEEDBACK_LOOP_LAYOUT] = VK_DEVICE_EXT_ALONE;
                exts->name_count--;
            }
            continue;
        }
        exts->outcomes[ext] = VK_DEVICE_EXT_ENABLED;
        exts->names[exts->name_count++] = name;
    }
    return has_required;
}

#define LINK(field, type)                                                                          \
    enables->field.sType = type;                                                                   \
    *tail = &enables->field;                                                                       \
    tail = &enables->field.pNext;                                                                  \
    linked++

uint32_t vk_device_enables_link(vk_device_enables_t* enables, const vk_device_has_t* has,
                                const vk_device_exts_t* exts) {
    const VkPhysicalDeviceFeatures* const from = &has->features;
    VkPhysicalDeviceFeatures* const to = &enables->features.features;
    void** tail = &enables->features.pNext;
    uint32_t linked = 0;

    memset(enables, 0, sizeof(*enables));
    enables->features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    to->robustBufferAccess = from->robustBufferAccess;
    to->imageCubeArray = from->imageCubeArray;
    to->independentBlend = from->independentBlend;
    to->geometryShader = from->geometryShader;
    to->tessellationShader = from->tessellationShader;
    to->sampleRateShading = from->sampleRateShading;
    to->dualSrcBlend = from->dualSrcBlend;
    to->logicOp = from->logicOp;
    to->multiDrawIndirect = from->multiDrawIndirect;
    to->depthClamp = from->depthClamp;
    to->depthBiasClamp = from->depthBiasClamp;
    to->fillModeNonSolid = from->fillModeNonSolid;
    to->depthBounds = from->depthBounds;
    to->wideLines = from->wideLines;
    to->multiViewport = from->multiViewport;
    to->samplerAnisotropy = from->samplerAnisotropy;
    to->occlusionQueryPrecise = from->occlusionQueryPrecise;
    to->vertexPipelineStoresAndAtomics = from->vertexPipelineStoresAndAtomics;
    to->fragmentStoresAndAtomics = from->fragmentStoresAndAtomics;
    to->shaderImageGatherExtended = from->shaderImageGatherExtended;
    to->shaderStorageImageExtendedFormats = from->shaderStorageImageExtendedFormats;
    to->shaderStorageImageMultisample = from->shaderStorageImageMultisample;
    to->shaderClipDistance = from->shaderClipDistance;
    to->shaderFloat64 = from->shaderFloat64;
    to->shaderInt64 = from->shaderInt64;
    to->shaderInt16 = from->shaderInt16;
    to->sparseBinding = from->sparseBinding;
    to->sparseResidencyBuffer = from->sparseResidencyBuffer;

    LINK(vk11, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES);
    enables->vk11.storageBuffer16BitAccess = has->vk11.storageBuffer16BitAccess;
    enables->vk11.shaderDrawParameters = has->vk11.shaderDrawParameters;

    LINK(vk12, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    enables->vk12.samplerMirrorClampToEdge = has->vk12.samplerMirrorClampToEdge;
    enables->vk12.drawIndirectCount = has->vk12.drawIndirectCount;
    enables->vk12.storageBuffer8BitAccess = has->vk12.storageBuffer8BitAccess;
    enables->vk12.shaderBufferInt64Atomics = has->vk12.shaderBufferInt64Atomics;
    enables->vk12.shaderSharedInt64Atomics = has->vk12.shaderSharedInt64Atomics;
    enables->vk12.shaderFloat16 = has->vk12.shaderFloat16;
    enables->vk12.shaderInt8 = has->vk12.shaderInt8;
    enables->vk12.scalarBlockLayout = has->vk12.scalarBlockLayout;
    enables->vk12.uniformBufferStandardLayout = has->vk12.uniformBufferStandardLayout;
    enables->vk12.separateDepthStencilLayouts = has->vk12.separateDepthStencilLayouts;
    enables->vk12.hostQueryReset = has->vk12.hostQueryReset;
    enables->vk12.timelineSemaphore = has->vk12.timelineSemaphore;
    enables->vk12.bufferDeviceAddress = has->vk12.bufferDeviceAddress;
    enables->vk12.shaderOutputLayer = has->vk12.shaderOutputLayer;

    LINK(vk13, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    enables->vk13.robustImageAccess = has->vk13.robustImageAccess;
    enables->vk13.shaderDemoteToHelperInvocation = has->vk13.shaderDemoteToHelperInvocation;
    enables->vk13.subgroupSizeControl = has->vk13.subgroupSizeControl;
    enables->vk13.synchronization2 = has->vk13.synchronization2;
    enables->vk13.dynamicRendering = has->vk13.dynamicRendering;
    enables->vk13.maintenance4 = has->vk13.maintenance4;

    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_CUSTOM_BORDER_COLOR)) {
        LINK(border_color, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT);
        enables->border_color.customBorderColors = VK_TRUE;
        enables->border_color.customBorderColorWithoutFormat = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_DYNAMIC_STATE_3)) {
        LINK(dynamic_state_3,
             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT);
        enables->dynamic_state_3.extendedDynamicState3ColorBlendEnable =
            has->dynamic_state_3.extendedDynamicState3ColorBlendEnable;
        enables->dynamic_state_3.extendedDynamicState3ColorBlendEquation =
            has->dynamic_state_3.extendedDynamicState3ColorBlendEquation;
        enables->dynamic_state_3.extendedDynamicState3ColorWriteMask =
            has->dynamic_state_3.extendedDynamicState3ColorWriteMask;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_DEPTH_CLIP_CONTROL)) {
        LINK(clip_control, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT);
        enables->clip_control.depthClipControl = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_DEPTH_CLIP_ENABLE)) {
        LINK(clip_enable, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT);
        enables->clip_enable.depthClipEnable = VK_TRUE;
    }
    LINK(robustness2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT);
    enables->robustness2.robustBufferAccess2 = VK_TRUE;
    enables->robustness2.robustImageAccess2 = VK_TRUE;
    enables->robustness2.nullDescriptor = VK_TRUE;
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_VERTEX_INPUT_DYNAMIC_STATE)) {
        LINK(vertex_input,
             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT);
        enables->vertex_input.vertexInputDynamicState = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_LIST_RESTART)) {
        LINK(list_restart,
             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT);
        enables->list_restart.primitiveTopologyListRestart =
            has->list_restart.primitiveTopologyListRestart;
        enables->list_restart.primitiveTopologyPatchListRestart =
            has->list_restart.primitiveTopologyPatchListRestart;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_FRAGMENT_SHADER_BARYCENTRIC)) {
        LINK(barycentric,
             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR);
        enables->barycentric.fragmentShaderBarycentric = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_PROVOKING_VERTEX)) {
        LINK(provoking, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT);
        enables->provoking.provokingVertexLast = VK_TRUE;
    }
    LINK(divisor, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES);
    enables->divisor.vertexAttributeInstanceRateDivisor = VK_TRUE;
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_MAINTENANCE_5)) {
        LINK(maintenance5, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR);
        enables->maintenance5.maintenance5 = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_MAINTENANCE_6)) {
        LINK(maintenance6, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES_KHR);
        enables->maintenance6.maintenance6 = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_MAINTENANCE_8)) {
        LINK(maintenance8, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_8_FEATURES_KHR);
        enables->maintenance8.maintenance8 = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_FEEDBACK_LOOP_LAYOUT)) {
        LINK(feedback_layout,
             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT);
        enables->feedback_layout.attachmentFeedbackLoopLayout = VK_TRUE;
        LINK(feedback_dynamic,
             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT);
        enables->feedback_dynamic.attachmentFeedbackLoopDynamicState = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_SHADER_ATOMIC_FLOAT_2)) {
        LINK(atomic_float2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT);
        enables->atomic_float2.shaderBufferFloat32AtomicMinMax =
            has->atomic_float2.shaderBufferFloat32AtomicMinMax;
        enables->atomic_float2.shaderImageFloat32AtomicMinMax =
            has->atomic_float2.shaderImageFloat32AtomicMinMax;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_WORKGROUP_MEMORY_EXPLICIT_LAYOUT)) {
        LINK(workgroup_layout,
             VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR);
        enables->workgroup_layout.workgroupMemoryExplicitLayout =
            has->workgroup_layout.workgroupMemoryExplicitLayout;
        enables->workgroup_layout.workgroupMemoryExplicitLayoutScalarBlockLayout =
            has->workgroup_layout.workgroupMemoryExplicitLayoutScalarBlockLayout;
        enables->workgroup_layout.workgroupMemoryExplicitLayout16BitAccess =
            has->workgroup_layout.workgroupMemoryExplicitLayout16BitAccess;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_IMAGE_2D_VIEW_OF_3D)) {
        LINK(view_2d_of_3d, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_2D_VIEW_OF_3D_FEATURES_EXT);
        enables->view_2d_of_3d.image2DViewOf3D = has->view_2d_of_3d.image2DViewOf3D;
        enables->view_2d_of_3d.sampler2DViewOf3D = has->view_2d_of_3d.sampler2DViewOf3D;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_IMAGE_VIEW_MIN_LOD)) {
        LINK(min_lod, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_MIN_LOD_FEATURES_EXT);
        enables->min_lod.minLod = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_DEVICE_FAULT)) {
        LINK(fault, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT);
        enables->fault.deviceFault = VK_TRUE;
    }
    if (VK_DEVICE_EXT_IS(exts, VK_DEVICE_EXT_SHADER_CLOCK)) {
        LINK(shader_clock, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR);
        enables->shader_clock.shaderSubgroupClock = has->shader_clock.shaderSubgroupClock;
    }
    return linked;
}

#define ASK(field, type)                                                                           \
    asked->field.sType = type;                                                                     \
    *tail = &asked->field;                                                                         \
    tail = &asked->field.pNext

void vk_device_ask(const vk_device_fns_t* fns, VkPhysicalDevice physical_device,
                   vk_device_asked_t* asked) {
    VkPhysicalDeviceFeatures2 features;
    VkPhysicalDeviceProperties2 properties;
    void** tail = &features.pNext;

    memset(asked, 0, sizeof(*asked));
    memset(&features, 0, sizeof(features));
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    ASK(has.vk11, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES);
    ASK(has.vk12, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    ASK(has.vk13, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    ASK(robustness2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT);
    ASK(has.dynamic_state_3,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT);
    ASK(has.list_restart,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT);
    ASK(has.atomic_float2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT);
    ASK(has.workgroup_layout,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR);
    ASK(has.view_2d_of_3d, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_2D_VIEW_OF_3D_FEATURES_EXT);
    ASK(has.shader_clock, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR);
    fns->features2(physical_device, &features);
    asked->has.features = features.features;
    asked->has.vk11.pNext = 0;
    asked->has.vk12.pNext = 0;
    asked->has.vk13.pNext = 0;
    asked->robustness2.pNext = 0;
    asked->has.dynamic_state_3.pNext = 0;
    asked->has.list_restart.pNext = 0;
    asked->has.atomic_float2.pNext = 0;
    asked->has.workgroup_layout.pNext = 0;
    asked->has.view_2d_of_3d.pNext = 0;
    asked->has.shader_clock.pNext = 0;

    memset(&properties, 0, sizeof(properties));
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    tail = &properties.pNext;
    ASK(vk11_props, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES);
    ASK(vk12_props, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES);
    ASK(vk13_props, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES);
    ASK(push_descriptor_props, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR);
    fns->properties2(physical_device, &properties);
    asked->vk11_props.pNext = 0;
    asked->vk12_props.pNext = 0;
    asked->vk13_props.pNext = 0;
    asked->push_descriptor_props.pNext = 0;
}

void vk_device_ask_sample_locations(const vk_device_fns_t* fns, VkPhysicalDevice physical_device,
                                    uint32_t* grids,
                                    VkPhysicalDeviceSampleLocationsPropertiesEXT* props) {
    VkPhysicalDeviceProperties2 properties;
    uint32_t i;

    memset(props, 0, sizeof(*props));
    props->sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT;
    memset(&properties, 0, sizeof(properties));
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = props;
    fns->properties2(physical_device, &properties);
    props->pNext = 0;
    if (props->sampleLocationSubPixelBits < 4 || props->sampleLocationCoordinateRange[0] > 0.0f ||
        props->sampleLocationCoordinateRange[1] < 0.9375f) {
        return;
    }
    for (i = 1; i < VK_DEVICE_SAMPLE_GRIDS; i++) {
        const VkSampleCountFlagBits count = (VkSampleCountFlagBits)(1u << i);
        VkMultisamplePropertiesEXT multisample;
        uint32_t side;

        if (!(props->sampleLocationSampleCounts & (VkSampleCountFlags)count)) {
            continue;
        }
        memset(&multisample, 0, sizeof(multisample));
        multisample.sType = VK_STRUCTURE_TYPE_MULTISAMPLE_PROPERTIES_EXT;
        fns->multisample(physical_device, count, &multisample);
        side = multisample.maxSampleLocationGridSize.width;
        if (multisample.maxSampleLocationGridSize.height < side) {
            side = multisample.maxSampleLocationGridSize.height;
        }
        grids[i] = side < 2u ? side : 2u;
    }
}

VkDeviceSize vk_device_ask_host_alignment(const vk_device_fns_t* fns,
                                          VkPhysicalDevice physical_device) {
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host;
    VkPhysicalDeviceProperties2 properties;

    memset(&host, 0, sizeof(host));
    host.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
    memset(&properties, 0, sizeof(properties));
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &host;
    fns->properties2(physical_device, &properties);
    return host.minImportedHostPointerAlignment;
}

int vk_device_queue_family(const vk_device_fns_t* fns, VkPhysicalDevice physical_device,
                           uint32_t* family) {
    VkQueueFamilyProperties families[VK_DEVICE_QUEUE_FAMILIES];
    uint32_t count = 0;
    uint32_t asked;
    uint32_t i;
    int has_one = 0;

    fns->queue_families(physical_device, &count, 0);
    if (count == 0) {
        return 0;
    }
    asked = count < VK_DEVICE_QUEUE_FAMILIES ? count : VK_DEVICE_QUEUE_FAMILIES;
    memset(families, 0, sizeof(families));
    fns->queue_families(physical_device, &asked, families);
    for (i = 0; i < asked; i++) {
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            *family = i;
            has_one = 1;
        }
    }
    return has_one ? (int)count : -1;
}

VkResult vk_device_create(const vk_device_fns_t* fns, VkPhysicalDevice physical_device,
                          const vk_device_has_t* has, const vk_device_exts_t* exts, uint32_t family,
                          VkDevice* device) {
    static const float queue_priority = 1.0f;
    vk_device_enables_t enables;
    VkDeviceQueueCreateInfo queue;
    VkDeviceCreateInfo info;

    vk_device_enables_link(&enables, has, exts);
    memset(&queue, 0, sizeof(queue));
    queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue.queueFamilyIndex = family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &queue_priority;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.pNext = &enables.features;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = exts->name_count;
    info.ppEnabledExtensionNames = exts->names;
    return fns->create_device(physical_device, &info, 0, device);
}
