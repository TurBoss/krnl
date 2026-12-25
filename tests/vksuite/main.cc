// Vulkan 1.0 conformance suite: entry points, state and pixel results of offscreen rendering
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Portable standard Vulkan: runs on krnl (libvk) and on a host Vulkan implementation for cross-checking.
// Each test prints "[vksuite] start <call>" before it runs, so a hang names its test. VKSUITE_ONLY=<a,b,...>
// runs only the tests whose call text contains one of the comma separated parts (e.g. VKSUITE_ONLY=geometry,gs_quads).

#include "vksuite_priv.h"
#include "shaders.h"

int g_checks = 0, g_failures = 0;
const char* g_test = "";
Ctx C;
Common G;
const float kWhite[4] = {1, 1, 1, 1};

// The test call text contains a part of VKSUITE_ONLY, or the variable is not set
bool test_wanted(const char* call) {
    const char* only = getenv("VKSUITE_ONLY");
    if (!only || !*only) return true;
    for (const char* p = only; *p;) {
        const char* e = strchr(p, ',');
        const size_t n = e ? static_cast<size_t>(e - p) : strlen(p);
        for (const char* c = call; n && *c; ++c)
            if (strncmp(c, p, n) == 0) return true;
        p += n + (e ? 1 : 0);
    }
    return false;
}

bool check(bool ok, const char* what) { // also from the threads of test_threads
    __atomic_fetch_add(&g_checks, 1, __ATOMIC_RELAXED);
    if (!ok) {
        __atomic_fetch_add(&g_failures, 1, __ATOMIC_RELAXED);
        printf("[vksuite] FAIL %s: %s\n", g_test, what);
    }
    return ok;
}

bool check_vk(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return check(true, what);
    char msg[160];
    snprintf(msg, sizeof(msg), "%s returned %d", what, static_cast<int>(r));
    return check(false, msg);
}

uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < C.mem.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (C.mem.memoryTypes[i].propertyFlags & want) == want) return i;
    return ~0u;
}

Buf make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host) {
    Buf b;
    b.size = size;
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size, ci.usage = usage, ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    vkCreateBuffer(C.dev, &ci, nullptr, &b.buf);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(C.dev, b.buf, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = mem_type(req.memoryTypeBits, host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                            : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(C.dev, &ai, nullptr, &b.mem);
    vkBindBufferMemory(C.dev, b.buf, b.mem, 0);
    if (host) vkMapMemory(C.dev, b.mem, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&b.map));
    return b;
}

void free_buffer(Buf& b) {
    vkDestroyBuffer(C.dev, b.buf, nullptr);
    vkFreeMemory(C.dev, b.mem, nullptr);
    b = Buf{};
}

VkImageAspectFlags aspects_of(VkFormat f) {
    switch (f) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_X8_D24_UNORM_PACK32: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
    case VK_FORMAT_D16_UNORM_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

Img make_image(VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImageTiling tiling,
               VkImageCreateFlags flags, uint32_t samples, uint32_t layers, uint32_t levels) {
    Img r; // the view is of the last level
    r.fmt = fmt, r.w = w, r.h = h;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D, ci.format = fmt, ci.extent = {w, h, 1}, ci.mipLevels = levels, ci.arrayLayers = layers;
    ci.samples = static_cast<VkSampleCountFlagBits>(samples), ci.tiling = tiling, ci.usage = usage, ci.flags = flags;
    ci.initialLayout = tiling == VK_IMAGE_TILING_LINEAR ? VK_IMAGE_LAYOUT_PREINITIALIZED : VK_IMAGE_LAYOUT_UNDEFINED;
    if (!check_vk(vkCreateImage(C.dev, &ci, nullptr, &r.img), "vkCreateImage")) return r;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(C.dev, r.img, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = mem_type(req.memoryTypeBits, tiling == VK_IMAGE_TILING_LINEAR ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                                                     : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(C.dev, &ai, nullptr, &r.mem);
    vkBindImageMemory(C.dev, r.img, r.mem, 0);
    if (usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                 VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT)) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = r.img, vi.viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, vi.format = fmt;
        vi.subresourceRange = {aspects_of(fmt), levels - 1, 1, 0, layers};
        vkCreateImageView(C.dev, &vi, nullptr, &r.view);
    }
    return r;
}

void free_image(Img& i) {
    vkDestroyImageView(C.dev, i.view, nullptr);
    vkDestroyImage(C.dev, i.img, nullptr);
    vkFreeMemory(C.dev, i.mem, nullptr);
    i = Img{};
}

void begin() {
    vkResetCommandBuffer(C.cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(C.cmd, &bi);
}

bool submit() {
    vkEndCommandBuffer(C.cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &C.cmd;
    vkResetFences(C.dev, 1, &C.fence);
    if (!check_vk(vkQueueSubmit(C.queue, 1, &si, C.fence), "vkQueueSubmit")) return false;
    return check_vk(vkWaitForFences(C.dev, 1, &C.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
}

void barrier(const Img& img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from, b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.img, b.subresourceRange = {aspects_of(img.fmt), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    vkCmdPipelineBarrier(C.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// Reads back a color image in `layout` (left in TRANSFER_SRC_OPTIMAL).
void readback(const Img& img, VkImageLayout layout, Rgba* out, uint32_t layer) {
    Buf rb = make_buffer(VkDeviceSize{img.w} * img.h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    begin();
    if (layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) barrier(img, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1}, r.imageExtent = {img.w, img.h, 1};
    vkCmdCopyImageToBuffer(C.cmd, img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, &r);
    submit();
    memcpy(out, rb.map, size_t{img.w} * img.h * 4);
    free_buffer(rb);
}

bool expect_px(const Rgba* px, uint32_t w, uint32_t x, uint32_t y, Rgba want, int tol) {
    const Rgba p = px[y * w + x];
    const bool ok = near(p.r, want.r, tol) && near(p.g, want.g, tol) && near(p.b, want.b, tol) && near(p.a, want.a, tol);
    char msg[128];
    snprintf(msg, sizeof(msg), "pixel (%u,%u) = %u,%u,%u,%u, expected %u,%u,%u,%u", x, y, p.r, p.g, p.b, p.a, want.r, want.g, want.b,
             want.a);
    return check(ok, msg);
}

VkShaderModule module(const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes, ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    check_vk(vkCreateShaderModule(C.dev, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

VkPipeline make_pipeline(const PipeDesc& d) {
    VkPipelineShaderStageCreateInfo st[5]{};
    uint32_t nst = 2;
    for (int i = 0; i < 5; ++i) st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, st[i].pName = "main";
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT, st[0].module = d.vs;
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, st[1].module = d.fs, st[1].pSpecializationInfo = d.fs_spec;
    if (d.gs) st[nst].stage = VK_SHADER_STAGE_GEOMETRY_BIT, st[nst++].module = d.gs;
    if (d.tcs) st[nst].stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, st[nst++].module = d.tcs;
    if (d.tes) st[nst].stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, st[nst++].module = d.tes;
    VkPipelineTessellationStateCreateInfo ts{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};
    ts.patchControlPoints = d.patch;
    const VkVertexInputBindingDescription bind[2] = {{0, d.color_input ? d.stride : 8u, VK_VERTEX_INPUT_RATE_VERTEX},
                                                     {1, 24, VK_VERTEX_INPUT_RATE_INSTANCE}};
    const VkVertexInputAttributeDescription attr[2] = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0}, {1, 0, d.color_fmt, 8}};
    const VkVertexInputAttributeDescription iattr[3] = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, 0}, {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {2, 1, VK_FORMAT_R32G32_SFLOAT, 16}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = d.instanced ? 2 : 1, vi.pVertexBindingDescriptions = bind;
    vi.vertexAttributeDescriptionCount = d.instanced ? 3 : d.color_input ? 2 : 1;
    vi.pVertexAttributeDescriptions = d.instanced ? iattr : attr;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = d.topo;
    const VkViewport vp{0, 0, W, H, 0, 1};
    const VkRect2D sc{{0, 0}, {W, H}};
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = vps.scissorCount = d.nviewports;
    vps.pViewports = d.viewports ? d.viewports : &vp, vps.pScissors = d.scissors ? d.scissors : &sc;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = d.cull, rs.frontFace = d.front;
    rs.lineWidth = 1.0f;
    rs.depthBiasEnable = d.depth_bias, rs.depthBiasConstantFactor = d.bias_constant;
    rs.rasterizerDiscardEnable = d.discard;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(d.samples), ms.pSampleMask = &d.sample_mask;
    ms.alphaToCoverageEnable = d.alpha_to_coverage, ms.alphaToOneEnable = d.alpha_to_one;
    ms.sampleShadingEnable = d.sample_shading, ms.minSampleShading = 1.0f;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = d.depth, ds.depthWriteEnable = d.depth && d.depth_write, ds.depthCompareOp = d.depth_op;
    ds.stencilTestEnable = d.stencil, ds.front = ds.back = d.st;
    ds.depthBoundsTestEnable = d.depth_bounds, ds.minDepthBounds = d.zmin, ds.maxDepthBounds = d.zmax;
    VkPipelineColorBlendAttachmentState cba[2]{};
    for (uint32_t i = 0; i < d.targets; ++i) {
        cba[i].colorWriteMask = d.write_mask, cba[i].blendEnable = d.blend;
        cba[i].srcColorBlendFactor = cba[i].srcAlphaBlendFactor = d.src;
        cba[i].dstColorBlendFactor = cba[i].dstAlphaBlendFactor = d.dst;
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = d.targets, cb.pAttachments = cba;
    VkDynamicState dyn[8];
    uint32_t ndyn = 0;
    if (!d.scissors || d.dynamic_viewports) dyn[ndyn++] = VK_DYNAMIC_STATE_SCISSOR;
    if (d.dynamic_viewports) dyn[ndyn++] = VK_DYNAMIC_STATE_VIEWPORT;
    if (d.dynamic_stencil_ref) {
        dyn[ndyn++] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;
        dyn[ndyn++] = VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK;
        dyn[ndyn++] = VK_DYNAMIC_STATE_STENCIL_WRITE_MASK;
    }
    if (d.dynamic_blend) dyn[ndyn++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
    if (d.dynamic_bias) dyn[ndyn++] = VK_DYNAMIC_STATE_DEPTH_BIAS;
    if (d.dynamic_line_width) dyn[ndyn++] = VK_DYNAMIC_STATE_LINE_WIDTH;
    if (d.dynamic_depth_bounds) dyn[ndyn++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = ndyn, dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = nst, ci.pStages = st, ci.pTessellationState = d.tes ? &ts : nullptr, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia, ci.pViewportState = &vps;
    ci.pRasterizationState = &rs, ci.pMultisampleState = &ms, ci.pDepthStencilState = &ds, ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy, ci.layout = d.layout, ci.renderPass = d.rp, ci.subpass = d.subpass;
    VkPipeline p = VK_NULL_HANDLE;
    check_vk(vkCreateGraphicsPipelines(C.dev, d.cache, 1, &ci, nullptr, &p), "vkCreateGraphicsPipelines");
    return p;
}

// Render pass with `ncolor` color attachments (cleared, then TRANSFER_SRC) and an optional depth attachment.
VkRenderPass make_pass(uint32_t ncolor, VkFormat depth, VkAttachmentLoadOp load,
                       VkFormat cfmt) {
    VkAttachmentDescription att[3]{};
    VkAttachmentReference cref[2]{}, zref{};
    for (uint32_t i = 0; i < ncolor; ++i) {
        att[i].format = cfmt, att[i].samples = VK_SAMPLE_COUNT_1_BIT, att[i].loadOp = load;
        att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE, att[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[i].initialLayout = load == VK_ATTACHMENT_LOAD_OP_LOAD ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        att[i].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        cref[i] = {i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    }
    uint32_t n = ncolor;
    if (depth != VK_FORMAT_UNDEFINED) {
        att[n].format = depth, att[n].samples = VK_SAMPLE_COUNT_1_BIT;
        att[n].loadOp = att[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[n].storeOp = att[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
        att[n].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        zref = {n, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        ++n;
    }
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = ncolor, sp.pColorAttachments = cref;
    sp.pDepthStencilAttachment = depth != VK_FORMAT_UNDEFINED ? &zref : nullptr;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = n, ci.pAttachments = att, ci.subpassCount = 1, ci.pSubpasses = &sp;
    VkRenderPass rp = VK_NULL_HANDLE;
    check_vk(vkCreateRenderPass(C.dev, &ci, nullptr, &rp), "vkCreateRenderPass");
    return rp;
}

VkFramebuffer make_fb(VkRenderPass rp, const VkImageView* views, uint32_t n, uint32_t layers) {
    VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    ci.renderPass = rp, ci.attachmentCount = n, ci.pAttachments = views, ci.width = W, ci.height = H, ci.layers = layers;
    VkFramebuffer fb = VK_NULL_HANDLE;
    check_vk(vkCreateFramebuffer(C.dev, &ci, nullptr, &fb), "vkCreateFramebuffer");
    return fb;
}

void begin_pass(VkRenderPass rp, VkFramebuffer fb, const VkClearValue* clears, uint32_t n,
                VkSubpassContents contents) {
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = rp, bi.framebuffer = fb, bi.renderArea = {{0, 0}, {W, H}}, bi.clearValueCount = n, bi.pClearValues = clears;
    vkCmdBeginRenderPass(C.cmd, &bi, contents);
    if (contents == VK_SUBPASS_CONTENTS_INLINE) {
        const VkRect2D sc{{0, 0}, {W, H}};
        vkCmdSetScissor(C.cmd, 0, 1, &sc);
    }
}

VkClearValue clear_color(float r, float g, float b, float a) {
    VkClearValue v{};
    v.color.float32[0] = r, v.color.float32[1] = g, v.color.float32[2] = b, v.color.float32[3] = a;
    return v;
}

VkClearValue clear_ds(float d, uint32_t s) {
    VkClearValue v{};
    v.depthStencil = {d, s};
    return v;
}

// Quad from (x0,y0) to (x1,y1) in NDC as two triangles, one color.
void quad(Vtx* v, float x0, float y0, float x1, float y1, float r, float g, float b, float a) {
    const Vtx c[6] = {{x0, y0, r, g, b, a}, {x1, y0, r, g, b, a}, {x1, y1, r, g, b, a},
                      {x0, y0, r, g, b, a}, {x1, y1, r, g, b, a}, {x0, y1, r, g, b, a}};
    memcpy(v, c, sizeof(c));
}


void push(float ox, float oy, float z, const float tint[4]) {
    PushBlock pb{ox, oy, z, 0, {tint[0], tint[1], tint[2], tint[3]}};
    vkCmdPushConstants(C.cmd, G.push_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(pb), &pb);
}

// 2x2 texture: red, green / blue, white
Img make_checker() {
    Img t = make_image(kColorFmt, 2, 2, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    Buf st = make_buffer(16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const Rgba texels[4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}};
    memcpy(st.map, texels, 16);
    begin();
    barrier(t, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, r.imageExtent = {2, 2, 1};
    vkCmdCopyBufferToImage(C.cmd, st.buf, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    barrier(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    submit();
    free_buffer(st);
    return t;
}

void check_quadrants(const Rgba* px, const char* what) {
    g_test = what;
    expect_px(px, W, 4, 4, {255, 0, 0, 255});
    expect_px(px, W, 28, 4, {0, 255, 0, 255});
    expect_px(px, W, 4, 28, {0, 0, 255, 255});
    expect_px(px, W, 28, 28, {255, 255, 255, 255});
}

// 1x1 texture of `fmt` holding `bytes`, ready for sampling (or as a storage image in the general layout).
Img make_texel(VkFormat fmt, const void* bytes, uint32_t n, VkImageCreateFlags flags, bool storage) {
    const VkImageUsageFlags use = storage ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
    Img t = make_image(fmt, 1, 1, use | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_TILING_OPTIMAL, flags);
    Buf st = make_buffer(16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    memcpy(st.map, bytes, n);
    begin();
    barrier(t, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, r.imageExtent = {1, 1, 1};
    vkCmdCopyBufferToImage(C.cmd, st.buf, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    barrier(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, storage ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    submit();
    free_buffer(st);
    return t;
}

bool format_has(VkFormat f, VkFormatFeatureFlags want) {
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(C.phys, f, &fp);
    return (fp.optimalTilingFeatures & want) == want;
}

// Waits up to some seconds for an event that a submission sets
bool event_soon(VkEvent e) {
    for (uint32_t i = 0; i < 1000000; ++i)
        if (vkGetEventStatus(C.dev, e) != VK_EVENT_RESET) return vkGetEventStatus(C.dev, e) == VK_EVENT_SET;
    return false;
}

VkPipelineLayout empty_layout() {
    VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout l = VK_NULL_HANDLE;
    vkCreatePipelineLayout(C.dev, &ci, nullptr, &l);
    return l;
}

namespace {

bool init() {
    g_test = "init";
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "vksuite", app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    if (!check_vk(vkCreateInstance(&ici, nullptr, &C.inst), "vkCreateInstance")) return false;
    uint32_t n = 1;
    VkResult r = vkEnumeratePhysicalDevices(C.inst, &n, &C.phys);
    if (r == VK_SUCCESS && !n) return printf("[vksuite] SKIP: no Vulkan device, the card has no shaders\n"), false;
    if (!check((r == VK_SUCCESS || r == VK_INCOMPLETE) && n == 1, "physical device")) return false;
    vkGetPhysicalDeviceProperties(C.phys, &C.props);
    vkGetPhysicalDeviceFeatures(C.phys, &C.features);
    vkGetPhysicalDeviceMemoryProperties(C.phys, &C.mem);
    printf("[vksuite] device: %s (api %u.%u.%u)\n", C.props.deviceName, VK_API_VERSION_MAJOR(C.props.apiVersion),
           VK_API_VERSION_MINOR(C.props.apiVersion), VK_API_VERSION_PATCH(C.props.apiVersion));
    const VkFormat zfmts[2] = {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM};
    for (VkFormat f : zfmts) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(C.phys, f, &fp);
        if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) && C.depth_fmt == VK_FORMAT_UNDEFINED)
            C.depth_fmt = f;
    }
    const VkFormat dsfmts[2] = {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT};
    for (VkFormat f : dsfmts) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(C.phys, f, &fp);
        if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) && C.ds_fmt == VK_FORMAT_UNDEFINED) C.ds_fmt = f;
    }
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = 0, qci.queueCount = 1, qci.pQueuePriorities = &prio;
    VkPhysicalDeviceFeatures want{};
    want.multiDrawIndirect = C.features.multiDrawIndirect;
    want.occlusionQueryPrecise = C.features.occlusionQueryPrecise;
    want.wideLines = C.features.wideLines;
    want.samplerAnisotropy = C.features.samplerAnisotropy;
    want.alphaToOne = C.features.alphaToOne;
    want.sampleRateShading = C.features.sampleRateShading;
    want.dualSrcBlend = C.features.dualSrcBlend;
    want.multiViewport = C.features.multiViewport;
    want.shaderCullDistance = C.features.shaderCullDistance;
    want.shaderFloat64 = C.features.shaderFloat64;
    want.geometryShader = C.features.geometryShader;
    want.tessellationShader = C.features.tessellationShader;
    want.shaderTessellationAndGeometryPointSize = C.features.shaderTessellationAndGeometryPointSize;
    want.shaderClipDistance = C.features.shaderClipDistance;
    want.robustBufferAccess = C.features.robustBufferAccess;
    want.shaderStorageImageExtendedFormats = C.features.shaderStorageImageExtendedFormats;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci, dci.pEnabledFeatures = &want;
    uint32_t next = 0;
    vkEnumerateDeviceExtensionProperties(C.phys, nullptr, &next, nullptr);
    auto* exts = static_cast<VkExtensionProperties*>(calloc(next, sizeof(VkExtensionProperties)));
    vkEnumerateDeviceExtensionProperties(C.phys, nullptr, &next, exts);
    for (uint32_t i = 0; i < next; ++i) {
        C.viewport_layer |= !strcmp(exts[i].extensionName, VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME);
        C.mirror_clamp |= !strcmp(exts[i].extensionName, VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME);
    }
    free(exts);
    const char* ext_names[2];
    if (C.viewport_layer) ext_names[dci.enabledExtensionCount++] = VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME;
    if (C.mirror_clamp) ext_names[dci.enabledExtensionCount++] = VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME;
    dci.ppEnabledExtensionNames = ext_names;
    if (!check_vk(vkCreateDevice(C.phys, &dci, nullptr, &C.dev), "vkCreateDevice")) return false;
    vkGetDeviceQueue(C.dev, 0, 0, &C.queue);
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vkCreateCommandPool(C.dev, &cpci, nullptr, &C.pool);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = C.pool, ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, ai.commandBufferCount = 1;
    vkAllocateCommandBuffers(C.dev, &ai, &C.cmd);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(C.dev, &fci, nullptr, &C.fence);

    G.color_vs = MODULE(kSpv_color_vert), G.color_fs = MODULE(kSpv_color_frag), G.ubo_fs = MODULE(kSpv_ubo_frag);
    G.tex_vs = MODULE(kSpv_tex_vert), G.tex_fs = MODULE(kSpv_tex_frag), G.sep_fs = MODULE(kSpv_separate_frag);
    G.mrt_fs = MODULE(kSpv_mrt_frag), G.spec_fs = MODULE(kSpv_spec_frag);
    G.arr_fs = MODULE(kSpv_arr_frag), G.unorm_fs = MODULE(kSpv_unorm_frag), G.uint_fs = MODULE(kSpv_uint_frag);
    G.inst_vs = MODULE(kSpv_inst_vert), G.texbuf_fs = MODULE(kSpv_texbuf_frag);
    G.vary_vs = MODULE(kSpv_vary_vert), G.vary_fs = MODULE(kSpv_vary_frag);
    const VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushBlock)};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.pushConstantRangeCount = 1, plci.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(C.dev, &plci, nullptr, &G.push_layout);
    G.vb = make_buffer(64 * 6 * sizeof(Vtx), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    return true;
}

void shutdown() {
    free_buffer(G.vb);
    vkDestroyPipelineLayout(C.dev, G.push_layout, nullptr);
    const VkShaderModule mods[15] = {G.color_vs, G.color_fs, G.ubo_fs,   G.tex_vs,  G.tex_fs,  G.sep_fs,    G.mrt_fs, G.spec_fs,
                                     G.arr_fs,   G.unorm_fs, G.uint_fs,  G.inst_vs, G.texbuf_fs, G.vary_vs, G.vary_fs};
    for (VkShaderModule m : mods)
        vkDestroyShaderModule(C.dev, m, nullptr);
    vkDestroyFence(C.dev, C.fence, nullptr);
    vkFreeCommandBuffers(C.dev, C.pool, 1, &C.cmd);
    vkDestroyCommandPool(C.dev, C.pool, nullptr);
    vkDestroyDevice(C.dev, nullptr);
    vkDestroyInstance(C.inst, nullptr);
}

} // namespace

#if __STDC_HOSTED__
int main() {
#else
extern "C" int main() { // krnl libc entry
#endif
    RUN(test_instance_queries());
    if (init()) {
        RUN(test_physical_device());
        RUN(test_proc_addr());
        RUN(test_allocator());
        RUN(test_memory());
        RUN(test_buffers());
        RUN(test_clear_copy_image());
        RUN(test_copy_rows(VK_FORMAT_R8_UNORM, 1, "copy-rows-1"));
        RUN(test_copy_rows(VK_FORMAT_R16_SFLOAT, 2, "copy-rows-2"));
        RUN(test_copy_rows(VK_FORMAT_R8G8B8A8_UNORM, 4, "copy-rows-4"));
        RUN(test_copy_rows(VK_FORMAT_R16G16B16A16_SFLOAT, 8, "copy-rows-8"));
        RUN(test_copy_rows(VK_FORMAT_R32G32B32A32_SFLOAT, 16, "copy-rows-16"));
        RUN(test_draw());
    RUN(test_no_attachments(1));
    RUN(test_no_attachments(4));
    RUN(test_variable_rate());
    RUN(test_cull_distance());
    RUN(test_doubles());
        RUN(test_depth_stencil());
        RUN(test_early_discard());
        RUN(test_depth_bounds());
        RUN(test_depth_coord());
        RUN(test_depth_clear_copy());
        RUN(test_ubo_dynamic());
        RUN(test_texture());
        RUN(test_image_views());
        RUN(test_anisotropy());
        if (C.mirror_clamp) RUN(test_mirror_clamp());
        else printf("[vksuite] no mirrored clamp to the edge\n");
        RUN(test_formats());
        RUN(test_bc_formats());
        RUN(test_texel_buffer());
        RUN(test_varyings());
        RUN(test_blit());
        RUN(test_blit_3d());
        RUN(test_clear_attachments());
        RUN(test_indirect_indexed());
        RUN(test_subpasses_mrt());
        RUN(test_secondary());
        RUN(test_blend_constants_spec());
        RUN(test_linear_image());
        RUN(test_instancing());
        RUN(test_vertex_formats());
        RUN(test_depth_bias());
        RUN(test_line_width());
        RUN(test_sync());
        RUN(test_host_events());
        RUN(test_memory_in_flight());
        RUN(test_queries_cache());
        RUN(test_timestamps());
        RUN(test_views_pools());
        RUN(test_dual_source());
        RUN(test_multisample());
        test_geometry(); // its tests run one by one
        RUN(test_tessellation());
        RUN(test_compute_limits());
        RUN(test_compute_ssbo());
        RUN(test_compute_event());
        RUN(test_compute_shared());
        RUN(test_compute_shared_atomics());
        RUN(test_compute_atomics());
        RUN(test_compute_image());
        RUN(test_compute_indirect());
        RUN(test_compute_groups());
        RUN(test_compute_texel_buffer());
        RUN(test_compute_exchange());
        RUN(test_compute_formats(false));
        RUN(test_compute_formats(true));
        RUN(test_compute_packed_formats());
        RUN(test_compute_gather());
        RUN(test_compute_scratch());
        RUN(test_dynamic_indexing());
        RUN(test_pipeline_statistics());
        RUN(test_compute_graphics());
        RUN(test_storage_graphics(false));
        RUN(test_storage_graphics(true));
        RUN(test_texture_units());
        RUN(test_graphics_stores());
        RUN(test_discard_stores());
        RUN(test_two_devices());
        RUN(test_threads());
        shutdown();
    }
    printf("[vksuite] %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
