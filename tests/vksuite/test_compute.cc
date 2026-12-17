// Vulkan 1.0 conformance suite: compute, pipeline statistics and storage-graphics tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vksuite_priv.h"
#include "shaders.h"

// --- Compute ---

bool g_compute = false; // queue family 0 supports compute

// Compute pipeline over one descriptor set, binding i of type types[i], and push constants of `push` bytes
struct CsPipe {
    VkShaderModule mod = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
};

CsPipe make_cs(const uint32_t* code, size_t bytes, const VkDescriptorType* types, uint32_t n, uint32_t push,
               const VkSpecializationInfo* spec = nullptr, const uint32_t* counts = nullptr) {
    CsPipe c;
    c.mod = module(code, bytes);
    auto* lb = static_cast<VkDescriptorSetLayoutBinding*>(calloc(n, sizeof(VkDescriptorSetLayoutBinding)));
    auto* ps = static_cast<VkDescriptorPoolSize*>(calloc(n, sizeof(VkDescriptorPoolSize)));
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t cnt = counts ? counts[i] : 1;
        lb[i] = {i, types[i], cnt, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        ps[i] = {types[i], cnt};
    }
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = n, lci.pBindings = lb;
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &c.dsl);
    const VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &c.dsl, plci.pushConstantRangeCount = push ? 1 : 0, plci.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &c.layout);
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = n, pci.pPoolSizes = ps;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &c.pool);
    free(lb), free(ps);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = c.pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &c.dsl;
    vkAllocateDescriptorSets(C.dev, &sai, &c.set);
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT, ci.stage.module = c.mod, ci.stage.pName = "main";
    ci.stage.pSpecializationInfo = spec, ci.layout = c.layout;
    check_vk(vkCreateComputePipelines(C.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &c.pipe), "vkCreateComputePipelines");
    return c;
}

void cs_buffer(const CsPipe& c, uint32_t binding, VkDescriptorType type, const Buf& b, VkDeviceSize off, VkDeviceSize range) {
    const VkDescriptorBufferInfo bi{b.buf, off, range};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = c.set, w.dstBinding = binding, w.descriptorCount = 1, w.descriptorType = type, w.pBufferInfo = &bi;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
}

void cs_image(const CsPipe& c, uint32_t binding, VkImageView view) {
    const VkDescriptorImageInfo ii{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = c.set, w.dstBinding = binding, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
}

void cs_texel(const CsPipe& c, uint32_t binding, VkBufferView view) {
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = c.set, w.dstBinding = binding, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    w.pTexelBufferView = &view;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
}

VkBufferView buffer_view(const Buf& b, VkFormat fmt, VkDeviceSize off, VkDeviceSize range) {
    VkBufferViewCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    ci.buffer = b.buf, ci.format = fmt, ci.offset = off, ci.range = range;
    VkBufferView v = VK_NULL_HANDLE;
    check_vk(vkCreateBufferView(C.dev, &ci, nullptr, &v), "vkCreateBufferView");
    return v;
}

void free_cs(CsPipe& c) {
    vkDestroyPipeline(C.dev, c.pipe, nullptr);
    vkDestroyDescriptorPool(C.dev, c.pool, nullptr);
    vkDestroyPipelineLayout(C.dev, c.layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, c.dsl, nullptr);
    vkDestroyShaderModule(C.dev, c.mod, nullptr);
    c = CsPipe{};
}

void bind_cs(const CsPipe& c, const uint32_t* dyn = nullptr, uint32_t ndyn = 0) {
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe);
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.layout, 0, 1, &c.set, ndyn, dyn);
}

// Shader writes visible to later shader, indirect, transfer and host reads
void cs_memory_barrier() {
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT |
                      VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                             VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &b, 0, nullptr, 0, nullptr);
}

void test_compute_limits() {
    g_test = "compute-limits";
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(C.phys, &n, nullptr);
    VkQueueFamilyProperties qf{};
    n = 1;
    vkGetPhysicalDeviceQueueFamilyProperties(C.phys, &n, &qf);
    g_compute = qf.queueFlags & VK_QUEUE_COMPUTE_BIT;
    // Vulkan 1.0: a graphics queue family of some device must also support compute
    check(g_compute, "queue family 0 supports compute");
    if (!g_compute) return;
    const VkPhysicalDeviceLimits& l = C.props.limits;
    check(l.maxComputeSharedMemorySize >= 16384, "maxComputeSharedMemorySize >= 16384");
    check(l.maxComputeWorkGroupInvocations >= 128, "maxComputeWorkGroupInvocations >= 128");
    check(l.maxComputeWorkGroupCount[0] >= 65535 && l.maxComputeWorkGroupCount[1] >= 65535 && l.maxComputeWorkGroupCount[2] >= 65535,
          "maxComputeWorkGroupCount >= 65535");
    check(l.maxComputeWorkGroupSize[0] >= 128 && l.maxComputeWorkGroupSize[1] >= 128 && l.maxComputeWorkGroupSize[2] >= 64,
          "maxComputeWorkGroupSize >= (128, 128, 64)");
    check(l.maxPerStageDescriptorStorageBuffers >= 4 && l.maxPerStageDescriptorStorageImages >= 4, "storage descriptors >= 4");
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(C.phys, VK_FORMAT_R32_UINT, &fp);
    check(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT, "R32_UINT storage image atomics");
}

void test_compute_ssbo() {
    g_test = "compute-ssbo";
    if (!g_compute) return;
    const VkDescriptorType t[2] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC};
    CsPipe c = make_cs(kSpv_ssbo_comp, sizeof(kSpv_ssbo_comp), t, 2, 8);
    constexpr uint32_t kN = 100, kOff = 256;
    Buf src = make_buffer(kN * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buf dst = make_buffer(kOff + 16 + 128 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    auto* s = reinterpret_cast<uint32_t*>(src.map);
    for (uint32_t i = 0; i < kN; ++i) s[i] = i * 7 + 1;
    memset(dst.map, 0xab, dst.size);
    cs_buffer(c, 0, t[0], src, 0, VK_WHOLE_SIZE);
    cs_buffer(c, 1, t[1], dst, 0, 16 + 128 * 16);
    const uint32_t push[2] = {3, 5}, dyn = kOff;
    begin();
    bind_cs(c, &dyn, 1);
    vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
    vkCmdDispatch(C.cmd, 4, 1, 1);
    cs_memory_barrier();
    submit();
    const auto* d = reinterpret_cast<const uint32_t*>(dst.map + kOff);
    check(d[0] == kN, "runtime array length of the bound range");
    bool good = true;
    for (uint32_t i = 0; i < 128; ++i) {
        const uint32_t* v = d + 4 + i * 4;
        if (i < kN) good &= v[0] == (i * 7 + 1) * 3 + 5 && v[1] == i && v[2] == i / 32 && v[3] == i % 32;
        else good &= v[0] == 0xababababu;
    }
    check(good, "storage buffer results and ids");
    check(dst.map[0] == 0xab && dst.map[kOff - 1] == 0xab, "bytes before the dynamic offset untouched");
    free_buffer(src);
    free_buffer(dst);
    free_cs(c);
}

// What the host writes before it sets an event reaches a descriptor that was bound before the wait
void test_compute_event() {
    g_test = "compute-event";
    if (!g_compute) return;
    const VkDescriptorType t[2] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    CsPipe c = make_cs(kSpv_ssbo_comp, sizeof(kSpv_ssbo_comp), t, 2, 8);
    Buf src = make_buffer(128, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT), dst = make_buffer(16 + 32 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    auto* s = reinterpret_cast<uint32_t*>(src.map);
    const auto* v = reinterpret_cast<const uint32_t*>(dst.map) + 4;
    for (uint32_t i = 0; i < 32; ++i) s[i] = i;
    memset(dst.map, 0, static_cast<size_t>(dst.size));
    cs_buffer(c, 0, t[0], src, 0, VK_WHOLE_SIZE), cs_buffer(c, 1, t[1], dst, 0, VK_WHOLE_SIZE);
    const VkEventCreateInfo eci{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent go = VK_NULL_HANDLE, ran = VK_NULL_HANDLE;
    vkCreateEvent(C.dev, &eci, nullptr, &go), vkCreateEvent(C.dev, &eci, nullptr, &ran);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    const uint32_t push[2] = {2, 1};
    begin();
    bind_cs(c);
    vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
    vkCmdDispatch(C.cmd, 1, 1, 1);
    cs_memory_barrier();
    vkCmdSetEvent(C.cmd, ran, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    vkCmdWaitEvents(C.cmd, 1, &go, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 1, &mb, 0, nullptr, 0, nullptr);
    vkCmdDispatch(C.cmd, 1, 1, 1);
    cs_memory_barrier();
    vkEndCommandBuffer(C.cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &C.cmd;
    vkResetFences(C.dev, 1, &C.fence);
    check_vk(vkQueueSubmit(C.queue, 1, &si, C.fence), "submit");
    check(event_soon(ran), "event of the first dispatch");
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 32; ++i) bad += v[i * 4] != i * 2 + 1, s[i] = i + 1000;
    check(!bad, "results of the first dispatch");
    vkSetEvent(C.dev, go);
    check_vk(vkWaitForFences(C.dev, 1, &C.fence, VK_TRUE, UINT64_MAX), "fence");
    for (uint32_t i = 0; i < 32; ++i) bad += v[i * 4] != (i + 1000) * 2 + 1;
    check(!bad, "second dispatch reads what the host wrote");
    vkDestroyEvent(C.dev, go, nullptr), vkDestroyEvent(C.dev, ran, nullptr);
    free_buffer(src), free_buffer(dst);
    free_cs(c);
}

void test_compute_shared() {
    g_test = "compute-shared";
    if (!g_compute) return;
    const VkDescriptorType t[2] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    CsPipe c = make_cs(kSpv_shared_comp, sizeof(kSpv_shared_comp), t, 2, 0);
    constexpr uint32_t kGroups = 5;
    Buf b = make_buffer(kGroups * 64 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buf r = make_buffer(kGroups * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    auto* v = reinterpret_cast<uint32_t*>(b.map);
    for (uint32_t i = 0; i < kGroups * 64; ++i) v[i] = (i * 37) % 101;
    cs_buffer(c, 0, t[0], b, 0, VK_WHOLE_SIZE);
    cs_buffer(c, 1, t[1], r, 0, VK_WHOLE_SIZE);
    begin();
    bind_cs(c);
    vkCmdDispatch(C.cmd, kGroups, 1, 1);
    cs_memory_barrier();
    submit();
    const auto* res = reinterpret_cast<const uint32_t*>(r.map);
    char msg[160] = "workgroup sums and shared atomic counts";
    bool good = true;
    for (uint32_t g = 0; g < kGroups; ++g) {
        uint32_t sum = 0, odd = 0;
        for (uint32_t i = 0; i < 64; ++i) sum += v[g * 64 + i], odd += v[g * 64 + i] & 1;
        if (good && (res[2 * g] != sum || res[2 * g + 1] != odd))
            snprintf(msg, sizeof(msg), "workgroup sums and shared atomic counts: group %u got %u %u, want %u %u (counts %u %u %u %u %u)",
                     g, res[2 * g], res[2 * g + 1], sum, odd, res[1], res[3], res[5], res[7], res[9]);
        good &= res[2 * g] == sum && res[2 * g + 1] == odd;
    }
    check(good, msg);
    free_buffer(b);
    free_buffer(r);
    free_cs(c);
}

void test_compute_shared_atomics() {
    g_test = "compute-shared-atomics";
    if (!g_compute) return;
    const VkDescriptorType t = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    CsPipe c = make_cs(kSpv_satomic_comp, sizeof(kSpv_satomic_comp), &t, 1, 0);
    constexpr uint32_t kGroups = 5;
    Buf r = make_buffer(kGroups * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    memset(r.map, 0xee, r.size);
    cs_buffer(c, 0, t, r, 0, VK_WHOLE_SIZE);
    begin();
    bind_cs(c);
    vkCmdDispatch(C.cmd, kGroups, 1, 1);
    cs_memory_barrier();
    submit();
    const auto* v = reinterpret_cast<const uint32_t*>(r.map);
    bool good = true;
    for (uint32_t g = 0; g < kGroups; ++g) good &= v[2 * g] == 64 && v[2 * g + 1] == 32;
    char msg[160];
    snprintf(msg, sizeof(msg), "64 and 32 per group, got %u %u, %u %u, %u %u, %u %u, %u %u", v[0], v[1], v[2], v[3], v[4], v[5],
             v[6], v[7], v[8], v[9]);
    check(good, msg);
    free_buffer(r);
    free_cs(c);
}

void test_compute_atomics() {
    g_test = "compute-atomics";
    if (!g_compute) return;
    const VkDescriptorType t = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    CsPipe c = make_cs(kSpv_atomic_comp, sizeof(kSpv_atomic_comp), &t, 1, 0);
    Buf b = make_buffer(14 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    auto* v = reinterpret_cast<uint32_t*>(b.map);
    memset(v, 0, b.size);
    v[1] = 1000, v[2] = static_cast<uint32_t>(-1000), v[5] = 0xffffffffu;
    cs_buffer(c, 0, t, b, 0, VK_WHOLE_SIZE);
    begin();
    bind_cs(c);
    vkCmdDispatch(C.cmd, 4, 2, 1);
    cs_memory_barrier();
    submit();
    uint32_t xr = 0, bits = 0, mod[7] = {};
    for (uint32_t id = 0; id < 128; ++id) xr ^= id * 2654435761u, bits |= 1u << (id & 31), ++mod[id % 7];
    check(v[0] == 128, "atomicAdd count");
    check(static_cast<int32_t>(v[1]) == 50 - 127 && static_cast<int32_t>(v[2]) == 127 - 3, "atomicMin / atomicMax (signed)");
    check(v[3] == bits && v[4] == xr, "atomicOr / atomicXor");
    check(v[5] < 128 && v[6] == 1, "atomicCompSwap has one winner");
    bool good = true;
    for (uint32_t k = 0; k < 7; ++k) good &= v[7 + k] == mod[k];
    check(good, "atomicAdd on indexed counters");
    free_buffer(b);
    free_cs(c);
}

void test_compute_image() {
    g_test = "compute-image";
    if (!g_compute) return;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(C.phys, kColorFmt, &fp);
    if (!check(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, "RGBA8 storage images")) return;
    const VkDescriptorType t[2] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    CsPipe c = make_cs(kSpv_image_comp, sizeof(kSpv_image_comp), t, 2, 4);
    Img img = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    Img hist = make_image(VK_FORMAT_R32_UINT, 4, 1,
                          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    cs_image(c, 0, img.view);
    cs_image(c, 1, hist.view);
    begin();
    barrier(img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    barrier(hist, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkClearColorValue zero{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(C.cmd, hist.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    barrier(hist, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    bind_cs(c);
    for (uint32_t pass = 0; pass < 2; ++pass) {
        vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &pass);
        vkCmdDispatch(C.cmd, W / 8, H / 8, 1);
        cs_memory_barrier();
    }
    submit();
    Rgba px[W * H];
    readback(img, VK_IMAGE_LAYOUT_GENERAL, px);
    expect_px(px, W, 0, 0, {0, 0, 127, 255}, 1);
    expect_px(px, W, 5, 17, {17, 5, 127, 255}, 1);
    expect_px(px, W, 31, 30, {30, 31, 127, 255}, 1);
    uint32_t h[4];
    readback(hist, VK_IMAGE_LAYOUT_GENERAL, reinterpret_cast<Rgba*>(h));
    check(h[0] == W * H / 4 && h[1] == W * H / 4 && h[2] == W * H / 4 && h[3] == W * H / 4, "imageAtomicAdd counts");
    free_image(img);
    free_image(hist);
    free_cs(c);
}

void test_compute_texel_buffer() {
    g_test = "compute-texel-buffer";
    if (!g_compute) return;
    VkFormatProperties fp, fu;
    vkGetPhysicalDeviceFormatProperties(C.phys, kColorFmt, &fp);
    vkGetPhysicalDeviceFormatProperties(C.phys, VK_FORMAT_R32_UINT, &fu);
    if (!check((fp.bufferFeatures & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT) &&
                   (fu.bufferFeatures & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_ATOMIC_BIT),
               "RGBA8 storage texel buffers, R32_UINT texel buffer atomics"))
        return;
    const VkDescriptorType t[3] = {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
                                   VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER};
    CsPipe c = make_cs(kSpv_texbuf_comp, sizeof(kSpv_texbuf_comp), t, 3, 0);
    constexpr uint32_t kN = 64, kOff = 256;
    Buf src = make_buffer(kOff + kN * 4, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
    Buf dst = make_buffer(kN * 4 + 4, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
    Buf cnt = make_buffer(5 * 4, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
    Rgba* sp = reinterpret_cast<Rgba*>(src.map + kOff);
    for (uint32_t i = 0; i < kN; ++i) sp[i] = {static_cast<uint8_t>(i), static_cast<uint8_t>(2 * i), static_cast<uint8_t>(255 - i), 7};
    memset(dst.map, 0xcd, dst.size);
    memset(cnt.map, 0, cnt.size);
    VkBufferView vs = buffer_view(src, kColorFmt, kOff, kN * 4), vd = buffer_view(dst, kColorFmt, 0, kN * 4);
    VkBufferView vc = buffer_view(cnt, VK_FORMAT_R32_UINT, 0, VK_WHOLE_SIZE);
    cs_texel(c, 0, vs), cs_texel(c, 1, vd), cs_texel(c, 2, vc);
    begin();
    bind_cs(c);
    vkCmdDispatch(C.cmd, kN / 16, 1, 1);
    cs_memory_barrier();
    submit();
    const Rgba* dp = reinterpret_cast<const Rgba*>(dst.map);
    bool good = true;
    for (uint32_t i = 0; i < kN; ++i)
        good &= dp[i].r == 255 - i && dp[i].g == 2 * i && dp[i].b == i && dp[i].a == 7;
    check(good, "texels loaded at the view offset and stored swizzled");
    check(dst.map[kN * 4] == 0xcd, "bytes past the view untouched");
    const auto* n = reinterpret_cast<const uint32_t*>(cnt.map);
    check(n[0] == kN / 4 && n[1] == kN / 4 && n[2] == kN / 4 && n[3] == kN / 4, "imageAtomicAdd on texel buffer counters");
    check(n[4] == kN, "imageSize of a texel buffer");
    vkDestroyBufferView(C.dev, vs, nullptr);
    vkDestroyBufferView(C.dev, vd, nullptr);
    vkDestroyBufferView(C.dev, vc, nullptr);
    free_buffer(src);
    free_buffer(dst);
    free_buffer(cnt);
    free_cs(c);
}

void test_compute_indirect() {
    g_test = "compute-indirect";
    if (!g_compute) return;
    const VkDescriptorType t = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    CsPipe c = make_cs(kSpv_indirect_comp, sizeof(kSpv_indirect_comp), &t, 1, 4);
    Buf b = make_buffer(48, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    memset(b.map, 0, b.size);
    cs_buffer(c, 0, t, b, 0, VK_WHOLE_SIZE);
    begin();
    bind_cs(c);
    uint32_t pass = 0;
    vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &pass);
    vkCmdDispatch(C.cmd, 1, 1, 1);
    cs_memory_barrier();
    pass = 1;
    vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &pass);
    vkCmdDispatchIndirect(C.cmd, b.buf, 0);
    cs_memory_barrier();
    submit();
    const auto* v = reinterpret_cast<const uint32_t*>(b.map);
    check(v[0] == 3 && v[1] == 2 && v[2] == 2, "arguments written by the first dispatch");
    check(v[4] == 12 && v[5] == 48, "indirect workgroups and invocations");
    check(v[8] == 3 && v[9] == 2 && v[10] == 2, "gl_NumWorkGroups of the indirect dispatch");
    // Counts of 0 in each dimension run nothing, what follows runs
    static const uint32_t kCounts[4][3] = {{0, 5, 5}, {5, 0, 5}, {5, 5, 0}, {2, 1, 3}};
    Buf n = make_buffer(sizeof(kCounts), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    memcpy(n.map, kCounts, sizeof(kCounts)), memset(b.map, 0, b.size);
    begin();
    bind_cs(c);
    vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &pass);
    for (uint32_t i = 0; i < 4; ++i) {
        if (i < 3) vkCmdDispatch(C.cmd, kCounts[i][0], kCounts[i][1], kCounts[i][2]);
        vkCmdDispatchIndirect(C.cmd, n.buf, i * sizeof(kCounts[0]));
    }
    cs_memory_barrier();
    submit();
    check(v[4] == 6 && v[5] == 24 && v[8] == 2 && v[9] == 1 && v[10] == 3, "dispatches with a count of 0");
    free_buffer(n);
    free_buffer(b);
    free_cs(c);
}

// Every invocation of exchange.comp over a (3, 2, 2) dispatch
void exchange_reference(uint32_t* v, const uint32_t* size, uint32_t round) {
    const uint32_t n = size[0] * size[1] * size[2];
    uint32_t s[1024];
    for (uint32_t g = 0; g < 12; ++g) {
        const uint32_t w[3] = {g % 3, g / 3 % 2, g / 6};
        for (uint32_t l = 0; l < n; ++l)
            s[l] = v[g * n + l] * 3 + w[0] * size[0] + l % size[0] + 7 * (w[1] * size[1] + l / size[0] % size[1]) +
                   11 * (w[2] * size[2] + l / size[0] / size[1]) + round;
        for (uint32_t l = 0; l < n; ++l) {
            const uint32_t i = (l + round) & 15;
            v[g * n + l] = s[l] ^ (s[(l + 1) % n] + i * i + l);
        }
    }
}

// The same for flow.comp
void flow_reference(uint32_t* v, const uint32_t* size, uint32_t round) {
    const uint32_t n = size[0] * size[1] * size[2];
    uint32_t s[1024], y[1024];
    for (uint32_t g = 0; g < 12; ++g, v += n)
        for (uint32_t i = 0; i < 3 + round; ++i) {
            for (uint32_t l = 0; l < n; ++l) s[l] = v[l] + i;
            for (uint32_t l = 0; l < n; ++l) y[l] = s[(l + 1 + i) % n];
            if ((g % 3 + i) & 1) {
                for (uint32_t l = 0; l < n; ++l) {
                    v[l] ^= y[l];
                    for (uint32_t k = 0; k < (l & 7); ++k) v[l] = v[l] * 5 + k;
                }
            } else {
                for (uint32_t l = 0; l < n; ++l) s[l] = (l & 3 ? y[l] : y[l] ^ 85 * i) * 3;
                for (uint32_t l = 0; l < n; ++l) v[l] += s[(l * 7 + i) % n];
            }
            if (i == 2 + g / 3 % 2) break;
        }
}

void run_exchange(const char* name, const uint32_t* spv, size_t spv_size, void (*reference)(uint32_t* v, const uint32_t* size, uint32_t round)) {
    g_test = name;
    if (!g_compute) return;
    const VkPhysicalDeviceLimits& lim = C.props.limits;
    const uint32_t most = lim.maxComputeWorkGroupInvocations < 1024 ? lim.maxComputeWorkGroupInvocations : 1024;
    const uint32_t sizes[][3] = {{1, 1, 1}, {8, 1, 1}, {4, 3, 2}, {16, 8, 1}, {7, 5, 3}, {1, 1, 11}, {most, 1, 1}, {1, 32, 32}, {3, 128, 2}};
    for (const auto& size : sizes) {
        const uint32_t n = size[0] * size[1] * size[2];
        if (n > most || size[0] > lim.maxComputeWorkGroupSize[0] || size[1] > lim.maxComputeWorkGroupSize[1] ||
            size[2] > lim.maxComputeWorkGroupSize[2])
            continue;
        const VkSpecializationMapEntry map[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
        const VkSpecializationInfo spec{3, map, 12, size};
        const VkDescriptorType t = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        CsPipe c = make_cs(spv, spv_size, &t, 1, 4, &spec);
        Buf b = make_buffer(n * 12 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        auto* v = reinterpret_cast<uint32_t*>(b.map);
        auto* want = static_cast<uint32_t*>(malloc(n * 12 * 4));
        for (uint32_t i = 0; i < n * 12; ++i) v[i] = want[i] = i * 2654435761u;
        cs_buffer(c, 0, t, b, 0, VK_WHOLE_SIZE);
        begin();
        bind_cs(c);
        for (uint32_t round = 0; round < 4; ++round) { // each one reads the results before it
            vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &round);
            vkCmdDispatch(C.cmd, 3, 2, 2);
            cs_memory_barrier();
            reference(want, size, round);
        }
        submit();
        uint32_t bad = 0;
        while (bad < n * 12 && v[bad] == want[bad]) ++bad;
        char msg[128];
        snprintf(msg, sizeof(msg), "workgroups of %u x %u x %u: first difference at %u, %08x expected %08x", size[0], size[1], size[2], bad,
                 bad < n * 12 ? v[bad] : 0u, bad < n * 12 ? want[bad] : 0u);
        check(bad == n * 12, msg);
        free(want);
        free_buffer(b);
        free_cs(c);
    }
}

void test_compute_exchange() {
    run_exchange("compute-exchange", kSpv_exchange_comp, sizeof(kSpv_exchange_comp), exchange_reference);
    run_exchange("compute-flow", kSpv_flow_comp, sizeof(kSpv_flow_comp), flow_reference);
}

// unknown: the shader declares no formats, the views decide (shaderStorageImageRead/WriteWithoutFormat)
void test_compute_formats(bool unknown) {
    g_test = unknown ? "compute-formats-unknown" : "compute-formats";
    if (!g_compute || C.props.limits.maxPerStageDescriptorStorageImages < 7) return;
    if (unknown && !(C.features.shaderStorageImageReadWithoutFormat && C.features.shaderStorageImageWriteWithoutFormat)) return;
    constexpr uint32_t kImages = 7;
    const VkFormat fmts[kImages] = {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_SNORM,
                                    VK_FORMAT_R32_SFLOAT,          VK_FORMAT_R16G16B16A16_SINT,   VK_FORMAT_R8G8B8A8_UINT,
                                    VK_FORMAT_R32G32B32A32_UINT};
    VkDescriptorType t[kImages + 1];
    Img img[kImages];
    for (uint32_t k = 0; k < kImages; ++k) { // storage images of these formats are mandatory
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(C.phys, fmts[k], &fp);
        if (!check(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, "storage image format")) return;
        t[k] = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    }
    t[kImages] = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    CsPipe c = unknown ? make_cs(kSpv_imgnofmt_comp, sizeof(kSpv_imgnofmt_comp), t, kImages + 1, 8)
                       : make_cs(kSpv_imgfmt_comp, sizeof(kSpv_imgfmt_comp), t, kImages + 1, 8);
    // rows read back per dispatch: the buffer stays within maxStorageBufferRange
    const uint32_t row_bytes = W * kImages * 16, max_rows = C.props.limits.maxStorageBufferRange / row_bytes;
    const uint32_t rows = max_rows < H ? max_rows : H;
    if (!check(rows > 0, "rows within maxStorageBufferRange")) return free_cs(c);
    Buf b = make_buffer(rows * row_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    auto* out = static_cast<uint8_t*>(malloc(H * row_bytes));
    begin();
    for (uint32_t k = 0; k < kImages; ++k) {
        img[k] = make_image(fmts[k], W, H, VK_IMAGE_USAGE_STORAGE_BIT, VK_IMAGE_TILING_OPTIMAL, 0, 1, k == 6 ? 3 : 1);
        cs_image(c, k, img[k].view);
        barrier(img[k], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }
    cs_buffer(c, kImages, t[kImages], b, 0, VK_WHOLE_SIZE);
    bind_cs(c);
    const uint32_t store[2] = {0, 0};
    vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, store);
    vkCmdDispatch(C.cmd, W / 8, H / 8, 1);
    cs_memory_barrier();
    submit();
    for (uint32_t row0 = 0; row0 < H; row0 += rows) {
        memset(b.map, 0xee, b.size);
        begin();
        bind_cs(c);
        const uint32_t load[2] = {1, row0};
        vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, load);
        vkCmdDispatch(C.cmd, W / 8, H / 8, 1);
        cs_memory_barrier();
        submit();
        const uint32_t n = H - row0 < rows ? H - row0 : rows;
        memcpy(out + row0 * row_bytes, b.map, n * row_bytes);
    }
    const char* const what[kImages] = {"rgba32f", "rgba16f", "rgba8_snorm", "r32f", "rgba16i", "rgba8ui", "rgba32ui layers"};
    for (uint32_t k = 0; k < kImages; ++k) {
        bool good = true;
        for (uint32_t i = 0; i < W * H; ++i) {
            const uint32_t x = i % W, y = i / W;
            const float f[4] = {static_cast<float>(x) * 0.125f, static_cast<float>(y) * -0.25f, 0.5f, -1.0f}, red[4] = {f[1], 0, 0, 1};
            const uint32_t u[3][4] = {{x - 16, y - 16, 0xffff8000u, 32767}, {x, y, 255, 1}, {x, y, (x + y) % 3, 0xffffffffu}};
            const uint32_t sn[4] = {x - 16, y - 16, 127, static_cast<uint32_t>(-127)};
            const void* want = k < 2 ? f : k == 2 ? static_cast<const void*>(sn) : k == 3 ? static_cast<const void*>(red) : u[k - 4];
            float got[4], wf[4];
            memcpy(got, out + (i * kImages + k) * 16, 16), memcpy(wf, want, 16);
            good &= k < 2 || k == 3 ? got[0] == wf[0] && got[1] == wf[1] && got[2] == wf[2] && got[3] == wf[3] : !memcmp(got, want, 16);
        }
        check(good, what[k]);
        free_image(img[k]);
    }
    free(out);
    free_buffer(b);
    free_cs(c);
}

// Half floats of values they hold exactly
uint32_t half_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return (u >> 16 & 0x8000) | (f == 0 ? 0 : (u >> 13 & 0x3ffff) - (112u << 10));
}

// The second mip level of images with odd sizes, checked as loaded by the shader and as bytes in memory
void test_compute_packed_formats() {
    g_test = "compute-packed-formats";
    constexpr uint32_t kImages = 12;
    if (!g_compute || !C.features.shaderStorageImageExtendedFormats || C.props.limits.maxPerStageDescriptorStorageImages < kImages) return;
    static constexpr struct {
        VkFormat fmt;
        uint32_t bytes;
        const char* name;
    } kFmts[kImages] = {
        {VK_FORMAT_R8_UNORM, 1, "r8"}, {VK_FORMAT_R8G8_SNORM, 2, "rg8_snorm"}, {VK_FORMAT_R16_SFLOAT, 2, "r16f"},
        {VK_FORMAT_R16G16_SFLOAT, 4, "rg16f"}, {VK_FORMAT_R16_SNORM, 2, "r16_snorm"}, {VK_FORMAT_R16G16B16A16_UNORM, 8, "rgba16"},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, "rgb10_a2"}, {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, "r11f_g11f_b10f"},
        {VK_FORMAT_R8_SINT, 1, "r8i"}, {VK_FORMAT_R16_UINT, 2, "r16ui"}, {VK_FORMAT_R16G16_SINT, 4, "rg16i"},
        {VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, "rgb10_a2ui"},
    };
    VkDescriptorType t[kImages + 1];
    for (uint32_t k = 0; k < kImages; ++k) t[k] = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    t[kImages] = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    CsPipe c = make_cs(kSpv_imgpack_comp, sizeof(kSpv_imgpack_comp), t, kImages + 1, 4);
    Buf b = make_buffer(W * H * kImages * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buf raw = make_buffer(W * H * kImages * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    memset(b.map, 0xee, b.size), memset(raw.map, 0xee, raw.size);
    Img img[kImages];
    begin();
    for (uint32_t k = 0; k < kImages; ++k) {
        img[k] = make_image(kFmts[k].fmt, 2 * W + 1, 2 * H + 1, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            VK_IMAGE_TILING_OPTIMAL, 0, 1, 1, 2);
        cs_image(c, k, img[k].view);
        barrier(img[k], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }
    cs_buffer(c, kImages, t[kImages], b, 0, VK_WHOLE_SIZE);
    bind_cs(c);
    for (uint32_t pass = 0; pass < 2; ++pass) {
        vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &pass);
        vkCmdDispatch(C.cmd, W / 8, H / 8, 1);
        cs_memory_barrier();
    }
    for (uint32_t k = 0; k < kImages; ++k) {
        barrier(img[k], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy r{};
        r.bufferOffset = W * H * 8 * k;
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1}, r.imageExtent = {W, H, 1};
        vkCmdCopyImageToBuffer(C.cmd, img[k].img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, raw.buf, 1, &r);
    }
    submit();
    for (uint32_t k = 0; k < kImages; ++k) {
        uint32_t bad = W * H, bad_raw = W * H;
        for (uint32_t i = W * H; i-- > 0;) {
            const int32_t x = static_cast<int32_t>(i % W), y = static_cast<int32_t>(i / W);
            const auto s8 = [](int32_t v) { return v < -127 ? -127 : v; };
            const float fx = static_cast<float>(x), fy = static_cast<float>(y);
            float f[4] = {0, 0, 0, 1};
            int32_t n[4] = {0, 0, 0, 1};
            uint64_t bits = 0;
            const auto half = [](float v) { return uint64_t{half_bits(v)}; };
            const auto u16 = [](int32_t v) { return uint64_t{static_cast<uint16_t>(v)}; };
            switch (k) {
            case 0: f[0] = fx * 7 / 255, bits = static_cast<uint32_t>(x * 7); break;
            case 1:
                f[0] = static_cast<float>(s8((x - 16) * 8)) / 127, f[1] = static_cast<float>(s8((y - 16) * 8)) / 127;
                bits = (u16(s8((x - 16) * 8)) & 255) | (u16(s8((y - 16) * 8)) & 255) << 8;
                break;
            case 2: f[0] = (fx - 16) * 0.125f + fy, bits = half(f[0]); break;
            case 3: f[0] = fx * 0.25f, f[1] = fy * -1024, bits = half(f[0]) | half(f[1]) << 16; break;
            case 4: f[0] = static_cast<float>(x * 1000 - y) / 32767, bits = u16(x * 1000 - y); break;
            case 5:
                f[0] = fx * 2000 / 65535, f[1] = fy * 2000 / 65535, f[2] = 1, f[3] = 1.0f / 65535;
                bits = u16(x * 2000) | u16(y * 2000) << 16 | uint64_t{0x1ffff} << 32;
                break;
            case 6:
                f[0] = fx * 33 / 1023, f[1] = fy * 33 / 1023, f[2] = 1, f[3] = static_cast<float>(x & 3) / 3;
                bits = u16(x * 33) | u16(y * 33) << 10 | uint64_t{1023} << 20 | uint64_t{i & 3} << 30;
                break;
            case 7:
                f[0] = fx * 0.5f, f[1] = fy * 2, f[2] = y & 1 ? 0 : 0.25f;
                bits = half(f[0]) >> 4 | half(f[1]) >> 4 << 11 | half(f[2]) >> 5 << 22;
                break;
            case 8: n[0] = x - 20 - y, bits = u16(n[0]) & 255; break;
            case 9: n[0] = x * 2000 + y, bits = u16(n[0]); break;
            case 10: n[0] = (x - 16) * 2000, n[1] = y * -1000, bits = u16(n[0]) | u16(n[1]) << 16; break;
            case 11:
                n[0] = x * 33, n[1] = y * 33, n[2] = x + y, n[3] = y & 3;
                bits = u16(n[0]) | u16(n[1]) << 10 | u16(n[2]) << 20 | u16(n[3]) << 30;
                break;
            }
            const uint8_t* at = b.map + (i * kImages + k) * 16;
            float got[4];
            memcpy(got, at, 16);
            bool good = k < 8 || !memcmp(at, n, 16);
            for (uint32_t j = 0; j < 4 && k < 8; ++j) good &= got[j] - f[j] < 1e-6f && f[j] - got[j] < 1e-6f;
            if (!good) bad = i;
            uint64_t mem = 0;
            for (uint32_t j = 0; j < kFmts[k].bytes; ++j) mem |= uint64_t{raw.map[W * H * 8 * k + i * kFmts[k].bytes + j]} << (8 * j);
            if (mem != bits) bad_raw = i;
        }
        char msg[96];
        snprintf(msg, sizeof(msg), "%s: first wrong texel loaded %u, in memory %u", kFmts[k].name, bad, bad_raw);
        check(bad == W * H && bad_raw == W * H, msg);
        free_image(img[k]);
    }
    free_buffer(raw);
    free_buffer(b);
    free_cs(c);
}

void test_compute_gather() {
    g_test = "compute-gather";
    if (!g_compute || !C.features.shaderStorageImageExtendedFormats) return;
    constexpr uint32_t kOut = 10;
    const VkDescriptorType t[5] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    CsPipe c = make_cs(kSpv_gather_comp, sizeof(kSpv_gather_comp), t, 5, 4);
    Buf b = make_buffer(W * H * kOut * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    memset(b.map, 0xee, b.size);
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler samp = VK_NULL_HANDLE;
    vkCreateSampler(C.dev, &sci, nullptr, &samp);
    Img img[2];
    begin();
    for (uint32_t k = 0; k < 2; ++k) {
        img[k] = make_image(k ? VK_FORMAT_R32G32_SFLOAT : VK_FORMAT_R32G32_UINT, W, H, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        barrier(img[k], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        const VkDescriptorImageInfo ii{samp, img[k].view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = c.set, w.dstBinding = k, w.descriptorCount = 1, w.descriptorType = t[0], w.pImageInfo = &ii;
        vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
        cs_image(c, 3 + k, img[k].view);
    }
    cs_buffer(c, 2, t[2], b, 0, VK_WHOLE_SIZE);
    bind_cs(c);
    for (uint32_t pass = 0; pass < 2; ++pass) {
        vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &pass);
        vkCmdDispatch(C.cmd, W / 4, H / 4, 1);
        cs_memory_barrier();
    }
    submit();
    const char* const what[kOut] = {"uint r", "uint g", "uint b", "uint a", "uint fetch", "float r", "float g", "float b", "float a", "float fetch"};
    for (uint32_t k = 0; k < kOut; ++k) {
        uint32_t bad = W * H;
        for (uint32_t i = W * H; i-- > 0;) {
            const auto texel = [&](uint32_t dx, uint32_t dy, uint32_t ch) {
                const uint32_t x = i % W + dx < W ? i % W + dx : W - 1, y = i / W + dy < H ? i / W + dy : H - 1;
                if (k < 5) return ch == 0 ? x + 16 * y : ch == 1 ? 0x80000000u + x * y : ch - 2;
                const float f = ch == 0 ? static_cast<float>(x + 16 * y) : ch == 1 ? -static_cast<float>(x * y) : static_cast<float>(ch - 2);
                uint32_t u;
                memcpy(&u, &f, 4);
                return ch == 1 && !(x * y) ? 0u : u; // -int(0) converts to +0
            };
            const uint32_t ch = k % 5;
            const uint32_t gathered[4] = {texel(0, 1, ch), texel(1, 1, ch), texel(1, 0, ch), texel(0, 0, ch)};
            const uint32_t fetched[4] = {texel(0, 0, 0), texel(0, 0, 1), texel(0, 0, 2), texel(0, 0, 3)};
            if (memcmp(b.map + (i * kOut + k) * 16, ch == 4 ? fetched : gathered, 16)) bad = i;
        }
        uint32_t got[4] = {};
        if (bad < W * H) memcpy(got, b.map + (bad * kOut + k) * 16, 16);
        char msg[128];
        snprintf(msg, sizeof(msg), "%s: first wrong invocation %u, %08x %08x %08x %08x", what[k], bad, got[0], got[1], got[2], got[3]);
        check(bad == W * H, msg);
    }
    vkDestroySampler(C.dev, samp, nullptr);
    for (Img& i : img) free_image(i);
    free_buffer(b);
    free_cs(c);
}

void test_compute_scratch() {
    g_test = "compute-scratch";
    if (!g_compute) return;
    constexpr uint32_t kGroups = 256, kCount = kGroups * 64;
    const VkDescriptorType t = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    CsPipe c = make_cs(kSpv_scratch_comp, sizeof(kSpv_scratch_comp), &t, 1, 0);
    Buf b = make_buffer(kCount * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    memset(b.map, 0, b.size);
    cs_buffer(c, 0, t, b, 0, VK_WHOLE_SIZE);
    begin();
    bind_cs(c);
    vkCmdDispatch(C.cmd, kGroups, 1, 1);
    cs_memory_barrier();
    submit();
    const auto* v = reinterpret_cast<const uint32_t*>(b.map);
    uint32_t bad = 0;
    for (; bad < kCount; ++bad) {
        uint32_t a[48][4], h = 0;
        for (uint32_t i = 0; i < 48; ++i) a[i][0] = bad, a[i][1] = i, a[i][2] = bad ^ i, a[i][3] = bad * i;
        for (uint32_t i = 0; i < 96; ++i) {
            uint32_t from[4];
            memcpy(from, a[(i * 5 + bad / 64) % 48], 16);
            for (uint32_t j = 0; j < 4; ++j) a[(i * 7 + bad) % 48][j] += from[(j + 1) & 3];
        }
        for (const auto& e : a) h = h * 31 + (e[0] ^ e[1] * 3 ^ e[2] * 5 ^ e[3] * 7);
        if (v[bad] != h) break;
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "first wrong invocation %u of %u", bad, kCount);
    check(bad == kCount, msg);
    free_buffer(b);
    free_cs(c);
}

// Arrays of uniform blocks, storage blocks and storage images indexed by a push constant: loads, lengths, stores,
// atomics, image loads, stores, atomics and sizes reach the selected element only
void test_dynamic_indexing() {
    g_test = "dynamic-indexing";
    if (!g_compute) return;
    if (!C.features.shaderUniformBufferArrayDynamicIndexing || !C.features.shaderStorageBufferArrayDynamicIndexing ||
        !C.features.shaderStorageImageArrayDynamicIndexing) {
        printf("[vksuite] skip %s: features off\n", g_test);
        return;
    }
    const VkDescriptorType t[4] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    const uint32_t counts[4] = {3, 2, 2, 1};
    CsPipe c = make_cs(kSpv_dynidx_comp, sizeof(kSpv_dynidx_comp), t, 4, 4, nullptr, counts);
    Buf ub = make_buffer(3 * 256, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT), sb[2], ob = make_buffer(64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Img img[2];
    VkDescriptorBufferInfo ubi[3], sbi[2];
    VkDescriptorImageInfo ii[2];
    for (uint32_t n = 0; n < 3; ++n) {
        for (uint32_t k = 0; k < 4; ++k) reinterpret_cast<uint32_t*>(ub.map + n * 256)[k] = n * 10 + k;
        ubi[n] = {ub.buf, n * 256u, 16};
    }
    for (uint32_t b = 0; b < 2; ++b) {
        sb[b] = make_buffer(16 * (b + 1), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        sbi[b] = {sb[b].buf, 0, VK_WHOLE_SIZE};
        img[b] = make_image(VK_FORMAT_R32_UINT, 4, b + 1, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        ii[b] = {VK_NULL_HANDLE, img[b].view, VK_IMAGE_LAYOUT_GENERAL};
    }
    const VkDescriptorBufferInfo obi{ob.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[4] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    for (uint32_t i = 0; i < 4; ++i) w[i].dstSet = c.set, w[i].dstBinding = i, w[i].descriptorCount = counts[i], w[i].descriptorType = t[i];
    w[0].pBufferInfo = ubi, w[1].pBufferInfo = sbi, w[2].pImageInfo = ii, w[3].pBufferInfo = &obi;
    vkUpdateDescriptorSets(C.dev, 4, w, 0, nullptr);
    for (uint32_t i = 0; i < 2; ++i) {
        const uint32_t j = i ^ 1;
        for (uint32_t b = 0; b < 2; ++b)
            for (uint32_t k = 0; k < 4 * (b + 1); ++k) reinterpret_cast<uint32_t*>(sb[b].map)[k] = b * 100 + k + 1;
        memset(ob.map, 0, ob.size);
        begin();
        for (uint32_t b = 0; b < 2; ++b) {
            barrier(img[b], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            VkClearColorValue cv{};
            cv.uint32[0] = b * 50 + 7;
            const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(C.cmd, img[b].img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &all);
            barrier(img[b], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        }
        bind_cs(c);
        vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &i);
        vkCmdDispatch(C.cmd, 1, 1, 1);
        cs_memory_barrier();
        submit();
        const auto* o = reinterpret_cast<const uint32_t*>(ob.map);
        const auto* si = reinterpret_cast<const uint32_t*>(sb[i].map);
        const auto* sj = reinterpret_cast<const uint32_t*>(sb[j].map);
        uint32_t ubad = 0, lbad = 0, abad = 0, mbad = 0;
        for (uint32_t k = 0; k < 4; ++k) {
            ubad += o[k] != (i + 1) * 10 + k;
            lbad += o[4 + k] != 4 * (j + 1);
            abad += si[k] != i * 100 + k + 1 + k + 1;
            mbad += sj[k] != (j * 100 + k + 1) * 2;
        }
        for (uint32_t k = 4; k < 4 * (j + 1); ++k) mbad += sj[k] != j * 100 + k + 1;
        for (uint32_t k = 4; k < 4 * (i + 1); ++k) abad += si[k] != i * 100 + k + 1;
        char msg[128];
        snprintf(msg, sizeof(msg), "index %u: uniform block loads %u wrong", i, ubad);
        check(!ubad, msg);
        snprintf(msg, sizeof(msg), "index %u: storage block lengths %u wrong (first %u)", i, lbad, o[4]);
        check(!lbad, msg);
        snprintf(msg, sizeof(msg), "index %u: storage block atomics %u wrong, stores %u wrong", i, abad, mbad);
        check(!abad && !mbad, msg);
        snprintf(msg, sizeof(msg), "index %u: image size %ux%u expected 4x%u", i, o[8], o[9], j + 1);
        check(o[8] == 4 && o[9] == j + 1, msg);
        Rgba px[8];
        uint32_t ibad = 0;
        for (uint32_t b = 0; b < 2; ++b) {
            readback(img[b], VK_IMAGE_LAYOUT_GENERAL, px);
            const auto* v = reinterpret_cast<const uint32_t*>(px);
            for (uint32_t k = 0; k < 4 * (b + 1); ++k)
                ibad += v[k] != b * 50 + 7 + (k >= 4 ? 0 : b == i ? 5 : 100);
        }
        snprintf(msg, sizeof(msg), "index %u: image atomics and stores %u wrong", i, ibad);
        check(!ibad, msg);
    }
    for (uint32_t b = 0; b < 2; ++b) free_image(img[b]), free_buffer(sb[b]);
    free_buffer(ub), free_buffer(ob);
    free_cs(c);
}

// Pipeline statistics: every counter of a quad, a primary's queries counting the draw of a secondary, the counters
// of geometry shader instances and of a dispatch; results read on the host and copied by the device
VkQueryPool stats_pool(VkQueryPipelineStatisticFlags bits) {
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, qci.queryCount = 1, qci.pipelineStatistics = bits;
    VkQueryPool qp = VK_NULL_HANDLE;
    check_vk(vkCreateQueryPool(C.dev, &qci, nullptr, &qp), "vkCreateQueryPool");
    return qp;
}

bool stats_results(VkQueryPool qp, uint64_t* v, uint32_t n) {
    return check_vk(vkGetQueryPoolResults(C.dev, qp, 0, 1, n * 8, v, n * 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                    "vkGetQueryPoolResults");
}

void stats_check(const char* what, uint64_t v, uint64_t lo, uint64_t hi) {
    char msg[128];
    snprintf(msg, sizeof(msg), "%s: %llu, expected %llu..%llu", what, static_cast<unsigned long long>(v),
             static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi));
    check(v >= lo && v <= hi, msg);
}

void test_pipeline_statistics() {
    g_test = "pipeline-statistics";
    if (!C.features.pipelineStatisticsQuery) {
        printf("[vksuite] skip %s: no pipelineStatisticsQuery\n", g_test);
        return;
    }
    const uint32_t kAll = 0x7ff, px = W / 2 * H;
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp;
    VkPipeline p = make_pipeline(pd);
    const PushBlock pb{0, 0, 0, 0, {1, 1, 1, 1}};
    const VkClearValue cc = clear_color(0, 0, 0, 1);
    const VkDeviceSize off = 0;
    quad(reinterpret_cast<Vtx*>(G.vb.map), -1, -1, 0, 1, 1, 0.5f, 0); // left half

    // every counter around one draw; those of stages that the pipeline does not have are undefined
    VkQueryPool all = stats_pool(kAll);
    begin();
    vkCmdResetQueryPool(C.cmd, all, 0, 1);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBeginQuery(C.cmd, all, 0, 0);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindVertexBuffers(C.cmd, 0, 1, &G.vb.buf, &off);
    vkCmdPushConstants(C.cmd, G.push_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pb), &pb);
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    vkCmdEndQuery(C.cmd, all, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    uint64_t v[11] = {};
    if (stats_results(all, v, 11)) {
        stats_check("input assembly vertices", v[0], 6, 6);
        stats_check("input assembly primitives", v[1], 2, 2);
        stats_check("vertex shader invocations", v[2], 4, 6);
        stats_check("clipping invocations", v[5], 2, UINT64_MAX); // may process or output a primitive more than once
        stats_check("clipping primitives", v[6], 2, UINT64_MAX);
        stats_check("fragment shader invocations", v[7], px, 2 * px);
    }

    // a clear, which the driver may draw as a rectangle, and a draw that discards are between two counted draws
    pd.discard = true;
    VkPipeline none = make_pipeline(pd);
    begin();
    vkCmdResetQueryPool(C.cmd, all, 0, 1);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBeginQuery(C.cmd, all, 0, 0);
    vkCmdBindVertexBuffers(C.cmd, 0, 1, &G.vb.buf, &off);
    vkCmdPushConstants(C.cmd, G.push_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pb), &pb);
    const VkPipeline pipes[3] = {p, none, p};
    for (const VkPipeline pipe : pipes) {
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
        VkClearAttachment ca{VK_IMAGE_ASPECT_COLOR_BIT, 0, clear_color(1, 1, 0, 1)};
        const VkClearRect cr{{{1, 1}, {W - 2, H - 2}}, 0, 1};
        vkCmdClearAttachments(C.cmd, 1, &ca, 1, &cr);
    }
    vkCmdEndQuery(C.cmd, all, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    if (stats_results(all, v, 11)) {
        // clears may count, and the clipper may leave out draws that discard (Vulkan, Query Operation and Pipeline Statistics)
        const uint64_t least[8] = {18, 6, 12, 0, 0, 4, 4, 2 * px};
        const char* const names[8] = {"input assembly vertices", "input assembly primitives", "vertex shader invocations", nullptr, nullptr,
                                      "clipping invocations", "clipping primitives", "fragment shader invocations"};
        for (uint32_t i = 0; i < 8; ++i) {
            if (!names[i]) continue;
            printf("[vksuite] clears: %s: %llu\n", names[i], static_cast<unsigned long long>(v[i]));
            stats_check(names[i], v[i], least[i], UINT64_MAX);
        }
    }
    vkDestroyPipeline(C.dev, none, nullptr);

    // one triangle without an edge in the target, every pixel exactly once; thin ones, where helper invocations show
    constexpr uint32_t kThin = 8;
    for (uint32_t k = 0; k < 2; ++k) {
        const bool thin = k != 0;
        auto* t = reinterpret_cast<Vtx*>(G.vb.map);
        const uint32_t tris = thin ? kThin : 1;
        for (uint32_t i = 0; i < tris; ++i) {
            const float x = thin ? -1 + 2.0f * static_cast<float>(i * W / kThin) / W : -1, w = thin ? 2.0f / W : 6, h = thin ? 2 : 6;
            t[i * 3] = {x, -1, 1, 1, 1, 1}, t[i * 3 + 1] = {x + w, -1, 1, 1, 1, 1}, t[i * 3 + 2] = {x, -1 + h, 1, 1, 1, 1};
        }
        begin();
        vkCmdResetQueryPool(C.cmd, all, 0, 1);
        begin_pass(rp, fb, &cc, 1);
        vkCmdBeginQuery(C.cmd, all, 0, 0);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vkCmdBindVertexBuffers(C.cmd, 0, 1, &G.vb.buf, &off);
        vkCmdPushConstants(C.cmd, G.push_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pb), &pb);
        vkCmdDraw(C.cmd, 3 * tris, 1, 0, 0);
        vkCmdEndQuery(C.cmd, all, 0);
        vkCmdEndRenderPass(C.cmd);
        submit();
        Rgba img[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img);
        uint32_t lit = 0;
        for (const Rgba& c : img) lit += c.r != 0;
        check(thin ? lit > 0 && lit < W * H / 4 : lit == W * H, "pixels of the triangles");
        if (!stats_results(all, v, 11)) continue;
        printf("[vksuite] %s: %u pixels, %llu fragment shader invocations\n", thin ? "thin triangles" : "full triangle", lit, static_cast<unsigned long long>(v[7]));
        stats_check(thin ? "thin: fragment shader invocations" : "full: fragment shader invocations", v[7], lit, thin ? 4 * lit : lit);
    }
    quad(reinterpret_cast<Vtx*>(G.vb.map), -1, -1, 0, 1, 1, 0.5f, 0);

    // inherited by a secondary: the draw there counts, the results are copied in bit order with availability
    VkQueryPool some = stats_pool(VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                                  VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
                                  VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = C.pool, ai.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, ai.commandBufferCount = 1;
    VkCommandBuffer sec = VK_NULL_HANDLE;
    check_vk(vkAllocateCommandBuffers(C.dev, &ai, &sec), "allocate secondary");
    VkCommandBufferInheritanceInfo inh{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    inh.renderPass = rp, inh.framebuffer = fb;
    inh.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                             VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
                             VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT, bi.pInheritanceInfo = &inh;
    vkBeginCommandBuffer(sec, &bi);
    const VkRect2D sc{{0, 0}, {W, H}};
    vkCmdSetScissor(sec, 0, 1, &sc);
    vkCmdBindPipeline(sec, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindVertexBuffers(sec, 0, 1, &G.vb.buf, &off);
    vkCmdPushConstants(sec, G.push_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pb), &pb);
    vkCmdDraw(sec, 6, 1, 0, 0);
    check_vk(vkEndCommandBuffer(sec), "end secondary");
    Buf res = make_buffer(4 * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    memset(res.map, 0xff, res.size);
    begin();
    vkCmdResetQueryPool(C.cmd, some, 0, 1);
    vkCmdBeginQuery(C.cmd, some, 0, 0);
    begin_pass(rp, fb, &cc, 1, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    vkCmdExecuteCommands(C.cmd, 1, &sec);
    vkCmdEndRenderPass(C.cmd);
    vkCmdEndQuery(C.cmd, some, 0);
    vkCmdCopyQueryPoolResults(C.cmd, some, 0, 1, res.buf, 0, 32,
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    submit();
    const auto* r = reinterpret_cast<const uint64_t*>(res.map);
    stats_check("secondary: vertex shader invocations", r[0], 4, 6);
    stats_check("secondary: fragment shader invocations", r[1], px, 2 * px);
    stats_check("secondary: availability", r[3], 1, 1);
    vkFreeCommandBuffers(C.dev, C.pool, 1, &sec);
    free_buffer(res);

    // 32 geometry shader instances of one point, a strip of 30 triangles each
    if (C.features.geometryShader) {
        VkShaderModule m[3] = {MODULE(kSpv_gs_adj_vert), MODULE(kSpv_gs_rows_geom), MODULE(kSpv_gs_color_frag)};
        VkPipelineLayout layout = empty_layout();
        PipeDesc gd;
        gd.vs = m[0], gd.gs = m[1], gd.fs = m[2], gd.layout = layout, gd.rp = rp, gd.topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        VkPipeline gp = make_pipeline(gd);
        const Vtx pt{0, 0, 1, 1, 1, 1};
        memcpy(G.vb.map, &pt, sizeof(pt));
        begin();
        vkCmdResetQueryPool(C.cmd, all, 0, 1);
        begin_pass(rp, fb, &cc, 1);
        vkCmdBeginQuery(C.cmd, all, 0, 0);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gp);
        vkCmdBindVertexBuffers(C.cmd, 0, 1, &G.vb.buf, &off);
        vkCmdDraw(C.cmd, 1, 1, 0, 0);
        vkCmdEndQuery(C.cmd, all, 0);
        vkCmdEndRenderPass(C.cmd);
        submit();
        if (stats_results(all, v, 11)) {
            stats_check("geometry: input assembly primitives", v[1], 1, 1);
            stats_check("geometry: geometry shader invocations", v[3], 32, 32);
            stats_check("geometry: geometry shader primitives", v[4], 32 * 30, 32 * 30);
            stats_check("geometry: clipping invocations", v[5], 32 * 30, UINT64_MAX);
            stats_check("geometry: fragment shader invocations", v[7], 30 * 32, 4 * 30 * 32); // with helper pixels
        }
        vkDestroyPipeline(C.dev, gp, nullptr);
        vkDestroyPipelineLayout(C.dev, layout, nullptr);
        for (VkShaderModule s : m) vkDestroyShaderModule(C.dev, s, nullptr);
    }

    // two patches of quads in point mode with 21 points each, control shaders with four invocations
    if (C.features.tessellationShader) {
        VkShaderModule m[4] = {MODULE(kSpv_gs_adj_vert), MODULE(kSpv_tess_levels_tesc), MODULE(kSpv_tess_pt_quad_tese),
                               MODULE(kSpv_gs_color_frag)};
        const VkPushConstantRange pcr{VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, 24};
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.pushConstantRangeCount = 1, plci.pPushConstantRanges = &pcr;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
        PipeDesc td;
        td.vs = m[0], td.tcs = m[1], td.tes = m[2], td.fs = m[3], td.layout = layout, td.rp = rp;
        td.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, td.patch = 4;
        VkPipeline tp = make_pipeline(td);
        static constexpr float kLevels[6] = {6, 3, 2, 4, 4, 3};
        constexpr uint32_t kPoints = 6 + 3 + 2 + 4 + 3 * 2;
        begin();
        vkCmdResetQueryPool(C.cmd, all, 0, 1);
        begin_pass(rp, fb, &cc, 1);
        vkCmdBeginQuery(C.cmd, all, 0, 0);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tp);
        vkCmdBindVertexBuffers(C.cmd, 0, 1, &G.vb.buf, &off);
        vkCmdPushConstants(C.cmd, layout, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, sizeof(kLevels), kLevels);
        vkCmdDraw(C.cmd, 8, 1, 0, 0);
        vkCmdEndQuery(C.cmd, all, 0);
        vkCmdEndRenderPass(C.cmd);
        submit();
        if (stats_results(all, v, 11)) {
            stats_check("tessellation: input assembly vertices", v[0], 8, 8);
            stats_check("tessellation: control shader patches", v[8], 2, 2);
            stats_check("tessellation: evaluation shader invocations", v[9], 2 * kPoints, 4 * 2 * kPoints);
            stats_check("tessellation: geometry shader invocations", v[3], 0, 0);
            stats_check("tessellation: clipping invocations", v[5], 2 * kPoints, 2 * kPoints);
            printf("[vksuite] two patches: %llu evaluation shader invocations for %u points\n",
                   static_cast<unsigned long long>(v[9]), 2 * kPoints);
        }
        vkDestroyPipeline(C.dev, tp, nullptr);
        vkDestroyPipelineLayout(C.dev, layout, nullptr);
        for (VkShaderModule s : m) vkDestroyShaderModule(C.dev, s, nullptr);
    }

    // a dispatch of 3x2 groups of 4 invocations
    if (g_compute) {
        const VkDescriptorType t = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        CsPipe c = make_cs(kSpv_groups_comp, sizeof(kSpv_groups_comp), &t, 1, 0);
        Buf b = make_buffer(4 * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        memset(b.map, 0, b.size);
        cs_buffer(c, 0, t, b, 0, VK_WHOLE_SIZE);
        begin();
        vkCmdResetQueryPool(C.cmd, some, 0, 1);
        vkCmdBeginQuery(C.cmd, some, 0, 0);
        bind_cs(c);
        vkCmdDispatch(C.cmd, 3, 2, 1);
        vkCmdEndQuery(C.cmd, some, 0);
        submit();
        if (stats_results(some, v, 3)) stats_check("dispatch: compute shader invocations", v[2], 24, 24);
        // direct and indirect ones, one of them empty
        static const uint32_t kCounts[2][3] = {{2, 2, 1}, {3, 0, 1}};
        Buf n = make_buffer(sizeof(kCounts), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        memcpy(n.map, kCounts, sizeof(kCounts)), memset(b.map, 0, b.size);
        begin();
        vkCmdResetQueryPool(C.cmd, some, 0, 1);
        vkCmdBeginQuery(C.cmd, some, 0, 0);
        bind_cs(c);
        for (uint32_t i = 0; i < 2; ++i) {
            vkCmdDispatch(C.cmd, 1 + i, 1, 1);
            vkCmdDispatchIndirect(C.cmd, n.buf, i * sizeof(kCounts[0]));
        }
        vkCmdEndQuery(C.cmd, some, 0);
        submit();
        if (stats_results(some, v, 3)) stats_check("indirect: compute shader invocations", v[2], 28, 28);
        free_buffer(n);
        free_buffer(b);
        free_cs(c);
    }
    vkDestroyQueryPool(C.dev, all, nullptr);
    vkDestroyQueryPool(C.dev, some, nullptr);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
}

// Draw, dispatches that read its target, a draw of the vertices they wrote, all in one command buffer
void test_compute_graphics() {
    g_test = "compute-graphics";
    if (!g_compute) return;
    const VkDescriptorType t[3] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    CsPipe c = make_cs(kSpv_verts_comp, sizeof(kSpv_verts_comp), t, 3, 4);
    Img a = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fa = make_fb(rp, &a.view, 1), fr = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp;
    VkPipeline p = make_pipeline(pd);
    Buf ub = make_buffer(16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
    Buf vb = make_buffer(4 * 6 * sizeof(Vtx), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSampler samp = VK_NULL_HANDLE;
    vkCreateSampler(C.dev, &sci, nullptr, &samp);
    const VkDescriptorImageInfo ii{samp, a.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = c.set, w.descriptorCount = 1, w.descriptorType = t[0], w.pImageInfo = &ii;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
    cs_buffer(c, 1, t[1], ub, 0, VK_WHOLE_SIZE);
    cs_buffer(c, 2, t[2], vb, 0, VK_WHOLE_SIZE);
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    quad(v, -1, -1, 0, 0, 1, 0, 0), quad(v + 6, 0, -1, 1, 0, 0, 1, 0), quad(v + 12, -1, 0, 0, 1, 0, 0, 1), quad(v + 18, 0, 0, 1, 1, 1, 1, 1);
    const VkClearValue cc = clear_color(0, 0, 0, 1);
    const float tint[2][4] = {{1, 1, 1, 1}, {0.5f, 0.25f, 1, 1}};
    begin();
    begin_pass(rp, fa, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    push(0, 0, 0, kWhite);
    vkCmdDraw(C.cmd, 24, 1, 0, 0);
    vkCmdEndRenderPass(C.cmd);
    barrier(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    bind_cs(c);
    for (uint32_t k = 0; k < 2; ++k) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        const uint32_t first = 2 * k;
        vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        vkCmdUpdateBuffer(C.cmd, ub.buf, 0, 16, tint[k]);
        vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        vkCmdPushConstants(C.cmd, c.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &first);
        vkCmdDispatch(C.cmd, 2, 1, 1);
        vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    begin_pass(rp, fr, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(C.cmd, 0, 1, &vb.buf, &zero);
    push(0, 0, 0, kWhite);
    vkCmdDraw(C.cmd, 24, 1, 0, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 4, 3, {255, 0, 0, 255});
    expect_px(px, W, 12, 28, {0, 255, 0, 255});
    expect_px(px, W, 20, 16, {0, 0, 255, 255});
    expect_px(px, W, 28, 9, {128, 64, 255, 255});
    vkDestroySampler(C.dev, samp, nullptr);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fa, nullptr);
    vkDestroyFramebuffer(C.dev, fr, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_buffer(ub);
    free_buffer(vb);
    free_image(a);
    free_image(rt);
    free_cs(c);
}

// Storage buffers read in the vertex, geometry and fragment stage: the last element of a range up to 80 KiB, one
// past it (0 with robustBufferAccess), then the fragment one after a compute shader wrote it
// big: all stages read one range of more than 128 MiB, filled by transfers
void test_storage_graphics(bool big) {
    constexpr uint32_t kBig = (160u << 20) + 48;
    g_test = big ? "storage-range" : "storage-graphics";
    if (big && C.props.limits.maxStorageBufferRange < kBig) return;
    for (uint32_t i = 0; i < C.mem.memoryHeapCount; ++i)
        if (big && (C.mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && C.mem.memoryHeaps[i].size < 4 * VkDeviceSize{kBig}) return;
    const bool gs = C.features.geometryShader, cs = g_compute;
    const uint32_t range = big ? kBig : (C.props.limits.maxStorageBufferRange < 80 * 1024 ? C.props.limits.maxStorageBufferRange : 80 * 1024) & ~15u;
    const float last[3][4] = {{0.25f, 0, 0, 1}, {0, 0.25f, 0, 0}, {0, 0, 0.25f, 0}};
    Buf b[3];
    VkDescriptorSetLayoutBinding lb[3];
    const VkShaderStageFlags stages[3] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
    if (big) {
        b[0] = make_buffer(range + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
        b[1] = b[2] = b[0];
        begin();
        vkCmdFillBuffer(C.cmd, b[0].buf, 0, range - 16, 0x3f800000u);
        vkCmdUpdateBuffer(C.cmd, b[0].buf, range - 16, 16, last[0]);
        vkCmdFillBuffer(C.cmd, b[0].buf, range, VK_WHOLE_SIZE, 0x3f800000u);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        submit();
    }
    for (uint32_t i = 0; i < 3; ++i) {
        lb[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages[i], nullptr};
        if (big) continue;
        b[i] = make_buffer(range + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        auto* f = reinterpret_cast<float*>(b[i].map);
        for (uint32_t k = 0; k < (range + 256) / 4; ++k) f[k] = k < range / 4 ? 0.0f : 1.0f; // past the range: 1
        memcpy(b[i].map + range - 16, last[i], 16);
    }
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 3, lci.pBindings = lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    check_vk(vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl), "vkCreateDescriptorSetLayout");
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    VkDescriptorBufferInfo bi[3];
    for (uint32_t i = 0; i < 3; ++i) bi[i] = {b[i].buf, 0, range};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.descriptorCount = 3, w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w.pBufferInfo = bi;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
    VkShaderModule vs = module(kSpv_sbuf_vert, sizeof(kSpv_sbuf_vert)), fs = module(kSpv_sbuf_frag, sizeof(kSpv_sbuf_frag));
    VkShaderModule gsm = gs ? module(kSpv_sbuf_geom, sizeof(kSpv_sbuf_geom)) : VK_NULL_HANDLE;
    Img rt[2] = {make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT),
                 make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)};
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb[2] = {make_fb(rp, &rt[0].view, 1), make_fb(rp, &rt[1].view, 1)};
    PipeDesc pd;
    pd.vs = vs, pd.gs = gsm, pd.fs = fs, pd.layout = layout, pd.rp = rp;
    VkPipeline p = make_pipeline(pd);
    const VkDescriptorType st = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    CsPipe c;
    if (cs) {
        c = make_cs(kSpv_sbuf_comp, sizeof(kSpv_sbuf_comp), &st, 1, 0);
        cs_buffer(c, 0, st, b[2], 0, range);
    }
    quad(reinterpret_cast<Vtx*>(G.vb.map), -1, -1, 1, 1, 0, 0, 0, 0);
    const VkClearValue cc = clear_color(0, 0, 0, 0);
    begin();
    for (uint32_t k = 0; k < (cs ? 2u : 1u); ++k) {
        if (k) {
            bind_cs(c);
            vkCmdDispatch(C.cmd, 1, 1, 1);
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0,
                                 nullptr, 0, nullptr);
        }
        begin_pass(rp, fb[k], &cc, 1);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        bind_vb();
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
        vkCmdEndRenderPass(C.cmd);
    }
    submit();
    Rgba px[W * H];
    const uint8_t g = gs ? 64 : 0;
    readback(rt[0], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, W / 2, H / 2, big ? Rgba{static_cast<uint8_t>(gs ? 191 : 128), 0, 0, 255} : Rgba{64, g, 64, 255});
    if (cs) {
        readback(rt[1], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        expect_px(px, W, 3, H - 2, big ? Rgba{0, 0, 255, 0} : Rgba{64, g, 128, 255});
        free_cs(c);
    }
    vkDestroyPipeline(C.dev, p, nullptr);
    for (uint32_t k = 0; k < 2; ++k) vkDestroyFramebuffer(C.dev, fb[k], nullptr), free_image(rt[k]);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    vkDestroyShaderModule(C.dev, vs, nullptr);
    vkDestroyShaderModule(C.dev, fs, nullptr);
    if (gsm) vkDestroyShaderModule(C.dev, gsm, nullptr);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    for (uint32_t i = big ? 2 : 0; i < 3; ++i) free_buffer(b[i]);
}

// Stores and atomics of vertex and fragment shaders: counters, per-vertex and per-pixel results in storage buffers
// and a storage image, read on the host after the submission; the vertex shader stores where it can
void test_graphics_stores() {
    g_test = "graphics-stores";
    const bool vstores = C.features.vertexPipelineStoresAndAtomics;
    if (!C.features.fragmentStoresAndAtomics) {
        printf("[vksuite] skip %s: vertex %u fragment 0\n", g_test, vstores);
        return;
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(C.phys, VK_FORMAT_R32_UINT, &fp);
    if (!check(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, "R32_UINT storage images")) return;
    const VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
                                                {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 3, lci.pBindings = lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    check_vk(vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl), "vkCreateDescriptorSetLayout");
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(PushBlock)}; // of color.vert
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl, plci.pushConstantRangeCount = 1, plci.pPushConstantRanges = &pcr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 2, pci.pPoolSizes = ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    Buf vb = make_buffer(16 + 6 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT), fb = make_buffer(4 + W * H * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    memset(vb.map, 0, vb.size), memset(fb.map, 0, fb.size);
    Img img = make_image(VK_FORMAT_R32_UINT, W, H, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    const VkDescriptorBufferInfo bi[2] = {{vb.buf, 0, VK_WHOLE_SIZE}, {fb.buf, 0, VK_WHOLE_SIZE}};
    const VkDescriptorImageInfo ii{VK_NULL_HANDLE, img.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    w[0].dstSet = set, w[0].descriptorCount = 2, w[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[0].pBufferInfo = bi;
    w[1].dstSet = set, w[1].dstBinding = 2, w[1].descriptorCount = 1, w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w[1].pImageInfo = &ii;
    vkUpdateDescriptorSets(C.dev, 2, w, 0, nullptr);
    VkShaderModule vs = MODULE(kSpv_stores_vert), fs = MODULE(kSpv_stores_frag);
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fbo = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = vstores ? vs : G.color_vs, pd.fs = fs, pd.layout = layout, pd.rp = rp;
    VkPipeline p = make_pipeline(pd);
    if (!check(p != VK_NULL_HANDLE, "pipeline with vertex and fragment stores")) return;
    quad(reinterpret_cast<Vtx*>(G.vb.map), -1, -1, 0, 1, 0, 1, 0); // left half
    begin();
    barrier(img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(C.cmd, img.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    barrier(img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    const VkClearValue cc = clear_color(0, 0, 0, 0);
    begin_pass(rp, fbo, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    bind_vb();
    const PushBlock at{};
    vkCmdPushConstants(C.cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(at), &at);
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    vkCmdEndRenderPass(C.cmd);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &mb, 0, nullptr, 0, nullptr);
    submit();
    const auto* v = reinterpret_cast<const uint32_t*>(vb.map);
    char msg[128];
    snprintf(msg, sizeof(msg), "vertex invocations counted: %u, at least 6", v[0]);
    if (vstores) check(v[0] >= 6, msg);
    bool pos = true;
    const float* f = reinterpret_cast<const float*>(vb.map + 16);
    const Vtx* q = reinterpret_cast<const Vtx*>(G.vb.map);
    for (uint32_t i = 0; i < 6; ++i)
        pos &= f[i * 4] == q[i].x && f[i * 4 + 1] == q[i].y && f[i * 4 + 2] == static_cast<float>(i) && f[i * 4 + 3] == 1.0f;
    if (vstores) check(pos, "vertex positions stored by gl_VertexIndex");
    const auto* fr = reinterpret_cast<const uint32_t*>(fb.map);
    snprintf(msg, sizeof(msg), "fragments counted: %u expected %u", fr[0], W / 2 * H);
    check(fr[0] == W / 2 * H, msg);
    Rgba px[W * H];
    readback(img, VK_IMAGE_LAYOUT_GENERAL, px);
    const auto* iv = reinterpret_cast<const uint32_t*>(px);
    uint32_t bad_hits = 0, bad_img = 0;
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const bool in = x < W / 2;
            bad_hits += fr[1 + y * W + x] != (in ? 1u : 0u);
            bad_img += iv[y * W + x] != (in ? y * 1000 + x + 1 : 0u);
        }
    snprintf(msg, sizeof(msg), "one atomic hit per covered pixel: %u wrong", bad_hits);
    check(!bad_hits, msg);
    snprintf(msg, sizeof(msg), "storage image stores of the covered pixels: %u wrong", bad_img);
    check(!bad_img, msg);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fbo, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    vkDestroyShaderModule(C.dev, vs, nullptr);
    vkDestroyShaderModule(C.dev, fs, nullptr);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    free_image(rt), free_image(img), free_buffer(vb), free_buffer(fb);
}

// stages count in pipeline statistics; no fragment runs and the target keeps its clear colour
void test_discard_stores() {
    g_test = "discard-stores";
    if (!C.features.vertexPipelineStoresAndAtomics || !C.features.fragmentStoresAndAtomics) {
        printf("[vksuite] skip %s: vertex %u fragment %u\n", g_test, C.features.vertexPipelineStoresAndAtomics,
               C.features.fragmentStoresAndAtomics);
        return;
    }
    const VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
                                                {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 3, lci.pBindings = lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    check_vk(vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl), "vkCreateDescriptorSetLayout");
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 2, pci.pPoolSizes = ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    Buf vb = make_buffer(16 + 6 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT), fb = make_buffer(4 + W * H * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    memset(vb.map, 0, vb.size), memset(fb.map, 0, fb.size);
    Img img = make_image(VK_FORMAT_R32_UINT, W, H, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    const VkDescriptorBufferInfo bi[2] = {{vb.buf, 0, VK_WHOLE_SIZE}, {fb.buf, 0, VK_WHOLE_SIZE}};
    const VkDescriptorImageInfo ii{VK_NULL_HANDLE, img.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    w[0].dstSet = set, w[0].descriptorCount = 2, w[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[0].pBufferInfo = bi;
    w[1].dstSet = set, w[1].dstBinding = 2, w[1].descriptorCount = 1, w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w[1].pImageInfo = &ii;
    vkUpdateDescriptorSets(C.dev, 2, w, 0, nullptr);
    VkShaderModule vs = MODULE(kSpv_stores_vert), fs = MODULE(kSpv_stores_frag);
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fbo = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = vs, pd.fs = fs, pd.layout = layout, pd.rp = rp, pd.discard = true;
    VkPipeline p = make_pipeline(pd);
    if (!check(p != VK_NULL_HANDLE, "pipeline with rasterizer discard")) return;
    const bool stats = C.features.pipelineStatisticsQuery;
    VkQueryPool qp = stats ? stats_pool(0x7ff) : VK_NULL_HANDLE;
    quad(reinterpret_cast<Vtx*>(G.vb.map), -1, -1, 0, 1, 0, 1, 0); // left half
    begin();
    barrier(img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    if (stats) vkCmdResetQueryPool(C.cmd, qp, 0, 1);
    const VkClearValue cc = clear_color(0, 0.5f, 1, 1);
    begin_pass(rp, fbo, &cc, 1);
    if (stats) vkCmdBeginQuery(C.cmd, qp, 0, 0);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    bind_vb();
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    if (stats) vkCmdEndQuery(C.cmd, qp, 0);
    vkCmdEndRenderPass(C.cmd);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &mb, 0, nullptr, 0, nullptr);
    submit();
    const auto* v = reinterpret_cast<const uint32_t*>(vb.map);
    char msg[128];
    snprintf(msg, sizeof(msg), "vertex invocations counted: %u, at least 6", v[0]);
    check(v[0] >= 6, msg);
    bool pos = true;
    const float* f = reinterpret_cast<const float*>(vb.map + 16);
    const Vtx* q = reinterpret_cast<const Vtx*>(G.vb.map);
    for (uint32_t i = 0; i < 6; ++i)
        pos &= f[i * 4] == q[i].x && f[i * 4 + 1] == q[i].y && f[i * 4 + 2] == static_cast<float>(i) && f[i * 4 + 3] == 1.0f;
    check(pos, "vertex positions stored by gl_VertexIndex");
    const auto* fr = reinterpret_cast<const uint32_t*>(fb.map);
    snprintf(msg, sizeof(msg), "fragments counted: %u expected 0", fr[0]);
    check(fr[0] == 0, msg);
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 2, H / 2, Rgba{0, 128, 255, 255});
    uint64_t sv[11] = {};
    if (stats && stats_results(qp, sv, 11)) {
        stats_check("input assembly vertices", sv[0], 6, 6);
        stats_check("input assembly primitives", sv[1], 2, 2);
        stats_check("vertex shader invocations", sv[2], 4, 6);
        stats_check("fragment shader invocations", sv[7], 0, 0);
    }
    if (qp) vkDestroyQueryPool(C.dev, qp, nullptr);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fbo, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    vkDestroyShaderModule(C.dev, vs, nullptr);
    vkDestroyShaderModule(C.dev, fs, nullptr);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    free_image(rt), free_image(img), free_buffer(vb), free_buffer(fb);
}

// 16 sampled and 4 storage images in one fragment shader: 20 texture units, within the per-type minimums
void test_texture_units() {
    g_test = "texture-units";
    const VkPhysicalDeviceLimits& l = C.props.limits;
    if (l.maxPerStageDescriptorSampledImages < 16 || l.maxPerStageDescriptorSamplers < 16 ||
        l.maxPerStageDescriptorStorageImages < 4 || !format_has(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        printf("[vksuite] skip %s: %u sampled, %u storage images\n", g_test, l.maxPerStageDescriptorSampledImages,
               l.maxPerStageDescriptorStorageImages);
        return;
    }
    Img t[20];
    for (uint32_t i = 0; i < 20; ++i) { // sampled: red i + 1, storage: green i - 15
        const uint8_t v[4] = {uint8_t(i < 16 ? i + 1 : 0), uint8_t(i < 16 ? 0 : i - 15), 0, 0};
        t[i] = make_texel(VK_FORMAT_R8G8B8A8_UNORM, v, 4, 0, i >= 16);
    }
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSampler smp = VK_NULL_HANDLE;
    vkCreateSampler(C.dev, &sci, nullptr, &smp);
    const VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 2, lci.pBindings = lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    check_vk(vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl), "vkCreateDescriptorSetLayout");
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4}};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 2, pci.pPoolSizes = ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    VkDescriptorImageInfo ii[20];
    for (uint32_t i = 0; i < 20; ++i)
        ii[i] = {smp, t[i].view, i < 16 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    for (uint32_t k = 0; k < 2; ++k)
        w[k].dstSet = set, w[k].dstBinding = k, w[k].descriptorCount = lb[k].descriptorCount,
        w[k].descriptorType = lb[k].descriptorType, w[k].pImageInfo = ii + 16 * k;
    vkUpdateDescriptorSets(C.dev, 2, w, 0, nullptr);
    VkShaderModule fs = module(kSpv_units_frag, sizeof(kSpv_units_frag));
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = G.tex_vs, pd.fs = fs, pd.layout = layout, pd.rp = rp, pd.color_input = false;
    VkPipeline p = make_pipeline(pd);
    if (check(p != VK_NULL_HANDLE, "pipeline with 20 texture units")) {
        const float pos[12] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
        memcpy(G.vb.map, pos, sizeof(pos));
        const VkClearValue cc = clear_color(0, 0, 0, 1);
        begin();
        begin_pass(rp, fb, &cc, 1);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        bind_vb();
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
        vkCmdEndRenderPass(C.cmd);
        submit();
        Rgba px[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        expect_px(px, W, W / 2, H / 2, {136, 10, 0, 0}); // red 1 + .. + 16, green 1 + .. + 4
        vkDestroyPipeline(C.dev, p, nullptr);
    }
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
    vkDestroyShaderModule(C.dev, fs, nullptr);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    vkDestroySampler(C.dev, smp, nullptr);
    for (Img& x : t) free_image(x);
}

// Each group of a 3D grid and of a grid beyond one launch of VRAM shared memory runs exactly once
void test_compute_groups() {
    g_test = "compute-groups";
    if (!g_compute) return;
    const VkDescriptorType t = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    CsPipe cs[2] = {make_cs(kSpv_groupid_comp, sizeof(kSpv_groupid_comp), &t, 1, 0),
                    make_cs(kSpv_groups_comp, sizeof(kSpv_groups_comp), &t, 1, 0)};
    const uint32_t grids[3][4] = {{3, 2, 4, 0}, {3, 2, 4, 1}, {1500, 1, 1, 1}}; // x, y, z, with 16 KiB shared memory
    for (const auto& g : grids) {
        CsPipe& c = cs[g[3]];
        const uint32_t n = g[0] * g[1] * g[2];
        Buf b = make_buffer(4 + n * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        memset(b.map, 0, b.size);
        cs_buffer(c, 0, t, b, 0, VK_WHOLE_SIZE);
        begin();
        bind_cs(c);
        vkCmdDispatch(C.cmd, g[0], g[1], g[2]);
        cs_memory_barrier();
        submit();
        const auto* v = reinterpret_cast<const uint32_t*>(b.map);
        auto* seen = static_cast<uint8_t*>(calloc(n, 1));
        uint32_t bad = 0, first = 0;
        for (uint32_t i = 0; i < n && i < v[0] && seen; ++i) {
            const uint32_t x = v[1 + i] & 0xfff, y = v[1 + i] >> 12 & 0xfff, z = v[1 + i] >> 24;
            const uint32_t k = (z * g[1] + y) * g[0] + x;
            if ((x >= g[0] || y >= g[1] || z >= g[2] || seen[k]++) && !bad++) first = v[1 + i];
        }
        char msg[160];
        snprintf(msg, sizeof(msg), "%ux%ux%u groups%s each once: %u recorded, %u wrong, first (%u %u %u)", g[0], g[1], g[2],
                 g[3] ? " with shared memory" : "", v[0], bad, first & 0xfff, first >> 12 & 0xfff, first >> 24);
        check(seen && v[0] == n && !bad, msg);
        free(seen);
        free_buffer(b);
    }
    free_cs(cs[0]);
    free_cs(cs[1]);
}
