// Host-side hardware simulator & packet verifier for Matrox Parhelia driver
// Reuses the p3d_selftest packet framing verifier from git-parhelia against krnl's Parhelia driver.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define PARHELIA_HOST_SIM 1

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "drivers/matrox-parhelia/parhelia_internal.h"
#include "drivers/matrox-parhelia/parhelia_display.cc"
#include "drivers/matrox-parhelia/parhelia_2d.cc"
#include "drivers/matrox-parhelia/parhelia_3d.cc"

// Minimal host stub for i2c::bit_init (used by display_init)
namespace i2c {
void bit_init(BitBang& bb, const BitBangOps* ops, void* ctx, const char*) {
    bb.ops = ops;
    bb.ctx = ctx;
}
int32_t read_reg_block(Adapter&, uint16_t, uint8_t, uint8_t*, size_t) { return -1; }
} // namespace i2c

namespace fb::parhelia {

ParheliaDev g_parhelia{};

struct SimState {
    uint32_t mmio[0x2000 / 4]{};
    uint8_t  vga_misc = 0;
    std::vector<uint32_t> vram;
    std::vector<uint32_t> dma; // primary + sec + vtx + wb
    uint32_t dma_base_bus = 0x01000000u;

    uint32_t reg3d[256]{};
    uint32_t warp_writes = 0;
    uint32_t packets_verified = 0;
    uint32_t fills_exec = 0;
    uint32_t blits_exec = 0;
    uint32_t draws_exec = 0;
    uint32_t total_verts = 0;
    bool     saw_9vert_bug = false;
    bool     framing_error = false;

    void reset() {
        memset(mmio, 0, sizeof(mmio));
        memset(reg3d, 0, sizeof(reg3d));
        vga_misc = 0;
        vram.assign((16u * 1024u * 1024u) / 4u, 0u);
        const size_t dma_bytes = kRingBytes + kSecBytes + kVtxBytes + kWbBytes;
        dma.assign(dma_bytes / 4u, 0u);
        warp_writes = packets_verified = fills_exec = blits_exec = draws_exec = total_verts = 0;
        saw_9vert_bug = framing_error = false;
    }

    uint32_t* bus_to_dma(uint32_t bus) {
        if (bus < dma_base_bus) return nullptr;
        const size_t off = (bus - dma_base_bus) / 4u;
        return off < dma.size() ? &dma[off] : nullptr;
    }

    void exec_2d_launch(uint32_t len_val) {
        const uint32_t w = len_val & 0xFFFFu;
        const uint32_t h = (len_val >> 16) & 0xFFFFu;
        const uint32_t dwg = reg3d[(kRDwgCtl - kP3dRegBase) >> 2];
        const uint32_t dst_base = reg3d[(kRSurf0Base - kP3dRegBase) >> 2];
        const uint32_t dst_cfg  = reg3d[(kRSurf0Base + 4 - kP3dRegBase) >> 2];
        const uint32_t dst_pitch_px = dst_cfg & 0x3FFFu;
        const uint32_t dst_xy = reg3d[(kRDstXy - kP3dRegBase) >> 2];
        const uint32_t dx = dst_xy & 0xFFFFu, dy = (dst_xy >> 16) & 0xFFFFu;

        if ((dwg & 0xFFu) == kDwgCtlSolid) {
            const uint32_t fcol = reg3d[(kRFcol - kP3dRegBase) >> 2];
            const uint32_t mask = reg3d[(kRColMask - kP3dRegBase) >> 2];
            for (uint32_t y = 0; y < h; ++y) {
                for (uint32_t x = 0; x < w; ++x) {
                    const size_t idx = (dst_base / 4u) + size_t(dy + y) * dst_pitch_px + (dx + x);
                    if (idx < vram.size()) {
                        vram[idx] = (vram[idx] & ~mask) | (fcol & mask);
                    }
                }
            }
            ++fills_exec;
        } else if ((dwg & 0x3FFu) == kDwgCtlBitblt2To0) {
            const uint32_t src_base = reg3d[(kRSurf2Base - kP3dRegBase) >> 2];
            const uint32_t src_cfg  = reg3d[(kRSurf2Base + 4 - kP3dRegBase) >> 2];
            const uint32_t src_pitch_px = src_cfg & 0x3FFFu;
            const uint32_t src_xy = reg3d[(kRSrcXy - kP3dRegBase) >> 2];
            const uint32_t sx = src_xy & 0xFFFFu, sy = (src_xy >> 16) & 0xFFFFu;
            const bool bottom_up = (dwg & kDwgCtlBottomUp) != 0u;
            for (uint32_t row = 0; row < h; ++row) {
                const uint32_t ry_src = bottom_up ? (sy - row) : (sy + row);
                const uint32_t ry_dst = bottom_up ? (dy - row) : (dy + row);
                for (uint32_t x = 0; x < w; ++x) {
                    const size_t si = (src_base / 4u) + size_t(ry_src) * src_pitch_px + (sx + x);
                    const size_t di = (dst_base / 4u) + size_t(ry_dst) * dst_pitch_px + (dx + x);
                    if (si < vram.size() && di < vram.size()) vram[di] = vram[si];
                }
            }
            ++blits_exec;
        }
    }

    // Exact p3d_selftest framing verification + simulation
    void exec_ring(uint32_t start_bus, uint32_t end_bus) {
        if (end_bus <= start_bus) return;
        const size_t ring_dwords = (end_bus - start_bus) / 4u;
        const uint32_t* ring = bus_to_dma(start_bus);
        if (!ring || (ring_dwords % 5u) != 0u) { framing_error = true; return; }

        for (size_t i = 0; i < ring_dwords; i += 5u) {
            if (ring[i] != kP3dCallHdr) { framing_error = true; return; }
            const uint32_t sec_start = ring[i + 2] & ~3u;
            const uint32_t sec_end   = ring[i + 3] & ~3u;
            if (sec_end <= sec_start) { framing_error = true; return; }
            const size_t n = (sec_end - sec_start) / 4u;
            const uint32_t* p = bus_to_dma(sec_start);
            if (!p) { framing_error = true; return; }

            const uint32_t hdr = p[0];
            const uint32_t op = hdr >> 24;
            const size_t tot = (hdr & 0xFFFFu) + 2u;
            if (tot != n) { framing_error = true; return; }
            ++packets_verified;

            if (op == 0x00u) {
                size_t j = 1u;
                while (j < tot) {
                    const uint32_t tag = p[j++];
                    for (int k = 0; k < 4; ++k) {
                        const uint32_t idx = (tag >> (8 * k)) & 0xFFu;
                        if (idx == 0x21u) break;
                        if (j >= tot) { framing_error = true; return; }
                        const uint32_t val = p[j++];
                        reg3d[idx] = val;
                        const uint32_t reg = kP3dRegBase + idx * 4u;
                        if (reg == kRLen) exec_2d_launch(val);
                        if (reg == kRFence) {
                            mmio[kMmioFenceDone / 4u] = val;
                            uint32_t* wb = bus_to_dma(mmio[kMmioWriteback / 4u]);
                            if (wb) wb[0] = val;
                        }
                    }
                }
            } else if (op == 0x97u) {
                if (tot != 3u) { framing_error = true; return; }
                const uint32_t dw_per_vtx = ((hdr >> 17) & 0x3Fu) + 1u;
                const uint32_t vstart = p[1], vend = p[2];
                if (vend <= vstart || ((vend - vstart) % (dw_per_vtx * 4u)) != 0u) {
                    framing_error = true;
                    return;
                }
                const uint32_t nverts = (vend - vstart) / (dw_per_vtx * 4u);
                if (nverts == 9u) saw_9vert_bug = true;
                total_verts += nverts;
                ++draws_exec;
            }
        }
    }
};

static SimState g_sim;

uint32_t sim_r32(uintptr_t, uint32_t reg) {
    if (reg == kRegFsSun90Fs2 || reg == kRegFsSun90Fs3) return g_sim.mmio[reg / 4u] | (1u << 24);
    if (reg == kMmioIrqStatus) return kIrqVblankHead0;
    return reg < sizeof(g_sim.mmio) ? g_sim.mmio[reg / 4u] : 0u;
}
void sim_w32(uintptr_t, uint32_t reg, uint32_t val) {
    if (reg < sizeof(g_sim.mmio)) g_sim.mmio[reg / 4u] = val;
    if (reg == 0x080Cu) ++g_sim.warp_writes;
    if (reg == kMmioRingEnd) {
        const uint32_t start = g_sim.mmio[kMmioRingStart / 4u] & ~3u;
        const uint32_t end   = val & ~3u;
        if (end > start) g_sim.exec_ring(start, end);
    }
}
uint8_t sim_r8(uintptr_t, uint32_t reg) { return reg == kVgaMiscR ? g_sim.vga_misc : 0u; }
void sim_w8(uintptr_t, uint32_t reg, uint8_t val) { if (reg == kVgaMiscW) g_sim.vga_misc = val; }

} // namespace fb::parhelia

static void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

int main() {
    using namespace fb;
    using namespace fb::parhelia;

    for (const auto& chip : kChips) {
        g_sim.reset();
        ParheliaDev& d = g_parhelia;
        d = ParheliaDev{};
        d.chip = &chip;
        d.mmio = 0x1000u;
        d.base.name = chip.name;
        d.base.pixels = g_sim.vram.data();
        d.base.vram_bytes = g_sim.vram.size() * 4u;
        d.base.depths = kDepth16 | kDepth32;

        uint32_t* dma_ptr = g_sim.dma.data();
        d.primary_cpu = dma_ptr;
        d.primary_bus = g_sim.dma_base_bus;
        d.sec_cpu     = dma_ptr + kRingBytes / 4u;
        d.sec_bus     = g_sim.dma_base_bus + kRingBytes;
        d.vtx_cpu     = dma_ptr + (kRingBytes + kSecBytes) / 4u;
        d.vtx_bus     = g_sim.dma_base_bus + kRingBytes + kSecBytes;
        d.wb_cpu      = dma_ptr + (kRingBytes + kSecBytes + kVtxBytes) / 4u;
        d.wb_bus      = g_sim.dma_base_bus + kRingBytes + kSecBytes + kVtxBytes;

        check(engine_init(d), "engine_init");
        check(d.warp_ok && g_sim.warp_writes == 17u, "WARP microcode uploaded (5+5+7 insns)");
        check(hw_set_mode(&d.base, 1024u, 768u, 32u), "modeset 1024x768x32");
        check(hw_set_mode(&d.base, 800u, 600u, 16u), "modeset 800x600x16");
        check(hw_set_mode(&d.base, 1024u, 768u, 32u), "restore 1024x768x32");
        check(hw_set_scanout(&d.base, 4096u, true), "hw_set_scanout vsync");

        // 2D solid fill + pixel check
        check(hw_fill_rect(&d.base, 0u, 1024u, 10u, 20u, 32u, 16u, 0x00112233u), "2D fill");
        hw_wait_idle(&d.base);
        check(!g_sim.framing_error && g_sim.fills_exec == 1u, "2D fill executed cleanly");
        check(g_sim.vram[20u * 1024u + 10u] == 0x00112233u, "2D fill pixel match");

        // 2D overlapping bottom-up copy + pixel check
        check(hw_blit_2d(&d.base, 0u, 0u, 1024u, 10u, 28u, 10u, 20u, 32u, 16u), "2D bottom-up blit");
        hw_wait_idle(&d.base);
        check(g_sim.blits_exec == 1u, "2D blit executed");
        check(g_sim.vram[43u * 1024u + 10u] == 0x00112233u, "2D bottom-up blit pixel match");

        // 3D clear + 9-vertex draw (must split into 6+3 to avoid Parhelia 9-vertex erratum!)
        gpu::pipe::State st{};
        st.color[0].mem.vram = 0x100000u;
        st.color[0].width = 256u; st.color[0].height = 256u; st.color[0].pitch = 256u * 4u;
        st.color[0].fmt = gpu::pipe::PipeFmt::kB8G8R8A8Unorm;
        st.zs.mem.vram = 0x200000u;
        st.zs.width = 256u; st.zs.height = 256u; st.zs.pitch = 256u * 4u;
        st.zs.fmt = gpu::pipe::PipeFmt::kZ24UnormS8Uint;
        st.ds.depth_test = true; st.ds.depth_write = true;
        st.blend[0].enable = true;

        gpu::pipe::Clear clr{};
        clr.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil;
        clr.color[0] = 1.0f; clr.color[3] = 1.0f; clr.depth = 1.0f; clr.stencil = 0x5Au;
        check(pipe_clear(&d.base, st, clr), "3D pipe_clear");
        hw_wait_idle(&d.base);
        check(g_sim.vram[0x100000u / 4u] == 0xFFFF0000u, "3D color clear match");
        check(g_sim.vram[0x200000u / 4u] == 0x5AFFFFFFu, "3D Z24S8 clear match");

        // 9-vertex batch (3 triangles) -> must split into 6 + 3!
        constexpr uint32_t kStride = sizeof(tnl::Vertex) / sizeof(float);
        float vbuf[9 * kStride]{};
        tnl::Batch batch{vbuf, kStride, 9u, 0u, true};
        check(draw_tris(&d.base, st, batch), "3D draw_tris (9 verts)");
        hw_wait_idle(&d.base);
        check(!g_sim.framing_error, "no packet framing errors");
        check(!g_sim.saw_9vert_bug, "9-vertex erratum avoided");
        check(g_sim.draws_exec == 2u && g_sim.total_verts == 9u, "9 verts split into 2 draws (6+3)");

        std::printf("[parhelia-sim] %-20s PASS (pkts=%u fills=%u blits=%u draws=%u verts=%u)\n",
                    chip.name, g_sim.packets_verified, g_sim.fills_exec, g_sim.blits_exec,
                    g_sim.draws_exec, g_sim.total_verts);
    }
    return 0;
}
