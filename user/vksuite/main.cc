// Systematic Vulkan 1.0 API permutation & multi-pixel conformance test suite
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vk/vulkan.h"
#include "core/util/sw_tnl.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

using gpu::core::util::Mat4;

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

struct VkVtx {
    float x, y, z;
    float r, g, b, a;
    float u, v;
};

int g_pass = 0;
int g_fail = 0;
uint32_t g_W = 1024;
uint32_t g_H = 768;
uint32_t g_pitch = 4096;

int iabs_v(int v) { return v < 0 ? -v : v; }

// Read a 4x2 patch directly from /dev/fb0/data (screen top-left origin, BGRA32)
void probe_fb_patch(const char* name, int x, int y, int er, int eg, int eb, int tol = 16) {
    int fd = open("/dev/fb0/data", O_RDONLY);
    if (fd < 0) {
        ++g_fail;
        printf("[FAIL] %-24s open /dev/fb0/data failed\n", name);
        return;
    }
    uint8_t row0[16]{};
    uint8_t row1[16]{};
    const off_t off0 = static_cast<off_t>(y) * static_cast<off_t>(g_pitch) + static_cast<off_t>(x) * 4;
    const off_t off1 = static_cast<off_t>(y + 1) * static_cast<off_t>(g_pitch) + static_cast<off_t>(x) * 4;
    bool r_ok = (lseek(fd, off0, SEEK_SET) == off0 && read(fd, row0, 16) == 16 &&
                 lseek(fd, off1, SEEK_SET) == off1 && read(fd, row1, 16) == 16);
    close(fd);
    if (!r_ok) {
        ++g_fail;
        printf("[FAIL] %-24s read /dev/fb0/data failed\n", name);
        return;
    }
    bool ok = true;
    int bad_i = -1;
    uint8_t br = 0, bg = 0, bb = 0;
    for (int i = 0; i < 8; ++i) {
        const uint8_t* p = (i < 4) ? (row0 + i * 4) : (row1 + (i - 4) * 4);
        // BGRA32 -> (R=p[2], G=p[1], B=p[0])
        if (iabs_v(static_cast<int>(p[2]) - er) > tol ||
            iabs_v(static_cast<int>(p[1]) - eg) > tol ||
            iabs_v(static_cast<int>(p[0]) - eb) > tol) {
            ok = false;
            bad_i = i;
            br = p[2]; bg = p[1]; bb = p[0];
            break;
        }
    }
    if (ok) {
        ++g_pass;
        printf("[PASS] %-24s @(%d,%d) got=(%u,%u,%u) exp=(%d,%d,%d)\n",
               name, x, y, row0[2], row0[1], row0[0], er, eg, eb);
    } else {
        ++g_fail;
        printf("[FAIL] %-24s @(%d,%d) exp=(%d,%d,%d) bad[%d]=(%u,%u,%u) r0=(%u,%u,%u) (%u,%u,%u) (%u,%u,%u) (%u,%u,%u)\n",
               name, x, y, er, eg, eb, bad_i, br, bg, bb,
               row0[2], row0[1], row0[0], row0[6], row0[5], row0[4],
               row0[10], row0[9], row0[8], row0[14], row0[13], row0[12]);
    }
}

void write_all(int fd, const void* data, size_t len) {
    const auto* b = static_cast<const uint8_t*>(data);
    size_t pos = 0;
    while (pos < len) {
        ssize_t r = write(fd, b + pos, len - pos);
        if (r <= 0) break;
        pos += static_cast<size_t>(r);
    }
}

void save_fb_ppm(const char* path, int scale) {
    int fbd = open("/dev/fb0/data", O_RDONLY);
    if (fbd < 0) return;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { close(fbd); return; }
    int ow = static_cast<int>(g_W) / scale;
    int oh = static_cast<int>(g_H) / scale;
    char hdr[64]{};
    int hl = snprintf(hdr, sizeof(hdr), "P6\n%d %d\n255\n", ow, oh);
    if (hl > 0) write_all(fd, hdr, static_cast<size_t>(hl));
    static uint8_t row_bgra[4096 * 4];
    static uint8_t out_buf[32768];
    size_t out_pos = 0;
    for (int oy = 0; oy < oh; ++oy) {
        off_t off = static_cast<off_t>(oy * scale) * static_cast<off_t>(g_pitch);
        lseek(fbd, off, SEEK_SET);
        read(fbd, row_bgra, g_W * 4u);
        size_t rb = static_cast<size_t>(ow) * 3u;
        if (out_pos + rb > sizeof(out_buf)) { write_all(fd, out_buf, out_pos); out_pos = 0; }
        uint8_t* dst = out_buf + out_pos;
        for (int ox = 0; ox < ow; ++ox) {
            int sx = ox * scale;
            dst[ox * 3 + 0] = row_bgra[sx * 4 + 2];
            dst[ox * 3 + 1] = row_bgra[sx * 4 + 1];
            dst[ox * 3 + 2] = row_bgra[sx * 4 + 0];
        }
        out_pos += rb;
    }
    if (out_pos > 0) write_all(fd, out_buf, out_pos);
    close(fd);
    close(fbd);
    printf("[vksuite] saved %dx%d PPM to %s\n", ow, oh, path);
}

// Convert screen pixel coords (top-left origin) to standard Vulkan 1.0 NDC [-1, 1] (Y-down: -1=top, +1=bottom)
float sx_ndc(float x) { return (x / static_cast<float>(g_W)) * 2.0f - 1.0f; }
float sy_ndc(float y) { return (y / static_cast<float>(g_H)) * 2.0f - 1.0f; }

void push_quad(VkVtx* dst, uint32_t& count,
               float x0, float y0, float x1, float y1, float z,
               float r, float g, float b, float a,
               float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f,
               bool cw = false) {
    const float nx0 = sx_ndc(x0), nx1 = sx_ndc(x1);
    const float ny0 = sy_ndc(y0), ny1 = sy_ndc(y1); // y0 top -> larger ny0; y1 bottom -> smaller ny1
    VkVtx tl{nx0, ny0, z, r, g, b, a, u0, v0};
    VkVtx tr{nx1, ny0, z, r, g, b, a, u1, v0};
    VkVtx br{nx1, ny1, z, r, g, b, a, u1, v1};
    VkVtx bl{nx0, ny1, z, r, g, b, a, u0, v1};
    if (!cw) {
        // CCW in NDC (top-left -> bottom-left -> bottom-right)
        dst[count++] = tl; dst[count++] = bl; dst[count++] = br;
        dst[count++] = tl; dst[count++] = br; dst[count++] = tr;
    } else {
        // CW in NDC
        dst[count++] = tl; dst[count++] = br; dst[count++] = bl;
        dst[count++] = tl; dst[count++] = tr; dst[count++] = br;
    }
}

VkPipeline create_pipe(VkDevice dev, VkRenderPass rp, VkPipelineLayout layout,
                       VkShaderModule vs, VkShaderModule fs,
                       VkFlags cull, VkBool32 depth_test, VkBool32 depth_write, VkCompareOp depth_op,
                       VkBool32 blend_en, VkBlendFactor src_b, VkBlendFactor dst_b) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, VK_SHADER_STAGE_VERTEX_BIT, vs, "main"};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main"};

    VkVertexInputBindingDescription bind{0u, sizeof(VkVtx)};
    VkVertexInputAttributeDescription attrs[3] = {
        {0u, 0u, VK_FORMAT_R32G32B32_SFLOAT,    0u},
        {1u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 12u},
        {2u, 0u, VK_FORMAT_R32G32_SFLOAT,       28u},
    };
    VkPipelineVertexInputStateCreateInfo vi{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 1u, &bind, 3u, attrs};
    VkPipelineInputAssemblyStateCreateInfo ia{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineRasterizationStateCreateInfo rs{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, nullptr, cull, VK_FRONT_FACE_COUNTER_CLOCKWISE};
    VkPipelineDepthStencilStateCreateInfo ds{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr, depth_test, depth_write, depth_op};
    VkPipelineColorBlendAttachmentState ba{blend_en, src_b, dst_b, VK_BLEND_OP_ADD, 0xFu};
    VkPipelineColorBlendStateCreateInfo cb{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 1u, &ba};

    VkGraphicsPipelineCreateInfo pci{
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr,
        2u, stages, &vi, &ia, &rs, &ds, layout, rp, &cb};
    VkPipeline pipe = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(dev, 1u, &pci, &pipe) != VK_SUCCESS) return VK_NULL_HANDLE;
    return pipe;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* ppm_path = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) ppm_path = argv[++i];
    }

    VkInstance inst = VK_NULL_HANDLE;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0u, nullptr};
    if (vkCreateInstance(&ici, &inst) != VK_SUCCESS) { printf("[vksuite] vkCreateInstance failed\n"); return 1; }

    uint32_t pd_cnt = 1u;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    if (vkEnumeratePhysicalDevices(inst, &pd_cnt, &phys) != VK_SUCCESS || pd_cnt == 0u) {
        printf("[vksuite] no physical device\n");
        return 1;
    }
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(phys, &props);
    g_W = props.screenWidth ? props.screenWidth : 1024u;
    g_H = props.screenHeight ? props.screenHeight : 768u;
    g_pitch = g_W * 4u;
    printf("[vksuite] device=%s %ux%u hw3d=%u depth=%u\n",
           props.deviceName, g_W, g_H, props.hw3dSupported, props.depthBufferSupported);

    VkDevice dev = VK_NULL_HANDLE;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0u};
    if (vkCreateDevice(phys, &dci, &dev) != VK_SUCCESS) { printf("[vksuite] vkCreateDevice failed\n"); return 1; }
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0u, 0u, &queue);

    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkSwapchainCreateInfoKHR scci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, nullptr,
                                  {g_W, g_H}, VK_FORMAT_B8G8R8A8_UNORM, VK_FALSE};
    if (vkCreateSwapchainKHR(dev, &scci, &sc) != VK_SUCCESS) { printf("[vksuite] swapchain failed\n"); return 1; }

    VkRenderPass rp = VK_NULL_HANDLE;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, VK_FORMAT_B8G8R8A8_UNORM, VK_TRUE};
    vkCreateRenderPass(dev, &rpci, &rp);

    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 1u};
    vkCreatePipelineLayout(dev, &plci, &layout);

    // Shaders
    VkShaderModule vs = VK_NULL_HANDLE, fs_col = VK_NULL_HANDLE, fs_tex = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vsci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, sizeof(kSpirvVert), kSpirvVert};
    VkShaderModuleCreateInfo fcci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, sizeof(kSpirvFragCol), kSpirvFragCol};
    VkShaderModuleCreateInfo ftci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, sizeof(kSpirvFragTex), kSpirvFragTex};
    vkCreateShaderModule(dev, &vsci, &vs);
    vkCreateShaderModule(dev, &fcci, &fs_col);
    vkCreateShaderModule(dev, &ftci, &fs_tex);

    // Pipelines covering major state permutations
    VkPipeline pipe_col        = create_pipe(dev, rp, layout, vs, fs_col, VK_CULL_MODE_NONE, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO);
    VkPipeline pipe_cull_back  = create_pipe(dev, rp, layout, vs, fs_col, VK_CULL_MODE_BACK_BIT, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO);
    VkPipeline pipe_cull_front = create_pipe(dev, rp, layout, vs, fs_col, VK_CULL_MODE_FRONT_BIT, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO);
    VkPipeline pipe_depth_less = create_pipe(dev, rp, layout, vs, fs_col, VK_CULL_MODE_NONE, VK_TRUE, VK_TRUE, VK_COMPARE_OP_LESS, VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO);
    VkPipeline pipe_depth_nowr = create_pipe(dev, rp, layout, vs, fs_col, VK_CULL_MODE_NONE, VK_TRUE, VK_FALSE, VK_COMPARE_OP_LESS, VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO);
    VkPipeline pipe_blend_a    = create_pipe(dev, rp, layout, vs, fs_col, VK_CULL_MODE_NONE, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, VK_TRUE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    VkPipeline pipe_blend_add  = create_pipe(dev, rp, layout, vs, fs_col, VK_CULL_MODE_NONE, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, VK_TRUE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE);
    VkPipeline pipe_blend_m2x  = create_pipe(dev, rp, layout, vs, fs_col, VK_CULL_MODE_NONE, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, VK_TRUE, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_SRC_COLOR);
    VkPipeline pipe_tex        = create_pipe(dev, rp, layout, vs, fs_tex, VK_CULL_MODE_NONE, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO);
    VkPipeline pipe_tex_depth  = create_pipe(dev, rp, layout, vs, fs_tex, VK_CULL_MODE_NONE, VK_TRUE, VK_TRUE, VK_COMPARE_OP_LESS, VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO);

    // Texture (2x2 BGRA32: (0,0)=Red, (1,0)=Green, (0,1)=Blue, (1,1)=White)
    VkBuffer stg_buf = VK_NULL_HANDLE;
    VkDeviceMemory stg_mem = VK_NULL_HANDLE;
    VkBufferCreateInfo sbci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 16u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    vkCreateBuffer(dev, &sbci, &stg_buf);
    VkMemoryAllocateInfo smai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, 16u, 0u};
    vkAllocateMemory(dev, &smai, &stg_mem);
    vkBindBufferMemory(dev, stg_buf, stg_mem, 0u);
    void* smap = nullptr;
    vkMapMemory(dev, stg_mem, 0u, 16u, &smap);
    auto* spx = static_cast<uint32_t*>(smap);
    spx[0] = 0xFFFF0000u; // R (0,0)
    spx[1] = 0xFF00FF00u; // G (1,0)
    spx[2] = 0xFF0000FFu; // B (0,1)
    spx[3] = 0xFFFFFFFFu; // W (1,1)
    vkUnmapMemory(dev, stg_mem);

    VkImage tex_img = VK_NULL_HANDLE;
    VkImageCreateInfo ici2{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, VK_FORMAT_B8G8R8A8_UNORM, {2u, 2u},
                           VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    vkCreateImage(dev, &ici2, &tex_img);

    VkSampler samp_near = VK_NULL_HANDLE, samp_lin = VK_NULL_HANDLE, samp_clamp = VK_NULL_HANDLE;
    VkSamplerCreateInfo sn{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, nullptr, VK_FILTER_NEAREST, VK_FILTER_NEAREST,
                           VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT};
    VkSamplerCreateInfo sl{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, nullptr, VK_FILTER_LINEAR, VK_FILTER_LINEAR,
                           VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkSamplerCreateInfo scmp{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, nullptr, VK_FILTER_NEAREST, VK_FILTER_NEAREST,
                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    vkCreateSampler(dev, &sn, &samp_near);
    vkCreateSampler(dev, &sl, &samp_lin);
    vkCreateSampler(dev, &scmp, &samp_clamp);

    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 1u};
    vkCreateDescriptorSetLayout(dev, &dslci, &dsl);
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 4u};
    vkCreateDescriptorPool(dev, &dpci, &dpool);
    VkDescriptorSetLayout dsls[3] = {dsl, dsl, dsl};
    VkDescriptorSet dsets[3]{};
    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, dpool, 3u, dsls};
    vkAllocateDescriptorSets(dev, &dsai, dsets);
    VkDescriptorImageInfo dii[3] = {{tex_img, samp_near}, {tex_img, samp_lin}, {tex_img, samp_clamp}};
    VkWriteDescriptorSet wds[3] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dsets[0], 0u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii[0]},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dsets[1], 0u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii[1]},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dsets[2], 0u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii[2]},
    };
    vkUpdateDescriptorSets(dev, 3u, wds);

    // Vertex + Index buffers
    static VkVtx verts[256]{};
    uint32_t vc = 0;

    // 0: Gouraud triangle (3 verts, x=20..120, y=20..120)
    const uint32_t v_gouraud = vc;
    verts[vc++] = {sx_ndc(20),  sy_ndc(120), 0.5f, 1, 0, 0, 1, 0, 0};
    verts[vc++] = {sx_ndc(120), sy_ndc(120), 0.5f, 0, 1, 0, 1, 0, 0};
    verts[vc++] = {sx_ndc(70),  sy_ndc(20),  0.5f, 0, 0, 1, 1, 0, 0};

    // 1: Indexed quad (4 verts, x=140..240, y=20..120)
    const uint32_t v_idx = vc;
    verts[vc++] = {sx_ndc(140), sy_ndc(20),  0.5f, 1, 0.5f, 0, 1, 0, 0};
    verts[vc++] = {sx_ndc(140), sy_ndc(120), 0.5f, 1, 0.5f, 0, 1, 0, 0};
    verts[vc++] = {sx_ndc(240), sy_ndc(120), 0.5f, 1, 0.5f, 0, 1, 0, 0};
    verts[vc++] = {sx_ndc(240), sy_ndc(20),  0.5f, 1, 0.5f, 0, 1, 0, 0};

    // 2: Scissor quad (6 verts, x=260..360, y=20..120)
    const uint32_t v_scis = vc;
    push_quad(verts, vc, 260, 20, 360, 120, 0.5f, 0, 1, 1, 1);

    // 3: Cull back (CCW green kept, CW red culled) & Cull front (CW magenta kept, CCW red culled)
    const uint32_t v_cull_b_ok = vc; push_quad(verts, vc, 380, 20, 480, 120, 0.5f, 0, 1, 0, 1, 0, 0, 1, 1, false);
    const uint32_t v_cull_b_no = vc; push_quad(verts, vc, 380, 20, 480, 120, 0.5f, 1, 0, 0, 1, 0, 0, 1, 1, true);
    const uint32_t v_cull_f_ok = vc; push_quad(verts, vc, 500, 20, 600, 120, 0.5f, 1, 0, 1, 1, 0, 0, 1, 1, true);
    const uint32_t v_cull_f_no = vc; push_quad(verts, vc, 500, 20, 600, 120, 0.5f, 1, 0, 0, 1, 0, 0, 1, 1, false);

    // 4: Depth test + depthWriteEnable=false (x=20..120, y=150..250)
    const uint32_t v_z_far   = vc; push_quad(verts, vc, 20, 150, 120, 250, 0.7f, 1, 0, 0, 1);
    const uint32_t v_z_mid   = vc; push_quad(verts, vc, 20, 150, 120, 250, 0.4f, 0, 1, 0, 1);
    const uint32_t v_z_near  = vc; push_quad(verts, vc, 20, 150, 120, 250, 0.2f, 0, 0, 1, 1);
    const uint32_t v_z_mid2  = vc; push_quad(verts, vc, 20, 150, 120, 250, 0.3f, 1, 1, 0, 1);

    // 5: Intersecting depth quads (x=140..300, y=150..250)
    const uint32_t v_xsect_r = vc;
    verts[vc++] = {sx_ndc(140), sy_ndc(150), 0.2f, 1, 0.2f, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(140), sy_ndc(250), 0.2f, 1, 0.2f, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(300), sy_ndc(250), 0.8f, 1, 0.2f, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(140), sy_ndc(150), 0.2f, 1, 0.2f, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(300), sy_ndc(250), 0.8f, 1, 0.2f, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(300), sy_ndc(150), 0.8f, 1, 0.2f, 0.2f, 1, 0, 0};

    const uint32_t v_xsect_g = vc;
    verts[vc++] = {sx_ndc(140), sy_ndc(150), 0.8f, 0.2f, 1, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(140), sy_ndc(250), 0.8f, 0.2f, 1, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(300), sy_ndc(250), 0.2f, 0.2f, 1, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(140), sy_ndc(150), 0.8f, 0.2f, 1, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(300), sy_ndc(250), 0.2f, 0.2f, 1, 0.2f, 1, 0, 0};
    verts[vc++] = {sx_ndc(300), sy_ndc(150), 0.2f, 0.2f, 1, 0.2f, 1, 0, 0};

    // 6: Blend modes (Alpha, Additive, Mul2x) at y=150..250
    const uint32_t v_ba_dst = vc; push_quad(verts, vc, 320, 150, 420, 250, 0.5f, 1, 0, 0, 1);
    const uint32_t v_ba_src = vc; push_quad(verts, vc, 320, 150, 420, 250, 0.5f, 0, 1, 1, 0.5f);
    const uint32_t v_bd_dst = vc; push_quad(verts, vc, 440, 150, 540, 250, 0.5f, 0.4f, 0.2f, 0.0f, 1);
    const uint32_t v_bd_src = vc; push_quad(verts, vc, 440, 150, 540, 250, 0.5f, 0.2f, 0.4f, 0.6f, 1);
    const uint32_t v_bm_dst = vc; push_quad(verts, vc, 560, 150, 660, 250, 0.5f, 0.5f, 0.5f, 0.5f, 1);
    const uint32_t v_bm_src = vc; push_quad(verts, vc, 560, 150, 660, 250, 0.5f, 0.5f, 0.5f, 0.5f, 1);

    // 7: Textured quads (Nearest+Repeat, Clamp, Linear, Modulate) at y=280..380
    const uint32_t v_tex_rep = vc; push_quad(verts, vc, 20,  280, 120, 380, 0.5f, 1, 1, 1, 1, 2.0f, 2.0f, 3.0f, 3.0f);
    const uint32_t v_tex_cmp = vc; push_quad(verts, vc, 140, 280, 240, 380, 0.5f, 1, 1, 1, 1, 0.0f, 0.0f, 2.0f, 2.0f);
    const uint32_t v_tex_lin = vc; push_quad(verts, vc, 260, 280, 360, 380, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f, 0.5f, 0.5f);
    const uint32_t v_tex_mod = vc; push_quad(verts, vc, 380, 280, 480, 380, 0.5f, 0.5f, 0.5f, 0.5f, 1, 0.75f, 0.75f, 0.75f, 0.75f);

    // 8: 3D Perspective textured quad (using push constants MVP) at bottom viewport (20, 420, 460, 280)
    const uint32_t v_persp = vc;
    verts[vc++] = {-2.0f, -1.5f, -2.0f, 1, 1, 1, 1, 0.0f, 0.0f};
    verts[vc++] = {10.0f, -7.5f, -10.0f, 1, 1, 1, 1, 1.0f, 0.0f};
    verts[vc++] = {10.0f,  7.5f, -10.0f, 1, 1, 1, 1, 1.0f, 0.25f};
    verts[vc++] = {-2.0f, -1.5f, -2.0f, 1, 1, 1, 1, 0.0f, 0.0f};
    verts[vc++] = {10.0f,  7.5f, -10.0f, 1, 1, 1, 1, 1.0f, 0.25f};
    verts[vc++] = {-2.0f,  1.5f, -2.0f, 1, 1, 1, 1, 0.0f, 0.25f};

    // Upload VB & IB
    VkBuffer vbuf = VK_NULL_HANDLE, ibuf = VK_NULL_HANDLE;
    VkDeviceMemory vmem = VK_NULL_HANDLE, imem = VK_NULL_HANDLE;
    VkBufferCreateInfo vbci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, sizeof(verts), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
    vkCreateBuffer(dev, &vbci, &vbuf);
    VkMemoryAllocateInfo vmai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, sizeof(verts), 0u};
    vkAllocateMemory(dev, &vmai, &vmem);
    vkBindBufferMemory(dev, vbuf, vmem, 0u);
    void* vmap = nullptr;
    vkMapMemory(dev, vmem, 0u, sizeof(verts), &vmap);
    memcpy(vmap, verts, sizeof(verts));
    vkUnmapMemory(dev, vmem);

    static const uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
    VkBufferCreateInfo ibci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, sizeof(indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    vkCreateBuffer(dev, &ibci, &ibuf);
    VkMemoryAllocateInfo imai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, sizeof(indices), 0u};
    vkAllocateMemory(dev, &imai, &imem);
    vkBindBufferMemory(dev, ibuf, imem, 0u);
    void* imap = nullptr;
    vkMapMemory(dev, imem, 0u, sizeof(indices), &imap);
    memcpy(imap, indices, sizeof(indices));
    vkUnmapMemory(dev, imem);

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0u};
    vkCreateCommandPool(dev, &cpci, &pool);
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, 1u};
    vkAllocateCommandBuffers(dev, &cbai, &cmd);

    VkFence fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0u};
    vkCreateFence(dev, &fci, &fence);

    uint32_t img_idx = 0;
    vkAcquireNextImageKHR(dev, sc, &img_idx);

    VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, 0u};
    vkBeginCommandBuffer(cmd, &cbbi);

    VkBufferImageCopy bic{0u, {2u, 2u}};
    vkCmdCopyBufferToImage(cmd, stg_buf, tex_img, 1u, &bic);

    VkClearValue clears[2]{};
    clears[0].color = {{0.15f, 0.20f, 0.30f, 1.0f}};
    clears[1].depthStencil = {1.0f, 0u};
    VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, rp,
                               {{0, 0}, {g_W, g_H}}, 2u, clears, VK_NULL_HANDLE};
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp_full{0.0f, 0.0f, static_cast<float>(g_W), static_cast<float>(g_H), 0.0f, 1.0f};
    VkRect2D sc_full{{0, 0}, {g_W, g_H}};
    vkCmdSetViewport(cmd, 0u, 1u, &vp_full);
    vkCmdSetScissor(cmd, 0u, 1u, &sc_full);

    Mat4 ident = Mat4::identity();
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0u, 64u, ident.m);
    VkDeviceSize vb_off = 0u;
    vkCmdBindVertexBuffers(cmd, 0u, 1u, &vbuf, &vb_off);
    vkCmdBindIndexBuffer(cmd, ibuf, 0u, VK_INDEX_TYPE_UINT16);

    // Draw Gouraud tri + indexed quad
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_col);
    vkCmdDraw(cmd, 3u, 1u, v_gouraud, 0u);
    vkCmdDrawIndexed(cmd, 6u, 1u, 0u, static_cast<int32_t>(v_idx), 0u);

    // Draw scissored quad
    VkRect2D sc_sub{{280, 40}, {60u, 60u}};
    vkCmdSetScissor(cmd, 0u, 1u, &sc_sub);
    vkCmdDraw(cmd, 6u, 1u, v_scis, 0u);
    vkCmdSetScissor(cmd, 0u, 1u, &sc_full);

    // Culling
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_cull_back);
    vkCmdDraw(cmd, 6u, 1u, v_cull_b_ok, 0u);
    vkCmdDraw(cmd, 6u, 1u, v_cull_b_no, 0u);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_cull_front);
    vkCmdDraw(cmd, 6u, 1u, v_cull_f_ok, 0u);
    vkCmdDraw(cmd, 6u, 1u, v_cull_f_no, 0u);

    // Depth test + depthWriteEnable=false + intersecting quads
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_depth_less);
    vkCmdDraw(cmd, 6u, 1u, v_z_far, 0u);
    vkCmdDraw(cmd, 6u, 1u, v_z_mid, 0u);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_depth_nowr);
    vkCmdDraw(cmd, 6u, 1u, v_z_near, 0u);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_depth_less);
    vkCmdDraw(cmd, 6u, 1u, v_z_mid2, 0u);
    vkCmdDraw(cmd, 6u, 1u, v_xsect_r, 0u);
    vkCmdDraw(cmd, 6u, 1u, v_xsect_g, 0u);

    // Blend modes (Alpha, Additive, Mul2x)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_col);
    vkCmdDraw(cmd, 6u, 1u, v_ba_dst, 0u);
    vkCmdDraw(cmd, 6u, 1u, v_bd_dst, 0u);
    vkCmdDraw(cmd, 6u, 1u, v_bm_dst, 0u);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_blend_a);
    vkCmdDraw(cmd, 6u, 1u, v_ba_src, 0u);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_blend_add);
    vkCmdDraw(cmd, 6u, 1u, v_bd_src, 0u);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_blend_m2x);
    vkCmdDraw(cmd, 6u, 1u, v_bm_src, 0u);

    // Textured quads
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_tex);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0u, 1u, &dsets[0]);
    vkCmdDraw(cmd, 6u, 1u, v_tex_rep, 0u);
    vkCmdDraw(cmd, 6u, 1u, v_tex_mod, 0u);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0u, 1u, &dsets[2]);
    vkCmdDraw(cmd, 6u, 1u, v_tex_cmp, 0u);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0u, 1u, &dsets[1]);
    vkCmdDraw(cmd, 6u, 1u, v_tex_lin, 0u);

    // 3D Perspective textured quad (push-constant frustum MVP!)
    VkViewport vp_3d{20.0f, 420.0f, 460.0f, 280.0f, 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0u, 1u, &vp_3d);
    // Standard Vulkan 1.0 frustum(-1, 1, -1, 1, near=1, far=20) with Y-down & Z in [0, 1]
    Mat4 proj{};
    proj.m[0]  = 1.0f;
    proj.m[5]  = -1.0f;
    proj.m[10] = -20.0f / (20.0f - 1.0f);
    proj.m[11] = -1.0f;
    proj.m[14] = -(20.0f * 1.0f) / (20.0f - 1.0f);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0u, 64u, proj.m);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_tex_depth);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0u, 1u, &dsets[2]);
    vkCmdDraw(cmd, 6u, 1u, v_persp, 0u);

    // 20. Vulkan Stencil write + test (ref=1 in 520..620, 420..520; green pass over 500..640, 400..540)
    vkCmdSetViewport(cmd, 0u, 1u, &vp_full);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0u, 64u, ident.m);
    VkPipeline pipe_st_wr = VK_NULL_HANDLE, pipe_st_eq = VK_NULL_HANDLE;
    {
        VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, VK_SHADER_STAGE_VERTEX_BIT, vs, "main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, VK_SHADER_STAGE_FRAGMENT_BIT, fs_col, "main"},
        };
        VkVertexInputBindingDescription bind{0u, sizeof(VkVtx)};
        VkVertexInputAttributeDescription attrs[3] = {
            {0u, 0u, VK_FORMAT_R32G32B32_SFLOAT,    0u},
            {1u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 12u},
            {2u, 0u, VK_FORMAT_R32G32_SFLOAT,       28u},
        };
        VkPipelineVertexInputStateCreateInfo vi{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 1u, &bind, 3u, attrs};
        VkPipelineInputAssemblyStateCreateInfo ia{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineRasterizationStateCreateInfo rs{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, nullptr, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE};
        VkPipelineDepthStencilStateCreateInfo ds_wr{
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS};
        ds_wr.stencilTestEnable = VK_TRUE;
        ds_wr.front = {VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS, 0xFFu, 0xFFu, 1u};
        ds_wr.back  = ds_wr.front;
        VkPipelineColorBlendAttachmentState ba_none{VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 0u};
        VkPipelineColorBlendStateCreateInfo cb_none{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 1u, &ba_none};
        VkGraphicsPipelineCreateInfo gp_wr{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr, 2u, stages,
                                           &vi, &ia, &rs, &ds_wr, layout, rp, &cb_none};
        vkCreateGraphicsPipelines(dev, 1u, &gp_wr, &pipe_st_wr);

        VkPipelineDepthStencilStateCreateInfo ds_eq = ds_wr;
        ds_eq.front = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_EQUAL, 0xFFu, 0x00u, 1u};
        ds_eq.back  = ds_eq.front;
        VkPipelineColorBlendAttachmentState ba_all{VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 0xFu};
        VkPipelineColorBlendStateCreateInfo cb_all{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 1u, &ba_all};
        VkGraphicsPipelineCreateInfo gp_eq{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, nullptr, 2u, stages,
                                           &vi, &ia, &rs, &ds_eq, layout, rp, &cb_all};
        vkCreateGraphicsPipelines(dev, 1u, &gp_eq, &pipe_st_eq);
    }
    VkVtx st_verts[18]{};
    uint32_t st_vc = 0u;
    push_quad(st_verts, st_vc, 520, 420, 620, 520, 0.5f, 1, 1, 1, 1); // 0..5: mask
    push_quad(st_verts, st_vc, 500, 400, 640, 540, 0.5f, 0, 1, 0, 1); // 6..11: green test
    push_quad(st_verts, st_vc, 660, 420, 740, 500, 0.5f, 1.0f, 160.0f / 255.0f, 0.0f, 1.0f); // 12..17: copy-buf quad

    VkBuffer st_src = VK_NULL_HANDLE, st_dst = VK_NULL_HANDLE;
    VkDeviceMemory st_src_m = VK_NULL_HANDLE, st_dst_m = VK_NULL_HANDLE;
    VkBufferCreateInfo sb_ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, sizeof(st_verts),
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
    VkBufferCreateInfo db_ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, sizeof(st_verts),
                             VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
    vkCreateBuffer(dev, &sb_ci, &st_src);
    vkCreateBuffer(dev, &db_ci, &st_dst);
    VkMemoryAllocateInfo sm_ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, sizeof(st_verts), 0u};
    vkAllocateMemory(dev, &sm_ai, &st_src_m);
    vkAllocateMemory(dev, &sm_ai, &st_dst_m);
    vkBindBufferMemory(dev, st_src, st_src_m, 0u);
    vkBindBufferMemory(dev, st_dst, st_dst_m, 0u);
    void* st_map = nullptr;
    vkMapMemory(dev, st_src_m, 0u, sizeof(st_verts), &st_map);
    memcpy(st_map, st_verts, sizeof(st_verts));
    vkUnmapMemory(dev, st_src_m);

    VkBufferCopy bcopy{0u, 0u, sizeof(st_verts)};
    vkCmdCopyBuffer(cmd, st_src, st_dst, 1u, &bcopy);
    vkCmdBindVertexBuffers(cmd, 0u, 1u, &st_dst, &vb_off);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_st_wr);
    vkCmdDraw(cmd, 6u, 1u, 0u, 0u);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_st_eq);
    vkCmdDraw(cmd, 6u, 1u, 6u, 0u);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_col);
    vkCmdDraw(cmd, 6u, 1u, 12u, 0u);

    vkCmdEndRenderPass(cmd);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1u, &cmd};
    vkQueueSubmit(queue, 1u, &si, fence);
    vkWaitForFences(dev, 1u, &fence, VK_TRUE, 1000000000ULL);
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1u, &sc, &img_idx};
    vkQueuePresentKHR(queue, &pi);
    vkDeviceWaitIdle(dev);

    // Multi-pixel readback assertions via /dev/fb0/data (screen top-left origin)
    probe_fb_patch("vk_clear_color",       4,   4,  38,  51,  76);
    probe_fb_patch("vk_gouraud_tri",      68,  86,  85,  85,  85, 22);
    probe_fb_patch("vk_draw_indexed",    188,  68, 255, 128,   0);
    probe_fb_patch("vk_scissor_in",      308,  68,   0, 255, 255);
    probe_fb_patch("vk_scissor_out",     264,  24,  38,  51,  76);
    probe_fb_patch("vk_cull_back",       428,  68,   0, 255,   0);
    probe_fb_patch("vk_cull_front",      548,  68, 255,   0, 255);
    probe_fb_patch("vk_depth_nowrite",    68, 198, 255, 255,   0);
    probe_fb_patch("vk_depth_xsect_l",   170, 198, 255,  51,  51);
    probe_fb_patch("vk_depth_xsect_r",   260, 198,  51, 255,  51);
    probe_fb_patch("vk_blend_alpha",     368, 198, 128, 128, 128);
    probe_fb_patch("vk_blend_additive",  488, 198, 153, 153, 153);
    probe_fb_patch("vk_blend_mul2x",     608, 198, 128, 128, 128);
    probe_fb_patch("vk_tex_repeat_tl",    40, 300, 255,   0,   0);
    probe_fb_patch("vk_tex_repeat_br",   100, 360, 255, 255, 255);
    probe_fb_patch("vk_tex_clamp_br",    220, 360, 255, 255, 255);
    probe_fb_patch("vk_tex_linear_mid",  308, 328, 128, 128, 128, 24);
    probe_fb_patch("vk_tex_modulate",    428, 328, 128, 128, 128);
    probe_fb_patch("vk_persp_uv_corr",   296, 558, 255,   0,   0);
    probe_fb_patch("vk_stencil_in",      560, 470,   0, 255,   0);
    probe_fb_patch("vk_stencil_out",     506, 406,  38,  51,  76);
    probe_fb_patch("vk_copy_buf",        700, 460, 255, 160,   0);

    if (ppm_path) save_fb_ppm(ppm_path, 2);

    printf("[vksuite] SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    vkDestroyDevice(dev);
    vkDestroyInstance(inst);
    return g_fail == 0 ? 0 : 1;
}
