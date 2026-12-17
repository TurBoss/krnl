// Vulkan 1.0 conformance suite: core, device, drawing, depth, UBO and texture tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vksuite_priv.h"
#include "shaders.h"

void test_instance_queries() {
    g_test = "instance";
    uint32_t n = 0;
    check_vk(vkEnumerateInstanceLayerProperties(&n, nullptr), "vkEnumerateInstanceLayerProperties");
    n = 0;
    check_vk(vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr), "vkEnumerateInstanceExtensionProperties");
    check(vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance") != nullptr, "global vkCreateInstance");
    check(vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties") != nullptr, "global layer enumeration");
}

// Vulkan 1.0 core commands, resolved through vkGetInstanceProcAddr
const char* const kCore10[] = {
    "vkCreateInstance", "vkDestroyInstance", "vkEnumeratePhysicalDevices", "vkGetPhysicalDeviceFeatures",
    "vkGetPhysicalDeviceFormatProperties", "vkGetPhysicalDeviceImageFormatProperties", "vkGetPhysicalDeviceProperties",
    "vkGetPhysicalDeviceQueueFamilyProperties", "vkGetPhysicalDeviceMemoryProperties", "vkGetInstanceProcAddr",
    "vkGetDeviceProcAddr", "vkCreateDevice", "vkDestroyDevice", "vkEnumerateInstanceExtensionProperties",
    "vkEnumerateDeviceExtensionProperties", "vkEnumerateInstanceLayerProperties", "vkEnumerateDeviceLayerProperties",
    "vkGetDeviceQueue", "vkQueueSubmit", "vkQueueWaitIdle", "vkDeviceWaitIdle", "vkAllocateMemory", "vkFreeMemory",
    "vkMapMemory", "vkUnmapMemory", "vkFlushMappedMemoryRanges", "vkInvalidateMappedMemoryRanges", "vkGetDeviceMemoryCommitment",
    "vkBindBufferMemory", "vkBindImageMemory", "vkGetBufferMemoryRequirements", "vkGetImageMemoryRequirements",
    "vkGetImageSparseMemoryRequirements", "vkGetPhysicalDeviceSparseImageFormatProperties", "vkQueueBindSparse", "vkCreateFence",
    "vkDestroyFence", "vkResetFences", "vkGetFenceStatus", "vkWaitForFences", "vkCreateSemaphore", "vkDestroySemaphore",
    "vkCreateEvent", "vkDestroyEvent", "vkGetEventStatus", "vkSetEvent", "vkResetEvent", "vkCreateQueryPool", "vkDestroyQueryPool",
    "vkGetQueryPoolResults", "vkCreateBuffer", "vkDestroyBuffer", "vkCreateBufferView", "vkDestroyBufferView", "vkCreateImage",
    "vkDestroyImage", "vkGetImageSubresourceLayout", "vkCreateImageView", "vkDestroyImageView", "vkCreateShaderModule",
    "vkDestroyShaderModule", "vkCreatePipelineCache", "vkDestroyPipelineCache", "vkGetPipelineCacheData", "vkMergePipelineCaches",
    "vkCreateGraphicsPipelines", "vkCreateComputePipelines", "vkDestroyPipeline", "vkCreatePipelineLayout", "vkDestroyPipelineLayout",
    "vkCreateSampler", "vkDestroySampler", "vkCreateDescriptorSetLayout", "vkDestroyDescriptorSetLayout", "vkCreateDescriptorPool",
    "vkDestroyDescriptorPool", "vkResetDescriptorPool", "vkAllocateDescriptorSets", "vkFreeDescriptorSets", "vkUpdateDescriptorSets",
    "vkCreateFramebuffer", "vkDestroyFramebuffer", "vkCreateRenderPass", "vkDestroyRenderPass", "vkGetRenderAreaGranularity",
    "vkCreateCommandPool", "vkDestroyCommandPool", "vkResetCommandPool", "vkAllocateCommandBuffers", "vkFreeCommandBuffers",
    "vkBeginCommandBuffer", "vkEndCommandBuffer", "vkResetCommandBuffer", "vkCmdBindPipeline", "vkCmdSetViewport", "vkCmdSetScissor",
    "vkCmdSetLineWidth", "vkCmdSetDepthBias", "vkCmdSetBlendConstants", "vkCmdSetDepthBounds", "vkCmdSetStencilCompareMask",
    "vkCmdSetStencilWriteMask", "vkCmdSetStencilReference", "vkCmdBindDescriptorSets", "vkCmdBindIndexBuffer",
    "vkCmdBindVertexBuffers", "vkCmdDraw", "vkCmdDrawIndexed", "vkCmdDrawIndirect", "vkCmdDrawIndexedIndirect", "vkCmdDispatch",
    "vkCmdDispatchIndirect", "vkCmdCopyBuffer", "vkCmdCopyImage", "vkCmdBlitImage", "vkCmdCopyBufferToImage",
    "vkCmdCopyImageToBuffer", "vkCmdUpdateBuffer", "vkCmdFillBuffer", "vkCmdClearColorImage", "vkCmdClearDepthStencilImage",
    "vkCmdClearAttachments", "vkCmdResolveImage", "vkCmdSetEvent", "vkCmdResetEvent", "vkCmdWaitEvents", "vkCmdPipelineBarrier",
    "vkCmdBeginQuery", "vkCmdEndQuery", "vkCmdResetQueryPool", "vkCmdWriteTimestamp", "vkCmdCopyQueryPoolResults",
    "vkCmdPushConstants", "vkCmdBeginRenderPass", "vkCmdNextSubpass", "vkCmdEndRenderPass", "vkCmdExecuteCommands",
};

void test_physical_device() {
    g_test = "physical-device";
    check(VK_API_VERSION_MAJOR(C.props.apiVersion) == 1, "apiVersion major 1");
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(C.phys, &n, nullptr);
    check(n >= 1, "queue family count");
    VkQueueFamilyProperties qf{};
    n = 1;
    vkGetPhysicalDeviceQueueFamilyProperties(C.phys, &n, &qf);
    check((qf.queueFlags & VK_QUEUE_GRAPHICS_BIT) && qf.queueCount >= 1, "graphics queue family");
    check(mem_type(~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != ~0u, "host coherent memory");
    check(mem_type(~0u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != ~0u, "device local memory");
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(C.phys, kColorFmt, &fp);
    check((fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                       VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) ==
              (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
               VK_FORMAT_FEATURE_BLIT_DST_BIT),
          "R8G8B8A8_UNORM optimal features");
    vkGetPhysicalDeviceFormatProperties(C.phys, VK_FORMAT_R32G32_SFLOAT, &fp);
    check(fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT, "R32G32_SFLOAT vertex buffer");
    VkImageFormatProperties ifp;
    check_vk(vkGetPhysicalDeviceImageFormatProperties(C.phys, kColorFmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, &ifp),
             "vkGetPhysicalDeviceImageFormatProperties");
    check(ifp.maxExtent.width >= 4096 && ifp.maxMipLevels >= 13 && (ifp.sampleCounts & VK_SAMPLE_COUNT_1_BIT), "image format limits");
    check(vkGetPhysicalDeviceImageFormatProperties(C.phys, VK_FORMAT_R64G64B64A64_SFLOAT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0, &ifp) == VK_ERROR_FORMAT_NOT_SUPPORTED,
          "unsupported format rejected");
    n = 1;
    vkGetPhysicalDeviceSparseImageFormatProperties(C.phys, kColorFmt, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT,
                                                   VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_TILING_OPTIMAL, &n, nullptr);
    check(true, "sparse image format query");
    n = 0;
    check_vk(vkEnumerateDeviceExtensionProperties(C.phys, nullptr, &n, nullptr), "vkEnumerateDeviceExtensionProperties");
    check_vk(vkEnumerateDeviceLayerProperties(C.phys, &n, nullptr), "vkEnumerateDeviceLayerProperties");
    const VkPhysicalDeviceLimits& l = C.props.limits;
    check(l.maxImageDimension2D >= 4096 && l.maxPushConstantsSize >= 128 && l.maxBoundDescriptorSets >= 4 &&
              l.maxColorAttachments >= 4 && l.maxUniformBufferRange >= 16384 && l.maxVertexInputAttributes >= 16,
          "minimum limits");
    const uint64_t res = uint64_t{l.maxPerStageDescriptorUniformBuffers} + l.maxPerStageDescriptorStorageBuffers +
                         l.maxPerStageDescriptorSampledImages + l.maxPerStageDescriptorStorageImages +
                         l.maxPerStageDescriptorInputAttachments + l.maxColorAttachments;
    char msg[128];
    snprintf(msg, sizeof(msg), "maxPerStageResources %u >= min(128, %llu)", l.maxPerStageResources, static_cast<unsigned long long>(res));
    check(l.maxPerStageResources >= (res < 128 ? res : 128), msg);
}

void test_proc_addr() {
    g_test = "proc-addr";
    int missing = 0;
    for (const char* name : kCore10)
        if (!vkGetInstanceProcAddr(C.inst, name)) {
            ++missing;
            printf("[vksuite] missing %s\n", name);
        }
    check(missing == 0, "all Vulkan 1.0 commands resolve");
    check(vkGetDeviceProcAddr(C.dev, "vkCmdDraw") != nullptr, "device vkCmdDraw");
    check(vkGetDeviceProcAddr(C.dev, "vkQueueSubmit") != nullptr, "device vkQueueSubmit");
    check(vkGetDeviceProcAddr(C.dev, "vkNotACommand") == nullptr, "unknown command is NULL");
    check(vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkDestroyInstance") == nullptr, "instance command needs an instance");
}

// Allocation callbacks: every host allocation made through them is returned.
struct AllocStats {
    int live = 0, total = 0;
};
void* VKAPI_PTR cb_alloc(void* user, size_t size, size_t align, VkSystemAllocationScope) {
    auto* s = static_cast<AllocStats*>(user);
    void* p = aligned_alloc(align < 16 ? 16 : align, (size + 15) & ~size_t{15});
    if (p) ++s->live, ++s->total;
    return p;
}
void* VKAPI_PTR cb_realloc(void* user, void* old, size_t size, size_t align, VkSystemAllocationScope scope) {
    if (!old) return cb_alloc(user, size, align, scope);
    void* p = realloc(old, size);
    return p;
}
void VKAPI_PTR cb_free(void* user, void* p) {
    if (!p) return;
    --static_cast<AllocStats*>(user)->live;
    free(p);
}

void test_allocator() {
    g_test = "allocation-callbacks";
    AllocStats s;
    VkAllocationCallbacks cb{&s, cb_alloc, cb_realloc, cb_free, nullptr, nullptr};
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = 256, bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBuffer b = VK_NULL_HANDLE;
    check_vk(vkCreateBuffer(C.dev, &bci, &cb, &b), "vkCreateBuffer with callbacks");
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.maxLod = 1.0f;
    VkSampler smp = VK_NULL_HANDLE;
    check_vk(vkCreateSampler(C.dev, &sci, &cb, &smp), "vkCreateSampler with callbacks");
    vkDestroySampler(C.dev, smp, &cb);
    vkDestroyBuffer(C.dev, b, &cb);
    check(s.live == 0, "callback allocations freed");
}

void test_memory() {
    g_test = "memory";
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = 4096;
    ai.memoryTypeIndex = mem_type(~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VkDeviceMemory m = VK_NULL_HANDLE;
    check_vk(vkAllocateMemory(C.dev, &ai, nullptr, &m), "vkAllocateMemory");
    void* p = nullptr;
    check_vk(vkMapMemory(C.dev, m, 256, 1024, 0, &p), "vkMapMemory");
    memset(p, 0x5a, 1024);
    const VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, m, 256, VK_WHOLE_SIZE};
    check_vk(vkFlushMappedMemoryRanges(C.dev, 1, &r), "vkFlushMappedMemoryRanges");
    check_vk(vkInvalidateMappedMemoryRanges(C.dev, 1, &r), "vkInvalidateMappedMemoryRanges");
    vkUnmapMemory(C.dev, m);
    vkFreeMemory(C.dev, m, nullptr);
}

void test_buffers() {
    g_test = "buffer-transfers";
    Buf a = make_buffer(1024, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    Buf dl = make_buffer(1024, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
    Buf b = make_buffer(1024, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    memset(a.map, 0, 1024);
    memset(b.map, 0xee, 1024);
    begin();
    vkCmdFillBuffer(C.cmd, a.buf, 0, 256, 0x11223344u);
    const uint32_t upd[4] = {1, 2, 3, 4};
    vkCmdUpdateBuffer(C.cmd, a.buf, 256, sizeof(upd), upd);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    const VkBufferCopy c1{0, 0, 512};
    vkCmdCopyBuffer(C.cmd, a.buf, dl.buf, 1, &c1);
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    const VkBufferCopy c2[2] = {{0, 64, 256}, {256, 0, 16}};
    vkCmdCopyBuffer(C.cmd, dl.buf, b.buf, 2, c2);
    vkCmdFillBuffer(C.cmd, b.buf, 1020, VK_WHOLE_SIZE, 0xabcdef01u);
    submit();
    uint32_t w[4];
    memcpy(w, b.map, 16);
    check(w[0] == 1 && w[3] == 4, "update + copy");
    memcpy(w, b.map + 64, 4);
    check(w[0] == 0x11223344u, "fill + copy");
    memcpy(w, b.map + 316, 4);
    check(w[0] == 0x11223344u, "copy region end");
    check(b.map[320] == 0xee, "outside copy untouched");
    memcpy(w, b.map + 1020, 4);
    check(w[0] == 0xabcdef01u, "fill to VK_WHOLE_SIZE");
    free_buffer(a);
    free_buffer(dl);
    free_buffer(b);
}

void test_clear_copy_image() {
    g_test = "clear-copy-image";
    Img img = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Img dst = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    begin();
    barrier(img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    barrier(dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue cv{};
    cv.float32[0] = 0.2f, cv.float32[1] = 0.4f, cv.float32[2] = 0.6f, cv.float32[3] = 1.0f;
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(C.cmd, img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
    cv.float32[0] = 1, cv.float32[1] = 0, cv.float32[2] = 0;
    vkCmdClearColorImage(C.cmd, dst.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
    barrier(img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkImageCopy ic{};
    ic.srcSubresource = ic.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    ic.srcOffset = {0, 0, 0}, ic.dstOffset = {8, 4, 0}, ic.extent = {4, 6, 1};
    vkCmdCopyImage(C.cmd, img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    submit();
    Rgba px[W * H];
    readback(img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 5, 7, {51, 102, 153, 255});
    readback(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, px);
    expect_px(px, W, 0, 0, {255, 0, 0, 255});
    expect_px(px, W, 8, 4, {51, 102, 153, 255});
    expect_px(px, W, 11, 9, {51, 102, 153, 255});
    expect_px(px, W, 12, 9, {255, 0, 0, 255});
    expect_px(px, W, 11, 10, {255, 0, 0, 255});
    free_image(img);
    free_image(dst);
}

// Regions with gaps between rows and layers in the buffer, at every alignment of small texels, in both directions
void test_copy_rows(VkFormat fmt, uint32_t texel, const char* name) {
    constexpr uint32_t kW = 93, kH = 41, kLayers = 2, kLevels = 2, kGap = 0xee;
    g_test = name;
    const uint32_t w = kW / 2, h = kH / 2, all = w * h * texel;
    Img img = make_image(fmt, kW, kH, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_TILING_OPTIMAL, 0, 1, kLayers, kLevels);
    Buf first = make_buffer(all * kLayers, VK_BUFFER_USAGE_TRANSFER_SRC_BIT), last = make_buffer(all * kLayers, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    uint32_t bad = 0;
    for (uint32_t k = 0; k < 12; ++k) {
        const uint32_t x = k % 5, y = k % 3, cw = w - x - k % 7, ch = h - y - k % 4, rl = cw + k % 6, ih = ch + k % 3, off = k * texel;
        const VkDeviceSize size = off + VkDeviceSize{rl} * ih * kLayers * texel;
        Buf up = make_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT), down = make_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        for (uint32_t i = 0; i < all * kLayers; ++i) first.map[i] = static_cast<uint8_t>(i * 7 + (i >> 8) + k);
        for (uint32_t i = 0; i < size; ++i) up.map[i] = static_cast<uint8_t>(i * 13 + (i >> 8) * 5 + 3 * k), down.map[i] = kGap;
        VkBufferImageCopy whole{}, part{};
        whole.imageSubresource = part.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, kLayers};
        whole.imageExtent = {w, h, 1};
        part.bufferOffset = off, part.bufferRowLength = rl, part.bufferImageHeight = ih;
        part.imageOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0}, part.imageExtent = {cw, ch, 1};
        begin();
        barrier(img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdCopyBufferToImage(C.cmd, first.buf, img.img, VK_IMAGE_LAYOUT_GENERAL, 1, &whole);
        barrier(img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdCopyBufferToImage(C.cmd, up.buf, img.img, VK_IMAGE_LAYOUT_GENERAL, 1, &part);
        barrier(img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdCopyImageToBuffer(C.cmd, img.img, VK_IMAGE_LAYOUT_GENERAL, last.buf, 1, &whole);
        vkCmdCopyImageToBuffer(C.cmd, img.img, VK_IMAGE_LAYOUT_GENERAL, down.buf, 1, &part);
        submit();
        for (uint32_t l = 0; l < kLayers; ++l)
            for (uint32_t i = 0; i < all; ++i) {
                const uint32_t px = i / texel % w, py = i / texel / w;
                const bool in = px >= x && px < x + cw && py >= y && py < y + ch;
                const uint32_t at = in ? off + ((l * ih + py - y) * rl + px - x) * texel + i % texel : 0;
                bad += last.map[l * all + i] != (in ? up.map[at] : first.map[l * all + i]);
            }
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t t = i < off ? 0 : (i - off) / texel;
            const bool in = i >= off && t % rl < cw && t / rl % ih < ch;
            bad += down.map[i] != (in ? up.map[i] : kGap);
        }
        free_buffer(up), free_buffer(down);
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "%u wrong bytes", bad);
    check(!bad, msg);
    free_buffer(first), free_buffer(last), free_image(img);
}

void test_draw() {
    g_test = "render-pass-draw";
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp;
    VkPipeline p = make_pipeline(pd);
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    quad(v, -1, -1, 0, 1, 1, 0, 0);       // left half red
    quad(v + 6, 0, 0, 1, 1, 0, 1, 0);     // bottom right quarter green, tinted below
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_OCCLUSION, qci.queryCount = 1;
    VkQueryPool qp = VK_NULL_HANDLE;
    check_vk(vkCreateQueryPool(C.dev, &qci, nullptr, &qp), "occlusion query pool");
    begin();
    vkCmdResetQueryPool(C.cmd, qp, 0, 1);
    const VkClearValue cc = clear_color(0, 0, 1, 1);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    push(0, 0, 0, kWhite);
    vkCmdBeginQuery(C.cmd, qp, 0, C.features.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    vkCmdEndQuery(C.cmd, qp, 0);
    const float half[4] = {1, 0.5f, 1, 1};
    push(0, 0, 0, half);
    vkCmdDraw(C.cmd, 6, 1, 6, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 4, 4, {255, 0, 0, 255});
    expect_px(px, W, 15, 28, {255, 0, 0, 255});
    expect_px(px, W, 24, 4, {0, 0, 255, 255});
    expect_px(px, W, 24, 24, {0, 128, 0, 255}); // vertex color * push constant tint in the fragment stage
    uint64_t samples = 0;
    check_vk(vkGetQueryPoolResults(C.dev, qp, 0, 1, sizeof(samples), &samples, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
             "occlusion result");
    char msg[96];
    snprintf(msg, sizeof(msg), "occlusion samples of the left half: %llu expected %u", static_cast<unsigned long long>(samples),
             W / 2 * H);
    check(C.features.occlusionQueryPrecise ? samples == W / 2 * H : samples > 0, msg);
    vkDestroyQueryPool(C.dev, qp, nullptr);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
}

// Subpass without attachments: the pipeline's rasterizationSamples count, the area is the framebuffer's
void test_no_attachments(uint32_t n) {
    g_test = n > 1 ? "no-attachments-4x" : "no-attachments-1x";
    if (!(C.props.limits.framebufferNoAttachmentsSampleCounts & n)) {
        check(n != 4, "framebufferNoAttachmentsSampleCounts has the required 4 samples");
        return;
    }
    VkRenderPass rp = make_pass(0, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, nullptr, 0);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp, pd.targets = 0, pd.samples = n;
    VkPipeline p = make_pipeline(pd);
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    quad(v, -1, -1, 0, 1, 1, 0, 0); // left half
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_OCCLUSION, qci.queryCount = 1;
    VkQueryPool qp = VK_NULL_HANDLE;
    check_vk(vkCreateQueryPool(C.dev, &qci, nullptr, &qp), "occlusion query pool");
    begin();
    vkCmdResetQueryPool(C.cmd, qp, 0, 1);
    begin_pass(rp, fb, nullptr, 0);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    push(0, 0, 0, kWhite);
    vkCmdBeginQuery(C.cmd, qp, 0, C.features.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    vkCmdEndQuery(C.cmd, qp, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    uint64_t samples = 0;
    check_vk(vkGetQueryPoolResults(C.dev, qp, 0, 1, sizeof(samples), &samples, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
             "occlusion result");
    char msg[96];
    snprintf(msg, sizeof(msg), "occlusion samples of the left half: %llu expected %u", static_cast<unsigned long long>(samples),
             W / 2 * H * n);
    check(C.features.occlusionQueryPrecise ? samples == W / 2 * H * n : samples > 0, msg);
    vkDestroyQueryPool(C.dev, qp, nullptr);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
}

// variableMultisampleRate: pipelines of 1 and 4 samples in one subpass without attachments, each counting its own
void test_variable_rate() {
    g_test = "variable-multisample-rate";
    if (!C.features.variableMultisampleRate) return;
    check((C.props.limits.framebufferNoAttachmentsSampleCounts & (VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT)) ==
              (VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT), "no-attachment sample counts 1 and 4");
    VkRenderPass rp = make_pass(0, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, nullptr, 0);
    VkPipeline p[2];
    const uint32_t n[2] = {1, 4};
    for (int i = 0; i < 2; ++i) {
        PipeDesc pd;
        pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp, pd.targets = 0, pd.samples = n[i];
        p[i] = make_pipeline(pd);
    }
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    quad(v, -1, -1, 0, 1, 1, 0, 0);    // left half
    quad(v + 6, 0, -1, 1, 1, 1, 0, 0); // right half
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_OCCLUSION, qci.queryCount = 3;
    VkQueryPool qp = VK_NULL_HANDLE;
    check_vk(vkCreateQueryPool(C.dev, &qci, nullptr, &qp), "occlusion query pool");
    const VkQueryControlFlags precise = C.features.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0;
    begin();
    vkCmdResetQueryPool(C.cmd, qp, 0, 3);
    begin_pass(rp, fb, nullptr, 0);
    bind_vb();
    push(0, 0, 0, kWhite);
    // 1, 4 and again 1 sample: the second switch back must not keep the 4
    const uint32_t first[3] = {0, 6, 0};
    for (uint32_t q = 0; q < 3; ++q) {
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p[q == 1]);
        vkCmdBeginQuery(C.cmd, qp, q, precise);
        vkCmdDraw(C.cmd, 6, 1, first[q], 0);
        vkCmdEndQuery(C.cmd, qp, q);
    }
    vkCmdEndRenderPass(C.cmd);
    submit();
    uint64_t s[3] = {};
    check_vk(vkGetQueryPoolResults(C.dev, qp, 0, 3, sizeof(s), s, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
             "occlusion results");
    for (uint32_t q = 0; q < 3; ++q) {
        const uint64_t want = uint64_t{W / 2} * H * (q == 1 ? 4 : 1);
        char msg[96];
        snprintf(msg, sizeof(msg), "draw %u with %u samples counts %llu, expected %llu", q, q == 1 ? 4u : 1u,
                 static_cast<unsigned long long>(s[q]), static_cast<unsigned long long>(want));
        check(precise ? s[q] == want : s[q] > 0, msg);
    }
    vkDestroyQueryPool(C.dev, qp, nullptr);
    for (VkPipeline x : p) vkDestroyPipeline(C.dev, x, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
}

// Cull distances: a primitive with one negative at all its vertices is dropped, one crossing zero is drawn
// whole; 3 clip and 5 cull distances together, the FS reads them
void test_cull_distance() {
    g_test = "cull-distance";
    if (!C.features.shaderCullDistance) {
        check(C.props.limits.maxCullDistances == 0, "no cull distances without shaderCullDistance");
        return;
    }
    check(C.props.limits.maxCullDistances >= 8 && C.props.limits.maxCombinedClipAndCullDistances >= 8, "cull distance limits");
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    VkShaderModule vs = MODULE(kSpv_cull_vert), fs = MODULE(kSpv_cull_frag);
    PipeDesc pd;
    pd.vs = vs, pd.fs = fs, pd.layout = G.push_layout, pd.rp = rp, pd.color_input = false;
    VkPipeline p = make_pipeline(pd);
    if (!check(p != VK_NULL_HANDLE, "pipeline with 3 clip and 5 cull distances")) return;
    // bottom left kept, bottom right culled, top band across the whole width crossing zero
    const float pos[36] = {-1, 0, 0, 0, 0, 1, -1, 0, 0, 1, -1, 1, /**/ 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1,
                           -1, -1, 1, -1, 1, 0, -1, -1, 1, 0, -1, 0};
    memcpy(G.vb.map, pos, sizeof(pos));
    begin();
    const VkClearValue cc = clear_color(0, 0, 1, 1);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    vkCmdDraw(C.cmd, 18, 1, 0, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 4, 24, {0, 0, 64, 255});   // kept, the FS reads cull distance 4 (0.5)
    expect_px(px, W, 24, 24, {0, 0, 255, 255}); // culled: the clear colour
    expect_px(px, W, 4, 4, {255, 0, 255, 255}); // crossing zero, also where x < 0: not clipped (distance 0 is 2)
    expect_px(px, W, 28, 4, {255, 0, 255, 255});
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyShaderModule(C.dev, vs, nullptr);
    vkDestroyShaderModule(C.dev, fs, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
}

// Doubles as vertex attributes, varyings and push constants
void test_doubles() {
    g_test = "doubles";
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(C.phys, VK_FORMAT_R64G64B64A64_SFLOAT, &fp);
    const bool vtx = fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT;
    if (!C.features.shaderFloat64) {
        check(!vtx, "no vertex formats of doubles without shaderFloat64");
        return;
    }
    if (!vtx) {
        printf("[vksuite] skip %s: no vertex formats of doubles\n", g_test);
        return;
    }
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    VkShaderModule vs = MODULE(kSpv_f64_vert), fs = MODULE(kSpv_f64_frag);
    PipeDesc pd;
    pd.vs = vs, pd.fs = fs, pd.layout = G.push_layout, pd.rp = rp, pd.color_fmt = VK_FORMAT_R64G64B64A64_SFLOAT, pd.stride = 40;
    VkPipeline p = make_pipeline(pd);
    if (!check(p != VK_NULL_HANDLE, "pipeline with doubles")) return;
    struct V {
        float pos[2];
        double v[4];
    };
    const float xy[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    for (uint32_t i = 0; i < 3; ++i) {
        const V v{{xy[i][0], xy[i][1]}, {1.0 + 0x1p-40, 1.0 / 3.0, -2.0, 1e300}};
        memcpy(static_cast<uint8_t*>(G.vb.map) + i * 40, &v, 40);
    }
    begin();
    const VkClearValue cc = clear_color(0, 0, 0, 0);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    const double scale[2] = {3.0, 1e-300};
    vkCmdPushConstants(C.cmd, G.push_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(scale), scale);
    vkCmdDraw(C.cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 4, 4, {255, 255, 255, 255});
    expect_px(px, W, 28, 28, {255, 255, 255, 255});
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyShaderModule(C.dev, vs, nullptr);
    vkDestroyShaderModule(C.dev, fs, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
}

// Depth bounds: fragments pass where the stored depth lies in the bounds of the pipeline or of vkCmdSetDepthBounds,
// whatever their own depth, with the depth test off
void test_depth_bounds() {
    g_test = "depth-bounds";
    if (!C.features.depthBounds) {
        printf("[vksuite] skip %s: no depthBounds\n", g_test);
        return;
    }
    const VkFormat zf = C.depth_fmt != VK_FORMAT_UNDEFINED ? C.depth_fmt : C.ds_fmt;
    if (!check(zf != VK_FORMAT_UNDEFINED, "depth format available")) return;
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    Img z = make_image(zf, W, H, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    VkRenderPass rp = make_pass(1, zf);
    const VkImageView views[2] = {rt.view, z.view};
    VkFramebuffer fb = make_fb(rp, views, 2);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp, pd.depth = true, pd.depth_op = VK_COMPARE_OP_ALWAYS;
    VkPipeline pz = make_pipeline(pd);
    pd.depth = false, pd.depth_bounds = true, pd.zmin = 0.5f, pd.zmax = 0.8f;
    VkPipeline pb = make_pipeline(pd);
    pd.dynamic_depth_bounds = true, pd.zmin = 0.0f, pd.zmax = 0.0f;
    VkPipeline pdyn = make_pipeline(pd);
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    quad(v, -1, -1, 0, 1, 1, 0, 0);       // left red
    quad(v + 6, 0, -1, 1, 1, 0, 0, 1);    // right blue
    quad(v + 12, -1, -1, 1, 1, 1, 1, 0);  // full yellow
    quad(v + 18, -1, -1, 1, 1, 0, 1, 0);  // full green
    quad(v + 24, -1, -1, 1, 1, 1, 0, 1);  // full magenta
    begin();
    const VkClearValue cc[2] = {clear_color(0, 0, 0, 1), clear_ds(1.0f, 0)};
    begin_pass(rp, fb, cc, 2);
    bind_vb();
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pz);
    push(0, 0, 0.25f, kWhite);
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    push(0, 0, 0.75f, kWhite);
    vkCmdDraw(C.cmd, 6, 1, 6, 0);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pb); // [0.5, 0.8]: the right half
    push(0, 0, 0.1f, kWhite);
    vkCmdDraw(C.cmd, 6, 1, 12, 0);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pdyn);
    vkCmdSetDepthBounds(C.cmd, 0.0f, 0.3f); // the left half
    vkCmdDraw(C.cmd, 6, 1, 18, 0);
    vkCmdSetDepthBounds(C.cmd, 0.8f, 1.0f); // neither
    vkCmdDraw(C.cmd, 6, 1, 24, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 4, 4, {0, 255, 0, 255});
    expect_px(px, W, 12, 28, {0, 255, 0, 255});
    expect_px(px, W, 20, 4, {255, 255, 0, 255});
    expect_px(px, W, 28, 28, {255, 255, 0, 255});
    const VkPipeline ps[3] = {pz, pb, pdyn};
    for (VkPipeline p : ps) vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(z), free_image(rt);
}

// The depth in gl_FragCoord is that of the fixed function to the last bit, and how that rounds it to 16 and 24 bits
void test_depth_coord() {
    g_test = "depth-coord";
    const VkFormat fmts[3] = {VK_FORMAT_D16_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT};
    VkShaderModule vs = MODULE(kSpv_depth_vert), rd = MODULE(kSpv_depth_read_frag), wr = MODULE(kSpv_depth_write_frag);
    for (const VkFormat f : fmts) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(C.phys, f, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) continue;
        const double steps = f == VK_FORMAT_D16_UNORM ? 65535.0 : f == VK_FORMAT_D24_UNORM_S8_UINT ? 16777215.0 : 0.0;
        constexpr VkImageUsageFlags kColor = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        Img z = make_image(VK_FORMAT_R32_SFLOAT, W, H, kColor), mark = make_image(VK_FORMAT_R32_SFLOAT, W, H, kColor);
        Img ds = make_image(f, W, H, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        VkRenderPass rp = make_pass(2, f, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_FORMAT_R32_SFLOAT);
        const VkImageView views[3] = {z.view, mark.view, ds.view};
        VkFramebuffer fb = make_fb(rp, views, 3);
        PipeDesc pd;
        pd.vs = vs, pd.fs = rd, pd.layout = G.push_layout, pd.rp = rp, pd.targets = 2;
        pd.depth = true, pd.depth_op = VK_COMPARE_OP_ALWAYS;
        VkPipeline pipes[2] = {make_pipeline(pd)};
        pd.fs = wr, pd.depth_op = VK_COMPARE_OP_EQUAL, pd.depth_write = false;
        pipes[1] = make_pipeline(pd);
        Buf out = make_buffer(W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        uint32_t seen = 0, missed = 0, other = 0, far = 0, seed = 1;
        for (uint32_t round = 0; round < 32; ++round) {
            Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
            for (uint32_t i = 0; i < 3; ++i) { // clipped by the depth range, or all in the middle of two steps
                seed = seed * 1664525u + 1013904223u;
                const float at = round ? static_cast<float>(seed >> 8) / 8388608.0f - 0.5f : 0.5f;
                v[i] = {i == 1 ? 3.0f : -1.0f, i == 2 ? 3.0f : -1.0f, at, 0, 0, 0};
            }
            begin();
            const VkClearValue cc[3] = {clear_color(-1, 0, 0, 0), clear_color(-1, 0, 0, 0), clear_ds(1.0f, 0)};
            begin_pass(rp, fb, cc, 3);
            bind_vb();
            for (VkPipeline p : pipes) vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p), vkCmdDraw(C.cmd, 3, 1, 0, 0);
            vkCmdEndRenderPass(C.cmd);
            barrier(ds, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy c{};
            c.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, c.imageExtent = {W, H, 1};
            vkCmdCopyImageToBuffer(C.cmd, ds.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buf, 1, &c);
            submit();
            Rgba zp[W * H], mp[W * H];
            readback(z, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, zp), readback(mark, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, mp);
            for (uint32_t i = 0; i < W * H; ++i) {
                float at, hit;
                memcpy(&at, &zp[i], 4), memcpy(&hit, &mp[i], 4);
                if (at < 0.0f) continue;
                ++seen, missed += hit != 1.0f;
                if (steps == 0.0) continue;
                uint32_t is = 0;
                if (f == VK_FORMAT_D16_UNORM) is = reinterpret_cast<const uint16_t*>(out.map)[i];
                else is = reinterpret_cast<const uint32_t*>(out.map)[i] & 0xffffff;
                const auto near = static_cast<uint32_t>(static_cast<double>(at) * steps + 0.5);
                const uint32_t d = is > near ? is - near : near - is;
                other += d != 0, far = d > far ? d : far;
            }
        }
        char msg[96];
        snprintf(msg, sizeof(msg), "format %u: %u of %u differ", static_cast<uint32_t>(f), missed, seen);
        check(seen > 10000 && !missed, msg);
        if (steps != 0.0) {
            printf("[vksuite] depth-coord: format %u stores %u of %u not as floor(z * n + 0.5)\n", static_cast<uint32_t>(f), other, seen);
            check(far <= 1, "stored depth within one step");
        }
        free_buffer(out);
        for (VkPipeline p : pipes) vkDestroyPipeline(C.dev, p, nullptr);
        vkDestroyFramebuffer(C.dev, fb, nullptr), vkDestroyRenderPass(C.dev, rp, nullptr);
        free_image(ds), free_image(mark), free_image(z);
    }
    vkDestroyShaderModule(C.dev, vs, nullptr), vkDestroyShaderModule(C.dev, rd, nullptr), vkDestroyShaderModule(C.dev, wr, nullptr);
}

// early_fragment_tests with a discard: depth is written and the samples count before the shader discards
void test_early_discard() {
    g_test = "early-discard";
    const VkFormat fmt[3] = {C.ds_fmt, C.depth_fmt, VK_FORMAT_D16_UNORM};
    VkShaderModule fs = MODULE(kSpv_early_discard_frag);
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    quad(v, -1, -1, 1, 1, 1, 0, 0), quad(v + 6, -1, -1, 1, 1, 0, 1, 0);
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_OCCLUSION, qci.queryCount = 1;
    VkQueryPool qp = VK_NULL_HANDLE;
    check_vk(vkCreateQueryPool(C.dev, &qci, nullptr, &qp), "occlusion query pool");
    for (const VkFormat zf : fmt) {
        if (zf == VK_FORMAT_UNDEFINED) continue;
        Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        Img z = make_image(zf, W, H, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        VkRenderPass rp = make_pass(1, zf);
        const VkImageView views[2] = {rt.view, z.view};
        VkFramebuffer fb = make_fb(rp, views, 2);
        PipeDesc pd;
        pd.vs = G.color_vs, pd.fs = fs, pd.layout = G.push_layout, pd.rp = rp, pd.depth = true;
        VkPipeline cut = make_pipeline(pd);
        pd.fs = G.color_fs;
        VkPipeline plain = make_pipeline(pd);
        begin();
        vkCmdResetQueryPool(C.cmd, qp, 0, 1);
        const VkClearValue cc[2] = {clear_color(0, 0, 0, 1), clear_ds(1.0f, 0)};
        begin_pass(rp, fb, cc, 2), bind_vb(), push(0, 0, 0.5f, kWhite);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, cut);
        vkCmdBeginQuery(C.cmd, qp, 0, C.features.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
        vkCmdDraw(C.cmd, 6, 1, 0, 0), vkCmdEndQuery(C.cmd, qp, 0);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, plain);
        push(0, 0, 0.7f, kWhite), vkCmdDraw(C.cmd, 6, 1, 6, 0); // behind, also where the first one was discarded
        vkCmdEndRenderPass(C.cmd), submit();
        Rgba px[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        uint32_t bad = 0;
        for (uint32_t i = 0; i < W * H; ++i) bad += px[i].r != (i & 1 ? 255 : 0) || px[i].g;
        uint64_t n = 0;
        check_vk(vkGetQueryPoolResults(C.dev, qp, 0, 1, sizeof(n), &n, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "occlusion result");
        char msg[96];
        snprintf(msg, sizeof(msg), "format %u: %u wrong pixels, %llu samples of %u", uint32_t(zf), bad, static_cast<unsigned long long>(n), W * H);
        check(!bad && (C.features.occlusionQueryPrecise ? n == W * H : n > 0), msg);
        vkDestroyPipeline(C.dev, cut, nullptr), vkDestroyPipeline(C.dev, plain, nullptr), vkDestroyFramebuffer(C.dev, fb, nullptr);
        vkDestroyRenderPass(C.dev, rp, nullptr), free_image(z), free_image(rt);
    }
    vkDestroyQueryPool(C.dev, qp, nullptr), vkDestroyShaderModule(C.dev, fs, nullptr);
}

void test_depth_stencil() {
    g_test = "depth-stencil";
    const bool stencil = C.ds_fmt != VK_FORMAT_UNDEFINED;
    const VkFormat zf = stencil ? C.ds_fmt : C.depth_fmt;
    if (!check(zf != VK_FORMAT_UNDEFINED, "depth format available")) return;
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    Img z = make_image(zf, W, H, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, zf);
    const VkImageView views[2] = {rt.view, z.view};
    VkFramebuffer fb = make_fb(rp, views, 2);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp, pd.depth = true;
    VkPipeline pz = make_pipeline(pd);
    // stencil pass: write 1 where drawn without touching color, then draw where stencil == 1
    pd.depth = false, pd.stencil = true, pd.write_mask = 0, pd.dynamic_stencil_ref = true;
    pd.st = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xff, 0xff, 0};
    VkPipeline ps_write = stencil ? make_pipeline(pd) : VK_NULL_HANDLE;
    pd.write_mask = 0xf, pd.st = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_EQUAL, 0xff, 0, 0};
    VkPipeline ps_test = stencil ? make_pipeline(pd) : VK_NULL_HANDLE;

    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    quad(v, -1, -1, 1, 1, 0, 1, 0);         // full green
    quad(v + 6, -1, -1, 0, 1, 1, 0, 0);     // left red
    quad(v + 12, 0, -1, 1, 1, 0, 0, 1);     // right blue
    quad(v + 18, -1, -1, 1, 0, 0, 0, 0);    // top half (stencil marker)
    quad(v + 24, -1, -1, 1, 1, 1, 1, 0);    // full yellow
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_OCCLUSION, qci.queryCount = 2;
    VkQueryPool qp = VK_NULL_HANDLE;
    check_vk(vkCreateQueryPool(C.dev, &qci, nullptr, &qp), "occlusion query pool");
    const VkQueryControlFlags qf = C.features.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0;
    begin();
    vkCmdResetQueryPool(C.cmd, qp, 0, 2);
    const VkClearValue cc[2] = {clear_color(0, 0, 0, 1), clear_ds(1.0f, 0)};
    begin_pass(rp, fb, cc, 2);
    bind_vb();
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pz);
    push(0, 0, 0.5f, kWhite);
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    push(0, 0, 0.7f, kWhite); // behind: rejected
    vkCmdBeginQuery(C.cmd, qp, 0, qf);
    vkCmdDraw(C.cmd, 6, 1, 6, 0);
    vkCmdEndQuery(C.cmd, qp, 0);
    push(0, 0, 0.2f, kWhite); // in front: drawn
    vkCmdBeginQuery(C.cmd, qp, 1, qf);
    vkCmdDraw(C.cmd, 6, 1, 12, 0);
    vkCmdEndQuery(C.cmd, qp, 1);
    if (stencil) {
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ps_write);
        vkCmdSetStencilReference(C.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 1);
        vkCmdSetStencilCompareMask(C.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xff);
        vkCmdSetStencilWriteMask(C.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xff);
        push(0, 0, 0, kWhite);
        vkCmdDraw(C.cmd, 6, 1, 18, 0);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ps_test);
        vkCmdSetStencilReference(C.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 1);
        vkCmdSetStencilCompareMask(C.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xff);
        vkCmdSetStencilWriteMask(C.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xff);
        vkCmdDraw(C.cmd, 6, 1, 24, 0);
    }
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    if (stencil) {
        expect_px(px, W, 4, 4, {255, 255, 0, 255});
        expect_px(px, W, 28, 4, {255, 255, 0, 255});
    }
    expect_px(px, W, 4, 28, {0, 255, 0, 255});
    expect_px(px, W, 28, 28, {0, 0, 255, 255});
    uint64_t samples[2] = {~0ull, 0};
    check_vk(vkGetQueryPoolResults(C.dev, qp, 0, 2, sizeof(samples), samples, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
             "occlusion result");
    char msg[96];
    snprintf(msg, sizeof(msg), "occlusion samples of the depth-rejected half: %llu", static_cast<unsigned long long>(samples[0]));
    check(samples[0] == 0, msg);
    snprintf(msg, sizeof(msg), "occlusion samples of the right half in front: %llu expected %u",
             static_cast<unsigned long long>(samples[1]), W / 2 * H);
    check(C.features.occlusionQueryPrecise ? samples[1] == W / 2 * H : samples[1] > 0, msg);
    vkDestroyQueryPool(C.dev, qp, nullptr);
    vkDestroyPipeline(C.dev, pz, nullptr);
    vkDestroyPipeline(C.dev, ps_write, nullptr);
    vkDestroyPipeline(C.dev, ps_test, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(z);
    free_image(rt);
}

void test_depth_clear_copy() {
    g_test = "depth-clear-copy";
    const VkFormat zf = C.depth_fmt;
    if (zf == VK_FORMAT_UNDEFINED) return;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(C.phys, zf, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) return;
    Img z = make_image(zf, 8, 8, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Buf rb = make_buffer(8 * 8 * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    begin();
    barrier(z, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearDepthStencilValue dv{0.5f, 0};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(C.cmd, z.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dv, 1, &range);
    barrier(z, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, r.imageExtent = {8, 8, 1};
    vkCmdCopyImageToBuffer(C.cmd, z.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, &r);
    submit();
    if (zf == VK_FORMAT_D32_SFLOAT) {
        float f;
        memcpy(&f, rb.map + 4 * 9, 4);
        check(f == 0.5f, "D32 depth 0.5");
    } else {
        uint16_t u;
        memcpy(&u, rb.map + 2 * 9, 2);
        check(u >= 32767 && u <= 32768, "D16 depth 0.5");
    }
    free_buffer(rb);
    free_image(z);
}

void test_ubo_dynamic() {
    g_test = "uniform-buffer-dynamic";
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    const VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 1, lci.pBindings = &b;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    check_vk(vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl), "vkCreateDescriptorSetLayout");
    const VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushBlock)};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl, plci.pushConstantRangeCount = 1, plci.pPushConstantRanges = &pcr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, pci.maxSets = 2, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE, set2 = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    const VkDeviceSize align = C.props.limits.minUniformBufferOffsetAlignment;
    const VkDeviceSize stride = align > 16 ? align : 16;
    Buf ubo = make_buffer(stride * 2, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const float c0[4] = {0, 1, 0, 1}, c1[4] = {1, 0, 1, 1};
    memcpy(ubo.map, c0, 16);
    memcpy(ubo.map + stride, c1, 16);
    const VkDescriptorBufferInfo bi{ubo.buf, 0, 16};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, w.pBufferInfo = &bi;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
    // copy into a second set, then free it again
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set2), "second set");
    VkCopyDescriptorSet cp{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
    cp.srcSet = set, cp.dstSet = set2, cp.descriptorCount = 1;
    vkUpdateDescriptorSets(C.dev, 0, nullptr, 1, &cp);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.ubo_fs, pd.layout = layout, pd.rp = rp;
    VkPipeline p = make_pipeline(pd);
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    quad(v, -1, -1, 0, 1, 0, 0, 0);
    quad(v + 6, 0, -1, 1, 1, 0, 0, 0);
    begin();
    const VkClearValue cc = clear_color(0, 0, 0, 1);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    PushBlock pb{0, 0, 0, 0, {1, 1, 1, 1}};
    vkCmdPushConstants(C.cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pb), &pb);
    uint32_t off = 0;
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 1, &off);
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    off = static_cast<uint32_t>(stride);
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set2, 1, &off);
    vkCmdDraw(C.cmd, 6, 1, 6, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 4, 16, {0, 255, 0, 255});
    expect_px(px, W, 28, 16, {255, 0, 255, 255});
    check_vk(vkFreeDescriptorSets(C.dev, pool, 1, &set2), "vkFreeDescriptorSets");
    check_vk(vkResetDescriptorPool(C.dev, pool, 0), "vkResetDescriptorPool");
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    free_buffer(ubo);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
}


void test_texture() {
    g_test = "texture";
    Img tex = make_checker();
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST, sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler smp = VK_NULL_HANDLE;
    check_vk(vkCreateSampler(C.dev, &sci, nullptr, &smp), "vkCreateSampler");
    // combined: binding 1 with an immutable sampler; separate: image binding 0, sampler binding 1
    const VkDescriptorSetLayoutBinding cb{1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &smp};
    const VkDescriptorSetLayoutBinding sb[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 1, lci.pBindings = &cb;
    VkDescriptorSetLayout dsl[2]{};
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl[0]);
    lci.bindingCount = 2, lci.pBindings = sb;
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl[1]);
    VkPipelineLayout layout[2]{};
    for (int i = 0; i < 2; ++i) {
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1, plci.pSetLayouts = &dsl[i];
        vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout[i]);
    }
    const VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1},
                                        {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 2, pci.poolSizeCount = 3, pci.pPoolSizes = ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 2, sai.pSetLayouts = dsl;
    VkDescriptorSet sets[2]{};
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, sets), "vkAllocateDescriptorSets");
    const VkDescriptorImageInfo ii{VK_NULL_HANDLE, tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo si{smp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet w[3]{};
    for (auto& x : w) x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.descriptorCount = 1;
    w[0].dstSet = sets[0], w[0].dstBinding = 1, w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[0].pImageInfo = &ii;
    w[1].dstSet = sets[1], w[1].dstBinding = 0, w[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, w[1].pImageInfo = &ii;
    w[2].dstSet = sets[1], w[2].dstBinding = 1, w[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, w[2].pImageInfo = &si;
    vkUpdateDescriptorSets(C.dev, 3, w, 0, nullptr);
    PipeDesc pd;
    pd.vs = G.tex_vs, pd.fs = G.tex_fs, pd.layout = layout[0], pd.rp = rp, pd.color_input = false;
    VkPipeline p[2]{};
    p[0] = make_pipeline(pd);
    pd.fs = G.sep_fs, pd.layout = layout[1];
    p[1] = make_pipeline(pd);
    const float pos[12] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    for (int i = 0; i < 2; ++i) {
        memcpy(G.vb.map, pos, sizeof(pos));
        begin();
        const VkClearValue cc = clear_color(0, 0, 0, 0);
        begin_pass(rp, fb, &cc, 1);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p[i]);
        vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout[i], 0, 1, &sets[i], 0, nullptr);
        bind_vb();
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
        vkCmdEndRenderPass(C.cmd);
        submit();
        Rgba px[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        check_quadrants(px, i ? "texture-separate-sampler" : "texture-combined-immutable");
    }
    for (VkPipeline x : p) vkDestroyPipeline(C.dev, x, nullptr);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    for (int i = 0; i < 2; ++i) {
        vkDestroyPipelineLayout(C.dev, layout[i], nullptr);
        vkDestroyDescriptorSetLayout(C.dev, dsl[i], nullptr);
    }
    vkDestroySampler(C.dev, smp, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
    free_image(tex);
}

// One mirrored copy of the texture at each side and its edge beyond (VK_KHR_sampler_mirror_clamp_to_edge)
void test_mirror_clamp() {
    g_test = "mirror-clamp-to-edge";
    Img tex = make_checker();
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST, sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    VkSampler smp = VK_NULL_HANDLE;
    check_vk(vkCreateSampler(C.dev, &sci, nullptr, &smp), "vkCreateSampler");
    const VkDescriptorSetLayoutBinding lb{1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &smp};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 1, lci.pBindings = &lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl);
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    const VkDescriptorImageInfo ii{VK_NULL_HANDLE, tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.dstBinding = 1, w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w.pImageInfo = &ii;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
    VkShaderModule fs = MODULE(kSpv_wrap_frag);
    PipeDesc pd;
    pd.vs = G.tex_vs, pd.fs = fs, pd.layout = layout, pd.rp = rp, pd.color_input = false;
    VkPipeline p = make_pipeline(pd);
    const float pos[6] = {-1, -1, 3, -1, -1, 3};
    memcpy(G.vb.map, pos, sizeof(pos));
    begin();
    const VkClearValue cc = clear_color(0, 0, 0, 0);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    bind_vb();
    vkCmdDraw(C.cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    const Rgba texels[4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}};
    const auto first = [](uint32_t i) { return i / 2 == 7 || i / 2 == 8; }; // texels -1 and 0
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) expect_px(px, W, x, y, texels[(first(y) ? 0 : 2) + (first(x) ? 0 : 1)]);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyShaderModule(C.dev, fs, nullptr);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    vkDestroySampler(C.dev, smp, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
    free_image(tex);
}

// Layer views of a 4-layer image, an array view of a 2D image and an unnormalized sampler.
void test_image_views() {
    g_test = "image-views";
    Img arr;
    arr.fmt = kColorFmt, arr.w = arr.h = 2;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = kColorFmt, ci.extent = {2, 2, 1}, ci.mipLevels = 1, ci.arrayLayers = 4;
    ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!check_vk(vkCreateImage(C.dev, &ci, nullptr, &arr.img), "vkCreateImage 4 layers")) return;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(C.dev, arr.img, &req);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size, mai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(C.dev, &mai, nullptr, &arr.mem);
    vkBindImageMemory(C.dev, arr.img, arr.mem, 0);
    const float cols[4][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 0, 1}};
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = 0, b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = arr.img, b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 4};
    begin();
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    for (uint32_t l = 0; l < 4; ++l) {
        VkClearColorValue cv;
        memcpy(cv.float32, cols[l], sizeof(cv.float32));
        const VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, l, 1};
        vkCmdClearColorImage(C.cmd, arr.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &r);
    }
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    submit();
    Img chk = make_checker();
    VkImageView views[3]{};
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.format = kColorFmt;
    vi.image = arr.img, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 3, 1};
    check_vk(vkCreateImageView(C.dev, &vi, nullptr, &views[0]), "2D view of layer 3");
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 2, 2};
    check_vk(vkCreateImageView(C.dev, &vi, nullptr, &views[1]), "array view of layers 2-3");
    vi.image = chk.img, vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check_vk(vkCreateImageView(C.dev, &vi, nullptr, &views[2]), "array view of a 2D image");
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST, sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler smp[2]{};
    check_vk(vkCreateSampler(C.dev, &sci, nullptr, &smp[0]), "vkCreateSampler");
    sci.unnormalizedCoordinates = VK_TRUE;
    check_vk(vkCreateSampler(C.dev, &sci, nullptr, &smp[1]), "vkCreateSampler unnormalized");
    const VkDescriptorSetLayoutBinding lb{1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 1, lci.pBindings = &lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl);
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 4, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    const VkDescriptorSetLayout dsls[4] = {dsl, dsl, dsl, dsl};
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 4, sai.pSetLayouts = dsls;
    VkDescriptorSet sets[4]{};
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, sets), "vkAllocateDescriptorSets");
    const VkDescriptorImageInfo ii[4] = {{smp[0], views[0], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                         {smp[0], views[1], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                         {smp[0], views[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                         {smp[1], chk.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet w[4]{};
    for (int i = 0; i < 4; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstSet = sets[i], w[i].dstBinding = 1;
        w[i].descriptorCount = 1, w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(C.dev, 4, w, 0, nullptr);
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = G.tex_vs, pd.layout = layout, pd.rp = rp, pd.color_input = false;
    const VkShaderModule fs[4] = {G.tex_fs, G.arr_fs, G.arr_fs, G.unorm_fs};
    const char* names[4] = {"2D view of an array layer", "array view of two layers", "array view of a 2D image",
                            "unnormalized sampler"};
    const float pos[12] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    for (int i = 0; i < 4; ++i) {
        pd.fs = fs[i];
        VkPipeline p = make_pipeline(pd);
        memcpy(G.vb.map, pos, sizeof(pos));
        begin();
        const VkClearValue cc = clear_color(0, 0, 0, 0);
        begin_pass(rp, fb, &cc, 1);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[i], 0, nullptr);
        bind_vb();
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
        vkCmdEndRenderPass(C.cmd);
        submit();
        Rgba px[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        if (i < 2) {
            g_test = names[i];
            const float* c = cols[i ? 2 : 3];
            const Rgba want{static_cast<uint8_t>(c[0] * 255), static_cast<uint8_t>(c[1] * 255), static_cast<uint8_t>(c[2] * 255), 255};
            expect_px(px, W, 4, 4, want);
            expect_px(px, W, 28, 28, want);
        } else {
            check_quadrants(px, names[i]);
            // texel coordinate 0.78 stays in texel 0, normalized it would be texel 1
            if (i == 3) expect_px(px, W, 12, 4, {255, 0, 0, 255}), expect_px(px, W, 12, 28, {0, 0, 255, 255});
        }
        vkDestroyPipeline(C.dev, p, nullptr);
    }
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    for (VkSampler x : smp) vkDestroySampler(C.dev, x, nullptr);
    for (VkImageView v : views) vkDestroyImageView(C.dev, v, nullptr);
    free_image(chk);
    free_image(arr);
}

// Stripes squeezed 16:1 along their length: grey from the mipmaps, distinct with anisotropic filtering
void test_anisotropy() {
    g_test = "anisotropic-filter";
    const float most = C.props.limits.maxSamplerAnisotropy;
    if (!C.features.samplerAnisotropy) return void(check(most == 1.0f, "limit without the feature"));
    if (!check(most >= 16.0f, "limit of at least 16")) return; // required of implementations with the feature
    constexpr uint32_t kH = H * 16, kLevels = 10;
    Img tex;
    tex.fmt = kColorFmt, tex.w = W, tex.h = kH;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = kColorFmt, ci.extent = {W, kH, 1}, ci.mipLevels = kLevels, ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT, ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!check_vk(vkCreateImage(C.dev, &ci, nullptr, &tex.img), "vkCreateImage with mipmaps")) return;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(C.dev, tex.img, &req);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size, mai.memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(C.dev, &mai, nullptr, &tex.mem);
    vkBindImageMemory(C.dev, tex.img, tex.mem, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = tex.img, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = kColorFmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kLevels, 0, 1};
    check_vk(vkCreateImageView(C.dev, &vi, nullptr, &tex.view), "view with mipmaps");
    Buf st = make_buffer(W * kH * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    for (uint32_t i = 0; i < W * kH; ++i) memset(static_cast<uint8_t*>(st.map) + i * 4, (i & 2) ? 255 : 0, 4);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = tex.img, b.subresourceRange = vi.subresourceRange;
    begin();
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, c.imageExtent = {W, kH, 1};
    vkCmdCopyBufferToImage(C.cmd, st.buf, tex.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    const VkClearColorValue grey{{0.5f, 0.5f, 0.5f, 1.0f}};
    const VkImageSubresourceRange small{VK_IMAGE_ASPECT_COLOR_BIT, 1, kLevels - 1, 0, 1};
    vkCmdClearColorImage(C.cmd, tex.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &grey, 1, &small);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    submit();
    free_buffer(st);

    const VkDescriptorSetLayoutBinding lb{1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 1, lci.pBindings = &lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl);
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = G.tex_vs, pd.fs = G.tex_fs, pd.layout = layout, pd.rp = rp, pd.color_input = false;
    VkPipeline p = make_pipeline(pd);
    const float pos[12] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    int spread[2]{};
    for (int k = 0; k < 2; ++k) {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR, sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxLod = VK_LOD_CLAMP_NONE, sci.anisotropyEnable = k ? VK_TRUE : VK_FALSE, sci.maxAnisotropy = most;
        VkSampler smp = VK_NULL_HANDLE;
        check_vk(vkCreateSampler(C.dev, &sci, nullptr, &smp), "vkCreateSampler");
        const VkDescriptorImageInfo ii{smp, tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set, w.dstBinding = 1, w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w.pImageInfo = &ii;
        vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
        memcpy(G.vb.map, pos, sizeof(pos));
        begin();
        const VkClearValue cc = clear_color(0, 0, 0, 0);
        begin_pass(rp, fb, &cc, 1);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        bind_vb();
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
        vkCmdEndRenderPass(C.cmd);
        submit();
        Rgba px[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        int lo = 255, hi = 0;
        for (uint32_t x = 0; x < W; ++x) {
            const int v = px[H / 2 * W + x].r;
            lo = v < lo ? v : lo, hi = v > hi ? v : hi;
        }
        spread[k] = hi - lo;
        vkDestroySampler(C.dev, smp, nullptr);
    }
    if (!check(spread[0] < 16 && spread[1] > 160, "stripes")) printf("  contrast %d without, %d with the filter\n", spread[0], spread[1]);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    free_image(tex);
}
