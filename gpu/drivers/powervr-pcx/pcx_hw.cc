// PowerVR PCX2 engine: register initialisation (HWSetupBunchOfISPRegs), parameter memory under the TLB, local memory,
// the per render sequence of the vendor VxD as verified on a PCX2, completion by interrupt or polling, reset on timeout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/powervr-pcx/mmio.h"
#include "drivers/powervr-pcx/pcx_internal.h"

namespace fb::pcx {

namespace {

constexpr uint32_t kWindows = 256;    // 16 MiB windows of the 32 bit bus
constexpr uint32_t kCandidates = 24;  // DMA blocks tried for one window before the ISA fallback

void reg(PcxDev* d, uint32_t idx, uint32_t v) {
    Shadow& sh = d->shadow;
    if (idx < kShadowRegs) {
        if (sh.written[idx] && sh.reg[idx] == v) return;
        sh.reg[idx] = v, sh.written[idx] = true;
    }
    wr(d->regs, idx, v);
}

void fog_table(PcxDev* d, const uint32_t* t) {
    Shadow& sh = d->shadow;
    if (sh.fog_valid && !__builtin_memcmp(sh.fog, t, sizeof(sh.fog))) return;
    for (uint32_t i = 0; i < kFogEntries; ++i) wr(d->regs, kFogTable + i, t[i]);
    __builtin_memcpy(sh.fog, t, sizeof(sh.fog)), sh.fog_valid = true;
}

// 1, 0, then 64 ID reads (>= 0x100 bus clocks, VERIFIED)
void soft_reset(PcxDev* d) {
    wr(d->regs, kSoftReset, 1);
    wr(d->regs, kSoftReset, 0);
    for (uint32_t i = 0; i < kResetReads; ++i) (void)rd(d->regs, kId);
}

void block_free(PcxDev* d, uint8_t* va, uint32_t bytes) { dma_free(d->io, va, bytes); }

// n blocks of bytes in one 16 MiB window of the 32 bit bus; false: none
bool blocks_alloc(PcxDev* d, ParamSet& s, uint32_t n, uint32_t bytes, bool isa) {
    struct Cand {
        uint8_t* va;
        uint64_t bus;
    };
    gpu::Vec<Cand> c;
    gpu::Vec<uint16_t> count;
    if (!count.resize(kWindows)) return false;
    int win = -1;
    for (uint32_t tries = 0; win < 0 && tries < (isa ? n : kCandidates + n); ++tries) {
        Cand k{};
        if (!dma_alloc(d->io, bytes, isa, uint64_t{1} << 32, k.bus, k.va)) break;
        const uint32_t w = static_cast<uint32_t>(k.bus >> 24);
        if (k.bus + bytes > uint64_t{1} << 32 || (k.bus & (kTlbPage - 1)) || w != (k.bus + bytes - 1) >> 24 || !c.push(k)) {
            block_free(d, k.va, bytes);
            continue;
        }
        if (++count[w] >= n) win = static_cast<int>(w);
    }
    bool ok = win >= 0 && n <= kTlbSlots;
    uint32_t taken = 0;
    for (const Cand& k : c) {
        if (ok && taken < n && static_cast<int>(k.bus >> 24) == win) {
            s.va[taken] = k.va, s.bus[taken] = k.bus, s.isp_block[taken] = reinterpret_cast<uint32_t*>(k.va), ++taken;
            continue;
        }
        block_free(d, k.va, bytes);
    }
    s.blocks = ok ? n : 0, s.block_bytes = ok ? bytes : 0;
    return ok;
}

void set_free(PcxDev* d, ParamSet& s) {
    for (uint32_t i = 0; i < s.blocks; ++i) block_free(d, s.va[i], s.block_bytes);
    if (s.tsp_bytes) d->heap.release(s.tsp_off, s.tsp_bytes, false);
    usr::free(s.tsp_host);
    s = {};
}

} // namespace

bool Lmem::init(uint32_t bytes) {
    units_ = bytes / kLmemUnit, free_units_ = units_;
    map_.clear();
    return map_.resize((units_ + 63) / 64);
}

void Lmem::mark(uint32_t u, uint32_t n, bool on) {
    for (uint32_t i = u; i < u + n && i < units_; ++i) {
        const uint64_t b = uint64_t{1} << (i & 63);
        if (on == !(map_[i >> 6] & b)) free_units_ += on ? ~0u : 1u;
        map_[i >> 6] = on ? map_[i >> 6] | b : map_[i >> 6] & ~b;
    }
}

void Lmem::reserve(uint32_t off, uint32_t bytes) { mark(off / kLmemUnit, (bytes + kLmemUnit - 1) / kLmemUnit, true); }

uint32_t Lmem::alloc(uint32_t bytes, uint32_t align, uint32_t limit, bool mirror) {
    const uint32_t n = (bytes + kLmemUnit - 1) / kLmemUnit, step = align > kLmemUnit ? align / kLmemUnit : 1;
    const uint32_t bank = kLmemBank / kLmemUnit;
    uint32_t end = limit / kLmemUnit < units_ ? limit / kLmemUnit : units_;
    if (mirror) end = end < bank ? end : bank;
    if (!n || (mirror && units_ < 2 * bank)) return ~0u;
    for (uint32_t u = 0; u + n <= end; u += step) {
        uint32_t k = 0;
        while (k < n && !used(u + k) && (!mirror || !used(bank + u + k))) ++k;
        if (k == n) {
            mark(u, n, true);
            if (mirror) mark(bank + u, n, true);
            return u * kLmemUnit;
        }
        u = (u + k) / step * step; // past the used unit
    }
    return ~0u;
}

void Lmem::release(uint32_t off, uint32_t bytes, bool mirror) {
    const uint32_t n = (bytes + kLmemUnit - 1) / kLmemUnit;
    mark(off / kLmemUnit, n, false);
    if (mirror) mark((off + kLmemBank) / kLmemUnit, n, false);
}

// GUIDE 2.2 order: tables, interrupt mask, local memory bases, the PCX2 registers, TMEM_SETUP after those ("otherwise the
// system locks up when attempting to do a read from TMEM", hwregs.c), filter, arbiter
void hw_regs_init(PcxDev* d) {
    const ChipInfo& c = *d->chip;
    d->shadow = {};
    for (uint32_t i = 0; i < kFogEntries; ++i) wr(d->regs, kFogTable + i, kFogTableInit[i]);
    for (uint32_t i = 0; i < kReciprocalEntries; ++i) wr(d->regs, kDividerTable + i, kReciprocalTable[i]);
    wr(d->regs, kIntMask, kIntEor);
    wr(d->regs, kIspBase, kIspBaseInit);
    wr(d->regs, kPrecBase, 0);
    wr(d->regs, kTmemRefresh, kTmemRefreshInit);
    wr(d->regs, kXClip, 0);
    if (c.pcx2_regs) {
        wr(d->regs, kClkSelect, 0);
        wr(d->regs, kIeeeFp, kIeeeDefault);
        wr(d->regs, kPci21Comp, 0);
        wr(d->regs, kPowerDown, 1);
    }
    wr(d->regs, kTmemSetup, kTmem4M);
    if (c.pcx2_regs) {
        wr(d->regs, kBilinear, kFilterPoint);
        wr(d->regs, kFastFog, 0);
    }
    wr(d->regs, kArbMode, c.arbmode);
    wr(d->regs, kFogAmount, 0);
    wr(d->regs, kFogCol, 0);
    wr(d->regs, kCamera, kCameraMax);
    __builtin_memcpy(d->shadow.fog, kFogTableInit, sizeof(d->shadow.fog));
    d->shadow.fog_valid = true;
}

// The white texel and the 32 x 32 ARGB4444 fog ramp, transparency 15 - x / 2 (vendor SetupOverflowArea: twiddled
// offsets stepped per x and y, every word two texels of the same x)
void lmem_write_reserved(PcxDev* d) {
    auto put = [d](uint32_t off, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(d->lmem + off) = abi::cpu_to_le32(v); };
    put(kWhiteTexelOff, kWhiteTexel);
    for (uint32_t y = 0, oy = 0; y < 32; ++y, oy = (oy + 0x2aab) & 0x5555)
        for (uint32_t x = 0, ox = 0; x < 32; ++x, ox = (ox + 0x5556) & 0xaaaa) {
            const uint32_t a = 15 - (x >> 1);
            put(kFogRampOff + 4 * ((ox | oy) >> 1), 0x0fff0fffu | a << 12 | a << 28);
        }
}

bool hw_init(PcxDev* d) {
    if (!d->heap.init(d->lmem_bytes)) return false;
    d->heap.reserve(0, kLmemReserved);
    d->heap.reserve(kOocOff, d->chip->ooc_bytes);
    hw_regs_init(d);
    lmem_write_reserved(d);
    return true;
}

bool tsp_resize(PcxDev* d, ParamSet& s, uint32_t bytes) {
    const uint32_t off = d->heap.alloc(bytes, kLmemUnit, kTspLimit, false);
    if (off == ~0u) return false;
    auto* host = static_cast<uint32_t*>(usr::malloc(bytes));
    if (!host) return d->heap.release(off, bytes, false), false;
    if (s.tsp_bytes) d->heap.release(s.tsp_off, s.tsp_bytes, false);
    usr::free(s.tsp_host);
    s.tsp_off = off, s.tsp_bytes = bytes, s.tsp_host = host;
    return true;
}

// Planes and regions of a set: 1 MiB blocks in one window, else 64 KiB blocks below 16 MiB; slots past them repeat
// the first page so any ISP offset reads the set's own memory
bool param_sets_init(PcxDev* d, uint32_t n) {
    if (!d->sets.resize(n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        ParamSet& s = d->sets[i];
        if (!blocks_alloc(d, s, kTlbSpace / kParamBlock, kParamBlock, false) &&
            !blocks_alloc(d, s, kTlbSpace / kParamBlockIsa, kParamBlockIsa, true))
            return false;
        for (uint32_t k = 0; k < kTlbSlots; ++k) {
            const uint32_t per = s.block_bytes / kTlbPage, b = k / per;
            s.tlb[k] = tlb_entry(static_cast<uint32_t>(s.bus[b] + (k % per) * kTlbPage));
        }
        s.page_ctrl = page_ctrl(static_cast<uint32_t>(s.bus[0]));
        if (!tsp_resize(d, s, d->tsp_want)) return false;
    }
    return true;
}

void param_sets_fini(PcxDev* d) {
    for (size_t i = 0; i < d->sets.size(); ++i) set_free(d, d->sets[i]);
    d->sets.reset();
}

// The region stream into the set's region area, the registers, the reset pulse and the kick (VxD order)
void kick(PcxDev* d, ParamSet& s, const RenderInfo& info, const Target& t) {
    if (d->running) wait_render(d, d->seq_kicked); // one render at a time
    for (uint32_t i = 0; i < info.region_dwords; ++i) {
        const uint32_t at = kPlaneBytes + 4 * i;
        *reinterpret_cast<uint32_t*>(s.va[at / s.block_bytes] + at % s.block_bytes) = abi::cpu_to_le32(info.region[i]);
    }
    __sync_synchronize(); // planes, TSP blocks and texels drained before the engine reads them (i586: a locked operation)
    fog_table(d, info.fogamount && d->fog_custom ? d->fog_table : kFogTableInit);
    const uint32_t cells = (info.width + kTile - 1) >> kTileShift;
    const uint32_t sof = static_cast<uint32_t>(d->fb->vram_bus + t.vram);
    uint32_t xclip = 0;
    if (info.clip_x1 < cells << kCellShift) xclip |= kXClipRightEn | info.clip_x1 << 16;
    reg(d, kPackMode, t.packmode);
    reg(d, kSofAddr, sof);
    reg(d, kLStride, t.pitch);
    reg(d, kXClip, xclip);
    reg(d, kFogAmount, info.fogamount);
    reg(d, kFogCol, info.fogcol & kFogColMask);
    reg(d, kCamera, info.camera);
    if (d->chip->pcx2_regs) {
        reg(d, kBilinear, d->scene_filter >= 0 ? static_cast<uint32_t>(d->scene_filter) : 0u);
        reg(d, kFastFog, 0);
        reg(d, kIeeeFp, kIeeeDefault);
    }
    reg(d, kObjectOffset, kPlaneBytes | kObjectTlb);
    Shadow& sh = d->shadow;
    if (!sh.tlb_valid || sh.page_ctrl != s.page_ctrl || __builtin_memcmp(sh.tlb, s.tlb, sizeof(sh.tlb))) {
        wr(d->regs, kPageCtrl, s.page_ctrl);
        for (uint32_t i = 0; i < kTlbSlots; ++i) wr(d->regs, kTlb + i, s.tlb[i]);
        __builtin_memcpy(sh.tlb, s.tlb, sizeof(sh.tlb)), sh.page_ctrl = s.page_ctrl, sh.tlb_valid = true;
    }
    wr(d->regs, kIntMask, d->irq_claimed ? kIntEor : 0u);
    soft_reset(d);
    // the pulse leaves INTSTATUS bit 0 set; read after it the next end of render bit means this render (VERIFIED)
    (void)rd(d->regs, kIntStatus);
    wr(d->regs, kStartRender, 0);
    s.seq = ++d->seq_kicked;
    d->running = true, d->kick_us = now_us(d->io);
    ++d->stats.renders;
}

bool kick_writes(const PcxDev* d, uint64_t mem, uint64_t bytes) {
    return d->seq_kicked > d->seq_done && mem < d->kick_mem + d->kick_bytes && d->kick_mem < mem + bytes;
}

// INTSTATUS once: the running render ended (a read acknowledges)
bool render_busy(PcxDev* d) {
    if (!d->running) return false;
    if (!(rd(d->regs, kIntStatus) & kIntEor)) return true;
    d->running = false, d->seq_done = d->seq_kicked;
    d->stats.last_us = now_us(d->io) - d->kick_us;
    lmem_reclaim(d);
    return false;
}

// Until render seq ended: the interrupt, polling where there is none; a render past the timeout is reset
bool wait_render(PcxDev* d, uint64_t seq) {
    if (d->seq_done >= seq) return true;
    for (uint32_t polls = 0; render_busy(d); ++polls) {
        const uint64_t waited = now_us(d->io) - d->kick_us;
        if (waited > uint64_t{kTimeoutMs} * 1000) {
            if (d->io) usr::KlogLine(*d->io).s("[powervr-pcx] render timed out after ").u(kTimeoutMs).s(" ms, resetting");
            soft_reset(d);
            hw_regs_init(d);
            d->running = false, d->seq_done = d->seq_kicked;
            ++d->stats.timeouts, ++d->stats.resets;
            lmem_reclaim(d);
            return false;
        }
        if (d->irq_claimed) {
            irq_wait(d->io, d->irq, kIrqGraceMs);
            if (!render_busy(d)) return ++d->stats.irq_done, true;
            if (waited > uint64_t{kIrqGraceMs} * 1000 && !d->stats.irq_missed++ && d->io)
                usr::KlogLine(*d->io).s("[powervr-pcx] end of render interrupt missing, completed by polling");
        } else if (polls > 64) {
            sleep_ms(d->io, 1);
        }
    }
    ++d->stats.poll_done;
    return true;
}

} // namespace fb::pcx
