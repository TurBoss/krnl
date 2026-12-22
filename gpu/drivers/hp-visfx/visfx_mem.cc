// HP VISUALIZE-FX: transfers through the host data port, DMA read back, engine fills and copies, and the card copies of
// linear surfaces (the frame buffer has no linear CPU view)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/hp-visfx/visfx.h"

#include "common/klog.h"

namespace fb::visfx {

uint8_t* host(VisfxDev* d, uint64_t off) { return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels)) + off; }

// The image buffers A and B are gated by the clip planes (OP_MARK begin as X), other surfaces are not (as Mesa)
static uint32_t op_mark(const VisfxDev* d, const Surface& s) {
    return s.bmap == d->statics[kStaticImage].bmap || s.bmap == d->statics[kStaticImageB].bmap ? kOpBegin : 0;
}

// --- engine work through the stream ---

// legoSolid_PolyFillRect in Mesa's form: the box port, boxes of up to 0x5f rows as legoClipPlanePaint
void fill(VisfxDev* d, const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel, uint32_t pmask) {
    if (!w || !h) return;
    end_3d(d);
    put(d, kOpMark, op_mark(d, s)), put(d, kRop, 0), put(d, kPmask, pmask), put(d, kFg, pixel), put(d, kReg9211e8, 0);
    put(d, kDstBmap, s.bmap), put(d, kCmd, kCmdSolid), put(d, kEngineCtrl, 0), put(d, kPixOffset, 0);
    const uint32_t clip[2] = {xy(x, y), xy(x + w, y + h)};
    put_n(d, kClipMin, clip, 2), put(d, kClipRec, 0);
    for (uint32_t r = 0, n; r < h; r += n) {
        n = h - r < kRectBoxRows ? h - r : kRectBoxRows;
        const uint32_t box[2] = {xy(x, y + r), xy(w, n)};
        put_n(d, kRectBox, box, 2);
    }
    put(d, kOpMark, 0);
    ++d->fills;
}

// Mesa's CopyPixels; overlapping rectangles of one surface go in strips that do not overlap (the engine's order is open)
void copy(VisfxDev* d, const Surface& dst, uint32_t dx, uint32_t dy, const Surface& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!w || !h) return;
    const bool same = dst.bmap == src.bmap;
    if (same && dx < sx + w && sx < dx + w && dy < sy + h && sy < dy + h && (dx != sx || dy != sy)) {
        if (dy != sy) {
            const uint32_t step = dy > sy ? dy - sy : sy - dy;
            for (uint32_t done = 0; done < h; done += step) {
                const uint32_t n = h - done < step ? h - done : step, r = dy > sy ? h - done - n : done;
                copy(d, dst, dx, dy + r, src, sx, sy + r, w, n);
            }
        } else {
            const uint32_t step = dx > sx ? dx - sx : sx - dx;
            for (uint32_t done = 0; done < w; done += step) {
                const uint32_t n = w - done < step ? w - done : step, c = dx > sx ? w - done - n : done;
                copy(d, dst, dx + c, dy, src, sx + c, sy, n, h);
            }
        }
        return;
    }
    if (same && dx == sx && dy == sy) return;
    end_3d(d);
    const uint32_t clip[2] = {xy(dx, dy), xy(dx + w, dy + h)};
    put(d, kOpMark, op_mark(d, dst)), put_n(d, kClipMin, clip, 2), put(d, kPixOffset, 0), put(d, kClipRec, 0), put(d, kPmask, ~0u);
    put(d, kRop, 0), put(d, kEngineCtrl, 0), put(d, kCopyMask, ~0u), put(d, kSrcFmt, cmd_fmt(src.fmt)), put(d, kCmd, cmd_fmt(dst.fmt));
    put(d, kSrcBmap, src.bmap), put(d, kReg9211e8, 0), put(d, kDstBmap, dst.bmap);
    put(d, kRectSrc, xy(sx, sy)), put(d, kRectDst, xy(dx, dy)), put(d, kRectSize + kStartAlias, xy(w, h));
    put(d, kRop, 0), put(d, kOpMark, 0);
    ++d->copies;
}

// legoVmToFb_FullDepthBlt with the window's data packets: per row a start word, then the row's words (pixels are
// little-endian words of the host, 0xAARRGGBB on the card)
void upload(VisfxDev* d, const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t* src, uint32_t pitch) {
    if (!w || !h) return;
    end_3d(d);
    const uint32_t clip[2] = {xy(x, y), xy(x + w, y + h)};
    put(d, kOpMark, op_mark(d, s)), put(d, kCmd, cmd_fmt(s.fmt)), put(d, kPmask, ~0u), put(d, kPixOffset, yx(x, y));
    put_n(d, kClipMin, clip, 2), put(d, kClipRec, 0), put(d, kRop, 0), put(d, kReg9211e8, 0), put(d, kDstBmap, s.bmap);
    uint32_t words[kTexBurst];
    for (uint32_t r = 0; r < h; ++r) {
        put(d, kHostWrite, r << 16);
        const uint8_t* p = src + size_t{r} * pitch;
        for (uint32_t i = 0; i < w; i += kTexBurst) {
            const uint32_t n = w - i < kTexBurst ? w - i : kTexBurst;
            for (uint32_t k = 0; k < n; ++k) words[k] = abi::rd_le32(p + 4 * (i + k));
            put_n(d, kHostData, words, n);
        }
    }
    put(d, kOpMark, 0);
    ++d->uploads, d->up_bytes += uint64_t{w} * h * 4;
}

// legoFbToVm_FullDepthBlt: direct loads from the fixed port after the stream drained
bool download(VisfxDev* d, const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* dst, uint32_t pitch) {
    if (!w || !h) return true;
    end_3d(d);
    if (!drain(d)) return false;
    if (d->dma_on && dma_download(d, s, x, y, w, h, dst, pitch)) return true;
    if (!reserve(d, 3)) return false;
    w32(d->regs, kSrcFmt, cmd_fmt(s.fmt)), w32(d->regs, kPixOffset, yx(x, y)), w32(d->regs, kSrcBmap, s.bmap);
    if (!wait_idle(d)) return false;
    for (uint32_t r = 0; r < h; ++r) {
        if (!reserve(d, 2)) return false;
        w32(d->regs, kHostRead, r << 16), w32(d->regs, kHostRead2, 0);
        uint8_t* o = dst + size_t{r} * pitch;
        for (uint32_t i = 0; i < w; ++i) abi::wr_le32(o + 4 * i, r32(d->regs, kHostData));
    }
    ++d->downloads, d->down_bytes += uint64_t{w} * h * 4;
    return true;
}

// --- DMA read back (legoDmaReadFramebuffer): a 32 KB buffer in 2 KB blocks, 509 words each and a marker ---

constexpr uint32_t kDmaBuf = 0x8000, kDmaBlock = 0x800, kDmaBlocks = kDmaBuf / kDmaBlock, kDmaWords = kDmaBlock / 4 - 3;
constexpr uint32_t kCmdDmaRead = 0x30u << 16;

static void dma_window(VisfxDev* d, bool on) {
    const uint32_t lo = static_cast<uint32_t>(d->dma.pa);
    for (const uint32_t r : kDmaWindows) {
        wr_sys(d, r, on ? static_cast<uint32_t>(d->dma.pa >> 32) : 0);
        wr_sys(d, r + 4, on ? (lo & 0xfffff000u) | 1 : 0);
        wr_sys(d, r + 8, on ? ((lo + kDmaBuf - 0x1000) & 0xfffff000u) | 1 : 0);
    }
}

// The buffer is taken now; reading back by DMA is switched on by `set dma 1` (bus addresses of the platform are open)
bool dma_init(VisfxDev* d) {
    if (!d->ring || d->dma.va) return d->dma.va != nullptr;
    uint64_t pa = 0, va = 0;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kDmaBuf, 0, 0);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa), sqe.aux[1] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(*d->ring, sqe) != 0 || !pa || !va || pa + kDmaBuf > 0x100000000ull) return false;
    d->dma = {reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)), pa, kDmaBuf};
    return true;
}

bool dma_enable(VisfxDev* d, bool on) {
    if (on && (!d->dma.va || d->dma_failed)) return false;
    if (on == d->dma_on) return true;
    if (!drain(d)) return false;
    dma_window(d, on);
    d->dma_on = on;
    return true;
}

namespace {

volatile uint32_t* dma_word(VisfxDev* d, uint32_t block, uint32_t i) {
    return reinterpret_cast<volatile uint32_t*>(d->dma.va + block * kDmaBlock) + i;
}

struct DmaJob {
    uint32_t cx, row, w, rows;
};

bool dma_kick(VisfxDev* d, uint32_t block, uint32_t x, uint32_t y, uint32_t w, uint32_t rows) {
    const uint32_t n = w * rows;
    for (uint32_t k = 0; k < 3; ++k) *dma_word(d, block, n + k) = abi::cpu_to_be32(1);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!reserve(d, 7)) return false;
    w32(d->regs, kDmaKick, (n + 3) << 18 | block * kDmaBlock | 1), w32(d->regs, kRectDst, xy(x, y)), w32(d->regs, kRectSize, xy(w, rows));
    w32(d->regs, kRectSrc + kStartAlias, xy(x, y));
    for (uint32_t k = 2; k <= 4; ++k) w32(d->regs, kDmaData, k);
    ++d->dma_blocks;
    return true;
}

// LegoScreen::dmaFinish: the marker after the data turns from 1 to 2
bool dma_wait(VisfxDev* d, uint32_t block, uint32_t n) {
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0;; ++polls) {
        const uint32_t m = abi::be32_to_cpu(*dma_word(d, block, n));
        if (m == 2) return true;
        if (m != 1) return false;
        if (polls > 4096 && now_us(d) - start > 100000) return false;
    }
}

} // namespace

bool dma_download(VisfxDev* d, const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* dst, uint32_t pitch) {
    if (!d->dma.va || d->dma_failed || (s.bmap & 3) != 2 || !reserve(d, 9)) return false;
    w32(d->regs, kOpMark, kOpBegin), w32(d->regs, kRop, 0);
    w64(d->regs, kClipMin, 0, xy(0x7fff, 0x7fff));
    w32(d->regs, kPixOffset, 0), w32(d->regs, kClipRec, 0), w32(d->regs, kEngineCtrl, 0), w32(d->regs, kSrcFmt, cmd_fmt(s.fmt));
    w32(d->regs, kCmd, cmd_fmt(s.fmt) | kCmdDmaRead), w32(d->regs, kSrcBmap, s.bmap);
    DmaJob jobs[kDmaBlocks];
    uint32_t total = 0, kicked = 0, done = 0, cx = 0, row = 0;
    for (uint32_t c = 0; c < w; c += kDmaWords) {
        const uint32_t sw = w - c < kDmaWords ? w - c : kDmaWords, per = kDmaWords / sw;
        total += (h + per - 1) / per;
    }
    bool ok = true;
    while (ok && done < total) {
        while (kicked < total && kicked - done < kDmaBlocks) {
            DmaJob& j = jobs[kicked % kDmaBlocks];
            j.cx = cx, j.row = row, j.w = w - cx < kDmaWords ? w - cx : kDmaWords;
            j.rows = kDmaWords / j.w < h - row ? kDmaWords / j.w : h - row;
            if (!(ok = dma_kick(d, kicked % kDmaBlocks, x + cx, y + row, j.w, j.rows))) break;
            ++kicked, row += j.rows;
            if (row >= h) row = 0, cx += kDmaWords;
        }
        if (!ok) break;
        const DmaJob& j = jobs[done % kDmaBlocks];
        if (!(ok = dma_wait(d, done % kDmaBlocks, j.w * j.rows))) break;
        for (uint32_t r = 0; r < j.rows; ++r)
            for (uint32_t i = 0; i < j.w; ++i)
                abi::wr_le32(dst + size_t{j.row + r} * pitch + 4 * (j.cx + i), abi::be32_to_cpu(*dma_word(d, done % kDmaBlocks, r * j.w + i)));
        ++done;
    }
    if (reserve(d, 1)) w32(d->regs, kOpMark, 0);
    if (!ok) {
        // blocks still queued write into the buffer: drained, PIO from now on
        d->dma_failed = true;
        wait_idle(d);
        if (d->ring) usr::KlogLine(*d->ring).s("[visfx] DMA read back failed, status ").x(rd(d, kStatus)).s(": PIO from now on");
        return false;
    }
    ++d->downloads, d->down_bytes += uint64_t{w} * h * 4;
    return true;
}

// --- card copies of linear surfaces ---

uint64_t band_hash(const uint8_t* p, uint32_t pitch, uint32_t rows, uint32_t bytes) {
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (uint32_t r = 0; r < rows; ++r, p += pitch) {
        uint32_t i = 0;
        for (; i + 8 <= bytes; i += 8) {
            uint64_t v;
            __builtin_memcpy(&v, p + i, 8);
            h = (h ^ v) * 0x100000001b3ull, h ^= h >> 29;
        }
        for (; i < bytes; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    }
    return h;
}

int holder(const VisfxDev* d, uint32_t slot) {
    for (uint32_t i = 0; i < d->mirrors.size(); ++i)
        if (d->mirrors[i].slot == static_cast<int>(slot)) return static_cast<int>(i);
    return kNoSlot;
}

uint32_t pitch_w(const VisfxDev* d, uint32_t w) { return w == d->width && d->max_w > w ? d->max_w : w; }

Mirror* mirror_find(VisfxDev* d, uint64_t off, uint32_t pitch) {
    for (Mirror& m : d->mirrors)
        if (m.off == off && m.pitch == pitch) return &m;
    return nullptr;
}

static uint32_t band_rows(const Mirror& m, uint32_t b) { return m.h - b * kBandRows < kBandRows ? m.h - b * kBandRows : kBandRows; }

static void give_card(VisfxDev* d, Mirror& m) {
    if (m.own_card && d->base.vram_give) d->base.vram_give(&d->base, m.card.off, m.card.size);
    m.own_card = false, m.card = Surface{};
    for (uint32_t b = 0; b < m.nbands; ++b) m.bands[b].state = Band::kStale;
}

void mirror_drop(VisfxDev* d, uint32_t i) {
    Mirror& m = d->mirrors[i];
    give_card(d, m);
    usr::free(m.bands);
    d->mirrors[i] = d->mirrors[d->mirrors.size() - 1];
    d->mirrors.pop();
}

Mirror* mirror_get(VisfxDev* d, uint64_t off, uint32_t pitch, uint32_t w, uint32_t h) {
    if (!w || !h || pitch < w * 4 || pitch & 3 || off & 3 || off + uint64_t{pitch} * (h - 1) + w * 4 > d->base.vram_bytes) return nullptr;
    for (uint32_t i = 0; i < d->mirrors.size(); ++i) {
        Mirror& m = d->mirrors[i];
        if (m.off == off && m.pitch == pitch && m.w == w && m.h == h) return &m;
        // another view of the same memory: the old one's card pixels to the host, then it goes
        if (off < m.off + uint64_t{m.pitch} * m.h && m.off < off + uint64_t{pitch} * h) {
            mirror_sync_rows(d, m, 0, m.h);
            mirror_drop(d, i--);
        }
    }
    Mirror m;
    m.off = off, m.pitch = pitch, m.w = w, m.h = h, m.nbands = (h + kBandRows - 1) / kBandRows;
    m.bands = static_cast<BandState*>(usr::malloc(sizeof(BandState) * m.nbands));
    if (!m.bands) return nullptr;
    for (uint32_t b = 0; b < m.nbands; ++b) m.bands[b] = BandState{};
    if (!d->mirrors.push(m)) {
        usr::free(m.bands);
        return nullptr;
    }
    return &d->mirrors.back();
}

// The card copy: an image buffer while the mirror holds one, else offscreen memory of gpu-srv
bool mirror_card(VisfxDev* d, Mirror& m) {
    if (m.card.valid()) return true;
    if (m.slot != kNoSlot) {
        m.card = d->statics[m.slot ? kStaticImageB : kStaticImage];
        return m.w <= m.card.w && m.h <= m.card.h;
    }
    Layout l;
    uint64_t off = 0;
    const uint32_t cw = pitch_w(d, m.w);
    if (!d->base.vram_take || !surface_layout(SurfType::kImage, 4, cw, m.h, l)) return false;
    if (!d->base.vram_take(&d->base, l.size, l.align, off) && !(d->base.hw_vram_reclaim && d->base.hw_vram_reclaim(&d->base) &&
                                                             d->base.vram_take(&d->base, l.size, l.align, off)))
        return false;
    if (!make_surface(SurfType::kImage, 4, cw, m.h, off, m.card)) {
        d->base.vram_give(&d->base, off, l.size);
        return false;
    }
    m.card.w = m.w, m.own_card = true;
    return true;
}

// Rows [y0, y1) current on the card: host bands the CPU changed since the last check go up
bool mirror_prepare(VisfxDev* d, Mirror& m, uint32_t y0, uint32_t y1) {
    if (d->dead || !mirror_card(d, m)) return false;
    for (uint32_t b = y0 / kBandRows; b * kBandRows < y1 && b < m.nbands; ++b) {
        BandState& s = m.bands[b];
        if (s.state == Band::kCard) continue;
        const uint32_t rows = band_rows(m, b);
        const uint8_t* p = host(d, m.off + uint64_t{b} * kBandRows * m.pitch);
        if (s.state == Band::kSame && s.seen == d->epoch) continue;
        const uint64_t h = band_hash(p, m.pitch, rows, m.w * 4);
        ++d->hashes;
        if (s.state == Band::kSame && h == s.hash) {
            s.seen = d->epoch;
            continue;
        }
        upload(d, m.card, 0, b * kBandRows, m.w, rows, p, m.pitch);
        s.state = Band::kSame, s.hash = h, s.seen = d->epoch;
    }
    return true;
}

void mirror_drawn(VisfxDev* d, Mirror& m, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    (void)d;
    if (x1 > m.w) x1 = m.w;
    if (y1 > m.h) y1 = m.h;
    if (x0 >= x1 || y0 >= y1) return;
    for (uint32_t b = y0 / kBandRows; b * kBandRows < y1 && b < m.nbands; ++b) {
        BandState& s = m.bands[b];
        if (s.state != Band::kCard) s.x0 = static_cast<uint16_t>(x0), s.x1 = static_cast<uint16_t>(x1);
        else s.x0 = s.x0 < x0 ? s.x0 : static_cast<uint16_t>(x0), s.x1 = s.x1 > x1 ? s.x1 : static_cast<uint16_t>(x1);
        s.state = Band::kCard;
    }
}

// Card bands of rows [y0, y1) to the host
void mirror_sync_rows(VisfxDev* d, Mirror& m, uint32_t y0, uint32_t y1) {
    for (uint32_t b = y0 / kBandRows; b * kBandRows < y1 && b < m.nbands; ++b) {
        BandState& s = m.bands[b];
        if (s.state != Band::kCard) continue;
        uint32_t r0 = b * kBandRows, rows = band_rows(m, b);
        // runs of card bands with the same columns in one transfer
        while (b + 1 < m.nbands && b + 1 < (y1 + kBandRows - 1) / kBandRows && m.bands[b + 1].state == Band::kCard &&
               m.bands[b + 1].x0 == s.x0 && m.bands[b + 1].x1 == s.x1)
            rows += band_rows(m, ++b);
        uint8_t* p = host(d, m.off + uint64_t{r0} * m.pitch);
        if (!d->dead) download(d, m.card, s.x0, r0, s.x1 - s.x0, rows, p + 4 * s.x0, m.pitch);
        for (uint32_t k = r0 / kBandRows; k <= b; ++k) {
            BandState& t = m.bands[k];
            t.state = Band::kSame, t.seen = d->epoch;
            t.hash = band_hash(host(d, m.off + uint64_t{k} * kBandRows * m.pitch), m.pitch, band_rows(m, k), m.w * 4);
        }
    }
}

void mirror_sync(VisfxDev* d, Mirror& m) { mirror_sync_rows(d, m, 0, m.h); }

// Before the CPU uses memory: card bands of surfaces other than screen-sized ones (those come with hw_sync_front)
void sync_all(VisfxDev* d) {
    for (Mirror& m : d->mirrors) {
        if (m.w == d->width && m.h == d->height) continue;
        bool any = false;
        for (uint32_t b = 0; b < m.nbands && !any; ++b) any = m.bands[b].state == Band::kCard;
        if (any) mirror_sync(d, m);
    }
    end_3d(d);
    drain(d);
}

void mirrors_free(VisfxDev* d, uint64_t off, uint64_t bytes) {
    for (uint32_t i = 0; i < d->mirrors.size(); ++i) {
        const Mirror& m = d->mirrors[i];
        if (off < m.off + uint64_t{m.pitch} * m.h && m.off < off + bytes) mirror_drop(d, i--);
    }
    for (uint32_t i = 0; i < d->zs_painted.size(); ++i)
        if (d->zs_painted[i] >= off && d->zs_painted[i] < off + bytes) d->zs_painted[i--] = d->zs_painted.back(), d->zs_painted.pop();
}

// Image buffer A or B for m (or for nobody): its holder keeps its card pixels in memory of its own
bool slot_take(VisfxDev* d, Mirror* m, uint32_t slot) {
    const int hi = holder(d, slot);
    if (hi != kNoSlot && (!m || &d->mirrors[hi] != m)) {
        Mirror& o = d->mirrors[hi];
        const Surface was = o.card;
        o.slot = kNoSlot, o.card = Surface{};
        if (mirror_card(d, o)) {
            copy(d, o.card, 0, 0, was, 0, 0, o.w, o.h);
        } else {
            o.card = was;
            mirror_sync(d, o);
            o.card = Surface{};
            for (uint32_t b = 0; b < o.nbands; ++b) o.bands[b].state = Band::kStale;
        }
    }
    if (!m || m->slot == static_cast<int>(slot)) return true;
    if (m->slot != kNoSlot) return false;
    const Surface was = m->card;
    const bool own = m->own_card;
    m->slot = static_cast<int>(slot), m->card = Surface{}, m->own_card = false;
    if (!mirror_card(d, *m)) {
        m->slot = kNoSlot, m->card = was, m->own_card = own;
        return false;
    }
    if (was.valid()) {
        copy(d, m->card, 0, 0, was, 0, 0, m->w, m->h);
        if (own && d->base.vram_give) {
            drain(d);
            d->base.vram_give(&d->base, was.off, was.size);
        }
    }
    return true;
}

} // namespace fb::visfx
