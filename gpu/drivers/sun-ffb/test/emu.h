// Model of the Sun FFB/AFB board for host tests: FBC registers with the validator rules of the Linux DRM driver
// (ffb_submit.c), the FIFO, planes A, B (X, B, G, R bytes) and C (Y and Z), rectangles, 3D-RAM block and page fills,
// VSCROLL, the font engine, SFB32 and DFB24 access, triangles with depth, stencil, alpha test, blending, depth cue, logic
// operations and plane masks, the DAC window lookup and cursor, and the Elite3D microcode upload and float commands.
// Sample positions and precision are ideal: sample (x, y + 1/8) of the vertex coordinates (docs/FFB.md).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "drivers/sun-ffb/regs.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

using namespace fb::ffb;

// Fog factor of the 4 segment depth cue table at window Z, interpolated between the breakpoints
inline double depth_cue_factor(const uint32_t* dz, const uint32_t* ds, uint32_t z) {
    double f = ds[0];
    if (z >= dz[4]) f = ds[4];
    else
        for (int k = 0; k < 4; ++k)
            if (z >= dz[k] && z < dz[k + 1]) f = ds[k] + (static_cast<double>(ds[k + 1]) - ds[k]) * (z - dz[k]) / (dz[k + 1] - dz[k]);
    return std::clamp(f / 256.0, 0.0, 1.0);
}

struct Ffb {
    enum Kind { kFfb1, kFfb2, kFfb2Plus, kAfb } kind = kFfb2;
    uint32_t width = 320, height = 200;
    uint8_t strap = 0x2b; // FFB2, Z, double buffered
    uint32_t fbcfg0 = kFbcfg0ResStd;
    uint32_t floats = 0x07; // Elite3D M3; 0x3f M6
    uint32_t fifo = 64;     // free entries UCSR reports
    std::function<void(const std::string&)> error;

    uint32_t* mem = nullptr;  // the aperture: DFB24 and DFB24B hold buffers A and B as the CPU sees them (big-endian)
    std::vector<uint32_t> c;  // plane C, 2048 pixels per row: Y in 31:28, Z in 27:0
    uint32_t reg[kRegs / 4]{};
    std::map<uint32_t, uint32_t> dac;
    uint32_t dac_addr = 0, dac_addr2 = 0;
    uint64_t triangles = 0, rects = 0, block_fills = 0, page_fills = 0, scrolls = 0, font_rows = 0;

    // Elite3D
    uint32_t fem = kFemBootOnly, ascr = 0, kcsr = 0, sram_addr = 0;
    bool stopped = false, ucode_running = false;
    std::vector<uint32_t> sram[6];
    std::vector<uint32_t> fcmd; // float command being sent
    std::vector<uint32_t> float_ops; // complete commands: op << 16 | words
    uint32_t clut[256]{}, clut_addr = 0;

    void open() {
        memset(mem + kOffDfb24 / 4, 0, size_t{kPitch} * height), memset(mem + kOffDfb24B / 4, 0, size_t{kPitch} * height);
        c.assign(size_t{2048} * height, 0);
        std::fill(std::begin(reg), std::end(reg), 0);
        reg[kRegFbcfg0 / 4] = fbcfg0;
        reg[kRegAfbFem / 4] = kFemBootOnly;
        dac.clear();
        dac[kDacDid] = (pac2() ? kDacPnumPac2 : 0x236cu) << 12 | 1u << 28;
        dac[kDacUctrl] = (kind == kFfb1 ? 2u : 4u) << 8 | kDacUctrlWmode;
        for (auto& s : sram) s.clear();
        fem = kFemBootOnly, ucode_running = kind != kAfb, strap_reads = 0, writes = 0, room = fifo;
    }
    bool afb() const { return kind == kAfb; }
    bool pac2() const { return kind == kAfb || kind == kFfb2Plus; }
    bool stencil() const { return kind == kAfb; }
    bool zbuf() const { return kind == kAfb || (strap & 2); }
    bool dbl() const { return kind == kAfb || ((strap & 1) && (fbcfg0 & kFbcfg0ResMask) != kFbcfg0ResHigh); }

    // --- the bus ---

    uint32_t read(uint32_t off) {
        if (off >= kOffDfb24B && off < kOffDfb24B + 0x01000000u) return dfb(1, off - kOffDfb24B);
        if (off >= kOffDfb24 && off < kOffDfb24 + 0x01000000u) return dfb(0, off - kOffDfb24);
        if (off >= kOffSfb32 && off < kOffSfb32 + 0x01000000u) return sfb_read(off - kOffSfb32);
        if (off >= kOffFbc + kAfbTexOff && off < kOffFbc + 2 * kAfbTexOff) return tex_read(off - kOffFbc - kAfbTexOff);
        if (off >= kOffFbc && off < kOffFbc + kRegs) return fbc_read(off - kOffFbc);
        if (off >= kOffKregs && off < kOffKregs + 0x2000u) return kreg_read(off - kOffKregs);
        if (off >= kOffDac && off < kOffDac + 0x10u) return dac_read(off - kOffDac);
        fail("read of 0x%x", off);
        return 0;
    }
    uint8_t read8(uint32_t off) {
        if (off == kOffExp) return strap_reads++ ? strap : 0xff; // the first read of the strapping bits is wrong
        if (off >= kOffDfb8x && off < kOffDfb8x + 0x400000u) {
            const uint32_t x = (off - kOffDfb8x) % 2048, y = (off - kOffDfb8x) / 2048;
            return y < height ? static_cast<uint8_t>(px(0, y * 2048 + x) >> 24) : 0;
        }
        fail("byte read of 0x%x", off);
        return 0;
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= kOffDfb24B && off < kOffDfb24B + 0x01000000u) return dfb_write(1, off - kOffDfb24B, v);
        if (off >= kOffDfb24 && off < kOffDfb24 + 0x01000000u) return dfb_write(0, off - kOffDfb24, v);
        if (off >= kOffSfb32 && off < kOffSfb32 + 0x01000000u) return sfb_write(off - kOffSfb32, v);
        if (off >= kOffFbc && off < kOffFbc + kRegs) return fbc_write(off - kOffFbc, v);
        if (off >= kOffKregs && off < kOffKregs + 0x2000u) return kreg_write(off - kOffKregs, v);
        if (off >= kOffDac && off < kOffDac + 0x10u) return dac_write(off - kOffDac, v);
        fail("write of 0x%x", off);
    }
    uint64_t read64(uint32_t off) {
        if (off == kOffKregs + kKregSram) return 0; // the read back of the SRAM port
        return uint64_t{read(off)} << 32 | read(off + 4);
    }
    void write64(uint32_t off, uint64_t v) {
        if (off >= kOffKregs + kKregSram && off < kOffKregs + kKregSram + 64) return sram_write(off - kOffKregs - kKregSram, v);
        if (off >= kOffSfb32 && off < kOffSfb32 + 0x01000000u && (off & 7)) fail("unaligned 64-bit SFB store");
        write(off, static_cast<uint32_t>(v >> 32)), write(off + 4, static_cast<uint32_t>(v));
    }

    // Pixel i (y * 2048 + x) of buffer A (0) or B (1) as the engine word 0xXXBBGGRR
    uint32_t px(uint32_t p, size_t i) const { return abi::be32_to_cpu(mem[(p ? kOffDfb24B : kOffDfb24) / 4 + i]); }
    void px_set(uint32_t p, size_t i, uint32_t v) { mem[(p ? kOffDfb24B : kOffDfb24) / 4 + i] = abi::cpu_to_be32(v); }
    // Plane C as the depth (Z) and stencil (Y) of a pixel
    uint32_t z_at(uint32_t x, uint32_t y) const { return c[y * 2048 + x] & kZMax; }
    uint32_t y_at(uint32_t x, uint32_t y) const { return c[y * 2048 + x] >> 28; }
    // The buffer the DAC shows through the screen's window ID
    uint32_t shown(uint32_t wid) {
        const uint32_t v = dac[(pac2() ? kDacPac2Apwlut : kDacPac1Apwlut) + wid];
        if (v != dac[(pac2() ? kDacPac2Spwlut : kDacPac1Spwlut) + wid]) fail("active and shadow window lookup differ");
        return v & (pac2() ? kDacPac2WlutDb : kDacPac1WlutDb) ? 1 : 0;
    }

private:
    uint32_t strap_reads = 0, writes = 0, room = 0;
    // triangle setup
    struct Vtx { double x, y; int64_t r, g, b, a, z; };
    Vtx vtx[3]{};
    uint32_t nvtx = 0;
    // fast fills
    bool blk_primed = false, page_primed = false;
    uint32_t fast_seq = 0; // registers of the fast fill sequence so far

    template <typename... A> void fail(const char* fmt, A... args) const {
        char b[256];
        snprintf(b, sizeof(b), fmt, args...);
        if (error) error(b);
    }
    uint32_t R(uint32_t off) const { return reg[off / 4]; }

    uint32_t dfb(uint32_t p, uint32_t off) {
        const uint32_t x = off % kPitch / 4, y = off / kPitch;
        if (off & 3 || y >= height) return fail("DFB read 0x%x", off), 0u;
        if (p && !dbl()) fail("buffer B read without double buffering");
        return px(p, y * 2048 + x);
    }
    void dfb_write(uint32_t p, uint32_t off, uint32_t v) {
        const uint32_t x = off % kPitch / 4, y = off / kPitch;
        if (off & 3 || y >= height) return fail("DFB write 0x%x", off);
        if (p && !dbl()) fail("buffer B write without double buffering");
        const size_t i = y * 2048 + x;
        px_set(p, i, (px(p, i) & 0xff000000u) | (v & 0xffffffu)); // DFB24 keeps the window ID
    }

    // --- the pixel processor through SFB32 ---

    uint32_t sfb_read(uint32_t off) {
        const uint32_t x = off % kPitch / 4, y = off / kPitch;
        if (y >= height) return fail("SFB read 0x%x", off), 0u;
        busy_check("SFB read");
        switch (R(kRegFbc) & kFbcRbMask) {
        case kFbcRbA: return px(0, y * 2048 + x);
        case kFbcRbB: return px(1, y * 2048 + x);
        case kFbcRbC: return c[y * 2048 + x];
        default: return fail("SFB read without a read buffer"), 0u;
        }
    }
    void sfb_write(uint32_t off, uint32_t v) {
        const uint32_t x = off % kPitch / 4, y = off / kPitch;
        if (y >= height) return fail("SFB write 0x%x", off);
        busy_check("SFB write");
        const uint32_t fbcv = R(kRegFbc), pm = R(kRegPmask);
        if ((fbcv & kFbcWeMask) != kFbcWeForceOn) fail("SFB write without WE_FORCEON");
        for (uint32_t p = 0; p < 2; ++p) {
            if (!(fbcv & (kFbcWbA << p))) continue;
            const size_t i = y * 2048 + x;
            const uint32_t keep = ((fbcv & kFbcXeMask) == kFbcXeOn ? 0u : 0xff000000u) | ~pm;
            px_set(p, i, (px(p, i) & keep) | (v & ~keep));
        }
        if (fbcv & kFbcWbC) {
            uint32_t& d = c[y * 2048 + x];
            const uint32_t zm = (fbcv & kFbcZeMask) == kFbcZeOn ? R(kRegZpmask) & kZMax : 0u;
            const uint32_t ym = (fbcv & kFbcYeMask) == kFbcYeOn ? (R(kRegYpmask) & 0xfu) << 28 : 0u;
            d = (d & ~(zm | ym)) | (v & (zm | ym));
        }
    }
    void busy_check(const char* what) {
        if (writes) fail("%s with %u register writes the engine may not have done", what, writes);
    }

    // --- FBC registers ---

    uint32_t fbc_read(uint32_t off) {
        if (off == kRegUcsr) { // busy once after writes, the FIFO empty
            const uint32_t v = fifo | (writes ? kUcsrAllBusy : 0u);
            writes = 0, room = fifo;
            return v;
        }
        if (off == kRegAfbStatus) return afb() ? kAfbStatusIdle | 0x80u : 0u;
        if (off == kRegAfbFem) return afb() ? fem : 0u;
        return reg[off / 4];
    }

    static uint32_t merge2(uint32_t old, uint32_t v) { // two-bit fields of zero keep their value
        uint32_t m = (v | v >> 1) & 0x55555555u;
        m |= m << 1;
        return (old & ~m) | (v & m);
    }
    static uint32_t merge_edit(uint32_t old, uint32_t v) { // byte fields without their edit bit keep their value
        const uint32_t m = ((v & 0x80808080u) >> 7) * 0xffu;
        return (old & ~m) | (v & m);
    }

    bool state2(uint32_t off) const {
        return off == kRegDcss1 || off == kRegDcss2 || off == kRegDcss3 || off == kRegDcs2 || off == kRegDcs3 || off == kRegDcs4 ||
               off == kRegDcd2 || off == kRegDcd3 || off == kRegDcd4;
    }

    void fbc_write(uint32_t off, uint32_t v) {
        if (off == kRegUcsr) return; // clears errors
        if (++writes > (room > kFifoReserve ? room - kFifoReserve : 0u)) fail("FIFO overrun at register 0x%x", off);
        if (state2(off) && kind == kFfb1) return fail("FFB2 register 0x%x on an FFB1", off);
        if ((off == kRegStencil || off == kRegStencilCtl || off == kRegRawStencilCtl) && !stencil())
            return fail("stencil register 0x%x without stencil planes", off);
        if (off >= 0x1000 && off != kRegMer && !afb()) return fail("Elite3D register 0x%x on a Creator", off);
        if (afb() && !ucode_running && raster_trigger(off)) return fail("raster operation 0x%x on the boot microcode (locks up)", off);
        switch (off) {
        case kRegPpc: reg[off / 4] = merge2(reg[off / 4], v); break;
        case kRegFbc: // the buffer bits are taken as they are
            if (!(v & kFbcWbMask) && (v & kFbcRgbeMask) != kFbcRgbeOff) fail("FBC without a write buffer");
            reg[off / 4] = (v & kFbcWbMask) | merge2(reg[off / 4] & ~kFbcWbMask, v & ~kFbcWbMask);
            break;
        case kRegCmp: case kRegRop: reg[off / 4] = merge_edit(reg[off / 4], off == kRegRop ? v & 0xffffffu : v); break;
        case kRegDrawOp:
            if (v != kDrawTriangle && v != kDrawRectangle && v != kDrawFastFill && v != kDrawVscroll) fail("drawop %u", v);
            reg[off / 4] = v, nvtx = 0, fast_seq = 0;
            break;
        case kRegFg: reg[off / 4] = v, blk_primed = page_primed = false; break;
        case kRegFem: fem_write(v); break;
        case kRegAfbFloatCmd: case kRegAfbFloatLast: case kRegAfbTexEnd: float_write(off, v); break;
        case kRegAfbDlAddr: reg[off / 4] = v, clut_addr = v; break;
        case kRegStencilCtl: // the function in 18:16 as the X clip test, bit 19 always zero
            if (v & 0x8ffffu) fail("STENCILCTL 0x%x", v);
            reg[off / 4] = v;
            break;
        default: reg[off / 4] = v;
        }
        if (afb() && (off == kRegAfbSramAr)) sram_addr = 0;
        data(off, v);
    }
    static constexpr uint32_t kRegFem = kRegAfbFem;
    bool raster_trigger(uint32_t off) const {
        return off == kRegX || off == kRegRxf || off == kRegBw || off == kRegBx || off == kRegFont || off == kRegFontXy;
    }

    // --- drawing ---

    void data(uint32_t off, uint32_t v) {
        const uint32_t op = R(kRegDrawOp);
        if (op == kDrawFastFill && (off == kRegBy || off == kRegDy || off == kRegDx || off == kRegBh || off == kRegBw || off == kRegBx))
            return fast(off, v);
        if (off == kRegRyf || off == kRegRxf || off == kRegY || off == kRegX) return vertex(off, v);
        if (off == kRegBw && op == kDrawRectangle) return rect(R(kRegBx), R(kRegBy), v, R(kRegBh));
        if (off == kRegBw && op == kDrawVscroll) return vscroll(v);
        if (off == kRegFont) return font(v);
    }

    void vertex(uint32_t off, uint32_t v) {
        if (R(kRegDrawOp) != kDrawTriangle) return fail("vertex without DRAWOP TRIANGLE");
        if (off == kRegRyf) nvtx = 0;
        if (off == kRegY || off == kRegRyf) return;
        if ((off == kRegRxf) != (nvtx == 0)) return fail("triangle without RYF/RXF for its first vertex");
        if (nvtx >= 3) return fail("triangle strips are not modelled");
        Vtx& t = vtx[nvtx++];
        t.x = static_cast<int32_t>(v) / 65536.0, t.y = static_cast<int32_t>(R(off == kRegRxf ? kRegRyf : kRegY)) / 65536.0;
        t.r = R(kRegRed), t.g = R(kRegGreen), t.b = R(kRegBlue), t.a = R(kRegAlpha), t.z = R(kRegZ);
        if (nvtx == 3) triangle();
    }

    // Fragment of pixel (x, y) with colour 0xAABBGGRR from the vertices or FG, z in 28 bits
    void fragment(uint32_t x, uint32_t y, uint32_t abgr, uint32_t z) {
        const uint32_t ppc = R(kRegPpc), fbcv = R(kRegFbc), cmp = R(kRegCmp);
        const uint32_t mn = R(kRegVclipMin), mx = R(kRegVclipMax); // the view clip limits rectangles too
        if (x < (mn & 0xffff) || y < mn >> 16 || x > (mx & 0xffff) || y > mx >> 16) return;
        if ((ppc & kPpcApeMask) == kPpcApeEnable && !(R(kRegPattern0 + (y & 31) * 4) >> (31 - (x & 31)) & 1)) return;
        const uint32_t i = y * 2048 + x;
        const bool abe = (ppc & kPpcAbeMask) == kPpcAbeEnable;
        uint32_t alpha = abgr >> 24;
        if ((ppc & 0xcu) == kPpcXsConst) alpha = R(kRegFg) >> 24;
        // the X clip tests the X channel: alpha with the blend unit
        const uint32_t xc = R(kRegXclip);
        if (xc & 0x70000) {
            if (!abe) fail("X clip test without the blend unit (tests the window ID)");
            if (!test(xc >> 16 & 7, alpha, xc & 0xff)) return;
        }
        // stencil and depth
        uint32_t& cw = c[i];
        const uint32_t sy = cw >> 28, sz = cw & kZMax;
        bool spass = true;
        const bool stest = (cmp >> 24) == 0x82;
        if (stest || (cmp >> 24) != 0x80) {
            if ((cmp >> 24) != 0x82) fail("C match compare 0x%x", cmp >> 24);
            if (!(fbcv & kFbcWbC)) fail("stencil test without plane C");
            const uint32_t sc = R(kRegStencilCtl), m = R(kRegStencil) >> 20 & 0xf;
            spass = test(sc >> 16 & 7, R(kRegConstY) & m & 0xf, sy & m);
        }
        const uint32_t mc = cmp >> 16 & 0xff;
        bool zpass = true;
        if (mc != 0x80) {
            if (!(mc & 0x80)) fail("magnitude compare without its edit bit");
            if (!(fbcv & kFbcWbC)) fail("depth test without plane C");
            zpass = test(mc & 7, z, sz) || (mc & 7) == 0;
        }
        if ((cmp & 0xffff) != 0x8080) fail("window ID compare 0x%x (the screen is one window)", cmp & 0xffff);
        uint32_t ny = sy;
        const bool ywrite = (fbcv & kFbcWbC) && (fbcv & kFbcYeMask) != kFbcYeOff && stencil();
        if (ywrite && (fbcv & kFbcYeMask) != kFbcYeMask && (fbcv & kFbcYeMask) != kFbcYeOn) fail("YE 0x%x", fbcv & kFbcYeMask);
        if (ywrite && (cmp >> 24) == 0x82) {
            const uint32_t sc = R(kRegStencilCtl), op = !spass ? sc >> 28 : !zpass ? sc >> 24 & 0xf : sc >> 20 & 0xf;
            ny = stencil_op(op & 0xf, sy, R(kRegConstY) & 0xf);
        } else if (ywrite) {
            const uint32_t sc = R(kRegStencilCtl);
            ny = (sc >> 20 & 0xf) == 3 ? R(kRegConstY) & 0xf : sy;
        }
        if (ywrite) {
            const uint32_t ym = R(kRegYpmask) & 0xf;
            cw = (cw & ~(ym << 28)) | (ny & ym) << 28;
        }
        if (!spass || !zpass) return;
        if ((fbcv & kFbcWbC) && (fbcv & kFbcZeMask) == kFbcZeOn) {
            const uint32_t zm = R(kRegZpmask) & kZMax;
            cw = (cw & ~zm) | (z & zm);
        }
        const bool rgb = (fbcv & kFbcRgbeMask) == kFbcRgbeOn, xw = (fbcv & kFbcXeMask) == kFbcXeOn;
        if (!rgb && (fbcv & kFbcRgbeMask) != kFbcRgbeOff) fail("RGBE 0x%x", fbcv & kFbcRgbeMask);
        if (xw && (ppc & 0xc) != kPpcXsWid) fail("X writes of another source than the window ID");
        if (!rgb && !xw) return;
        uint32_t src = abgr & 0xffffffu;
        if ((ppc & kPpcDceMask) == kPpcDceEnable) src = depth_cue(src, z);
        for (uint32_t p = 0; p < 2; ++p) {
            if (!(fbcv & (kFbcWbA << p))) continue;
            if (p && !dbl()) fail("buffer B without double buffering");
            const uint32_t d = px(p, i);
            uint32_t col = src;
            if (abe) col = blend(col, alpha, d);
            col = rop(R(kRegRop) & 0xff, col, d) & 0xffffffu;
            const uint32_t pm = rgb ? R(kRegPmask) & 0xffffffu : 0u;
            uint32_t nx = d >> 24;
            if (xw) nx = (nx & ~R(kRegXpmask)) | (R(kRegWid) & R(kRegXpmask) & 0xff);
            px_set(p, i, (nx & 0xff) << 24 | (d & ~pm & 0xffffffu) | (col & pm));
        }
    }
    static bool test(uint32_t code, uint32_t a, uint32_t b) { // a OP b: always, gt, eq, ge, never, le, ne, lt
        switch (code) {
        case 0: return true;
        case 1: return a > b;
        case 2: return a == b;
        case 3: return a >= b;
        case 4: return false;
        case 5: return a <= b;
        case 6: return a != b;
        default: return a < b;
        }
    }
    static uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op) {
        case 0: return 0;
        case 1: return s;
        case 2: return ~s & 0xf;
        case 3: return ref;
        case 4: return s < 15 ? s + 1 : 15;
        case 5: return s ? s - 1 : 0;
        default: return s;
        }
    }
    uint32_t blend(uint32_t s, uint32_t alpha, uint32_t d) const {
        const uint32_t bc = R(kRegBlendc);
        auto f = [&](uint32_t code) { return code == 0 ? 0.0 : code == 1 ? 1.0 : code == 2 ? 1.0 - alpha / 255.0 : alpha / 255.0; };
        const double fs = f(bc & 3), fd = f(bc >> 2 & 3);
        uint32_t r = 0;
        for (uint32_t k = 0; k < 24; k += 8) {
            const double v = (s >> k & 255) * fs + (d >> k & 255) * fd;
            r |= static_cast<uint32_t>(std::min(255.0, std::floor(v + 0.5))) << k;
        }
        return r;
    }
    static uint32_t rop(uint32_t code, uint32_t s, uint32_t d) {
        switch (code & 15) {
        case 0: return 0;
        case 1: return s & d;
        case 2: return s & ~d;
        case 3: return s;
        case 4: return ~s & d;
        case 5: return d;
        case 6: return s ^ d;
        case 7: return s | d;
        case 8: return ~(s | d);
        case 9: return ~(s ^ d);
        case 10: return ~d;
        case 11: return s | ~d;
        case 12: return ~s;
        case 13: return ~s | d;
        case 14: return ~(s & d);
        default: return ~0u;
        }
    }
    uint32_t depth_cue(uint32_t col, uint32_t z) const {
        if (!afb()) fail("depth cue on a Creator");
        const uint32_t dz[5] = {R(kRegDczf), R(kRegDczb), R(kRegDcd2), R(kRegDcd3), R(kRegDcd4)};
        const uint32_t ds[5] = {R(kRegDcsf), R(kRegDcsb), R(kRegDcs2), R(kRegDcs3), R(kRegDcs4)};
        const double f = depth_cue_factor(dz, ds, z);
        const uint32_t c1 = R(kRegBlendc1), c2 = R(kRegBlendc2);
        uint32_t r = 0;
        for (uint32_t k = 0; k < 3; ++k) {
            const int fog = static_cast<int>(c2 >> (9 * k) & 0x1ff);
            if (((c1 >> (9 * k)) & 0x1ff) != (static_cast<uint32_t>(-fog) & 0x1ff)) fail("BLENDC1 is not the negated fog colour");
            const double v = f * (static_cast<int>(col >> (8 * k) & 255) - fog) + fog;
            r |= static_cast<uint32_t>(std::clamp(std::floor(v + 0.5), 0.0, 255.0)) << (8 * k);
        }
        return r;
    }

    // Edge functions with the top-left rule, sample (x, y + 1/8), colours and z linear on the screen
    void triangle() {
        ++triangles;
        const uint32_t ppc = R(kRegPpc);
        if ((ppc & kPpcVceMask) != kPpcVce3d) fail("triangle without the 3D view clip");
        const Vtx &p0 = vtx[0], &p1 = vtx[1], &p2 = vtx[2];
        const double area = (p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y);
        if (area == 0) return;
        const double s = area > 0 ? 1 : -1;
        auto edge = [&](const Vtx& u, const Vtx& w, double x, double y) { return s * ((w.x - u.x) * (y - u.y) - (w.y - u.y) * (x - u.x)); };
        auto inside = [&](const Vtx& u, const Vtx& w, double e) {
            if (e > 0) return true;
            if (e < 0) return false;
            const double dx = s * (w.x - u.x), dy = s * (w.y - u.y); // top edges and left edges own their pixels
            return dy < 0 || (dy == 0 && dx > 0) ? true : false;
        };
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({p0.x, p1.x, p2.x})))), x1 = std::min<int>(2047, static_cast<int>(std::ceil(std::max({p0.x, p1.x, p2.x}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({p0.y, p1.y, p2.y})) - 1)), y1 = std::min<int>(static_cast<int>(height) - 1, static_cast<int>(std::ceil(std::max({p0.y, p1.y, p2.y}))));
        const bool flat = (ppc & kPpcCsMask) == kPpcCsConst;
        if ((ppc & kPpcZsMask) != kPpcZsVar) fail("triangle with constant Z");
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const double sx = x, sy = y + 0.125;
                const double e0 = edge(p1, p2, sx, sy), e1 = edge(p2, p0, sx, sy), e2 = edge(p0, p1, sx, sy);
                if (!inside(p1, p2, e0) || !inside(p2, p0, e1) || !inside(p0, p1, e2)) continue;
                const double l0 = e0 / (s * area), l1 = e1 / (s * area), l2 = 1 - l0 - l1;
                auto lerp = [&](int64_t a0, int64_t a1, int64_t a2) { return a0 * l0 + a1 * l1 + a2 * l2; };
                auto c8 = [&](int64_t a0, int64_t a1, int64_t a2) {
                    return static_cast<uint32_t>(std::clamp(std::floor(lerp(a0, a1, a2) / 1073741824.0 * 255.0 + 0.5), 0.0, 255.0));
                };
                const uint32_t abgr = flat ? R(kRegFg)
                                           : c8(p0.a, p1.a, p2.a) << 24 | c8(p0.b, p1.b, p2.b) << 16 | c8(p0.g, p1.g, p2.g) << 8 | c8(p0.r, p1.r, p2.r);
                const double zf = lerp(p0.z, p1.z, p2.z) / 4.0;
                fragment(x, y, abgr, static_cast<uint32_t>(std::clamp(std::floor(zf + 0.5), 0.0, double{kZMax})));
            }
    }

    void rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        ++rects;
        const uint32_t ppc = R(kRegPpc);
        if ((ppc & kPpcCsMask) != kPpcCsConst || (ppc & kPpcZsMask) != kPpcZsConst) fail("rectangle without constant colour and Z");
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i)
                if (x + i < 2048 && y + j < height) fragment(x + i, y + j, R(kRegFg), R(kRegConstZ) & kZMax);
    }

    void vscroll(uint32_t w) {
        ++scrolls;
        const uint32_t sx = R(kRegBx), sy = R(kRegBy), dx = R(kRegDx), dy = R(kRegDy), h = R(kRegBh), fbcv = R(kRegFbc);
        if ((R(kRegRop) & 0xff) != 0x85) fail("VSCROLL without ROP OLD");
        if (sx != dx) fail("VSCROLL to another column");
        if (sy + h > height || dy + h > height || sx + w > 2048) return fail("VSCROLL outside the screen");
        const uint32_t pm = R(kRegPmask) & 0xffffffu;
        for (uint32_t p = 0; p < 2; ++p) {
            if (!(fbcv & (kFbcWbA << p))) continue;
            if ((fbcv & kFbcRbMask) != (p ? kFbcRbB : kFbcRbA)) fail("VSCROLL between buffers");
            std::vector<uint32_t> tmp(size_t{w} * h);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) tmp[size_t{j} * w + i] = px(p, (sy + j) * 2048 + sx + i);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) {
                    const size_t k = (dy + j) * 2048 + dx + i;
                    px_set(p, k, (px(p, k) & ~pm) | (tmp[size_t{j} * w + i] & pm));
                }
        }
    }

    void font(uint32_t bits) {
        ++font_rows;
        const uint32_t xy = R(kRegFontXy), n = R(kRegFontW), ppc = R(kRegPpc);
        if (!n || n > 32) return fail("FONTW %u", n);
        const bool opaque = (ppc & 0x300) == kPpcTbeOpaque;
        for (uint32_t i = 0; i < n; ++i) {
            const bool on = bits >> (31 - i) & 1;
            if (on || opaque) fragment((xy & 0xffff) + i, xy >> 16, on ? R(kRegFg) : R(kRegBg), 0);
        }
        const uint32_t inc = R(kRegFontInc);
        reg[kRegFontXy / 4] = (((xy >> 16) + (inc >> 16)) & 0xffff) << 16 | (((xy & 0xffff) + (inc & 0xffff)) & 0xffff);
    }

    // Sun's fast fill protocol: colour block (and page) primed after FG, then block or page fills
    void fast(uint32_t off, uint32_t v) {
        if (!(fbcfg0 & kFbcfg0ResStd) || (fbcfg0 & kFbcfg0ResMask) != kFbcfg0ResStd) fail("fast fill outside the standard resolution");
        static constexpr uint32_t kOrder[5] = {kRegBy, kRegDy, kRegDx, kRegBh, kRegBw};
        if (fast_seq == 0 && off != kRegBy) return fail("fast fill register 0x%x before BY", off);
        if (fast_seq && fast_seq < 4 && off != kOrder[fast_seq]) return fail("fast fill register 0x%x out of order", off);
        ++fast_seq;
        if (fast_seq < 5) return;
        fast_seq = 0;
        const uint32_t by = R(kRegBy), dy = R(kRegDy), dx = R(kRegDx), bh = R(kRegBh);
        if (by == kByColorBlk) {
            if (off != kRegBw || dx || dy || bh != 4 || v != 0x20) return fail("colour block prime");
            blk_primed = true;
            return;
        }
        if (by == kByColorPage) {
            if (off != kRegBw || dx || dy || bh != kPageH || v != 4 * kPageW) return fail("colour page prime");
            if (!blk_primed) fail("colour page primed before the block");
            page_primed = true;
            return;
        }
        clear_state(by == kByPage);
        if (by == kByBlock) {
            if (!blk_primed) return fail("block fill without the colour block");
            ++block_fills;
            plain_fill(dx, dy, v - (dx & 7), bh - (dy & 3), false);
        } else if (by == kByPage) {
            if (!page_primed) return fail("page fill without the colour page");
            if (off != kRegBx || dx % kPageW || dy % kPageH || v % kPageW || bh % kPageH) return fail("page fill not aligned");
            ++page_fills;
            plain_fill(dx, dy, v, bh, true);
        } else {
            fail("fast fill BY %u", by);
        }
    }
    void clear_state(bool page) {
        const uint32_t fbcv = R(kRegFbc), ppc = R(kRegPpc);
        uint32_t m = (kPpcFill | kPpcFill >> 1) & 0x55555555u;
        if ((ppc & (m | m << 1)) != kPpcFill) fail("fast fill with PPC 0x%x", ppc);
        if (R(kRegCmp) != kCmpAllAlways || (R(kRegRop) & 0xffffff) != kRopAllNew || R(kRegPmask) != ~0u || R(kRegXclip))
            fail("fast fill without Sun's clear state");
        const uint32_t en[4] = {fbcv & kFbcRgbeMask, fbcv & kFbcZeMask, fbcv & kFbcYeMask, fbcv & kFbcXeMask};
        if ((en[0] != kFbcRgbeOn && en[0] != kFbcRgbeOff) || (en[1] != kFbcZeOn && en[1] != kFbcZeOff) ||
            (en[2] != kFbcYeOn && en[2] != kFbcYeOff) || (en[3] != kFbcXeOn && en[3] != kFbcXeOff))
            fail("fast fill enables other than 10 and 01");
        if (page && (en[3] != kFbcXeOn || R(kRegXpmask) != 0xff)) fail("page fill without X writes");
        if (page && (((fbcv & (kFbcWbA | kFbcWbB)) && en[0] != kFbcRgbeOn) || ((fbcv & kFbcWbC) && (en[1] != kFbcZeOn || en[2] != kFbcYeOn))))
            fail("page fill of planes it does not write completely");
        if (stencil() && R(kRegStencilCtl) != (en[2] == kFbcYeOn ? kStencilCtlReplace : kStencilCtlOff)) fail("fast fill stencil control");
    }
    // Block fills honour the plane enables, page fills write every plane in WB (X from the WID register); neither
    // honours a mask or a clip
    void plain_fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool page) {
        const uint32_t fbcv = R(kRegFbc);
        if (x + w > 2048 || y + h > height) return fail("fast fill outside the planes");
        for (uint32_t j = y; j < y + h; ++j)
            for (uint32_t i = x; i < x + w; ++i) {
                const uint32_t k = j * 2048 + i;
                for (uint32_t p = 0; p < 2; ++p) {
                    if (!(fbcv & (kFbcWbA << p))) continue;
                    const uint32_t d = px(p, k), xv = page || (fbcv & kFbcXeMask) == kFbcXeOn ? R(kRegWid) & 0xff : d >> 24;
                    px_set(p, k, xv << 24 | ((fbcv & kFbcRgbeMask) == kFbcRgbeOn ? R(kRegFg) & 0xffffffu : d & 0xffffffu));
                }
                if (fbcv & kFbcWbC) {
                    uint32_t& d = c[k];
                    if ((fbcv & kFbcZeMask) == kFbcZeOn) d = (d & ~kZMax) | (R(kRegConstZ) & kZMax);
                    if ((fbcv & kFbcYeMask) == kFbcYeOn) d = (d & kZMax) | (R(kRegConstY) & 0xf) << 28;
                }
            }
    }

    // --- DAC ---

    uint32_t dac_read(uint32_t off) {
        if (off == kDacValue) return dac[dac_addr++];
        if (off == kDacValue2) return dac[0x10000u + dac_addr2++];
        return 0;
    }
    void dac_write(uint32_t off, uint32_t v) {
        if (off == kDacType) dac_addr = v;
        else if (off == kDacType2) dac_addr2 = v;
        else if (off == kDacValue) dac[dac_addr++] = v;
        else dac[0x10000u + dac_addr2++] = v;
    }

    // --- Elite3D float processors ---

    uint32_t kreg_read(uint32_t off) {
        if (off == kKregAscr) return floats | ascr;
        if (off == kKregKcsr) return kcsr;
        fail("kernel register read 0x%x", off);
        return 0;
    }
    void kreg_write(uint32_t off, uint32_t v) {
        if (!afb()) return fail("kernel register write on a Creator");
        if (off == kKregAscr) {
            if (v == kAscrStop) {
                if (R(kRegAfbFem) != floats || fem != floats) fail("floats stopped with FEM 0x%x", fem);
                stopped = true, ucode_running = false;
            } else if (v == kAscrRestart) {
                if (!stopped || fem != floats) fail("floats restarted without the stop or all floats enabled");
                for (uint32_t f = 0; f < 6; ++f)
                    if (floats >> f & 1 && sram[f] != sram[0]) fail("float %u has another microcode", f);
                if (sram[0].empty() || (kcsr & 0x555) != 0x41) fail("restart before the microcode or KCSR 0x41");
                stopped = false, ucode_running = !sram[0].empty();
            }
            return;
        }
        if (off == kKregKcsr) kcsr = v;
    }
    void fem_write(uint32_t v) {
        if (!afb()) return;
        if ((v & ~floats) || (!stopped && v != floats && ucode_running)) fail("FEM 0x%x while the floats run", v);
        fem = v, reg[kRegAfbFem / 4] = v;
    }
    void sram_write(uint32_t off, uint64_t v) {
        if (!stopped) return fail("SRAM write while the floats run");
        // the two words of each double word arrive swapped
        const uint32_t w0 = static_cast<uint32_t>(v), w1 = static_cast<uint32_t>(v >> 32);
        for (uint32_t f = 0; f < 6; ++f) {
            if (!(fem >> f & 1)) continue;
            std::vector<uint32_t>& s = sram[f];
            const size_t at = sram_addr + off / 4;
            if (s.size() < at + 2) s.resize(at + 2);
            s[at] = w0, s[at + 1] = w1;
        }
        if (off == 56) sram_addr += 16;
    }
    void float_write(uint32_t off, uint32_t v) {
        if (!afb() || !ucode_running) return fail("float command without the microcode");
        const uint32_t inmode = R(kRegAfbInMode);
        if (inmode == 0x3e) { // texture download: the colour table
            if (off == kRegAfbFloatLast) return fail("download packet ends at the command end port");
            clut[clut_addr++ % 256] = v;
            return;
        }
        if (inmode != 0x17) return fail("float command in INMODE 0x%x", inmode);
        fcmd.push_back(v);
        if (off == kRegAfbFloatCmd) return;
        if (off == kRegAfbTexEnd && !(fcmd.size() == 2 && fcmd[0] == kAfbTexLoadEnd)) fail("texture load end");
        if (fcmd.size() < 2) fail("float command without data");
        float_ops.push_back(fcmd[0] << 16 | static_cast<uint32_t>(fcmd.size() - 1));
        fcmd.clear();
    }
    uint32_t tex_read(uint32_t off) {
        if (!afb()) return fail("texture memory read on a Creator"), 0u;
        return off >= 0x1000 && off < 0x1400 ? clut[(off - 0x1000) / 4] : 0u;
    }
};

} // namespace emu
