// SGI VPro (Odyssey): pixel DMA with the 0x80-byte descriptors of odsyDMAOp, host colour formats
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-vpro/vpro.h"

#include "core/shader/fmath.h"

namespace fb::vpro {

namespace {

struct Ent {
    uint64_t a = 0;
    uint32_t len = 0;
};

// Page entries of one descriptor band: one per 16 KiB block, a row crossing a block continues in the next entry
struct Band {
    Ent e[kDescPages];
    uint32_t n = 0;
    uint64_t next = 0; // where the board reads next in the last entry
};

uint64_t host_size(const VproDev* d, const HostRows& h) { return h.stage ? d->stage.bytes : d->base.vram_bytes; }

// The bus address of host byte pos and the bytes contiguous from there
uint64_t bus_of(const VproDev* d, const HostRows& h, uint64_t pos, uint64_t& room) {
    if (h.stage) {
        room = d->stage.bytes - pos;
        return d->stage.bus + pos;
    }
    const uint64_t page = pos / d->page, in = pos % d->page;
    room = d->page - in;
    for (uint64_t p = page + 1; p < d->host_bus.size() && d->host_bus[p] == d->host_bus[p - 1] + d->page; ++p) room += d->page;
    return d->host_bus[page] + in;
}

bool band_add_row(const VproDev* d, const HostRows& h, Band& b, uint64_t s, uint32_t bytes, uint32_t gap) {
    Band t = b;
    for (uint64_t pos = s, end = s + bytes; pos < end;) {
        uint64_t room;
        const uint64_t a = bus_of(d, h, pos, room);
        uint64_t len = room < end - pos ? room : end - pos;
        const uint64_t block = kSpanMax - (a & (kSpanMax - 1));
        if (len > block) len = block;
        Ent* l = t.n ? &t.e[t.n - 1] : nullptr;
        const uint64_t want = t.next + (pos == s ? gap : 0);
        if (l && a == want && (a & ~uint64_t{kSpanMax - 1}) == (l->a & ~uint64_t{kSpanMax - 1})) {
            l->len += static_cast<uint32_t>(len);
        } else {
            if (t.n == kDescPages) return false;
            t.e[t.n++] = {a, static_cast<uint32_t>(len)};
        }
        t.next = a + len;
        pos += len;
    }
    b = t;
    return true;
}

void put_be(uint8_t* p, uint32_t v) { abi::wr_be32(p, v); }

// Descriptors filled so far go to the board: unit select, flags clear, addresses, then the token. After 3D drawing
// a read starts with the flush preamble (Mesa ody_emit_read_drain, T)
bool send_group(VproDev* d, uint32_t n, bool drain) {
    if (!n) return true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (drain) put_n(d, kFlush);
    put(d, kCmdUnitSel, 0x00120000u);
    if (!submit(d)) return false;
    wr(d, kFlagsClr, 0x800);
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t p = d->desc.bus + uint64_t{i} * kDescBytes;
        put(d, kCmdDmaAddr, dma_pack(p >> 24), dma_pack(p), 0u);
    }
    return fence_wait(d, fence(d));
}

// One descriptor of rows [r0, r0 + rows) at slot n
void put_desc(VproDev* d, const Xfer& x, uint32_t n, uint32_t r0, uint32_t rows, uint32_t gap, uint32_t bytes, const Band& b) {
    uint8_t* p = d->desc.va + n * kDescBytes;
    __builtin_memset(p, 0, kDescBytes);
    put_be(p, x.board);
    put_be(p + 4, (x.bottom_up ? x.y + x.h - r0 - rows : x.y + r0) << 16 | x.x);
    put_be(p + 8, x.pitch16);
    put_be(p + 12, rows << 16 | x.w);
    put_be(p + 16, x.fmt);
    put_be(p + 20, gap);
    put_be(p + 24, bytes);
    put_be(p + 28, x.dir);
    for (uint32_t i = 0; i < b.n; ++i) {
        put_be(p + 32 + 8 * i, static_cast<uint32_t>(b.e[i].a >> 16));
        put_be(p + 36 + 8 * i, static_cast<uint32_t>((b.e[i].a & 0xffff) << 16 | b.e[i].len));
    }
}

// Descriptors of the whole rows of x from slot n on, at most kBandBytes / host pitch rows each (Linux
// odsy_dma_build_rect); full: the slots ran out, n then is where the rows not described start
template <typename Full> bool build(VproDev* d, const Xfer& x, const HostRows& h, uint32_t& n, Full&& full) {
    const uint32_t bytes = x.w * dir_cpp(x.dir), gap = h.pitch - bytes, cap = kBandBytes / h.pitch ? kBandBytes / h.pitch : 1;
    for (uint32_t r0 = 0; r0 < x.h;) {
        Band b;
        uint32_t rows = 0;
        while (r0 + rows < x.h && rows < cap) {
            if (!band_add_row(d, h, b, h.off + uint64_t{r0 + rows} * h.pitch, bytes, gap)) {
                if (rows) break;
                return false;
            }
            ++rows;
        }
        if (n == d->desc.bytes / kDescBytes && !full()) return false;
        put_desc(d, x, n++, r0, rows, gap, bytes, b);
        r0 += rows;
    }
    return true;
}

// Read-modify-write layouts in column strips: per strip the unit select, its pixel rectangle as a primitive around the
// descriptors, the flush (Linux odsy_dma_prepare, odsy_dma_queue); the strips of 64 or 128 pixels of odsyDMAOps
bool strips(VproDev* d, const Xfer& x, const HostRows& h) {
    namespace fm = gpu::fmath;
    const uint32_t step = d->buzz_major == 1 ? 128 : 64, cpp = dir_cpp(x.dir);
    auto f = [](uint32_t v) { return fm::bits(static_cast<float>(v)); };
    const uint32_t ya = x.bottom_up ? x.y + x.h : x.y, yb = x.bottom_up ? x.y : x.y + x.h;
    uint32_t n = 0;
    for (uint32_t x0 = 0; x0 < x.w; x0 += step) {
        Xfer s = x;
        s.x = x.x + x0, s.w = x.w - x0 < step ? x.w - x0 : step;
        HostRows hs = h;
        hs.off = h.off + uint64_t{x0} * cpp;
        // a strip's descriptors go together: the slots of the strips before are free once they are done
        uint32_t first = n;
        if (!build(d, s, hs, n, [] { return false; })) {
            if (!fence_wait(d, fence(d))) return false;
            first = n = 0;
            if (!build(d, s, hs, n, [] { return false; })) return false;
        }
        put(d, kCmdUnitSel, 0x00120000u, kCmdPixelRect, 0u, 0u, 0u, 0u, f(s.x), f(ya), 0u, f(s.x + s.w), f(yb), 0u);
        put(d, kCmdBegin, kPrimRect, kCmdVertex2i, 0u, 0u);
        if (!submit(d)) return false;
        wr(d, kFlagsClr, 0x800);
        for (uint32_t i = first; i < n; ++i) {
            const uint64_t p = d->desc.bus + uint64_t{i} * kDescBytes;
            put(d, kCmdDmaAddr, dma_pack(p >> 24), dma_pack(p), 0u);
        }
        put(d, kCmdEnd);
        put_n(d, kFlush);
    }
    return fence_wait(d, fence(d));
}

} // namespace

bool dma(VproDev* d, const Xfer& x, const HostRows& h) {
    const uint32_t cpp = dir_cpp(x.dir), bytes = x.w * cpp;
    if (d->dead || !bytes || !x.h || h.pitch < bytes || h.off + uint64_t{h.pitch} * (x.h - 1) + bytes > host_size(d, h)) return false;
    // the board reads and writes after the work queued before
    if (!idle(d)) return false;
    if (x.dir & kDirRmw) return strips(d, x, h);
    const bool drain = d->state_3d && (x.dir >> 24 & 1);
    uint32_t n = 0;
    auto full = [&] {
        const bool ok = send_group(d, n, drain);
        n = 0;
        return ok;
    };
    return build(d, x, h, n, full) && send_group(d, n, drain);
}

bool color_fmt_ok(PipeFmt f) {
    return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB8G8R8A8Srgb || f == PipeFmt::kR8G8B8A8Srgb ||
           f == PipeFmt::kB5G6R5Unorm;
}

static bool rgba_order(PipeFmt f) { return f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kR8G8B8A8Srgb; }

// The board's colour word 0xAABBGGRR of a pixel in memory byte order R, G, B, A or B, G, R, A; 565 with its bits
// repeated and alpha 1
uint32_t board_word(PipeFmt fmt, const uint8_t* px) {
    if (fmt == PipeFmt::kB5G6R5Unorm) {
        const uint32_t v = px[0] | uint32_t{px[1]} << 8, r = v >> 11, g = v >> 5 & 63, b = v & 31;
        return 0xff000000u | (b << 3 | b >> 2) << 16 | (g << 2 | g >> 4) << 8 | (r << 3 | r >> 2);
    }
    const uint32_t r = rgba_order(fmt) ? px[0] : px[2], b = rgba_order(fmt) ? px[2] : px[0];
    return uint32_t{px[3]} << 24 | b << 16 | uint32_t{px[1]} << 8 | r;
}

void from_board(PipeFmt fmt, uint32_t word, uint8_t* px) {
    const uint8_t r = static_cast<uint8_t>(word), b = static_cast<uint8_t>(word >> 16);
    if (fmt == PipeFmt::kB5G6R5Unorm) {
        auto n = [](uint32_t c, uint32_t m) { return (c * m + 127) / 255; };
        const uint32_t v = n(r, 31) << 11 | n(word >> 8 & 0xff, 63) << 5 | n(b, 31);
        px[0] = static_cast<uint8_t>(v), px[1] = static_cast<uint8_t>(v >> 8);
        return;
    }
    px[0] = rgba_order(fmt) ? r : b, px[1] = static_cast<uint8_t>(word >> 8), px[2] = rgba_order(fmt) ? b : r, px[3] = static_cast<uint8_t>(word >> 24);
}

namespace {

// The traced X image words take the host bytes X, B, G, R, which no pipe format has: they go through the staging
// buffer. direct_dma uses the RGBA and BGRA byte orders of the texture DMA words instead (not traced for drawables).
bool direct(const VproDev* d, PipeFmt fmt, bool to_board, uint32_t& fmt_word, uint32_t& dir) {
    if (!d->direct_dma || pipe::fmt_info(fmt).bytes != 4) return false;
    const bool rgba = rgba_order(fmt);
    fmt_word = kXimgFmt8, dir = to_board ? kXimgToBoard : kXimgToHost;
    dir = (dir & ~0xffu) | ((rgba ? kTexDirRgba : kTexDirBgra) & 0xff);
    if (!to_board) fmt_word = (kXimgFmt8 & ~0xffffu) | (rgba ? kRdRgba : kRdBgra);
    return true;
}

Xfer xfer_of(const Obj& o, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fmt, uint32_t dir) {
    Xfer t;
    t.board = o.base, t.pitch16 = o.pitch16, t.x = x, t.y = y, t.w = w, t.h = h, t.fmt = fmt, t.dir = dir;
    return t;
}

} // namespace

bool put_color(VproDev* d, const Obj& o, const uint8_t* src, uint32_t pitch, PipeFmt fmt, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!w || !h) return true;
    if (x + w > o.w || y + h > o.h) return false;
    ++d->uploads, d->up_bytes += uint64_t{w} * h * 4;
    uint32_t fw, dir;
    const uint8_t* base = host(d, 0);
    if (direct(d, fmt, true, fw, dir) && src >= base && src < base + d->base.vram_bytes) {
        HostRows hr;
        hr.off = static_cast<uint64_t>(src - base), hr.pitch = pitch;
        return dma(d, xfer_of(o, x, y, w, h, fw, dir), hr);
    }
    fw = kXimgFmt8, dir = kXimgToBoard;
    const uint32_t rows = d->stage.bytes / (w * 4), cpp = pipe::fmt_info(fmt).bytes;
    if (!rows) return false;
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < rows ? h - done : rows;
        if (!idle(d)) return false;
        for (uint32_t r = 0; r < n; ++r)
            for (uint32_t i = 0; i < w; ++i)
                abi::wr_be32(d->stage.va + (size_t{r} * w + i) * 4, board_word(fmt, src + size_t{done + r} * pitch + i * cpp));
        HostRows hr;
        hr.stage = true, hr.pitch = w * 4;
        if (!dma(d, xfer_of(o, x, y + done, w, n, fw, dir), hr)) return false;
        done += n;
    }
    return true;
}

bool get_color(VproDev* d, const Obj& o, uint8_t* dst, uint32_t pitch, PipeFmt fmt, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!w || !h) return true;
    if (x + w > o.w || y + h > o.h) return false;
    ++d->readbacks, d->rb_bytes += uint64_t{w} * h * 4;
    uint32_t fw, dir;
    const uint8_t* base = host(d, 0);
    // IRIX never reads with a host gap
    if (direct(d, fmt, false, fw, dir) && pitch == w * 4 && dst >= base && dst < base + d->base.vram_bytes) {
        HostRows hr;
        hr.off = static_cast<uint64_t>(dst - base), hr.pitch = pitch;
        return dma(d, xfer_of(o, x, y, w, h, fw, dir), hr);
    }
    const uint32_t rows = d->stage.bytes / (w * 4), cpp = pipe::fmt_info(fmt).bytes;
    if (!rows) return false;
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < rows ? h - done : rows;
        HostRows hr;
        hr.stage = true, hr.pitch = w * 4;
        if (!dma(d, xfer_of(o, x, y + done, w, n, kXimgFmt8, kXimgToHost), hr)) return false;
        for (uint32_t r = 0; r < n; ++r)
            for (uint32_t i = 0; i < w; ++i)
                from_board(fmt, abi::rd_be32(d->stage.va + (size_t{r} * w + i) * 4), dst + size_t{done + r} * pitch + i * cpp);
        done += n;
    }
    return true;
}

} // namespace fb::vpro
