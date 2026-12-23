// SGI IMPACT DMA translation tables, host <-> frame buffer transfers, and system pages for BOs (hw_sys_take,
// hw_sys_map) that the board reaches through the tables page by page
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-impact/impact.h"
#include "drivers/sgi-impact/impact_ge.h"

namespace fb::impact {

namespace {

constexpr uint32_t kTc24Write = 0x2204, kTc24Read = 0x2200, kTc24ReadSecond = 0x400000, kTc24HostWrite = 0x80, kTc24HostRead = 0x40080;
constexpr uint32_t kTc24ReadMask = 0x00ffffff;


// The GIO kernel's table sequences end with the end word, no ready words or waits
bool gio_tables(const ImpactDev* d) { return d->chip->tbl_end != 0; }

bool detach_init(ImpactDev* d, uint32_t s) {
    if (!wait_fifo_empty(d) || !wait_dma_done(d)) return false;
    kport_w32(d, 4, kp_txbase(s));
    kport_cmd(d, 9);
    kport_cmd(d, cmd(kp_txmax(s), 0));
    kport_cmd(d, cmd(kp_pgbits(s), 0));
    if (d->chip->kp_484) kport_cmd(d, cmd(kp_484b(s), 0x00080000));
    return wait_fifo_empty(d) && wait_dma_ready(d);
}

bool table_reserve(ImpactDev* d, uint32_t s, uint32_t n) {
    Table& t = d->tbl[s];
    uint32_t cap = 1;
    while (cap < n) cap <<= 1;
    if (cap <= t.capacity) return true;
    DmaBuf m;
    if (!dma_alloc(d, cap * 4u, m)) return false;
    t.mem = m, t.capacity = cap; // the old table stays allocated: DMA memory is not given back
    return true;
}

uint32_t log2u(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }

// Base bit 0 set: the board reads host memory; clear: it writes. PROM microcode: the fbdev form, TXBASE at the port's
// +4 with ready word and waits; IRIX microcode: mgrasDmaUtil's form without them
bool table_load(ImpactDev* d, uint32_t s, uint32_t n, bool board_writes) {
    Table& t = d->tbl[s];
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    kport_w32(d, d->flow_active ? 0 : 4, kp_txbase(s));
    kport_cmd(d, t.mem.pa | (d->flow_active ? (s == 4) : !board_writes));
    t.board_writes = board_writes;
    kport_cmd(d, cmd(kp_txmax(s), d->flow_active && s <= 2 ? t.capacity : n));
    kport_cmd(d, cmd(kp_pgbits(s), log2u(t.capacity)));
    t.entries = n;
    if (d->flow_active) return true;
    if (gio_tables(d)) {
        wr(d, d->chip->tbl_end, 0);
        return true;
    }
    return wait_fifo_empty(d) && wait_dma_ready(d);
}

bool dma_flag_wait(ImpactDev* d) {
    if (!d->dma_flag_ok) return true;
    const uint64_t end = now_us(d) + 100000;
    for (uint32_t n = 0; !(rd(d, d->chip->flags) & 0x10000); ++n) {
        if (d->hung) return false;
        if (!(n & 0xff) && n && now_us(d) > end) {
            d->dma_flag_ok = false; // the idle waits alone, as on boards without the flag
            break;
        }
    }
    return true;
}

void flag_clear(ImpactDev* d) {
    if (d->dma_flag_ok) wr(d, d->chip->flags_clr, 0x10000);
}

// Readbacks of 42 pixels and wider go in two column chunks, the first 24 * floor((w + 7) / 24) - 7 wide [T values]
uint32_t read_split(uint32_t w) {
    if (w < 42) return w;
    const uint32_t first = 24 * ((w + 7) / 24) - 7;
    return first < w ? first : w;
}

// Under the IRIX microcode a DMA takes 8-byte aligned row starts only (unaligned ones hung, 0x20200 = 0x800)
bool aligned_for(const ImpactDev* d, const HostRect& r) { return !d->flow_active || (!(r.off & 7) && !(r.pitch & 7)); }

bool upload_prom(ImpactDev* d, uint32_t sel, const HostRect& r, uint32_t buf) {
    const uint32_t bpr = r.w * 4;
    Cmds c(d);
    c.rss(kRssConfig, 0xcac).rss(kRssXyWin, (d->height - 1) << 16);
    c.rss(kRssPp1FillMode, (d->chip->pp1_upload & ~kPp1BufFirst) | buf_field(buf) | kLoCopy << 26);
    c.rss(kRssColorMaskLsbsA, 0xffffffff).rss(kRssColorMaskLsbsB, 0xffffffff).rss(kRssColorMaskMsbs, 0xffff);
    c.rss(kRssXfrMaskLo, 0xffffffff).rss(kRssXfrMaskHi, 0xffffffff).rss(kRssPackedColor, 0).rss(kRssRed, 0);
    c.rss(kRssDrbPointers, d->drb_draw).rss(kRssBlockXyStart, xy(r.x, r.y)).rss(kRssBlockXyEnd, xy(r.x + r.w - 1, r.y + r.h - 1));
    c.rss(kRssFillMode, 0x01400000).rss(kRssXfrMode, kTc24HostWrite);
    c.hq(kHqPixelFormat, 0x600).hq(kHqScanWidth, bpr).hq(kHqDmaType, 0x0c);
    c.rss(kRssPixCmd, 3).rss(kRssXfrSize, xy(r.h, r.w)).rss(kRssXfrCounters, xy(r.h, r.w)).rss(kRssXStartF, 1).exec(kRssPrimitive, kPrimRect);
    if (d->chip->alpha_preload)
        for (uint32_t i = 0; i < 33; ++i) c.rss(kRssAlpha, 0);
    c.rss(kRssXfrControl, 1).hq(kHqPgList0, 0x80000000).hq(kHqPgWidth, r.pitch).hq(kHqPgOffset, static_cast<uint32_t>(r.off & 7));
    c.hq(kHqPgStartAddr, static_cast<uint32_t>(r.off & ~uint64_t{7})).hq(kHqPgLineCnt, r.h).hq(kHqPgWidthA, bpr);
    if (!c.flush()) return false;
    flag_clear(d);
    fifo_pair(d, cmd(kHqDmaCtrl, dmactrl_to_rss(sel)));
    fifo_w32(d, 4, kHqDmaStart);
    if (!dma_flag_wait(d) || !wait_dma_done(d)) return false;
    c.rss(kRssXStartF, 0).rss(kRssToggleCntx, 0).rss(kRssXfrCounters, 0).rss(kRssPixCmd, 0).hq(kHqPixelFormat, 0xe00);
    return c.flush();
}

// IRIX X's TrueColor 24 host->RSS write (mgrasDrawPixels [T]): XFRMODE 16:14 pads the row end to 8 bytes
bool upload_irix(ImpactDev* d, uint32_t sel, const HostRect& r, uint32_t buf) {
    const uint32_t bpr = r.w * 4;
    Cmds c(d);
    c.rss(kRssConfig, 0xcac).rss(kRssXyWin, (d->height - 1) << 16).rss(kRssWinSizeX, d->width - 1).rss(kRssWinSizeY, d->height - 1);
    c.rss(kRssPp1FillMode, kLoCopy << 26 | buf_field(buf) | kTc24Write);
    c.rss(kRssColorMaskLsbsA, 0x00ffffff).rss(kRssColorMaskLsbsB, 0x00ffffff).rss(kRssColorMaskMsbs, 0).rss(kRssPackedColor, 0);
    c.rss(kRssDrbPointers, d->drb_draw).rss(kRssBlockXyStart, xy(r.x, r.y)).rss(kRssBlockXyEnd, xy(r.x + r.w - 1, r.y + r.h - 1));
    c.hq(kHqPixelFormat, 0x600).rss(kRssPixCmd, 3).rss(kRssFillMode, 0x11400000).hq(kHqScanWidth, bpr).hq(kHqDmaType, 0x0c);
    c.rss(kRssXfrMode, kTc24HostWrite | ((8 - bpr % 8) % 8) << 14).rss(kRssXfrSize, xy(r.h, r.w)).rss(kRssXfrCounters, xy(r.h, r.w));
    c.rss(kRssXStartF, 1).exec(kRssPrimitive, kPrimRect);
    if (!d->alpha_primed) {
        for (uint32_t i = 0; i < 33; ++i) c.rss(kRssAlpha, 0);
        d->alpha_primed = true;
    }
    c.rss(kRssXfrControl, 1).hq(kHqPgList0, 0x80000000).hq(kHqPgWidth, r.pitch).hq(kHqPgOffset, 0);
    c.hq(kHqPgStartAddr, static_cast<uint32_t>(r.off)).hq(kHqPgLineCnt, r.h).hq(kHqPgWidthA, bpr);
    if (!c.flush()) return false;
    flag_clear(d);
    if (!wait_fifo(d, 4)) return false;
    fifo_w32(d, 0, kHqDmaCtrl);
    fifo_pair(d, uint64_t{dmactrl_to_rss(sel)} << 32 | kHqDmaStart);
    if (!dma_flag_wait(d) || (!d->dma_flag_ok && !wait_dma_done(d))) return false;
    c.rss(kRssXStartF, 0).rss(kRssToggleCntx, 0).rss(kRssXfrCounters, 0).rss(kRssPixCmd, 0).hq(kHqPixelFormat, 0xe00).rss(kRssWinMode, 0);
    return c.flush();
}

// X §6 readback half: rows bottom-up with the vertical flip off, CONFIG selects the RSS of the last row
bool readback_chunk(ImpactDev* d, uint32_t sel, const HostRect& r, uint32_t buf) {
    const uint32_t bytes = r.w * 4, ybase = d->height - 1, off = static_cast<uint32_t>(r.off);
    const uint32_t mode = kTc24HostRead | (off & 7) << 8 | ((((off + r.pitch) & 7) + ((8 - (off + bytes)) & 7)) & 7) << 14;
    const uint32_t rss_sel = d->num_rss >= 4 ? 3 : d->num_rss == 2 ? 1 : 0;
    d->alpha_primed = false;
    Cmds c(d);
    c.rss(kRssConfig, 0xca4 | ((ybase - (r.y + r.h - 1)) & rss_sel)).rss(kRssXyWin, 0).rss(kRssPixCmd, 2);
    c.rss(kRssPp1FillMode, kTc24Read | (buf ? kTc24ReadSecond : 0));
    c.rss(kRssColorMaskLsbsA, 0xffffff).rss(kRssColorMaskLsbsB, 0xffffff).rss(kRssColorMaskMsbs, 0).rss(kRssDrbPointers, d->drb_draw);
    c.rss(kRssBlockXyStart, xy(r.x, ybase - r.y)).rss(kRssBlockXyEnd, xy(r.x + r.w - 1, ybase - (r.y + r.h - 1)));
    c.rss(kRssXfrMaskLo, kTc24ReadMask).rss(kRssXfrMaskHi, kTc24ReadMask);
    c.rss(kRssXfrSize, xy(r.h, r.w)).rss(kRssXfrCounters, xy(r.h, r.w)).rss(kRssXfrMode, mode);
    c.hq(kHqPixelFormat, 0x200).hq(kHqPgList0, 0x80000000).hq(kHqPgWidth, r.pitch).hq(kHqPgOffset, off & 7);
    c.hq(kHqPgStartAddr, off & ~7u).hq(kHqPgLineCnt, r.h).hq(kHqPgWidthA, bytes);
    c.rss(kRssFillMode, 0x01000000).hq(kHqScanWidth, bytes).hq(kHqDmaType, 0xa);
    c.rss(kRssXfrControl, 8).rss(kRssXStartF, 1).exec(kRssPrimitive, kPrimRect).hq(kHqDmaCtrl, dmactrl_from_rss(sel)).rss(kRssXfrControl, 9);
    if (!c.flush() || !wait_read_done(d)) return false;
    c.rss(kRssXStartF, 0).rss(kRssToggleCntx, 0).rss(kRssPixCmd, 0).hq(kHqPixelFormat, 0xe00).rss(kRssXfrControl, 0);
    c.rss(kRssConfig, 0xcac).rss(kRssXyWin, ybase << 16);
    return c.flush();
}

} // namespace

bool dma_reset(ImpactDev* d) {
    if (gio_tables(d)) {
        for (int s = kPools - 1; s >= 0; --s) {
            if (!wait_fifo_empty(d)) return false;
            kport_w32(d, 4, kp_txbase(static_cast<uint32_t>(s)));
            kport_cmd(d, 9);
            kport_cmd(d, cmd(kp_txmax(static_cast<uint32_t>(s)), 0));
            kport_cmd(d, cmd(kp_pgbits(static_cast<uint32_t>(s)), 0));
            d->tbl[s].entries = 0, d->tbl[s].owner = 0;
        }
        if (!wait_fifo_empty(d)) return false;
        kport_cmd(d, cmd(kKpPgSize, 0));
        kport_cmd(d, cmd(kKpStackPtr, 0));
        wr(d, d->chip->tbl_end, 0);
        return true;
    }
    for (uint32_t s = 0; s < d->chip->pools; ++s) {
        if (!detach_init(d, s)) return false;
        d->tbl[s].entries = 0, d->tbl[s].owner = 0;
    }
    if (!wait_fifo_empty(d)) return false;
    kport_cmd(d, cmd(kKpPgSize, 0));
    kport_cmd(d, cmd(kKpStackPtr, 0));
    if (d->chip->kp_484) kport_cmd(d, cmd(kKp484A, 0x00180000));
    for (int i = 0; i < 5; ++i) kport_w32(d, 0, kHqDmaReady);
    if (d->chip->xio) {
        wr(d, kHq4Heart40918, 0x00680000);
        wr(d, kHq4Heart40920, 0x80280000);
        wr(d, kHq4Heart40928, 0x00000000);
    }
    return true;
}

// Before a selector is registered again (mgrasTeardown; GIO: MgrasResetTxTbl_Kern)
void table_teardown(ImpactDev* d, uint32_t s) {
    Table& t = d->tbl[s];
    if (gio_tables(d)) {
        kport_w32(d, 4, kp_txbase(s));
        kport_cmd(d, 9);
        kport_cmd(d, cmd(kp_txmax(s), 0));
        kport_cmd(d, cmd(kp_pgbits(s), 0));
        wr(d, d->chip->tbl_end, 0);
    } else {
        t.pool8 = t.pool8 == 1 ? 5 : 1;
        kport_cmd(d, cmd(kp_txmax(s), 0));
        kport_w32(d, d->flow_active ? 0 : 4, kp_txbase(s));
        kport_cmd(d, d->flow_active ? t.pool8 : 1);
        if (d->chip->kp_484) kport_cmd(d, cmd(kp_484b(s), 0x00180000));
        for (int i = 0; i < 5; ++i) kport_w32(d, 0, kHqDmaReady);
    }
    t.entries = 0, t.owner = 0;
}

// The pages of an object in selector sel, one entry per 4 KiB; bus addresses of pages of page_bytes each
bool table_install(ImpactDev* d, uint32_t sel, const uint64_t* bus, uint32_t pages, uint32_t page_bytes, uint64_t owner, bool board_writes) {
    Table& t = d->tbl[sel];
    const uint32_t per = page_bytes >> kDmaPageShift, n = pages * per;
    if (owner && t.owner == owner && t.entries == n && (d->flow_active || t.board_writes == board_writes)) return true;
    if (!n || !wait_idle(d)) return false;
    if (t.entries) table_teardown(d, sel);
    if (!table_reserve(d, sel, n)) return false;
    auto* e = reinterpret_cast<uint32_t*>(t.mem.va);
    for (uint32_t p = 0, k = 0; p < pages; ++p)
        for (uint32_t i = 0; i < per; ++i, ++k) e[k] = abi::cpu_to_be32(static_cast<uint32_t>((bus[p] >> kDmaPageShift) + i));
    for (uint32_t k = n; k < t.capacity; ++k) e[k] = e[0]; // TXMAX covers the whole table on selectors 0..2
    if (!table_load(d, sel, n, board_writes)) return false;
    t.owner = owner;
    return true;
}

uint32_t bank_drb(const ImpactDev* d, uint32_t bank) {
    if (!d->mode_set || bank >= 6) return d->drb_draw;
    const uint32_t ptr = d->timing.banks[bank] & 0x3ff;
    return ptr << 10 | ptr;
}

// The staging pool's table in the direction of the next transfer (base bit 0 under the PROM microcode)
bool pool_table(ImpactDev* d, bool board_writes) {
    const uint64_t pa = d->pool.pa;
    return table_install(d, kSelPool, &pa, 1, d->pool.bytes, kOwnerPool, board_writes);
}

// Start of a host->GE transfer set up in the stream before (libGLcore texture loads, 3D §5.3 [T]): the done flag is
// cleared before DMACTRL, then only it is waited for (__glMgrWaitForDMAWrite [S], Linux SYNC_WAIT_WRITE_GE)
bool dma_to_ge(ImpactDev* d, uint32_t sel) {
    if (d->hung) return false;
    flag_clear(d);
    if (!wait_fifo(d, 4)) return false;
    fifo_w32(d, 0, kHqDmaCtrl);
    fifo_pair(d, uint64_t{dmactrl_to_ge(sel)} << 32 | kHqDmaStart);
    return dma_flag_wait(d) && (d->dma_flag_ok || wait_dma_done(d));
}

bool upload(ImpactDev* d, uint32_t sel, const HostRect& r, uint32_t buf) {
    if (!r.w || !r.h) return true;
    if (!aligned_for(d, r) || d->hung || (sel == kSelPool && !pool_table(d, false))) return false;
    ++d->uploads, d->up_bytes += uint64_t{r.w} * r.h * 4;
    return d->flow_active ? upload_irix(d, sel, r, buf) : upload_prom(d, sel, r, buf);
}

bool readback(ImpactDev* d, uint32_t sel, const HostRect& r, uint32_t buf) {
    if (!r.w || !r.h) return true;
    if (d->hung || (sel == kSelPool && !pool_table(d, true)) || !wait_idle(d)) return false;
    ++d->readbacks, d->rb_bytes += uint64_t{r.w} * r.h * 4;
    const uint32_t first = read_split(r.w);
    HostRect a = r;
    a.w = first;
    if (!readback_chunk(d, sel, a, buf)) return false;
    if (first == r.w) return true;
    a.x = r.x + first, a.off = r.off + first * 4u, a.w = r.w - first;
    return readback_chunk(d, sel, a, buf);
}

// Board words are 0x00BBGGRR in big-endian memory
uint32_t to_board(PipeFmt fmt, const uint8_t* px) {
    const uint32_t v = abi::rd_le32(px);
    const uint32_t r = fmt == PipeFmt::kR8G8B8A8Unorm ? v & 0xff : v >> 16 & 0xff, g = v >> 8 & 0xff, b = fmt == PipeFmt::kR8G8B8A8Unorm ? v >> 16 & 0xff : v & 0xff;
    return abi::cpu_to_be32(r | g << 8 | b << 16);
}

void from_board(PipeFmt fmt, uint32_t word, uint8_t* px, bool keep_x) {
    const uint32_t v = abi::be32_to_cpu(word), r = v & 0xff, g = v >> 8 & 0xff, b = v >> 16 & 0xff;
    const uint32_t x = keep_x ? uint32_t{px[3]} << 24 : 0xff000000u;
    const uint32_t out = x | (fmt == PipeFmt::kR8G8B8A8Unorm ? b << 16 | g << 8 | r : r << 16 | g << 8 | b);
    const uint32_t le = abi::cpu_to_le32(out);
    __builtin_memcpy(px, &le, 4);
}

bool put_rect(ImpactDev* d, const uint8_t* src, uint32_t pitch, PipeFmt fmt, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t buf) {
    const uint32_t row = (w * 4 + 7) & ~7u, rows = d->pool.bytes / row;
    if (!rows) return false;
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < rows ? h - done : rows;
        if (!wait_dma_done(d)) return false;
        for (uint32_t i = 0; i < n; ++i) {
            auto* o = reinterpret_cast<uint32_t*>(d->pool.va + size_t{i} * row);
            const uint8_t* s = src + size_t{done + i} * pitch;
            for (uint32_t k = 0; k < w; ++k) o[k] = to_board(fmt, s + k * 4);
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        HostRect r;
        r.off = 0, r.pitch = d->flow_active ? row : w * 4, r.x = x, r.y = y + done, r.w = w, r.h = n;
        if (!d->flow_active && row != w * 4) // the PROM form takes rows of w * 4 bytes
            for (uint32_t i = 1; i < n; ++i) __builtin_memmove(d->pool.va + size_t{i} * w * 4, d->pool.va + size_t{i} * row, w * 4);
        if (!upload(d, kSelPool, r, buf)) return false;
        done += n;
    }
    return true;
}

bool get_rect(ImpactDev* d, uint8_t* dst, uint32_t pitch, PipeFmt fmt, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t buf, bool keep_x) {
    const uint32_t row = (w * 4 + 7) & ~7u, rows = d->pool.bytes / row;
    if (!rows) return false;
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < rows ? h - done : rows;
        HostRect r;
        r.off = 0, r.pitch = row, r.x = x, r.y = y + done, r.w = w, r.h = n;
        if (!readback(d, kSelPool, r, buf)) return false;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        for (uint32_t i = 0; i < n; ++i) {
            const auto* s = reinterpret_cast<const uint32_t*>(d->pool.va + size_t{i} * row);
            uint8_t* o = dst + size_t{done + i} * pitch;
            for (uint32_t k = 0; k < w; ++k) from_board(fmt, s[k], o + k * 4, keep_x);
        }
        done += n;
    }
    return true;
}

// --- system pages for BOs ---

namespace {

constexpr uint64_t kSysAlign = 4096; // of BOs in the driver's layout (gpu-srv's layout_align)

// The lowest gap past the host memory for bytes, the index of the range it goes before
uint64_t sys_place(const ImpactDev* d, uint64_t bytes, size_t& pos) {
    uint64_t at = (d->base.vram_bytes + kSysAlign - 1) & ~(kSysAlign - 1);
    for (pos = 0; pos < d->sys.size(); ++pos) {
        const SysMem& m = d->sys[pos];
        if (at + bytes <= m.off) break;
        at = (m.off + m.bytes + kSysAlign - 1) & ~(kSysAlign - 1);
    }
    return at;
}

// A range at off for pages bus[0, pages) of page bytes each; false: no memory for the lists
bool sys_add(ImpactDev* d, uint64_t bytes, const uint64_t* bus, uint32_t pages, uint32_t page, uint8_t* cpu, uint32_t handle, uint64_t& off) {
    size_t pos = 0;
    const uint64_t at = sys_place(d, bytes, pos);
    const size_t first = d->sys_bus.size();
    if (!d->sys_bus.resize(first + pages)) return false;
    if (!d->sys.push({})) {
        d->sys_bus.resize(first);
        return false;
    }
    for (uint32_t i = 0; i < pages; ++i) d->sys_bus[first + i] = bus[i];
    for (size_t i = d->sys.size() - 1; i > pos; --i) d->sys[i] = d->sys[i - 1];
    SysMem& m = d->sys[pos];
    m = SysMem{};
    m.off = at, m.bytes = bytes, m.cpu = cpu, m.first = static_cast<uint32_t>(first), m.pages = pages, m.page = page, m.handle = handle;
    m.owner = kOwnerSys + ++d->sys_serial;
    off = at;
    return true;
}

// The range at off out of the lists: the board reaches its pages no more, the textures in it are forgotten
bool sys_remove(ImpactDev* d, uint64_t off, SysMem& out) {
    for (size_t i = 0; i < d->sys.size(); ++i) {
        if (d->sys[i].off != off) continue;
        out = d->sys[i];
        for (uint32_t s = 0; s < kPools; ++s)
            if (d->tbl[s].owner == out.owner && wait_idle(d)) table_teardown(d, s);
        tex_forget(d, out.off, out.bytes);
        slots_forget(d, out.off, out.bytes);
        for (size_t k = out.first; k + out.pages < d->sys_bus.size(); ++k) d->sys_bus[k] = d->sys_bus[k + out.pages];
        d->sys_bus.resize(d->sys_bus.size() - out.pages);
        for (SysMem& m : d->sys)
            if (m.first > out.first) m.first -= out.pages;
        for (; i + 1 < d->sys.size(); ++i) d->sys[i] = d->sys[i + 1];
        d->sys.pop();
        return true;
    }
    return false;
}

bool sys_take_hook(FbDev* self, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    ImpactDev* d = dev_of(self);
    gpu::Vec<uint64_t> bus;
    uint32_t page = 0, handle = 0;
    uint64_t size = (bytes + kSysAlign - 1) & ~(kSysAlign - 1);
    if (!size || d->hung || size > self->sys_limit || self->sys_used > self->sys_limit - size) return false;
    uint8_t* p = sys_pages(d, size, bus, page, handle);
    if (!p) return false;
    size = uint64_t{page} * bus.size();
    if (size > self->sys_limit || self->sys_used > self->sys_limit - size || !sys_add(d, size, bus.data(), static_cast<uint32_t>(bus.size()), page, p, handle, off)) {
        sys_free(d, handle);
        return false;
    }
    self->sys_used += size;
    cpu = p;
    return true;
}

void sys_give_hook(FbDev* self, uint64_t off) {
    ImpactDev* d = dev_of(self);
    SysMem m;
    if (!sys_remove(d, off, m)) return;
    sys_free(d, m.handle);
    self->sys_used -= m.bytes;
}

// Pages of a shared buffer: each below sys_max_addr, in whole table entries
bool sys_map_hook(FbDev* self, const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off) {
    ImpactDev* d = dev_of(self);
    if (d->hung || !count || !cpu || !page || page % kDmaPageSize) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (bus[i] % kDmaPageSize || bus[i] + page > self->sys_max_addr) return false;
    return sys_add(d, uint64_t{page} * count, bus, count, page, cpu, 0, off);
}

void sys_unmap_hook(FbDev* self, uint64_t off) {
    SysMem m;
    sys_remove(dev_of(self), off, m);
}

uint8_t* sys_cpu_hook(const FbDev* self, uint64_t off, uint64_t bytes) {
    ImpactDev* d = dev_of(const_cast<FbDev*>(self));
    return host_room(d, off) >= bytes ? host(d, off) : nullptr;
}

} // namespace

const SysMem* sys_at(const ImpactDev* d, uint64_t off) {
    size_t lo = 0, hi = d->sys.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (d->sys[mid].off + d->sys[mid].bytes <= off) lo = mid + 1;
        else hi = mid;
    }
    return lo < d->sys.size() && d->sys[lo].off <= off ? &d->sys[lo] : nullptr;
}

uint8_t* host(ImpactDev* d, uint64_t off) {
    if (off < d->base.vram_bytes) return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels)) + off;
    const SysMem* m = sys_at(d, off);
    return m ? m->cpu + (off - m->off) : nullptr;
}

uint64_t host_room(const ImpactDev* d, uint64_t off) {
    if (off < d->base.vram_bytes) return d->base.vram_bytes - off;
    const SysMem* m = sys_at(d, off);
    return m ? m->off + m->bytes - off : 0;
}

bool sys_table(ImpactDev* d, uint32_t sel, const SysMem& m) {
    return table_install(d, sel, &d->sys_bus[m.first], m.pages, m.page, m.owner, false);
}

void init_sys(FbDev& b) {
    b.hw_sys_take = sys_take_hook, b.hw_sys_give = sys_give_hook;
    b.hw_sys_map = sys_map_hook, b.hw_sys_unmap = sys_unmap_hook, b.hw_sys_cpu = sys_cpu_hook;
    b.sys_max_addr = kSysMaxAddr;
}

} // namespace fb::impact
