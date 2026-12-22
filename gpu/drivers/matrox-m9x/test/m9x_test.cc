// Host-side hardware simulator & packet verifier for Matrox M9x driver
// Reuses m9_restore_selftest checks and M9x 4-index packet parser against krnl's M9x driver.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define M9X_HOST_SIM 1

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "drivers/matrox-m9x/m9x_internal.h"
#include "drivers/matrox-m9x/m9x_display.cc"
#include "drivers/matrox-m9x/m9x_2d.cc"
#include "drivers/matrox-m9x/m9x_3d.cc"
#include "drivers/matrox-m9x/m9x_shader.cc"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void  free(void* p)    { std::free(p); }
} // namespace usr

namespace i2c {
static uint8_t g_dp_p0[256]{};
static uint8_t g_dp_p3[256]{};

void bit_init(BitBang& bb, const BitBangOps* ops, void* ctx, const char*) {
    bb.ops = ops;
    bb.ctx = ctx;
}
int32_t read_reg_block(Adapter&, uint16_t addr, uint8_t reg, uint8_t* out, size_t len) {
    if (!out || len != 1u) return -1;
    if (addr == fb::m9x::kDpI2cAddrPage0) {
        if (reg == fb::m9x::kDpTxStatus) { out[0] = (1u << 0) | (1u << 1) | (1u << 5); return 1; }
        if (reg == fb::m9x::kDpCapMaxRate) { out[0] = fb::m9x::kDpRateHbr; return 1; }
        if (reg == fb::m9x::kDpCapMaxLanes) { out[0] = 0x84u; return 1; } // 4 lanes + EF
        if (reg == fb::m9x::kDpStatus) { out[0] = 0x40u; return 1; } // TRAINED
        out[0] = g_dp_p0[reg];
        return 1;
    }
    if (addr == fb::m9x::kDpI2cAddrPage3) {
        out[0] = g_dp_p3[reg];
        return 1;
    }
    return -1;
}
int32_t transfer(Adapter&, Msg* msgs, size_t nmsgs) {
    if (!msgs || nmsgs != 1u || msgs[0].flags != 0u || msgs[0].len != 2u) return -1;
    if (msgs[0].addr == fb::m9x::kDpI2cAddrPage0) { g_dp_p0[msgs[0].buf[0]] = msgs[0].buf[1]; return 1; }
    if (msgs[0].addr == fb::m9x::kDpI2cAddrPage3) { g_dp_p3[msgs[0].buf[0]] = msgs[0].buf[1]; return 1; }
    return -1;
}
} // namespace i2c

namespace fb::m9x {

M9xDev g_m9x{};

struct SimState {
    uint32_t mmio[0x2000 / 4]{};
    uint8_t  vga_misc = 0x63u; // Start in POST VGA state to verify VGA->native handoff!
    std::vector<uint32_t> vram;
    std::vector<uint32_t> dma;
    uint32_t dma_base_bus = 0x02000000u;

    uint32_t reg3d[256]{};
    uint32_t kicks = 0;
    uint32_t words_parsed = 0;
    uint32_t launches_2d = 0;
    uint32_t draws_3d = 0;
    uint32_t verts_3d = 0;
    uint32_t transitions = 0;
    bool     framing_error = false;

    void reset() {
        memset(mmio, 0, sizeof(mmio));
        memset(reg3d, 0, sizeof(reg3d));
        mmio[kRegVgaFlag / 4u] = kVgaFlagVga; // Start on VGA CRTC
        vga_misc = 0x63u;
        vram.assign((16u * 1024u * 1024u) / 4u, 0u);
        dma.assign((kCmdRingBytes + kFencePageBytes) / 4u, 0u);
        kicks = words_parsed = launches_2d = draws_3d = verts_3d = transitions = 0;
        framing_error = false;
    }

    uint32_t* bus_to_dma(uint32_t bus) {
        bus &= ~3u;
        if (bus < dma_base_bus) return nullptr;
        const size_t off = (bus - dma_base_bus) / 4u;
        return off < dma.size() ? &dma[off] : nullptr;
    }

    void exec_2d_launch(uint32_t ext) {
        const uint32_t w = (0u - (ext & 0xFFFFu)) & 0xFFFFu;
        const uint32_t h = (0u - ((ext >> 16) & 0xFFFFu)) & 0xFFFFu;
        const uint32_t dst_off = reg3d[0xB0u] & ~3u;
        const uint32_t dst_span = reg3d[0xB1u] & 0xFFFFu;
        const uint32_t src_off = reg3d[0x78u] & ~3u;
        const uint32_t src_span = reg3d[0x79u] & 0xFFFFu;
        const uint32_t src_rows = reg3d[0x7Au] & 0xFFFFu;
        const uint32_t src_xy = reg3d[0xECu];
        const uint32_t dst_xy = reg3d[0xF2u];
        const uint32_t sx = src_xy & 0xFFFFu, sy = (src_xy >> 16) & 0xFFFFu;
        const uint32_t dx = dst_xy & 0xFFFFu, dy = (dst_xy >> 16) & 0xFFFFu;

        for (uint32_t y = 0; y < h; ++y) {
            const uint32_t srow = (src_rows == 1u) ? 0u : (sy + y);
            for (uint32_t x = 0; x < w; ++x) {
                const size_t si = (src_off / 4u) + size_t(srow) * src_span + (sx + x);
                const size_t di = (dst_off / 4u) + size_t(dy + y) * dst_span + (dx + x);
                if (si < vram.size() && di < vram.size()) vram[di] = vram[si];
            }
        }
        ++launches_2d;
    }

    void exec_cmd_stream() {
        const uint32_t start = mmio[kRegCommandBase / 4u] & ~3u;
        const uint32_t end   = mmio[kRegCommandEnd / 4u] & ~3u;
        if (end <= start) { framing_error = true; return; }
        const size_t n = (end - start) / 4u;
        const uint32_t* p = bus_to_dma(start);
        if (!p) { framing_error = true; return; }

        size_t i = 0;
        while (i < n) {
            const uint32_t hdr = p[i++];
            if (hdr == kDrawNumericHdr || hdr == kDrawIndexed16Hdr) {
                if (i + 2u > n) { framing_error = true; return; }
                const uint32_t op0 = p[i++];
                const uint32_t op1 = p[i++];
                ++draws_3d;
                verts_3d += (hdr == kDrawNumericHdr) ? (op1 & 0x0FFFFFFFu) : ((op1 - op0) / 2u);
                words_parsed += 2u;
                continue;
            }
            for (int k = 0; k < 4; ++k) {
                const uint32_t idx = (hdr >> (8 * k)) & 0xFFu;
                if (idx == kHwIdxEnd) break;
                if (i >= n) { framing_error = true; return; }
                const uint32_t val = p[i++];
                reg3d[idx] = val;
                ++words_parsed;
                if (idx == 0xFCu) exec_2d_launch(val);
                if (idx == 0xE6u && val == kTransitionOpen) ++transitions;
                if (idx == 0xE3u && (val & 1u)) {
                    uint32_t* f = bus_to_dma(reg3d[0x1Bu]);
                    if (f) f[0] = val;
                }
            }
        }
        ++kicks;
    }
};

static SimState g_sim;

uint32_t sim_r32(uintptr_t, uint32_t reg) {
    if (reg >= kFsRegBase && reg <= kFsRegBase + 5u * 4u) return g_sim.mmio[reg / 4u] | kFsLock;
    if (reg == kRegHmcGrant) return kHmcDdcGrant;
    if (reg == kRegIrqLowRaw) return (1u << 0) | (1u << 1) | (1u << 8) | (1u << 9);
    return reg < sizeof(g_sim.mmio) ? g_sim.mmio[reg / 4u] : 0u;
}
void sim_w32(uintptr_t, uint32_t reg, uint32_t val) {
    if (reg < sizeof(g_sim.mmio)) g_sim.mmio[reg / 4u] = val;
    if (reg == kRegFrontendKick && (val & 1u)) g_sim.exec_cmd_stream();
}
uint8_t sim_r8(uintptr_t, uint32_t reg) { return reg == kRegVgaMiscRead ? g_sim.vga_misc : 0u; }
void sim_w8(uintptr_t, uint32_t reg, uint8_t val) { if (reg == kRegVgaMiscWrite) g_sim.vga_misc = val; }

} // namespace fb::m9x

static void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

int main() {
    using namespace fb;
    using namespace fb::m9x;

    g_sim.reset();
    M9xDev& d = g_m9x;
    d = M9xDev{};
    d.mmio = 0x1000u;
    d.base.name = "matrox-m9x";
    d.base.pixels = g_sim.vram.data();
    const size_t total_vram = g_sim.vram.size() * 4u;
    const size_t reserved = ((kRestoreBytes + kCursorBytes + kFillScratchBytes +
                              kTransientBytes + kRecordBytes + kSysArenaBytes + 0x2FFFFu) & ~size_t(0xFFFFu));
    const uint32_t rsv_base = static_cast<uint32_t>(total_vram - reserved);
    d.base.vram_bytes = rsv_base;
    d.restore_vram = rsv_base;
    d.cursor_vram = (rsv_base + kRestoreBytes + 0xFFFu) & ~0xFFFu;
    d.fill_src_vram = (d.cursor_vram + kCursorBytes + 0xFFFu) & ~0xFFFu;
    d.transient_vram = (d.fill_src_vram + kFillScratchBytes + 0xFFFu) & ~0xFFFu;
    d.record_vram = (d.transient_vram + kTransientBytes + 0xFFFu) & ~0xFFFu;
    d.sys_vram = (d.record_vram + kRecordBytes + 0xFFFu) & ~0xFFFu;

    d.cmd_cpu = g_sim.dma.data();
    d.cmd_bus = g_sim.dma_base_bus;
    d.fence_cpu = g_sim.dma.data() + kCmdRingBytes / 4u;
    d.fence_bus = g_sim.dma_base_bus + kCmdRingBytes;

    // 1. Engine init & restore-pool selftest (matching m9_requester.c)
    check(engine_init(d), "engine_init");
    const uint32_t* pool = &g_sim.vram[d.restore_vram / 4u];
    check(pool[0] == 0x45454747u && pool[61] == 0xE8D5A2D2u && pool[62] == 0x45454545u, "restore pool header");
    check(pool[0x1C0 + 3] == 0x62000000u && pool[0x340 + 3] == 0x0C000000u, "restore pool records");
    check(g_sim.mmio[kRegRequesterCtl0 / 4u] == kReqCtl0Fallback, "requester ctl0 programmed");

    // 2. Quad-head DisplayPort probe + Modesetting + VGA->native handoff + DP link training + scanout + cursor
    display_init(d);
    check(d.dp_present && d.heads[3].dp_present, "external DisplayPort transmitters probed on all 4 heads");
    check(hw_set_mode(&d.base, 1280u, 720u, 32u), "modeset 1280x720x32 (quad-head)");
    check(d.dp_trained && d.dp_lanes == 4u && d.dp_rate == kDpRateRbr, "DP trained 4 lanes @ 1.62 Gbps");
    for (uint32_t h = 0; h < kMaxHeads; ++h) {
        check(d.heads[h].enabled && d.heads[h].dp_trained, "all 4 heads active and DP-trained");
    }
    check(g_sim.mmio[(kHeadBanks[2].dc + kDcOpaque) / 4u] == kDcOpaqueVal, "half-page head 2 opaque reg programmed");
    check(hw_set_scanout_head(d, 3u, 8192u, true), "head 3 independent scanout vsync");
    check((g_sim.mmio[kRegVgaFlag / 4u] & kVgaFlagVga) == 0u, "VGA flag cleared");
    check((g_sim.mmio[kRegVgaFlag / 4u] & kVgaFlagNative) != 0u, "native flag set");
    check(g_sim.vga_misc == kVgaMiscNative, "VGA MISC switched to synth (0x68)");
    check(hw_set_scanout(&d.base, 4096u, true), "hw_set_scanout vsync");

    uint32_t cur[64 * 64];
    for (uint32_t& px : cur) px = 0xFF123456u;
    check(hw_cursor_set(&d.base, cur, 4u, 8u), "hw_cursor_set");
    check(g_sim.vram[d.cursor_vram / 4u] == 0xFE123456u, "cursor bit-24 masked");
    check(hw_cursor_move(&d.base, 100, 200, true), "hw_cursor_move");
    check(g_sim.mmio[(kCursor0 + kCursorCtrl) / 4u] == kCursorColor, "cursor enabled");

    // 3. 2D solid fill & copy
    check(hw_fill_rect(&d.base, 0u, 1280u, 0u, 0u, 64u, 32u, 0xFF336699u), "2D fill");
    hw_wait_idle(&d.base);
    check(!g_sim.framing_error && g_sim.launches_2d == 1u, "2D fill executed");
    check(g_sim.vram[10u * 1280u + 5u] == 0xFF336699u, "2D fill pixel match");

    check(hw_blit_2d(&d.base, 0x400000u, 0u, 1280u, 0u, 0u, 0u, 0u, 64u, 32u), "2D copy");
    hw_wait_idle(&d.base);
    check(g_sim.launches_2d == 2u, "2D copy executed");
    check(g_sim.vram[0x400000u / 4u + 10u * 1280u + 5u] == 0xFF336699u, "2D copy pixel match");

    // 3b. Tiled upload (hw_write_tiled) & tiled readback (hw_read_tiled)
    const uint32_t tile_d0 = hw_surface_desc0(kFmtA8R8G8B8, 0u, 0u, kKindLargeTile, 256u);
    const uint32_t tile_d1 = hw_surface_desc1(256u, 1u);
    check(hw_write_tiled(d, 0x500000u, tile_d0, tile_d1, 0u, 0u, 64u, 16u, d.fill_src_vram, kFillScratchBytes),
          "hw_write_tiled");
    hw_wait_idle(&d.base);
    check(hw_read_tiled(d, 0x500000u, tile_d0, tile_d1, 0u, 0u, 64u, 16u, d.cmd_bus + 0x4000u, 16384u),
          "hw_read_tiled");
    hw_wait_idle(&d.base);
    check(!g_sim.framing_error, "tiled write/read framing clean");

    // 4. 3D clear + transition-framed triangle draw + stencil + depth bias
    gpu::pipe::State st{};
    st.color[0].mem.vram = 0x100000u;
    st.color[0].width = 256u; st.color[0].height = 256u; st.color[0].pitch = 256u * 4u;
    st.color[0].fmt = gpu::pipe::PipeFmt::kB8G8R8A8Unorm;
    st.zs.mem.vram = 0x200000u;
    st.zs.width = 256u; st.zs.height = 256u; st.zs.pitch = 256u * 4u;
    st.zs.fmt = gpu::pipe::PipeFmt::kZ24UnormS8Uint;
    st.ds.depth_test = true; st.ds.depth_write = true;
    st.ds.stencil = true; st.ds.front.ref = 0x33u; st.ds.front.mask = 0xFFu; st.ds.front.writemask = 0xFFu;
    st.rs.offset_factor = 1.0f; st.rs.offset_units = 2.0f;

    gpu::pipe::Clear clr{};
    clr.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil;
    clr.color[1] = 1.0f; clr.color[3] = 1.0f; clr.depth = 1.0f; clr.stencil = 0x12u;
    check(pipe_clear(&d.base, st, clr), "3D pipe_clear");
    hw_wait_idle(&d.base);
    check(g_sim.vram[0x100000u / 4u] == 0xFF00FF00u, "3D color clear match");
    check(g_sim.vram[0x200000u / 4u] == 0x12FFFFFFu, "3D Z24S8 clear match");

    constexpr uint32_t kStride = sizeof(tnl::Vertex) / sizeof(float);
    float vbuf[6 * kStride]{};
    tnl::Batch batch{vbuf, kStride, 6u, 0u, true};
    check(draw_tris(&d.base, st, batch), "3D two-pass transition-framed draw_tris (6 verts)");
    hw_wait_idle(&d.base);
    check(d.ctx_3d_init, "sequence0 3D context activated");
    // Two-pass job emits 2 draws (preprocess + raster) per chunk
    check(!g_sim.framing_error && g_sim.transitions == 1u && g_sim.draws_3d == 2u && g_sim.verts_3d == 12u,
          "two-pass 3D numeric draw executed (preprocess + raster)");

    // 5. Programmable VS (with 25-slot tail) + FS (rcp/exp2/ddx/kill/MRT) & two-pass pipe_draw
    {
        using namespace gpu::shader;
        Module vs_mod{};
        vs_mod.stage = Stage::kVertex;
        vs_mod.temps = 1u;
        vs_mod.inputs.push(Io{Sem::kPosition, 0u});
        vs_mod.inputs.push(Io{Sem::kColor, 0u});
        vs_mod.outputs.push(Io{Sem::kPosition, 0u});
        vs_mod.outputs.push(Io{Sem::kColor, 0u});
        Inst i0{}; i0.op = Op::kMov; i0.dst = Dst{File::kOutput, kMaskAll, false, 0, 0u};
        i0.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
        Inst i1{}; i1.op = Op::kMov; i1.dst = Dst{File::kOutput, kMaskAll, false, 0, 1u};
        i1.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 1u};
        vs_mod.code.push(i0); vs_mod.code.push(i1);

        Module fs_mod{};
        fs_mod.stage = Stage::kFragment;
        fs_mod.temps = 2u;
        fs_mod.inputs.push(Io{Sem::kColor, 0u});
        fs_mod.outputs.push(Io{Sem::kColor, 0u});
        fs_mod.outputs.push(Io{Sem::kColor, 1u}); // MRT target 1!
        fs_mod.imm.push(0x3F000000u); fs_mod.imm.push(0x3F000000u);
        fs_mod.imm.push(0x3F000000u); fs_mod.imm.push(0x3F800000u);
        Inst f0{}; f0.op = Op::kRcp; f0.dst = Dst{File::kTemp, 1u, false, 0, 0u};
        f0.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
        Inst f1{}; f1.op = Op::kDdx; f1.dst = Dst{File::kTemp, 1u, false, 0, 1u};
        f1.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
        Inst f2{}; f2.op = Op::kKill; f2.src[0] = Src{File::kTemp, kSwzId, false, false, 0, 0, 1u};
        Inst f3{}; f3.op = Op::kMul; f3.dst = Dst{File::kOutput, kMaskAll, false, 0, 0u};
        f3.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
        f3.src[1] = Src{File::kImm, kSwzId, false, false, 0, 0, 0u};
        Inst f4{}; f4.op = Op::kMov; f4.dst = Dst{File::kOutput, kMaskAll, false, 0, 1u};
        f4.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
        fs_mod.code.push(f0); fs_mod.code.push(f1); fs_mod.code.push(f2);
        fs_mod.code.push(f3); fs_mod.code.push(f4);

        auto* vs = pipe_shader_create(&d.base, vs_mod);
        auto* fs = pipe_shader_create(&d.base, fs_mod);
        check(vs != nullptr && fs != nullptr, "M9x VS (25-slot tail) & FS (rcp/ddx/kill/MRT) compiled");

        abi::PipeCaps caps{};
        pipe_caps(&d.base, caps);
        check(caps.hw_level == static_cast<uint32_t>(abi::PipeLevel::kSm2) && caps.max_targets == 4u,
              "M9x reports PipeLevel::kSm2 with 4 MRT targets");

        gpu::pipe::State pst = st;
        pst.vs = vs; pst.fs = fs;
        pst.color[1] = st.color[0]; pst.color[1].mem.vram = 0x180000u; // Bind MRT target 1
        pst.color[0].samples = 4u; // Exercise M9x FAA
        pst.vp = {0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f};
        pst.vb[0].mem.vram = 0x300000u; pst.vb[0].stride = 32u;
        gpu::pipe::Draw pdraw{};
        pdraw.prim = abi::PipePrim::kTriangles;
        pdraw.count = 3u;
        check(pipe_draw(&d.base, pst, pdraw), "M9x two-pass programmable pipe_draw (MRT + FAA)");
        hw_wait_idle(&d.base);
        check(!g_sim.framing_error && g_sim.transitions == 2u && g_sim.draws_3d == 4u && g_sim.verts_3d == 18u,
              "programmable two-pass draw verified");

        pipe_shader_destroy(&d.base, vs);
        pipe_shader_destroy(&d.base, fs);

        // 6. Multi-pass FS splitting test (5 texture units -> splits into 2 raster passes via record_vram!)
        Module split_fs{};
        split_fs.stage = Stage::kFragment;
        split_fs.temps = 2u;
        split_fs.inputs.push(Io{Sem::kColor, 0u});
        split_fs.outputs.push(Io{Sem::kColor, 0u});
        for (uint8_t u = 0; u < 5u; ++u) {
            Inst t{}; t.op = Op::kTex; t.unit = u;
            t.dst = Dst{File::kTemp, kMaskAll, false, 0, 0u};
            t.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
            split_fs.code.push(t);
        }
        Inst sm{}; sm.op = Op::kMov; sm.dst = Dst{File::kOutput, kMaskAll, false, 0, 0u};
        sm.src[0] = Src{File::kTemp, kSwzId, false, false, 0, 0, 0u};
        split_fs.code.push(sm);

        auto* vs2 = pipe_shader_create(&d.base, vs_mod);
        auto* sfs = pipe_shader_create(&d.base, split_fs);
        check(vs2 != nullptr && sfs != nullptr, "M9x 5-sampler multi-pass FS compiled");
        const auto* sfsh = reinterpret_cast<const M9xShader*>(sfs);
        check(sfsh->pass_count == 2u && sfsh->passes[0].writes_record && sfsh->passes[1].reads_record,
              "M9x split 5-sampler FS into 2 passes (producer -> record -> consumer)");
        pst.vs = vs2; pst.fs = sfs;
        const uint32_t draws_before = g_sim.draws_3d;
        check(pipe_draw(&d.base, pst, pdraw), "M9x multi-pass FS pipe_draw");
        hw_wait_idle(&d.base);
        // 1 preprocess draw + 2 raster pass draws = 3 draws!
        check(!g_sim.framing_error && g_sim.draws_3d == draws_before + 3u, "multi-pass FS emitted 1 pre + 2 raster draws");
        pipe_shader_destroy(&d.base, vs2);
        pipe_shader_destroy(&d.base, sfs);
    }

    std::printf("[m9x-sim]      matrox-m9x           PASS (kicks=%u words=%u blits=%u draws=%u verts=%u trans=%u)\n",
                g_sim.kicks, g_sim.words_parsed, g_sim.launches_2d, g_sim.draws_3d, g_sim.verts_3d, g_sim.transitions);
    return 0;
}
