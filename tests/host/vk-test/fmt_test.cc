// libvk format properties follow what the driver reports per format (DrmOp::kFormatCaps)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <vulkan/vulkan.h>
#include <cstdio>
#include <initializer_list>
#include "abi/drm.h"

extern "C" void vk_host_drop_caps(uint32_t fmt, uint32_t bits, uint32_t features);

namespace {

int checks, failed;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) ++failed, std::printf("FAIL %s\n", what);
}

struct Phys {
    VkInstance inst;
    VkPhysicalDevice d;
    Phys(abi::PipeFmt f, uint32_t drop, uint32_t features) : fmt(f) {
        vk_host_drop_caps(static_cast<uint32_t>(f), drop, features);
        VkInstanceCreateInfo ii{};
        ii.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        uint32_t n = 1;
        check(vkCreateInstance(&ii, nullptr, &inst) == VK_SUCCESS && vkEnumeratePhysicalDevices(inst, &n, &d) == VK_SUCCESS, "instance");
    }
    ~Phys() { vkDestroyInstance(inst, nullptr), vk_host_drop_caps(static_cast<uint32_t>(fmt), 0, 0); }
    VkFormatFeatureFlags features(VkFormat f, bool buffer = false) const {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(d, f, &p);
        return buffer ? p.bufferFeatures : p.optimalTilingFeatures;
    }
    VkResult image(VkFormat f, VkImageUsageFlags u, VkSampleCountFlags* s = nullptr) const {
        VkImageFormatProperties p;
        const VkResult r = vkGetPhysicalDeviceImageFormatProperties(d, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, u, 0, &p);
        if (s) *s = p.sampleCounts;
        return r;
    }
    VkPhysicalDeviceLimits limits() const {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        return p.limits;
    }

private:
    abi::PipeFmt fmt;
};

constexpr VkImageUsageFlags kZs = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, kSampled = VK_IMAGE_USAGE_SAMPLED_BIT,
                            kRt = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

void stencil() {
    for (const uint32_t hw : {0u, abi::kPipeFeatHw}) {
        for (const bool has : {true, false}) {
            const Phys p(abi::PipeFmt::kS8Uint, has ? 0u : abi::kFmtCapTexture, hw);
            check((p.limits().sampledImageStencilSampleCounts & VK_SAMPLE_COUNT_4_BIT) == (has ? VK_SAMPLE_COUNT_4_BIT : 0u), "sampledImageStencilSampleCounts");
            for (const VkFormat f : {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
                const VkFormatFeatureFlags ff = p.features(f);
                if (!ff) continue;
                check(!!(ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == has, "combined format sampled only with stencil views");
                check(ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT, "combined format stays an attachment");
                check(p.image(f, kZs) == VK_SUCCESS && p.image(f, kZs | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == VK_SUCCESS, "attachment image");
                check(p.image(f, kZs | kSampled) == (has ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED), "sampled image of a combined format");
            }
            check(p.features(VK_FORMAT_D24_UNORM_S8_UINT) != 0, "VK_FORMAT_D24_UNORM_S8_UINT");
            for (const VkFormat f : {VK_FORMAT_D16_UNORM, VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32})
                check((p.features(f) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && p.image(f, kZs | kSampled) == VK_SUCCESS, "depth formats stay sampled");
        }
    }
}

void colour() {
    const VkFormat f = VK_FORMAT_R8G8B8A8_UNORM;
    const struct { uint32_t cap; VkFormatFeatureFlags gone; bool buffer; } rows[] = {
        {0, 0, false},
        {abi::kFmtCapRender, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT, false},
        {abi::kFmtCapBlend, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT, false},
        {abi::kFmtCapFilter, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT, false},
        {abi::kFmtCapVertex, VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT, true},
        {abi::kFmtCapTexBuffer, VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT, true},
        {abi::kFmtCapMultisample, 0, false},
    };
    VkFormatFeatureFlags all[2];
    {
        const Phys p(abi::PipeFmt::kR8G8B8A8Unorm, 0, abi::kPipeFeatHw);
        all[0] = p.features(f), all[1] = p.features(f, true);
    }
    for (const auto& r : rows) {
        check((all[r.buffer] & r.gone) == r.gone, "feature there with the bit");
        const Phys p(abi::PipeFmt::kR8G8B8A8Unorm, r.cap, abi::kPipeFeatHw);
        check(p.features(f) == (r.buffer ? all[0] : all[0] & ~r.gone) && p.features(f, true) == (r.buffer ? all[1] & ~r.gone : all[1]), "features without the bit");
        VkSampleCountFlags s = 0;
        const VkResult res = p.image(f, kRt, &s);
        check(res == (r.cap == abi::kFmtCapRender ? VK_ERROR_FORMAT_NOT_SUPPORTED : VK_SUCCESS), "colour attachment image");
        if (res == VK_SUCCESS) check(!!(s & VK_SAMPLE_COUNT_4_BIT) == (r.cap != abi::kFmtCapMultisample), "sampleCounts");
    }
}

} // namespace

int main(int argc, char**) {
    if (argc > 1) return std::printf("%u\n", static_cast<uint32_t>(abi::PipeFmt::kS8Uint)), 0; // for VK_HOST_DROP_CAPS
    stencil(), colour();
    std::printf("fmt_test: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
