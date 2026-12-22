// Host simulator test for VIA Chrome9 HD (VX900) display, 2D ring/GART/FE33, PS ISA, and 3D pipeline
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/shader/ir.h"
#include "drivers/via-chrome9/chrome9_internal.h"

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void  free(void* p)    { ::free(p); }
}
namespace i2c {
void udelay(uint32_t) {}
}

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

uint8_t g_mmio[0x10000];
uint8_t g_vram[16u * 1024u * 1024u];
alignas(4096) uint8_t g_dma[fb::chrome9::kDmaPoolBytes];

} // namespace

int main() {
    using namespace fb::chrome9;

    memset(g_mmio, 0, sizeof(g_mmio));
    memset(g_vram, 0, sizeof(g_vram));
    memset(g_dma, 0, sizeof(g_dma));

    Chrome9Dev& d = g_chrome9;
    d = Chrome9Dev{};
    d.mmio       = reinterpret_cast<uintptr_t>(g_mmio);
    d.vram       = reinterpret_cast<uintptr_t>(g_vram);
    d.vram_size  = sizeof(g_vram);
    d.sim_mode   = true;
    d.base.pixels     = reinterpret_cast<volatile uint32_t*>(g_vram);
    d.base.vram_bytes = 12u * 1024u * 1024u;
    d.scratch_vram    = 12u * 1024u * 1024u;
    d.cursor_vram[0]  = d.scratch_vram + 65536u;
    d.cursor_vram[1]  = d.cursor_vram[0] + kCursorBytes;
    d.gart_vram       = sizeof(g_vram) - kGartSize;

    d.ring_cpu   = reinterpret_cast<uint32_t*>(g_dma);
    d.ring_pa    = 0x02000000u;
    d.scratch_pa = d.ring_pa + kRingBytes;
    d.fence_cpu  = reinterpret_cast<volatile uint32_t*>(g_dma + kRingBytes + kPageBytes);
    d.fence_pa   = d.ring_pa + kRingBytes + kPageBytes;

    // 1. Display modesetting & VX900 IGA1 timing check (1024x768@60Hz)
    check(hw_set_mode(&d.base, 1024u, 768u, 32u), "set_mode 1024x768x32");
    check(d.base.width == 1024u && d.base.height == 768u && d.base.pitch == 4096u, "fb dimensions");
    check(hw_set_scanout(&d.base, 0x00100000u, true), "set_scanout 1 MiB");
    check((r32(d.mmio, kRegIga1Base) & kIga1BaseAddrMask) == (0x00100000u >> 1), "IGA1 base reg");

    // 2. Hardware cursor in SL memory
    uint32_t cur_img[64 * 64];
    for (uint32_t i = 0; i < 64u * 64u; ++i) cur_img[i] = 0xFF112233u;
    check(hw_cursor_set(&d.base, cur_img, 2u, 3u), "cursor_set 64x64");
    check(hw_cursor_move(&d.base, 100, 80, true), "cursor_move");
    check(d.cursor_visible && r32(d.mmio, kRegCursorControl) == kCursorVisible, "cursor visible");
    check(r32(d.mmio, kRegCursorPos) == ((98u << 16) | 77u), "cursor position with hotspot");

    // 3. Engine init (PCIe GART + prime command ring)
    check(engine_init(d), "engine_init GART + ring");
    const auto* gart = reinterpret_cast<const uint32_t*>(g_vram + d.gart_vram);
    check(gart[0] == (d.ring_pa >> 12), "GART entry 0 points to ring page 0");
    check(gart[kRingPages] == (d.scratch_pa >> 12), "GART unused entry points to scratch page");
    check(d.ring_cpu[0] == 0xFE020420u, "prime ring H2 header");

    // 4. 2D fill, copy, vram clear, and FE33 fence
    check(hw_fill_rect(&d.base, 0u, 1024u, 10u, 20u, 100u, 50u, 0xFF336699u), "2D hw_fill_rect");
    check(hw_blit_2d(&d.base, 0u, 0u, 1024u, 20u, 30u, 10u, 20u, 100u, 50u), "2D overlapping hw_blit_2d");
    check(hw_vram_clear(&d.base, 0x00200000u, 8192u), "2D hw_vram_clear");
    const uint64_t fseq = hw_fence(&d.base);
    check(fseq != 0u && hw_fence_passed(&d.base, fseq), "FE33 fence emit + poll");

    // 5. Pixel Shader ISA compiler (fixed-function + IR shader)
    PsProgram ps0{}, ps1{}, ps2{};
    check(ps_build_fixed(0u, nullptr, nullptr, ps0) && ps0.alu_count == 1u && ps0.tau_count == 0u,
          "PS fixed untextured");
    check(ps_build_fixed(1u, nullptr, nullptr, ps1) && ps1.alu_count == 1u && ps1.tau_count == 1u,
          "PS fixed 1-tex modulate");
    check(ps_build_fixed(2u, nullptr, nullptr, ps2) && ps2.alu_count == 2u && ps2.tau_count == 2u,
          "PS fixed 2-tex multitex");

    // Compile a custom IR fragment shader: oC0 = tex(s0, v0) * imm0
    gpu::shader::Module mod{};
    mod.stage = gpu::shader::Stage::kFragment;
    gpu::shader::Io in0{};
    in0.sem = gpu::shader::Sem::kTexCoord;
    in0.index = 0u;
    mod.inputs.push(in0);
    gpu::shader::Io out0{};
    out0.sem = gpu::shader::Sem::kColor;
    out0.index = 0u;
    mod.outputs.push(out0);
    mod.imm.push(0x3F000000u); mod.imm.push(0x3F000000u);
    mod.imm.push(0x3F000000u); mod.imm.push(0x3F800000u);

    gpu::shader::Inst t0{};
    t0.op = gpu::shader::Op::kTex;
    t0.unit = 0u;
    t0.dst = {gpu::shader::File::kTemp, 0xFu, false, 0u, 0u, gpu::shader::kNoRel};
    t0.src[0] = {gpu::shader::File::kInput, gpu::shader::kSwzId, false, false, 0u, 0u, 0u, gpu::shader::kNoRel};
    mod.code.push(t0);

    gpu::shader::Inst m0{};
    m0.op = gpu::shader::Op::kMul;
    m0.dst = {gpu::shader::File::kOutput, 0xFu, true, 0u, 0u, gpu::shader::kNoRel};
    m0.src[0] = {gpu::shader::File::kTemp, gpu::shader::kSwzId, false, false, 0u, 0u, 0u, gpu::shader::kNoRel};
    m0.src[1] = {gpu::shader::File::kImm, gpu::shader::kSwzId, false, false, 0u, 0u, 0u, gpu::shader::kNoRel};
    mod.code.push(m0);

    gpu::pipe::Shader* sh = pipe_shader_create(&d.base, mod);
    check(sh != nullptr, "IR fragment shader compiled to Chrome9 PS ISA");

    // 6. 3D pipeline caps, clear, and draw_tris (custom PS + depth + blend + tex0)
    abi::PipeCaps caps{};
    pipe_caps(&d.base, caps);
    check(caps.level == static_cast<uint32_t>(abi::PipeLevel::kSm2) && caps.max_fs_units == 4u, "pipe_caps SM2");

    gpu::pipe::State st{};
    st.ncolor = 1u;
    st.color[0].mem.vram = 0x00100000u;
    st.color[0].width    = 256u;
    st.color[0].height   = 256u;
    st.color[0].pitch    = 1024u;
    st.color[0].fmt      = abi::PipeFmt::kB8G8R8A8Unorm;
    st.zs.mem.vram       = 0x00300000u;
    st.zs.width          = 256u;
    st.zs.height         = 256u;
    st.zs.pitch          = 1024u;
    st.zs.fmt            = abi::PipeFmt::kZ24UnormS8Uint;
    st.ds.depth_test     = true;
    st.ds.depth_write    = true;
    st.ds.depth_func     = abi::PipeCompare::kLess;
    st.blend[0].enable   = true;
    st.blend[0].src_rgb  = abi::PipeBlendFactor::kSrcAlpha;
    st.blend[0].dst_rgb  = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    st.blend[0].color_mask = 0xFu;
    st.fs                = sh;
    st.tex[1][0].tex.mem.vram = 0x00500000u;
    st.tex[1][0].tex.width    = 64u;
    st.tex[1][0].tex.height   = 64u;
    st.tex[1][0].tex.fmt      = abi::PipeFmt::kB8G8R8A8Unorm;

    gpu::pipe::Clear clr{};
    clr.mask = abi::kPipeClearColor | abi::kPipeClearDepth;
    clr.color[0] = 0.1f; clr.color[1] = 0.2f; clr.color[2] = 0.3f; clr.color[3] = 1.0f;
    clr.depth = 1.0f;
    check(pipe_clear(&d.base, st, clr), "pipe_clear color+depth");

    struct PackedVtx {
        fb::tnl::Vertex v;
        float tc[4];
    };
    PackedVtx pv[3]{};
    pv[0].v = {10.0f, 10.0f, 0.5f, 1.0f, 0xFFFF0000u, 0u}; pv[0].tc[0] = 0.0f; pv[0].tc[1] = 0.0f;
    pv[1].v = {90.0f, 10.0f, 0.5f, 1.0f, 0xFF00FF00u, 0u}; pv[1].tc[0] = 1.0f; pv[1].tc[1] = 0.0f;
    pv[2].v = {50.0f, 90.0f, 0.5f, 1.0f, 0xFF0000FFu, 0u}; pv[2].tc[0] = 0.5f; pv[2].tc[1] = 1.0f;

    fb::tnl::Batch batch{};
    batch.data   = reinterpret_cast<const float*>(pv);
    batch.stride = sizeof(PackedVtx) / sizeof(float);
    batch.verts  = 3u;
    batch.units  = 1u;

    check(draw_tris(&d.base, st, batch), "3D draw_tris with custom PS + depth + blend + tex0");
    pipe_shader_destroy(&d.base, sh);

    if (g_failures == 0) {
        printf("PASS: via-chrome9 host simulator test\n");
        return 0;
    }
    fprintf(stderr, "FAILED: %d checks\n", g_failures);
    return 1;
}
