// Intel Gen8 to Gen11 blitter: fills, copies and text, linear and in Y tiles, with 48-bit PPGTT addresses
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/render.h"
#include "regs.h"
#include "core/pipe.h"

namespace fb::gen8 {

namespace {

namespace P = gpu::pipe;

constexpr uint32_t kMaxPos = 0x7fff, kMaxPitch = 0x7fff; // BR13, BR22, BR23, BR11: signed 16 bits
constexpr uint32_t kMonoDwords = 248;                    // of immediate data, the length field has 8 bits
constexpr uint32_t kMonoMaxW = 32745;                    // vol 10 BLT Programming Restrictions
constexpr uint32_t kTileW = 128, kTileH = 32;            // Y tiles (vol 5 Tile-Y Legacy Format)
constexpr uint32_t kMaxRowBytes = 32768;                 // vol 10 Graphics Data Size Limitations
constexpr uint32_t kMaxRows = 8192;                      // per command, below kMaxPos with the rows folded in
constexpr uint32_t kCopyDwords = 10, kFillDwords = 7, kFlushDwords = 4, kSwctrlDwords = kFlushDwords + 4;
constexpr uint32_t kRequestDwords = 1024;

uint32_t depth(uint32_t unit) { return (unit == 4 ? 3u : unit == 2 ? 1u : 0u) << 24; }
uint32_t rgba(uint32_t unit) { return unit == 4 ? reg::kBltWriteRgba : 0u; }
uint32_t unit_of(uint32_t bytes) { return bytes % 4 == 0 ? 4 : bytes % 2 == 0 ? 2 : 1; }
bool bytes_ok(uint32_t bytes) { return bytes == 1 || bytes == 2 || bytes == 4; }

// x counts elements of the command, `unit` bytes each
struct Surf {
    uint64_t va;
    uint32_t pitch, x, y;
    bool tiled = false; // Y tiles
};

struct Range {
    uint64_t at, end;
};

// Tiled pitches in dwords and of whole tiles, tiled bases 4 KiB aligned; linear bases are fixed by fold()
// (vol 2b XY_SRC_COPY_BLT, vol 10 2D (XY) BLT Instructions)
uint32_t pitch_field(const Surf& s) { return s.tiled ? s.pitch / 4 : s.pitch; }

bool surf_ok(const Surf& s, uint32_t w, uint32_t unit) {
    const bool pitch = s.tiled ? s.pitch && !(s.pitch % kTileW) && s.pitch / 4 <= kMaxPitch : s.pitch && !(s.pitch & 3) && s.pitch <= kMaxPitch;
    return w && pitch && !(s.va % (s.tiled ? kPage : unit)) && (uint64_t{s.x} + w) * unit <= s.pitch;
}

// The bytes a rectangle touches, whole rows of tiles in Y tiles
Range extent(const Surf& s, uint32_t w, uint32_t h, uint32_t unit) {
    if (s.tiled)
        return {s.va + uint64_t{s.y & ~(kTileH - 1)} * s.pitch, s.va + ((uint64_t{s.y} + h + kTileH - 1) & ~uint64_t{kTileH - 1}) * s.pitch};
    const uint64_t at = s.va + uint64_t{s.y} * s.pitch + uint64_t{s.x} * unit;
    return {at, at + uint64_t{h - 1} * s.pitch + uint64_t{w} * unit};
}

// Moves the offset of (lo_x, lo_y) into the base, in whole tiles or 64-byte lines; both surfaces of a copy within one
// fold the same, as the engine finds overlaps by equal bases (vol 10 2D (XY) BLT Instructions).
Surf fold(const Surf& s, uint32_t unit, uint32_t lo_x, uint32_t lo_y) {
    Surf f = s;
    if (s.tiled) {
        const uint32_t ty = lo_y & ~(kTileH - 1), tx = lo_x * unit / kTileW;
        f.va += uint64_t{ty} * s.pitch + uint64_t{tx} * kPage;
        f.x -= tx * (kTileW / unit), f.y -= ty;
        return f;
    }
    const uint64_t at = s.va + uint64_t{lo_y} * s.pitch + uint64_t{lo_x} * unit;
    f.va = at & ~uint64_t{63};
    f.x = s.x - lo_x + static_cast<uint32_t>(at & 63) / unit, f.y -= lo_y;
    return f;
}

bool fits(const Surf& s, uint32_t w, uint32_t h) { return uint64_t{s.x} + w <= kMaxPos && uint64_t{s.y} + h <= kMaxPos; }

void emit_addr(Engine& e, uint64_t va) {
    ring_emit(e, static_cast<uint32_t>(va));
    ring_emit(e, static_cast<uint32_t>(va >> 32) & 0xffff);
}

void emit_rect(Engine& e, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    ring_emit(e, y << 16 | x);
    ring_emit(e, (y + h) << 16 | (x + w));
}

void emit_flush(Engine& e) {
    ring_emit(e, reg::kMiFlushDw);
    ring_emit(e, 0), ring_emit(e, 0), ring_emit(e, 0);
}

// Flushed before each change of the Y tile bits (vol 2c BCS_SWCTRL)
void emit_swctrl(Engine& e, uint32_t bits) {
    emit_flush(e);
    ring_emit(e, reg::kMiLri | 1);
    ring_emit(e, reg::kBcsSwctrl);
    ring_emit(e, (reg::kSwctrlTileYSrc | reg::kSwctrlTileYDst) << 16 | bits);
    ring_emit(e, reg::kMiNoop);
}

void emit_copy(Engine& e, const Surf& to, const Surf& from, uint32_t w, uint32_t h, uint32_t unit) {
    ring_emit(e, reg::kXySrcCopyBlt | rgba(unit) | (to.tiled ? reg::kBltDstTiled : 0u) | (from.tiled ? reg::kBltSrcTiled : 0u));
    ring_emit(e, depth(unit) | reg::kRopSrcCopy | pitch_field(to));
    emit_rect(e, to.x, to.y, w, h);
    emit_addr(e, to.va);
    ring_emit(e, from.y << 16 | from.x);
    ring_emit(e, pitch_field(from));
    emit_addr(e, from.va);
}

void emit_fill(Engine& e, const Surf& to, uint32_t w, uint32_t h, uint32_t unit, uint32_t pixel) {
    ring_emit(e, reg::kXyColorBlt | rgba(unit) | (to.tiled ? reg::kBltDstTiled : 0u));
    ring_emit(e, depth(unit) | reg::kRopPatCopy | pitch_field(to));
    emit_rect(e, to.x, to.y, w, h);
    emit_addr(e, to.va);
    ring_emit(e, pixel);
}

// Space in the ring once the render engine has finished
bool begin(Device& d, uint32_t dwords) { return engine_order(d, *d.bcs) && ring_begin(*d.bcs, dwords); }

// A rectangle in parts of at most `band` rows and `cols` elements, the last rows first when `up`, a flush after each
// row of parts when `ordered`. part(go, x, y, w, h) emits one command when go, and says whether it fits.
struct Parts {
    uint32_t w, h, cols, band = kMaxRows;
    bool up = false, ordered = false;
};

template <class Part> bool run(Device& d, const Parts& p, uint32_t swctrl, uint32_t cmd, Part&& part) {
    const uint32_t rows = (p.h + p.band - 1) / p.band, cols = (p.w + p.cols - 1) / p.cols;
    const auto each = [&](uint32_t r, bool go) {
        const uint32_t y = r * p.band, h = p.h - y < p.band ? p.h - y : p.band;
        for (uint32_t x = 0; x < p.w; x += p.cols)
            if (!part(go, x, y, p.w - x < p.cols ? p.w - x : p.cols, h)) return false;
        return true;
    };
    for (uint32_t r = 0; r < rows; ++r)
        if (!each(r, false)) return false;
    Engine& e = *d.bcs;
    const uint32_t per_row = cols * cmd + (p.ordered ? kFlushDwords : 0u), fixed = swctrl ? 2 * kSwctrlDwords : 0u;
    const uint32_t most = per_row + fixed < kRequestDwords ? (kRequestDwords - fixed) / per_row : 1;
    for (uint32_t first = 0; first < rows; first += most) {
        const uint32_t n = rows - first < most ? rows - first : most;
        if (!begin(d, n * per_row + fixed)) return false;
        if (swctrl) emit_swctrl(e, swctrl);
        for (uint32_t i = first; i < first + n; ++i) {
            (void)each(p.up ? rows - 1 - i : i, true);
            if (p.ordered) emit_flush(e);
        }
        if (swctrl) emit_swctrl(e, 0);
        if (!request_end(e)) return false;
    }
    return true;
}

uint32_t part_cols(uint32_t unit) { return kMaxRowBytes / unit < kMaxPos - kTileW ? kMaxRowBytes / unit : kMaxPos - kTileW; }

bool fill(Device& d, const Surf& to, uint32_t w, uint32_t h, uint32_t unit, uint32_t pixel) {
    if (!d.bcs || !d.bcs->ok || !h || !surf_ok(to, w, unit)) return false;
    return run(d, {w, h, part_cols(unit)}, to.tiled ? reg::kSwctrlTileYDst : 0u, kFillDwords,
               [&](bool go, uint32_t x, uint32_t y, uint32_t pw, uint32_t ph) {
                   const Surf t = fold({to.va, to.pitch, to.x + x, to.y + y, to.tiled}, unit, to.x + x, to.y + y);
                   if (go) emit_fill(*d.bcs, t, pw, ph, unit, pixel);
                   return fits(t, pw, ph);
               });
}

// Copies between surfaces apart, or within one. There, overlapping rows of Y tiles go in bands of |dy - sy| rows away
// from the overlap; linear ones rely on the engine's direction and need pitches of whole cache lines
// (vol 10 BLT Programming Restrictions).
bool copy(Device& d, const Surf& to, const Surf& from, uint32_t w, uint32_t h, uint32_t unit) {
    if (!d.bcs || !d.bcs->ok || !h || !surf_ok(to, w, unit) || !surf_ok(from, w, unit)) return false;
    const Range a = extent(to, w, h, unit), b = extent(from, w, h, unit);
    const bool within = a.at < b.end && b.at < a.end;
    Parts p{w, h, part_cols(unit)};
    if (within) {
        if (to.va != from.va || to.pitch != from.pitch || to.tiled != from.tiled || (!to.tiled && to.pitch % 64)) return false;
        const bool meet = to.x < from.x + w && from.x < to.x + w && to.y < from.y + h && from.y < to.y + h;
        if (meet && !to.tiled && w > p.cols) return false; // the engine orders columns within one command only
        if (meet && to.tiled) {
            if (to.y == from.y) return false;
            const uint32_t apart = to.y > from.y ? to.y - from.y : from.y - to.y;
            p.band = apart < kMaxRows ? apart : kMaxRows;
        }
        p.up = to.y > from.y, p.ordered = true;
    }
    const uint32_t swctrl = (to.tiled ? reg::kSwctrlTileYDst : 0u) | (from.tiled ? reg::kSwctrlTileYSrc : 0u);
    return run(d, p, swctrl, kCopyDwords, [&](bool go, uint32_t x, uint32_t y, uint32_t pw, uint32_t ph) {
        Surf t{to.va, to.pitch, to.x + x, to.y + y, to.tiled}, f{from.va, from.pitch, from.x + x, from.y + y, from.tiled};
        const uint32_t lx = t.x < f.x ? t.x : f.x, ly = t.y < f.y ? t.y : f.y;
        t = fold(t, unit, within ? lx : t.x, within ? ly : t.y), f = fold(f, unit, within ? lx : f.x, within ? ly : f.y);
        if (go) emit_copy(*d.bcs, t, f, pw, ph, unit);
        return fits(t, pw, ph) && fits(f, pw, ph);
    });
}

// The bitmap travels in the command, its rows padded to 16 bits; tall ones take several commands.
bool mono(Device& d, const Surf& s, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits, size_t len) {
    Engine& e = *d.bcs;
    const uint32_t row = (w + 7) / 8, padded = (row + 1) & ~1u;
    if (!bits || !h || w > kMonoMaxW || s.tiled || !surf_ok(s, w, 4) || uint64_t{row} * h > len || padded > kMonoDwords * 4)
        return false;
    const uint32_t most = kMonoDwords * 4 / padded;
    for (uint32_t at = 0, n; at < h; at += n, bits += size_t{n} * row) {
        n = h - at < most ? h - at : most;
        const uint32_t dwords = (n * padded + 7) / 8 * 2; // an even number of them
        const Surf part = fold(s, 4, s.x, s.y + at);
        if (!begin(d, 8 + dwords)) return false;
        ring_emit(e, (reg::kXyMonoSrcCopyImm + dwords) | reg::kBltWriteRgba);
        ring_emit(e, depth(4) | reg::kRopSrcCopy | part.pitch);
        emit_rect(e, part.x, 0, w, n);
        emit_addr(e, part.va);
        ring_emit(e, bg);
        ring_emit(e, fg);
        for (uint32_t i = 0; i < dwords; ++i) {
            uint32_t v = 0;
            for (uint32_t k = 0; k < 4; ++k) {
                const uint32_t y0 = (i * 4 + k) / padded, x0 = (i * 4 + k) % padded;
                if (y0 < n && x0 < row) v |= uint32_t{bits[y0 * row + x0]} << 8 * k;
            }
            ring_emit(e, v);
        }
        if (!request_end(e)) return false;
    }
    return true;
}

// --- FbDev hooks: linear rectangles at pool offsets, all of them in the pool ---

bool pool_surf(const Device& d, uint64_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t bytes, Surf& s) {
    s = {d.pool + off, pitch, x, y};
    if (!h || !surf_ok(s, w, bytes)) return false;
    const Range r = extent(s, w, h, bytes);
    return pool_has(d, r.at - d.pool, r.end - r.at);
}

P::Mem row_range(uint64_t off, uint32_t pitch, uint32_t y, uint32_t h) { return {off + uint64_t{y} * pitch, uint64_t{h} * pitch}; }

// The render engine's copies of surfaces follow 2D access
bool before_write(Device& d, const P::Mem& m) { return !d.r3d || before_gpu_write(d, m); }
bool before_read(Device& d, const P::Mem& m) { return !d.r3d || before_gpu_read(d, m); }
bool wrote(Device& d, const P::Mem& m) {
    if (d.r3d) shadows_gpu_wrote(d, m);
    return true;
}

bool fill_area(Device& d, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    Surf s;
    const P::Mem m = row_range(a.off, a.pitch, a.y, h);
    return bytes_ok(bytes) && pool_surf(d, a.off, a.pitch, a.x, a.y, w, h, bytes, s) && before_write(d, m) &&
           fill(d, s, w, h, bytes, pixel) && wrote(d, m);
}

bool copy_area(Device& d, const Area& to, const Area& from, uint32_t w, uint32_t h, uint32_t bytes) {
    Surf t, f;
    const P::Mem m = row_range(to.off, to.pitch, to.y, h);
    return bytes_ok(bytes) && pool_surf(d, to.off, to.pitch, to.x, to.y, w, h, bytes, t) &&
           pool_surf(d, from.off, from.pitch, from.x, from.y, w, h, bytes, f) && before_write(d, m) &&
           before_read(d, row_range(from.off, from.pitch, from.y, h)) && copy(d, t, f, w, h, bytes) && wrote(d, m);
}

bool fill_rect_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    return fill_area(dev(self), {off, pitch_px * 4, x, y}, w, h, 4, rgb & 0xffffffu);
}

bool blit_2d_hook(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                  uint32_t w, uint32_t h) {
    Device& d = dev(self);
    if (copy_area(d, {dst, pitch_px * 4, dx, dy}, {src, pitch_px * 4, sx, sy}, w, h, 4)) return true;
    (void)gpu_idle(d); // the CPU does it instead
    return false;
}

bool fill_area_hook(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return fill_area(dev(self), a, w, h, bytes, pixel);
}

bool copy_area_hook(FbDev* self, const Area& to, const Area& from, uint32_t w, uint32_t h, uint32_t bytes) {
    return copy_area(dev(self), to, from, w, h, bytes);
}

bool mono_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
               const uint8_t* bits, size_t len) {
    Device& d = dev(self);
    Surf s;
    const P::Mem m = row_range(off, pitch_px * 4, y, h);
    return pool_surf(d, off, pitch_px * 4, x, y, w, h, 4, s) && before_write(d, m) && mono(d, s, w, h, fg, bg, bits, len) && wrote(d, m);
}

// --- Self-test in the last pages of the pool: linear to Y tiles and back at odd positions, and fills of tiles ---

// The tiled rectangle starts in the second tile row and column, so that the bases move by whole tiles, and crosses both
constexpr uint32_t kTiledPitch = 3 * kTileW, kTiledRows = 3 * kTileH, kTiledBytes = kTiledPitch * kTiledRows;
constexpr uint32_t kLinearPitch = 2 * kTileW, kLinearRows = 40, kLinearBytes = kLinearPitch * kLinearRows;
constexpr uint32_t kTestBytes = kTiledBytes + 2 * kLinearBytes;
constexpr uint32_t kTestRow = 144, kTestRows = 35, kTestY = kTileH + 3, kTestPixel = 0x1234a5c3;
constexpr uint8_t kUntouched = 0x55;

// Byte column x of row y (vol 5 Tiling Algorithm, TiledOffsetY)
uint32_t tile_y_off(uint32_t pitch, uint32_t x, uint32_t y) {
    return y / kTileH * pitch * kTileH + x / kTileW * kPage + x % kTileW / 16 * (kTileH * 16) + y % kTileH * 16 + x % 16;
}

uint8_t pattern(uint32_t i) { return static_cast<uint8_t>(i * 7 + i / kLinearPitch * 13 + 1); }

// In dwords through the aperture, as each access takes long
void test_write(const Device& d, uint64_t off, uint32_t bytes, bool painted) {
    volatile uint32_t* p = reinterpret_cast<volatile uint32_t*>(pool_cpu(d, off));
    for (uint32_t i = 0; i < bytes; i += 4) {
        uint32_t v = 0;
        for (uint32_t k = 0; k < 4; ++k) v |= uint32_t{painted ? pattern(i + k) : kUntouched} << 8 * k;
        p[i / 4] = abi::cpu_to_le32(v);
    }
}

void test_read(const Device& d, uint64_t off, uint32_t bytes, uint8_t* out) {
    const volatile uint32_t* p = reinterpret_cast<const volatile uint32_t*>(pool_cpu(d, off));
    for (uint32_t i = 0; i < bytes; i += 4) {
        const uint32_t v = abi::le32_to_cpu(p[i / 4]);
        for (uint32_t k = 0; k < 4; ++k) out[i + k] = static_cast<uint8_t>(v >> 8 * k);
    }
}

bool tiled_test(Device& d, uint64_t off, uint32_t cpp, uint8_t* got) {
    const uint64_t tiled = d.pool + off, a = tiled + kTiledBytes, b = a + kLinearBytes;
    const uint32_t n = kTestRow / cpp, tx = kTileW / cpp + 3; // in elements
    const BltSurf t{tiled, kTiledPitch, true};
    test_write(d, off, kTiledBytes, false);
    test_write(d, off + kTiledBytes, kLinearBytes, true);
    test_write(d, off + kTiledBytes + kLinearBytes, kLinearBytes, false);
    wmb();
    if (!blt_copy(d, cpp, t, tx, kTestY, {a, kLinearPitch}, 1, 1, n, kTestRows) ||
        !blt_copy(d, cpp, {b, kLinearPitch}, 1, 1, t, tx, kTestY, n, kTestRows) || !engine_idle(*d.bcs))
        return false;
    test_read(d, off, kTiledBytes, got);
    test_read(d, off + kTiledBytes + kLinearBytes, kLinearBytes, got + kTiledBytes);
    for (uint32_t y = 0; y < kTiledRows; ++y)
        for (uint32_t x = 0; x < kTiledPitch; ++x) {
            const bool in = x >= tx * cpp && x < tx * cpp + kTestRow && y >= kTestY && y < kTestY + kTestRows;
            const uint32_t from = (y + 1 - kTestY) * kLinearPitch + x + cpp - tx * cpp;
            if (got[tile_y_off(kTiledPitch, x, y)] != (in ? pattern(from) : kUntouched)) return false;
        }
    for (uint32_t y = 0; y < kLinearRows; ++y)
        for (uint32_t x = 0; x < kLinearPitch; ++x) {
            const bool in = x >= cpp && x < cpp + kTestRow && y >= 1 && y < 1 + kTestRows;
            if (got[kTiledBytes + y * kLinearPitch + x] != (in ? pattern(y * kLinearPitch + x) : kUntouched)) return false;
        }
    if (cpp > 4) return true;
    if (!blt_fill(d, cpp, t, tx - 1, kTestY - 1, n, kTestRows, kTestPixel) || !engine_idle(*d.bcs)) return false;
    test_read(d, off, kTiledBytes, got + kTiledBytes);
    for (uint32_t y = 0; y < kTiledRows; ++y)
        for (uint32_t x = 0; x < kTiledPitch; ++x) {
            const uint32_t at = tile_y_off(kTiledPitch, x, y);
            const bool in = x >= (tx - 1) * cpp && x < (tx - 1) * cpp + kTestRow && y >= kTestY - 1 && y < kTestY - 1 + kTestRows;
            if (got[kTiledBytes + at] != (in ? static_cast<uint8_t>(kTestPixel >> 8 * (x % cpp)) : got[at])) return false;
        }
    return true;
}

// Copies from and to Y tiles for every element size; wrong bytes leave Y tiles to the render engine.
bool tiles_test(Device& d) {
    if (d.vram_bytes < d.fb_bytes + kTestBytes + kPage) return d.log("blt: no space for the Y tile self-test"), false;
    const uint64_t off = (d.vram_bytes - kTestBytes) & ~uint64_t{kPage - 1};
    gpu::Vec<uint8_t> got;
    if (!got.resize(2 * kTiledBytes)) return false;
    const uint32_t resets = d.bcs->reset_log.count();
    for (uint32_t cpp = 1; cpp <= 16; cpp *= 2) {
        if (tiled_test(d, off, cpp, got.data())) continue;
        d.log("blt: Y tile self-test mismatch, bytes per element ", cpp);
        return false;
    }
    return d.bcs->ok && d.bcs->reset_log.count() == resets;
}

// A surface of blt_blit(): linear, or Y tiles that passed the self-test, the rectangle inside its memory
bool blit_surf(const Device& d, const P::Surface& s, const P::Rect& r, uint32_t unit, uint32_t n, Surf& out) {
    const bool y_tiles = s.tiling == kTilesY;
    if (!s.pitch || (s.tiling && !y_tiles) || (y_tiles && (!d.blt_tiled || s.level || s.layer)) || s.driver_zs || s.samples > 1 ||
        uint64_t{r.x} + r.w > s.pitch || !r.h || !pool_has(d, s.mem.vram, s.mem.size))
        return false;
    out = {d.pool + s.mem.vram, s.pitch, r.x * n, r.y, y_tiles};
    return surf_ok(out, r.w * n, unit) && extent(out, r.w * n, r.h, unit).end <= d.pool + s.mem.vram + s.mem.size;
}

} // namespace

bool blt_init(Device& d) {
    auto* e = gpu::make<Engine>();
    if (!e) return d.fail("blt: out of memory");
    e->name = "bcs", e->cls = EngineClass::kCopy, e->base = reg::kBcsBase;
    e->reset = d.icl() ? reg::kGdrstBltIcl : reg::kGdrstBlt;
    d.bcs = e;
    if (!engine_start(d, *e)) return false;
    d.hw_fill_rect = fill_rect_hook;
    d.hw_blit_2d = blit_2d_hook;
    d.hw_blit_mono1bpp = mono_hook;
    d.hw_fill_area = fill_area_hook;
    d.hw_copy_area = copy_area_hook;
    if (!(d.blt_tiled = tiles_test(d))) d.log("blt: Y tiles need the render engine");
    return e->ok;
}

bool blt_copy_linear(Device& d, uint64_t dst, uint64_t src, uint64_t bytes) {
    if (!pool_has(d, dst, bytes) || !pool_has(d, src, bytes)) return false;
    constexpr uint32_t kRow = 16384;
    if (bytes && (dst >= src + bytes || src >= dst + bytes) && !((dst | src | bytes) & 3) && bytes / kRow <= UINT32_MAX) {
        const uint64_t rows = bytes / kRow, at = rows * kRow;
        const auto rest = static_cast<uint32_t>(bytes - at);
        if ((!rows || copy(d, {d.pool + dst, kRow, 0, 0}, {d.pool + src, kRow, 0, 0}, kRow / 4, static_cast<uint32_t>(rows), 4)) &&
            (!rest || copy(d, {d.pool + dst + at, kRow, 0, 0}, {d.pool + src + at, kRow, 0, 0}, rest / 4, 1, 4)))
            return true;
    }
    if (!gpu_idle(d)) return false;
    volatile uint8_t* to = pool_cpu(d, dst);
    const volatile uint8_t* from = pool_cpu(d, src);
    if (dst < src)
        for (uint64_t i = 0; i < bytes; ++i) to[i] = from[i];
    else
        for (uint64_t i = bytes; i--;) to[i] = from[i];
    return true;
}

// Elements of more than 4 bytes as several of 4, of 3 as bytes: exact in linear rows and Y tiles alike, which both place
// bytes by their column (vol 5 Tiling Algorithm). XY_FAST_COPY_BLT has 64 and 128-bit depths for 64 KiB tiles only.
bool blt_copy(Device& d, uint32_t bytes, const BltSurf& dst, uint32_t dx, uint32_t dy, const BltSurf& src, uint32_t sx,
              uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t unit = unit_of(bytes), n = bytes / unit;
    if (!bytes || bytes > 16 || uint64_t{dx} + w > dst.pitch || uint64_t{sx} + w > src.pitch) return false;
    return copy(d, {dst.addr, dst.pitch, dx * n, dy, dst.tiled_y}, {src.addr, src.pitch, sx * n, sy, src.tiled_y}, w * n, h, unit);
}

// XY_COLOR_BLT has 8, 16 and 32-bit colours only
bool blt_fill(Device& d, uint32_t bytes, const BltSurf& dst, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    return bytes_ok(bytes) && fill(d, {dst.addr, dst.pitch, x, y, dst.tiled_y}, w, h, bytes, pixel);
}

bool blt_blit(Device& d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const P::Rect& sr) {
    const P::FmtInfo& f = P::fmt_info(ds.fmt);
    const uint32_t unit = unit_of(f.bytes), n = f.bytes / unit;
    Surf to, from;
    if (!d.bcs || !d.bcs->ok || ds.fmt != ss.fmt || f.compressed || !f.bytes || f.bytes > 16 || dr.w != sr.w || dr.h != sr.h ||
        !blit_surf(d, ds, dr, unit, n, to) || !blit_surf(d, ss, sr, unit, n, from))
        return false;
    return copy(d, to, from, dr.w * n, dr.h, unit);
}

} // namespace fb::gen8
