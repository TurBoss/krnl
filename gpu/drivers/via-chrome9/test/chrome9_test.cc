// Host simulator test for VIA Chrome9 HD (VX900) full feature parity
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
    d.irq_claimed = true;
    d.base.pixels     = reinterpret_cast<volatile uint32_t*>(g_vram);
    d.base.vram_bytes = 12u * 1024u * 1024u;
    d.scratch_vram       = 12u * 1024u * 1024u;
    d.depth_only_rt_vram = d.scratch_vram + 65536u;
    d.cursor_vram[0]     = d.depth_only_rt_vram + 65536u;
    d.cursor_vram[1]     = d.cursor_vram[0] + kCursorBytes;
    d.query_vram         = sizeof(g_vram) - kGartSize - kPageBytes;
    d.gart_vram          = sizeof(g_vram) - kGartSize;

    d.ring_cpu   = reinterpret_cast<uint32_t*>(g_dma);
    d.ring_pa    = 0x02000000u;
    d.scratch_pa = d.ring_pa + kRingBytes;
    d.fence_cpu  = reinterpret_cast<volatile uint32_t*>(g_dma + kRingBytes + kPageBytes);
    d.fence_pa   = d.ring_pa + kRingBytes + kPageBytes;

    // 1. Display modesetting, scanout & SL hardware cursor
    check(hw_set_mode(&d.base, 1024u, 768u, 32u), "set_mode 1024x768x32");
    check(hw_set_scanout(&d.base, 0x00100000u, true), "set_scanout 1 MiB");
    uint32_t cur_img[64 * 64];
    for (uint32_t i = 0; i < 64u * 64u; ++i) cur_img[i] = 0xFF112233u;
    check(hw_cursor_set(&d.base, cur_img, 2u, 3u), "cursor_set 64x64");
    check(hw_cursor_move(&d.base, 100, 80, true), "cursor_move");

    // 2. Engine init, SR4E 2D reset, 2D fill/blit/clear, FE33 IRQ fence
    engine_reset_2d(d);
    check(engine_init(d), "engine_init GART + ring + IRQ");
    check((r32(d.mmio, kRegDisplayStatus) & kIrqGlobalGate) != 0u, "IRQ global gate armed");
    check(hw_fill_rect(&d.base, 0u, 1024u, 10u, 20u, 100u, 50u, 0xFF336699u), "2D hw_fill_rect");
    check(hw_blit_2d(&d.base, 0u, 0u, 1024u, 20u, 30u, 10u, 20u, 100u, 50u), "2D overlapping hw_blit_2d");
    check(hw_vram_clear(&d.base, 0x00200000u, 8192u), "2D hw_vram_clear");
    const uint64_t fseq = hw_fence(&d.base);
    check(fseq != 0u && hw_fence_passed(&d.base, fseq), "FE33 IRQ fence");

    // 3. PS compiler: FragCoord + 2-varying read-port split + Txb + MRT oC0/oC1
    gpu::shader::Module fs_mod{};
    fs_mod.stage = gpu::shader::Stage::kFragment;
    gpu::shader::Io fi0{}; fi0.sem = gpu::shader::Sem::kTexCoord; fi0.index = 0u;
    gpu::shader::Io fi1{}; fi1.sem = gpu::shader::Sem::kTexCoord; fi1.index = 1u;
    gpu::shader::Io fpos{}; fpos.sem = gpu::shader::Sem::kFragCoord; fpos.index = 0u;
    fs_mod.inputs.push(fi0); fs_mod.inputs.push(fi1); fs_mod.inputs.push(fpos);
    gpu::shader::Io fo0{}; fo0.sem = gpu::shader::Sem::kColor; fo0.index = 0u;
    gpu::shader::Io fo1{}; fo1.sem = gpu::shader::Sem::kColor; fo1.index = 1u;
    fs_mod.outputs.push(fo0); fs_mod.outputs.push(fo1);

    gpu::shader::Inst f_txb{};
    f_txb.op = gpu::shader::Op::kTxb; f_txb.unit = 0u;
    f_txb.dst = {gpu::shader::File::kTemp, 0xFu, false, 0u, 0u, gpu::shader::kNoRel};
    f_txb.src[0] = {gpu::shader::File::kInput, gpu::shader::kSwzId, false, false, 0u, 0u, 0u, gpu::shader::kNoRel};
    fs_mod.code.push(f_txb);

    // Multi-varying read (v0 + v1) triggers automatic read-port splitting
    gpu::shader::Inst f_add{};
    f_add.op = gpu::shader::Op::kAdd;
    f_add.dst = {gpu::shader::File::kTemp, 0xFu, false, 0u, 1u, gpu::shader::kNoRel};
    f_add.src[0] = {gpu::shader::File::kInput, gpu::shader::kSwzId, false, false, 0u, 0u, 0u, gpu::shader::kNoRel};
    f_add.src[1] = {gpu::shader::File::kInput, gpu::shader::kSwzId, false, false, 0u, 0u, 1u, gpu::shader::kNoRel};
    fs_mod.code.push(f_add);

    gpu::shader::Inst f_out0{};
    f_out0.op = gpu::shader::Op::kMul;
    f_out0.dst = {gpu::shader::File::kOutput, 0xFu, true, 0u, 0u, gpu::shader::kNoRel};
    f_out0.src[0] = {gpu::shader::File::kTemp, gpu::shader::kSwzId, false, false, 0u, 0u, 0u, gpu::shader::kNoRel};
    f_out0.src[1] = {gpu::shader::File::kTemp, gpu::shader::kSwzId, false, false, 0u, 0u, 1u, gpu::shader::kNoRel};
    fs_mod.code.push(f_out0);

    gpu::shader::Inst f_out1{};
    f_out1.op = gpu::shader::Op::kMov;
    f_out1.dst = {gpu::shader::File::kOutput, 0xFu, true, 0u, 1u, gpu::shader::kNoRel};
    f_out1.src[0] = {gpu::shader::File::kInput, gpu::shader::kSwzId, false, false, 0u, 0u, 2u, gpu::shader::kNoRel};
    fs_mod.code.push(f_out1);

    gpu::pipe::Shader* fsh = pipe_shader_create(&d.base, fs_mod);
    check(fsh != nullptr, "PS FragCoord + Txb + read-port split + MRT compile");
    const auto* c_fsh = reinterpret_cast<const Chrome9Shader*>(fsh);
    check(c_fsh->ps.position_used && c_fsh->ps.color_outputs == 2u, "PS position_used & 2 MRT outputs");

    // 4. VS ISA compiler: transform pos + varying + clip plane + point size
    gpu::shader::Module vs_mod{};
    vs_mod.stage = gpu::shader::Stage::kVertex;
    gpu::shader::Io vi0{}; vi0.sem = gpu::shader::Sem::kPosition; vi0.index = 0u;
    gpu::shader::Io vi1{}; vi1.sem = gpu::shader::Sem::kTexCoord; vi1.index = 1u;
    vs_mod.inputs.push(vi0); vs_mod.inputs.push(vi1);
    gpu::shader::Io vo0{}; vo0.sem = gpu::shader::Sem::kPosition; vo0.index = 0u;
    gpu::shader::Io vo1{}; vo1.sem = gpu::shader::Sem::kTexCoord; vo1.index = 0u;
    gpu::shader::Io vo2{}; vo2.sem = gpu::shader::Sem::kClipDist; vo2.index = 0u;
    vs_mod.outputs.push(vo0); vs_mod.outputs.push(vo1); vs_mod.outputs.push(vo2);

    gpu::shader::Inst v_pos{};
    v_pos.op = gpu::shader::Op::kMov;
    v_pos.dst = {gpu::shader::File::kOutput, 0xFu, false, 0u, 0u, gpu::shader::kNoRel};
    v_pos.src[0] = {gpu::shader::File::kInput, gpu::shader::kSwzId, false, false, 0u, 0u, 0u, gpu::shader::kNoRel};
    vs_mod.code.push(v_pos);

    gpu::shader::Inst v_tc{};
    v_tc.op = gpu::shader::Op::kMov;
    v_tc.dst = {gpu::shader::File::kOutput, 0xFu, false, 0u, 1u, gpu::shader::kNoRel};
    v_tc.src[0] = {gpu::shader::File::kInput, gpu::shader::kSwzId, false, false, 0u, 0u, 1u, gpu::shader::kNoRel};
    vs_mod.code.push(v_tc);

    gpu::shader::Inst v_clip{};
    v_clip.op = gpu::shader::Op::kMov;
    v_clip.dst = {gpu::shader::File::kOutput, 0x1u, false, 0u, 2u, gpu::shader::kNoRel};
    v_clip.src[0] = {gpu::shader::File::kInput, gpu::shader::kSwzId, false, false, 0u, 0u, 0u, gpu::shader::kNoRel};
    vs_mod.code.push(v_clip);

    gpu::pipe::Shader* vsh = pipe_shader_create(&d.base, vs_mod);
    check(vsh != nullptr, "VS ISA compile with clip distance");
    const auto* c_vsh = reinterpret_cast<const Chrome9Shader*>(vsh);
    check(c_vsh->vs.record_count >= 8u && c_vsh->vs.clip_mask == 1u, "VS finalizer + clip_mask");

    // 5. Caps, Fast-Z clear, MRT + Cube + Aniso + Border + HW TCL pipe_draw + Occlusion Query
    abi::PipeCaps caps{};
    pipe_caps(&d.base, caps);
    check((caps.features & abi::kPipeFeatVertexHw) != 0u && caps.max_targets == 4u &&
          caps.max_aniso == 16u && caps.samples_bits == 32u, "pipe_caps full HW parity");

    gpu::pipe::State st{};
    st.ncolor = 2u;
    st.color[0].mem.vram = 0x00100000u; st.color[0].width = 256u; st.color[0].height = 256u;
    st.color[0].pitch = 1024u; st.color[0].fmt = abi::PipeFmt::kB8G8R8A8Unorm;
    st.color[1].mem.vram = 0x00200000u; st.color[1].width = 256u; st.color[1].height = 256u;
    st.color[1].pitch = 1024u; st.color[1].fmt = abi::PipeFmt::kR32Float;
    st.zs.mem.vram = 0x00300000u; st.zs.width = 256u; st.zs.height = 256u;
    st.zs.pitch = 1024u; st.zs.fmt = abi::PipeFmt::kZ24UnormS8Uint;
    st.vp = {0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f};
    st.ds.depth_test = true; st.ds.depth_write = true; st.ds.depth_func = abi::PipeCompare::kLess;
    st.vs = vsh; st.fs = fsh;

    // Cube map with anisotropy 8x and clamp-to-border color
    st.tex[1][0].tex.mem.vram = 0x00500000u;
    st.tex[1][0].tex.target = abi::PipeTexTarget::kCube;
    st.tex[1][0].tex.width = 64u; st.tex[1][0].tex.height = 64u; st.tex[1][0].tex.levels = 4u;
    st.tex[1][0].tex.fmt = abi::PipeFmt::kB8G8R8A8Unorm;
    st.tex[1][0].samp.max_aniso = 8u;
    st.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToBorder;
    st.tex[1][0].samp.border[0] = 1.0f; st.tex[1][0].samp.border[3] = 1.0f;

    gpu::pipe::Clear clr{};
    clr.mask = abi::kPipeClearColor | abi::kPipeClearDepth;
    clr.depth = 1.0f;
    check(pipe_clear(&d.base, st, clr), "pipe_clear MRT + Fast-Z arm");
    check(d.fast_z_armed, "Fast-Z armed after D24S8 clear to 1.0");

    // Populate vertex buffer in VRAM (4 vertices for a triangle strip)
    constexpr uint32_t kVbOff = 0x00400000u;
    auto* vb = reinterpret_cast<float*>(g_vram + kVbOff);
    for (uint32_t i = 0; i < 4u; ++i) {
        vb[i * 6u + 0u] = (i & 1u) ? 0.5f : -0.5f;
        vb[i * 6u + 1u] = (i & 2u) ? 0.5f : -0.5f;
        vb[i * 6u + 2u] = 0.5f;
        vb[i * 6u + 3u] = 1.0f;
        vb[i * 6u + 4u] = (i & 1u) ? 1.0f : 0.0f;
        vb[i * 6u + 5u] = (i & 2u) ? 1.0f : 0.0f;
    }
    st.vb[0].mem = {kVbOff, 4u * 24u}; st.vb[0].stride = 24u;
    st.nattrib = 2u;
    st.attrib[0] = {0u, 0u, abi::PipeFmt::kR32G32B32A32Float, 0u};
    st.attrib[1] = {1u, 0u, abi::PipeFmt::kR32G32Float, 16u};

    // Occlusion query around HW TCL triangle strip draw
    gpu::pipe::Query* q = pipe_query_create(&d.base, abi::PipeQueryType::kSamplesPassed, 0u);
    check(q != nullptr, "pipe_query_create");
    check(pipe_query_begin(&d.base, q), "pipe_query_begin");
    st.count_samples = true;

    gpu::pipe::Draw dr{};
    dr.prim = abi::PipePrim::kTriangleStrip;
    dr.count = 4u;
    check(pipe_draw_supported(&d.base, st, dr), "HW TCL pipe_draw_supported");
    check(pipe_draw(&d.base, st, dr), "HW TCL pipe_draw strip + MRT + Cube + Query");

    // Simulate GPU writing 42 passing samples to the SL query slot
    *reinterpret_cast<uint32_t*>(g_vram + d.query_vram) = 42u;
    check(pipe_query_end(&d.base, q), "pipe_query_end");
    uint64_t qval = 0u;
    check(pipe_query_result(&d.base, q, true, qval) == fb::QueryState::kReady && qval == 42u,
          "pipe_query_result == 42");
    pipe_query_destroy(&d.base, q);

    // 6. Depth-only pass (ncolor == 0)
    st.ncolor = 0u; st.color[0].fmt = abi::PipeFmt::kNone; st.count_samples = false;
    check(pipe_draw(&d.base, st, dr), "HW TCL depth-only pass");

    pipe_shader_destroy(&d.base, vsh);
    pipe_shader_destroy(&d.base, fsh);

    if (g_failures == 0) {
        printf("PASS: via-chrome9 full feature parity host simulator test\n");
        return 0;
    }
    fprintf(stderr, "FAILED: %d checks\n", g_failures);
    return 1;
}
