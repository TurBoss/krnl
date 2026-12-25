// Vulkan 1.0 conformance suite: shared harness declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <vulkan/vulkan.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr uint32_t W = 32, H = 32;
constexpr VkFormat kColorFmt = VK_FORMAT_R8G8B8A8_UNORM;

extern int g_checks, g_failures;
extern const char* g_test;
extern const float kWhite[4];

bool test_wanted(const char* call);

template <typename F>
void run_test(const char* call, F&& f) {
    if (!test_wanted(call)) return;
    printf("[vksuite] start %s\n", call);
    fflush(stdout);
    f();
}
#define RUN(...) run_test(#__VA_ARGS__, [&] { __VA_ARGS__; })

bool check(bool ok, const char* what);
bool check_vk(VkResult r, const char* what);

struct Rgba {
    uint8_t r, g, b, a;
};

inline bool near(uint8_t a, uint8_t b, int tol) { return a > b ? a - b <= tol : b - a <= tol; }

// --- Context ---

struct Ctx {
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem{};
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceFeatures features{};
    VkFormat depth_fmt = VK_FORMAT_UNDEFINED, ds_fmt = VK_FORMAT_UNDEFINED;
    bool viewport_layer = false; // VK_EXT_shader_viewport_index_layer
    bool mirror_clamp = false;   // VK_KHR_sampler_mirror_clamp_to_edge
};
extern Ctx C;

uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want);

struct Buf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint8_t* map = nullptr;
    VkDeviceSize size = 0;
};

Buf make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host = true);
void free_buffer(Buf& b);

struct Img {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    uint32_t w = 0, h = 0;
};

VkImageAspectFlags aspects_of(VkFormat f);
Img make_image(VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImageTiling tiling = VK_IMAGE_TILING_OPTIMAL,
               VkImageCreateFlags flags = 0, uint32_t samples = 1, uint32_t layers = 1, uint32_t levels = 1);
void free_image(Img& i);

void begin();
bool submit();
void barrier(const Img& img, VkImageLayout from, VkImageLayout to);
void readback(const Img& img, VkImageLayout layout, Rgba* out, uint32_t layer = 0);
bool expect_px(const Rgba* px, uint32_t w, uint32_t x, uint32_t y, Rgba want, int tol = 2);

VkShaderModule module(const uint32_t* code, size_t bytes);
#define MODULE(a) module(a, sizeof(a))

// --- Pipelines ---

struct Vtx {
    float x, y;
    float r, g, b, a;
};

struct PushBlock {
    float ox, oy, z, pad;
    float tint[4];
};

struct PipeDesc {
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE, gs = VK_NULL_HANDLE, tcs = VK_NULL_HANDLE, tes = VK_NULL_HANDLE;
    uint32_t patch = 3; // vertices, with tessellation shaders
    VkCullModeFlags cull = VK_CULL_MODE_NONE;
    VkFrontFace front = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkRenderPass rp = VK_NULL_HANDLE;
    uint32_t subpass = 0, targets = 1;
    bool color_input = true; // Vtx layout, else position only (vec2)
    bool depth = false, depth_write = true, stencil = false;
    VkCompareOp depth_op = VK_COMPARE_OP_LESS;
    VkStencilOpState st{};
    VkColorComponentFlags write_mask = 0xf;
    bool blend = false;
    VkBlendFactor src = VK_BLEND_FACTOR_ONE, dst = VK_BLEND_FACTOR_ZERO;
    const VkSpecializationInfo* fs_spec = nullptr;
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool dynamic_stencil_ref = false, dynamic_blend = false;
    bool instanced = false; // binding 0: vec2 per vertex; binding 1: vec4 colour, vec2 offset per instance
    bool depth_bias = false, dynamic_bias = false, dynamic_line_width = false;
    float bias_constant = 0.0f;
    VkPipelineCache cache = VK_NULL_HANDLE;
    uint32_t samples = 1, sample_mask = ~0u;
    bool alpha_to_coverage = false, alpha_to_one = false;
    bool sample_shading = false;
    const VkViewport* viewports = nullptr; // with a scissor for each, else one over the target
    const VkRect2D* scissors = nullptr;
    uint32_t nviewports = 1;
    bool dynamic_viewports = false;
    bool depth_bounds = false, dynamic_depth_bounds = false;
    float zmin = 0.0f, zmax = 1.0f;
    VkFormat color_fmt = VK_FORMAT_R32G32B32A32_SFLOAT; // vertex format of the colour attribute (location 1)
    uint32_t stride = sizeof(Vtx);                      // of vertices with a colour attribute
    bool discard = false;                               // rasterizerDiscardEnable
};

VkPipeline make_pipeline(const PipeDesc& d);
VkRenderPass make_pass(uint32_t ncolor, VkFormat depth, VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_CLEAR,
                       VkFormat cfmt = kColorFmt);
VkFramebuffer make_fb(VkRenderPass rp, const VkImageView* views, uint32_t n, uint32_t layers = 1);
void begin_pass(VkRenderPass rp, VkFramebuffer fb, const VkClearValue* clears, uint32_t n,
                VkSubpassContents contents = VK_SUBPASS_CONTENTS_INLINE);
VkClearValue clear_color(float r, float g, float b, float a);
VkClearValue clear_ds(float d, uint32_t s);
void quad(Vtx* v, float x0, float y0, float x1, float y1, float r, float g, float b, float a = 1.0f);

// Shared objects of the drawing tests
struct Common {
    VkShaderModule color_vs, color_fs, ubo_fs, tex_vs, tex_fs, sep_fs, mrt_fs, spec_fs, arr_fs, unorm_fs, uint_fs, inst_vs, texbuf_fs,
        vary_vs, vary_fs;
    VkPipelineLayout push_layout;
    Buf vb; // up to 64 quads
};
extern Common G;

void push(float ox, float oy, float z, const float tint[4]);
inline void bind_vb(VkDeviceSize off = 0) { vkCmdBindVertexBuffers(C.cmd, 0, 1, &G.vb.buf, &off); }

Img make_checker();
void check_quadrants(const Rgba* px, const char* what);
Img make_texel(VkFormat fmt, const void* bytes, uint32_t n, VkImageCreateFlags flags = 0, bool storage = false);
bool format_has(VkFormat f, VkFormatFeatureFlags want);
bool event_soon(VkEvent e);
VkPipelineLayout empty_layout();

// --- Test entry points ---

// test_core.cc
void test_instance_queries();
void test_physical_device();
void test_proc_addr();
void test_allocator();
void test_memory();
void test_buffers();
void test_clear_copy_image();
void test_copy_rows(VkFormat fmt, uint32_t texel, const char* name);
void test_draw();
void test_no_attachments(uint32_t n);
void test_variable_rate();
void test_cull_distance();
void test_doubles();
void test_depth_bounds();
void test_depth_coord();
void test_depth_stencil();
void test_early_discard();
void test_depth_clear_copy();
void test_ubo_dynamic();
void test_texture();
void test_mirror_clamp();
void test_image_views();
void test_anisotropy();

// test_pipeline.cc
void test_formats();
void test_bc_formats();
void test_blit();
void test_blit_3d();
void test_clear_attachments();
void test_indirect_indexed();
void test_subpasses_mrt();
void test_secondary();
void test_blend_constants_spec();
void test_texel_buffer();
void test_varyings();
void test_linear_image();
void test_sync();
void test_memory_in_flight();
void test_host_events();
void test_timestamps();
void test_vertex_formats();
void test_instancing();
void test_depth_bias();
void test_line_width();
void test_queries_cache();
void test_views_pools();
void test_two_devices();
void test_threads();

// test_stages.cc
void test_dual_source();
void test_multisample();
void test_geometry();
void test_tessellation();

// test_compute.cc
void test_compute_limits();
void test_compute_ssbo();
void test_compute_event();
void test_compute_shared();
void test_compute_shared_atomics();
void test_compute_atomics();
void test_compute_image();
void test_compute_texel_buffer();
void test_compute_indirect();
void test_compute_exchange();
void test_compute_formats(bool unknown);
void test_compute_packed_formats();
void test_compute_gather();
void test_compute_scratch();
void test_dynamic_indexing();
void test_pipeline_statistics();
void test_compute_graphics();
void test_storage_graphics(bool big);
void test_graphics_stores();
void test_discard_stores();
void test_texture_units();
void test_compute_groups();
