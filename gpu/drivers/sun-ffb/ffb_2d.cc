// Sun FFB/AFB: FBC FIFO and register state, fills (also 3D-RAM block and page fills), copies, text
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sun-ffb/ffb_internal.h"
#include "usr/usr.h"

namespace fb::ffb {

namespace {

void clear_errors(FfbDev& d, uint32_t ucsr) {
    if (ucsr & kUcsrAllErrors) wr(fbc(d) + kRegUcsr, kUcsrAllErrors);
}

// Full-screen view clip: it limits rectangles even with VCE_DISABLE
void full_clip(FfbDev& d) {
    set(d, kRegVclipMin, 0);
    set(d, kRegVclipMax, 0x7fff7fffu);
}

// 2D in one plane: constant colour, no tests, X (the window ID) kept
bool state_2d(FfbDev& d, uint32_t plane, uint32_t ppc_cs, uint32_t rop) {
    if (!fifo_reserve(d, 12)) return false;
    set(d, kRegPpc, kPpcRaw | kPpcZsConst | ppc_cs);
    set(d, kRegFbc, fbc_wb(plane) | fbc_rb(plane) | kFbcRaw | kFbcRgbeOn);
    set(d, kRegRop, rop);
    set(d, kRegPmask, 0x00ffffffu);
    set(d, kRegCmp, kCmpAllAlways);
    set(d, kRegXclip, 0);
    set(d, kRegXpmask, 0);
    set(d, kRegWid, d.wid);
    full_clip(d);
    return true;
}

bool fast_prime(FfbDev& d, bool page) {
    static constexpr uint32_t kPrime[][2] = {
        {kRegDrawOp, kDrawFastFill}, {kRegBy, kByColorBlk}, {kRegDy, 0}, {kRegDx, 0}, {kRegBh, 4}, {kRegBw, 0x20},
        {kRegBy, kByColorPage}, {kRegDy, 0}, {kRegDx, 0}, {kRegBh, kPageH}, {kRegBw, 4 * kPageW},
    };
    const uint32_t n = page ? 11u : 6u;
    if (!fifo_reserve(d, n + 1)) return false;
    put(d, kRegFg, d.shadow[kRegFg / 4]); // FG again: the fill colour of the blocks
    for (uint32_t i = 0; i < n; ++i) put(d, kPrime[i][0], kPrime[i][1]);
    return true;
}

// Block fill: DX/DY unaligned, the alignment remainder added to BH and BX (BW when more follow)
bool fast_block(FfbDev& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool go) {
    if (!fifo_reserve(d, 5)) return false;
    put(d, kRegBy, kByBlock);
    put(d, kRegDy, y);
    put(d, kRegDx, x);
    put(d, kRegBh, h + (y & 3u));
    put(d, go ? kRegBx : kRegBw, w + (x & 7u));
    return true;
}

// Sun's page_fill_std: the page aligned part, then the border strips with the colour block primed again
bool fast_page(FfbDev& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px0, uint32_t py0, uint32_t pw,
               uint32_t ph) {
    if (!fifo_reserve(d, 5)) return false;
    put(d, kRegBy, kByPage);
    put(d, kRegDy, py0);
    put(d, kRegDx, px0);
    put(d, kRegBh, ph);
    put(d, kRegBx, pw);
    uint32_t s[4][4], n = 0;
    auto strip = [&](uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh) { s[n][0] = sx, s[n][1] = sy, s[n][2] = sw, s[n++][3] = sh; };
    if (px0 > x) strip(x, y, px0 - x, h);
    if (x + w > px0 + pw) strip(px0 + pw, y, x + w - px0 - pw, h);
    if (py0 > y) strip(px0, y, pw, py0 - y);
    if (y + h > py0 + ph) strip(px0, py0 + ph, pw, y + h - py0 - ph);
    if (!n) return true;
    if (!fifo_reserve(d, 5)) return false;
    put(d, kRegBy, kByColorBlk), put(d, kRegDy, 0), put(d, kRegDx, 0), put(d, kRegBh, 4), put(d, kRegBw, 0x20);
    for (uint32_t i = 0; i < n; ++i)
        if (!fast_block(d, s[i][0], s[i][1], s[i][2], s[i][3], i + 1 == n)) return false;
    return true;
}

void sfb_read_row(uintptr_t s, uint32_t* buf, uint32_t w) {
    uint32_t i = 0;
    if ((s & 4u) && w) buf[i++] = rd(s);
    for (; i + 1 < w; i += 2) {
        const uint64_t v = rd64(s + i * 4u);
        buf[i] = static_cast<uint32_t>(v >> 32), buf[i + 1] = static_cast<uint32_t>(v);
    }
    if (i < w) buf[i] = rd(s + i * 4u);
}

void sfb_write_row(uintptr_t dst, const uint32_t* buf, uint32_t w) {
    uint32_t i = 0;
    if ((dst & 4u) && w) wr(dst, buf[i++]);
    for (; i + 1 < w; i += 2) wr64(dst + i * 4u, uint64_t{buf[i]} << 32 | buf[i + 1]);
    if (i < w) wr(dst + i * 4u, buf[i]);
}

// SFB read-ahead along rows: FFB2 and FFB2+ only, the Elite3D locks up with it
bool read_ahead(FfbDev& d, bool on) {
    if (d.kind != Board::kFfb2 && d.kind != Board::kFfb2Plus) return true;
    if (!fifo_reserve(d, 1)) return false;
    put(d, kRegMer, on ? kMerEira : kMerDra);
    return wait_idle(d);
}

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    FfbDev& d = dev_of(self);
    Spot s;
    if (!accel(d) || !w || !h || !spot_of(d, off, pitch_px * 4u, x + w, y + h, s)) return false;
    return fill(d, s.plane, s.x + x, s.y + y, w, h, engine_px(rgb), true);
}

bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    FfbDev& d = dev_of(self);
    Spot s;
    if (!accel(d) || bytes != 4 || !w || !h || !spot_of(d, a.off, a.pitch, a.x + w, a.y + h, s)) return false;
    return fill(d, s.plane, s.x + a.x, s.y + a.y, w, h, engine_px(pixel), true);
}

bool hw_blit_2d(FbDev* self, uint32_t doff, uint32_t soff, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h) {
    FfbDev& d = dev_of(self);
    Spot ds, ss;
    if (!accel(d) || !w || !h || !spot_of(d, doff, pitch_px * 4u, dx + w, dy + h, ds) ||
        !spot_of(d, soff, pitch_px * 4u, sx + w, sy + h, ss))
        return false;
    ds.x += dx, ds.y += dy, ss.x += sx, ss.y += sy;
    return copy(d, ds, ss, w, h);
}

bool hw_copy_area(FbDev* self, const Area& da, const Area& sa, uint32_t w, uint32_t h, uint32_t bytes) {
    FfbDev& d = dev_of(self);
    Spot ds, ss;
    if (!accel(d) || bytes != 4 || !w || !h || !spot_of(d, da.off, da.pitch, da.x + w, da.y + h, ds) ||
        !spot_of(d, sa.off, sa.pitch, sa.x + w, sa.y + h, ss))
        return false;
    ds.x += da.x, ds.y += da.y, ss.x += sa.x, ss.y += sa.y;
    return copy(d, ds, ss, w, h);
}

// The font engine: rows of up to 32 bits, 0 bits in BG (opaque)
bool hw_blit_mono1bpp(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg,
                      uint32_t bg, const uint8_t* bits, size_t bits_len) {
    FfbDev& d = dev_of(self);
    Spot s;
    const uint32_t stride = w / 8u;
    if (!accel(d) || !bits || !w || !h || (w & 7u) || bits_len < size_t{stride} * h ||
        !spot_of(d, off, pitch_px * 4u, x + w, y + h, s) || !state_2d(d, s.plane, kPpcCsConst, kRopAllNew))
        return false;
    if (!fifo_reserve(d, 5)) return false;
    set(d, kRegPpc, kPpcRaw | kPpcZsConst | kPpcCsConst | kPpcTbeOpaque);
    set(d, kRegFg, engine_px(fg));
    set(d, kRegBg, engine_px(bg));
    set(d, kRegFontInc, 1u << 16);
    set(d, kRegDrawOp, kDrawRectangle);
    for (uint32_t c = 0; c < w; c += 32) {
        const uint32_t n = w - c < 32u ? w - c : 32u, bytes = (n + 7u) / 8u;
        if (!fifo_reserve(d, 2)) return false;
        set(d, kRegFontW, n);
        put(d, kRegFontXy, (s.y + y) << 16 | (s.x + x + c));
        for (uint32_t r = 0; r < h; ++r) {
            const uint8_t* p = bits + size_t{r} * stride + c / 8u;
            uint32_t v = 0;
            for (uint32_t b = 0; b < bytes; ++b) v |= uint32_t{p[b]} << (24u - 8u * b);
            if (!fifo_reserve(d, 1)) return false;
            put(d, kRegFont, v);
        }
    }
    ++d.n_fills;
    return true;
}

// Whole rows of a plane: the visible part of them
bool hw_vram_clear(FbDev* self, uint64_t off, uint64_t bytes) {
    FfbDev& d = dev_of(self);
    const uint64_t plane_bytes = uint64_t{kPitch} * d.base.height;
    const uint32_t plane = off >= kVramB ? 1u : 0u;
    const uint64_t rel = off - (plane ? kVramB : 0u);
    if (!accel(d) || (plane && !(d.caps & kCapDouble)) || rel % kPitch || bytes % kPitch || rel + bytes > plane_bytes || !bytes)
        return false;
    return fill(d, plane, 0, static_cast<uint32_t>(rel / kPitch), d.base.width, static_cast<uint32_t>(bytes / kPitch), 0, true);
}

void hw_wait_idle(FbDev* self) { (void)wait_idle(dev_of(self)); }

} // namespace

bool fifo_reserve(FfbDev& d, uint32_t n) {
    if (d.fifo >= n) {
        d.fifo -= n;
        return true;
    }
    for (uint32_t i = 0; i < kSpin; ++i) {
        const uint32_t ucsr = fbc_rd(d, kRegUcsr);
        const uint32_t room = (ucsr & kUcsrFifoMask) > kFifoReserve ? (ucsr & kUcsrFifoMask) - kFifoReserve : 0u;
        if (room >= n) {
            d.fifo = room - n;
            return true;
        }
        clear_errors(d, ucsr);
    }
    ++d.lost, d.fifo = 0;
    return false;
}

bool wait_idle(FfbDev& d) {
    if (!afb_drain(d)) return false;
    for (uint32_t i = 0; i < kSpin; ++i) {
        const uint32_t ucsr = fbc_rd(d, kRegUcsr);
        if (!(ucsr & kUcsrAllBusy)) {
            d.fifo = (ucsr & kUcsrFifoMask) > kFifoReserve ? (ucsr & kUcsrFifoMask) - kFifoReserve : 0u;
            return true;
        }
        clear_errors(d, ucsr);
    }
    ++d.lost, d.fifo = 0;
    return false;
}

void put(FfbDev& d, uint32_t off, uint32_t v) {
    wr(fbc(d) + off, v);
    if (off < kRegs) d.shadow[off / 4] = v, d.known[off / 4] = 1;
}

void set(FfbDev& d, uint32_t off, uint32_t v) {
    if (off < kRegs && d.known[off / 4] && d.shadow[off / 4] == v) return;
    put(d, off, v);
}

void forget_regs(FfbDev& d) {
    for (uint8_t& k : d.known) k = 0;
}

bool spot_of(const FfbDev& d, uint64_t off, uint32_t pitch, uint32_t w, uint32_t h, Spot& s) {
    const uint64_t plane_bytes = uint64_t{kPitch} * d.base.height;
    s.plane = off >= kVramB ? 1u : 0u;
    if (s.plane && !(d.caps & kCapDouble)) return false;
    const uint64_t rel = off - (s.plane ? kVramB : 0u);
    if (pitch != kPitch || rel >= plane_bytes || (rel & 3u)) return false;
    s.x = static_cast<uint32_t>(rel % kPitch / 4u), s.y = static_cast<uint32_t>(rel / kPitch);
    return s.x + w <= d.base.width && s.y + h <= d.base.height;
}

bool raw_setup(FfbDev& d, uint32_t fbcv, uint32_t ppc, uint32_t pmask) {
    if (!wait_idle(d) || !fifo_reserve(d, 12)) return false;
    set(d, kRegPpc, ppc);
    set(d, kRegFbc, fbcv);
    set(d, kRegWid, d.wid);
    set(d, kRegXclip, 0);
    set(d, kRegCmp, kCmpAllAlways);
    set(d, kRegRop, kRopAllNew);
    set(d, kRegPmask, pmask);
    set(d, kRegXpmask, 0);
    set(d, kRegZpmask, kZMax);
    full_clip(d);
    return wait_idle(d);
}

// 0 rectangle, 1 block fill, 2 page fill
uint32_t fast_fill_mode(const FfbDev& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!(d.caps & kCapFastFill) || w * h < kFillSmall) return 0;
    const uint32_t px0 = (x + kPageW - 1u) / kPageW * kPageW, px1 = (x + w) / kPageW * kPageW;
    const uint32_t py0 = (y + kPageH - 1u) & ~(kPageH - 1u), py1 = (y + h) & ~(kPageH - 1u);
    return px1 > px0 && py1 > py0 && (px1 - px0) * (py1 - py0) >= kPageSmall ? 2u : 1u;
}

// A rectangle of the planes and enables in fbcv with FG, CONSTZ and CONSTY as they are set. Fast fills when fast_ok and
// the fill overwrites with constants and full masks; the page fill also writes X with the screen's window ID.
bool fill_area(FfbDev& d, uint32_t fbcv, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool fast_ok) {
    uint32_t mode = fast_ok ? fast_fill_mode(d, x, y, w, h) : 0u;
    const bool rgb = (fbcv & kFbcRgbeMask) == kFbcRgbeOn, z = (fbcv & kFbcZeMask) == kFbcZeOn, ys = (fbcv & kFbcYeMask) == kFbcYeOn;
    // page fills write all of every plane in WB
    if (mode == 2 && (((fbcv & (kFbcWbA | kFbcWbB)) && !rgb) || ((fbcv & kFbcWbC) && !(z && ys)))) mode = 1;
    if (mode == 0) {
        if (!fifo_reserve(d, 6)) return false;
        set(d, kRegFbc, fbcv);
        set(d, kRegDrawOp, kDrawRectangle);
        put(d, kRegBy, y), put(d, kRegBx, x), put(d, kRegBh, h), put(d, kRegBw, w);
        ++d.n_fills;
        return true;
    }
    // Sun's clear: the raster idle first, enables 10 or 01 only, no tests, full masks
    if (!wait_idle(d) || !fifo_reserve(d, 11)) return false;
    set(d, kRegFbc, (fbcv & (kFbcWbMask | kFbcRbMask)) | kFbcWeForceOn | kFbcWmCombined | kFbcSbBoth | (z ? kFbcZeOn : kFbcZeOff) |
                        (ys ? kFbcYeOn : kFbcYeOff) | (mode == 2 ? kFbcXeOn : kFbcXeOff) | (rgb ? kFbcRgbeOn : kFbcRgbeOff));
    set(d, kRegPpc, kPpcFill);
    set(d, kRegCmp, kCmpAllAlways);
    set(d, kRegRop, kRopAllNew);
    set(d, kRegPmask, 0xffffffffu);
    set(d, kRegYpmask, 0xf);
    set(d, kRegZpmask, kZMax);
    set(d, kRegXclip, 0);
    set(d, kRegXpmask, mode == 2 ? 0xffu : 0u);
    set(d, kRegWid, d.wid);
    if (d.caps & kCapStencil) set(d, kRegStencilCtl, ys ? kStencilCtlReplace : kStencilCtlOff);
    const uint32_t px0 = (x + kPageW - 1u) / kPageW * kPageW, px1 = (x + w) / kPageW * kPageW;
    const uint32_t py0 = (y + kPageH - 1u) & ~(kPageH - 1u), py1 = (y + h) & ~(kPageH - 1u);
    const bool ok = fast_prime(d, mode == 2) &&
                    (mode == 2 ? fast_page(d, x, y, w, h, px0, py0, px1 - px0, py1 - py0) : fast_block(d, x, y, w, h, true));
    // the drawop and the X plane mask go back before anything else draws
    if (!fifo_reserve(d, 2)) return false;
    set(d, kRegDrawOp, kDrawRectangle);
    set(d, kRegXpmask, 0);
    ++d.n_fast;
    return ok;
}

bool fill(FfbDev& d, uint32_t plane, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel, bool fast_ok) {
    if (!state_2d(d, plane, kPpcCsConst, kRopAllNew) || !fifo_reserve(d, 1)) return false;
    set(d, kRegFg, pixel & 0x00ffffffu);
    return fill_area(d, fbc_wb(plane) | fbc_rb(plane) | kFbcRaw | kFbcRgbeOn, x, y, w, h, fast_ok);
}

// VSCROLL for moves along a column inside a plane, else rows through SFB32 (about 8 Mpixel/s)
bool copy(FfbDev& d, const Spot& dst, const Spot& src, uint32_t w, uint32_t h) {
    if (dst.plane == src.plane && dst.x == src.x && dst.y == src.y) return true;
    if (dst.plane == src.plane && dst.x == src.x) {
        if (!state_2d(d, dst.plane, kPpcCsVar, 0x85) || !fifo_reserve(d, 7)) return false; // ROP OLD as the console
        set(d, kRegDrawOp, kDrawVscroll);
        put(d, kRegBy, src.y), put(d, kRegBx, src.x), put(d, kRegDy, dst.y), put(d, kRegDx, dst.x);
        put(d, kRegBh, h), put(d, kRegBw, w);
        ++d.n_copies;
        return true;
    }
    auto* buf = static_cast<uint32_t*>(usr::malloc(size_t{w} * 4u));
    if (!buf) return false;
    bool ok = raw_setup(d, fbc_rb(src.plane) | fbc_wb(dst.plane) | kFbcRaw | kFbcRgbeOn, kPpcRaw | kPpcZsConst | kPpcCsVar, 0x00ffffffu) &&
              read_ahead(d, true);
    // rows go away from an overlapping destination
    const bool up = dst.plane == src.plane && dst.y > src.y;
    for (uint32_t i = 0; ok && i < h; ++i) {
        const uint32_t r = up ? h - 1u - i : i;
        sfb_read_row(sfb32(d, src.x, src.y + r), buf, w);
        sfb_write_row(sfb32(d, dst.x, dst.y + r), buf, w);
    }
    ok = read_ahead(d, false) && ok;
    usr::free(buf);
    ++d.n_cpu_copies;
    return ok;
}

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect;
    b.hw_blit_2d = hw_blit_2d;
    b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area;
    b.hw_copy_area = hw_copy_area;
    b.hw_vram_clear = hw_vram_clear;
    b.hw_wait_idle = hw_wait_idle;
    b.hw_2d_accel = true;
}

} // namespace fb::ffb
