// ati-rage128: engine setup, 2D fills, copies and colour expansion (xf86-video-r128 r128_accel.c, mesa-remeber DRM)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ati-rage128/r128_internal.h"

namespace fb::r128 {

namespace {

constexpr uint32_t kHostChunk = 8, kBandDwords = 4096, kScMax = 0x1fffu << 16 | 0x1fffu;
constexpr uint32_t kGmcByteLsbToMsb = 1u << 14;

uint32_t dt_bytes(uint32_t dt) { return dt == kDt8 || dt == kDt332 ? 1u : dt == kDt24 ? 3u : dt == kDt8888 ? 4u : 2u; }

} // namespace

uint32_t dt_of_bytes(uint32_t bytes) { return bytes == 1u ? kDt8 : bytes == 2u ? kDt565 : bytes == 3u ? kDt24 : bytes == 4u ? kDt8888 : 0u; }

namespace {

// DST_PITCH_OFFSET of a surface: pitch in 8 pixels, at 24 bpp in 8 bytes
uint32_t po(const Surf2d& s, uint32_t dt) {
    const uint32_t units = dt == kDt24 ? s.pitch : s.pitch / dt_bytes(dt);
    return pitch_offset(s.off, units) | (s.tiled ? kPitchTile : 0u);
}

} // namespace

// A linear surface starts at the 32-byte unit before the first pixel; tiled ones keep offset 0 and their coordinates
bool surf_place(const R128Dev* m, Surf2d& s, uint32_t cpp, uint32_t& x, uint32_t& y, uint32_t w, uint32_t h) {
    if (!w || !h || !s.pitch || s.pitch % (cpp == 3u ? 8u : 8u * cpp) || s.pitch / cpp > kMaxPitch) return false;
    if (s.tiled) {
        if ((s.off & 4095u) || (s.pitch / cpp) % kTilePx || x + w > s.pitch / cpp || y + h > kMaxCoord) return false;
        return s.off + uint64_t{align_to(y + h, kTileLines)} * s.pitch <= m->base.vram_bytes;
    }
    const uint64_t start = s.off + uint64_t{y} * s.pitch + uint64_t{x} * cpp;
    if (start + uint64_t{h - 1u} * s.pitch + uint64_t{w} * cpp > m->base.vram_bytes || h > kMaxCoord) return false;
    for (uint32_t k = 0; k < cpp; ++k) {
        const uint64_t b = (start & ~uint64_t{31}) - 32u * k;
        if (b > start || (start - b) % cpp) continue;
        const uint32_t nx = static_cast<uint32_t>((start - b) / cpp);
        s.off = static_cast<uint32_t>(b), x = nx, y = 0;
        return x + w <= kMaxCoord;
    }
    return false;
}

namespace {

// The 2D state the 3D context shares: the next draw sends its context again (r128_emit_2d_state)
void state_2d(R128Dev* m, uint32_t gmc, uint32_t mask, uint32_t dp_cntl, uint32_t dst, uint32_t src) {
    emit(m, kRegDefaultScBottomRight, kScMax);
    emit(m, kRegDpGuiMasterCntl, gmc);
    emit(m, kRegDpWriteMask, mask);
    emit(m, kRegDpCntl, dp_cntl);
    emit(m, kRegDstPitchOffset, dst);
    emit(m, kRegSrcPitchOffset, src);
    m->ctx_valid = false;
}

uint8_t reverse8(uint8_t b) {
    b = static_cast<uint8_t>((b & 0xf0u) >> 4 | (b & 0x0fu) << 4);
    b = static_cast<uint8_t>((b & 0xccu) >> 2 | (b & 0x33u) << 2);
    return static_cast<uint8_t>((b & 0xaau) >> 1 | (b & 0x55u) << 1);
}

// Rows of w / 8 bytes, leftmost pixel in bit 7, as host data of whole dwords per row (R128SubsequentColorExpandScanline);
// bands of rows that fit one batch, no fence write comes between the data of one operation
void mono(R128Dev* m, Surf2d d, uint32_t dt, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits) {
    const uint32_t gmc = kGmcDstPitchOffset | kGmcDstClipping | kGmcBrushNone | dt << kGmcDstShift | kGmcSrcMonoFgBg | kRop3S << kGmcRop3Shift |
                         kGmcByteLsbToMsb | kGmcSrcHost | kGmcClrCmpDis | kGmcAuxClipDis;
    const uint32_t words = (w + 31u) / 32u, row = w / 8u, row_dw = words + (words + kHostChunk - 1u) / kHostChunk;
    const uint32_t band_max = kBandDwords / row_dw ? kBandDwords / row_dw : 1u;
    for (uint32_t j0 = 0; j0 < h;) {
        const uint32_t n_rows = h - j0 < band_max ? h - j0 : band_max;
        (void)emit_begin(m, n_rows * row_dw + 32u);
        state_2d(m, gmc, 0xffffffffu, kDstLtoR | kDstTtoB, po(d, dt), po(d, dt));
        emit(m, kRegDpSrcFrgd, fg);
        emit(m, kRegDpSrcBkgd, bg);
        emit(m, kRegScTopLeft, (y + j0) << 16 | x);
        emit(m, kRegScBottomRight, (y + j0 + n_rows - 1u) << 16 | (x + w - 1u));
        emit(m, kRegDstYX, (y + j0) << 16 | x);
        emit(m, kRegDstHeightWidth, n_rows << 16 | words * 32u);
        for (uint32_t j = j0; j < j0 + n_rows; ++j) {
            for (uint32_t at = 0; at < words;) {
                const uint32_t n = words - at < kHostChunk ? words - at : kHostChunk;
                const bool last = j + 1u == j0 + n_rows && at + n == words;
                uint32_t* p = emit_regs(m, (last ? kRegHostDataLast : kRegHostData0 + 4u * (kHostChunk - 1u)) - 4u * (n - 1u), n);
                for (uint32_t i = 0; i < n; ++i, ++at) {
                    uint32_t v = 0;
                    for (uint32_t k = 0; k < 4u; ++k) {
                        const uint32_t b = at * 4u + k;
                        if (b < row) v |= uint32_t{reverse8(bits[size_t{j} * row + b])} << (8u * k);
                    }
                    p[i] = v;
                }
            }
        }
        j0 += n_rows;
    }
}

} // namespace

uint32_t screen_dt(const FbDev* b) {
    switch (b->bpp) {
    case 8: return kDt8;
    case 16: return b->fmt == abi::Fmt2d::kXrgb1555 ? kDt1555 : kDt565;
    case 24: return kDt24;
    default: return kDt8888;
    }
}

// R128EngineRestore: defaults the operations rely on
void engine_init(R128Dev* m) {
    const uint32_t dt = m->base.bpp ? screen_dt(&m->base) : kDt8888;
    emit(m, kRegScale3dCntl, 0);
    emit(m, kRegDefaultOffset, 0);
    emit(m, kRegDefaultPitch, m->base.pitch ? (dt == kDt24 ? m->base.pitch : m->base.pitch / dt_bytes(dt)) / 8u : 0u);
    emit(m, kRegDpCntl, kDstLtoR | kDstTtoB);
    emit(m, kRegAuxScCntl, 0);
    emit(m, kRegDefaultScBottomRight, kScMax);
    emit(m, kRegScTopLeft, 0);
    emit(m, kRegScBottomRight, kScMax);
    emit(m, kRegDpGuiMasterCntl, dt << kGmcDstShift | kGmcClrCmpDis | kGmcAuxClipDis | kGmcBrushSolid | kGmcSrcColor);
    emit(m, kRegDstBresErr, 0);
    emit(m, kRegDstBresInc, 0);
    emit(m, kRegDstBresDec, 0);
    emit(m, kRegDpBrushFrgd, 0xffffffffu);
    emit(m, kRegDpBrushBkgd, 0);
    emit(m, kRegDpSrcFrgd, 0xffffffffu);
    emit(m, kRegDpSrcBkgd, 0);
    emit(m, kRegDpWriteMask, 0xffffffffu);
    emit(m, kRegDpDatatype, 0); // the stream is little-endian on any host
    kick(m);
    m->ctx_valid = false;
}

void init_2d(R128Dev* m) { engine_init(m); }

void fill(R128Dev* m, const Surf2d& d, uint32_t dt, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color, uint32_t mask) {
    const uint32_t gmc = kGmcDstPitchOffset | kGmcBrushSolid | dt << kGmcDstShift | kGmcSrcColor | kRop3P << kGmcRop3Shift | kGmcClrCmpDis |
                         kGmcAuxClipDis;
    state_2d(m, gmc, mask, kDstLtoR | kDstTtoB, po(d, dt), po(d, dt));
    emit(m, kRegDpBrushFrgd, color);
    emit(m, kRegDstYX, y << 16 | x);
    emit(m, kRegDstWidthHeight, w << 16 | h);
}

// Copies with a common pitch run against the move when the destination lies behind the source
void copy(R128Dev* m, const Surf2d& d, uint32_t dx, uint32_t dy, const Surf2d& s, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dt) {
    const uint32_t cpp = dt_bytes(dt);
    bool back = false;
    if (!d.tiled && !s.tiled && d.pitch == s.pitch)
        back = d.off + uint64_t{dy} * d.pitch + dx * cpp > s.off + uint64_t{sy} * s.pitch + sx * cpp;
    if (back) sx += w - 1u, dx += w - 1u, sy += h - 1u, dy += h - 1u;
    const uint32_t gmc = kGmcDstPitchOffset | kGmcSrcPitchOffset | kGmcBrushNone | dt << kGmcDstShift | kGmcSrcColor | kRop3S << kGmcRop3Shift |
                         kGmcSrcMemory | kGmcClrCmpDis | kGmcAuxClipDis;
    state_2d(m, gmc, 0xffffffffu, back ? 0u : kDstLtoR | kDstTtoB, po(d, dt), po(s, dt));
    emit(m, kRegSrcYX, sy << 16 | sx);
    emit(m, kRegDstYX, dy << 16 | dx);
    emit(m, kRegDstHeightWidth, h << 16 | w);
}

// Rows of a tiled surface through linear staging memory: blits there and back, the CPU only touches the staging rows
bool staged_rows(R128Dev* m, const Surf2d& tiled, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, uint32_t pitch,
                 bool write) {
    const uint32_t dt = dt_of_bytes(cpp);
    if (!w || !h) return true;
    if (!dt || cpp == 3u || !m->base.vram_take || !m->base.vram_give) return false;
    Surf2d t = tiled;
    uint32_t tx = x, ty = y;
    if (!t.tiled || !surf_place(m, t, cpp, tx, ty, w, h)) return false;
    const uint32_t spitch = align_to(w, 8u) * cpp, rows_max = kStagingRows / spitch ? kStagingRows / spitch : 1u;
    const uint32_t rows = h < rows_max ? h : rows_max;
    uint64_t at = 0;
    const uint64_t bytes = align_to(uint64_t{spitch} * rows, 4096u);
    if (!m->base.vram_take(&m->base, bytes, 4096, at)) return false;
    const Surf2d st{static_cast<uint32_t>(at), spitch, false};
    bool ok = true;
    for (uint32_t j = 0; ok && j < h; j += rows) {
        const uint32_t n = h - j < rows ? h - j : rows;
        if (write) {
            hw_wait_idle(&m->base); // the staging rows of the last pass were read
            for (uint32_t k = 0; k < n; ++k) vram_bytes(m, st.off + k * spitch, data + size_t{j + k} * pitch, w * cpp, true);
            copy(m, t, tx, ty + j, st, 0, 0, w, n, dt);
        } else {
            copy(m, st, 0, 0, t, tx, ty + j, w, n, dt);
            hw_wait_idle(&m->base);
            for (uint32_t k = 0; k < n; ++k) vram_bytes(m, st.off + k * spitch, data + size_t{j + k} * pitch, w * cpp, false);
        }
        ok = !m->base.hw_lost;
    }
    hw_wait_idle(&m->base);
    m->base.vram_give(&m->base, at, bytes);
    return ok;
}

bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    const uint32_t dt = screen_dt(self), cpp = dt_bytes(dt);
    Surf2d d{dst_vram_off, pitch_px * cpp, false};
    if (m->base.hw_lost || !surf_place(m, d, cpp, x, y, w, h)) return false;
    fill(m, d, dt, x, y, w, h, rgb, 0xffffffffu);
    return true;
}

// Copies at 24 bpp move bytes
bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    uint32_t dt = screen_dt(self), cpp = dt_bytes(dt);
    if (dt == kDt24) dt = kDt8, dx *= 3u, sx *= 3u, w *= 3u, pitch_px *= 3u, cpp = 1u;
    Surf2d d{dst_vram_off, pitch_px * cpp, false}, s{src_vram_off, pitch_px * cpp, false};
    if (m->base.hw_lost || !surf_place(m, d, cpp, dx, dy, w, h) || !surf_place(m, s, cpp, sx, sy, w, h)) return false;
    copy(m, d, dx, dy, s, sx, sy, w, h, dt);
    return true;
}

bool hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg_rgb,
                      uint32_t bg_rgb, const uint8_t* bits, size_t bits_len) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    const uint32_t dt = screen_dt(self), cpp = dt_bytes(dt);
    // the 24 bpp expansion of the DDX clips in bytes but places in pixels: not used until a hardware run tells which
    if (m->base.hw_lost || !bits || (w & 7u) || dt == kDt24 || bits_len < size_t{w / 8u} * h) return false;
    Surf2d d{dst_vram_off, pitch_px * cpp, false};
    if (!surf_place(m, d, cpp, x, y, w, h)) return false;
    mono(m, d, dt, x, y, w, h, fg_rgb, bg_rgb, bits);
    return true;
}

bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    const uint32_t dt = dt_of_bytes(bytes);
    uint32_t x = dst.x, y = dst.y;
    Surf2d d{static_cast<uint32_t>(dst.off), dst.pitch, false};
    if (!dt || m->base.hw_lost || dst.off > 0xffffffffu || !surf_place(m, d, bytes, x, y, w, h)) return false;
    fill(m, d, dt, x, y, w, h, pixel, 0xffffffffu);
    return true;
}

bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    uint32_t dt = dt_of_bytes(bytes), cpp = bytes, dx = dst.x, dy = dst.y, sx = src.x, sy = src.y;
    if (!dt || m->base.hw_lost || dst.off > 0xffffffffu || src.off > 0xffffffffu) return false;
    if (dt == kDt24) dt = kDt8, dx *= 3u, sx *= 3u, w *= 3u, cpp = 1u;
    Surf2d d{static_cast<uint32_t>(dst.off), dst.pitch, false}, s{static_cast<uint32_t>(src.off), src.pitch, false};
    if (!surf_place(m, d, cpp, dx, dy, w, h) || !surf_place(m, s, cpp, sx, sy, w, h)) return false;
    // overlap is only ordered with a common pitch
    if (d.pitch != s.pitch) {
        const uint64_t d0 = d.off + uint64_t{dy} * d.pitch, d1 = d.off + uint64_t{dy + h} * d.pitch;
        const uint64_t s0 = s.off + uint64_t{sy} * s.pitch, s1 = s.off + uint64_t{sy + h} * s.pitch;
        if (d0 < s1 && s0 < d1) return false;
    }
    copy(m, d, dx, dy, s, sx, sy, w, h, dt);
    return true;
}

// --- Colour BOs in tiles, behind R128Dev::tile_color ---

namespace {

bool tile_fmt(PipeFmt f) { return dst_format(f) != 0u; }

bool color_layout(FbDev* self, ColorSurf& c) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    // the texture engine and the CRTC read linear rows only
    if (!m->tile_color || !(c.use & abi::kTexUseTarget) || (c.use & (abi::kTexUseSampled | abi::kTexUseScanout | abi::kTexUseStorage))) return false;
    if (!tile_fmt(c.fmt) || !c.width || !c.height || c.width > kMaxTarget || c.height > kMaxTarget) return false;
    const uint32_t cpp = pipe::fmt_info(c.fmt).bytes;
    c.tiling = kTilingR128, c.pitch = align_to(c.width, kTilePx) * cpp, c.align = 4096;
    c.bytes = align_to(uint64_t{c.pitch} * align_to(c.height, kTileLines), 4096u);
    c.shows = false;
    return true;
}

bool color_show(FbDev*, const ColorSurf&, bool) { return false; }

bool color_cpu_begin(FbDev*, const ColorSurf&, const pipe::Rect&, bool, CpuRows&) { return false; }

void color_cpu_end(FbDev*, const ColorSurf&, const pipe::Rect&, bool) {}

bool color_read(FbDev* self, const ColorSurf& c, const pipe::Rect& r, uint8_t* out, uint32_t pitch) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    if (c.tiling != kTilingR128) return false;
    const Surf2d t{static_cast<uint32_t>(c.vram_off), c.pitch, true};
    return staged_rows(m, t, pipe::fmt_info(c.fmt).bytes, r.x, r.y, r.w, r.h, out, pitch, false);
}

// Tiled copies run forward between distinct buffers (mesa-remeber DRM r128_pkt_blit)
bool color_2d(FbDev* self, const ColorOp& op) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    const ColorSurf& c = *op.dst;
    const uint32_t dt = dt_of_bytes(op.bytes);
    if (m->base.hw_lost || !dt || op.bytes == 3u || (c.tiling && c.tiling != kTilingR128) || c.vram_off > 0xffffffffu) return false;
    Surf2d d{static_cast<uint32_t>(c.vram_off), c.pitch, c.tiling != 0};
    uint32_t x = op.x, y = op.y;
    switch (op.kind) {
    case ColorOpKind::kFill:
        if (!surf_place(m, d, op.bytes, x, y, op.w, op.h)) return false;
        fill(m, d, dt, x, y, op.w, op.h, op.pixel, 0xffffffffu);
        return true;
    case ColorOpKind::kMono:
        if (!op.bits || (op.w & 7u) || op.bits_len < size_t{op.w / 8u} * op.h || !surf_place(m, d, op.bytes, x, y, op.w, op.h)) return false;
        mono(m, d, dt, x, y, op.w, op.h, op.pixel, op.back, op.bits);
        return true;
    case ColorOpKind::kCopy: {
        const ColorSurf& r = *op.src;
        if ((r.tiling && r.tiling != kTilingR128) || r.vram_off > 0xffffffffu) return false;
        Surf2d s{static_cast<uint32_t>(r.vram_off), r.pitch, r.tiling != 0};
        uint32_t sx = op.sx, sy = op.sy;
        if ((d.tiled || s.tiled) && c.vram_off == r.vram_off) return false;
        if (!surf_place(m, d, op.bytes, x, y, op.w, op.h) || !surf_place(m, s, op.bytes, sx, sy, op.w, op.h)) return false;
        copy(m, d, x, y, s, sx, sy, op.w, op.h, dt);
        return true;
    }
    }
    return false;
}

} // namespace

void init_color_tiles(FbDev& b) {
    b.color_layout = color_layout, b.color_show = color_show, b.color_cpu_begin = color_cpu_begin, b.color_cpu_end = color_cpu_end;
    b.color_read = color_read, b.color_2d = color_2d;
}

} // namespace fb::r128
