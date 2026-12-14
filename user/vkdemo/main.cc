// Vulkan 1.0 SPIR-V triangle rendering demo application
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vk/vulkan.h"
#include "common/math.h"
#include "common/ring_client.h"
#include "core/util/sw_tnl.h"

namespace {

using gpu::core::util::Mat4;

void log_str(abi::IoRing& ring, int32_t fd, const char* s) {
    if (fd < 0) return;
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                       reinterpret_cast<uintptr_t>(s),
                                       static_cast<uint32_t>(usr::cstr_len(s)), 0, 214));
}

void close_fd(abi::IoRing& ring, int32_t fd) {
    if (fd < 0) return;
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 215));
}

uint32_t parse_max_frames(abi::IoRing& ring) {
    int32_t afd = usr::p9_open(ring, "/proc/args", abi::kOpenRead);
    if (afd < 0) return 600u;
    char abuf[96]{};
    int32_t an = usr::p9_read(ring, afd, abuf, sizeof(abuf) - 1u);
    close_fd(ring, afd);
    if (an <= 0) return 600u;
    abuf[an] = '\0';
    for (int32_t i = 0; i < an; ++i) {
        if (abuf[i] == '-' && abuf[i + 1] == '-' && abuf[i + 2] == 'o') return 2u;
        if (abuf[i] == ' ' && abuf[i + 1] >= '0' && abuf[i + 1] <= '9') {
            uint32_t v = 0u;
            int32_t j = i + 1;
            while (j < an && abuf[j] >= '0' && abuf[j] <= '9') {
                v = v * 10u + static_cast<uint32_t>(abuf[j] - '0');
                ++j;
            }
            if (v > 0u) return v;
        }
    }
    return 600u;
}

// Standard Vulkan 1.0 SPIR-V (glslangValidator -V --target-env vulkan1.0):
// Vertex shader: gl_Position = pc.mvp * vec4(a_pos, 1.0); v_col = a_col; v_uv = a_uv;
constexpr uint32_t kSpirvVert[] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x0000002Du, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x000B000Fu, 0x00000000u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x0000000Du, 0x00000019u, 0x00000023u,
    0x00000025u, 0x00000029u, 0x0000002Bu, 0x00030003u, 0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u,
    0x6E69616Du, 0x00000000u, 0x00060005u, 0x0000000Bu, 0x505F6C67u, 0x65567265u, 0x78657472u, 0x00000000u,
    0x00060006u, 0x0000000Bu, 0x00000000u, 0x505F6C67u, 0x7469736Fu, 0x006E6F69u, 0x00070006u, 0x0000000Bu,
    0x00000001u, 0x505F6C67u, 0x746E696Fu, 0x657A6953u, 0x00000000u, 0x00070006u, 0x0000000Bu, 0x00000002u,
    0x435F6C67u, 0x4470696Cu, 0x61747369u, 0x0065636Eu, 0x00070006u, 0x0000000Bu, 0x00000003u, 0x435F6C67u,
    0x446C6C75u, 0x61747369u, 0x0065636Eu, 0x00030005u, 0x0000000Du, 0x00000000u, 0x00030005u, 0x00000011u,
    0x00004350u, 0x00040006u, 0x00000011u, 0x00000000u, 0x0070766Du, 0x00030005u, 0x00000013u, 0x00006370u,
    0x00040005u, 0x00000019u, 0x6F705F61u, 0x00000073u, 0x00040005u, 0x00000023u, 0x6F635F76u, 0x0000006Cu,
    0x00040005u, 0x00000025u, 0x6F635F61u, 0x0000006Cu, 0x00040005u, 0x00000029u, 0x76755F76u, 0x00000000u,
    0x00040005u, 0x0000002Bu, 0x76755F61u, 0x00000000u, 0x00030047u, 0x0000000Bu, 0x00000002u, 0x00050048u,
    0x0000000Bu, 0x00000000u, 0x0000000Bu, 0x00000000u, 0x00050048u, 0x0000000Bu, 0x00000001u, 0x0000000Bu,
    0x00000001u, 0x00050048u, 0x0000000Bu, 0x00000002u, 0x0000000Bu, 0x00000003u, 0x00050048u, 0x0000000Bu,
    0x00000003u, 0x0000000Bu, 0x00000004u, 0x00030047u, 0x00000011u, 0x00000002u, 0x00040048u, 0x00000011u,
    0x00000000u, 0x00000005u, 0x00050048u, 0x00000011u, 0x00000000u, 0x00000007u, 0x00000010u, 0x00050048u,
    0x00000011u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u, 0x00000019u, 0x0000001Eu, 0x00000000u,
    0x00040047u, 0x00000023u, 0x0000001Eu, 0x00000000u, 0x00040047u, 0x00000025u, 0x0000001Eu, 0x00000001u,
    0x00040047u, 0x00000029u, 0x0000001Eu, 0x00000001u, 0x00040047u, 0x0000002Bu, 0x0000001Eu, 0x00000002u,
    0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u,
    0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040015u, 0x00000008u, 0x00000020u, 0x00000000u,
    0x0004002Bu, 0x00000008u, 0x00000009u, 0x00000001u, 0x0004001Cu, 0x0000000Au, 0x00000006u, 0x00000009u,
    0x0006001Eu, 0x0000000Bu, 0x00000007u, 0x00000006u, 0x0000000Au, 0x0000000Au, 0x00040020u, 0x0000000Cu,
    0x00000003u, 0x0000000Bu, 0x0004003Bu, 0x0000000Cu, 0x0000000Du, 0x00000003u, 0x00040015u, 0x0000000Eu,
    0x00000020u, 0x00000001u, 0x0004002Bu, 0x0000000Eu, 0x0000000Fu, 0x00000000u, 0x00040018u, 0x00000010u,
    0x00000007u, 0x00000004u, 0x0003001Eu, 0x00000011u, 0x00000010u, 0x00040020u, 0x00000012u, 0x00000009u,
    0x00000011u, 0x0004003Bu, 0x00000012u, 0x00000013u, 0x00000009u, 0x00040020u, 0x00000014u, 0x00000009u,
    0x00000010u, 0x00040017u, 0x00000017u, 0x00000006u, 0x00000003u, 0x00040020u, 0x00000018u, 0x00000001u,
    0x00000017u, 0x0004003Bu, 0x00000018u, 0x00000019u, 0x00000001u, 0x0004002Bu, 0x00000006u, 0x0000001Bu,
    0x3F800000u, 0x00040020u, 0x00000021u, 0x00000003u, 0x00000007u, 0x0004003Bu, 0x00000021u, 0x00000023u,
    0x00000003u, 0x00040020u, 0x00000024u, 0x00000001u, 0x00000007u, 0x0004003Bu, 0x00000024u, 0x00000025u,
    0x00000001u, 0x00040017u, 0x00000027u, 0x00000006u, 0x00000002u, 0x00040020u, 0x00000028u, 0x00000003u,
    0x00000027u, 0x0004003Bu, 0x00000028u, 0x00000029u, 0x00000003u, 0x00040020u, 0x0000002Au, 0x00000001u,
    0x00000027u, 0x0004003Bu, 0x0000002Au, 0x0000002Bu, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u,
    0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u, 0x00050041u, 0x00000014u, 0x00000015u, 0x00000013u,
    0x0000000Fu, 0x0004003Du, 0x00000010u, 0x00000016u, 0x00000015u, 0x0004003Du, 0x00000017u, 0x0000001Au,
    0x00000019u, 0x00050051u, 0x00000006u, 0x0000001Cu, 0x0000001Au, 0x00000000u, 0x00050051u, 0x00000006u,
    0x0000001Du, 0x0000001Au, 0x00000001u, 0x00050051u, 0x00000006u, 0x0000001Eu, 0x0000001Au, 0x00000002u,
    0x00070050u, 0x00000007u, 0x0000001Fu, 0x0000001Cu, 0x0000001Du, 0x0000001Eu, 0x0000001Bu, 0x00050091u,
    0x00000007u, 0x00000020u, 0x00000016u, 0x0000001Fu, 0x00050041u, 0x00000021u, 0x00000022u, 0x0000000Du,
    0x0000000Fu, 0x0003003Eu, 0x00000022u, 0x00000020u, 0x0004003Du, 0x00000007u, 0x00000026u, 0x00000025u,
    0x0003003Eu, 0x00000023u, 0x00000026u, 0x0004003Du, 0x00000027u, 0x0000002Cu, 0x0000002Bu, 0x0003003Eu,
    0x00000029u, 0x0000002Cu, 0x000100FDu, 0x00010038u,
};

// Standard Vulkan 1.0 SPIR-V Fragment Shader: o_col = texture(u_tex, v_uv) * v_col;
constexpr uint32_t kSpirvFragTex[] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x00000018u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0008000Fu, 0x00000004u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00000009u, 0x00000011u, 0x00000015u,
    0x00030010u, 0x00000004u, 0x00000007u, 0x00030003u, 0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u,
    0x6E69616Du, 0x00000000u, 0x00040005u, 0x00000009u, 0x6F635F6Fu, 0x0000006Cu, 0x00040005u, 0x0000000Du,
    0x65745F75u, 0x00000078u, 0x00040005u, 0x00000011u, 0x76755F76u, 0x00000000u, 0x00040005u, 0x00000015u,
    0x6F635F76u, 0x0000006Cu, 0x00040047u, 0x00000009u, 0x0000001Eu, 0x00000000u, 0x00040047u, 0x0000000Du,
    0x00000021u, 0x00000000u, 0x00040047u, 0x0000000Du, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000011u,
    0x0000001Eu, 0x00000001u, 0x00040047u, 0x00000015u, 0x0000001Eu, 0x00000000u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u,
    0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003Bu, 0x00000008u,
    0x00000009u, 0x00000003u, 0x00090019u, 0x0000000Au, 0x00000006u, 0x00000001u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000001u, 0x00000000u, 0x0003001Bu, 0x0000000Bu, 0x0000000Au, 0x00040020u, 0x0000000Cu,
    0x00000000u, 0x0000000Bu, 0x0004003Bu, 0x0000000Cu, 0x0000000Du, 0x00000000u, 0x00040017u, 0x0000000Fu,
    0x00000006u, 0x00000002u, 0x00040020u, 0x00000010u, 0x00000001u, 0x0000000Fu, 0x0004003Bu, 0x00000010u,
    0x00000011u, 0x00000001u, 0x00040020u, 0x00000014u, 0x00000001u, 0x00000007u, 0x0004003Bu, 0x00000014u,
    0x00000015u, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u,
    0x00000005u, 0x0004003Du, 0x0000000Bu, 0x0000000Eu, 0x0000000Du, 0x0004003Du, 0x0000000Fu, 0x00000012u,
    0x00000011u, 0x00050057u, 0x00000007u, 0x00000013u, 0x0000000Eu, 0x00000012u, 0x0004003Du, 0x00000007u,
    0x00000016u, 0x00000015u, 0x00050085u, 0x00000007u, 0x00000017u, 0x00000013u, 0x00000016u, 0x0003003Eu,
    0x00000009u, 0x00000017u, 0x000100FDu, 0x00010038u,
};

// Standard Vulkan 1.0 SPIR-V Fragment Shader: o_col = v_col;
constexpr uint32_t kSpirvFragCol[] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x0000000Du, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0007000Fu, 0x00000004u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00000009u, 0x0000000Bu, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00030003u, 0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u, 0x6E69616Du,
    0x00000000u, 0x00040005u, 0x00000009u, 0x6F635F6Fu, 0x0000006Cu, 0x00040005u, 0x0000000Bu, 0x6F635F76u,
    0x0000006Cu, 0x00040047u, 0x00000009u, 0x0000001Eu, 0x00000000u, 0x00040047u, 0x0000000Bu, 0x0000001Eu,
    0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u,
    0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u,
    0x00000007u, 0x0004003Bu, 0x00000008u, 0x00000009u, 0x00000003u, 0x00040020u, 0x0000000Au, 0x00000001u,
    0x00000007u, 0x0004003Bu, 0x0000000Au, 0x0000000Bu, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u,
    0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u, 0x0004003Du, 0x00000007u, 0x0000000Cu, 0x0000000Bu,
    0x0003003Eu, 0x00000009u, 0x0000000Cu, 0x000100FDu, 0x00010038u,
};

struct VkDemoVert {
    float x, y, z;
    float r, g, b;
    float u, v;
};

void emit_quad(VkDemoVert* dst, uint32_t& n,
               float x0, float y0, float z0,
               float x1, float y1, float z1,
               float x2, float y2, float z2,
               float x3, float y3, float z3,
               float r, float g, float b) {
    dst[n++] = {x0, y0, z0, r, g, b, 0.0f, 0.0f};
    dst[n++] = {x1, y1, z1, r, g, b, 1.0f, 0.0f};
    dst[n++] = {x2, y2, z2, r, g, b, 1.0f, 1.0f};
    dst[n++] = {x0, y0, z0, r, g, b, 0.0f, 0.0f};
    dst[n++] = {x2, y2, z2, r, g, b, 1.0f, 1.0f};
    dst[n++] = {x3, y3, z3, r, g, b, 0.0f, 1.0f};
}

uint32_t build_cube_mesh(VkDemoVert* v) {
    uint32_t n = 0u;
    emit_quad(v, n, -1,-1, 1,  1,-1, 1,  1, 1, 1, -1, 1, 1,  1.0f, 1.0f, 1.0f);
    emit_quad(v, n,  1,-1,-1, -1,-1,-1, -1, 1,-1,  1, 1,-1,  0.9f, 0.85f, 1.0f);
    emit_quad(v, n, -1, 1, 1,  1, 1, 1,  1, 1,-1, -1, 1,-1,  0.85f, 1.0f, 0.9f);
    emit_quad(v, n, -1,-1,-1,  1,-1,-1,  1,-1, 1, -1,-1, 1,  1.0f, 0.9f, 0.85f);
    emit_quad(v, n,  1,-1, 1,  1,-1,-1,  1, 1,-1,  1, 1, 1,  0.95f, 0.95f, 0.8f);
    emit_quad(v, n, -1,-1,-1, -1,-1, 1, -1, 1, 1, -1, 1,-1,  0.8f, 0.95f, 1.0f);
    return n;
}

uint32_t build_tri_mesh(VkDemoVert* v) {
    v[0] = { 0.0f,  0.95f, 0.0f, 1.0f, 0.15f, 0.25f, 0.5f, 0.0f};
    v[1] = {-0.85f, -0.75f, 0.0f, 0.15f, 1.0f, 0.35f, 0.0f, 1.0f};
    v[2] = { 0.85f, -0.75f, 0.0f, 0.20f, 0.45f, 1.0f, 1.0f, 1.0f};
    return 3u;
}

void build_vk_texture(uint32_t* dst, uint32_t w, uint32_t h) {
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            bool border = (x < 3u || y < 3u || x >= w - 3u || y >= h - 3u);
            bool diag = (((x + y) >> 3u) & 1u) != 0u;
            uint32_t r = border ? 250u : (diag ? 220u : 35u + (x * 160u) / w);
            uint32_t g = border ? 120u : (diag ? 70u + (y * 140u) / h : 190u);
            uint32_t b = border ? 40u  : (diag ? 90u : 240u - (y * 100u) / h);
            dst[y * w + x] = 0xFF000000u | (r << 16u) | (g << 8u) | b;
        }
    }
}

Mat4 make_perspective(float fovy_deg, float aspect, float zn, float zf) {
    const float half = (fovy_deg * 0.5f) * (3.14159265f / 180.0f);
    const float s = usr::sinf(half), c = usr::cosf(half);
    const float f = (s != 0.0f) ? (c / s) : 1.0f;
    Mat4 m{};
    m.m[0] = f / (aspect > 0.0f ? aspect : 1.0f);
    m.m[5] = f;
    m.m[10] = -(zf + zn) / (zf - zn);
    m.m[11] = -1.0f;
    m.m[14] = -(2.0f * zf * zn) / (zf - zn);
    return m;
}

Mat4 make_translate(float x, float y, float z) {
    Mat4 m = Mat4::identity();
    m.m[12] = x; m.m[13] = y; m.m[14] = z;
    return m;
}

Mat4 make_rot_y(float deg) {
    const float a = deg * (3.14159265f / 180.0f);
    const float c = usr::cosf(a), s = usr::sinf(a);
    Mat4 m = Mat4::identity();
    m.m[0] = c; m.m[2] = -s; m.m[8] = s; m.m[10] = c;
    return m;
}

Mat4 make_rot_x(float deg) {
    const float a = deg * (3.14159265f / 180.0f);
    const float c = usr::cosf(a), s = usr::sinf(a);
    Mat4 m = Mat4::identity();
    m.m[5] = c; m.m[6] = s; m.m[9] = -s; m.m[10] = c;
    return m;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    int32_t cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);
    while (cons_fd == abi::kErrAgain) cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);
    uint32_t max_frames = parse_max_frames(ring);

    VkInstance inst = VK_NULL_HANDLE;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0u, nullptr};
    if (vkCreateInstance(&ici, &inst) != VK_SUCCESS) {
        log_str(ring, cons_fd, "[vkdemo] vkCreateInstance failed\n");
        close_fd(ring, cons_fd);
        usr::queue_exit(ring, 1);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    uint32_t pcount = 1u;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    if (vkEnumeratePhysicalDevices(inst, &pcount, &phys) != VK_SUCCESS || pcount == 0u) {
        log_str(ring, cons_fd, "[vkdemo] no physical device\n");
        vkDestroyInstance(inst);
        close_fd(ring, cons_fd);
        usr::queue_exit(ring, 1);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(phys, &props);

    VkDevice dev = VK_NULL_HANDLE;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0u};
    vkCreateDevice(phys, &dci, &dev);
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0u, 0u, &queue);

    // Compile real SPIR-V 1.0 modules -> GfxIr -> optimize -> TGSI
    VkShaderModule vs_mod = VK_NULL_HANDLE, fs_tex_mod = VK_NULL_HANDLE, fs_col_mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vs_ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, sizeof(kSpirvVert), kSpirvVert};
    VkShaderModuleCreateInfo fs_tci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, sizeof(kSpirvFragTex), kSpirvFragTex};
    VkShaderModuleCreateInfo fs_cci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, sizeof(kSpirvFragCol), kSpirvFragCol};
    const bool spv_ok = (vkCreateShaderModule(dev, &vs_ci, &vs_mod) == VK_SUCCESS)
                     && (vkCreateShaderModule(dev, &fs_tci, &fs_tex_mod) == VK_SUCCESS)
                     && (vkCreateShaderModule(dev, &fs_cci, &fs_col_mod) == VK_SUCCESS);

    char tgsi_buf[512]{};
    const size_t tgsi_len = spv_ok ? vkGetShaderModuleTgsi(fs_tex_mod, tgsi_buf, sizeof(tgsi_buf)) : 0u;

    {
        char msg[192];
        size_t p = usr::append_str(msg, 0u, "[vkdemo] drv=");
        p = usr::append_str(msg, p, props.deviceName);
        p = usr::append_str(msg, p, " ");
        p = usr::append_uint(msg, p, props.screenWidth);
        p = usr::append_str(msg, p, "x");
        p = usr::append_uint(msg, p, props.screenHeight);
        p = usr::append_str(msg, p, props.hw3dSupported ? " hw3d=1" : " hw3d=0");
        p = usr::append_str(msg, p, spv_ok ? " spirv=OK tgsi_len=" : " spirv=FAIL tgsi_len=");
        p = usr::append_uint(msg, p, static_cast<uint32_t>(tgsi_len));
        p = usr::append_str(msg, p, "\n");
        msg[p] = '\0';
        log_str(ring, cons_fd, msg);
    }

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkSwapchainCreateInfoKHR scci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, nullptr,
                                  {props.screenWidth, props.screenHeight}, VK_FORMAT_B8G8R8A8_UNORM, VK_FALSE};
    vkCreateSwapchainKHR(dev, &scci, &swapchain);

    VkRenderPass rp = VK_NULL_HANDLE;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr,
                                VK_FORMAT_B8G8R8A8_UNORM, props.depthBufferSupported};
    vkCreateRenderPass(dev, &rpci, &rp);

    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 1u};
    vkCreatePipelineLayout(dev, &plci, &layout);

    // Vertex input state
    VkVertexInputBindingDescription vbind{0u, sizeof(VkDemoVert)};
    VkVertexInputAttributeDescription vattrs[3] = {
        {0u, 0u, VK_FORMAT_R32G32B32_SFLOAT, 0u},
        {1u, 0u, VK_FORMAT_R32G32B32_SFLOAT, 12u},
        {2u, 0u, VK_FORMAT_R32G32_SFLOAT,    24u},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr,
                                            1u, &vbind, 3u, vattrs};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr,
                                              VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineRasterizationStateCreateInfo rs_cull{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, nullptr,
                                                   VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE};
    VkPipelineRasterizationStateCreateInfo rs_none{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, nullptr,
                                                   VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE};
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr,
                                             VK_TRUE, VK_TRUE, VK_COMPARE_OP_LESS};
    VkPipelineDepthStencilStateCreateInfo ds_nowr{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr,
                                                  VK_TRUE, VK_FALSE, VK_COMPARE_OP_LESS};
    VkPipelineColorBlendAttachmentState blend_att{VK_TRUE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD};
    VkPipelineColorBlendStateCreateInfo blend_ci{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 1u, &blend_att};

    VkPipelineShaderStageCreateInfo stages_tex[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, VK_SHADER_STAGE_VERTEX_BIT, vs_mod, "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, VK_SHADER_STAGE_FRAGMENT_BIT, fs_tex_mod, "main"},
    };
    VkPipelineShaderStageCreateInfo stages_col[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, VK_SHADER_STAGE_VERTEX_BIT, vs_mod, "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, VK_SHADER_STAGE_FRAGMENT_BIT, fs_col_mod, "main"},
    };
    VkGraphicsPipelineCreateInfo gpci[3] = {
        {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr, 2u, stages_tex, &vi, &ia, &rs_cull, &ds, layout, rp, nullptr},
        {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr, 2u, stages_col, &vi, &ia, &rs_none, &ds, layout, rp, nullptr},
        {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr, 2u, stages_col, &vi, &ia, &rs_none, &ds_nowr, layout, rp, &blend_ci},
    };
    VkPipeline pipes[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    vkCreateGraphicsPipelines(dev, 3u, gpci, pipes);

    // Allocate vertex buffer (36 cube verts + 3 tri verts = 39 verts) + index buffer (36 uint16 indices)
    VkBuffer vbuf = VK_NULL_HANDLE, ibuf = VK_NULL_HANDLE;
    VkDeviceMemory vmem = VK_NULL_HANDLE, imem = VK_NULL_HANDLE;
    const VkDeviceSize vb_bytes = 39u * sizeof(VkDemoVert);
    VkBufferCreateInfo vbci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, vb_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
    vkCreateBuffer(dev, &vbci, &vbuf);
    VkMemoryAllocateInfo vmai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, vb_bytes, 0u};
    vkAllocateMemory(dev, &vmai, &vmem);
    vkBindBufferMemory(dev, vbuf, vmem, 0u);
    void* vmap = nullptr;
    vkMapMemory(dev, vmem, 0u, vb_bytes, &vmap);
    auto* verts = static_cast<VkDemoVert*>(vmap);
    const uint32_t cube_vcount = build_cube_mesh(verts);
    const uint32_t tri_vcount  = build_tri_mesh(verts + cube_vcount);
    vkUnmapMemory(dev, vmem);

    const VkDeviceSize ib_bytes = 36u * sizeof(uint16_t);
    VkBufferCreateInfo ibci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, ib_bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    vkCreateBuffer(dev, &ibci, &ibuf);
    VkMemoryAllocateInfo imai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, ib_bytes, 0u};
    vkAllocateMemory(dev, &imai, &imem);
    vkBindBufferMemory(dev, ibuf, imem, 0u);
    void* imap = nullptr;
    vkMapMemory(dev, imem, 0u, ib_bytes, &imap);
    auto* idxs = static_cast<uint16_t*>(imap);
    for (uint16_t i = 0u; i < 36u; ++i) idxs[i] = i;
    vkUnmapMemory(dev, imem);

    // Allocate 64x64 staging buffer + VkImage for texture
    VkBuffer tbuf = VK_NULL_HANDLE;
    VkDeviceMemory tmem = VK_NULL_HANDLE;
    const VkDeviceSize tb_bytes = 64u * 64u * 4u;
    VkBufferCreateInfo tbci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, tb_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    vkCreateBuffer(dev, &tbci, &tbuf);
    VkMemoryAllocateInfo tmai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, tb_bytes, 0u};
    vkAllocateMemory(dev, &tmai, &tmem);
    vkBindBufferMemory(dev, tbuf, tmem, 0u);
    void* tmap = nullptr;
    vkMapMemory(dev, tmem, 0u, tb_bytes, &tmap);
    build_vk_texture(static_cast<uint32_t*>(tmap), 64u, 64u);
    vkUnmapMemory(dev, tmem);

    VkImage tex_img = VK_NULL_HANDLE;
    VkImageCreateInfo ici_img{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, VK_FORMAT_B8G8R8A8_UNORM, {64u, 64u},
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    vkCreateImage(dev, &ici_img, &tex_img);

    // Descriptor set binding tex_img + frame fence
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 1u};
    vkCreateDescriptorSetLayout(dev, &dslci, &dsl);
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 2u};
    vkCreateDescriptorPool(dev, &dpci, &dpool);
    VkDescriptorSet dset = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, dpool, 1u, &dsl};
    vkAllocateDescriptorSets(dev, &dsai, &dset);
    VkDescriptorImageInfo dii{tex_img};
    VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dset, 0u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii};
    vkUpdateDescriptorSets(dev, 1u, &wds);

    VkFence frame_fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0u};
    vkCreateFence(dev, &fci, &frame_fence);

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0u};
    vkCreateCommandPool(dev, &cpci, &pool);
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, 1u};
    vkAllocateCommandBuffers(dev, &cbai, &cmd);

    // One-time texture upload command buffer
    VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, 0u};
    vkBeginCommandBuffer(cmd, &cbbi);
    VkBufferImageCopy bic{0u, {64u, 64u}};
    vkCmdCopyBufferToImage(cmd, tbuf, tex_img, 1u, &bic);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1u, &cmd};
    vkQueueSubmit(queue, 1u, &sub);

    const float aspect = static_cast<float>(props.screenWidth) / static_cast<float>(props.screenHeight > 0u ? props.screenHeight : 1u);
    const Mat4 proj = make_perspective(55.0f, aspect, 0.1f, 100.0f);
    const VkViewport vp{0.0f, 0.0f, static_cast<float>(props.screenWidth), static_cast<float>(props.screenHeight), 0.0f, 1.0f};
    VkClearValue clears[2]{};
    clears[0].color = {{0.05f, 0.07f, 0.12f, 1.0f}};
    clears[1].depthStencil = {1.0f, 0u};
    const VkDeviceSize vb_off = 0u;

    uint32_t rendered = 0u;
    for (uint32_t f = 0u; f < max_frames; ++f) {
        uint32_t img_idx = 0u;
        vkAcquireNextImageKHR(dev, swapchain, &img_idx);

        const float ang = static_cast<float>(f) * 3.0f + 30.0f;
        const Mat4 mvp_cube = gpu::core::util::mat4_mul(
            proj, gpu::core::util::mat4_mul(make_translate(-1.15f, 0.0f, -5.0f),
                                            gpu::core::util::mat4_mul(make_rot_y(ang), make_rot_x(ang * 0.6f))));
        const Mat4 mvp_tri  = gpu::core::util::mat4_mul(
            proj, gpu::core::util::mat4_mul(make_translate(1.45f, 0.0f, -4.5f),
                                            make_rot_y(-ang * 1.4f)));

        vkBeginCommandBuffer(cmd, &cbbi);
        VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, rp,
                                   {{0, 0}, {props.screenWidth, props.screenHeight}}, 2u, clears};
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdSetViewport(cmd, 0u, 1u, &vp);
        VkRect2D full_sc{{0, 0}, {props.screenWidth, props.screenHeight}};
        vkCmdSetScissor(cmd, 0u, 1u, &full_sc);
        vkCmdBindVertexBuffers(cmd, 0u, 1u, &vbuf, &vb_off);
        vkCmdBindIndexBuffer(cmd, ibuf, 0u, VK_INDEX_TYPE_UINT16);

        // Textured Vulkan cube (indexed draw + descriptor set + live SPIR-V FS)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[0]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0u, 1u, &dset);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0u, 64u, mvp_cube.m);
        vkCmdDrawIndexed(cmd, cube_vcount, 1u, 0u, 0, 0u);

        // Gouraud-shaded Vulkan triangle
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[1]);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0u, 64u, mvp_tri.m);
        vkCmdDraw(cmd, tri_vcount, 1u, cube_vcount, 0u);

        // Scissored alpha-blended accent triangle
        VkRect2D mid_sc{{static_cast<int32_t>(props.screenWidth / 3u), static_cast<int32_t>(props.screenHeight / 3u)},
                        {props.screenWidth / 3u, props.screenHeight / 3u}};
        vkCmdSetScissor(cmd, 0u, 1u, &mid_sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[2]);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0u, 64u, mvp_tri.m);
        vkCmdDraw(cmd, tri_vcount, 1u, cube_vcount, 0u);

        vkCmdEndRenderPass(cmd);
        vkEndCommandBuffer(cmd);

        vkResetFences(dev, 1u, &frame_fence);
        vkQueueSubmit(queue, 1u, &sub, frame_fence);
        vkWaitForFences(dev, 1u, &frame_fence, VK_TRUE, 0xFFFFFFFFFFFFFFFFULL);
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1u, &swapchain, &img_idx};
        vkQueuePresentKHR(queue, &pi);
        ++rendered;
    }

    vkDeviceWaitIdle(dev);
    vkDestroyFence(dev, frame_fence);
    vkDestroyDescriptorPool(dev, dpool);
    vkDestroyDescriptorSetLayout(dev, dsl);
    vkDestroyCommandPool(dev, pool);
    vkDestroyImage(dev, tex_img);
    vkDestroyBuffer(dev, tbuf);
    vkFreeMemory(dev, tmem);
    vkDestroyBuffer(dev, ibuf);
    vkFreeMemory(dev, imem);
    vkDestroyBuffer(dev, vbuf);
    vkFreeMemory(dev, vmem);
    vkDestroyPipeline(dev, pipes[0]);
    vkDestroyPipeline(dev, pipes[1]);
    vkDestroyPipeline(dev, pipes[2]);
    vkDestroyPipelineLayout(dev, layout);
    vkDestroyRenderPass(dev, rp);
    vkDestroyShaderModule(dev, vs_mod);
    vkDestroyShaderModule(dev, fs_tex_mod);
    vkDestroyShaderModule(dev, fs_col_mod);
    vkDestroySwapchainKHR(dev, swapchain);
    vkDestroyDevice(dev);
    vkDestroyInstance(inst);

    {
        char done[96];
        size_t p = usr::append_str(done, 0u, "[vkdemo] done rendered=");
        p = usr::append_uint(done, p, rendered);
        p = usr::append_str(done, p, "\n");
        done[p] = '\0';
        log_str(ring, cons_fd, done);
    }

    close_fd(ring, cons_fd);
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
