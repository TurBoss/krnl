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

namespace i2c {
void bit_init(BitBang& bb, const BitBangOps* ops, void* ctx, const char*) {
    bb.ops = ops;
    bb.ctx = ctx;
}
int32_t read_reg_block(Adapter&, uint16_t, uint8_t, uint8_t*, size_t) { return -1; }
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
    uint32_t tris_3d = 0;
    bool     framing_error = false;

    void reset() {
        memset(mmio, 0, sizeof(mmio));
        memset(reg3d, 0, sizeof(reg3d));
        mmio[kRegVgaFlag / 4u] = kVgaFlagVga; // Start on VGA CRTC
        vga_misc = 0x63u;
        vram.assign((16u * 1024u * 1024u) / 4u, 0u);
        dma.assign((kCmdRingBytes + kFencePageBytes) / 4u, 0u);
        kicks = words_parsed = launches_2d = tris_3d = 0;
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
            for (int k = 0; k < 4; ++k) {
                const uint32_t idx = (hdr >> (8 * k)) & 0xFFu;
                if (idx == kHwIdxEnd) break;
                if (i >= n) { framing_error = true; return; }
                const uint32_t val = p[i++];
                reg3d[idx] = val;
                ++words_parsed;
                if (idx == 0xFCu) exec_2d_launch(val);
                if (idx == 0x6Cu) ++tris_3d;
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
    if (reg == kFsRegBase + kFsPixelFirst * 4u) return g_sim.mmio[reg / 4u] | kFsLock;
    if (reg == kRegHmcGrant) return kHmcDdcGrant;
    if (reg == kRegIrqLowRaw) return kIrqLowVblank0;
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
    const size_t reserved = ((kRestoreBytes + kCursorBytes + kFillScratchBytes + 0xFFFFu) & ~size_t(0xFFFFu));
    const uint32_t rsv_base = static_cast<uint32_t>(total_vram - reserved);
    d.base.vram_bytes = rsv_base;
    d.restore_vram = rsv_base;
    d.cursor_vram = (rsv_base + kRestoreBytes + 0xFFFu) & ~0xFFFu;
    d.fill_src_vram = (d.cursor_vram + kCursorBytes + 0xFFFu) & ~0xFFFu;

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

    // 2. Modesetting + VGA->native handoff + scanout + 64x64 cursor
    check(hw_set_mode(&d.base, 1280u, 720u, 32u), "modeset 1280x720x32");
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

    // 4. 3D clear + triangle draw
    gpu::pipe::State st{};
    st.color[0].mem.vram = 0x100000u;
    st.color[0].width = 256u; st.color[0].height = 256u; st.color[0].pitch = 256u * 4u;
    st.color[0].fmt = gpu::pipe::PipeFmt::kB8G8R8A8Unorm;
    st.zs.mem.vram = 0x200000u;
    st.zs.width = 256u; st.zs.height = 256u; st.zs.pitch = 256u * 4u;
    st.zs.fmt = gpu::pipe::PipeFmt::kZ24UnormS8Uint;
    st.ds.depth_test = true; st.ds.depth_write = true;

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
    check(draw_tris(&d.base, st, batch), "3D draw_tris (2 tris)");
    hw_wait_idle(&d.base);
    check(!g_sim.framing_error && g_sim.tris_3d == 2u, "3D tris parsed & executed");

    std::printf("[m9x-sim]      matrox-m9x           PASS (kicks=%u words=%u blits=%u tris=%u)\n",
                g_sim.kicks, g_sim.words_parsed, g_sim.launches_2d, g_sim.tris_3d);
    return 0;
}
