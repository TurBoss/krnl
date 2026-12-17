// libvk extensible queries of physical devices (VK_KHR_get_physical_device_properties2, VK_KHR_device_group_creation)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vk/vk_int.h"

using namespace vki;

// Structures of the pNext chains that libvk does not know stay untouched, as Vulkan requires.

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2KHR(VkPhysicalDevice physicalDevice, VkPhysicalDeviceFeatures2* p) {
    vkGetPhysicalDeviceFeatures(physicalDevice, &p->features);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2KHR(VkPhysicalDevice physicalDevice, VkPhysicalDeviceProperties2* p) {
    vkGetPhysicalDeviceProperties(physicalDevice, &p->properties);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties2KHR(VkPhysicalDevice physicalDevice, VkFormat format,
                                                                   VkFormatProperties2* p) {
    vkGetPhysicalDeviceFormatProperties(physicalDevice, format, &p->formatProperties);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties2KHR(VkPhysicalDevice physicalDevice,
                                                                            const VkPhysicalDeviceImageFormatInfo2* i,
                                                                            VkImageFormatProperties2* p) {
    return vkGetPhysicalDeviceImageFormatProperties(physicalDevice, i->format, i->type, i->tiling, i->usage, i->flags,
                                                    &p->imageFormatProperties);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties2KHR(VkPhysicalDevice physicalDevice, uint32_t* pCount,
                                                                        VkQueueFamilyProperties2* p) {
    uint32_t n = 1; // libvk has one family
    VkQueueFamilyProperties q{};
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &n, &q);
    if (p && *pCount) p[0].queueFamilyProperties = q;
    *pCount = p && !*pCount ? 0 : n;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties2KHR(VkPhysicalDevice physicalDevice,
                                                                   VkPhysicalDeviceMemoryProperties2* p) {
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &p->memoryProperties);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceSparseImageFormatProperties2KHR(VkPhysicalDevice,
                                                                              const VkPhysicalDeviceSparseImageFormatInfo2*,
                                                                              uint32_t* pCount, VkSparseImageFormatProperties2*) {
    *pCount = 0;
}

// One group per device
VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDeviceGroupsKHR(VkInstance instance, uint32_t* pCount,
                                                                  VkPhysicalDeviceGroupProperties* p) {
    const uint32_t n = instance->phys ? 1u : 0u, room = *pCount;
    *pCount = n;
    if (!p || !n) return VK_SUCCESS;
    if (!room) return *pCount = 0, VK_INCOMPLETE;
    p[0].physicalDeviceCount = 1, p[0].subsetAllocation = VK_FALSE;
    for (VkPhysicalDevice& d : p[0].physicalDevices) d = VK_NULL_HANDLE;
    p[0].physicalDevices[0] = instance->phys;
    return VK_SUCCESS;
}
