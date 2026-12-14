// Intel Xe (DG1) BCS0 blitter: execlists submission without GuC, 4-level PPGTT mirroring the GGTT, 2D hooks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "xe.h"
#include "regs.h"
#include "xe_tables.h"
#include "core/mem.h"
#include "core/pipe.h"

namespace fb::xe {

namespace {

// BCS0 engine registers at BLT_RING_BASE 0x22000 (L/gt/intel_engine_regs.h, L/i915_reg.h:262).
constexpr uint32_t kBase = 0x22000;
constexpr uint32_t kRingHead = kBase + 0x34, kHwsPga = kBase + 0x80, kHwstam = kBase + 0x98;
constexpr uint32_t kMiMode = kBase + 0x9c, kEir = kBase + 0xb0, kEmr = kBase + 0xb4, kEsr = kBase + 0xb8;
constexpr uint32_t kCmdCctl = kBase + 0xc4, kBlitCctl = kBase + 0x204, kExeclistStatusLo = kBase + 0x234;
constexpr uint32_t kRingMode = kBase + 0x29c, kCsbPtr = kBase + 0x3a0, kActhd = kBase + 0x74;
constexpr uint32_t kElsq = kBase + 0x510, kElCtrl = kBase + 0x550, kCsbMmio0 = kBase + 0x370, kCsbMmio6 = kBase + 0x3c0;
constexpr uint32_t kStopRing = 1u << 8, kDisableLegacyMode = 1u << 3, kElCtrlLoad = 1;
// GT-level registers (L/gt/intel_gt_regs.h:365, 961, 1052; L/i915_perf_oa_regs.h:93).
constexpr uint32_t kPatIndex = 0x4800, kLncfMocs = 0xb020, kBltTlbInv = 0xcee4, kOaTlbInv = 0xceec;

// MI commands, MI_INSTR(op, len) = op << 23 | len (L/gt/intel_gpu_commands.h).
constexpr uint32_t kMiNoop = 0, kMiUserInterrupt = 0x01000000, kMiArbCheck = 0x02800000, kMiArbOnOff = 0x04000000;
constexpr uint32_t kMiFlushDw = 0x13000002, kFlushStoreIndex = 1u << 21, kFlushInvalidateTlb = 1u << 18;
constexpr uint32_t kFlushOpStoreDw = 1u << 14, kFlushUseGtt = 1u << 2;
constexpr uint32_t kMiLri1 = 0x11000001;
constexpr uint32_t kXyColorBlt = 2u << 29 | 0x50u << 22 | 3u << 20 | (7 - 2); // BLT_WRITE_RGBA
constexpr uint32_t kXyFastCopyBlt = 2u << 29 | 0x42u << 22 | (10 - 2);
constexpr uint32_t kBltDepth32 = 3u << 24, kRopColorCopy = 0xf0u << 16;

// HWSP layout (L/gt/intel_engine.h:188-205) and the PPHWSP scratch slot (L/gt/intel_lrc.h:30-31).
constexpr uint32_t kHwsCsb = 0x10, kHwsCsbWrite = 0x2f, kHwsSeqno = 0x40, kCsbEntries = 12;
constexpr uint32_t kPphwspScratch = 0x34 * 4;
constexpr uint32_t kCsbIdle = 0x7ff;

// LRC state page dword indices (L/gt/intel_lrc_reg.h:14-28).
constexpr uint32_t kCtxContextControl = 0x02, kCtxRingHead = 0x04, kCtxRingTail = 0x06, kCtxRingStart = 0x08;
constexpr uint32_t kCtxRingCtl = 0x0a, kCtxTimestamp = 0x22, kCtxPdp0Udw = 0x30, kCtxPdp0Ldw = 0x32, kCtxMiMode = 0x60;

// gen12_pte_encode() with PAT index 3 (uncached), gen8_pde_encode() (L/gt/gen8_ppgtt.c:19-86).
constexpr uint64_t kPteP = 1, kPteRw = 2, kPtePat3 = 1u << 3 | 1u << 4, kPteLm = 1u << 11;
constexpr uint64_t kAddrMask = 0x0000fffffffff000ull;

constexpr uint64_t kRingBytes = 64 * 1024;
constexpr uint32_t kLrcPages = 4;

} // namespace

// PPGTT directories below the PML4: 512 entries per 4 KiB table (gen8 format).
struct BltPd {
    Mem mem;
    Mem pt[512];
};
struct BltPdp {
    Mem mem;
    BltPd* pd[512];
};

struct Blt {
    Mem hwsp, ring, lrc, pml4;
    BltPdp* pdp[512]{};
    uint32_t tail = 0, seqno = 0, csb_head = kCsbEntries - 1;
    uint32_t half_seqno[2]{}, touched = 0; // last request in each ring half, halves of the open request
    bool pending = false, active = false, first = true, ok = false;
};

namespace {

using BltState = Blt;

BltState& st(Device& d) { return *d.blt; }
volatile uint32_t* hws(Device& d) { return reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, st(d).hwsp.lmem)); }
volatile uint32_t* lrc_regs(Device& d) {
    return reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, st(d).lrc.lmem + kPage));
}

void wmb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
uint32_t ld(const volatile uint32_t* p) { return abi::le32_to_cpu(*p); }
void put(volatile uint32_t* p, uint32_t v) { *p = abi::cpu_to_le32(v); }

void fill_page(Device& d, const Mem& m, uint32_t v) {
    auto* p = reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, m.lmem));
    for (uint64_t i = 0; i < m.size / 4; ++i) put(p + i, v);
}

Mem table_page(Device& d) {
    Mem m = lmem_alloc(d, kPage, kPage, true);
    if (m) fill_page(d, m, 0);
    return m;
}

void wr_entry(Device& d, const Mem& table, uint32_t idx, uint64_t v) {
    auto* p = reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, table.lmem + idx * 8));
    p[0] = abi::cpu_to_le32(static_cast<uint32_t>(v));
    p[1] = abi::cpu_to_le32(static_cast<uint32_t>(v >> 32));
}

// Walk and populate PML4 -> PDP -> PD -> PT for one 4 KiB page; pte 0 clears.
bool set_pte(Device& d, uint64_t va, uint64_t pte) {
    BltState& b = st(d);
    const uint32_t i4 = va >> 39 & 511, i3 = va >> 30 & 511, i2 = va >> 21 & 511, i1 = va >> 12 & 511;
    BltPdp*& pdp = b.pdp[i4];
    if (!pdp) {
        if (!pte) return true;
        if (!(pdp = gpu::make<BltPdp>()) || !(pdp->mem = table_page(d))) return false;
        wr_entry(d, b.pml4, i4, pdp->mem.lmem | kPteRw | kPteP);
    }
    BltPd*& pd = pdp->pd[i3];
    if (!pd) {
        if (!pte) return true;
        if (!(pd = gpu::make<BltPd>()) || !(pd->mem = table_page(d))) return false;
        wr_entry(d, pdp->mem, i3, pd->mem.lmem | kPteRw | kPteP);
    }
    Mem& pt = pd->pt[i2];
    if (!pt) {
        if (!pte) return true;
        if (!(pt = table_page(d))) return false;
        wr_entry(d, pd->mem, i2, pt.lmem | kPteRw | kPteP);
    }
    wr_entry(d, pt, i1, pte);
    return true;
}

// GEN12_BLT_TLB_INV_CR plus Wa_2207587034 OA TLB invalidation (L/gt/intel_tlb.c:49-111).
void tlb_invalidate(Device& d) {
    wmb();
    d.wr(kBltTlbInv, 1);
    d.wr(kOaTlbInv, 1);
    if (!d.wait(kBltTlbInv, 1, 0, 4000)) d.log("blt: TLB invalidation timeout");
}

bool ppgtt_map(Device& d, const Mem& m) {
    for (uint64_t off = 0; off < m.size; off += kPage)
        if (!set_pte(d, m.gtt + off, ((m.lmem + off) & kAddrMask) | kPteLm | kPtePat3 | kPteRw | kPteP)) return false;
    if (st(d).ok) tlb_invalidate(d);
    return true;
}

void ppgtt_unmap(Device& d, const Mem& m) {
    for (uint64_t off = 0; off < m.size; off += kPage) (void)set_pte(d, m.gtt + off, 0);
    if (st(d).ok) tlb_invalidate(d);
}

// reset_csb_pointers() (L/gt/intel_execlists_submission.c:2804-2843).
void csb_reset(Device& d) {
    BltState& b = st(d);
    const uint32_t reset = kCsbEntries - 1;
    d.wr(kCsbPtr, 0xffffu << 16 | reset << 8 | reset);
    (void)d.rd(kCsbPtr);
    put(hws(d) + kHwsCsbWrite, reset);
    for (uint32_t i = 0; i < kCsbEntries * 2; ++i) hws(d)[kHwsCsb + i] = ~0u;
    d.wr(kCsbPtr, 0xffffu << 16 | reset << 8 | reset);
    (void)d.rd(kCsbPtr);
    b.csb_head = reset;
}

// process_csb() with the gen12 parse; stale entries come from EXECLISTS_STATUS_BUF{,2} (wa_csb_read).
void csb_process(Device& d) {
    BltState& b = st(d);
    const uint32_t tail = ld(hws(d) + kHwsCsbWrite) & 0xff;
    if (tail >= kCsbEntries) return;
    while (b.csb_head != tail) {
        b.csb_head = (b.csb_head + 1) % kCsbEntries;
        volatile uint32_t* e = hws(d) + kHwsCsb + 2 * b.csb_head;
        uint32_t lo = ld(e), hi = ld(e + 1);
        if (lo == ~0u && hi == ~0u) {
            (void)d.wait_for([&] { return ld(e) != ~0u || ld(e + 1) != ~0u; }, 10);
            lo = ld(e), hi = ld(e + 1);
            if (lo == ~0u && hi == ~0u) {
                const uint32_t r = b.csb_head < 6 ? kCsbMmio0 + 8 * b.csb_head : kCsbMmio6 + 8 * (b.csb_head - 6);
                lo = d.rd(r), hi = d.rd(r + 4);
            }
        }
        e[0] = ~0u;
        e[1] = ~0u;
        const bool to_valid = (lo >> 15 & 0x7ff) != kCsbIdle, away_valid = (hi >> 15 & 0x7ff) != kCsbIdle;
        if (!away_valid || (lo & 1)) b.pending = false; // promote of the ELSQ contents
        b.active = to_valid;
    }
    (void)d.rd(kCsbPtr); // "magic delay for tgl" posting read
}

bool seqno_passed(Device& d, uint32_t s) { return static_cast<int32_t>(ld(hws(d) + kHwsSeqno) - s) >= 0; }

void dump_state(Device& d) {
    d.log("blt: HEAD ", d.rd(kRingHead), " ACTHD ", d.rd(kActhd));
    d.log("blt: EIR ", d.rd(kEir), " ESR ", d.rd(kEsr));
    d.log("blt: EXECLIST_STATUS ", d.rd(kExeclistStatusLo), " seqno ", ld(hws(d) + kHwsSeqno));
}

bool wait_seqno(Device& d, uint32_t s) {
    BltState& b = st(d);
    if (d.wait_for([&] { return seqno_passed(d, s); }, 2000000)) return true;
    d.log("blt: timeout waiting for seqno ", s);
    dump_state(d);
    b.ok = false;
    return false;
}

void ring_emit(Device& d, uint32_t v) {
    BltState& b = st(d);
    *reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, b.ring.lmem + b.tail)) = abi::cpu_to_le32(v);
    b.tail = (b.tail + 4) % static_cast<uint32_t>(kRingBytes);
}

// Requests stay below half the ring; entering a half waits for the last request of its previous lap.
bool ring_enter(Device& d, uint32_t half) {
    BltState& b = st(d);
    if (!(b.touched & 1u << half) && b.half_seqno[half] && !wait_seqno(d, b.half_seqno[half])) return false;
    b.touched |= 1u << half;
    return true;
}

// Room for n dwords; at the ring end the rest is padded with NOOPs.
bool ring_begin(Device& d, uint32_t n) {
    BltState& b = st(d);
    constexpr uint32_t kHalf = kRingBytes / 2;
    const uint32_t bytes = n * 4 + 64;
    if (!b.ok || bytes > kHalf) return false;
    b.touched = 0;
    if (!ring_enter(d, b.tail / kHalf)) return false;
    if (b.tail + bytes > kRingBytes) {
        while (b.tail) ring_emit(d, kMiNoop);
        if (!ring_enter(d, 0)) return false;
    }
    return ring_enter(d, (b.tail + bytes - 1) / kHalf);
}

// execlists_submit_ports(): port 1 empty, port 0 our context, then load (L/gt/intel_execlists_submission.c:905-939).
bool submit(Device& d) {
    BltState& b = st(d);
    if (!d.wait_for([&] {
            csb_process(d);
            return !b.pending;
        }, 100000)) {
        d.log("blt: ELSQ load not promoted");
        dump_state(d);
        b.ok = false;
        return false;
    }
    put(lrc_regs(d) + kCtxRingTail + 1, b.tail);
    wmb();
    const uint64_t desc = (b.lrc.gtt & 0xfffff000u) | 0x18 | 0x100 | 1 | (b.first ? 4u : 0u) |
                          static_cast<uint64_t>(1u << 5 | 0u << 16 | 3u << 29) << 32;
    b.first = false;
    d.wr(kElsq + 8, 0);
    d.wr(kElsq + 12, 0);
    d.wr(kElsq, static_cast<uint32_t>(desc));
    d.wr(kElsq + 4, static_cast<uint32_t>(desc >> 32));
    d.wr(kElCtrl, kElCtrlLoad);
    b.pending = true;
    return true;
}

// gen12_emit_flush_xcs(EMIT_INVALIDATE) without the AUX table invalidation (L/gt/gen8_engine_cs.c:364-416).
void emit_invalidate(Device& d) {
    ring_emit(d, kMiArbCheck | 1u << 8 | 1);
    ring_emit(d, kMiFlushDw | kFlushStoreIndex | kFlushOpStoreDw | kFlushInvalidateTlb);
    ring_emit(d, kPphwspScratch);
    ring_emit(d, 0);
    ring_emit(d, 0);
    ring_emit(d, kMiArbCheck | 1u << 8 | 0);
}

void emit_flush(Device& d) {
    ring_emit(d, kMiFlushDw);
    ring_emit(d, 0);
    ring_emit(d, 0);
    ring_emit(d, 0);
}

// Stalling flush, seqno store to the HWSP through the GGTT, user interrupt (L/gt/gen8_engine_cs.c:782-812).
bool emit_fini(Device& d) {
    BltState& b = st(d);
    emit_flush(d);
    ring_emit(d, kMiFlushDw | kFlushOpStoreDw);
    ring_emit(d, (static_cast<uint32_t>(b.hwsp.gtt) + kHwsSeqno * 4) | kFlushUseGtt);
    ring_emit(d, 0);
    ring_emit(d, ++b.seqno);
    for (uint32_t h = 0; h < 2; ++h)
        if (b.touched & 1u << h) b.half_seqno[h] = b.seqno;
    ring_emit(d, kMiUserInterrupt);
    ring_emit(d, kMiArbOnOff | 1);
    ring_emit(d, kMiArbCheck);
    if (b.tail & 7) ring_emit(d, kMiNoop);
    return submit(d);
}

constexpr uint32_t kRequestOverhead = 6 + 4 + 4 + 4 + 4 + 2;

void emit_color_blt(Device& d, uint64_t base, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    ring_emit(d, kXyColorBlt);
    ring_emit(d, kBltDepth32 | kRopColorCopy | pitch);
    ring_emit(d, y << 16 | x);
    ring_emit(d, (y + h) << 16 | (x + w));
    ring_emit(d, static_cast<uint32_t>(base));
    ring_emit(d, static_cast<uint32_t>(base >> 32));
    ring_emit(d, c);
}

void emit_fast_copy(Device& d, uint64_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint64_t src, uint32_t spitch,
                    uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    ring_emit(d, kXyFastCopyBlt);
    ring_emit(d, kBltDepth32 | dpitch);
    ring_emit(d, dy << 16 | dx);
    ring_emit(d, (dy + h) << 16 | (dx + w));
    ring_emit(d, static_cast<uint32_t>(dst));
    ring_emit(d, static_cast<uint32_t>(dst >> 32));
    ring_emit(d, sy << 16 | sx);
    ring_emit(d, spitch);
    ring_emit(d, static_cast<uint32_t>(src));
    ring_emit(d, static_cast<uint32_t>(src >> 32));
}

// Byte range [off, off + bytes) inside the pool.
bool in_pool(const Device& d, uint64_t off, uint64_t bytes) { return off <= d.scanout.size && bytes <= d.scanout.size - off; }

// Surface bases 64-byte aligned (xe_migrate rejects others without MEM_COPY), 16-bit pitch and coordinates.
bool rect_ok(const Device& d, uint64_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return w && h && !(off & 63) && pitch && !(pitch & 3) && pitch < 0x10000 && uint64_t{x + w} * 4 <= pitch &&
           y + h <= 0x7fff && in_pool(d, off + uint64_t{y} * pitch, uint64_t{h - 1} * pitch + uint64_t{x + w} * 4);
}

bool fill(Device& d, uint64_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    if (!rect_ok(d, off, pitch, x, y, w, h)) return false;
    if (!ring_begin(d, 7 + kRequestOverhead)) return false;
    emit_invalidate(d);
    emit_color_blt(d, d.scanout.gtt + off, pitch, x, y, w, h, c);
    return emit_fini(d);
}

// Copies within or between surfaces; overlapping rows go in bands of |dy - sy| lines away from the overlap.
bool copy(Device& d, uint64_t doff, uint32_t dpitch, uint32_t dx, uint32_t dy, uint64_t soff, uint32_t spitch,
          uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!rect_ok(d, doff, dpitch, dx, dy, w, h) || !rect_ok(d, soff, spitch, sx, sy, w, h)) return false;
    const uint64_t dfirst = doff + uint64_t{dy} * dpitch + dx * 4, sfirst = soff + uint64_t{sy} * spitch + sx * 4;
    const uint64_t dend = doff + uint64_t{dy + h - 1} * dpitch + uint64_t{dx + w} * 4;
    const uint64_t send = soff + uint64_t{sy + h - 1} * spitch + uint64_t{sx + w} * 4;
    uint32_t band = h;
    bool down = false;
    if (dfirst < send && sfirst < dend) {
        if (doff != soff || dpitch != spitch || dy == sy) return false; // same-row overlap: CPU path
        band = dy > sy ? dy - sy : sy - dy;
        down = dy > sy;
    }
    const uint32_t bands = (h + band - 1) / band;
    constexpr uint32_t kBandsPerRequest = 256;
    for (uint32_t first = 0; first < bands; first += kBandsPerRequest) {
        const uint32_t n_bands = bands - first > kBandsPerRequest ? kBandsPerRequest : bands - first;
        if (!ring_begin(d, n_bands * 14 + kRequestOverhead)) return false;
        emit_invalidate(d);
        for (uint32_t i = first; i < first + n_bands; ++i) {
            const uint32_t y0 = (down ? bands - 1 - i : i) * band, n = y0 + band > h ? h - y0 : band;
            emit_fast_copy(d, d.scanout.gtt + doff, dpitch, dx, dy + y0, d.scanout.gtt + soff, spitch, sx, sy + y0,
                           w, n);
            if (bands > 1) emit_flush(d);
        }
        if (!emit_fini(d)) return false;
    }
    return true;
}

bool wait_idle(Device& d) {
    BltState& b = st(d);
    return !b.seqno || wait_seqno(d, b.seqno);
}

// ---- FbDev hooks: offsets are relative to FbDev::pixels (the pool) ----

bool fill_rect_hook(FbDev* self, uint32_t dst_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                    uint32_t rgb) {
    return fill(dev(self), dst_off, pitch_px * 4, x, y, w, h, rgb & 0x00ffffff);
}

bool blit_2d_hook(FbDev* self, uint32_t dst_off, uint32_t src_off, uint32_t pitch_px, uint32_t dx, uint32_t dy,
                  uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    Device& d = dev(self);
    if (copy(d, dst_off, pitch_px * 4, dx, dy, src_off, pitch_px * 4, sx, sy, w, h)) return true;
    (void)wait_idle(d); // the CPU fallback must see earlier blits
    return false;
}

void wait_idle_hook(FbDev* self) { (void)wait_idle(dev(self)); }

bool pipe_write_hook(FbDev* self, uint64_t dst, const void* data, uint32_t bytes) {
    Device& d = dev(self);
    if (!in_pool(d, dst, bytes) || !wait_idle(d)) return false;
    volatile uint8_t* p = cpu_ptr(d, d.scanout.lmem + dst);
    const auto* s = static_cast<const uint8_t*>(data);
    for (uint32_t i = 0; i < bytes; ++i) p[i] = s[i];
    return true;
}

// Linear copies as 32 bpp rows of 4096 pixels; unaligned or overlapping ranges use the CPU after a wait.
bool pipe_copy_hook(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes) {
    Device& d = dev(self);
    if (!in_pool(d, dst, bytes) || !in_pool(d, src, bytes)) return false;
    constexpr uint32_t kRow = 16384, kRowsPerCopy = 0x4000;
    const bool overlap = dst < src + bytes && src < dst + bytes;
    if (!overlap && !((dst | src) & 63) && !(bytes & 3)) {
        const uint64_t rows = bytes / kRow, rest = bytes - rows * kRow;
        bool ok = true;
        for (uint64_t r = 0; ok && r < rows; r += kRowsPerCopy) {
            const uint32_t n = rows - r > kRowsPerCopy ? kRowsPerCopy : static_cast<uint32_t>(rows - r);
            ok = copy(d, dst + r * kRow, kRow, 0, 0, src + r * kRow, kRow, 0, 0, kRow / 4, n);
        }
        if (ok && rest)
            ok = copy(d, dst + rows * kRow, kRow, 0, 0, src + rows * kRow, kRow, 0, 0, static_cast<uint32_t>(rest / 4), 1);
        if (ok) return true;
    }
    if (!wait_idle(d)) return false;
    volatile uint8_t* p = cpu_ptr(d, d.scanout.lmem);
    if (dst < src)
        for (uint64_t i = 0; i < bytes; ++i) p[dst + i] = p[src + i];
    else
        for (uint64_t i = bytes; i--;) p[dst + i] = p[src + i];
    return true;
}

// Unscaled copies between linear surfaces of the same 32-bit format; anything else is not accelerated.
bool pipe_blit_hook(FbDev* self, const gpu::pipe::Surface& ds, const gpu::pipe::Rect& dr, const gpu::pipe::Surface& ss,
                    const gpu::pipe::Rect& sr, abi::PipeFilter) {
    if (ds.fmt != ss.fmt || gpu::pipe::fmt_info(ds.fmt).bytes != 4 || gpu::pipe::fmt_info(ds.fmt).compressed ||
        !ds.pitch || !ss.pitch || dr.w != sr.w || dr.h != sr.h)
        return false;
    return copy(dev(self), ds.mem.vram, ds.pitch, dr.x, dr.y, ss.mem.vram, ss.pitch, sr.x, sr.y, dr.w, dr.h);
}

bool on_map(Device& d, const Mem& m) { return ppgtt_map(d, m); }
void on_unmap(Device& d, const Mem& m) { ppgtt_unmap(d, m); }

// GT parts the blitter depends on: PAT (tgl_setup_private_ppat) and LNCFCMOCS (intel_mocs.c:615-684).
void gt_init(Device& d) {
    static constexpr uint32_t kPat[] = {3, 1, 2, 0, 3, 3, 3, 3}; // WB, WC, WT, UC (L/gt/intel_gtt.c:540-551)
    for (uint32_t i = 0; i < 8; ++i) d.wr(kPatIndex + 4 * i, kPat[i]);
    auto l3cc = [](uint32_t idx, uint32_t unused) {
        for (const auto& e : tables::kDg1Mocs)
            if (e.index == idx) return e.l3cc;
        return unused;
    };
    const uint32_t unused = l3cc(5, 0); // unused entries take entry 5 (L/gt/intel_mocs.c:474-480)
    for (uint32_t i = 0; i < 32; ++i) d.wr(kLncfMocs + 4 * i, l3cc(2 * i + 1, unused) << 16 | l3cc(2 * i, unused));
}

// LRC: PPHWSP page, state page with the gen12_xcs_offsets LRI layout (L/gt/intel_lrc.c:49-104, 841-922, 1521-1574).
void lrc_init(Device& d) {
    BltState& b = st(d);
    fill_page(d, b.lrc, 0);
    volatile uint32_t* regs = lrc_regs(d);
    uint32_t i = 0;
    for (const uint8_t* p = tables::kGen12XcsOffsets; *p;) {
        if (*p & 0x80) {
            i += *p++ & 0x7f;
            continue;
        }
        uint32_t count = *p & 0x3f;
        const bool posted = *p++ & 0x40;
        put(regs + i++, 0x11000000 | (2 * count - 1) | (posted ? 1u << 12 : 0) | 1u << 19);
        while (count--) {
            uint32_t off = 0, v;
            do {
                v = *p++;
                off = off << 7 | (v & 0x7f);
            } while (v & 0x80);
            put(regs + i, kBase + (off << 2));
            i += 2;
        }
    }
    put(regs + i, 0x05000001); // MI_BATCH_BUFFER_END | BIT(0) closes the inhibited first image
    put(regs + kCtxContextControl + 1, reg::masked_en(1u << 3 | 1u << 0)); // INHIBIT_SYN_CTX_SWITCH, RESTORE_INHIBIT
    put(regs + kCtxTimestamp + 1, 0);
    put(regs + kCtxRingHead + 1, 0);
    put(regs + kCtxRingTail + 1, 0);
    put(regs + kCtxRingStart + 1, static_cast<uint32_t>(b.ring.gtt));
    put(regs + kCtxRingCtl + 1, static_cast<uint32_t>(kRingBytes - kPage) | 1);
    put(regs + kCtxPdp0Udw + 1, static_cast<uint32_t>(b.pml4.lmem >> 32));
    put(regs + kCtxPdp0Ldw + 1, static_cast<uint32_t>(b.pml4.lmem));
    put(regs + kCtxMiMode + 1, reg::masked_dis(kStopRing));
}

// execlists engine resume (L/gt/intel_execlists_submission.c:2854-2963) and engine_fake_wa_init CMD_CCTL.
bool engine_init(Device& d) {
    BltState& b = st(d);
    d.wr(kCmdCctl, reg::masked_field(0x3fff, 1u << 1 << 7 | 1u << 1)); // default MOCS index 1 (UC)
    csb_reset(d);
    d.wr(kHwstam, ~0u);
    d.wr(kRingMode, reg::masked_en(kDisableLegacyMode));
    d.wr(kMiMode, reg::masked_dis(kStopRing));
    d.wr(kHwsPga, static_cast<uint32_t>(b.hwsp.gtt));
    (void)d.rd(kHwsPga);
    d.wr(kEmr, ~0u);
    d.wr(kEir, ~0u);
    if (const uint32_t esr = d.rd(kEsr)) d.log("blt: engine error status at init ", esr);
    d.wr(kEmr, ~1u);
    return true;
}

// First request: BLIT_CCTL MOCS for blitter commands without a MOCS field (gen12_ctx_gt_mocs_init).
bool first_request(Device& d) {
    if (!ring_begin(d, 4 + kRequestOverhead)) return false;
    emit_invalidate(d);
    ring_emit(d, kMiLri1);
    ring_emit(d, kBlitCctl);
    ring_emit(d, 1u << 1 << 8 | 1u << 1); // BLIT_CCTL_MOCS(1, 1)
    ring_emit(d, kMiNoop);
    return emit_fini(d) && wait_idle(d);
}

// Fill and copy in a scratch area of the pool, checked by the CPU.
bool self_test(Device& d) {
    constexpr uint32_t kW = 64, kH = 16, kPitch = kW * 4;
    const uint64_t off = (d.scanout.size - 2 * kPitch * kH) & ~(kPage - 1);
    volatile uint32_t* p = reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, d.scanout.lmem + off));
    for (uint32_t i = 0; i < 2 * kW * kH; ++i) p[i] = 0;
    wmb();
    if (!fill(d, off, kPitch, 8, 2, 32, 8, 0x00a5c3e1) ||
        !copy(d, off + kPitch * kH, kPitch, 0, 0, off, kPitch, 0, 0, kW, kH) || !wait_idle(d))
        return false;
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const uint32_t want = x >= 8 && x < 40 && y >= 2 && y < 10 ? 0x00a5c3e1 : 0;
            if (abi::le32_to_cpu(p[y * kW + x]) != want || abi::le32_to_cpu(p[kW * kH + y * kW + x]) != want) {
                d.log("blt: self-test mismatch at x ", x, " y ", y);
                return false;
            }
        }
    return true;
}

} // namespace

bool blt_init(Device& d) {
    auto* b = gpu::make<Blt>();
    if (!b) return d.fail("blt: out of memory");
    d.blt = b;
    if (!fw_get(d, kFwGt | kFwRender)) return d.fail("blt: forcewake failed"); // held while the engine is in use
    b->hwsp = lmem_alloc(d, kPage, kPage, true);
    b->ring = lmem_alloc(d, kRingBytes, kPage, true);
    b->lrc = lmem_alloc(d, kLrcPages * kPage, kPage, true);
    b->pml4 = table_page(d);
    if (!b->hwsp || !b->ring || !b->lrc || !b->pml4) return d.fail("blt: LMEM allocation failed");
    fill_page(d, b->hwsp, 0);
    if (!ggtt_map(d, b->hwsp) || !ggtt_map(d, b->ring) || !ggtt_map(d, b->lrc)) return d.fail("blt: GGTT mapping failed");
    for (const Mem& m : d.maps)
        if (!ppgtt_map(d, m)) return d.fail("blt: PPGTT mapping failed");
    d.on_map = on_map;
    d.on_unmap = on_unmap;
    gt_init(d);
    lrc_init(d);
    engine_init(d);
    tlb_invalidate(d);
    b->ok = true;
    if (!first_request(d)) return d.fail("blt: first request did not complete");
    if (!self_test(d)) {
        b->ok = false;
        return d.fail("blt: self-test failed");
    }
    d.log("blt: BCS0 up, self-test ok, seqno ", b->seqno);
    return true;
}

void blt_hook(Device& d) {
    FbDev& b = d.base;
    b.hw_2d_accel = true;
    b.hw_fill_rect = fill_rect_hook;
    b.hw_blit_2d = blit_2d_hook;
    b.hw_wait_idle = wait_idle_hook;
    b.pipe_write = pipe_write_hook;
    b.pipe_copy = pipe_copy_hook;
    b.pipe_blit = pipe_blit_hook;
}

} // namespace fb::xe
