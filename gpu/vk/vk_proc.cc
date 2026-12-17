// libvk command lookup for vkGetInstanceProcAddr and vkGetDeviceProcAddr
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vk/vk_int.h"

using namespace vki;

namespace {

enum Level : uint8_t { kGlobal, kInstance, kDevice };
enum Ext : uint8_t { kCore, kSurface, kDisplay, kProps2, kGroups, kSwapchain };

struct Entry {
    const char* name;
    PFN_vkVoidFunction fn;
    Level level;
    Ext ext;
};

#define E(n, l, x) {#n, reinterpret_cast<PFN_vkVoidFunction>(&n), l, x}

// Vulkan 1.0 core commands (vulkan_core.h order), then the WSI extension commands
const Entry kEntries[] = {
    E(vkCreateInstance, kGlobal, kCore),
    E(vkDestroyInstance, kInstance, kCore),
    E(vkEnumeratePhysicalDevices, kInstance, kCore),
    E(vkGetPhysicalDeviceFeatures, kInstance, kCore),
    E(vkGetPhysicalDeviceFormatProperties, kInstance, kCore),
    E(vkGetPhysicalDeviceImageFormatProperties, kInstance, kCore),
    E(vkGetPhysicalDeviceProperties, kInstance, kCore),
    E(vkGetPhysicalDeviceQueueFamilyProperties, kInstance, kCore),
    E(vkGetPhysicalDeviceMemoryProperties, kInstance, kCore),
    E(vkGetInstanceProcAddr, kInstance, kCore),
    E(vkGetDeviceProcAddr, kDevice, kCore),
    E(vkCreateDevice, kInstance, kCore),
    E(vkDestroyDevice, kDevice, kCore),
    E(vkEnumerateInstanceExtensionProperties, kGlobal, kCore),
    E(vkEnumerateDeviceExtensionProperties, kInstance, kCore),
    E(vkEnumerateInstanceLayerProperties, kGlobal, kCore),
    E(vkEnumerateDeviceLayerProperties, kInstance, kCore),
    E(vkGetDeviceQueue, kDevice, kCore),
    E(vkQueueSubmit, kDevice, kCore),
    E(vkQueueWaitIdle, kDevice, kCore),
    E(vkDeviceWaitIdle, kDevice, kCore),
    E(vkAllocateMemory, kDevice, kCore),
    E(vkFreeMemory, kDevice, kCore),
    E(vkMapMemory, kDevice, kCore),
    E(vkUnmapMemory, kDevice, kCore),
    E(vkFlushMappedMemoryRanges, kDevice, kCore),
    E(vkInvalidateMappedMemoryRanges, kDevice, kCore),
    E(vkGetDeviceMemoryCommitment, kDevice, kCore),
    E(vkBindBufferMemory, kDevice, kCore),
    E(vkBindImageMemory, kDevice, kCore),
    E(vkGetBufferMemoryRequirements, kDevice, kCore),
    E(vkGetImageMemoryRequirements, kDevice, kCore),
    E(vkGetImageSparseMemoryRequirements, kDevice, kCore),
    E(vkGetPhysicalDeviceSparseImageFormatProperties, kInstance, kCore),
    E(vkQueueBindSparse, kDevice, kCore),
    E(vkCreateFence, kDevice, kCore),
    E(vkDestroyFence, kDevice, kCore),
    E(vkResetFences, kDevice, kCore),
    E(vkGetFenceStatus, kDevice, kCore),
    E(vkWaitForFences, kDevice, kCore),
    E(vkCreateSemaphore, kDevice, kCore),
    E(vkDestroySemaphore, kDevice, kCore),
    E(vkCreateQueryPool, kDevice, kCore),
    E(vkDestroyQueryPool, kDevice, kCore),
    E(vkGetQueryPoolResults, kDevice, kCore),
    E(vkCreateBuffer, kDevice, kCore),
    E(vkDestroyBuffer, kDevice, kCore),
    E(vkCreateImage, kDevice, kCore),
    E(vkDestroyImage, kDevice, kCore),
    E(vkGetImageSubresourceLayout, kDevice, kCore),
    E(vkCreateImageView, kDevice, kCore),
    E(vkDestroyImageView, kDevice, kCore),
    E(vkCreateCommandPool, kDevice, kCore),
    E(vkDestroyCommandPool, kDevice, kCore),
    E(vkResetCommandPool, kDevice, kCore),
    E(vkAllocateCommandBuffers, kDevice, kCore),
    E(vkFreeCommandBuffers, kDevice, kCore),
    E(vkBeginCommandBuffer, kDevice, kCore),
    E(vkEndCommandBuffer, kDevice, kCore),
    E(vkResetCommandBuffer, kDevice, kCore),
    E(vkCmdCopyBuffer, kDevice, kCore),
    E(vkCmdCopyImage, kDevice, kCore),
    E(vkCmdCopyBufferToImage, kDevice, kCore),
    E(vkCmdCopyImageToBuffer, kDevice, kCore),
    E(vkCmdUpdateBuffer, kDevice, kCore),
    E(vkCmdFillBuffer, kDevice, kCore),
    E(vkCmdPipelineBarrier, kDevice, kCore),
    E(vkCmdBeginQuery, kDevice, kCore),
    E(vkCmdEndQuery, kDevice, kCore),
    E(vkCmdResetQueryPool, kDevice, kCore),
    E(vkCmdWriteTimestamp, kDevice, kCore),
    E(vkCmdCopyQueryPoolResults, kDevice, kCore),
    E(vkCmdExecuteCommands, kDevice, kCore),
    E(vkCreateEvent, kDevice, kCore),
    E(vkDestroyEvent, kDevice, kCore),
    E(vkGetEventStatus, kDevice, kCore),
    E(vkSetEvent, kDevice, kCore),
    E(vkResetEvent, kDevice, kCore),
    E(vkCreateBufferView, kDevice, kCore),
    E(vkDestroyBufferView, kDevice, kCore),
    E(vkCreateShaderModule, kDevice, kCore),
    E(vkDestroyShaderModule, kDevice, kCore),
    E(vkCreatePipelineCache, kDevice, kCore),
    E(vkDestroyPipelineCache, kDevice, kCore),
    E(vkGetPipelineCacheData, kDevice, kCore),
    E(vkMergePipelineCaches, kDevice, kCore),
    E(vkCreateComputePipelines, kDevice, kCore),
    E(vkDestroyPipeline, kDevice, kCore),
    E(vkCreatePipelineLayout, kDevice, kCore),
    E(vkDestroyPipelineLayout, kDevice, kCore),
    E(vkCreateSampler, kDevice, kCore),
    E(vkDestroySampler, kDevice, kCore),
    E(vkCreateDescriptorSetLayout, kDevice, kCore),
    E(vkDestroyDescriptorSetLayout, kDevice, kCore),
    E(vkCreateDescriptorPool, kDevice, kCore),
    E(vkDestroyDescriptorPool, kDevice, kCore),
    E(vkResetDescriptorPool, kDevice, kCore),
    E(vkAllocateDescriptorSets, kDevice, kCore),
    E(vkFreeDescriptorSets, kDevice, kCore),
    E(vkUpdateDescriptorSets, kDevice, kCore),
    E(vkCmdBindPipeline, kDevice, kCore),
    E(vkCmdBindDescriptorSets, kDevice, kCore),
    E(vkCmdClearColorImage, kDevice, kCore),
    E(vkCmdDispatch, kDevice, kCore),
    E(vkCmdDispatchIndirect, kDevice, kCore),
    E(vkCmdSetEvent, kDevice, kCore),
    E(vkCmdResetEvent, kDevice, kCore),
    E(vkCmdWaitEvents, kDevice, kCore),
    E(vkCmdPushConstants, kDevice, kCore),
    E(vkCreateGraphicsPipelines, kDevice, kCore),
    E(vkCreateFramebuffer, kDevice, kCore),
    E(vkDestroyFramebuffer, kDevice, kCore),
    E(vkCreateRenderPass, kDevice, kCore),
    E(vkDestroyRenderPass, kDevice, kCore),
    E(vkGetRenderAreaGranularity, kDevice, kCore),
    E(vkCmdSetViewport, kDevice, kCore),
    E(vkCmdSetScissor, kDevice, kCore),
    E(vkCmdSetLineWidth, kDevice, kCore),
    E(vkCmdSetDepthBias, kDevice, kCore),
    E(vkCmdSetBlendConstants, kDevice, kCore),
    E(vkCmdSetDepthBounds, kDevice, kCore),
    E(vkCmdSetStencilCompareMask, kDevice, kCore),
    E(vkCmdSetStencilWriteMask, kDevice, kCore),
    E(vkCmdSetStencilReference, kDevice, kCore),
    E(vkCmdBindIndexBuffer, kDevice, kCore),
    E(vkCmdBindVertexBuffers, kDevice, kCore),
    E(vkCmdDraw, kDevice, kCore),
    E(vkCmdDrawIndexed, kDevice, kCore),
    E(vkCmdDrawIndirect, kDevice, kCore),
    E(vkCmdDrawIndexedIndirect, kDevice, kCore),
    E(vkCmdBlitImage, kDevice, kCore),
    E(vkCmdClearDepthStencilImage, kDevice, kCore),
    E(vkCmdClearAttachments, kDevice, kCore),
    E(vkCmdResolveImage, kDevice, kCore),
    E(vkCmdBeginRenderPass, kDevice, kCore),
    E(vkCmdNextSubpass, kDevice, kCore),
    E(vkCmdEndRenderPass, kDevice, kCore),
    E(vkGetPhysicalDeviceFeatures2KHR, kInstance, kProps2),
    E(vkGetPhysicalDeviceProperties2KHR, kInstance, kProps2),
    E(vkGetPhysicalDeviceFormatProperties2KHR, kInstance, kProps2),
    E(vkGetPhysicalDeviceImageFormatProperties2KHR, kInstance, kProps2),
    E(vkGetPhysicalDeviceQueueFamilyProperties2KHR, kInstance, kProps2),
    E(vkGetPhysicalDeviceMemoryProperties2KHR, kInstance, kProps2),
    E(vkGetPhysicalDeviceSparseImageFormatProperties2KHR, kInstance, kProps2),
    E(vkEnumeratePhysicalDeviceGroupsKHR, kInstance, kGroups),
    E(vkDestroySurfaceKHR, kInstance, kSurface),
    E(vkGetPhysicalDeviceSurfaceSupportKHR, kInstance, kSurface),
    E(vkGetPhysicalDeviceSurfaceCapabilitiesKHR, kInstance, kSurface),
    E(vkGetPhysicalDeviceSurfaceFormatsKHR, kInstance, kSurface),
    E(vkGetPhysicalDeviceSurfacePresentModesKHR, kInstance, kSurface),
    E(vkGetPhysicalDeviceDisplayPropertiesKHR, kInstance, kDisplay),
    E(vkGetPhysicalDeviceDisplayPlanePropertiesKHR, kInstance, kDisplay),
    E(vkGetDisplayPlaneSupportedDisplaysKHR, kInstance, kDisplay),
    E(vkGetDisplayModePropertiesKHR, kInstance, kDisplay),
    E(vkCreateDisplayModeKHR, kInstance, kDisplay),
    E(vkGetDisplayPlaneCapabilitiesKHR, kInstance, kDisplay),
    E(vkCreateDisplayPlaneSurfaceKHR, kInstance, kDisplay),
    E(vkCreateSwapchainKHR, kDevice, kSwapchain),
    E(vkDestroySwapchainKHR, kDevice, kSwapchain),
    E(vkGetSwapchainImagesKHR, kDevice, kSwapchain),
    E(vkAcquireNextImageKHR, kDevice, kSwapchain),
    E(vkQueuePresentKHR, kDevice, kSwapchain),
};

#undef E

const Entry* find(const char* name) {
    if (!name) return nullptr;
    for (const Entry& e : kEntries) {
        const char *a = e.name, *b = name;
        while (*a && *a == *b) ++a, ++b;
        if (*a == *b) return &e;
    }
    return nullptr;
}

} // namespace

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    const Entry* e = find(pName);
    if (!e) return nullptr;
    if (!instance) return e->level == kGlobal || e->fn == reinterpret_cast<PFN_vkVoidFunction>(&vkGetInstanceProcAddr) ? e->fn : nullptr;
    if (e->ext == kSurface && !instance->ext_surface) return nullptr;
    if (e->ext == kDisplay && !instance->ext_display) return nullptr;
    if (e->ext == kProps2 && !instance->ext_props2) return nullptr;
    if (e->ext == kGroups && !instance->ext_groups) return nullptr;
    return e->fn; // device extension commands are resolvable once a device may enable them
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    const Entry* e = find(pName);
    if (!e || e->level != kDevice) return nullptr;
    if (e->ext == kSwapchain && !device->ext_swapchain) return nullptr;
    return e->fn;
}
