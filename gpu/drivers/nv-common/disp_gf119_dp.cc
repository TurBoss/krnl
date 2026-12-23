// NVIDIA GF119+ DisplayPort: sink detection, link training through the AUX channel, supervisor link parameters
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// DPCD addresses and the clock recovery / channel equalization sequence per the VESA DisplayPort 1.2 standard.
// SOR link registers per envytools rnndb/display/g80_pdisplay.xml SOR.LINK (DP_CTRL, TPG, LANE_DRIVE_CURRENT,
// LANE_PREEMPHASIS); lane mapping, power-up, post cursor, link clock, symbol and watermark registers and the VBIOS
// DP info table use follow nouveau nvkm/engine/disp/{dp,gf119,g94,nv50}.c.

#include "drivers/nv-common/disp_gf119.h"
#include "drivers/nv-common/init.h"

namespace fb::nv {
namespace {

// DPCD (DP 1.2 section 2.9.3)
constexpr uint32_t kRev = 0x000, kMaxRate = 0x001, kMaxLanes = 0x002, kDownspread = 0x003, kRdInterval = 0x00e;
constexpr uint32_t kBwSet = 0x100, kPatternSet = 0x102, kLaneSet = 0x103, kPc2Set = 0x10f;
constexpr uint32_t kLaneStatus = 0x202, kAdjust = 0x206, kAdjustPc2 = 0x20c, kSetPower = 0x600;
constexpr uint8_t kEfCap = 0x80, kTps3 = 0x40, kLaneMask = 0x1f, kMaxSpread = 0x01, kIntervalMask = 0x7f;
constexpr uint8_t kCrDone = 0x1, kEqDone = 0x2, kSymLocked = 0x4, kAlignDone = 0x1;
constexpr uint8_t kMaxSwing = 0x04, kScrambleOff = 0x20;

// gf119_sor_dp.lanes: logical lane to SOR TX lane
constexpr uint8_t kTxLane[4] = {2, 1, 0, 3};
constexpr uint8_t kRates[4] = {0x1e, 0x14, 0x0a, 0x06}; // link rate / 27 MHz, fastest first

DispGf119& D(Gpu& d) { return *d.disp_gf119; }

struct Lt {
    Gpu& d;
    const DcbOutput& o;
    uint32_t sor, soff, loff;
    uint8_t link;
    uint8_t stat[6]{}, conf[4]{}, pc2stat = 0, pc2conf[2]{};
    bool pc2 = false;
};

void script(Lt& lt, uint16_t at) {
    InitArgs a{&lt.o, static_cast<int>(lt.sor), lt.link, -1};
    if (at && !bios_init_run(lt.d, D(lt.d).bios, at, a)) ++D(lt.d).errors;
}

// gf119_sor_dp_drive: drive current, pre-emphasis and post cursor per TX lane, TX power-up for the link.
void sor_drive(Lt& lt, uint32_t ln, const DpCfg& c) {
    const Mmio& m = lt.d.mmio;
    const uint32_t shift = kTxLane[ln] * 8u;
    const uint32_t dc = m.rd(0x61c118 + lt.loff) & ~(0xffu << shift);
    const uint32_t pe = m.rd(0x61c120 + lt.loff) & ~(0xffu << shift);
    uint32_t pu = m.rd(0x61c130 + lt.loff);
    if ((pu & 0x0000ff00) < (uint32_t{c.tx_pu} << 8) || ln == 0) pu = (pu & ~0x0000ff00u) | uint32_t{c.tx_pu} << 8;
    m.wr(0x61c118 + lt.loff, dc | uint32_t{c.dc} << shift);
    m.wr(0x61c120 + lt.loff, pe | uint32_t{c.pe} << shift);
    m.wr(0x61c130 + lt.loff, pu);
    const uint32_t pc = m.rd(0x61c13c + lt.loff) & ~(0xffu << shift);
    m.wr(0x61c13c + lt.loff, pc | uint32_t{c.pc} << shift);
}

// Source and sink training pattern (gf119_sor_dp_pattern, nvkm_dp_train_pattern).
void pattern(Lt& lt, uint8_t p) {
    static constexpr uint32_t kTpg[4] = {0x10101010, 0x01010101, 0x02020202, 0x03030303};
    lt.d.mmio.mask(0x61c110 + lt.soff, 0x1f1f1f1f, kTpg[p & 3]);
    const AuxCh& aux = D(lt.d).dp.aux;
    uint8_t tp = 0;
    (void)dpcd_read(aux, kPatternSet, &tp, 1);
    tp = static_cast<uint8_t>((tp & ~0x0fu) | p);
    tp = static_cast<uint8_t>(p ? tp | kScrambleOff : tp & ~kScrambleOff);
    (void)dpcd_write(aux, kPatternSet, &tp, 1);
}

bool sense(Lt& lt, bool pc, uint32_t us) {
    const AuxCh& aux = D(lt.d).dp.aux;
    delay_us(lt.d.mmio, us);
    if (!dpcd_read(aux, kLaneStatus, lt.stat, 3) || !dpcd_read(aux, kAdjust, lt.stat + 4, 2)) return false;
    if (pc && !dpcd_read(aux, kAdjustPc2, &lt.pc2stat, 1)) lt.pc2stat = 0;
    return true;
}

// The sink's adjust requests to TRAINING_LANEx_SET and the VBIOS drive levels (nvkm_dp_train_drive).
bool drive(Lt& lt, bool pc) {
    DispGf119& s = D(lt.d);
    lt.pc2conf[0] = lt.pc2conf[1] = 0;
    for (uint32_t i = 0; i < s.dp.nr; ++i) {
        const uint8_t lane = (lt.stat[4 + (i >> 1)] >> ((i & 1) * 4)) & 0xf;
        uint8_t lpc2 = (lt.pc2stat >> (i * 2)) & 0x3;
        uint8_t lpre = (lane & 0x0c) >> 2, lvsw = lane & 0x03;
        uint8_t hivs = static_cast<uint8_t>(3 - lpre);
        if (lpc2 >= 3) lpc2 = 3 | kMaxSwing;
        if (lpre >= 3) {
            lpre = 3 | kMaxSwing; // shifted into MAX_PRE_EMPHASIS_REACHED
            lvsw = hivs = 0;
            lvsw |= kMaxSwing;
        } else if (lvsw >= hivs) {
            lvsw = hivs | kMaxSwing;
        }
        lt.conf[i] = static_cast<uint8_t>(lpre << 3 | lvsw);
        lt.pc2conf[i >> 1] = static_cast<uint8_t>(lt.pc2conf[i >> 1] | lpc2 << ((i & 1) * 4));
        DpCfg c;
        if (dp_cfg_match(s.bios, s.dp.info, lpc2 & 3, lvsw & 3, lpre & 3, c)) sor_drive(lt, i, c);
        else ++s.errors;
    }
    return dpcd_write(s.dp.aux, kLaneSet, lt.conf, 4) && (!pc || dpcd_write(s.dp.aux, kPc2Set, lt.pc2conf, 2));
}

uint32_t interval_us(const DispGf119& s) { return (s.dp.dpcd[kRdInterval] & kIntervalMask) * 4000u; }

bool train_cr(Lt& lt) {
    DispGf119& s = D(lt.d);
    pattern(lt, 1);
    const uint32_t us = s.dp.dpcd[kRev] < 0x14 ? interval_us(s) : 0;
    uint8_t voltage = lt.conf[0] & 0x3;
    bool done = false, abort = false;
    uint32_t tries = 0;
    do {
        if (!drive(lt, false) || !sense(lt, false, us ? us : 100)) break;
        done = true;
        for (uint32_t i = 0; i < s.dp.nr; ++i) {
            const uint8_t lane = (lt.stat[i >> 1] >> ((i & 1) * 4)) & 0xf;
            if (!(lane & kCrDone)) {
                done = false;
                abort = lt.conf[i] & kMaxSwing;
                break;
            }
        }
        if ((lt.conf[0] & 0x3) != voltage) {
            voltage = lt.conf[0] & 0x3;
            tries = 0;
        }
    } while (!done && !abort && ++tries < 5);
    return done;
}

bool train_eq(Lt& lt) {
    DispGf119& s = D(lt.d);
    pattern(lt, s.dp.dpcd[kRev] >= 0x12 && (s.dp.dpcd[kMaxLanes] & kTps3) ? 3 : 2);
    const uint32_t us = interval_us(s);
    bool eq = false, cr = true;
    uint32_t tries = 0;
    do {
        if ((tries && !drive(lt, lt.pc2)) || !sense(lt, lt.pc2, us ? us : 400)) break;
        eq = lt.stat[2] & kAlignDone;
        for (uint32_t i = 0; i < s.dp.nr && eq; ++i) {
            const uint8_t lane = (lt.stat[i >> 1] >> ((i & 1) * 4)) & 0xf;
            if (!(lane & kCrDone)) cr = false;
            if (!(lane & kEqDone) || !(lane & kSymLocked)) eq = false;
        }
    } while (!eq && cr && ++tries <= 5);
    return eq;
}

// nvkm_dp_train for one link configuration: scripts, source link setup, power-up, sink setup, CR and EQ.
bool train_link(Gpu& d, uint32_t sor, uint8_t nr, uint8_t bw) {
    DispGf119& s = D(d);
    const Mmio& m = d.mmio;
    const DcbOutput& o = s.outs[static_cast<size_t>(s.outp)];
    const uint8_t link = o.link & 1 ? 1 : 2;
    const uint32_t soff = sor * 0x800;
    Lt lt{d, o, sor, soff, soff + (link == 2 ? 0x80u : 0u), link};
    s.dp.nr = nr, s.dp.bw = bw, s.dp.ef = s.dp.dpcd[kMaxLanes] & kEfCap;
    lt.pc2 = s.dp.dpcd[kMaxLanes] & kTps3;

    script(lt, (s.dp.dpcd[kDownspread] & kMaxSpread) ? s.dp.info.script[2] : s.dp.info.script[3]);
    script(lt, s.dp.info.script[0]);
    script(lt, dp_lnkcmp(s.bios, s.dp.info, bw));
    // gf119_sor_dp_links, g94_sor_dp_power
    m.mask(0x612300 + soff, 0x007c0000, uint32_t{bw} << 18);
    m.mask(0x61c10c + lt.loff, 0x401f4000, ((1u << nr) - 1) << 16 | (s.dp.ef ? 0x00004000u : 0u));
    uint32_t lanes = 0;
    for (uint32_t i = 0; i < nr; ++i) lanes |= 1u << kTxLane[i];
    m.mask(0x61c130 + lt.loff, 0x0000000f, lanes);
    m.mask(0x61c034 + soff, 0x80000000, 0x80000000);
    (void)m.wait_eq(0x61c034 + soff, 0x80000000, 0);

    const uint8_t sink[2] = {bw, static_cast<uint8_t>(nr | (s.dp.ef ? kEfCap : 0))};
    bool ok = dpcd_write(s.dp.aux, kBwSet, sink, 2);
    if (ok) ok = train_cr(lt) && train_eq(lt);
    pattern(lt, 0);
    script(lt, s.dp.info.script[1]);
    return ok;
}

uint8_t max_lanes(const DispGf119& s, const DcbOutput& o) {
    uint8_t nr = s.dp.dpcd[kMaxLanes] & kLaneMask;
    if (o.dp_lanes && o.dp_lanes < nr) nr = o.dp_lanes;
    return nr >= 4 ? 4 : nr >= 2 ? 2 : nr;
}

uint8_t max_rate(const DispGf119& s, const DcbOutput& o) {
    const uint8_t r = s.dp.dpcd[kMaxRate];
    return o.dp_bw && o.dp_bw < r ? o.dp_bw : r;
}

} // namespace

// AUX channel of the DCB output, sink present, receiver capabilities and the VBIOS DP info entry.
bool gf119_dp_detect(Gpu& d, const DcbOutput& o) {
    DispGf119& s = D(d);
    CcbEntry ccb;
    s.dp.up = false;
    s.dp.dpcd[kRev] = 0;
    if (o.location != 0 || !ccb_entry(s.bios, o.i2c_index, ccb) || !aux_init(s.dp.aux, d, ccb) || !aux_sink(s.dp.aux))
        return false;
    if (!dpcd_read(s.dp.aux, kRev, s.dp.dpcd, sizeof(s.dp.dpcd)) || !s.dp.dpcd[kRev]) return false;
    return dp_outp_match(s.bios, o.hasht, o.hashm, s.dp.info); // nouveau: the VBIOS data is not optional
}

uint32_t gf119_dp_max_khz(const Gpu& g) {
    const DispGf119& s = *g.disp_gf119;
    const DcbOutput& o = s.outs[static_cast<size_t>(s.outp)];
    // 8b/10b: rate * 27 MHz per lane carries one byte per link symbol clock, 24 bpp
    return uint32_t{max_lanes(s, o)} * max_rate(s, o) * 27000u * 8u / 24u;
}

// nouveau_dp_train: sink to D0, then the widest link at the fastest rate the mode fits, fewer lanes after.
bool gf119_dp_train(Gpu& d, uint32_t sor, uint32_t khz) {
    DispGf119& s = D(d);
    const DcbOutput& o = s.outs[static_cast<size_t>(s.outp)];
    if (!gf119_dp_detect(d, o)) return false;
    uint8_t pwr = 0;
    if (dpcd_read(s.dp.aux, kSetPower, &pwr, 1) && (pwr & 0x7) != 1) {
        pwr = static_cast<uint8_t>((pwr & ~0x7u) | 1);
        (void)dpcd_write(s.dp.aux, kSetPower, &pwr, 1);
    }
    const uint64_t need = uint64_t{khz} * 24u / 8u; // kB/s at 8 bpc
    const uint8_t top = max_rate(s, o);
    for (uint8_t nr = max_lanes(s, o); nr; nr >>= 1) {
        for (uint8_t bw : kRates) {
            if (bw > top || uint64_t{bw} * 27000u * nr < need) continue;
            if (train_link(d, sor, nr, bw)) return s.dp.up = true;
        }
    }
    return false;
}

// DisableLT script of the DP info table for an SOR leaving DisplayPort (nvkm_dp_disable).
void gf119_dp_disable(Gpu& d, const DcbOutput& o, uint32_t sor, uint8_t link) {
    DispGf119& s = D(d);
    DpOutp info;
    if (!dp_outp_match(s.bios, o.hasht, o.hashm, info) || !info.script[4]) return;
    InitArgs a{&o, static_cast<int>(sor), link, -1};
    if (!bios_init_run(d, s.bios, info.script[4], a)) ++s.errors;
    if (s.outp >= 0 && &s.outs[static_cast<size_t>(s.outp)] == &o) s.dp.up = false;
}

// nv50_disp_super_2_2_dp without the active symbol setup (absent on GF119): blanking symbols and watermark.
void gf119_dp_super_2_2(Gpu& d, uint32_t head, uint32_t sor) {
    (void)sor;
    DispGf119& s = D(d);
    const Gf119Head& h = s.head_asy[head];
    const int64_t khz = h.hz / 1000, link = int64_t{s.dp.bw} * 27000, nr = s.dp.nr ? s.dp.nr : 1;
    if (!khz || !link) return;
    constexpr int64_t kSymbol = 100000;
    int64_t hs = (int64_t{h.hblanke} + h.htotal - h.hblanks - 7) * link / khz - 3 * (s.dp.ef ? 1 : 0) - 12 / nr;
    int64_t vs = (int64_t{h.vblanks} - h.vblanke - 25) * link / khz - (36 / nr + 3) - 1;
    hs = hs < 0 ? 0 : hs;
    vs = vs < 0 ? 0 : vs;
    const Mmio& m = d.mmio;
    const uint32_t hoff = head * 0x800;
    m.mask(0x616620 + hoff, 0x0000ffff, static_cast<uint32_t>(hs) & 0xffff);
    m.mask(0x616624 + hoff, 0x00ffffff, static_cast<uint32_t>(vs) & 0xffffff);
    const int64_t data = khz * h.depth / 8 / nr, ratio = data * kSymbol / link;
    const int64_t wm = (kSymbol - ratio) * 64 * ratio / kSymbol / kSymbol + 6; // TU size 64
    m.mask(0x616610 + hoff, 0x0800003f, 0x08000000 | (static_cast<uint32_t>(wm) & 0x3f));
}

} // namespace fb::nv
