// NVIDIA NV1 / SGS-Thomson STG2000 (Diamond Edge 3D): probe, VBIOS init table, PFIFO and PGRAPH bring-up, RAMHT objects,
// channel 0 by PIO with polled trap service, idle and lockups
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-nv1/nv1_internal.h"

#include "common/klog.h"
#include "common/pci_client.h"

namespace fb::nv1 {

Nv1Dev g_nv1;

constexpr uint64_t kLockupUs = 2000000;
constexpr uint32_t kSpinPolls = 4000;

void sleep_ms(Nv1Dev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}
uint64_t now_us(Nv1Dev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

// PAUDIO and PDMA may be switched on, never off or through a reset pulse
uint32_t pmc_merge(uint32_t cur, uint32_t v) {
    uint32_t out = (v & ~kPmcEnableKeep) | (cur & kPmcEnableKeep);
    for (uint32_t sh = 0; sh < 8; sh += 4)
        if (!(cur >> sh & 0xfu) && (v >> sh & 0xfu)) out |= v & 0xfu << sh;
    return out;
}
void pmc_write(Nv1Dev* d, uint32_t v) { wr(d, kPmcEnable, pmc_merge(rd(d, kPmcEnable), v)); }

uint32_t ctx_word(uint32_t hwclass, uint32_t fmt, uint32_t op) {
    return (hwclass & 0x7fu) << kCtxClassShift | kCtxRender | (fmt & 0xfu) << kCtxImageShift | (op & 0xffu);
}

uint32_t ramht_hash(uint32_t name, uint32_t chid) {
    const uint32_t h = name ^ name >> 8 ^ name >> 16 ^ name >> 24;
    return (h & 0xffu) ^ (chid & 0x7fu);
}

namespace {

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

void rom_dac_index(Nv1Dev* d, uint16_t idx) {
    wr(d, kPdacIndexLo, idx & 0xffu);
    wr(d, kPdacIndexHi, idx >> 8);
}
uint8_t rom_dac_read(Nv1Dev* d, uint16_t idx) {
    rom_dac_index(d, idx);
    return static_cast<uint8_t>(rd(d, kPdacIndexData));
}

// Interrupts of PGRAPH by polling: object switches replayed, software methods dropped (the context word holds the format)
void gr_service(Nv1Dev* d) {
    const uint32_t intr = rd(d, kGrIntr0) & ~kGrIntrVblank;
    if (!intr) return;
    ++d->traps;
    wr(d, kGrFifo, kGrFifoDisable);
    for (uint32_t i = 0; i < kSpinPolls && rd(d, kGrBusy); ++i) {}
    const uint32_t addr = rd(d, kGrTrapAddr), data = rd(d, kGrTrapData);
    wr(d, kGrFifo, kGrFifoRmAccess);
    if (intr & kGrIntrCtxSwitch) {
        if ((data & 0x80000000u) && !(addr & ~0x001f0000u)) wr(d, kPgraph | addr, data);
        else if (d->ring) usr::KlogLine(*d->ring).s("[nv1] object switch trap ").x(addr).s(" ").x(data);
    }
    if (intr & kGrIntrInvalid) {
        ++d->sw_methods;
        wr(d, kGrIntr1, rd(d, kGrIntr1));
    }
    if (intr & kGrIntrMissing) wr(d, kGrValid, 0x33);
    if ((intr & ~(kGrIntrCtxSwitch | kGrIntrInvalid | kGrIntrMissing | kGrIntrCanvasSw | kGrIntrClipSw)) && d->ring)
        usr::KlogLine(*d->ring).s("[nv1] PGRAPH interrupt ").x(intr).s(" at ").x(addr);
    wr(d, kGrIntr0, intr);
    wr(d, kGrFifo, kGrFifoEnableAll);
}

// A PFIFO error (hash failed, runout) stops the channel until the engines are reset
bool fifo_error(Nv1Dev* d) {
    const uint32_t intr = rd(d, kPfifoIntr0), pull0 = rd(d, kPfifoCache1Pull0);
    if (!intr && !(pull0 & kPull0HashFailed)) return false;
    if (d->ring) usr::KlogLine(*d->ring).s("[nv1] PFIFO error: intr ").x(intr).s(" pull0 ").x(pull0);
    wr(d, kPfifoIntr0, intr);
    return true;
}

// PMC_INTR_0 dispatch as mcService_; false: the engines need a reset
bool service(Nv1Dev* d) {
    const uint32_t pmc = rd(d, kPmcIntr0);
    if (pmc & 0x00001000u) gr_service(d);
    if (fifo_error(d)) return false;
    if (pmc & 0x00000010u) {
        if (rd(d, kPdmaIntr108)) wr(d, kPdmaIntr108, ~0u);
        if (rd(d, kPdmaIntr110)) wr(d, kPdmaIntr110, ~0u);
    }
    if (pmc & 0x00100000u) wr(d, kPtimerIntr0, ~0u);
    return true;
}

void lockup(Nv1Dev* d, const char* why) {
    ++d->lockups;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[nv1] engine reset (").s(why).s("): PGRAPH intr ").x(rd(d, kGrIntr0)).s(" busy ").x(rd(d, kGrBusy))
            .s(" CACHE1 put ").x(rd(d, kPfifoCache1Put)).s(" get ").x(rd(d, kPfifoCache1Get));
    engines_up(d);
    if (!hw_idle(d)) {
        d->dead = d->base.hw_lost = true;
        if (d->ring) usr::KlogLine(*d->ring).s("[nv1] engines still busy, drawing disabled");
    }
}

// Waits for room of bytes in channel 0's FIFO; the free count is only valid with the channel loaded in PGRAPH
bool chan_wait(Nv1Dev* d, uint32_t bytes) {
    uint64_t start = 0;
    uint32_t last = ~0u;
    for (uint32_t polls = 0; d->free < bytes; ++polls) {
        uint32_t f = rd(d, channel(0) + kUserFree) & 0x7fu;
        f = f < kFifoGuaranteed ? f : kFifoGuaranteed;
        if (f >= bytes) {
            d->free = f;
            break;
        }
        if (!service(d)) return lockup(d, "PFIFO error"), false;
        if (f != last) last = f, polls = 0, start = now_us(d);
        if (polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > kLockupUs) return lockup(d, "FIFO stalled"), false;
        sleep_ms(d, 1);
    }
    d->free -= bytes;
    return true;
}

// The RAMHT entry of a context word, made on first use; the caches and the puller are off while RAMHT changes (§5.8)
bool object(Nv1Dev* d, uint32_t ctx, uint32_t& name) {
    for (const Obj& o : d->objs)
        if (o.ctx == ctx) return name = o.name, true;
    for (uint32_t tries = 0; tries < 4 * kRamhtBuckets; ++tries) {
        const uint32_t n = d->next_name++;
        if (n <= kNameLimit || n == ~0u) {
            d->next_name = 0x10000;
            continue;
        }
        const uint32_t base = ramht_hash(n, 0) * kRamhtWays;
        for (uint32_t way = 0; way < kRamhtWays; ++way) {
            if (d->ramht[base + way]) continue;
            if (!d->objs.push({ctx, n})) return false;
            d->ramht[base + way] = n;
            const uint32_t caches = rd(d, kPfifoCaches), push0 = rd(d, kPfifoCache1Push0), pull0 = rd(d, kPfifoCache1Pull0);
            wr(d, kPfifoCaches, 0), wr(d, kPfifoCache1Push0, 0), wr(d, kPfifoCache1Pull0, 0);
            wr(d, ramht_name(base + way), n);
            wr(d, ramht_ctx(base + way), ctx & 0x00ffffffu); // channel 0
            wr(d, kPfifoCache1Pull0, pull0), wr(d, kPfifoCache1Push0, push0), wr(d, kPfifoCaches, caches);
            return name = n, true;
        }
    }
    return false;
}

// The subchannel the object is bound to, the least recently used one bound to it first
bool bind(Nv1Dev* d, uint32_t ctx, uint32_t& sub) {
    uint32_t lru = 0;
    for (uint32_t s = 0; s < kSubchannels; ++s) {
        if (d->sub_ctx[s] == ctx) {
            d->sub_used[s] = ++d->tick;
            return sub = s, true;
        }
        if (d->sub_used[s] < d->sub_used[lru]) lru = s;
    }
    uint32_t name;
    if (!object(d, ctx, name) || !chan_wait(d, 4)) return false;
    wr(d, channel(0) + lru * kSubchannelSize + kUserObject, name);
    d->sub_ctx[lru] = ctx, d->sub_used[lru] = ++d->tick;
    ++d->binds, ++d->words;
    return sub = lru, true;
}

// The context registers that changed, with the FIFO drained and stopped (§11.7)
bool gr_flush(Nv1Dev* d) {
    static constexpr uint32_t kAddr[kGrRegs] = {kGrCanvasOffset, kGrCanvasMax, kGrClip0Offset, kGrClip0Size, kGrUclipXmin,
                                                kGrUclipXmax, kGrUclipYmin, kGrUclipYmax, kGrRop3, kGrBeta, kGrPlaneMask, kGrColorKey};
    if (!d->gr_dirty) return true;
    if (!drain(d)) return false;
    for (uint32_t tries = 0;; ++tries) {
        wr(d, kGrFifo, kGrFifoDisable);
        for (uint32_t i = 0; i < kSpinPolls && rd(d, kGrBusy); ++i) {}
        if (!(rd(d, kGrIntr0) & kGrIntrCtxSwitch)) break;
        wr(d, kGrFifo, kGrFifoEnableAll);
        if (!service(d) || tries > 100) return lockup(d, "context load"), false;
    }
    wr(d, kGrFifo, kGrFifoRmAccess);
    for (uint32_t i = 0; i < kGrRegs; ++i)
        if (d->gr_dirty >> i & 1u) wr(d, kAddr[i], d->gr_want[i]), d->gr_val[i] = d->gr_want[i];
    wr(d, kGrValid, 0);
    wr(d, kGrFifo, kGrFifoEnableAll);
    d->gr_valid |= d->gr_dirty, d->gr_dirty = 0;
    ++d->ctx_loads;
    return true;
}

void fifo_down(Nv1Dev* d) {
    static constexpr uint32_t kRegs[] = {kPfifoCaches, kPfifoCache0Push0, kPfifoCache0Pull0, kPfifoCache1Push0, kPfifoCache1Pull0,
                                         kPfifoCache1Put, kPfifoCache1Get, kPfifoRunoutPut, kPfifoRunoutGet};
    for (const uint32_t r : kRegs) wr(d, r, 0);
}

} // namespace

void gr_set(Nv1Dev* d, GrReg r, uint32_t v) {
    d->gr_want[r] = v;
    if ((d->gr_valid >> r & 1u) && d->gr_val[r] == v) d->gr_dirty &= ~(1u << r);
    else d->gr_dirty |= 1u << r;
}

bool hw_idle(Nv1Dev* d) {
    return (rd(d, kPfifoCache1Status) & kCache1Empty) && (rd(d, 0x002400) & 0x10u) && !rd(d, kGrBusy) && !(rd(d, kGrIntr0) & ~kGrIntrVblank);
}

bool drain(Nv1Dev* d) {
    if (d->dead) return false;
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0;; ++polls) {
        if (!service(d)) return lockup(d, "PFIFO error"), false;
        if (hw_idle(d)) return true;
        if (polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > kLockupUs) return lockup(d, "lockup"), false;
        sleep_ms(d, 1);
    }
}

// n words of methods from mthd on, ascending; a method of several words fires at its last one
bool chan_write(Nv1Dev* d, uint32_t ctx, uint32_t mthd, const uint32_t* data, uint32_t n) {
    uint32_t sub;
    if (d->dead || mthd < kUserMethods || (mthd & 3u) || mthd >= kSubchannelSize || n > (kSubchannelSize - mthd) / 4) return false;
    if (!gr_flush(d) || !bind(d, ctx, sub)) return false;
    const uint32_t base = channel(0) + sub * kSubchannelSize + mthd;
    for (uint32_t i = 0; i < n;) {
        if (!chan_wait(d, 4)) return false;
        uint32_t k = d->free / 4 + 1;
        if (k > n - i) k = n - i;
        d->free -= (k - 1) * 4, d->words += k;
        for (; k; --k, ++i) wr(d, base + i * 4, data[i]);
    }
    return true;
}

void nv1_flush(FbDev*) {}

void nv1_wait_idle(FbDev* self) { (void)drain(dev_of(self)); }

// The engines as the demo's nv1_engines_up(), PAUDIO and PDMA kept out of reset; at probe, after mode sets and lockups
void engines_up(Nv1Dev* d) {
    wr(d, kPmcIntrEn0, 0);
    pmc_write(d, 0x01000000);
    sleep_ms(d, 1);
    pmc_write(d, 0x11111111);
    wr(d, kPrmIntrEn0, 0), wr(d, kPrm1f00, 0), wr(d, kPrm200, 0);
    wr(d, kPrm1f20, 0x33333333), wr(d, kPrm1f24, 0x33333333);
    if (d->bus_master_bug) wr(d, kPfifoDelay0, 0xff);
    fifo_down(d);
    wr(d, kPfifoConfig0, 0);
    wr(d, kPdacRaminConfig, 3);
    for (uint32_t i = 0; i < kRamhtBuckets * kRamhtWays; ++i) wr(d, ramht_name(i), 0), wr(d, ramht_ctx(i), 0);
    for (uint32_t c = 0; c < kChannels; ++c)
        for (uint32_t s = 0; s < kSubchannels; ++s) wr(d, ramfc_ctx(c, s), 0);
    for (uint32_t s = 0; s < kSubchannels; ++s) wr(d, cache1_ctx(s), 0);
    wr(d, kPdmaIntr108, ~0u), wr(d, kPdmaIntr110, ~0u), wr(d, kPdmaIntrEn148, ~0u), wr(d, kPdmaIntrEn150, ~0u);
    wr(d, kPramin + 0, kDmaFlags), wr(d, kPramin + 4, ~0u); // the null DMA object at unit 0
    wr(d, kPfifoCache1Push1, 0), wr(d, kPfifoCache1Push0, 1), wr(d, kPfifoCache1Pull0, 1), wr(d, kPfifoCaches, 1);
    wr(d, kPfifoIntr0, ~0u), wr(d, kPfifoIntrEn0, 0);

    wr(d, kGrDebug1, 1), wr(d, kGrDebug0, 1);
    wr(d, kGrFifo, 0x07000100);
    wr(d, kGrDebug0, 0x11111111), wr(d, kGrDebug1, 0x01110100), wr(d, kGrDebug2, 0x11110110);
    wr(d, kPdmaGrGate, 0), wr(d, kPdmaGrUnit, 0), wr(d, kGrImageDma, 0), wr(d, kGrNotify, 0), wr(d, kPdmaGrGate, 1);
    wr(d, kGrCtxSwitch, 0), wr(d, kGrCtxControl, kCtxControlIdle);
    for (uint32_t i = 0; i < 18; ++i) wr(d, gr_vtx_x(i), 0), wr(d, gr_vtx_y(i), 0);
    for (uint32_t i = 0; i < 14; ++i) wr(d, gr_vtx_beta(i), 0);
    static constexpr uint32_t kClear[] = {kGrIclipX, kGrIclipY, kGrXyA, kGrXyB, kGrXyDX, kGrXyDY, kGrSubdivide, kGrXyE};
    for (const uint32_t r : kClear) wr(d, r, 0);
    wr(d, kGrIntr0, 0x11111111), wr(d, kGrIntr1, 0x11111111), wr(d, kGrIntrEn0, 0), wr(d, kGrIntrEn1, 0);

    // channel 0 resident in PGRAPH (§14A.1): the free count reads 0 otherwise
    wr(d, kGrFifo, kGrFifoDisable);
    for (uint32_t i = 0; i < kSpinPolls && rd(d, kGrBusy); ++i) {}
    wr(d, kGrFifo, kGrFifoRmAccess);
    wr(d, kGrCtxSwitch, 0), wr(d, kGrCtxControl, kCtxControlLoaded);
    wr(d, kGrFifo, kGrFifoEnableAll);

    wr(d, kPtimerNumerator, 0x2f40), wr(d, kPtimerDenominator, 0x1e85), wr(d, kPtimerAlarm0, ~0u);
    wr(d, kPtimerIntr0, ~0u), wr(d, kPtimerIntrEn0, 0), wr(d, kPtimerTime0, 0);

    // pipe configuration, pattern and no clip rectangles; ROP, beta and pattern are always attached (§11.6)
    wr(d, kGrFifo, kGrFifoDisable);
    for (uint32_t i = 0; i < kSpinPolls && rd(d, kGrBusy); ++i) {}
    wr(d, kGrFifo, kGrFifoRmAccess);
    wr(d, kGrPipeConfig, kPipeAlways | kPipePipeline | (d->cpp == 2 ? kPipe16bpp : 0u));
    wr(d, kGrBitmapColor0, 0), wr(d, kGrBitmapColor1, 0), wr(d, kGrSrcColor, 0);
    wr(d, kGrClip1Offset, 0), wr(d, kGrClip1Size, 0), wr(d, kGrCliprectCtrl, 0);
    wr(d, kGrPatColorFormat, d->cpp == 1 ? 0x00010000u : d->cpp == 4 ? 1u : 0u);
    wr(d, kGrPatMonoFormat, 0), wr(d, kGrPatShape, 0), wr(d, kGrPatColor0, 0), wr(d, kGrPatColor1, 0);
    wr(d, kGrPatBitmap0, 0), wr(d, kGrPatBitmap1, 0);
    wr(d, kGrValid, 0);
    wr(d, kGrFifo, kGrFifoEnableAll);

    for (uint32_t s = 0; s < kSubchannels; ++s) d->sub_ctx[s] = 0, d->sub_used[s] = 0;
    d->objs.clear();
    for (uint32_t i = 0; i < d->ramht.size(); ++i) d->ramht[i] = 0;
    d->free = 0, d->gr_valid = d->gr_dirty = 0;
    static constexpr uint32_t kDefaults[kGrRegs] = {0, 0x1fff1fffu, 0, 0x1fff1fffu, 0, kMaxCoord + 1, 0, kMaxCoord + 1, 0xcc, 0x7fffffffu, ~0u, 0};
    for (uint32_t i = 0; i < kGrRegs; ++i) gr_set(d, static_cast<GrReg>(i), kDefaults[i]);
}

// The VBIOS init table (§10.2): RAMDAC read-modify-writes, MMIO read-modify-writes below the channels, PLLs
int vbios_run(Nv1Dev* d, const uint8_t* rom, size_t len) {
    if (len < 0x100 || rom[0] != 0x55 || rom[1] != 0xaa) return -1;
    if ((rom[0x31] << 8 | rom[0x32]) < 0x19) return -2;
    const size_t script = rom[0xe4] | rom[0xe5] << 8;
    if (!script || script + 0x14 >= len) return -3;
    wr(d, kPdacRomConfig, rom[0xdf]);
    for (size_t at = script + 0x14;;) {
        if (at >= len) return -4;
        const uint8_t op = rom[at];
        if (op == 0x00 || op == 0xff) return 0;
        if (op >= 0x64 && op <= 0x6d) {
            if (at + 5 > len) return -4;
            const uint16_t idx = static_cast<uint16_t>(rom[at + 1] | rom[at + 2] << 8);
            const uint8_t v = static_cast<uint8_t>((rom_dac_read(d, idx) & rom[at + 3]) | rom[at + 4]);
            rom_dac_index(d, idx);
            wr(d, kPdacIndexData, v);
            sleep_ms(d, 1);
            at += 5;
        } else if (op == 0x6e) {
            if (at + 13 > len) return -4;
            const uint32_t addr = le32(rom + at + 1) & ~3u;
            if (addr >= kUser) return -5; // never the channels and their passwords
            const uint32_t v = (rd(d, addr) & le32(rom + at + 5)) | le32(rom + at + 9);
            if (addr == kPmcEnable) pmc_write(d, v);
            else wr(d, addr, v);
            at += 13;
        } else if (op == 0x70) {
            if (at + 7 > len) return -4;
            const uint16_t idx = static_cast<uint16_t>(rom[at + 1] | rom[at + 2] << 8);
            for (uint32_t i = 0; i < 4; ++i) {
                rom_dac_index(d, static_cast<uint16_t>(idx + i));
                wr(d, kPdacIndexData, rom[at + 3 + i]);
                sleep_ms(d, 1);
            }
            at += 7;
        } else {
            return -6;
        }
    }
}

namespace {

// The VBIOS through the on-chip window if ROM_CONFIG[3:2] maps it
void vbios_init(Nv1Dev* d) {
    if (!(rd(d, kPdacRomConfig) >> 2 & 3u)) {
        if (d->ring) usr::KlogLine(*d->ring).s("[nv1] no on-chip VBIOS window, init table not run");
        return;
    }
    gpu::Vec<uint8_t> rom;
    if (!rom.resize(kPromSize)) return;
    for (uint32_t i = 0; i < kPromSize; i += 4) {
        const uint32_t v = rd(d, kProm + i);
        for (uint32_t k = 0; k < 4; ++k) rom[i + k] = static_cast<uint8_t>(v >> 8 * k);
    }
    const int r = vbios_run(d, rom.data(), rom.size());
    if (!d->ring) return;
    usr::KlogLine l(*d->ring);
    l.s("[nv1] VBIOS revision ").x(rom[0x31] << 8 | rom[0x32], 4);
    if (r) l.s(", init table failed: ").u(static_cast<uint32_t>(-r));
}

// The VBIOS memory width probe at ROM 0x16f1
uint32_t variant_probe(Nv1Dev* d) {
    volatile uint32_t* fb = d->base.pixels;
    constexpr uint32_t kTag = 0x4e563142; // "NV1B"
    wr(d, kPdacBoot0, (rd(d, kPdacBoot0) & ~3u) | 2u);
    fb_w32(fb, 0, kTag), fb_w32(fb, 4, kTag), fb_w32(fb, 8, kTag);
    if (fb_r32(fb, 8) == kTag) return 2;
    return fb_r32(fb, 4) == kTag ? 1 : 0;
}

// Written top down: an alias of a lower block reads the lower marker
uint32_t vram_probe(Nv1Dev* d, uint32_t max) {
    volatile uint32_t* fb = d->base.pixels;
    const uint32_t blocks = max / (256u << 10);
    for (uint32_t k = blocks; k-- > 0;) fb_w32(fb, k << 18, 0xa5a50000u | k);
    uint32_t k = 0;
    while (k < blocks && fb_r32(fb, k << 18) == (0xa5a50000u | k)) ++k;
    return k << 18;
}

// Boards that need PCI bus mastering bracketed (§1.6)
bool bus_master_bug(Nv1Dev* d) {
    wr(d, kPdacProbeA400, 0x02007f00);
    sleep_ms(d, 2);
    if ((rd(d, kPdacProbeA400) & 0xffu) != 0x4e) return false;
    wr(d, kPdacProbeA400, 0x02007e00);
    sleep_ms(d, 2);
    return rd(d, kPdacProbeA400) & 0x08u;
}

// Where the instance windows lie in local memory: markers through RAMHT, RAMFC, RAMRO and PRAMIN, found through the
// frame buffer. Not found: the upper part is kept, as the kernel driver does.
uint32_t inst_probe(Nv1Dev* d) {
    gpu::Vec<uint32_t> off;
    for (uint32_t o = 0; o + 0x50 <= kInstWindow; o += 0x1000) off.push(kPramin + o + 0x40);
    off.push(kPramin + kInstWindow - 16);
    for (uint32_t o = 0; o < 0x8000; o += 0x1000) off.push(kPramht + 0x800 + o);
    off.push(kPramfc + 0x100), off.push(kPramro + 0x200);
    const uint32_t fallback = d->vram - (d->vram / 2 < (1u << 20) ? d->vram / 2 : 1u << 20);
    if (off.failed()) return fallback;
    constexpr uint32_t kMagic = 0x4e310000;
    const uint32_t n = static_cast<uint32_t>(off.size());
    for (uint32_t i = 0; i < n; ++i) wr(d, off[i], kMagic | i), wr(d, off[i] + 4, ~(kMagic | i));
    uint32_t lo = ~0u, found = 0;
    volatile uint32_t* fb = d->base.pixels;
    for (uint32_t o = 0; o + 8 <= d->vram; o += 4) {
        const uint32_t v = fb_r32(fb, o);
        if ((v & 0xffff0000u) != kMagic || (v & 0xffffu) >= n || fb_r32(fb, o + 4) != ~v) continue;
        lo = o < lo ? o : lo, ++found;
    }
    for (uint32_t i = 0; i < n; ++i) wr(d, off[i], 0), wr(d, off[i] + 4, 0);
    if (found != n || d->vram - lo > d->vram / 2) {
        if (d->ring) usr::KlogLine(*d->ring).s("[nv1] instance memory not located, keeping ").x(fallback).s(" on");
        return fallback;
    }
    return lo & ~0xfffu;
}

} // namespace

// Engines, VBIOS init table, memory width and size, instance memory: the probe after the BAR is mapped
bool hw_init(Nv1Dev* d) {
    wr(d, kPmcIntrEn0, 0);
    pmc_write(d, 0x11111111); // engine registers are only readable out of reset
    vbios_init(d);
    wr(d, kPaudioIntrEn0, 0), wr(d, kPaudioIntr1, 0), wr(d, kPaudioIntrEn1, 0);
    wr(d, kPdmaIntr108, ~0u), wr(d, kPdmaIntr110, ~0u), wr(d, kPdmaIntrEn148, ~0u), wr(d, kPdmaIntrEn150, ~0u);
    d->variant = variant_probe(d);
    wr(d, kPdacBoot0, variant_get(d->variant).vram_config);
    const uint32_t size = vram_probe(d, d->vram), most = (1u << 20) << d->variant;
    if (size < (1u << 20)) {
        if (d->ring) usr::KlogLine(*d->ring).s("[nv1] video memory probe failed (").u(size).s(" bytes)");
        return false;
    }
    d->vram = size < most ? size : most;
    d->bus_master_bug = bus_master_bug(d);
    engines_up(d);
    d->inst_lo = inst_probe(d);
    engines_up(d); // the probe's markers went through RAMHT and PRAMIN
    return true;
}

namespace {

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const Nv1Dev* d = dev_of(self);
    auto num = [&](const char* key, uint64_t v) {
        char s[24];
        int n = 0;
        do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
        while (n) out.append(&s[--n], 1);
    };
    num("words", d->words), num("binds", d->binds), num("objects", d->objs.size()), num("ctx_loads", d->ctx_loads);
    num("traps", d->traps), num("sw_methods", d->sw_methods), num("fills", d->fills), num("blits", d->blits), num("monos", d->monos);
    num("triangles", d->triangles), num("solids", d->solids), num("patches", d->patches), num("texels", d->texels), num("lockups", d->lockups);
}

} // namespace

} // namespace fb::nv1

namespace fb {
using namespace nv1;

FbDev* probe_nv_nv1_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    // the multimedia engine is function 1; BAR0 holds the registers, local memory 16 MiB in
    const uintptr_t bar = abi::pci_bar_va(p, 0);
    if (p.func != 1 || !bar || p.bar[0].map_size < kFbOffset + (1u << 20)) return nullptr;
    Nv1Dev& d = g_nv1;
    d = Nv1Dev{};
    d.ring = &ring, d.regs = bar, d.base.name = "nv-nv1";
    d.boot0 = rd(&d, kPmcBoot0);
    const uint32_t arch = d.boot0 >> 8 & 0xffu, rev = d.boot0 >> 16 & 0xffu;
    if (d.boot0 == 0 || d.boot0 == ~0u || arch != 1 || rev < 1 || rev > 3) {
        usr::KlogLine(ring).s("[nv1] PMC_BOOT_0 ").x(d.boot0).s(" is no NV1");
        return nullptr;
    }
    if (!d.ramht.resize(kRamhtBuckets * kRamhtWays)) return nullptr;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(bar + kFbOffset);
    const uint64_t fb_map = p.bar[0].map_size - kFbOffset;
    d.vram = static_cast<uint32_t>(fb_map < kFbMax ? fb_map : kFbMax);

    if (!hw_init(&d)) return nullptr;
    usr::KlogLine(ring).s("[nv1] NV1 rev ").u(rev).s(", ").u(d.vram >> 10).s(" KiB (variant ").u(d.variant).s("), instance memory from ").x(d.inst_lo)
        .s(d.bus_master_bug ? ", PCI bus master erratum" : "");

    d.base.vram_bytes = d.inst_lo;
    d.base.hw_present = d.base.hw_2d_accel = d.base.hw_3d_accel = true;
    d.base.hw_status = hw_status;
    d.base.hw_flush = nv1_flush, d.base.hw_wait_idle = nv1_wait_idle;
    init_display(d.base);
    init_2d(d.base);
    init_pipe(d.base);
    if (!display_init(&d)) return nullptr;
    return &d.base;
}

} // namespace fb
