// Vulkan 1.0 conformance suite: dual-source blend, multisampling, geometry and tessellation tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vksuite_priv.h"
#include "shaders.h"

// --- Multisampling ---

constexpr uint32_t kCounts[4] = {2, 4, 8, 16};

// Blend factors of the second fragment colour, one per quarter, and the same program without blending
void test_dual_source() {
    g_test = "dual-source";
    if (!C.features.dualSrcBlend) {
        printf("[vksuite] no dual source blending\n");
        return;
    }
    check(C.props.limits.maxFragmentDualSrcAttachments >= 1, "maxFragmentDualSrcAttachments >= 1");
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    VkShaderModule fs = MODULE(kSpv_dual_frag);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = fs, pd.layout = G.push_layout, pd.rp = rp, pd.blend = true;
    const VkBlendFactor f[4][2] = {{VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR},
                                   {VK_BLEND_FACTOR_SRC1_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA},
                                   {VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR, VK_BLEND_FACTOR_SRC1_ALPHA},
                                   {VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO}};
    VkPipeline p[4];
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    for (uint32_t i = 0; i < 4; ++i) {
        pd.src = f[i][0], pd.dst = f[i][1], pd.blend = i < 3;
        p[i] = make_pipeline(pd);
        const float x = i & 1 ? 0.0f : -1.0f, y = i & 2 ? 0.0f : -1.0f;
        quad(v + 6 * i, x, y, x + 1, y + 1, 0.8f, 0.6f, 0.4f, 1.0f);
    }
    begin();
    const VkClearValue cc = clear_color(0.2f, 0.4f, 1, 0.6f);
    begin_pass(rp, fb, &cc, 1);
    bind_vb();
    const float c1[4] = {1, 0.5f, 0, 0.25f};
    push(0, 0, 0, c1);
    for (uint32_t i = 0; i < 4; ++i) {
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p[i]);
        vkCmdDraw(C.cmd, 6, 1, 6 * i, 0);
    }
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 8, 8, {204, 128, 255, 179});   // c1 c0 + (1 - c1) dst; alpha 0.25 + 0.75 * 0.6
    expect_px(px, W, 24, 8, {89, 115, 217, 179});   // 0.25 c0 + 0.75 dst
    expect_px(px, W, 8, 24, {13, 102, 166, 230});   // (1 - c1) c0 + 0.25 dst
    expect_px(px, W, 24, 24, {204, 153, 102, 255}); // c0
    for (VkPipeline x : p) vkDestroyPipeline(C.dev, x, nullptr);
    vkDestroyShaderModule(C.dev, fs, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
}

// Fragment shader reading one image at binding 1, drawn over the whole target
struct ImagePass {
    VkShaderModule fs = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkSampler smp = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
};

ImagePass make_image_pass(const uint32_t* code, size_t bytes, VkDescriptorType type, PipeDesc pd, VkShaderModule vs = VK_NULL_HANDLE) {
    ImagePass r;
    r.fs = module(code, bytes);
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    vkCreateSampler(C.dev, &sci, nullptr, &r.smp);
    const VkDescriptorSetLayoutBinding lb{1, type, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 1, lci.pBindings = &lb;
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &r.dsl);
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &r.dsl;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &r.layout);
    const VkDescriptorPoolSize ps{type, 1};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &r.pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = r.pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &r.dsl;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &r.set), "vkAllocateDescriptorSets");
    pd.vs = vs ? vs : G.tex_vs, pd.fs = r.fs, pd.layout = r.layout, pd.color_input = false;
    r.pipe = make_pipeline(pd);
    return r;
}

void image_pass_view(const ImagePass& p, VkDescriptorType type, VkImageView view) {
    const VkDescriptorImageInfo ii{p.smp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = p.set, w.dstBinding = 1, w.descriptorCount = 1, w.descriptorType = type, w.pImageInfo = &ii;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
}

constexpr uint32_t kFullQuad = 60; // quad of the vertex buffer holding positions only

void draw_image_pass(const ImagePass& p) {
    const float pos[12] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    memcpy(G.vb.map + kFullQuad * 6 * sizeof(Vtx), pos, sizeof(pos));
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipe);
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, 0, 1, &p.set, 0, nullptr);
    bind_vb(kFullQuad * 6 * sizeof(Vtx));
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
}

void free_image_pass(ImagePass& p) {
    vkDestroyPipeline(C.dev, p.pipe, nullptr);
    vkDestroyDescriptorPool(C.dev, p.pool, nullptr);
    vkDestroyPipelineLayout(C.dev, p.layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, p.dsl, nullptr);
    vkDestroySampler(C.dev, p.smp, nullptr);
    vkDestroyShaderModule(C.dev, p.fs, nullptr);
    p = ImagePass{};
}

// Multisampled colour (and depth) cleared or loaded, resolved to a single-sampled attachment if resolve is set
VkRenderPass make_ms_pass(uint32_t n, VkFormat depth, bool resolve, VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_CLEAR) {
    VkAttachmentDescription att[3]{};
    uint32_t k = 0;
    const bool ld = load == VK_ATTACHMENT_LOAD_OP_LOAD;
    for (VkAttachmentDescription& a : att) {
        a.format = kColorFmt, a.samples = static_cast<VkSampleCountFlagBits>(n), a.loadOp = a.stencilLoadOp = load;
        a.storeOp = a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.initialLayout = ld ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        a.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    const VkAttachmentReference cref{k++, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference rref{}, zref{};
    if (resolve) {
        att[k].samples = VK_SAMPLE_COUNT_1_BIT, att[k].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[k].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        rref = {k++, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    }
    if (depth != VK_FORMAT_UNDEFINED) {
        att[k].format = depth;
        zref = {k++, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    }
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1, sp.pColorAttachments = &cref, sp.pResolveAttachments = resolve ? &rref : nullptr;
    sp.pDepthStencilAttachment = depth != VK_FORMAT_UNDEFINED ? &zref : nullptr;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = k, ci.pAttachments = att, ci.subpassCount = 1, ci.pSubpasses = &sp;
    VkRenderPass rp = VK_NULL_HANDLE;
    check_vk(vkCreateRenderPass(C.dev, &ci, nullptr, &rp), "vkCreateRenderPass multisampled");
    return rp;
}

// Distinct colour of sample i
void sample_color(uint32_t i, float* c) {
    c[0] = static_cast<float>(i & 3) / 3.0f, c[1] = static_cast<float>(i >> 2 & 3) / 3.0f, c[2] = (i & 1) ? 1.0f : 0.0f, c[3] = 1.0f;
}

Rgba to_rgba(const float* c) {
    return {static_cast<uint8_t>(c[0] * 255.0f + 0.5f), static_cast<uint8_t>(c[1] * 255.0f + 0.5f), static_cast<uint8_t>(c[2] * 255.0f + 0.5f),
            static_cast<uint8_t>(c[3] * 255.0f + 0.5f)};
}

void expect_samples(const Rgba* px, uint32_t n, uint32_t y, uint32_t shift = 0) {
    for (uint32_t i = 0; i < n; ++i) {
        float c[4];
        sample_color((i + shift) % n, c);
        expect_px(px, W, i * W / n + W / n / 2, y, to_rgba(c));
    }
}

void test_ms_limits() {
    g_test = "ms-limits";
    const VkPhysicalDeviceLimits& l = C.props.limits;
    check(l.framebufferColorSampleCounts & 1, "single-sampled framebuffers");
    if (l.framebufferColorSampleCounts == 1) printf("[vksuite] no multisampling\n");
    VkImageFormatProperties ip{};
    const VkImageUsageFlags rt = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    vkGetPhysicalDeviceImageFormatProperties(C.phys, kColorFmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, rt, 0, &ip);
    check((ip.sampleCounts & l.framebufferColorSampleCounts) == l.framebufferColorSampleCounts, "colour attachment sample counts");
    vkGetPhysicalDeviceImageFormatProperties(C.phys, C.depth_fmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0, &ip);
    check((ip.sampleCounts & l.framebufferDepthSampleCounts) == l.framebufferDepthSampleCounts, "depth attachment sample counts");
    vkGetPhysicalDeviceImageFormatProperties(C.phys, kColorFmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, rt,
                                             VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, &ip);
    check(ip.sampleCounts == VK_SAMPLE_COUNT_1_BIT, "cube compatible images have one sample");
    vkGetPhysicalDeviceImageFormatProperties(C.phys, kColorFmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &ip);
    check(ip.sampleCounts == VK_SAMPLE_COUNT_1_BIT, "linear images have one sample");
}

// Coverage of an edge, resolve attachment, vkCmdResolveImage, sample mask, alpha to coverage and alpha to one
void test_ms_resolve(uint32_t n) {
    static char name[32];
    snprintf(name, sizeof(name), "ms-resolve-%ux", n);
    g_test = name;
    const VkImageUsageFlags u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    Img ms = make_image(kColorFmt, W, H, u, VK_IMAGE_TILING_OPTIMAL, 0, n);
    Img rt = make_image(kColorFmt, W, H, u), cp = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_ms_pass(n, VK_FORMAT_UNDEFINED, true);
    const VkImageView views[2] = {ms.view, rt.view};
    VkFramebuffer fb = make_fb(rp, views, 2);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp, pd.samples = n;
    VkPipeline p[4]{};
    p[0] = make_pipeline(pd);
    pd.sample_mask = 1;
    p[1] = make_pipeline(pd);
    pd.sample_mask = ~0u, pd.alpha_to_coverage = true;
    p[2] = make_pipeline(pd);
    pd.alpha_to_coverage = false, pd.alpha_to_one = true;
    p[3] = C.features.alphaToOne ? make_pipeline(pd) : VK_NULL_HANDLE;
    Vtx* v = reinterpret_cast<Vtx*>(G.vb.map);
    const Vtx tri[3] = {{-1, -1, 1, 1, 1, 1}, {1, -1, 1, 1, 1, 1}, {-1, 1, 1, 1, 1, 1}};
    memcpy(v, tri, sizeof(tri));
    quad(v + 6, -1, -1, 1, 1, 1, 1, 1, 0.5f);
    for (uint32_t i = 0; i < 4; ++i) {
        if (!p[i]) continue;
        begin();
        const VkClearValue cc = clear_color(0, 0, 0, 0);
        begin_pass(rp, fb, &cc, 1);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p[i]);
        bind_vb();
        push(0, 0, 0, kWhite);
        vkCmdDraw(C.cmd, i ? 6 : 3, 1, i ? 6 : 0, 0);
        vkCmdEndRenderPass(C.cmd);
        barrier(cp, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageResolve r{};
        r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, r.extent = {W, H, 1};
        vkCmdResolveImage(C.cmd, ms.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cp.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        submit();
        Rgba px[W * H], px2[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        readback(cp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, px2);
        check(!memcmp(px, px2, sizeof(px)), "vkCmdResolveImage equals the resolve attachment");
        if (i == 0) {
            expect_px(px, W, 4, 4, {255, 255, 255, 255});
            expect_px(px, W, 28, 28, {0, 0, 0, 0});
            for (uint32_t y = 4; y < H; y += 12) { // the edge x + y = 32 halves these pixels
                const uint8_t c = px[y * W + W - 1 - y].r;
                check(c >= 255 / 5 && c <= 255 * 4 / 5, "partly covered edge pixel");
            }
        } else if (i == 1) {
            const uint8_t c = static_cast<uint8_t>((255 + n / 2) / n);
            expect_px(px, W, 4, 4, {c, c, c, static_cast<uint8_t>((128 + n / 2) / n)});
        } else if (i == 2) { // average over a block: the coverage may be dithered
            uint32_t sum = 0;
            for (uint32_t y = 8; y < 16; ++y)
                for (uint32_t x = 8; x < 16; ++x) sum += px[y * W + x].r;
            check(sum / 64 >= 255 * 3 / 8 && sum / 64 <= 255 * 5 / 8, "alpha 0.5 covers half of the samples");
        } else {
            expect_px(px, W, 4, 4, {255, 255, 255, 255});
        }
    }
    for (VkPipeline x : p) vkDestroyPipeline(C.dev, x, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(cp);
    free_image(rt);
    free_image(ms);
}

// The stencil aspect of a depth/stencil image cleared by a render pass, read through a stencil view (sample 3 when
// multisampled)
void test_stencil_sampling(uint32_t n) {
    static char name[32];
    snprintf(name, sizeof(name), "stencil-sampling-%ux", n);
    g_test = name;
    const VkPhysicalDeviceLimits& l = C.props.limits;
    if (C.ds_fmt == VK_FORMAT_UNDEFINED || !format_has(C.ds_fmt, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ||
        (n > 1 && !(l.sampledImageStencilSampleCounts & l.framebufferStencilSampleCounts & l.framebufferColorSampleCounts & n)))
        return;
    const uint32_t sv = n > 1 ? 0xa5 : 0x5a;
    Img cl = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_TILING_OPTIMAL, 0, n);
    Img zs = make_image(C.ds_fmt, W, H, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                        VK_IMAGE_TILING_OPTIMAL, 0, n);
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = zs.img, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = C.ds_fmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
    VkImageView sview = VK_NULL_HANDLE;
    check_vk(vkCreateImageView(C.dev, &vi, nullptr, &sview), "stencil aspect view");
    VkRenderPass rp = n > 1 ? make_ms_pass(n, C.ds_fmt, false) : make_pass(1, C.ds_fmt), out = make_pass(1, VK_FORMAT_UNDEFINED);
    const VkImageView views[2] = {cl.view, zs.view};
    VkFramebuffer fb = make_fb(rp, views, 2), ofb = make_fb(out, &rt.view, 1);
    const VkDescriptorType type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    PipeDesc od;
    od.rp = out;
    ImagePass ip = n > 1 ? make_image_pass(kSpv_stencil_ms_frag, sizeof(kSpv_stencil_ms_frag), type, od)
                         : make_image_pass(kSpv_stencil_frag, sizeof(kSpv_stencil_frag), type, od);
    image_pass_view(ip, type, sview);
    begin();
    const VkClearValue cc[2] = {clear_color(0, 0, 0, 0), clear_ds(0.5f, sv)};
    begin_pass(rp, fb, cc, 2);
    vkCmdEndRenderPass(C.cmd);
    barrier(zs, n > 1 ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const VkClearValue oc = clear_color(0, 0, 0, 0);
    begin_pass(out, ofb, &oc, 1);
    draw_image_pass(ip);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 5, 7, {uint8_t(sv), 0, 0, 1}, 0);
    expect_px(px, W, 27, 20, {uint8_t(sv), 0, 0, 1}, 0);
    free_image_pass(ip);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyFramebuffer(C.dev, ofb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    vkDestroyRenderPass(C.dev, out, nullptr);
    vkDestroyImageView(C.dev, sview, nullptr);
    free_image(rt);
    free_image(zs);
    free_image(cl);
}

// Samples written one by one through the sample mask, then fetched as a texture, from a copy and from array layers
void test_ms_fetch(uint32_t n) {
    static char name[32];
    snprintf(name, sizeof(name), "ms-fetch-%ux", n);
    g_test = name;
    if (!(C.props.limits.sampledImageColorSampleCounts & n)) return;
    const VkImageUsageFlags u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                VK_IMAGE_USAGE_SAMPLED_BIT;
    Img ms = make_image(kColorFmt, W, H, u, VK_IMAGE_TILING_OPTIMAL, 0, n), arr = make_image(kColorFmt, W, H, u, VK_IMAGE_TILING_OPTIMAL, 0, n, 2);
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    const bool depth = C.props.limits.sampledImageDepthSampleCounts & C.props.limits.framebufferDepthSampleCounts & n;
    Img zs = depth ? make_image(C.depth_fmt, W, H, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                VK_IMAGE_TILING_OPTIMAL, 0, n) : Img{};
    const VkFormat zf = depth ? C.depth_fmt : VK_FORMAT_UNDEFINED;
    VkRenderPass rp = make_ms_pass(n, zf, false), out = make_pass(1, VK_FORMAT_UNDEFINED);
    const VkImageView views[2] = {ms.view, zs.view};
    VkFramebuffer fb = make_fb(rp, views, depth ? 2 : 1), ofb = make_fb(out, &rt.view, 1);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp, pd.samples = n;
    pd.depth = depth, pd.depth_op = VK_COMPARE_OP_ALWAYS;
    VkPipeline p[16]{};
    for (uint32_t i = 0; i < n; ++i) pd.sample_mask = 1u << i, p[i] = make_pipeline(pd);
    quad(reinterpret_cast<Vtx*>(G.vb.map), -1, -1, 1, 1, 1, 1, 1);
    begin();
    const VkClearValue cc[2] = {clear_color(0, 0, 0, 0), clear_ds(1, 0)};
    begin_pass(rp, fb, cc, 2);
    bind_vb();
    for (uint32_t i = 0; i < n; ++i) {
        float c[4];
        sample_color(i, c);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p[i]);
        push(0, 0, static_cast<float>(i) / 16.0f, c);
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
    }
    vkCmdEndRenderPass(C.cmd);
    // layer 1 takes a copy, layer 0 a clear and a partial copy
    barrier(arr, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkImageSubresourceRange sr{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue green = clear_color(0, 1, 0, 1).color;
    vkCmdClearColorImage(C.cmd, arr.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &green, 1, &sr);
    VkImageCopy r[2]{};
    for (VkImageCopy& x : r) x.srcSubresource = x.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, x.extent = {W, H, 1};
    r[0].dstSubresource.baseArrayLayer = 1;
    r[1].dstOffset = {0, 8, 0}, r[1].extent = {W, 4, 1};
    vkCmdCopyImage(C.cmd, ms.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, arr.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, r);
    barrier(ms, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(arr, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (depth) barrier(zs, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    submit();
    const VkDescriptorType type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    PipeDesc od;
    od.rp = out;
    ImagePass ip[2] = {make_image_pass(kSpv_ms_fetch_frag, sizeof(kSpv_ms_fetch_frag), type, od),
                       make_image_pass(kSpv_ms_array_frag, sizeof(kSpv_ms_array_frag), type, od)};
    const VkImageView src[3] = {ms.view, arr.view, zs.view};
    for (uint32_t k = 0; k < (depth ? 3u : 2u); ++k) {
        const ImagePass& pass = ip[k == 1];
        image_pass_view(pass, type, src[k]);
        begin();
        begin_pass(out, ofb, cc, 1);
        draw_image_pass(pass);
        vkCmdEndRenderPass(C.cmd);
        submit();
        Rgba px[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        if (k == 0) expect_samples(px, n, 4), expect_samples(px, n, 28);
        else if (k == 1) {
            expect_px(px, W, 1, 4, {0, 255, 0, 255});
            expect_px(px, W, 30, 13, {0, 255, 0, 255});
            expect_samples(px, n, 10);
            expect_samples(px, n, 24);
        } else
            for (uint32_t i = 0; i < n; ++i)
                check(near(px[4 * W + i * W / n + W / n / 2].r, static_cast<int>(i * 255 / 16), 2), "depth of one sample");
    }
    for (ImagePass& x : ip) free_image_pass(x);
    for (VkPipeline x : p) vkDestroyPipeline(C.dev, x, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyFramebuffer(C.dev, ofb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    vkDestroyRenderPass(C.dev, out, nullptr);
    if (depth) free_image(zs);
    free_image(rt);
    free_image(arr);
    free_image(ms);
}

// Multisampled input attachment read sample by sample in the next subpass, and resolve of a layered framebuffer
void test_ms_input(uint32_t n) {
    static char name[32];
    snprintf(name, sizeof(name), "ms-input-%ux", n);
    g_test = name;
    if (!(C.props.limits.sampledImageColorSampleCounts & n)) return;
    const VkImageUsageFlags u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    Img ms = make_image(kColorFmt, W, H, u, VK_IMAGE_TILING_OPTIMAL, 0, n);
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkAttachmentDescription att[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        att[i].format = kColorFmt, att[i].samples = static_cast<VkSampleCountFlagBits>(i ? 1u : n);
        att[i].loadOp = att[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att[i].finalLayout = i ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    const VkAttachmentReference c0{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, c1{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference in{0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkSubpassDescription sp[2]{};
    sp[0].colorAttachmentCount = sp[1].colorAttachmentCount = 1, sp[0].pColorAttachments = &c0, sp[1].pColorAttachments = &c1;
    sp[1].inputAttachmentCount = 1, sp[1].pInputAttachments = &in;
    const VkSubpassDependency dep{0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT};
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 2, ci.pAttachments = att, ci.subpassCount = 2, ci.pSubpasses = sp, ci.dependencyCount = 1, ci.pDependencies = &dep;
    VkRenderPass rp = VK_NULL_HANDLE;
    check_vk(vkCreateRenderPass(C.dev, &ci, nullptr, &rp), "vkCreateRenderPass input attachment");
    const VkImageView views[2] = {ms.view, rt.view};
    VkFramebuffer fb = make_fb(rp, views, 2);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp, pd.samples = n;
    VkPipeline p[16]{};
    for (uint32_t i = 0; i < n; ++i) pd.sample_mask = 1u << i, p[i] = make_pipeline(pd);
    const VkSpecializationMapEntry me{0, 0, 4};
    const VkSpecializationInfo si{1, &me, 4, &n};
    PipeDesc id;
    id.rp = rp, id.subpass = 1, id.fs_spec = &si;
    ImagePass ip = make_image_pass(kSpv_ms_input_frag, sizeof(kSpv_ms_input_frag), VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, id);
    image_pass_view(ip, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, ms.view);
    quad(reinterpret_cast<Vtx*>(G.vb.map), -1, -1, 1, 1, 1, 1, 1);
    begin();
    const VkClearValue cc[2] = {clear_color(0, 0, 0, 0), clear_color(0, 0, 0, 0)};
    begin_pass(rp, fb, cc, 2);
    bind_vb();
    for (uint32_t i = 0; i < n; ++i) {
        float c[4];
        sample_color((i + 1) % n, c);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p[i]);
        push(0, 0, 0, c);
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
    }
    vkCmdNextSubpass(C.cmd, VK_SUBPASS_CONTENTS_INLINE);
    draw_image_pass(ip);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_samples(px, n, 4, 1);
    expect_samples(px, n, 28, 1);
    free_image_pass(ip);
    for (VkPipeline x : p) vkDestroyPipeline(C.dev, x, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    // both layers are cleared and resolved
    const VkImageUsageFlags lu = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    Img la = make_image(kColorFmt, W, H, lu, VK_IMAGE_TILING_OPTIMAL, 0, n, 2), lr = make_image(kColorFmt, W, H, lu, VK_IMAGE_TILING_OPTIMAL, 0, 1, 2);
    rp = make_ms_pass(n, VK_FORMAT_UNDEFINED, true);
    const VkImageView lv[2] = {la.view, lr.view};
    fb = make_fb(rp, lv, 2, 2);
    begin();
    const VkClearValue blue = clear_color(0, 0, 1, 1);
    begin_pass(rp, fb, &blue, 1);
    vkCmdEndRenderPass(C.cmd);
    submit();
    for (uint32_t l = 0; l < 2; ++l) {
        readback(lr, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px, l);
        expect_px(px, W, 4, 4, {0, 0, 255, 255});
    }
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(lr);
    free_image(la);
    free_image(rt);
    free_image(ms);
}

// Alpha to coverage also applies to single-sampled rasterization
void test_alpha_coverage_1x() {
    g_test = "alpha-to-coverage-1x";
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1);
    PipeDesc pd;
    pd.vs = G.color_vs, pd.fs = G.color_fs, pd.layout = G.push_layout, pd.rp = rp, pd.alpha_to_coverage = true;
    VkPipeline p = make_pipeline(pd);
    quad(reinterpret_cast<Vtx*>(G.vb.map), -1, -1, 0, 1, 1, 0, 0, 0);
    quad(reinterpret_cast<Vtx*>(G.vb.map) + 6, 0, -1, 1, 1, 1, 0, 0, 1);
    begin();
    const VkClearValue cc = clear_color(0, 0, 1, 1);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    push(0, 0, 0, kWhite);
    vkCmdDraw(C.cmd, 12, 1, 0, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    Rgba px[W * H];
    readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
    expect_px(px, W, 4, 4, {0, 0, 255, 255});
    expect_px(px, W, 28, 28, {255, 0, 0, 255});
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
}

// Standard sample locations in 1/16 pixel
const uint8_t* sample_pos(uint32_t n) {
    static constexpr uint8_t k2[] = {12, 12, 4, 4}, k4[] = {6, 2, 14, 6, 2, 10, 10, 14};
    static constexpr uint8_t k8[] = {9, 5, 7, 11, 13, 9, 5, 3, 3, 13, 1, 7, 11, 15, 15, 1};
    static constexpr uint8_t k16[] = {9, 9, 7, 5, 5, 10, 12, 7, 3, 6, 10, 13, 13, 11, 11, 3, 6, 14, 8, 1, 4, 2, 2, 12, 0, 8, 15, 4, 14, 15, 1, 0};
    return n == 2 ? k2 : n == 4 ? k4 : n == 8 ? k8 : k16;
}

// SampleId, SamplePosition, SampleMask, sample inputs, interpolateAt*() and minSampleShading, read back sample by sample
void test_sample_shading(uint32_t n) {
    static char name[32];
    snprintf(name, sizeof(name), "sample-shading-%ux", n);
    g_test = name;
    if (!C.features.sampleRateShading || !(C.props.limits.sampledImageColorSampleCounts & n)) {
        printf("[vksuite] no sample rate shading\n");
        return;
    }
    if (!C.props.limits.standardSampleLocations) return;
    const VkImageUsageFlags u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    Img ms = make_image(kColorFmt, W, H, u, VK_IMAGE_TILING_OPTIMAL, 0, n);
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkRenderPass rp = make_ms_pass(n, VK_FORMAT_UNDEFINED, false), out = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &ms.view, 1), ofb = make_fb(out, &rt.view, 1);
    VkShaderModule vs = MODULE(kSpv_sample_vert), fs[3] = {MODULE(kSpv_sample_frag), MODULE(kSpv_interp_frag), MODULE(kSpv_coord_frag)};
    const VkDescriptorType type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    PipeDesc od;
    od.rp = out;
    ImagePass ip = make_image_pass(kSpv_ms_fetch_frag, sizeof(kSpv_ms_fetch_frag), type, od);
    image_pass_view(ip, type, ms.view);
    const VkSpecializationMapEntry me{0, 0, 4};
    const VkSpecializationInfo si{1, &me, 4, &n};
    const uint8_t* pos = sample_pos(n);
    constexpr float kEdge = 31.4f; // the last row is covered partially
    const float y1 = kEdge / 16.0f - 1.0f, v[12] = {-1, -1, 1, -1, 1, y1, -1, -1, 1, y1, -1, y1};
    memcpy(G.vb.map, v, sizeof(v));
    for (uint32_t k = 0; k < 4; ++k) { // coord.frag without and with minSampleShading
        PipeDesc pd;
        pd.vs = vs, pd.fs = fs[k < 2 ? k : 2], pd.layout = G.push_layout, pd.rp = rp, pd.samples = n, pd.color_input = false;
        pd.sample_shading = k == 3, pd.fs_spec = k < 2 ? &si : nullptr;
        VkPipeline p = make_pipeline(pd);
        begin();
        const VkClearValue cc = clear_color(0, 0, 1, 0);
        begin_pass(rp, fb, &cc, 1);
        vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        bind_vb();
        vkCmdDraw(C.cmd, 6, 1, 0, 0);
        vkCmdEndRenderPass(C.cmd);
        barrier(ms, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        begin_pass(out, ofb, &cc, 1);
        draw_image_pass(ip);
        vkCmdEndRenderPass(C.cmd);
        submit();
        Rgba px[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
        auto at = [](int x, int y, int b) { // 1/16 pixel
            auto c = [](int s) { return static_cast<uint8_t>((s * 255 + 8) / 16); };
            return Rgba{c(x), c(y), static_cast<uint8_t>(b), 255};
        };
        const Rgba clear{0, 0, 255, 0}, white{255, 255, 255, 255};
        uint32_t bad[8]{};
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const uint32_t i = x * n / W, band = y / 4, o = x & (n - 1), m = x & 15; // i: sample shown here
                const int sx = pos[2 * i], sy = pos[2 * i + 1];
                const Rgba g = px[y * W + x];
                Rgba want = clear;
                if (y + 1 == H && static_cast<float>(sy) >= 16 * (kEdge - 31)) {
                    // not covered
                } else if (k >= 2) {
                    want = k == 2 ? at(8, 8, 0) : at(sx, sy, 0);
                } else if (band == 7) { // anywhere in the covered part of the pixel
                    const int lim = y + 1 == H ? 104 : 256;
                    bad[band] += !(g.b == 255 && g.a == 255 && g.g <= lim);
                    continue;
                } else if (k == 0) {
                    const uint32_t j = n - 1 - i;
                    want = band == 0 ? at(sx, sy, static_cast<int>(i * 255 / 16)) : band == 3 ? at(pos[2 * j], pos[2 * j + 1], 255)
                         : band == 5 ? (0x5 >> i & 1 ? white : clear) : band == 6 ? Rgba{255, 255, 0, 255} : at(sx, sy, 255);
                } else if (band == 6) { // at least the sample itself, none outside the pixel
                    const uint32_t mask = g.r | static_cast<uint32_t>(g.g) << 8;
                    bad[band] += !(mask >> i & 1) || mask >> n || g.a != 255;
                    continue;
                } else {
                    want = band == 0 ? at(pos[2 * o], pos[2 * o + 1], 255) : band == 1 ? at(pos[2], pos[3], 255) : band == 2 ? at(12, 2, 255)
                         : band == 3 ? at(static_cast<int>(m), static_cast<int>(15 - m), 255) : band == 4 ? at(8, 8, 255) : o == i ? white : clear;
                }
                const bool ok = near(g.r, want.r, 3) && near(g.g, want.g, 3) && near(g.b, want.b, 3) && near(g.a, want.a, 3);
                if (!ok && !bad[band]++) expect_px(px, W, x, y, want, 3);
            }
        static constexpr const char* kWhat[4][8] = {
            {"gl_SamplePosition, gl_SampleID", "gl_FragCoord, gl_SampleMaskIn", "sample in", "interpolateAtSample", "interpolateAtOffset",
             "gl_SampleMask", "derivatives", "interpolateAtCentroid"},
            {"interpolateAtSample", "interpolateAtSample of an array", "interpolateAtOffset", "interpolateAtOffset dynamic", "gl_FragCoord",
             "gl_SampleMask", "gl_SampleMaskIn", "interpolateAtCentroid"},
            {"pixel centres"}, {"minSampleShading"}};
        for (uint32_t b = 1; k >= 2 && b < 8; ++b) bad[0] += bad[b];
        for (uint32_t b = 0; b < (k < 2 ? 8u : 1u); ++b) check(!bad[b], k < 2 ? kWhat[k][b] : kWhat[k][0]);
        vkDestroyPipeline(C.dev, p, nullptr);
    }
    free_image_pass(ip);
    for (VkShaderModule m : fs) vkDestroyShaderModule(C.dev, m, nullptr);
    vkDestroyShaderModule(C.dev, vs, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyFramebuffer(C.dev, ofb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    vkDestroyRenderPass(C.dev, out, nullptr);
    free_image(rt);
    free_image(ms);
}

void test_multisample() {
    test_ms_limits();
    test_alpha_coverage_1x();
    for (uint32_t n : kCounts) {
        if (!(C.props.limits.framebufferColorSampleCounts & n)) continue;
        test_ms_resolve(n);
        test_ms_fetch(n);
        test_ms_input(n);
        test_sample_shading(n);
    }
    test_stencil_sampling(1);
    test_stencil_sampling(4);
}

// --- Geometry shaders ---


void test_gs_limits() {
    g_test = "geometry-limits";
    const VkPhysicalDeviceLimits& l = C.props.limits;
    if (!C.features.geometryShader) {
        printf("[vksuite] no geometry shaders\n");
        return;
    }
    check(l.maxGeometryShaderInvocations >= 32, "maxGeometryShaderInvocations >= 32");
    check(l.maxGeometryInputComponents >= 64 && l.maxGeometryOutputComponents >= 64, "geometry components >= 64");
    check(l.maxGeometryOutputVertices >= 256, "maxGeometryOutputVertices >= 256");
    check(l.maxGeometryTotalOutputComponents >= 1024, "maxGeometryTotalOutputComponents >= 1024");
}

// Draws n vertices of G.vb through a pipeline of three stages and reads the target back
struct GsDraw {
    Img rt;
    VkRenderPass rp;
    VkFramebuffer fb;
};

GsDraw make_gs_draw() {
    GsDraw g;
    g.rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    g.rp = make_pass(1, VK_FORMAT_UNDEFINED), g.fb = make_fb(g.rp, &g.rt.view, 1);
    return g;
}

void gs_begin(const GsDraw& g, VkPipeline p) {
    begin();
    const VkClearValue cc = clear_color(0, 0, 0, 1);
    begin_pass(g.rp, g.fb, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
}

void gs_end(const GsDraw& g, Rgba* px) {
    vkCmdEndRenderPass(C.cmd);
    submit();
    readback(g.rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px);
}

void free_gs_draw(GsDraw& g) {
    vkDestroyFramebuffer(C.dev, g.fb, nullptr);
    vkDestroyRenderPass(C.dev, g.rp, nullptr);
    free_image(g.rt);
}

// Points expanded to quads, with push constants and a uniform buffer of the geometry stage
void test_gs_quads() {
    g_test = "geometry-quads";
    GsDraw g = make_gs_draw();
    VkShaderModule vs = MODULE(kSpv_gs_adj_vert), gs = MODULE(kSpv_gs_quad_geom), fs = MODULE(kSpv_gs_color_frag);
    const VkDescriptorSetLayoutBinding lb{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_GEOMETRY_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 1, lci.pBindings = &lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl);
    const VkPushConstantRange pcr{VK_SHADER_STAGE_GEOMETRY_BIT, 32, 8};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl, plci.pushConstantRangeCount = 1, plci.pPushConstantRanges = &pcr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    Buf ub = make_buffer(16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const float tint[4] = {1, 0.5f, 1, 1};
    memcpy(ub.map, tint, sizeof(tint));
    const VkDescriptorBufferInfo bi{ub.buf, 0, 16};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w.pBufferInfo = &bi;
    vkUpdateDescriptorSets(C.dev, 1, &w, 0, nullptr);
    PipeDesc pd;
    pd.vs = vs, pd.gs = gs, pd.fs = fs, pd.layout = layout, pd.rp = g.rp, pd.topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    VkPipeline p = make_pipeline(pd);
    const Vtx v[3] = {{-1, -1, 1, 1, 0, 1}, {0, -1, 0, 0, 1, 1}, {-1, 0, 1, 1, 1, 1}};
    memcpy(G.vb.map, v, sizeof(v));
    gs_begin(g, p);
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    const float size[2] = {0.5f, 1.0f};
    vkCmdPushConstants(C.cmd, layout, VK_SHADER_STAGE_GEOMETRY_BIT, 32, 8, size);
    vkCmdDraw(C.cmd, 3, 1, 0, 0);
    Rgba px[W * H];
    gs_end(g, px);
    expect_px(px, W, 0, 0, {255, 128, 0, 255});
    expect_px(px, W, 7, 15, {255, 128, 0, 255});
    expect_px(px, W, 8, 8, {0, 0, 0, 255});
    expect_px(px, W, 16, 0, {0, 0, 255, 255});
    expect_px(px, W, 23, 15, {0, 0, 255, 255});
    expect_px(px, W, 24, 15, {0, 0, 0, 255});
    expect_px(px, W, 4, 20, {255, 128, 255, 255});
    expect_px(px, W, 20, 20, {0, 0, 0, 255});
    vkDestroyPipeline(C.dev, p, nullptr);
    free_buffer(ub);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    const VkShaderModule mods[3] = {vs, gs, fs};
    for (VkShaderModule m : mods) vkDestroyShaderModule(C.dev, m, nullptr);
    free_gs_draw(g);
}

// Adjacency, points of a size of their own, and clip distances with strips
void test_gs_prims() {
    g_test = "geometry-adjacency";
    GsDraw g = make_gs_draw();
    VkPipelineLayout layout = empty_layout();
    VkShaderModule m[5] = {MODULE(kSpv_gs_adj_vert), MODULE(kSpv_gs_adj_geom), MODULE(kSpv_gs_clip_vert), MODULE(kSpv_gs_clip_geom),
                           MODULE(kSpv_gs_color_frag)};
    Rgba px[W * H];
    PipeDesc pd;
    pd.fs = m[4], pd.layout = layout, pd.rp = g.rp;
    if (C.features.shaderTessellationAndGeometryPointSize) {
        pd.vs = m[0], pd.gs = m[1], pd.topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
        VkPipeline p = make_pipeline(pd);
        // pixel centres (4.5, 4.5), (12.5, 4.5), (20.5, 4.5), (28.5, 4.5) and a row below with the last vertex dropped
        Vtx v[8];
        for (uint32_t i = 0; i < 8; ++i) {
            const uint32_t k = i & 3;
            v[i] = {(4.5f + 8.0f * static_cast<float>(k)) / 16.0f - 1.0f, i < 4 ? 4.5f / 16.0f - 1.0f : 20.5f / 16.0f - 1.0f,
                    k == 0 ? 1.0f : 0.0f, k == 1 ? 1.0f : 0.0f, k == 2 ? 1.0f : 0.0f, i == 7 ? 0.0f : 1.0f};
        }
        memcpy(G.vb.map, v, sizeof(v));
        gs_begin(g, p);
        vkCmdDraw(C.cmd, 8, 1, 0, 0);
        gs_end(g, px);
        expect_px(px, W, 4, 4, {0, 0, 0, 255});
        expect_px(px, W, 12, 4, {0, 0, 255, 255});
        expect_px(px, W, 14, 6, {0, 0, 255, 255});
        expect_px(px, W, 16, 4, {0, 0, 0, 255});
        expect_px(px, W, 20, 4, {0, 255, 0, 255});
        expect_px(px, W, 28, 4, {255, 0, 0, 255});
        expect_px(px, W, 12, 20, {0, 0, 255, 255});
        expect_px(px, W, 28, 20, {0, 0, 0, 255});
        vkDestroyPipeline(C.dev, p, nullptr);
    }
    g_test = "geometry-clip-strips";
    if (C.features.shaderClipDistance) {
        pd.vs = m[2], pd.gs = m[3], pd.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, pd.color_input = false;
        VkPipeline p = make_pipeline(pd);
        // outline through pixel centres: bottom edge y = 4.5, right edge x = 28.5, left edge x = 4.5 is clipped by x >= 0
        const float lo = 4.5f / 16.0f - 1.0f, hi = 28.5f / 16.0f - 1.0f;
        const float pos[6] = {lo, lo, hi, lo, hi, hi};
        memcpy(G.vb.map, pos, sizeof(pos));
        gs_begin(g, p);
        vkCmdDraw(C.cmd, 3, 1, 0, 0);
        gs_end(g, px);
        expect_px(px, W, 8, 4, {0, 0, 0, 255});    // x < 0
        expect_px(px, W, 20, 4, {255, 0, 0, 255}); // first edge
        expect_px(px, W, 28, 8, {0, 255, 0, 255}); // second edge
        expect_px(px, W, 28, 24, {0, 0, 0, 255});  // y > 0
        expect_px(px, W, 20, 20, {0, 0, 0, 255});  // third edge
        vkDestroyPipeline(C.dev, p, nullptr);
    }
    for (VkShaderModule x : m) vkDestroyShaderModule(C.dev, x, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    free_gs_draw(g);
}

// 32 invocations with a strip of 32 vertices each, emitted in a loop
void test_gs_rows() {
    g_test = "geometry-rows";
    GsDraw g = make_gs_draw();
    VkPipelineLayout layout = empty_layout();
    VkShaderModule m[3] = {MODULE(kSpv_gs_adj_vert), MODULE(kSpv_gs_rows_geom), MODULE(kSpv_gs_color_frag)};
    PipeDesc pd;
    pd.vs = m[0], pd.gs = m[1], pd.fs = m[2], pd.layout = layout, pd.rp = g.rp, pd.topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    VkPipeline p = make_pipeline(pd);
    const Vtx v{0, 0, 1, 1, 1, 1};
    memcpy(G.vb.map, &v, sizeof(v));
    gs_begin(g, p);
    vkCmdDraw(C.cmd, 1, 1, 0, 0);
    Rgba px[W * H];
    gs_end(g, px);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const Rgba& c = px[y * W + x];
            const int green = static_cast<int>((2 * x + 1) * 255 / 64), off = c.g - green;
            bad += x < 30 ? c.r != y * 8 || c.b != 255 || off < -1 || off > 1 : c.r || c.g || c.b;
        }
    char msg[48];
    snprintf(msg, sizeof(msg), "%u pixels wrong", bad);
    check(!bad, msg);
    vkDestroyPipeline(C.dev, p, nullptr);
    for (VkShaderModule x : m) vkDestroyShaderModule(C.dev, x, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    free_gs_draw(g);
}

// Four invocations draw to layers 1 to 4 of an image, then a second subpass reads them as a layered input attachment
void test_gs_layers() {
    g_test = "geometry-layers";
    const VkImageUsageFlags u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Img rt[2] = {make_image(kColorFmt, W, H, u | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT, VK_IMAGE_TILING_OPTIMAL, 0, 1, 6),
                 make_image(kColorFmt, W, H, u, VK_IMAGE_TILING_OPTIMAL, 0, 1, 6)};
    VkImageView views[2]{};
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, vi.format = kColorFmt, vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 4};
    for (uint32_t i = 0; i < 2; ++i) vi.image = rt[i].img, check_vk(vkCreateImageView(C.dev, &vi, nullptr, &views[i]), "layer view");
    VkAttachmentDescription att[2]{};
    for (VkAttachmentDescription& a : att) {
        a.format = kColorFmt, a.samples = VK_SAMPLE_COUNT_1_BIT, a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE, a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    const VkAttachmentReference c0{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, c1{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference in{0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkSubpassDescription sp[2]{};
    sp[0].colorAttachmentCount = sp[1].colorAttachmentCount = 1, sp[0].pColorAttachments = &c0, sp[1].pColorAttachments = &c1;
    sp[1].inputAttachmentCount = 1, sp[1].pInputAttachments = &in;
    const VkSubpassDependency dep{0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT};
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 2, ci.pAttachments = att, ci.subpassCount = 2, ci.pSubpasses = sp, ci.dependencyCount = 1, ci.pDependencies = &dep;
    VkRenderPass rp = VK_NULL_HANDLE;
    check_vk(vkCreateRenderPass(C.dev, &ci, nullptr, &rp), "vkCreateRenderPass layered");
    VkFramebuffer fb = make_fb(rp, views, 2, 4);
    VkShaderModule m[3] = {MODULE(kSpv_gs_layer_vert), MODULE(kSpv_gs_layer_geom), MODULE(kSpv_gs_layer_frag)};
    VkPipelineLayout layout = empty_layout();
    PipeDesc pd;
    pd.vs = m[0], pd.gs = m[1], pd.fs = m[2], pd.layout = layout, pd.rp = rp, pd.color_input = false;
    VkPipeline p = make_pipeline(pd);
    PipeDesc id;
    id.rp = rp, id.subpass = 1, id.gs = m[1];
    ImagePass ip = make_image_pass(kSpv_gs_input_frag, sizeof(kSpv_gs_input_frag), VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, id, m[0]);
    image_pass_view(ip, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, views[0]);
    const float pos[12] = {-1, -1, 0, -1, -1, 1, 1, 1, 0, 1, 1, -1}; // two triangles with a gap in between
    memcpy(G.vb.map, pos, sizeof(pos));
    begin();
    for (const Img& i : rt) {
        barrier(i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6};
        const VkClearColorValue white = clear_color(1, 1, 1, 1).color;
        vkCmdClearColorImage(C.cmd, i.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &all);
        barrier(i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
    const VkClearValue cc[2] = {clear_color(0, 0, 0.2f, 0), clear_color(0, 0, 0, 0)};
    begin_pass(rp, fb, cc, 2);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    vkCmdDraw(C.cmd, 6, 1, 0, 0);
    vkCmdNextSubpass(C.cmd, VK_SUBPASS_CONTENTS_INLINE);
    draw_image_pass(ip);
    vkCmdEndRenderPass(C.cmd);
    submit();
    for (uint32_t l = 0; l < 6; ++l) {
        Rgba px[2][W * H];
        for (uint32_t i = 0; i < 2; ++i) readback(rt[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px[i], l);
        if (l == 0 || l == 5) {
            for (const Rgba* q : px) expect_px(q, W, 2, 2, {255, 255, 255, 255});
            continue;
        }
        const uint8_t inv = static_cast<uint8_t>(l - 1), r = inv & 1 ? 0 : 255, gr = inv & 1 ? 255 : 0;
        expect_px(px[0], W, 2, 2, {r, gr, inv, static_cast<uint8_t>(inv * 10)}, 0);
        expect_px(px[0], W, 29, 29, {r, gr, static_cast<uint8_t>(4 + inv), static_cast<uint8_t>(inv * 10)}, 0);
        expect_px(px[0], W, 16, 16, {0, 0, 51, 0});
        expect_px(px[1], W, 2, 2, {gr, r, inv, static_cast<uint8_t>(inv * 10)}, 0);
        expect_px(px[1], W, 29, 29, {gr, r, static_cast<uint8_t>(4 + inv), static_cast<uint8_t>(inv * 10)}, 0);
        expect_px(px[1], W, 16, 16, {0, 0, 51, 0});
    }
    free_image_pass(ip);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    for (VkShaderModule x : m) vkDestroyShaderModule(C.dev, x, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    for (VkImageView x : views) vkDestroyImageView(C.dev, x, nullptr);
    for (Img& i : rt) free_image(i);
}

// Sixteen viewports of 8 x 8 pixels; the odd ones have a scissor of half the width
struct Views {
    VkViewport vp[16];
    VkRect2D sc[16];
};

void make_views(Views& v, bool mirrored) {
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t at = mirrored ? 15 - i : i, x = at % 4 * 8, y = at / 4 * 8;
        v.vp[i] = {static_cast<float>(x), static_cast<float>(y), 8, 8, static_cast<float>(i) / 16.0f, static_cast<float>(i + 1) / 16.0f};
        v.sc[i] = {{0, 0}, {W, H}};
        if (i & 1) v.sc[i] = {{static_cast<int32_t>(x), static_cast<int32_t>(y)}, {4, 8}};
    }
}

void check_views(const Rgba* px, bool mirrored, uint32_t layer) {
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t at = mirrored ? 15 - i : i, x = at % 4 * 8, y = at / 4 * 8;
        const uint8_t l = static_cast<uint8_t>(layer * 50), id = static_cast<uint8_t>(i * 10);
        const uint8_t z = static_cast<uint8_t>((static_cast<float>(i) + 0.5f) / 16.0f * 255.0f + 0.5f);
        const uint32_t col[4] = {0, 3, 4, 7};
        for (uint32_t c : col) {
            const uint8_t a = static_cast<uint8_t>((static_cast<float>(c) + 0.5f) / 8.0f * 255.0f + 0.5f);
            const bool cut = (i & 1) && c >= 4;
            expect_px(px, W, x + c, y + (c & 1 ? 7 : 0), cut ? Rgba{0, 0, 0, 255} : Rgba{id, z, l, a});
        }
    }
}

// A triangle larger than all viewports, which clip it, in the viewport of each geometry shader invocation
void test_viewports() {
    g_test = "multi-viewport";
    check(C.props.limits.maxViewports >= 16, "maxViewports >= 16");
    GsDraw g = make_gs_draw();
    VkShaderModule m[3] = {MODULE(kSpv_viewport_vert), MODULE(kSpv_viewport_geom), MODULE(kSpv_viewport_frag)};
    VkPipelineLayout layout = empty_layout();
    const float pos[6] = {-3, -3, 5, -3, -3, 5};
    memcpy(G.vb.map, pos, sizeof(pos));
    for (uint32_t dynamic = 0; dynamic < 2; ++dynamic) {
        Views v;
        make_views(v, dynamic);
        PipeDesc pd;
        pd.vs = m[0], pd.gs = m[1], pd.fs = m[2], pd.layout = layout, pd.rp = g.rp, pd.color_input = false;
        pd.viewports = v.vp, pd.scissors = v.sc, pd.nviewports = 16, pd.dynamic_viewports = dynamic;
        VkPipeline p = make_pipeline(pd);
        gs_begin(g, p);
        if (dynamic) { // in pieces, out of order
            vkCmdSetViewport(C.cmd, 7, 9, v.vp + 7), vkCmdSetViewport(C.cmd, 0, 7, v.vp);
            vkCmdSetScissor(C.cmd, 3, 13, v.sc + 3), vkCmdSetScissor(C.cmd, 0, 3, v.sc);
        }
        vkCmdDraw(C.cmd, 3, 1, 0, 0);
        Rgba px[W * H];
        gs_end(g, px);
        check_views(px, dynamic, 0);
        vkDestroyPipeline(C.dev, p, nullptr);
    }
    for (VkShaderModule x : m) vkDestroyShaderModule(C.dev, x, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    free_gs_draw(g);
}

// VK_EXT_shader_viewport_index_layer: the vertex shader selects the viewport and the layer
void test_viewport_layer() {
    g_test = "viewport-index-layer";
    constexpr uint32_t kLayers = 3;
    Img rt = make_image(kColorFmt, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_TILING_OPTIMAL,
                        0, 1, kLayers);
    VkRenderPass rp = make_pass(1, VK_FORMAT_UNDEFINED);
    VkFramebuffer fb = make_fb(rp, &rt.view, 1, kLayers);
    VkShaderModule m[2] = {MODULE(kSpv_viewport_layer_vert), MODULE(kSpv_viewport_frag)};
    VkPipelineLayout layout = empty_layout();
    Views v;
    make_views(v, true);
    PipeDesc pd;
    pd.vs = m[0], pd.fs = m[1], pd.layout = layout, pd.rp = rp, pd.color_input = false;
    pd.viewports = v.vp, pd.scissors = v.sc, pd.nviewports = 16;
    VkPipeline p = make_pipeline(pd);
    const float pos[6] = {-3, -3, 5, -3, -3, 5};
    memcpy(G.vb.map, pos, sizeof(pos));
    begin();
    const VkClearValue cc = clear_color(0, 0, 0, 1);
    begin_pass(rp, fb, &cc, 1);
    vkCmdBindPipeline(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    bind_vb();
    vkCmdDraw(C.cmd, 3, 16 * kLayers, 0, 0);
    vkCmdEndRenderPass(C.cmd);
    submit();
    for (uint32_t l = 0; l < kLayers; ++l) {
        Rgba px[W * H];
        readback(rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, px, l);
        check_views(px, true, l);
    }
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    for (VkShaderModule x : m) vkDestroyShaderModule(C.dev, x, nullptr);
    vkDestroyFramebuffer(C.dev, fb, nullptr);
    vkDestroyRenderPass(C.dev, rp, nullptr);
    free_image(rt);
}

void test_geometry() {
    RUN(test_gs_limits());
    if (!C.features.multiViewport) printf("[vksuite] no multiple viewports\n");
    else if (C.viewport_layer) RUN(test_viewport_layer());
    if (!C.features.geometryShader) return;
    if (C.features.multiViewport) RUN(test_viewports());
    RUN(test_gs_quads());
    RUN(test_gs_prims());
    RUN(test_gs_rows());
    RUN(test_gs_layers());
}

// --- Tessellation ---

void test_tess_limits() {
    g_test = "tessellation-limits";
    const VkPhysicalDeviceLimits& l = C.props.limits;
    check(l.maxTessellationGenerationLevel >= 64 && l.maxTessellationPatchSize >= 32, "levels >= 64, patches of 32 vertices");
    check(l.maxTessellationControlPerVertexInputComponents >= 64 && l.maxTessellationControlPerVertexOutputComponents >= 64,
          "control components >= 64");
    check(l.maxTessellationControlPerPatchOutputComponents >= 120, "patch components >= 120");
    check(l.maxTessellationControlTotalOutputComponents >= 2048, "total control components >= 2048");
    check(l.maxTessellationEvaluationInputComponents >= 64 && l.maxTessellationEvaluationOutputComponents >= 64,
          "evaluation components >= 64");
}

struct TessRun {
    GsDraw g;
    VkPipelineLayout layout;
    VkShaderModule vs, tcs, fs;
};

// One draw of nv vertices in patches of four with the levels outer[4], inner[2]
void tess_draw(const TessRun& t, VkPipeline p, const float* levels, uint32_t nv, Rgba* px) {
    gs_begin(t.g, p);
    vkCmdPushConstants(C.cmd, t.layout, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, 24, levels);
    vkCmdDraw(C.cmd, nv, 1, 0, 0);
    gs_end(t.g, px);
}

void fill_quad(float lo, float hi, const float* rgb, Vtx* v) {
    const float at[4][2] = {{lo, lo}, {hi, lo}, {hi, hi}, {lo, hi}};
    for (uint32_t i = 0; i < 4; ++i) v[i] = {at[i][0] / 16 - 1, at[i][1] / 16 - 1, rgb[0], rgb[1], rgb[2], 1};
}

// Every domain point of quads and triangles as a pixel, where integral levels put it on one
void test_tess_points(const TessRun& t) {
    struct Case {
        const uint32_t* code;
        size_t size;
        const char* name;
        float level[6];
        uint32_t points; // distinct domain points
    };
    static constexpr Case kCases[] = {
        {kSpv_tess_pt_quad_tese, sizeof(kSpv_tess_pt_quad_tese), "tessellation-quads-equal", {6, 3, 2, 4, 4, 3}, 6 + 3 + 2 + 4 + 6},
        {kSpv_tess_pt_quad_tese, sizeof(kSpv_tess_pt_quad_tese), "tessellation-quads-rounded", {5.2f, 2.5f, 1.1f, 3.9f, 3.1f, 2.01f}, 21},
        {kSpv_tess_pt_odd_tese, sizeof(kSpv_tess_pt_odd_tese), "tessellation-quads-odd", {3, 1, 3, 3, 3, 3}, 3 + 1 + 3 + 3 + 4},
        {kSpv_tess_pt_even_tese, sizeof(kSpv_tess_pt_even_tese), "tessellation-quads-even", {6, 4, 2, 2, 4, 6}, 6 + 4 + 2 + 2 + 15},
        {kSpv_tess_pt_tri_tese, sizeof(kSpv_tess_pt_tri_tese), "tessellation-triangles", {4, 4, 4, 4, 4, 4}, 12 + 6 + 1},
        {kSpv_tess_pt_tri_tese, sizeof(kSpv_tess_pt_tri_tese), "tessellation-triangles-outer", {2, 6, 3, 0, 1, 0}, 2 + 6 + 3 + 1},
        {kSpv_tess_pt_tri_tese, sizeof(kSpv_tess_pt_tri_tese), "tessellation-dropped", {4, 0, 4, 4, 4, 4}, 0},
    };
    for (const Case& k : kCases) {
        g_test = k.name;
        VkShaderModule te = module(k.code, k.size);
        PipeDesc pd;
        pd.vs = t.vs, pd.tcs = t.tcs, pd.tes = te, pd.fs = t.fs, pd.layout = t.layout, pd.rp = t.g.rp;
        pd.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, pd.patch = 4;
        VkPipeline p = make_pipeline(pd);
        Rgba px[W * H];
        tess_draw(t, p, k.level, 4, px);
        const bool tri = k.code == kSpv_tess_pt_tri_tese;
        uint32_t lit = 0, off = 0, edge[3] = {}; // pixels on u = 0, v = 0 and w = 0 or u = 1
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const Rgba& c = px[y * W + x];
                if (!c.r && !c.g && !c.b) continue;
                const int i = static_cast<int>(x) - 4, j = static_cast<int>(y) - 4;
                ++lit, edge[0] += !i, edge[1] += !j, edge[2] += tri ? i + j == 24 : i == 24;
                const int w = tri ? 24 - i - j : 0;
                const bool in = i >= 0 && j >= 0 && i <= 24 && j <= 24 && w >= 0;
                // the pixel nearest to the point, half a pixel away from it at most
                off += !in || !near(c.r, static_cast<uint8_t>(i * 255 / 24), 6) || !near(c.g, static_cast<uint8_t>(j * 255 / 24), 6) ||
                       !near(c.b, static_cast<uint8_t>(w * 255 / 24), 11);
            }
        // (0, 0) itself is black for quads
        const uint32_t want = k.points && !tri ? k.points - 1 : k.points;
        char msg[96];
        snprintf(msg, sizeof(msg), "%u points, not %u; %u with a wrong coordinate", lit, want, off);
        check(lit == want && !off, msg);
        if (k.points) {
            auto up = [](float f) { return static_cast<uint32_t>(f) + (f > static_cast<float>(static_cast<uint32_t>(f))); };
            const uint32_t o = !tri;
            snprintf(msg, sizeof(msg), "%u, %u and %u points on the outer edges", edge[0] + o, edge[1] + o, edge[2]);
            check(edge[0] + o == up(k.level[0]) + 1 && edge[1] + o == up(k.level[1]) + 1 && edge[2] == up(k.level[2]) + 1, msg);
        }
        if (k.code == kSpv_tess_pt_quad_tese) {
            expect_px(px, W, 8, 28, {0, 0, 0, 255}); // the edge v = 1 has 4 segments, not 6
            expect_px(px, W, 10, 28, {64, 255, 0, 255}, 1);
            expect_px(px, W, 10, 12, {64, 85, 0, 255}, 1); // inner points (1, 1) and (3, 2)
            expect_px(px, W, 22, 20, {191, 170, 0, 255}, 1);
            expect_px(px, W, 28, 16, {255, 128, 0, 255}, 1);
        }
        vkDestroyPipeline(C.dev, p, nullptr);
        vkDestroyShaderModule(C.dev, te, nullptr);
    }
}

// Triangles with fractional levels cover each pixel of the patch once, and face as the vertex order says
void test_tess_fill(const TessRun& t) {
    struct Case {
        const uint32_t* code;
        size_t size;
        const char* name;
        bool cw; // a patch with corners in clockwise order on the screen
    };
    static constexpr Case kCases[] = {
        {kSpv_tess_fill_tri_tese, sizeof(kSpv_tess_fill_tri_tese), "tessellation-fill-triangles", false},
        {kSpv_tess_fill_quad_tese, sizeof(kSpv_tess_fill_quad_tese), "tessellation-fill-quads", true},
    };
    static constexpr float kLevels[][6] = {{1, 1, 1, 1, 1, 1}, {3.3f, 7.9f, 2.2f, 5, 4.4f, 9.1f}, {64, 17.5f, 33, 2, 21, 64}, {1, 12, 5, 1, 1, 1.5f}};
    for (const Case& k : kCases) {
        g_test = k.name;
        VkShaderModule te = module(k.code, k.size);
        const bool tri = k.code == kSpv_tess_fill_tri_tese;
        PipeDesc pd;
        pd.vs = t.vs, pd.tcs = t.tcs, pd.tes = te, pd.fs = t.fs, pd.layout = t.layout, pd.rp = t.g.rp;
        pd.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, pd.patch = 4;
        pd.blend = true, pd.dst = VK_BLEND_FACTOR_ONE;
        pd.cull = VK_CULL_MODE_BACK_BIT, pd.front = k.cw ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
        VkPipeline front = make_pipeline(pd);
        pd.cull = VK_CULL_MODE_FRONT_BIT;
        VkPipeline back = make_pipeline(pd);
        const float rgb[3] = {80 / 255.0f, 40 / 255.0f, 20 / 255.0f};
        Vtx v[4];
        fill_quad(4, 28, rgb, v);
        if (tri) { // (u, v) = (1, 0), (0, 1), (0, 0): the x axis is u and y is v
            const Vtx o = v[0], x = v[1], y = v[3];
            v[0] = x, v[1] = y, v[2] = o;
        }
        memcpy(G.vb.map, v, sizeof(v));
        for (const auto& lv : kLevels) {
            Rgba px[W * H];
            tess_draw(t, front, lv, 4, px);
            uint32_t bad = 0;
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x) {
                    if (tri && x + y == 31) continue; // centres on the long edge
                    const bool in = x >= 4 && y >= 4 && x < 28 && y < 28 && (!tri || x + y < 31);
                    const Rgba& c = px[y * W + x];
                    bad += in ? !near(c.r, 80, 1) || !near(c.g, 40, 1) || !near(c.b, 20, 1) : c.r || c.g || c.b;
                }
            char msg[64];
            snprintf(msg, sizeof(msg), "%u pixels wrong with levels %.1f, %.1f, ...", bad, static_cast<double>(lv[0]), static_cast<double>(lv[1]));
            check(!bad, msg);
            tess_draw(t, back, lv, 4, px);
            bad = 0;
            for (const Rgba& c : px) bad += c.r != 0;
            check(!bad, "triangles with the wrong vertex order");
        }
        vkDestroyPipeline(C.dev, front, nullptr);
        vkDestroyPipeline(C.dev, back, nullptr);
        vkDestroyShaderModule(C.dev, te, nullptr);
    }
}

void test_tess_lines(const TessRun& t) {
    g_test = "tessellation-isolines";
    VkShaderModule te = MODULE(kSpv_tess_lines_tese);
    PipeDesc pd;
    pd.vs = t.vs, pd.tcs = t.tcs, pd.tes = te, pd.fs = t.fs, pd.layout = t.layout, pd.rp = t.g.rp;
    pd.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, pd.patch = 4;
    VkPipeline p = make_pipeline(pd);
    const float level[6] = {4, 3, 0, 0, 0, 0};
    Rgba px[W * H];
    tess_draw(t, p, level, 4, px);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint8_t g = static_cast<uint8_t>(i * 64);
        expect_px(px, W, 5, 4 + 6 * i, {255, g, 255, 255}, 1);
        expect_px(px, W, 16, 4 + 6 * i, {255, g, 255, 255}, 1);
        expect_px(px, W, 26, 4 + 6 * i, {255, g, 255, 255}, 1);
        expect_px(px, W, 16, 7 + 6 * i, {0, 0, 0, 255});
    }
    expect_px(px, W, 16, 28, {0, 0, 0, 255}); // no line at v = 1
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyShaderModule(C.dev, te, nullptr);
}

// Outputs read after barriers, patch outputs, uniform buffers of both stages, an indexed draw of several patches
void test_tess_patch(const TessRun& t) {
    g_test = "tessellation-patch-data";
    VkShaderModule tc = MODULE(kSpv_tess_patch_tesc), te = MODULE(kSpv_tess_patch_tese);
    const VkDescriptorSetLayoutBinding lb[2] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 2, lci.pBindings = lb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(C.dev, &lci, nullptr, &dsl);
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1, plci.pSetLayouts = &dsl;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &layout);
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1, pci.poolSizeCount = 1, pci.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(C.dev, &pci, nullptr, &pool);
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool, sai.descriptorSetCount = 1, sai.pSetLayouts = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    check_vk(vkAllocateDescriptorSets(C.dev, &sai, &set), "vkAllocateDescriptorSets");
    Buf ub = make_buffer(512, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT), ib = make_buffer(64, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    const float level[4] = {5, 5, 5, 5}, scale[4] = {0.5f, 1, 1, 1};
    memcpy(ub.map, level, 16), memcpy(static_cast<uint8_t*>(ub.map) + 256, scale, 16);
    const VkDescriptorBufferInfo bi[2] = {{ub.buf, 0, 16}, {ub.buf, 256, 16}};
    VkWriteDescriptorSet w[2];
    for (uint32_t i = 0; i < 2; ++i) {
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[i].dstSet = set, w[i].dstBinding = i, w[i].descriptorCount = 1, w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w[i].pBufferInfo = &bi[i];
    }
    vkUpdateDescriptorSets(C.dev, 2, w, 0, nullptr);
    PipeDesc pd;
    pd.vs = t.vs, pd.tcs = tc, pd.tes = te, pd.fs = t.fs, pd.layout = layout, pd.rp = t.g.rp;
    pd.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, pd.patch = 3;
    VkPipeline p = make_pipeline(pd);
    Vtx v[9] = {{-1, -1, 1, 0, 0, 1}, {0, -1, 0, 1, 0, 1}, {1, -1, 1, 1, 0, 1}, {-1, 0, 1, 0, 0, 1}, {0, 0, 0, 1, 0, 1}, {1, 0, 1, 1, 0, 1}};
    memcpy(G.vb.map, v, sizeof(v));
    // three triangles and an incomplete patch
    const uint16_t idx[11] = {0, 1, 3, 4, 3, 1, 5, 4, 2, 0, 1};
    memcpy(ib.map, idx, sizeof(idx));
    gs_begin(t.g, p);
    vkCmdBindDescriptorSets(C.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    vkCmdBindIndexBuffer(C.cmd, ib.buf, 0, VK_INDEX_TYPE_UINT16);
    vkCmdDrawIndexed(C.cmd, 11, 1, 0, 0, 0);
    Rgba px[W * H];
    gs_end(t.g, px);
    expect_px(px, W, 4, 4, {128, 0, 0, 255}, 1);   // colour of vertex 0
    expect_px(px, W, 12, 12, {128, 0, 1, 255}, 1); // patch 1, its second index is vertex 3
    expect_px(px, W, 26, 11, {128, 255, 2, 255}, 1); // patch 2, its third index is vertex 2
    expect_px(px, W, 17, 1, {0, 0, 0, 255});
    expect_px(px, W, 8, 24, {0, 0, 0, 255});
    vkDestroyPipeline(C.dev, p, nullptr);
    free_buffer(ub), free_buffer(ib);
    vkDestroyDescriptorPool(C.dev, pool, nullptr);
    vkDestroyPipelineLayout(C.dev, layout, nullptr);
    vkDestroyDescriptorSetLayout(C.dev, dsl, nullptr);
    vkDestroyShaderModule(C.dev, tc, nullptr);
    vkDestroyShaderModule(C.dev, te, nullptr);
}

// Patches of 32 vertices, 64 components of every kind, level 64
void test_tess_big(const TessRun& t) {
    g_test = "tessellation-limits-used";
    VkShaderModule m[3] = {MODULE(kSpv_tess_big_vert), MODULE(kSpv_tess_big_tesc), MODULE(kSpv_tess_big_tese)};
    PipeDesc pd;
    pd.vs = m[0], pd.tcs = m[1], pd.tes = m[2], pd.fs = t.fs, pd.layout = t.layout, pd.rp = t.g.rp;
    pd.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, pd.patch = 32;
    VkPipeline p = make_pipeline(pd);
    gs_begin(t.g, p);
    vkCmdDraw(C.cmd, 128, 1, 0, 0);
    Rgba px[W * H];
    gs_end(t.g, px);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) bad += px[y * W + x].r || px[y * W + x].g != 64 + y / 8 * 16;
    char msg[48];
    snprintf(msg, sizeof(msg), "%u pixels wrong", bad);
    check(!bad, msg);
    vkDestroyPipeline(C.dev, p, nullptr);
    for (VkShaderModule x : m) vkDestroyShaderModule(C.dev, x, nullptr);
}

void test_tess_geometry(const TessRun& t) {
    g_test = "tessellation-geometry";
    VkShaderModule te = MODULE(kSpv_tess_fill_quad_tese), gs = MODULE(kSpv_tess_quad_geom);
    PipeDesc pd;
    pd.vs = t.vs, pd.tcs = t.tcs, pd.tes = te, pd.gs = gs, pd.fs = t.fs, pd.layout = t.layout, pd.rp = t.g.rp;
    pd.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, pd.patch = 4;
    VkPipeline p = make_pipeline(pd);
    Vtx v[12];
    const float rgb[3][3] = {{1, 0, 0}, {0, 1, 0}, {1, 1, 0}}, at[4] = {2, 10, 18, 26};
    for (uint32_t i = 0; i < 3; ++i) fill_quad(at[i], at[i + 1], rgb[i], v + 4 * i);
    memcpy(G.vb.map, v, sizeof(v));
    const float level[6] = {2, 2, 2, 2, 2, 2};
    Rgba px[W * H];
    tess_draw(t, p, level, 12, px);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const Rgba& c = px[y * W + x];
            const uint32_t i = x >= 2 && x < 26 && y >= 2 && y < 26 && (x - 2) / 8 == (y - 2) / 8 ? (x - 2) / 8 : 3;
            bad += i < 3 ? c.r != rgb[i][0] * 255 || c.g != rgb[i][1] * 255 || c.b != i : c.r || c.g || c.b;
        }
    char msg[48];
    snprintf(msg, sizeof(msg), "%u pixels wrong", bad);
    check(!bad, msg);
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyShaderModule(C.dev, te, nullptr);
    vkDestroyShaderModule(C.dev, gs, nullptr);
}

// The size and the clip distance an evaluation shader writes, for points
void test_tess_point_size(const TessRun& t) {
    g_test = "tessellation-point-size";
    if (!C.features.shaderTessellationAndGeometryPointSize || !C.features.shaderClipDistance || C.props.limits.pointSizeRange[1] < 4) return;
    VkShaderModule te = MODULE(kSpv_tess_size_tese);
    PipeDesc pd;
    pd.vs = t.vs, pd.tcs = t.tcs, pd.tes = te, pd.fs = t.fs, pd.layout = t.layout, pd.rp = t.g.rp;
    pd.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, pd.patch = 4;
    VkPipeline p = make_pipeline(pd);
    const float level[6] = {1, 1, 1, 1, 1, 1};
    Rgba px[W * H];
    tess_draw(t, p, level, 4, px);
    uint32_t lit = 0;
    for (const Rgba& c : px) lit += c.b == 255;
    char msg[48];
    snprintf(msg, sizeof(msg), "%u pixels of 3 points", lit);
    check(lit == 48, msg);
    expect_px(px, W, 6, 6, {0, 0, 255, 255});
    expect_px(px, W, 9, 9, {0, 0, 255, 255});
    expect_px(px, W, 25, 6, {255, 0, 255, 255});
    expect_px(px, W, 6, 25, {0, 255, 255, 255});
    expect_px(px, W, 24, 24, {0, 0, 0, 255});
    vkDestroyPipeline(C.dev, p, nullptr);
    vkDestroyShaderModule(C.dev, te, nullptr);
}

void test_tessellation() {
    if (!C.features.tessellationShader) {
        printf("[vksuite] no tessellation shaders\n");
        return;
    }
    test_tess_limits();
    TessRun t;
    t.g = make_gs_draw();
    const VkPushConstantRange pcr{VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, 24};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.pushConstantRangeCount = 1, plci.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &t.layout);
    t.vs = MODULE(kSpv_gs_adj_vert), t.tcs = MODULE(kSpv_tess_levels_tesc), t.fs = MODULE(kSpv_gs_color_frag);
    test_tess_points(t);
    test_tess_fill(t);
    test_tess_lines(t);
    test_tess_patch(t);
    test_tess_big(t);
    if (C.features.geometryShader) test_tess_geometry(t);
    test_tess_point_size(t);
    const VkShaderModule mods[3] = {t.vs, t.tcs, t.fs};
    for (VkShaderModule m : mods) vkDestroyShaderModule(C.dev, m, nullptr);
    vkDestroyPipelineLayout(C.dev, t.layout, nullptr);
    free_gs_draw(t.g);
}
