// ati-mach64: engine setup and 2D fills, copies and colour expansion (Linux atyfb mach64_accel.c, mesa-remeber DRM)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ati-mach64/mach64_internal.h"

namespace fb::mach64 {

namespace {

constexpr uint32_t kRegMemVgaWpSel = 0x4b4, kRegMemVgaRpSel = 0x4b8, kRegDpChainMask = 0x6cc, kRegClrCmpClr = 0x700;
constexpr uint32_t kRegClrCmpMask = 0x704, kRegGuiTrajCntl = 0x730, kRegPatCntl = 0x688;
constexpr uint32_t kDpHostTriple = 0x2000;
constexpr uint32_t kHostRegs = 16;

// 24 bpp runs the engine at 8 bpp with three bytes per pixel and a rotation of the colour (atyfb rotation24bpp)
uint32_t rotation24(uint32_t x, bool ltor) { return (((ltor ? x : x + 2u) / 4u) % 6u) << 8 | kDst24Rot; }

uint32_t chain_mask(uint32_t pix) { return pix == kPix1555 ? 0x4210u : pix == kPix565 ? 0x8410u : 0x8080u; }

// Bytes per pixel of a DP_PIX_WIDTH code, 3 for the 24 bpp screen
uint32_t pix_bytes(uint32_t pix) { return pix == kPix24 ? 3u : pix == kPix8 || pix == kPix332 ? 1u : pix == kPix8888 ? 4u : 2u; }

bool surface_ok(const Mach64Dev* m, uint32_t off, uint32_t pitch_px, uint32_t pix, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    // 24 bpp needs whole 8-byte units for its colour rotation
    if (!w || !h || (off & 7u) % (pix == kPix24 ? 8u : pix_bytes(pix)) || (pitch_px & 7u) || !pitch_px || pitch_px > kMaxPitch || x + w > pitch_px || y + h > kMaxHeight)
        return false;
    return off + (uint64_t{y + h - 1u} * pitch_px + x + w) * pix_bytes(pix) <= m->base.vram_bytes;
}

// The state 2D operations share with 3D: the next draw sends its context again (mesa-remeber mach64_emit_2d)
void emit_2d(Mach64Dev* m, uint32_t pix, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t dst_cntl, uint32_t mix) {
    emit(m, kRegZCntl, 0);
    emit(m, kRegScale3dCntl, 0);
    emit(m, kRegScLeftRight, (x + w - 1u) << 16 | x);
    emit(m, kRegScTopBottom, (y + h - 1u) << 16 | y);
    emit(m, kRegClrCmpCntl, 0);
    emit(m, kRegDstCntl, dst_cntl);
    emit(m, kRegDpPixWidth, pix_width(pix, 0, 0) & ~(0xfu << 4));
    emit(m, kRegDpChainMask, chain_mask(pix));
    emit(m, kRegDpWriteMask, 0xffffffffu);
    emit(m, kRegDpMix, mix);
    m->ctx_valid = false;
}

// Offsets are in units of 8 bytes: the rest moves x (bytes: bytes per pixel of the engine)
bool rebase(uint32_t& off, uint32_t& x, uint32_t bytes) {
    if ((off & 7u) % bytes) return false;
    x += (off & 7u) / bytes, off &= ~7u;
    return true;
}

} // namespace

uint32_t screen_pix(const FbDev* b) {
    switch (b->bpp) {
    case 8: return kPix8;
    case 16: return b->fmt == abi::Fmt2d::kXrgb1555 ? kPix1555 : kPix565;
    case 24: return kPix24;
    default: return kPix8888;
    }
}

// Engine reset and enable (atyfb reset_GTC_3D_engine, aty_reset_engine, aty_init_engine)
void engine_init(Mach64Dev* m) {
    const uintptr_t mmio = m->mmio;
    w32(mmio, kRegScale3dCntl, 0xc0);
    for (uint32_t i = 0; i < 3; ++i) {
        for (uint32_t k = 0; k < 2000u; ++k) (void)r32(mmio, kRegGuiStat);
        if (i == 0) w32(mmio, kRegSetupCntl, 0);
        else if (i == 1) w32(mmio, kRegScale3dCntl, 0);
    }
    w32(mmio, kRegGenTestCntl, r32(mmio, kRegGenTestCntl) & ~(kGuiEngineEnable | kHwCursorEnable));
    w32(mmio, kRegGenTestCntl, r32(mmio, kRegGenTestCntl) | kGuiEngineEnable);
    w32(mmio, kRegBusCntl, r32(mmio, kRegBusCntl) | kBusHostErrAck | kBusFifoErrAck);
    w32(mmio, kRegMemVgaWpSel, 0x00010000);
    w32(mmio, kRegMemVgaRpSel, 0x00010000);
    wait_fifo(mmio, 8);
    w32(mmio, kRegContextMask, 0xffffffffu);
    w32(mmio, kRegHostCntl, kHostByteAlign);
    w32(mmio, kRegPatCntl, 0);
    w32(mmio, kRegDpBkgdClr, 0);
    w32(mmio, kRegClrCmpClr, 0);
    w32(mmio, kRegClrCmpMask, 0xffffffffu);
    w32(mmio, kRegGuiTrajCntl, 0x100023);
    w32(mmio, kRegCrtcIntCntl, r32(mmio, kRegCrtcIntCntl) & ~0x20u);
    w32(mmio, kRegSrcCntl, 0); // bus mastering sets it, the stream never writes it
    m->ctx_valid = false;
}

// The screen as source and destination of later operations
void init_2d(Mach64Dev* m) {
    if (!m->base.pitch) return;
    const uint32_t pix = screen_pix(&m->base), mult = pix == kPix24 ? 3u : 1u;
    const uint32_t pitch_px = m->base.pitch / pix_bytes(pix) * mult;
    emit(m, kRegDstOffPitch, off_pitch(0, pitch_px));
    emit(m, kRegSrcOffPitch, off_pitch(0, pitch_px));
    kick(m);
}

void fill(Mach64Dev* m, uint32_t off, uint32_t pitch_px, uint32_t pix, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color,
          uint32_t mask) {
    uint32_t cntl = kDstXLtoR | kDstYTtoB;
    if (pix == kPix24) x *= 3u, w *= 3u, pitch_px *= 3u, pix = kPix8, cntl |= rotation24(x, true);
    (void)rebase(off, x, pix_bytes(pix));
    emit_2d(m, pix, x, y, w, h, cntl, kMixS << 16 | kMixD);
    emit(m, kRegDpWriteMask, mask);
    emit(m, kRegDpFrgdClr, color);
    emit(m, kRegDpSrc, kBkgdSrcFrgd | kFrgdSrcFrgd | kMonoSrcOne);
    emit(m, kRegDstOffPitch, off_pitch(off, pitch_px));
    emit(m, kRegDstYX, x << 16 | y);
    emit(m, kRegDstHeightWidth, w << 16 | h);
}

// Overlapping copies in one surface run against the move
void copy(Mach64Dev* m, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
          uint32_t w, uint32_t h, uint32_t pix) {
    uint32_t cntl = kDstXLtoR | kDstYTtoB;
    if (src == dst && spitch == dpitch) {
        if (sy < dy) cntl &= ~kDstYTtoB;
        else if (sy == dy && sx < dx) cntl &= ~kDstXLtoR;
    }
    const bool p24 = pix == kPix24;
    if (p24) sx *= 3u, dx *= 3u, w *= 3u, spitch *= 3u, dpitch *= 3u, pix = kPix8;
    (void)rebase(src, sx, pix_bytes(pix));
    (void)rebase(dst, dx, pix_bytes(pix));
    const uint32_t cx = dx, cy = dy;
    if (!(cntl & kDstXLtoR)) sx += w - 1u, dx += w - 1u;
    if (!(cntl & kDstYTtoB)) sy += h - 1u, dy += h - 1u;
    if (p24) cntl |= rotation24(dx, cntl & kDstXLtoR);
    emit_2d(m, pix, cx, cy, w, h, cntl, kMixS << 16 | kMixD);
    emit(m, kRegDpSrc, kBkgdSrcBkgd | kFrgdSrcBlit | kMonoSrcOne);
    emit(m, kRegSrcOffPitch, off_pitch(src, spitch));
    emit(m, kRegDstOffPitch, off_pitch(dst, dpitch));
    emit(m, kRegSrcYX, sx << 16 | sy);
    emit(m, kRegSrcWidth1, w);
    emit(m, kRegDstYX, dx << 16 | dy);
    emit(m, kRegDstHeightWidth, w << 16 | h);
}

bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    const uint32_t pix = screen_pix(self);
    if (m->base.hw_lost || !surface_ok(m, dst_vram_off, pitch_px, pix, x, y, w, h)) return false;
    fill(m, dst_vram_off, pitch_px, pix, x, y, w, h, rgb, 0xffffffffu);
    return true;
}

bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    const uint32_t pix = screen_pix(self);
    if (m->base.hw_lost || !surface_ok(m, dst_vram_off, pitch_px, pix, dx, dy, w, h) || !surface_ok(m, src_vram_off, pitch_px, pix, sx, sy, w, h))
        return false;
    copy(m, dst_vram_off, pitch_px, dx, dy, src_vram_off, pitch_px, sx, sy, w, h, pix);
    return true;
}

// Rows of w/8 bytes, MSB first, expanded by the engine from host data
bool hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg_rgb,
                      uint32_t bg_rgb, const uint8_t* bits, size_t bits_len) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    uint32_t pix = screen_pix(self);
    if (m->base.hw_lost || !bits || (w & 7u) || !surface_ok(m, dst_vram_off, pitch_px, pix, x, y, w, h)) return false;
    const size_t bytes = size_t{w / 8u} * h;
    if (bits_len < bytes) return false;
    uint32_t cntl = kDstXLtoR | kDstYTtoB, extra = 0;
    if (pix == kPix24) x *= 3u, w *= 3u, pitch_px *= 3u, pix = kPix8, cntl |= rotation24(x, true), extra = kDpHostTriple;
    (void)rebase(dst_vram_off, x, pix_bytes(pix));
    emit_2d(m, pix, x, y, w, h, cntl, kMixS << 16 | kMixS);
    emit(m, kRegDpPixWidth, pix | pix << 8 | extra); // host 1 bpp, MSB first
    emit(m, kRegDpBkgdClr, bg_rgb);
    emit(m, kRegDpFrgdClr, fg_rgb);
    emit(m, kRegDpSrc, kBkgdSrcBkgd | kFrgdSrcFrgd | kMonoSrcHost);
    emit(m, kRegHostCntl, kHostByteAlign);
    emit(m, kRegDstOffPitch, off_pitch(dst_vram_off, pitch_px));
    emit(m, kRegDstYX, x << 16 | y);
    emit(m, kRegDstHeightWidth, w << 16 | h);
    for (size_t at = 0; at < bytes;) {
        const size_t left = (bytes - at + 3u) / 4u;
        const uint32_t n = left < kHostRegs ? static_cast<uint32_t>(left) : kHostRegs;
        uint32_t* p = emit_regs(m, kRegHostData0, n);
        for (uint32_t i = 0; i < n; ++i, at += 4u) {
            uint8_t b[4] = {};
            for (uint32_t k = 0; k < 4u && at + k < bytes; ++k) b[k] = bits[at + k];
            __builtin_memcpy(p + i, b, 4);
        }
    }
    return true;
}

bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    const uint32_t pix = bytes == 1u ? kPix8 : bytes == 2u ? kPix565 : bytes == 4u ? kPix8888 : 0u;
    if (!pix || dst.pitch % bytes || m->base.hw_lost) return false;
    const uint32_t pitch_px = dst.pitch / bytes;
    if (!surface_ok(m, dst.off, pitch_px, pix, dst.x, dst.y, w, h)) return false;
    fill(m, dst.off, pitch_px, pix, dst.x, dst.y, w, h, pixel, 0xffffffffu);
    return true;
}

bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    const uint32_t pix = bytes == 1u ? kPix8 : bytes == 2u ? kPix565 : bytes == 4u ? kPix8888 : 0u;
    if (!pix || dst.pitch % bytes || src.pitch % bytes || m->base.hw_lost) return false;
    const uint32_t dp = dst.pitch / bytes, sp = src.pitch / bytes;
    if (!surface_ok(m, dst.off, dp, pix, dst.x, dst.y, w, h) || !surface_ok(m, src.off, sp, pix, src.x, src.y, w, h)) return false;
    // overlap is only ordered within one surface
    if (src.off != dst.off || sp != dp) {
        const uint64_t d0 = dst.off + (uint64_t{dst.y} * dp + dst.x) * bytes, d1 = dst.off + (uint64_t{dst.y + h} * dp) * bytes;
        const uint64_t s0 = src.off + (uint64_t{src.y} * sp + src.x) * bytes, s1 = src.off + (uint64_t{src.y + h} * sp) * bytes;
        if (d0 < s1 && s0 < d1) return false;
    }
    copy(m, dst.off, dp, dst.x, dst.y, src.off, sp, src.x, src.y, w, h, pix);
    return true;
}

bool hw_clear_z16(FbDev* self, uint32_t z_vram_off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z16) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    if (m->base.hw_lost || !surface_ok(m, z_vram_off, pitch_px, kPix565, 0, 0, w, h)) return false;
    fill(m, z_vram_off, pitch_px, kPix565, 0, 0, w, h, z16, 0xffffffffu);
    return true;
}

} // namespace fb::mach64
