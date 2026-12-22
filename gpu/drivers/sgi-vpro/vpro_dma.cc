// SGI VPro (Odyssey): pixel DMA with the 0x80-byte descriptors of odsyDMAOp, host colour formats
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-vpro/vpro.h"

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

// Descriptors filled so far go to the board: unit select, flags clear, addresses, then the token
bool send_group(VproDev* d, uint32_t n) {
    if (!n) return true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    put(d, kCmdUnitSel, 0x00120000u);
    if (!submit(d)) return false;
    wr(d, kFlagsClr, 0x800);
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t p = d->desc.bus + uint64_t{i} * kDescBytes;
        put(d, kCmdDmaAddr, dma_pack(p >> 24), dma_pack(p), 0u);
    }
    return fence_wait(d, fence(d));
}

} // namespace

// Rows of a transfer in bands of whole rows, at most kBandBytes / host pitch (Linux odsy_dma_build_rect)
bool dma(VproDev* d, const Xfer& x, const HostRows& h) {
    const uint32_t cpp = dir_cpp(x.dir), bytes = x.w * cpp;
    if (d->dead || !bytes || !x.h || h.pitch < bytes || h.off + uint64_t{h.pitch} * (x.h - 1) + bytes > host_size(d, h)) return false;
    // the board reads and writes after the work queued before
    if (!idle(d)) return false;
    const uint32_t gap = h.pitch - bytes, cap = kBandBytes / h.pitch ? kBandBytes / h.pitch : 1, slots = d->desc.bytes / kDescBytes;
    uint32_t n = 0;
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
        if (n == slots) {
            if (!send_group(d, n)) return false;
            n = 0;
        }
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
        ++n;
        r0 += rows;
    }
    return send_group(d, n);
}

bool color_fmt_ok(PipeFmt f) {
    return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB8G8R8A8Srgb || f == PipeFmt::kR8G8B8A8Srgb;
}

static bool rgba_order(PipeFmt f) { return f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kR8G8B8A8Srgb; }

// The board's colour word 0xAABBGGRR of a pixel in memory byte order R, G, B, A or B, G, R, A
uint32_t board_word(PipeFmt fmt, const uint8_t* px) {
    const uint32_t r = rgba_order(fmt) ? px[0] : px[2], b = rgba_order(fmt) ? px[2] : px[0];
    return uint32_t{px[3]} << 24 | b << 16 | uint32_t{px[1]} << 8 | r;
}

void from_board(PipeFmt fmt, uint32_t word, uint8_t* px) {
    const uint8_t r = static_cast<uint8_t>(word), b = static_cast<uint8_t>(word >> 16);
    px[0] = rgba_order(fmt) ? r : b, px[1] = static_cast<uint8_t>(word >> 8), px[2] = rgba_order(fmt) ? b : r, px[3] = static_cast<uint8_t>(word >> 24);
}

namespace {

// The traced X image words take the host bytes X, B, G, R, which no pipe format has: they go through the staging
// buffer. direct_dma uses the RGBA and BGRA byte orders of the texture DMA words instead (not traced for drawables).
bool direct(const VproDev* d, PipeFmt fmt, bool to_board, uint32_t& fmt_word, uint32_t& dir) {
    if (!d->direct_dma) return false;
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
    const uint32_t rows = d->stage.bytes / (w * 4);
    if (!rows) return false;
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < rows ? h - done : rows;
        if (!idle(d)) return false;
        for (uint32_t r = 0; r < n; ++r)
            for (uint32_t i = 0; i < w; ++i)
                abi::wr_be32(d->stage.va + (size_t{r} * w + i) * 4, board_word(fmt, src + size_t{done + r} * pitch + i * 4u));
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
    const uint32_t rows = d->stage.bytes / (w * 4);
    if (!rows) return false;
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < rows ? h - done : rows;
        HostRows hr;
        hr.stage = true, hr.pitch = w * 4;
        if (!dma(d, xfer_of(o, x, y + done, w, n, kXimgFmt8, kXimgToHost), hr)) return false;
        for (uint32_t r = 0; r < n; ++r)
            for (uint32_t i = 0; i < w; ++i)
                from_board(fmt, abi::rd_be32(d->stage.va + (size_t{r} * w + i) * 4), dst + size_t{done + r} * pitch + i * 4u);
        done += n;
    }
    return true;
}

} // namespace fb::vpro
