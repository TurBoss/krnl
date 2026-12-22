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
#include "drivers/matrox-parhelia/parhelia_shader.cc"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void  free(void* p)    { std::free(p); }
} // namespace usr

// Minimal host stub for i2c::bit_init / i2c::transfer (simulates CH7301 at 0x76)
namespace i2c {
static uint8_t g_ch7301_regs[256]{};
static bool g_ch7301_present = true;

void bit_init(BitBang& bb, const BitBangOps* ops, void* ctx, const char*) {
    bb.ops = ops;
    bb.ctx = ctx;
}
int32_t read_reg_block(Adapter&, uint16_t addr, uint8_t reg, uint8_t* out, size_t len) {
    if (!g_ch7301_present || addr != 0x76u || !out || len != 1u) return -1;
    out[0] = (reg == 0x4Au) ? 0x95u : g_ch7301_regs[reg];
    return 1;
}
int32_t transfer(Adapter&, Msg* msgs, size_t nmsgs) {
    if (!g_ch7301_present || !msgs || nmsgs == 0) return -1;
    if (msgs[0].addr != 0x76u) return -1;
    if (nmsgs == 1u && msgs[0].flags == 0u && msgs[0].len == 2u) {
        g_ch7301_regs[msgs[0].buf[0]] = msgs[0].buf[1];
        return 1;
    }
    return -1;
}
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
            } else if (op == 0x41u) {
                // Constant-loader blockload: 1 header + 4*N dwords
                if (((tot - 1u) % 4u) != 0u) { framing_error = true; return; }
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
    if (reg == kMmioIrqStatus) return kIrqVblankHead0 | (kIrqVblankHead0 << 1);
    if (reg == kCursorUpdStatus) return kCursorUpdReady;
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
        d.cursor_vram = d.base.vram_bytes - kCursorBytes;
        std::memset(i2c::g_ch7301_regs, 0, sizeof(i2c::g_ch7301_regs));

        uint32_t* dma_ptr = g_sim.dma.data();
        d.primary_cpu = dma_ptr;
        d.primary_bus = g_sim.dma_base_bus;
        d.sec_cpu     = dma_ptr + kRingBytes / 4u;
        d.sec_bus     = g_sim.dma_base_bus + kRingBytes;
        d.vtx_cpu     = dma_ptr + (kRingBytes + kSecBytes) / 4u;
        d.vtx_bus     = g_sim.dma_base_bus + kRingBytes + kSecBytes;
        d.wb_cpu      = dma_ptr + (kRingBytes + kSecBytes + kVtxBytes) / 4u;
        d.wb_bus      = g_sim.dma_base_bus + kRingBytes + kSecBytes + kVtxBytes;

        // VBIOS PInS ROM parser & cold-boot POST test
        std::vector<uint8_t> rom(0x8000u, 0u);
        rom[0] = 0x55u; rom[1] = 0xAAu;
        const uint16_t pins_off = 0x0200u;
        rom[0x7FFCu] = pins_off & 0xFFu; rom[0x7FFDu] = pins_off >> 8;
        rom[pins_off + 0] = 0x2Eu; rom[pins_off + 1] = 0x41u; // ".A"
        rom[pins_off + 2] = 0xC0u; rom[pins_off + 3] = 0x01u; // length 0x1C0
        rom[pins_off + 4] = 0x00u; rom[pins_off + 5] = 0x08u; // PInS v8.0
        rom[pins_off + 0x90u] = 0x09u;                        // board_id = 9
        rom[pins_off + 0x19Cu] = 0x06u; rom[pins_off + 0x19Du] = 0x06u; // 0x1C50 = 0x606
        rom[pins_off + 0x1B4u] = 0x02u; rom[pins_off + 0x1B5u] = 0x01u;
        rom[pins_off + 0x1B6u] = 0x04u; rom[pins_off + 0x1B7u] = 0x03u; // P690 DDC pins
        check(bios_parse(rom.data(), rom.size(), d.bios), "VBIOS PInS parsed");
        check(d.bios.pins_valid && d.bios.pins_version == 0x0800u && d.bios.ddc_pin_ids_from_rom, "PInS fields valid");
        uint8_t dscl = 0, dsda = 0;
        check(bios_ddc_pins(d.bios, 0u, dscl, dsda) && dscl == 1u && dsda == 0u, "PInS DDC line 0 resolved");
        check(bios_ddc_pins(d.bios, 1u, dscl, dsda) && dscl == 3u && dsda == 2u, "PInS DDC line 1 resolved");

        display_init(d);
        const bool is_orig = (chip.output_family == OutputFamily::kOriginal);
        const bool is_p690 = (chip.output_family == OutputFamily::kP690);
        if (is_orig) {
            check(d.ch7301_present, "CH7301 probed on original Parhelia");
        } else {
            check(!d.ch7301_present, "Non-original Parhelia does not use CH7301");
        }
        d.edid_digital = true;

        check(engine_init(d), "engine_init");
        check(g_sim.mmio[0x1C50u / 4u] == 0x606u && g_sim.mmio[0x1C58u / 4u] == 0x40u, "VBIOS PInS cold POST applied");
        check(d.warp_ok && g_sim.warp_writes == 20u, "WARP microcode uploaded (3+5+5+7 insns)");
        check(hw_set_mode(&d.base, 1024u, 768u, 32u), "modeset 1024x768x32");
        // Dual-head KMS test (head 1 independent mode + scanout)
        check(hw_set_mode_head(d, 1u, 800u, 600u, 32u), "dual-head modeset head 1 (800x600x32)");
        check(d.heads[1].enabled && g_sim.mmio[(kDcBase + kDcStride + kDcCtrl) / 4u] == 1u, "head 1 DC enabled");
        check(hw_set_scanout_head(d, 1u, 8192u, true), "head 1 scanout vsync");
        check(g_sim.mmio[(kDcBase + kDcStride + kDcStart) / 4u] == 8192u, "head 1 scanout offset");
        if (is_orig) {
            check(i2c::g_ch7301_regs[0x49u] == 0xDEu && i2c::g_ch7301_regs[0x48u] == 0x18u, "CH7301 TMDS powered on");
            check(g_sim.mmio[kRegDvoFormat2 / 4u] == 0x1Fu, "DVO1 format programmed");
        } else if (is_p690) {
            check(g_sim.mmio[kRegDvoData / 4u] == 0x10u, "P690 DVO2 data programmed");
        }
        check(hw_set_mode(&d.base, 800u, 600u, 16u), "modeset 800x600x16");
        check(hw_set_mode(&d.base, 1024u, 768u, 32u), "restore 1024x768x32");
        check(hw_set_scanout(&d.base, 4096u, true), "hw_set_scanout vsync");

        // 64x64 planar hardware cursor test
        uint32_t cur_img[64u * 64u]{};
        cur_img[0] = 0xFF112233u;
        cur_img[1] = 0x80AABBCCu;
        const uint32_t cur_base = kDcBase + kCursorOff;
        check(hw_cursor_set(&d.base, cur_img, 4u, 5u), "hw_cursor_set");
        check(g_sim.mmio[(cur_base + kCursorAddr) / 4u] == d.cursor_vram, "cursor VRAM base programmed");
        check(hw_cursor_move(&d.base, 100, 200, true), "hw_cursor_move");
        const uint32_t cpos = g_sim.mmio[(cur_base + kCursorPos) / 4u];
        check(((cpos >> 14) & 0x3FFFu) == (100u - 4u + 64u), "cursor X encoded with +64 bias");
        check((cpos & 0x3FFFu) == (200u - 5u + 64u), "cursor Y encoded with +64 bias");
        check(hw_cursor_move(&d.base, 100, 200, false), "hw_cursor_move hide");
        check((g_sim.mmio[(cur_base + kCursorCtl) / 4u] & kCursorCtl16Color) == 0u, "cursor disabled");

        // Native tile offset bijectivity & layout check (both 64x32_8k and 64x16_4k)
        const TileLayout tl = is_orig ? TileLayout::k64x32_8k : TileLayout::k64x16_4k;
        const uint32_t t0 = tile_offset_32bpp(0u, 0u, 256u, tl);
        const uint32_t t1 = tile_offset_32bpp(1u, 0u, 256u, tl);
        const uint32_t t2 = tile_offset_32bpp(64u, 0u, 256u, tl);
        check(t0 == 0u && t1 == 4u && t2 == (is_orig ? 8192u : 4096u), "tile_offset_32bpp layout");
        const uint32_t t16 = tile_offset_16bpp(64u, 0u, 256u, tl);
        check(t16 == (is_orig ? 4096u : 2048u), "tile_offset_16bpp layout");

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
        gpu::pipe::Fixed ff{};
        ff.alpha_func = abi::PipeCompare::kGreater;
        ff.alpha_ref = 0.5f;
        ff.fog = abi::PipeFog::kLinear;
        ff.fog_color[0] = 1.0f; ff.fog_color[1] = 0.5f; ff.fog_color[2] = 0.0f;
        ff.fog_start = 0.1f; ff.fog_end = 0.9f;
        st.ff = &ff;
        st.ds.stencil = true;
        st.ds.front.func = abi::PipeCompare::kEqual;
        st.ds.front.ref = 0x42u;
        st.ds.front.mask = 0xFFu;
        st.ds.front.writemask = 0x7Fu;
        st.ds.front.zpass = abi::PipeStencilOp::kReplace;
        st.blend[0].src_rgb = abi::PipeBlendFactor::kSrcAlpha;
        st.blend[0].dst_rgb = abi::PipeBlendFactor::kOneMinusSrcAlpha;

        constexpr uint32_t kStride = sizeof(tnl::Vertex) / sizeof(float);
        float vbuf[9 * kStride]{};
        tnl::Batch batch{vbuf, kStride, 9u, 0u, true};
        check(draw_tris(&d.base, st, batch), "3D draw_tris (9 verts)");
        hw_wait_idle(&d.base);
        check(!g_sim.framing_error, "no packet framing errors");
        check(!g_sim.saw_9vert_bug, "9-vertex erratum avoided");
        check(g_sim.draws_exec == 2u && g_sim.total_verts == 9u, "9 verts split into 2 draws (6+3)");
        check((g_sim.reg3d[(kRAlphaTest - kP3dRegBase) >> 2] & 0xFFFFu) == (1u | (4u << 1) | (0x80u << 8)),
              "alpha test hardware encoding (GREATER, 0.5)");
        check((g_sim.reg3d[(kRFog - kP3dRegBase) >> 2] & 1u) == 1u, "hardware fog enabled");
        check((g_sim.reg3d[(kRStencilRef - kP3dRegBase) >> 2] & 0xFFFFu) == 0x42FFu, "stencil ref & mask");
        check(((g_sim.reg3d[(kRBlend - kP3dRegBase) >> 2] >> 1) & 0xFFu) == (6u | (7u << 4)),
              "blend src=SRC_ALPHA(6) dst=ONE_MINUS_SRC_ALPHA(7)");

        // Programmable VS (WARP) + FS (Combiner) shader compilation & pipe_draw test!
        {
            using namespace gpu::shader;
            Module vs_mod{};
            vs_mod.stage = Stage::kVertex;
            vs_mod.temps = 1u;
            vs_mod.inputs.push(Io{Sem::kPosition, 0u});
            vs_mod.inputs.push(Io{Sem::kColor, 0u});
            vs_mod.outputs.push(Io{Sem::kPosition, 0u});
            vs_mod.outputs.push(Io{Sem::kColor, 0u});
            // r0.x = dp4(in[0], cb0[0]), out[0] = mov(in[0]), out[1] = mov(in[1])
            Inst i0{}; i0.op = Op::kDp4; i0.dst = Dst{File::kTemp, 1u, false, 0, 0u};
            i0.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
            i0.src[1] = Src{File::kConst, kSwzId, false, false, 0, 0, 0u};
            Inst i1{}; i1.op = Op::kMov; i1.dst = Dst{File::kOutput, kMaskAll, false, 0, 0u};
            i1.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
            Inst i2{}; i2.op = Op::kMov; i2.dst = Dst{File::kOutput, kMaskAll, false, 0, 1u};
            i2.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 1u};
            vs_mod.code.push(i0); vs_mod.code.push(i1); vs_mod.code.push(i2);

            Module fs_mod{};
            fs_mod.stage = Stage::kFragment;
            fs_mod.temps = 1u;
            fs_mod.inputs.push(Io{Sem::kColor, 0u});
            fs_mod.outputs.push(Io{Sem::kColor, 0u});
            fs_mod.imm.push(0x3F000000u); fs_mod.imm.push(0x3F000000u);
            fs_mod.imm.push(0x3F000000u); fs_mod.imm.push(0x3F800000u);
            Inst f0{}; f0.op = Op::kMul; f0.dst = Dst{File::kOutput, kMaskAll, true, 0, 0u};
            f0.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
            f0.src[1] = Src{File::kConst, kSwzId, false, false, 0, 0, 0u}; // Live FS UBO uniform!
            fs_mod.code.push(f0);

            auto* vs = pipe_shader_create(&d.base, vs_mod);
            auto* fs = pipe_shader_create(&d.base, fs_mod);
            check(vs != nullptr && fs != nullptr, "Parhelia VS & FS (with UBO) shaders compiled");

            abi::PipeCaps caps{};
            pipe_caps(&d.base, caps);
            check(caps.hw_level == static_cast<uint32_t>(abi::PipeLevel::kSm2), "Parhelia reports PipeLevel::kSm2");

            // Tiled texture upload check
            uint32_t tex_px[16 * 16];
            for (uint32_t& px : tex_px) px = 0xFFAABBCCu;
            check(hw_upload_tex(&d.base, 0x300000u, 64u, 64u, 0u, 0u, 16u, 16u, tex_px), "Parhelia tiled hw_upload_tex");

            gpu::pipe::State pst = st;
            pst.vs = vs; pst.fs = fs;
            pst.color[0].samples = 4u; // Exercise FAA mode + FAA resolve pass!
            pst.vp = {0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f};
            const float cb0[4] = {1.0f, 0.0f, 0.0f, 0.0f};
            const float fscb[4] = {0.5f, 0.5f, 0.5f, 1.0f};
            pst.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(cb0);
            pst.cb[0][0].bytes = sizeof(cb0);
            pst.cb[1][0].cpu = reinterpret_cast<const uint8_t*>(fscb);
            pst.cb[1][0].bytes = sizeof(fscb);
            gpu::pipe::Draw pdraw{};
            pdraw.prim = abi::PipePrim::kTriangles;
            pdraw.count = 3u;
            const uint32_t draws_before = g_sim.draws_exec;
            check(pipe_draw(&d.base, pst, pdraw), "Parhelia programmable pipe_draw (UBO + FAA)");
            hw_wait_idle(&d.base);
            check(!g_sim.framing_error && g_sim.draws_exec == draws_before + 1u, "programmable draw packet verified");

            pipe_shader_destroy(&d.base, vs);
            pipe_shader_destroy(&d.base, fs);

            // Polynomial combiner optimization test: scale folding (x2) + 1-x invert + LRP fusion + RGB/A co-issue
            Module poly_fs{};
            poly_fs.stage = Stage::kFragment;
            poly_fs.temps = 4u;
            poly_fs.inputs.push(Io{Sem::kColor, 0u});
            poly_fs.inputs.push(Io{Sem::kColor, 1u});
            // imm[0] = (1,1,1,1), imm[1] = (2,2,2,2)
            for (int k = 0; k < 4; ++k) poly_fs.imm.push(0x3F800000u);
            for (int k = 0; k < 4; ++k) poly_fs.imm.push(0x40000000u);
            // t0 = 1.0 - v0 (folded to invert mod, 0 slots)
            Inst p0{}; p0.op = Op::kAdd; p0.dst = Dst{File::kTemp, 0x7u, false, 0, 0u};
            p0.src[0] = Src{File::kImm, kSwzId, false, false, 0, 0, 0u};
            p0.src[1] = Src{File::kInput, kSwzId, true, false, 0, 0, 0u};
            // t1 = v0 * v1 (slot 0)
            Inst p1{}; p1.op = Op::kMul; p1.dst = Dst{File::kTemp, 0x7u, false, 0, 1u};
            p1.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
            p1.src[1] = Src{File::kInput, kSwzId, false, false, 0, 0, 1u};
            // t2 = t1 * 2.0 (folded into slot 0 scale=x2!)
            Inst p2{}; p2.op = Op::kMul; p2.dst = Dst{File::kOutput, 0x7u, true, 0, 0u};
            p2.src[0] = Src{File::kTemp, kSwzId, false, false, 0, 0, 1u};
            p2.src[1] = Src{File::kImm, kSwzId, false, false, 0, 0, 1u};
            // out.a = mov(v0.a) (co-issued into slot 0 alpha half!)
            Inst p3{}; p3.op = Op::kMov; p3.dst = Dst{File::kOutput, 0x8u, false, 0, 0u};
            p3.src[0] = Src{File::kInput, kSwzId, false, false, 0, 0, 0u};
            poly_fs.code.push(p0); poly_fs.code.push(p1); poly_fs.code.push(p2); poly_fs.code.push(p3);
            auto* pfs = pipe_shader_create(&d.base, poly_fs);
            check(pfs != nullptr, "Parhelia polynomial combiner FS compiled");
            const auto* psh = reinterpret_cast<const ParheliaShader*>(pfs);
            check(psh->comb.count == 1u && psh->comb.inst[0].rgb.scale == 1u && psh->comb.inst[0].alpha.used == 1u,
                  "Parhelia folded 4 IR ops into 1 co-issued x2-scaled combiner slot");
            pipe_shader_destroy(&d.base, pfs);
        }

        std::printf("[parhelia-sim] %-20s PASS (pkts=%u fills=%u blits=%u draws=%u verts=%u)\n",
                    chip.name, g_sim.packets_verified, g_sim.fills_exec, g_sim.blits_exec,
                    g_sim.draws_exec, g_sim.total_verts);
    }
    return 0;
}
