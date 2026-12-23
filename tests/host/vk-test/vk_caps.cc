// Lists Vulkan 1.0 features libvk leaves off and limits below the core minimums (Vulkan-Docs limits.adoc,
// "Required Limits", {core} column); VK_HOST_CAPS selects the driver caps (nvt_test NVT_CAPS_OUT).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstring>

namespace {

int g_low = 0;

void min_u(const char* n, uint64_t v, uint64_t want, bool feature = true) {
    if (feature && v < want) std::printf("LOW  %-44s %llu < %llu\n", n, (unsigned long long)v, (unsigned long long)want), ++g_low;
}
void max_u(const char* n, uint64_t v, uint64_t want) {
    if (v > want) std::printf("LOW  %-44s %llu > %llu (maximum)\n", n, (unsigned long long)v, (unsigned long long)want), ++g_low;
}
void min_f(const char* n, float v, float want, bool feature = true) {
    if (feature && v < want) std::printf("LOW  %-44s %g < %g\n", n, v, want), ++g_low;
}
void max_f(const char* n, float v, float want, bool feature = true) {
    if (feature && v > want) std::printf("LOW  %-44s %g > %g (maximum)\n", n, v, want), ++g_low;
}
void samples(const char* n, VkSampleCountFlags v, VkSampleCountFlags want) {
    if ((v & want) != want) std::printf("LOW  %-44s 0x%x lacks 0x%x\n", n, v, want), ++g_low;
}

#define F(x) {#x, offsetof(VkPhysicalDeviceFeatures, x)}
const struct { const char* name; size_t off; } kFeatures[] = {
    F(robustBufferAccess), F(fullDrawIndexUint32), F(imageCubeArray), F(independentBlend), F(geometryShader),
    F(tessellationShader), F(sampleRateShading), F(dualSrcBlend), F(logicOp), F(multiDrawIndirect),
    F(drawIndirectFirstInstance), F(depthClamp), F(depthBiasClamp), F(fillModeNonSolid), F(depthBounds), F(wideLines),
    F(largePoints), F(alphaToOne), F(multiViewport), F(samplerAnisotropy), F(textureCompressionETC2),
    F(textureCompressionASTC_LDR), F(textureCompressionBC), F(occlusionQueryPrecise), F(pipelineStatisticsQuery),
    F(vertexPipelineStoresAndAtomics), F(fragmentStoresAndAtomics), F(shaderTessellationAndGeometryPointSize),
    F(shaderImageGatherExtended), F(shaderStorageImageExtendedFormats), F(shaderStorageImageMultisample),
    F(shaderStorageImageReadWithoutFormat), F(shaderStorageImageWriteWithoutFormat),
    F(shaderUniformBufferArrayDynamicIndexing), F(shaderSampledImageArrayDynamicIndexing),
    F(shaderStorageBufferArrayDynamicIndexing), F(shaderStorageImageArrayDynamicIndexing), F(shaderClipDistance),
    F(shaderCullDistance), F(shaderFloat64), F(shaderInt64), F(shaderInt16), F(shaderResourceResidency),
    F(shaderResourceMinLod), F(sparseBinding), F(sparseResidencyBuffer), F(sparseResidencyImage2D),
    F(sparseResidencyImage3D), F(sparseResidency2Samples), F(sparseResidency4Samples), F(sparseResidency8Samples),
    F(sparseResidency16Samples), F(sparseResidencyAliased), F(variableMultisampleRate), F(inheritedQueries),
};
#undef F

} // namespace

int main() {
    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &ai;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return 1;
    uint32_t n = 1;
    VkPhysicalDevice pd;
    if (vkEnumeratePhysicalDevices(inst, &n, &pd) < 0 || !n) return 1;
    VkPhysicalDeviceProperties p;
    VkPhysicalDeviceFeatures f;
    vkGetPhysicalDeviceProperties(pd, &p);
    vkGetPhysicalDeviceFeatures(pd, &f);
    std::printf("device: %s\n", p.deviceName);
    for (const auto& x : kFeatures) {
        VkBool32 v;
        std::memcpy(&v, reinterpret_cast<const char*>(&f) + x.off, sizeof(v));
        if (!v) std::printf("OFF  %s\n", x.name);
    }
    const VkPhysicalDeviceLimits& l = p.limits;
    min_u("maxImageDimension1D", l.maxImageDimension1D, 4096);
    min_u("maxImageDimension2D", l.maxImageDimension2D, 4096);
    min_u("maxImageDimension3D", l.maxImageDimension3D, 256);
    min_u("maxImageDimensionCube", l.maxImageDimensionCube, 4096);
    min_u("maxImageArrayLayers", l.maxImageArrayLayers, 256);
    min_u("maxTexelBufferElements", l.maxTexelBufferElements, 65536);
    min_u("maxUniformBufferRange", l.maxUniformBufferRange, 16384);
    min_u("maxStorageBufferRange", l.maxStorageBufferRange, 1u << 27);
    min_u("maxPushConstantsSize", l.maxPushConstantsSize, 128);
    min_u("maxMemoryAllocationCount", l.maxMemoryAllocationCount, 4096);
    min_u("maxSamplerAllocationCount", l.maxSamplerAllocationCount, 4000);
    max_u("bufferImageGranularity", l.bufferImageGranularity, 131072);
    min_u("maxBoundDescriptorSets", l.maxBoundDescriptorSets, 4);
    min_u("maxPerStageDescriptorSamplers", l.maxPerStageDescriptorSamplers, 16);
    min_u("maxPerStageDescriptorUniformBuffers", l.maxPerStageDescriptorUniformBuffers, 12);
    min_u("maxPerStageDescriptorStorageBuffers", l.maxPerStageDescriptorStorageBuffers, 4);
    min_u("maxPerStageDescriptorSampledImages", l.maxPerStageDescriptorSampledImages, 16);
    min_u("maxPerStageDescriptorStorageImages", l.maxPerStageDescriptorStorageImages, 4);
    min_u("maxPerStageDescriptorInputAttachments", l.maxPerStageDescriptorInputAttachments, 4);
    const uint64_t res = uint64_t{l.maxPerStageDescriptorUniformBuffers} + l.maxPerStageDescriptorStorageBuffers +
                         l.maxPerStageDescriptorSampledImages + l.maxPerStageDescriptorStorageImages +
                         l.maxPerStageDescriptorInputAttachments + l.maxColorAttachments;
    min_u("maxPerStageResources", l.maxPerStageResources, res < 128 ? res : 128);
    min_u("maxDescriptorSetSamplers", l.maxDescriptorSetSamplers, 96);
    min_u("maxDescriptorSetUniformBuffers", l.maxDescriptorSetUniformBuffers, 72);
    min_u("maxDescriptorSetUniformBuffersDynamic", l.maxDescriptorSetUniformBuffersDynamic, 8);
    min_u("maxDescriptorSetStorageBuffers", l.maxDescriptorSetStorageBuffers, 24);
    min_u("maxDescriptorSetStorageBuffersDynamic", l.maxDescriptorSetStorageBuffersDynamic, 4);
    min_u("maxDescriptorSetSampledImages", l.maxDescriptorSetSampledImages, 96);
    min_u("maxDescriptorSetStorageImages", l.maxDescriptorSetStorageImages, 24);
    min_u("maxDescriptorSetInputAttachments", l.maxDescriptorSetInputAttachments, 4);
    min_u("maxVertexInputAttributes", l.maxVertexInputAttributes, 16);
    min_u("maxVertexInputBindings", l.maxVertexInputBindings, 16);
    min_u("maxVertexInputAttributeOffset", l.maxVertexInputAttributeOffset, 2047);
    min_u("maxVertexInputBindingStride", l.maxVertexInputBindingStride, 2048);
    min_u("maxVertexOutputComponents", l.maxVertexOutputComponents, 64);
    const bool tess = f.tessellationShader, gs = f.geometryShader;
    min_u("maxTessellationGenerationLevel", l.maxTessellationGenerationLevel, 64, tess);
    min_u("maxTessellationPatchSize", l.maxTessellationPatchSize, 32, tess);
    min_u("maxGeometryShaderInvocations", l.maxGeometryShaderInvocations, 32, gs);
    min_u("maxGeometryInputComponents", l.maxGeometryInputComponents, 64, gs);
    min_u("maxGeometryOutputComponents", l.maxGeometryOutputComponents, 64, gs);
    min_u("maxGeometryOutputVertices", l.maxGeometryOutputVertices, 256, gs);
    min_u("maxGeometryTotalOutputComponents", l.maxGeometryTotalOutputComponents, 1024, gs);
    min_u("maxFragmentInputComponents", l.maxFragmentInputComponents, 64);
    min_u("maxFragmentOutputAttachments", l.maxFragmentOutputAttachments, 4);
    min_u("maxFragmentDualSrcAttachments", l.maxFragmentDualSrcAttachments, 1, f.dualSrcBlend);
    min_u("maxFragmentCombinedOutputResources", l.maxFragmentCombinedOutputResources, 4);
    min_u("maxComputeSharedMemorySize", l.maxComputeSharedMemorySize, 16384);
    for (int i = 0; i < 3; ++i) min_u("maxComputeWorkGroupCount", l.maxComputeWorkGroupCount[i], 65535);
    min_u("maxComputeWorkGroupInvocations", l.maxComputeWorkGroupInvocations, 128);
    const uint32_t wg[3] = {128, 128, 64};
    for (int i = 0; i < 3; ++i) min_u("maxComputeWorkGroupSize", l.maxComputeWorkGroupSize[i], wg[i]);
    min_u("subPixelPrecisionBits", l.subPixelPrecisionBits, 4);
    min_u("subTexelPrecisionBits", l.subTexelPrecisionBits, 4);
    min_u("mipmapPrecisionBits", l.mipmapPrecisionBits, 4);
    min_u("maxDrawIndexedIndexValue", l.maxDrawIndexedIndexValue, f.fullDrawIndexUint32 ? 0xffffffffull : 0xffffffull);
    min_u("maxDrawIndirectCount", l.maxDrawIndirectCount, f.multiDrawIndirect ? 65535 : 1);
    min_f("maxSamplerLodBias", l.maxSamplerLodBias, 2);
    min_f("maxSamplerAnisotropy", l.maxSamplerAnisotropy, 16, f.samplerAnisotropy);
    min_u("maxViewports", l.maxViewports, f.multiViewport ? 16 : 1);
    min_u("maxViewportDimensions[0]", l.maxViewportDimensions[0], 4096);
    min_u("maxViewportDimensions[1]", l.maxViewportDimensions[1], 4096);
    max_f("viewportBoundsRange[0]", l.viewportBoundsRange[0], -8192);
    min_f("viewportBoundsRange[1]", l.viewportBoundsRange[1], 8191);
    min_u("minMemoryMapAlignment", l.minMemoryMapAlignment, 64);
    max_u("minTexelBufferOffsetAlignment", l.minTexelBufferOffsetAlignment, 256);
    max_u("minUniformBufferOffsetAlignment", l.minUniformBufferOffsetAlignment, 256);
    max_u("minStorageBufferOffsetAlignment", l.minStorageBufferOffsetAlignment, 256);
    if (l.minTexelOffset > -8) std::printf("LOW  minTexelOffset %d > -8\n", l.minTexelOffset), ++g_low;
    min_u("maxTexelOffset", l.maxTexelOffset, 7);
    if (f.shaderImageGatherExtended && l.minTexelGatherOffset > -8) std::printf("LOW  minTexelGatherOffset > -8\n"), ++g_low;
    min_u("maxTexelGatherOffset", l.maxTexelGatherOffset, 7, f.shaderImageGatherExtended);
    max_f("minInterpolationOffset", l.minInterpolationOffset, -0.5f, f.sampleRateShading);
    min_f("maxInterpolationOffset", l.maxInterpolationOffset, 0.4375f, f.sampleRateShading);
    min_u("subPixelInterpolationOffsetBits", l.subPixelInterpolationOffsetBits, 4, f.sampleRateShading);
    min_u("maxFramebufferWidth", l.maxFramebufferWidth, 4096);
    min_u("maxFramebufferHeight", l.maxFramebufferHeight, 4096);
    min_u("maxFramebufferLayers", l.maxFramebufferLayers, 256);
    constexpr VkSampleCountFlags k14 = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
    samples("framebufferColorSampleCounts", l.framebufferColorSampleCounts, k14);
    samples("framebufferDepthSampleCounts", l.framebufferDepthSampleCounts, k14);
    samples("framebufferStencilSampleCounts", l.framebufferStencilSampleCounts, k14);
    samples("framebufferNoAttachmentsSampleCounts", l.framebufferNoAttachmentsSampleCounts, k14);
    min_u("maxColorAttachments", l.maxColorAttachments, 4);
    samples("sampledImageColorSampleCounts", l.sampledImageColorSampleCounts, k14);
    samples("sampledImageIntegerSampleCounts", l.sampledImageIntegerSampleCounts, VK_SAMPLE_COUNT_1_BIT);
    samples("sampledImageDepthSampleCounts", l.sampledImageDepthSampleCounts, k14);
    samples("sampledImageStencilSampleCounts", l.sampledImageStencilSampleCounts, k14);
    samples("storageImageSampleCounts", l.storageImageSampleCounts, f.shaderStorageImageMultisample ? k14 : VK_SAMPLE_COUNT_1_BIT);
    min_u("maxSampleMaskWords", l.maxSampleMaskWords, 1);
    min_u("maxClipDistances", l.maxClipDistances, 8, f.shaderClipDistance);
    min_u("maxCullDistances", l.maxCullDistances, 8, f.shaderCullDistance);
    min_u("maxCombinedClipAndCullDistances", l.maxCombinedClipAndCullDistances, 8, f.shaderClipDistance || f.shaderCullDistance);
    min_u("discreteQueuePriorities", l.discreteQueuePriorities, 2);
    min_f("pointSizeRange[1]", l.pointSizeRange[1], 64.0f - 1.0f / 16.0f, f.largePoints); // 64 - ULP at the granularity
    max_f("pointSizeRange[0]", l.pointSizeRange[0], 1.0f);
    min_f("lineWidthRange[1]", l.lineWidthRange[1], 8.0f - 1.0f / 16.0f, f.wideLines);
    max_f("lineWidthRange[0]", l.lineWidthRange[0], 1.0f);
    max_f("pointSizeGranularity", l.pointSizeGranularity, 1.0f, f.largePoints);
    max_f("lineWidthGranularity", l.lineWidthGranularity, 1.0f, f.wideLines);
    max_u("nonCoherentAtomSize", l.nonCoherentAtomSize, 256);
    std::printf("%d limits below the minimum\n", g_low);
    vkDestroyInstance(inst, nullptr);
    return 0;
}
