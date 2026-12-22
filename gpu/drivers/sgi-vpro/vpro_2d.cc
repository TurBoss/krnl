// SGI VPro (Odyssey) 2D: board objects over host surfaces, X server fills, copies and stipples, scanout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-vpro/vpro.h"

namespace fb::vpro {

namespace {

constexpr PipeFmt kScreenFmt = PipeFmt::kB8G8R8A8Unorm; // Fmt2d kXrgb8888
constexpr uint32_t kMaxObjPx = 4096;                    // 12-bit coordinates of the clip words
constexpr uint32_t kSlotEmpty = 0xffffff;
constexpr uint32_t kEnFill = 0x00100000, kEnOpaqueStipple = 0x00120018;
constexpr uint32_t kStipPrim = 0x04, kStipOpaque = 0x10;

// odsyInitDefaultHW's GE and raster state (Linux odsy_idhw_state, T)
constexpr uint32_t kIdhwState[] = {
    0x20008003, 0x21008010, 0x22008000, 0x23008002, 0x2400800c, 0x2500800e, 0x27008000, 0x28008000,
    0x290080d6, 0x2a0080e0, 0x2c0080ea, 0x2e008380, 0x2f008000, 0x30008000, 0x31008000, 0x32008000,
    0x33008000, 0x34008000, 0x35008000, 0x310081e0,
    0x9080bda2, 0x3f800000, 0x3f000000, 0xbf800000, 0x00000000, 0x4e000000, 0x40400000, 0x4e000000,
    0x4d000000, 0, 0, 0, 0, 0, 0, 0, 0,
    0x34008000,
    0x9080bdc8, 0x3f800000, 0, 0, 0x3f000000, 0, 0x3f800000, 0, 0x3f000000, 0, 0, 0x3f800000,
    0, 0, 0, 0, 0x3f800000,
    0x34008010,
    0x908091df, 0, 0, 0, 0x3f800000,
    0x34008000,
    0x00010845, 0, 0x000076ff,
    0x00010452, 0x01ffffff,
    0x00010841, 0, 0,
    0x00010443, 0xfa, 0x00010046, 0x00010046, 0x00010019, 0x00010443, 0x96, 0x00010046,
    0x00010046, 0x00010046, 0x00010046, 0x00010443, 0xfa, 0x00010046, 0x00010046,
    0x00010840, 0, 0,
    0x00011c16, 0, 0, 0, 0, 0x03000000, 0, 0,
    0x0001141b, 1, 0, 0, 0, 0,
    0x00010405, 0x2000,
    0x00013c38, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x0001203b, 0x1000, 0, 0x1000, 0, 0x1000, 0, 0x1000, 0,
    0x00010415, 0xa,
    0x0001084a, 0x80, 0x80,
    0x00010443, 0xfa, 0x00010046, 0x00010046, 0x00010019, 0x00010443, 0x96, 0x00010046,
    0x00010046, 0x00010046, 0x00010046, 0x00010443, 0xfa, 0x00010046, 0x00010046,
    0x00010424, 3,
    0x00010443, 0x96, 0x00010046, 0x00010046, 0x00010046, 0x00010046, 0x00010443, 0xfa,
    0x00010046, 0x00010046,
    0x00010451, 1,
    0x00010443, 0xfa, 0x00010046, 0x00010046, 0x00010019, 0x00010443, 0x96, 0x00010046,
    0x00010046, 0x00010046, 0x00010046, 0x00010443, 0xfa, 0x00010046, 0x00010046,
};

// X start's display mode table (Linux odsy_dpy_mode_table, 8-byte set)
constexpr uint32_t kMainDid[] = {0x4b5f00, 0x4b5f10, 0x4b5f20, 0x4b5f30, 0x4b5100, 0x4b5c00, 0x4b4600, 0x520e00,
                                 0x4b59a6, 0x4b57a6, 0x5215a6, 0x5213a6, 0x600da6, 0x521590, 0x4b5f01};
constexpr uint32_t kDb8Did[] = {0x521101, 0x521c01, 0x520601, 0x5219a7, 0x5217a7};
constexpr uint32_t kOvlDid[] = {0xa1, 0xa9, 0xb1, 0xbb, 0xc3};
constexpr uint32_t kOvlFirstDid = 32;

PipeFmt plain(PipeFmt f) {
    if (f == PipeFmt::kB5G6R5Unorm) return f;
    return f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kR8G8B8A8Srgb ? PipeFmt::kR8G8B8A8Unorm : PipeFmt::kB8G8R8A8Unorm;
}
uint32_t c12(uint32_t c) { return (c & 0xff) << 4 | (c & 0xff) >> 4; }
uint32_t screen_word(uint32_t px) { return (px >> 16 & 0xff) | (px & 0xff00ff00u) | (px & 0xff) << 16; }

void clip_object(VproDev* d, const Obj& o) {
    put(d, kCmdBounds, 0u, (o.w - 1) << 12 | (o.h - 1));
    for (int i = 0; i < 3; ++i) put(d, kSlotEmpty, 0u);
}

// The X restore: drawable, enables, colour, plane mask, logic op (xf86-video-vpro vpro_put_state, T)
void x_state(VproDev* d) {
    put_n(d, kSync);
    put(d, kCmdEnables, kEnFill);
    put(d, kCmdColor4ub, 0u, 0u, 0u, 0u);
    put(d, kCmdPlaneMask, 0x00ff0ff0u, 0x00ff0ff0u, 0u, 0xffu);
    put(d, kCmdAlu, 3u);
    put(d, kCmdBlend, 0x200u, 0u, 0u);
}

// X init's odsyClearPlanes: the whole screen to the root DID in the overlay layer (Linux odsy_did_paint)
void did_paint_screen(VproDev* d) {
    put_n(d, kIdhwState);
    put(d, kCmdScissor, 0xfffu, 0xfffu);
    put(d, kCmdBounds, 0u, (d->prom_w - 1) << 12 | (d->prom_h - 1));
    for (int i = 0; i < 3; ++i) put(d, kSlotEmpty, 0u);
    put(d, kCmdOrigin, 0u, 0u, kCmdDidCmp, 0u, 0u);
    put_n(d, kSync);
    put(d, kCmdEnables, 0x00080000u, 0x22008001u, 0x23008003u);
    put_n(d, kFlush);
    put(d, kCmdSelect, 3u);
    put_n(d, kPre);
    put(d, 0xce80cc08u, 0u, 0u, 0u, 0xc580c406u, kRootDid << 3);
    put(d, kCmdPlaneMask, 0xf8u << 12, 1u, 0u, 0xffu, kCmdAlu, 3u);
    put_n(d, kFlush);
    const uint32_t ws[4] = {0x20080080, 0, 0x20880080, 0x20080080};
    for (int i = 0; i < 4; ++i) {
        put(d, kCmdBuffer, d->ovl_base, d->scan_pitch16, ws[i], 0u);
        if (i == 0 || i == 3) put_n(d, kPre);
        if (i == 2) put_n(d, kFlush);
    }
    put(d, kCmdBegin, kPrimQuads, kCmdVertex2i, 0u, 0u, kCmdVertex2i, 0u, d->prom_h);
    put(d, kCmdVertex2i, d->prom_w, d->prom_h, kCmdVertex2i, d->prom_w, 0u, kCmdEnd);
}

bool overlaps(const Cache& c, uint64_t off, uint64_t bytes) { return c.used && bytes && off < c.end() && c.off < off + bytes; }

// The rows of [off, off + bytes) in cache c
bool rows_of(const Cache& c, uint64_t off, uint64_t bytes, uint32_t& y0, uint32_t& y1) {
    if (!overlaps(c, off, bytes)) return false;
    const uint64_t a = off > c.off ? off - c.off : 0, b = off + bytes < c.end() ? off + bytes - c.off : c.end() - c.off;
    y0 = static_cast<uint32_t>(a / c.pitch), y1 = static_cast<uint32_t>((b + c.pitch - 1) / c.pitch);
    return true;
}

// Host rows of cache c to the board, those in [c0, c1) excepted
bool load_except(VproDev* d, uint32_t i, uint32_t a, uint32_t b, uint32_t c0, uint32_t c1) {
    auto load = [&](uint32_t y0, uint32_t y1) {
        const Obj& o = d->objs[i];
        return y0 >= y1 || put_color(d, o, host(d, o.color.off + uint64_t{y0} * o.color.pitch), o.color.pitch, o.color.fmt, 0, y0, o.color.w, y1 - y0);
    };
    if (c0 >= c1 || c1 <= a || c0 >= b) return load(a, b);
    return load(a, c0 > a ? c0 : a) && load(c1 < b ? c1 : b, b);
}

void drop_color(VproDev* d, uint32_t i) {
    Obj& o = d->objs[i];
    o.color = Cache{};
    if (!o.main && !o.zs.used) obj_free(d, i);
}

} // namespace

// Room in the pool: the least recently used object or texture not touched by the current operation leaves the board
bool evict_one(VproDev* d, uint64_t keep_from) {
    int32_t v = -1, t = -1;
    for (size_t i = 1; i < d->objs.size(); ++i)
        if (d->objs[i].live && d->objs[i].used_at < keep_from && (v < 0 || d->objs[i].used_at < d->objs[v].used_at)) v = static_cast<int32_t>(i);
    for (size_t i = 0; i < d->texs.size(); ++i)
        if (d->texs[i].live && d->texs[i].used_at < keep_from && (t < 0 || d->texs[i].used_at < d->texs[t].used_at)) t = static_cast<int32_t>(i);
    if (t >= 0 && (v < 0 || d->texs[t].used_at < d->objs[v].used_at)) {
        tex_free(d, static_cast<uint32_t>(t));
        return true;
    }
    if (v < 0) return false;
    const bool ok = flush_obj(d, static_cast<uint32_t>(v));
    d->objs[v].color = d->objs[v].zs = Cache{};
    obj_free(d, static_cast<uint32_t>(v));
    return ok;
}

bool obj_new(VproDev* d, uint32_t w, uint32_t h, uint32_t& index) {
    if (!w || !h || w > kMaxObjPx || h > kMaxObjPx) return false;
    const uint32_t cols = tile_cols(w), rows = (h + kTilePx - 1) / kTilePx;
    const uint64_t units = uint64_t{cols} * rows * kTilePx * kTilePx * 8 / kUnit;
    uint32_t base = 0;
    // pool objects of the vendor allocator are 16 KiB aligned
    const uint64_t keep = d->clock;
    while (!board_alloc(d, static_cast<uint32_t>(units), 0x400, base))
        if (units > d->pool_end - d->pool_base || !evict_one(d, keep)) return false;
    size_t i = 1;
    while (i < d->objs.size() && d->objs[i].live) ++i;
    if (i == d->objs.size() && !d->objs.push({})) {
        board_free(d, base, static_cast<uint32_t>(units));
        return false;
    }
    Obj& o = d->objs[i];
    o = Obj{};
    o.live = true, o.base = base, o.units = static_cast<uint32_t>(units), o.pitch16 = cols, o.w = w, o.h = h, o.used_at = ++d->clock;
    index = static_cast<uint32_t>(i);
    return true;
}

void obj_free(VproDev* d, uint32_t i) {
    Obj& o = d->objs[i];
    if (!o.live || o.main) return;
    if (d->sel_d == (o.base | 0x80000000u)) d->sel_d = ~0u;
    if (d->cur_buf[0] == o.base) d->cur_buf[0] = ~0u;
    board_free(d, o.base, o.units);
    o = Obj{};
}

// odsyPushBufferSelect: the flush, 0x10424 S, the preamble, 0x608 D and 0x609 R; pool objects as pbuffers with their
// own clip (odsyClipPush), the screen with X's root clip (Linux odsy_select)
bool select(VproDev* d, const Obj* draw, uint32_t m) {
    const Obj& o = draw ? *draw : d->objs[0];
    const uint32_t dw = o.base | 0x80000000u;
    const bool win = !o.main;
    if (d->sel_d == dw && d->sel_m == m && (!win || d->sel_clip)) return true;
    put_n(d, kFlush);
    put(d, kCmdSelect, m);
    put_n(d, kPre);
    put(d, kCmdDrawBase, dw, kCmdReadBase, dw);
    if (win) {
        put_n(d, kFlush);
        put(d, 0x31008140u, 0x9000bda2u, kCmdSyncB, kCmdOrigin, 0u, 0u, kCmdDidCmp, d->ovl_base, 0u);
        put(d, kCmdBounds, 0u, (o.w - 1) << 12 | (o.h - 1));
        for (int i = 0; i < 3; ++i) put(d, kSlotEmpty, 0u);
        put(d, 0x31008000u, kCmdPreBuffer);
        put_n(d, kPre);
        put(d, kCmdDrawBase, dw, 0x0000060au, 0u, kCmdReadBase, dw, 0x0000060bu, 0u);
        for (uint32_t r = 0x60c; r <= 0x60f; ++r) put(d, r, 0u);
    } else if (d->sel_clip) {
        put(d, kCmdBounds, 0u, (d->prom_w - 1) << 12 | (d->prom_h - 1));
        for (int i = 0; i < 3; ++i) put(d, kSlotEmpty, 0u);
        put(d, kCmdOrigin, 0u, 0u, kCmdDidCmp, 0u, 0u);
    }
    d->sel_d = dw, d->sel_m = m, d->sel_clip = win;
    d->cur_buf[0] = ~0u;
    return true;
}

// 0x11017 with the re-select brackets of the X server (vpro_set_target)
void set_drawable(VproDev* d, const Obj& o, bool no_dst_read) {
    const uint32_t w[4] = {o.base, o.pitch16, (no_dst_read ? kBufNoDstRead : 0) | kBufFmt8, 0};
    if (!__builtin_memcmp(w, d->cur_buf, sizeof(w))) return;
    put_n(d, kFlush);
    put(d, kCmdBuffer, w[0], w[1], w[2], w[3]);
    put_n(d, kPre);
    clip_object(d, o);
    __builtin_memcpy(d->cur_buf, w, sizeof(w));
}

void default_state(VproDev* d) {
    for (uint32_t i = 0; i < sizeof(kMainDid) / 4; ++i) (void)dbe_op7(d, dbe_dpy_mode(i), kMainDid[i]);
    for (uint32_t i = 0; i < sizeof(kDb8Did) / 4; ++i) (void)dbe_op7(d, dbe_dpy_mode(sizeof(kMainDid) / 4 + i), kDb8Did[i]);
    for (uint32_t i = 0; i < sizeof(kOvlDid) / 4; ++i) (void)dbe_op7(d, dbe_dpy_mode(kOvlFirstDid + i), kOvlDid[i]);
    // the root drawable selected, as X has it before its plane clear
    d->sel_d = ~0u, d->sel_clip = false;
    (void)select(d, nullptr, 3);
    did_paint_screen(d);
    x_restore(d);
    (void)select(d, nullptr, 3);
}

// X's start after GL: the default state, height 0, scissor off, the TrueColor colour path (xf86-video-vpro
// vpro_build_restore, T)
void x_restore(VproDev* d) {
    put_n(d, kIdhwState);
    put(d, kCmdHeight, 0u, kCmdScissor, 0xfffu, 0xfffu, 0x22008000u, 0x23008002u);
    x_state(d);
    d->sel_d = ~0u, d->sel_clip = false, d->cur_buf[0] = ~0u, d->state_3d = false, d->hw = Hw3d{};
}

int32_t color_obj(VproDev* d, uint64_t off, uint32_t pitch, PipeFmt fmt, uint32_t w, uint32_t h, bool claim) {
    const uint32_t cpp = pipe::fmt_info(fmt).bytes;
    if (!color_fmt_ok(fmt) || !pitch || pitch % 4 || off % 4 || w > pitch / cpp || !h || off + uint64_t{pitch} * h > d->base.vram_bytes) return -1;
    for (size_t i = 0; i < d->objs.size(); ++i) {
        Obj& o = d->objs[i];
        if (!o.color.used || o.color.off != off) continue;
        if (o.color.pitch == pitch && plain(o.color.fmt) == plain(fmt) && h <= o.h && w <= o.color.w) {
            if (h > o.color.h) o.color.h = h;
            o.used_at = ++d->clock;
            return static_cast<int32_t>(i);
        }
        if (!claim || !flush_obj(d, static_cast<uint32_t>(i))) return -1;
        drop_color(d, static_cast<uint32_t>(i));
    }
    if (!claim) return -1;
    forget(d, off, uint64_t{pitch} * h, true);
    // rows in steps of 64 as surfaces are touched from the top
    const uint64_t fit = (d->base.vram_bytes - off) / pitch;
    uint32_t rows = (h + 63) & ~63u;
    if (rows > fit) rows = static_cast<uint32_t>(fit);
    if (rows > kMaxObjPx) rows = kMaxObjPx;
    uint32_t i;
    if (rows < h || !obj_new(d, pitch / cpp < kMaxObjPx ? pitch / cpp : kMaxObjPx, rows, i)) return -1;
    Obj& o = d->objs[i];
    if (w > o.w) {
        obj_free(d, i);
        return -1;
    }
    o.color.used = true, o.color.off = off, o.color.pitch = pitch, o.color.fmt = plain(fmt), o.color.w = o.w, o.color.h = h;
    return static_cast<int32_t>(i);
}

bool color_rows(VproDev* d, uint32_t i, uint32_t y0, uint32_t y1, bool covered) {
    Cache& c = d->objs[i].color;
    const uint32_t c0 = covered ? y0 : 0, c1 = covered ? y1 : 0;
    if (c.vy0 >= c.vy1) {
        if (!load_except(d, i, y0, y1, c0, c1)) return false;
        c.vy0 = y0, c.vy1 = y1;
        return true;
    }
    if (y0 < c.vy0 && !load_except(d, i, y0, c.vy0, c0, c1)) return false;
    if (y1 > c.vy1 && !load_except(d, i, c.vy1, y1, c0, c1)) return false;
    c.vy0 = y0 < c.vy0 ? y0 : c.vy0, c.vy1 = y1 > c.vy1 ? y1 : c.vy1;
    return true;
}

// The rectangle the board holds newer goes back to host memory
bool flush_obj(VproDev* d, uint32_t i) {
    Obj& o = d->objs[i];
    bool ok = true;
    if (o.color.used && o.color.dirty()) {
        Cache& c = o.color;
        const uint32_t cpp = pipe::fmt_info(c.fmt).bytes;
        ok = get_color(d, o, host(d, c.off + uint64_t{c.dy0} * c.pitch + c.dx0 * cpp), c.pitch, c.fmt, c.dx0, c.dy0, c.dx1 - c.dx0, c.dy1 - c.dy0);
        c.clean();
    }
    if (o.zs.used && o.zs.dirty()) ok = flush_zs(d, i) && ok;
    return ok;
}

void flush_all(VproDev* d) {
    for (size_t i = 0; i < d->objs.size(); ++i)
        if (d->objs[i].live) (void)flush_obj(d, static_cast<uint32_t>(i));
}

// Caches of [off, off + bytes) leave the board, written back first if flush
void forget(VproDev* d, uint64_t off, uint64_t bytes, bool flush) {
    for (size_t i = 0; i < d->objs.size(); ++i) {
        Obj& o = d->objs[i];
        if (!o.live) continue;
        const bool c = overlaps(o.color, off, bytes), z = overlaps(o.zs, off, bytes);
        if (!c && !z) continue;
        if (flush) (void)flush_obj(d, static_cast<uint32_t>(i));
        if (c) o.color = Cache{};
        if (z) o.zs = Cache{}, o.z_ok = o.s_ok = false;
        if (!o.main && !o.color.used && !o.zs.used) obj_free(d, static_cast<uint32_t>(i));
    }
    // a freed range takes its textures off the board, a claimed one makes them stale
    for (size_t i = 0; i < d->texs.size(); ++i) {
        TexObj& t = d->texs[i];
        if (!t.live || !bytes || off >= t.off + t.bytes || t.off >= off + bytes) continue;
        if (flush) t.loaded = false;
        else tex_free(d, static_cast<uint32_t>(i));
    }
}

// The CPU changed host memory: loaded rows there go stale; the shown surface follows at once
void cpu_wrote(VproDev* d, uint64_t off, uint64_t bytes) {
    for (size_t i = 0; i < d->objs.size(); ++i) {
        Obj& o = d->objs[i];
        uint32_t y0, y1;
        if (o.live && rows_of(o.color, off, bytes, y0, y1)) {
            Cache& c = o.color;
            y0 = y0 > c.vy0 ? y0 : c.vy0, y1 = y1 < c.vy1 ? y1 : c.vy1;
            if (y0 < y1 && o.main) (void)load_except(d, static_cast<uint32_t>(i), y0, y1, 0, 0);
            else if (y0 < y1) c.vy0 = c.vy1 = 0;
        }
        if (o.live && overlaps(o.zs, off, bytes)) o.z_ok = o.s_ok = false, o.zs.clean();
    }
    for (TexObj& t : d->texs)
        if (t.live && bytes && off < t.off + t.bytes && t.off < off + bytes) t.loaded = false;
}

static void x_mode(VproDev* d) {
    if (d->state_3d) leave_3d(d);
}

// A QUADS rectangle [x, x + w) x [y, y + h) in the traced corner order
static void rect(VproDev* d, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    put(d, kCmdBegin, kPrimQuads, kCmdVertex2i, x, y, kCmdVertex2i, x, y + h);
    put(d, kCmdVertex2i, x + w, y + h, kCmdVertex2i, x + w, y, kCmdEnd);
}

bool fill(VproDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t word) {
    if (!w || !h) return true;
    x_mode(d);
    (void)select(d, nullptr, 3);
    const Obj& o = d->objs[i];
    put_n(d, kSync);
    put(d, kCmdEnables, kEnFill, kCmdColor4ub, word & 0xff, word >> 8 & 0xff, word >> 16 & 0xff, word >> 24);
    put(d, kCmdPlaneMask, 0x00ff0ff0u, 0x00ff0ff0u, 0u, 0xffu, kCmdAlu, 3u);
    set_drawable(d, o, true);
    rect(d, x, y, w, h);
    ++d->fills;
    return !d->dead;
}

// 0x2031 rectangle copies, one packet each (Buzz A minor 1: bands of 3 or 6 rows, odsyCopySDRAM)
bool copy(VproDev* d, uint32_t si, uint32_t sx, uint32_t sy, uint32_t di, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
    if (!w || !h) return true;
    x_mode(d);
    (void)select(d, nullptr, 3);
    const Obj &s = d->objs[si], &t = d->objs[di];
    uint32_t dir = 0;
    if (si == di) dir = (dx > sx ? kCopyRightLeft : 0) | (dy > sy ? kCopyBottomUp : 0);
    const bool bands = d->buzz_major == 0 && d->buzz_minor == 1;
    const uint32_t rows = bands ? ((dx & 63) + w < 64 ? 6 : 3) : h;
    for (uint32_t y = 0; y < h;) {
        const uint32_t r = h - y < rows ? h - y : rows, oy = dir & kCopyBottomUp ? h - y - r : y;
        put_n(d, kFlush);
        put(d, kCmdUnitSel, 0x00120000u, kCmdCopy, s.base, (sy + oy) << 16 | sx, kCopyW2 | t.pitch16 << 16 | s.pitch16);
        put(d, r << 16 | w, kCopyFmt8, t.base, (dy + oy) << 16 | dx, kCopyDir8 | dir);
        y += r;
    }
    d->cur_buf[0] = ~0u;
    ++d->copies;
    return !d->dead;
}

// odsyDrawMonoPixels pieces through the polygon stipple: 16x64, 32x32 or 64x16, bit 31 the leftmost pixel; opaque,
// the background in the blend constant (xf86-video-vpro vpro_mono_rects, T)
bool mono(VproDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits, uint32_t stride) {
    if (!w || !h) return true;
    x_mode(d);
    (void)select(d, nullptr, 3);
    const Obj& o = d->objs[i];
    put(d, kCmdBlend, 0x200u, c12(bg) << 12 | c12(bg >> 8), c12(bg >> 16) << 12 | c12(bg >> 24));
    put_n(d, kSync);
    put(d, kCmdEnables, kEnOpaqueStipple, kCmdColor4ub, fg & 0xff, fg >> 8 & 0xff, fg >> 16 & 0xff, fg >> 24);
    put(d, kCmdPlaneMask, 0x00ffffffu, 0x00ffffffu, 0u, 0xffu, kCmdAlu, 3u);
    set_drawable(d, o, false);
    const uint32_t geom = w <= 16 ? 2 : w <= 32 ? 0 : 1, cw = geom == 2 ? 16 : geom == 0 ? 32 : 64, ch = geom == 2 ? 64 : geom == 0 ? 32 : 16;
    for (uint32_t cy = 0; cy < h; cy += ch)
        for (uint32_t cx = 0; cx < w; cx += cw) {
            const uint32_t ew = w - cx < cw ? w - cx : cw, eh = h - cy < ch ? h - cy : ch;
            uint32_t pat[32] = {};
            for (uint32_t r = 0; r < eh; ++r)
                for (uint32_t c = 0; c < ew; ++c) {
                    const uint32_t X = cx + c, Y = cy + r;
                    if (!(bits[size_t{Y} * stride + X / 8] >> (7 - X % 8) & 1)) continue;
                    if (geom == 2) pat[r >> 1] |= (r & 1 ? 0x8000u : 0x80000000u) >> c;
                    else if (geom == 1) pat[2 * r + (c >> 5)] |= 0x80000000u >> (c & 31);
                    else pat[r] |= 0x80000000u >> c;
                }
            put_n(d, kSync);
            put(d, kCmdStippleCtl, kStipPrim | kStipOpaque | geom, kCmdStipple0);
            d->cmd.append(pat, 16);
            put(d, kCmdStipple1);
            d->cmd.append(pat + 16, 16);
            rect(d, x + cx, y + cy, ew, eh);
        }
    put(d, kCmdBlend, 0x200u, 0u, 0u);
    ++d->monos;
    return !d->dead;
}

namespace {

void touch(VproDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    d->objs[i].color.touch(x, y, x + w, y + h);
    d->objs[i].used_at = ++d->clock;
}

// The object of a 2D destination with rows [y, y + h) current
int32_t target(VproDev* d, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (d->dead || !w || !h) return -1;
    const int32_t i = color_obj(d, off, pitch_px * 4, kScreenFmt, pitch_px, y + h, true);
    if (i < 0 || x + w > d->objs[i].color.w) return -1;
    return color_rows(d, static_cast<uint32_t>(i), y, y + h, !x && w == d->objs[i].color.w) ? i : -1;
}

bool hw_fill_rect_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    VproDev* d = dev_of(self);
    const int32_t i = target(d, off, pitch_px, x, y, w, h);
    if (i < 0) return false;
    touch(d, static_cast<uint32_t>(i), x, y, w, h);
    return fill(d, static_cast<uint32_t>(i), x, y, w, h, screen_word(rgb));
}

bool hw_blit_mono_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg,
                       uint32_t bg, const uint8_t* bits, size_t bits_len) {
    VproDev* d = dev_of(self);
    if ((w & 7) || size_t{w / 8} * h > bits_len) return false;
    const int32_t i = target(d, off, pitch_px, x, y, w, h);
    if (i < 0) return false;
    touch(d, static_cast<uint32_t>(i), x, y, w, h);
    return mono(d, static_cast<uint32_t>(i), x, y, w, h, screen_word(fg), screen_word(bg), bits, w / 8);
}

bool hw_blit_2d_hook(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                     uint32_t w, uint32_t h) {
    VproDev* d = dev_of(self);
    if (d->dead || !w || !h) return false;
    const uint32_t pitch = pitch_px * 4;
    int32_t si = color_obj(d, src, pitch, kScreenFmt, pitch_px, sy + h, false);
    if (si >= 0 && sx + w > d->objs[si].color.w) return false;
    if (si >= 0) d->objs[si].used_at = ++d->clock;
    const int32_t di = target(d, dst, pitch_px, dx, dy, w, h);
    if (di < 0) return false;
    // the destination's claim may have flushed and dropped the source
    si = color_obj(d, src, pitch, kScreenFmt, pitch_px, sy + h, false);
    if (si >= 0 && !color_rows(d, static_cast<uint32_t>(si), sy, sy + h, false)) return false;
    touch(d, static_cast<uint32_t>(di), dx, dy, w, h);
    if (si >= 0) return copy(d, static_cast<uint32_t>(si), sx, sy, static_cast<uint32_t>(di), dx, dy, w, h);
    // the source in host memory is current: nothing on the board is newer
    return put_color(d, d->objs[di], host(d, src + uint64_t{sy} * pitch + sx * 4u), pitch, kScreenFmt, dx, dy, w, h);
}

// The display set shows the main layer: the shown surface moves there, by a board copy or from host memory
bool hw_set_scanout_hook(FbDev* self, uint32_t off, bool) {
    VproDev* d = dev_of(self);
    if (d->dead) return false;
    const uint32_t pitch = d->base.pitch, w = d->cur_w, h = d->cur_h;
    Obj& m = d->objs[0];
    if (m.color.used && m.color.off == off && m.color.pitch == pitch) return color_rows(d, 0, 0, h, false);
    if (!flush_obj(d, 0)) return false;
    m.color = Cache{};
    int32_t i = color_obj(d, off, pitch, kScreenFmt, w, h, false);
    Cache c;
    c.used = true, c.off = off, c.pitch = pitch, c.fmt = kScreenFmt, c.w = w, c.h = h;
    if (i > 0) {
        Obj& o = d->objs[i];
        if (!color_rows(d, static_cast<uint32_t>(i), 0, h, false) || !copy(d, static_cast<uint32_t>(i), 0, 0, 0, 0, 0, w, h)) return false;
        c.dx0 = o.color.dx0, c.dy0 = o.color.dy0, c.dx1 = o.color.dx1 < w ? o.color.dx1 : w, c.dy1 = o.color.dy1 < h ? o.color.dy1 : h;
        c.vy0 = 0, c.vy1 = h;
        drop_color(d, static_cast<uint32_t>(i));
        m.color = c;
        d->shown_off = off, d->shown = true;
        return true;
    }
    forget(d, off, uint64_t{pitch} * h, true);
    m.color = c;
    d->shown_off = off, d->shown = true;
    return color_rows(d, 0, 0, h, false);
}

bool pipe_write_hook(FbDev* self, uint64_t dst, const void* data, uint32_t bytes) {
    VproDev* d = dev_of(self);
    if (dst + bytes > d->base.vram_bytes) return false;
    hw_wait_idle_hook(self);
    __builtin_memcpy(host(d, dst), data, bytes);
    cpu_wrote(d, dst, bytes);
    return !d->dead;
}

bool pipe_write_rows_hook(FbDev* self, uint64_t dst, uint64_t pitch, const void* data, uint32_t row, uint32_t rows) {
    VproDev* d = dev_of(self);
    if (!rows || dst + pitch * (rows - 1) + row > d->base.vram_bytes) return false;
    hw_wait_idle_hook(self);
    for (uint32_t r = 0; r < rows; ++r) __builtin_memcpy(host(d, dst + r * pitch), static_cast<const uint8_t*>(data) + size_t{r} * row, row);
    cpu_wrote(d, dst, pitch * (rows - 1) + row);
    return !d->dead;
}

bool pipe_copy_hook(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes) {
    VproDev* d = dev_of(self);
    if (dst + bytes > d->base.vram_bytes || src + bytes > d->base.vram_bytes) return false;
    hw_wait_idle_hook(self);
    __builtin_memmove(host(d, dst), host(d, src), bytes);
    cpu_wrote(d, dst, bytes);
    return !d->dead;
}

void pipe_cpu_wrote_hook(FbDev* self, uint64_t off, uint64_t bytes) { cpu_wrote(dev_of(self), off, bytes); }

void hw_vram_free_hook(FbDev* self, uint64_t off, uint64_t bytes) { forget(dev_of(self), off, bytes, false); }

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect_hook;
    b.hw_blit_2d = hw_blit_2d_hook;
    b.hw_blit_mono1bpp = hw_blit_mono_hook;
    b.hw_set_scanout = hw_set_scanout_hook;
    b.pipe_write = pipe_write_hook;
    b.pipe_write_rows = pipe_write_rows_hook;
    b.pipe_copy = pipe_copy_hook;
    b.pipe_cpu_wrote = pipe_cpu_wrote_hook;
    b.hw_vram_free = hw_vram_free_hook;
    b.scanout_align = 4096;
}

} // namespace fb::vpro
