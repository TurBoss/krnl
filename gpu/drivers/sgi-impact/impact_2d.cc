// SGI IMPACT 2D: rectangle engine, 1 bpp expansion, frame buffer slots over host memory, scanout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-impact/impact.h"

namespace fb::impact {

namespace {
constexpr PipeFmt kScreenFmt = PipeFmt::kB8G8R8A8Unorm; // Fmt2d kXrgb8888

uint32_t slot_count(const ImpactDev* d) { return d->db32 ? kSlots : 1; }

// 0x00RRGGBB of the screen format to the board's 0x00BBGGRR
uint32_t board_rgb(uint32_t rgb) { return (rgb >> 16 & 0xff) | (rgb & 0xff00) | (rgb & 0xff) << 16; }

bool fmt_ok(PipeFmt f) {
    return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB8G8R8A8Srgb || f == PipeFmt::kR8G8B8A8Srgb;
}

PipeFmt plain(PipeFmt f) { return f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kR8G8B8A8Srgb ? PipeFmt::kR8G8B8A8Unorm : PipeFmt::kB8G8R8A8Unorm; }

uint8_t& tile(Slot& s, uint32_t x, uint32_t y) { return s.tile[size_t{y} * s.tx + x]; }

// Pixels [x0, x1) of tile row ty, clipped to the slot
bool load(ImpactDev* d, uint32_t i, uint32_t x0, uint32_t x1, uint32_t ty) {
    const Slot& s = d->slot[i];
    const uint32_t y0 = ty * kTileH, y1 = y0 + kTileH < s.h ? y0 + kTileH : s.h;
    x1 = x1 < s.w ? x1 : s.w;
    return put_rect(d, host(d, s.off + uint64_t{y0} * s.pitch + x0 * 4u), s.pitch, s.fmt, x0, y0, x1 - x0, y1 - y0, i);
}

bool store(ImpactDev* d, uint32_t i, uint32_t x0, uint32_t x1, uint32_t ty) {
    const Slot& s = d->slot[i];
    const uint32_t y0 = ty * kTileH, y1 = y0 + kTileH < s.h ? y0 + kTileH : s.h;
    x1 = x1 < s.w ? x1 : s.w;
    return get_rect(d, host(d, s.off + uint64_t{y0} * s.pitch + x0 * 4u), s.pitch, s.fmt, x0, y0, x1 - x0, y1 - y0, i, !s.tiled);
}

// The rows of [off, off + bytes) inside slot s, false: none
bool rows_of(const Slot& s, uint64_t off, uint64_t bytes, uint32_t& y0, uint32_t& y1) {
    const uint64_t end = s.off + uint64_t{s.pitch} * s.h;
    if (!bytes || off >= end || off + bytes <= s.off) return false;
    const uint64_t a = off > s.off ? off - s.off : 0, b = off + bytes < end ? off + bytes - s.off : end - s.off;
    y0 = static_cast<uint32_t>(a / s.pitch), y1 = static_cast<uint32_t>((b + s.pitch - 1) / s.pitch);
    return true;
}

// The X byte of linear 2D pixels lives in host memory only: 0 for drawn ones, copied with the pixels
void x_set(ImpactDev* d, uint64_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    for (uint32_t r = 0; r < h; ++r) {
        uint8_t* p = host(d, off + uint64_t{y + r} * pitch + x * 4u) + 3;
        for (uint32_t k = 0; k < w; ++k) p[k * 4] = 0;
    }
}

void x_copy(ImpactDev* d, uint64_t dst, uint64_t src, uint32_t pitch, uint32_t spitch, uint32_t w, uint32_t h) {
    const bool back = dst > src;
    for (uint32_t i = 0; i < h; ++i) {
        const uint32_t r = back ? h - 1 - i : i;
        uint8_t* o = host(d, dst + uint64_t{r} * pitch) + 3;
        const uint8_t* p = host(d, src + uint64_t{r} * spitch) + 3;
        for (uint32_t j = 0; j < w; ++j) {
            const uint32_t k = back ? w - 1 - j : j;
            o[k * 4] = p[k * 4];
        }
    }
}
} // namespace

uint8_t* host(ImpactDev* d, uint64_t off) { return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels)) + off; }

// fbdev impact_rect: PP1 0x2300 with the buffer field, FILLMODE 0, the colour word
bool fill_rect(ImpactDev* d, uint32_t bank, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t word) {
    if (!w || !h) return true;
    Cmds c(d);
    c.rss(kRssPp1FillMode, kLoCopy << 26 | 0x2300 | buf_field(bank)).rss(kRssFillMode, 0).rss(kRssPackedColor, word);
    c.rss(kRssColorMaskLsbsA, 0xffffff).rss(kRssColorMaskLsbsB, 0xffffff).rss(kRssColorMaskMsbs, 0).rss(kRssDrbPointers, d->drb_draw);
    c.rss(kRssBlockXyStart, xy(x, y)).rss(kRssBlockXyEnd, xy(x + w - 1, y + h - 1)).exec(kRssPrimitive, kPrimRect);
    ++d->fills;
    return c.flush();
}

// mgrasDrawMonoPixels: strips of up to 32 pixels, a CHAR_H word per row with the leftmost pixel in bit 31
bool mono_rect(ImpactDev* d, uint32_t bank, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits, uint32_t stride) {
    if (!w || !h) return true;
    const uint32_t r = bg & 0xff, g = bg >> 8 & 0xff, b = bg >> 16 & 0xff;
    Cmds c(d);
    c.rss(kRssFillMode, kFillMonoOpaque).rss(kRssPp1FillMode, kLoCopy << 26 | 0x2204 | buf_field(bank));
    c.rss(kRssColorMaskLsbsA, 0xffffff).rss(kRssColorMaskLsbsB, 0xffffff).rss(kRssColorMaskMsbs, 0);
    c.rss(kRssPackedColor, fg).rss(kRssBkgrdRg, g << 16 | r << 4).rss(kRssBkgrdBa, b << 4).rss(kRssDrbPointers, d->drb_draw);
    for (uint32_t i = 0; i < w; i += 32) {
        const uint32_t sw = w - i < 32 ? w - i : 32;
        c.rss(kRssPrimitive, kPrimRect).rss(kRssXStartF, 1).rss(kRssBlockXyStart, xy(x + i, y)).exec(kRssBlockXyEnd, xy(x + i + sw - 1, y + h - 1));
        for (uint32_t j = 0; j < h; ++j) {
            const uint8_t* row = bits + size_t{j} * stride + i / 8;
            uint32_t v = 0;
            for (uint32_t k = 0; k < (sw + 7) / 8; ++k) v |= uint32_t{row[k]} << (24 - 8 * k);
            c.exec(kRssCharH, v);
        }
        c.rss(kRssXStartF, 0).rss(kRssToggleCntx, 0);
    }
    ++d->monos;
    return c.flush();
}

// No copy engine: board -> staging pool -> board, bottom up when the rows overlap downwards
bool copy_rect(ImpactDev* d, uint32_t sbank, uint32_t sx, uint32_t sy, uint32_t dbank, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
    if (!w || !h) return true;
    const uint32_t row = (w * 4 + 7) & ~7u, rows = d->pool.bytes / row;
    if (!rows) return false;
    const bool up = sbank == dbank && dy > sy;
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < rows ? h - done : rows, k = up ? h - done - n : done;
        HostRect r;
        r.pitch = row, r.x = sx, r.y = sy + k, r.w = w, r.h = n;
        if (!readback(d, kSelPool, r, sbank)) return false;
        if (!d->flow_active && row != w * 4)
            for (uint32_t i = 1; i < n; ++i) __builtin_memmove(d->pool.va + size_t{i} * w * 4, d->pool.va + size_t{i} * row, w * 4);
        r.pitch = d->flow_active ? row : w * 4, r.x = dx, r.y = dy + k;
        if (!upload(d, kSelPool, r, dbank)) return false;
        done += n;
    }
    ++d->copies;
    return true;
}

int32_t slot_of(ImpactDev* d, uint64_t off, uint32_t pitch, PipeFmt fmt, bool claim, bool tiled, uint32_t w, uint32_t h) {
    const uint32_t n = slot_count(d);
    for (uint32_t i = 0; i < n; ++i)
        if (d->slot[i].used && d->slot[i].off == off) {
            const Slot& s = d->slot[i];
            if (s.pitch == pitch && plain(s.fmt) == plain(fmt) && s.tiled == tiled && (!w || (w <= s.w && h <= s.h))) return static_cast<int32_t>(i);
            if (!claim || !slot_flush(d, i)) return -1;
            d->slot[i].used = false;
        }
    if (!claim || !fmt_ok(fmt) || pitch % 4 || !pitch || off % 4 || off >= d->base.vram_bytes) return -1;
    const uint64_t fit = (d->base.vram_bytes - off) / pitch;
    if (!w) w = pitch / 4 < d->width ? pitch / 4 : d->width, h = fit < d->height ? static_cast<uint32_t>(fit) : d->height;
    if (w > d->width || h > d->height || h > fit || w > pitch / 4) return -1;
    // other views of these bytes go to host memory and load again
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t y0, y1;
        if (d->slot[i].used && rows_of(d->slot[i], off, uint64_t{pitch} * h, y0, y1)) {
            if (!slot_flush(d, i)) return -1;
            for (uint8_t& t : d->slot[i].tile) t = 0;
        }
    }
    int32_t v = -1;
    for (uint32_t i = 0; i < n; ++i) {
        const Slot& s = d->slot[i];
        if (!s.used) {
            v = static_cast<int32_t>(i);
            break;
        }
        if (i != d->shown && (v < 0 || s.used_at < d->slot[v].used_at)) v = static_cast<int32_t>(i);
    }
    if (v < 0 || !slot_flush(d, static_cast<uint32_t>(v))) return -1;
    Slot& s = d->slot[v];
    s.used = true, s.tiled = tiled, s.off = off, s.pitch = pitch, s.fmt = plain(fmt), s.w = w, s.h = h;
    s.tx = (w + kTileW - 1) / kTileW, s.ty = (h + kTileH - 1) / kTileH;
    if (!s.tile.resize(size_t{s.tx} * s.ty)) return s.used = false, -1;
    for (uint8_t& t : s.tile) t = 0;
    s.used_at = ++d->clock;
    return v;
}

bool slot_need(ImpactDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool overwrite) {
    Slot& s = d->slot[i];
    if (!w || !h) return true;
    const uint32_t tx0 = x / kTileW, tx1 = (x + w - 1) / kTileW, ty0 = y / kTileH, ty1 = (y + h - 1) / kTileH;
    for (uint32_t ty = ty0; ty <= ty1; ++ty) {
        const uint32_t ry0 = ty * kTileH, ry1 = ry0 + kTileH < s.h ? ry0 + kTileH : s.h;
        int64_t start = -1;
        for (uint32_t tx = tx0; tx <= tx1 + 1; ++tx) {
            bool need = false;
            if (tx <= tx1 && !(tile(s, tx, ty) & kTileValid)) {
                const uint32_t rx0 = tx * kTileW, rx1 = rx0 + kTileW < s.w ? rx0 + kTileW : s.w;
                need = !(overwrite && rx0 >= x && rx1 <= x + w && ry0 >= y && ry1 <= y + h);
            }
            if (need && start < 0) start = tx;
            if (!need && start >= 0) {
                if (!load(d, i, static_cast<uint32_t>(start) * kTileW, tx * kTileW, ty)) return false;
                start = -1;
            }
        }
        for (uint32_t tx = tx0; tx <= tx1; ++tx) tile(s, tx, ty) |= kTileValid;
    }
    s.used_at = ++d->clock;
    return true;
}

void slot_touch(ImpactDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    Slot& s = d->slot[i];
    if (!w || !h) return;
    for (uint32_t ty = y / kTileH; ty <= (y + h - 1) / kTileH; ++ty)
        for (uint32_t tx = x / kTileW; tx <= (x + w - 1) / kTileW; ++tx) tile(s, tx, ty) |= kTileValid | kTileDirty;
}

bool slot_flush(ImpactDev* d, uint32_t i) {
    Slot& s = d->slot[i];
    if (!s.used) return true;
    bool ok = true;
    for (uint32_t ty = 0; ty < s.ty; ++ty) {
        int64_t start = -1;
        for (uint32_t tx = 0; tx <= s.tx; ++tx) {
            const bool dirty = tx < s.tx && (tile(s, tx, ty) & kTileDirty);
            if (dirty && start < 0) start = tx;
            if (!dirty && start >= 0) {
                ok = store(d, i, static_cast<uint32_t>(start) * kTileW, tx * kTileW, ty) && ok;
                for (auto k = static_cast<uint32_t>(start); k < tx; ++k) tile(s, k, ty) &= static_cast<uint8_t>(~kTileDirty);
                start = -1;
            }
        }
    }
    return ok;
}

// The CPU may write linear surfaces now: the board has to load them again
void slots_sync(ImpactDev* d) {
    for (uint32_t i = 0; i < slot_count(d); ++i) {
        slot_flush(d, i);
        if (!d->slot[i].tiled)
            for (uint8_t& t : d->slot[i].tile) t = 0;
    }
}

void slots_forget(ImpactDev* d, uint64_t off, uint64_t bytes) {
    for (uint32_t i = 0; i < slot_count(d); ++i) {
        uint32_t y0, y1;
        if (d->slot[i].used && rows_of(d->slot[i], off, bytes, y0, y1)) d->slot[i].used = false;
    }
}

// The CPU changed host memory: the board follows at once in the rows of slots there
void slots_wrote(ImpactDev* d, uint64_t off, uint64_t bytes) {
    for (uint32_t i = 0; i < slot_count(d); ++i) {
        Slot& s = d->slot[i];
        uint32_t y0, y1;
        if (!s.used || !rows_of(s, off, bytes, y0, y1)) continue;
        if (!put_rect(d, host(d, s.off + uint64_t{y0} * s.pitch), s.pitch, s.fmt, 0, y0, s.w, y1 - y0, i)) continue;
        for (uint32_t ty = y0 / kTileH; ty <= (y1 - 1) / kTileH; ++ty) {
            const bool whole = ty * kTileH >= y0 && (ty + 1) * kTileH <= y1;
            for (uint32_t tx = 0; tx < s.tx; ++tx) {
                uint8_t& t = tile(s, tx, ty);
                t = whole || (t & kTileValid) ? kTileValid : 0;
            }
        }
    }
}

bool slots_reset(ImpactDev* d) {
    for (Slot& s : d->slot) s.used = false;
    const uint32_t pitch = d->width * 4;
    if (slot_of(d, 0, pitch, kScreenFmt, true, false, d->width, d->height) != 0 || !slot_need(d, 0, 0, 0, d->width, d->height, false)) return false;
    show_bank(d, 0);
    return !d->hung;
}

namespace {

// The slot of a linear 2D surface of the screen's pixels, with the rectangle on the board
int32_t linear_slot(ImpactDev* d, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool overwrite) {
    const int32_t i = d->hung ? -1 : slot_of(d, off, pitch_px * 4, kScreenFmt, true);
    if (i < 0 || x + w > d->slot[i].w || y + h > d->slot[i].h || !slot_need(d, static_cast<uint32_t>(i), x, y, w, h, overwrite)) return -1;
    slot_touch(d, static_cast<uint32_t>(i), x, y, w, h);
    return i;
}

bool hw_fill_rect_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    ImpactDev* d = dev_of(self);
    const int32_t i = linear_slot(d, off, pitch_px, x, y, w, h, true);
    if (i < 0) return false;
    x_set(d, off, pitch_px * 4, x, y, w, h);
    return fill_rect(d, static_cast<uint32_t>(i), x, y, w, h, board_rgb(rgb));
}

bool hw_blit_mono_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg,
                       uint32_t bg, const uint8_t* bits, size_t bits_len) {
    ImpactDev* d = dev_of(self);
    if ((w & 7) || size_t{w / 8} * h > bits_len) return false;
    const int32_t i = linear_slot(d, off, pitch_px, x, y, w, h, true);
    if (i < 0) return false;
    x_set(d, off, pitch_px * 4, x, y, w, h);
    return mono_rect(d, static_cast<uint32_t>(i), x, y, w, h, board_rgb(fg), board_rgb(bg), bits, w / 8);
}

// From a slot: through the staging pool; from host memory, which is current after the wait gpu-srv did: an upload
bool copy_in(ImpactDev* d, uint32_t dk, uint32_t dx, uint32_t dy, uint64_t src, uint32_t spitch, PipeFmt sfmt, bool stiled, uint32_t sx,
             uint32_t sy, uint32_t w, uint32_t h) {
    const int32_t si = slot_of(d, src, spitch, sfmt, false, stiled);
    if (si >= 0) {
        if (sx + w > d->slot[si].w || sy + h > d->slot[si].h || !slot_need(d, static_cast<uint32_t>(si), sx, sy, w, h, false)) return false;
        if (!slot_need(d, dk, dx, dy, w, h, true)) return false;
        slot_touch(d, dk, dx, dy, w, h);
        return copy_rect(d, static_cast<uint32_t>(si), sx, sy, dk, dx, dy, w, h);
    }
    if (stiled || !slot_need(d, dk, dx, dy, w, h, true)) return false;
    slot_touch(d, dk, dx, dy, w, h);
    ++d->copies;
    return put_rect(d, host(d, src + uint64_t{sy} * spitch + sx * 4u), spitch, sfmt, dx, dy, w, h, dk);
}

bool hw_blit_2d_hook(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                     uint32_t w, uint32_t h) {
    ImpactDev* d = dev_of(self);
    const uint32_t pitch = pitch_px * 4;
    const int32_t di = d->hung ? -1 : slot_of(d, dst, pitch, kScreenFmt, true);
    if (di < 0 || dx + w > d->slot[di].w || dy + h > d->slot[di].h) return false;
    x_copy(d, dst + uint64_t{dy} * pitch + dx * 4u, src + uint64_t{sy} * pitch + sx * 4u, pitch, pitch, w, h);
    return copy_in(d, static_cast<uint32_t>(di), dx, dy, src, pitch, kScreenFmt, false, sx, sy, w, h);
}

bool show(ImpactDev* d, int32_t i) {
    if (i < 0 || d->slot[i].w < d->width || d->slot[i].h < d->height || !slot_need(d, static_cast<uint32_t>(i), 0, 0, d->width, d->height, false))
        return false;
    if (static_cast<uint32_t>(i) != d->shown) show_bank(d, static_cast<uint32_t>(i));
    return !d->hung;
}

// A linear surface of the screen's size: into a buffer and shown
bool hw_set_scanout_hook(FbDev* self, uint32_t off, bool) {
    ImpactDev* d = dev_of(self);
    return !d->hung && show(d, slot_of(d, off, d->width * 4, kScreenFmt, true, false, d->width, d->height));
}

bool pipe_write_hook(FbDev* self, uint64_t dst, const void* data, uint32_t bytes) {
    ImpactDev* d = dev_of(self);
    if (dst + bytes > d->base.vram_bytes) return false;
    hw_wait_idle_hook(self);
    __builtin_memcpy(host(d, dst), data, bytes);
    slots_wrote(d, dst, bytes);
    return !d->hung;
}

bool pipe_write_rows_hook(FbDev* self, uint64_t dst, uint64_t pitch, const void* data, uint32_t row, uint32_t rows) {
    ImpactDev* d = dev_of(self);
    if (!rows || dst + pitch * (rows - 1) + row > d->base.vram_bytes) return false;
    hw_wait_idle_hook(self);
    for (uint32_t r = 0; r < rows; ++r) __builtin_memcpy(host(d, dst + r * pitch), static_cast<const uint8_t*>(data) + size_t{r} * row, row);
    slots_wrote(d, dst, pitch * (rows - 1) + row);
    return !d->hung;
}

bool pipe_copy_hook(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes) {
    ImpactDev* d = dev_of(self);
    if (dst + bytes > d->base.vram_bytes || src + bytes > d->base.vram_bytes) return false;
    hw_wait_idle_hook(self);
    __builtin_memmove(host(d, dst), host(d, src), bytes);
    slots_wrote(d, dst, bytes);
    return !d->hung;
}

void pipe_cpu_wrote_hook(FbDev* self, uint64_t off, uint64_t bytes) { slots_wrote(dev_of(self), off, bytes); }

void hw_vram_free_hook(FbDev* self, uint64_t off, uint64_t bytes) { slots_forget(dev_of(self), off, bytes); }

// Colour buffers for drawing of up to the screen's size live in a frame buffer slot, host memory behind them in linear rows
bool color_layout_hook(FbDev* self, ColorSurf& s) {
    const ImpactDev* d = dev_of(self);
    if (!(s.use & abi::kTexUseTarget) || !fmt_ok(s.fmt) || s.width > d->width || s.height > d->height || !s.width || !s.height) return false;
    s.tiling = 1, s.pitch = s.width * 4, s.align = 4096, s.bytes = uint64_t{s.pitch} * s.height;
    s.shows = s.width == d->width && s.height == d->height && d->db32;
    return true;
}

int32_t color_slot(ImpactDev* d, const ColorSurf& s, bool claim) {
    return d->hung || s.tiling != 1 ? -1 : slot_of(d, s.vram_off, s.pitch, s.fmt, claim, true, s.width, s.height);
}

bool color_show_hook(FbDev* self, const ColorSurf& s, bool) {
    ImpactDev* d = dev_of(self);
    return s.shows && show(d, color_slot(d, s, true));
}

bool color_cpu_begin_hook(FbDev* self, const ColorSurf& s, const pipe::Rect& r, bool, CpuRows& out) {
    ImpactDev* d = dev_of(self);
    const int32_t i = color_slot(d, s, false);
    if (i >= 0 && !slot_flush(d, static_cast<uint32_t>(i))) return false; // without keep, too: tiles r covers in part
    out.at = host(d, s.vram_off + uint64_t{r.y} * s.pitch + r.x * 4u), out.pitch = s.pitch;
    return true;
}

void color_cpu_end_hook(FbDev* self, const ColorSurf& s, const pipe::Rect& r, bool written) {
    ImpactDev* d = dev_of(self);
    const int32_t i = color_slot(d, s, false);
    if (i < 0 || !written || !r.w || !r.h) return;
    const auto k = static_cast<uint32_t>(i);
    Slot& sl = d->slot[k];
    // tiles r covers hold the CPU's pixels, the others load again
    for (uint32_t ty = r.y / kTileH; ty <= (r.y + r.h - 1) / kTileH; ++ty)
        for (uint32_t tx = r.x / kTileW; tx <= (r.x + r.w - 1) / kTileW; ++tx) sl.tile[size_t{ty} * sl.tx + tx] = 0;
    slot_need(d, k, r.x, r.y, r.w, r.h, false);
}

// Pixel values of the format to the board's 0x00BBGGRR
uint32_t board_pixel(PipeFmt f, uint32_t v) { return plain(f) == PipeFmt::kR8G8B8A8Unorm ? v & 0xffffff : board_rgb(v); }

bool color_2d_hook(FbDev* self, const ColorOp& op) {
    ImpactDev* d = dev_of(self);
    const ColorSurf& ds = *op.dst;
    const int32_t i = op.bytes == 4 ? color_slot(d, ds, true) : -1;
    if (i < 0 || op.x + op.w > ds.width || op.y + op.h > ds.height) return false;
    const auto k = static_cast<uint32_t>(i);
    if (op.kind == ColorOpKind::kCopy) {
        const ColorSurf& ss = *op.src;
        return copy_in(d, k, op.x, op.y, ss.vram_off, ss.pitch, ss.tiling ? ss.fmt : ds.fmt, ss.tiling == 1, op.sx, op.sy, op.w, op.h);
    }
    if (op.kind == ColorOpKind::kMono && ((op.w & 7) || size_t{op.w / 8} * op.h > op.bits_len)) return false;
    if (!slot_need(d, k, op.x, op.y, op.w, op.h, true)) return false;
    slot_touch(d, k, op.x, op.y, op.w, op.h);
    const uint32_t fg = board_pixel(ds.fmt, op.pixel);
    if (op.kind == ColorOpKind::kFill) return fill_rect(d, k, op.x, op.y, op.w, op.h, fg);
    return mono_rect(d, k, op.x, op.y, op.w, op.h, fg, board_pixel(ds.fmt, op.back), op.bits, op.w / 8);
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_2d_accel = true;
    b.hw_fill_rect = hw_fill_rect_hook;
    b.hw_blit_2d = hw_blit_2d_hook;
    b.hw_blit_mono1bpp = hw_blit_mono_hook;
    b.hw_set_scanout = hw_set_scanout_hook;
    b.pipe_write = pipe_write_hook;
    b.pipe_write_rows = pipe_write_rows_hook;
    b.pipe_copy = pipe_copy_hook;
    b.pipe_cpu_wrote = pipe_cpu_wrote_hook;
    b.hw_vram_free = hw_vram_free_hook;
    b.color_layout = color_layout_hook;
    b.color_show = color_show_hook;
    b.color_cpu_begin = color_cpu_begin_hook;
    b.color_cpu_end = color_cpu_end_hook;
    b.color_2d = color_2d_hook;
    b.tile_scanout = true;
}

} // namespace fb::impact
