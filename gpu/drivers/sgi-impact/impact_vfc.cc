// SGI IMPACT video format generator: the mgras.def board rules (IRIX 6.5.22 VFC) for progressive single-field formats
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Port of the mesa-remeber drm/impact impact_vfc.c (from mgras_vfc.py, MS §4-§9): DIB control words and TRQ schedule,
// DAC PLL, RDRAM banks, the signal timeline and its VC3 line sequence and frame tables.

#include "drivers/sgi-impact/impact.h"

namespace fb::impact {

namespace {

// Event times in 1e-7 pixel units: integral for pixels, 0.1 us and quarter lines
constexpr int64_t kVfcTs = 10000000;
constexpr int64_t vfc_px(int64_t px) { return px * kVfcTs; }
constexpr uint32_t kVfcMaxRun = 0x7f, kVfcMaxTrq = 14;
// VC3 SRAM: line sequences 0..0x37f, frame table 0x380..0x3ff
constexpr uint32_t kVfcLineSeqMax = 0x380, kVfcFrameTabMax = 0x80;
constexpr uint32_t kVfcRefPagesPerSecond = 62060;

enum VfcSig : uint8_t {
    kSigVint, kSigVstat, kSigLeftLkout, kSigVidHdrive, kSigVidVdrive, kSigFrameLock, kSigMcoVsync, kSigLdTopscan,
    kSigDacTrisync, kSigMonHsync, kSigMonVsync, kSigOddfield, kSigEof, kSigVpos, kSigVisLn, kSigHpos, kSigDacCsync,
    kSigUpdateEn, kSigTrq, kSigVblankPp, kSigHblankPp,
};
constexpr uint32_t vfc_bit(uint32_t s) { return 1u << s; }
// mgras.def initial signal states
constexpr uint32_t kVfcInitState = vfc_bit(kSigVint) | vfc_bit(kSigFrameLock) | vfc_bit(kSigLdTopscan) |
                                   vfc_bit(kSigDacTrisync) | vfc_bit(kSigMonHsync) | vfc_bit(kSigMonVsync) |
                                   vfc_bit(kSigOddfield) | vfc_bit(kSigEof) | vfc_bit(kSigVpos) | vfc_bit(kSigVisLn) |
                                   vfc_bit(kSigHpos) | vfc_bit(kSigDacCsync) | vfc_bit(kSigTrq);

struct VfcEv {
    int64_t t;
    uint32_t seq, clk;
    uint8_t sig, lv;
};

struct VfcGen {
    const VfcMode& m;
    VfcOut& o;
    uint32_t H = 0, V = 0, H2 = 0;
    uint64_t f = 0;
    gpu::Vec<VfcEv> ev;
    bool overflow = false;

    VfcGen(const VfcMode& mode, VfcOut& out) : m(mode), o(out) {}
    int64_t us10(int64_t tenths) const { return tenths * static_cast<int64_t>(f); }
    void add(uint32_t sig, uint32_t lv, int64_t t) {
        overflow |= !ev.push(
            VfcEv{t, static_cast<uint32_t>(ev.size()), 0, static_cast<uint8_t>(sig), static_cast<uint8_t>(lv)});
    }
};

int64_t vfc_min(int64_t a, int64_t b) { return a < b ? a : b; }
int64_t vfc_max(int64_t a, int64_t b) { return a > b ? a : b; }
uint32_t vfc_div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// mgras.def:516-713 DIB control words and TRQ schedule
VfcError vfc_dib(VfcGen& g, bool db32) {
    VfcOut& o = g.o;
    const int32_t apl = static_cast<int32_t>(g.m.hactive), tpl = static_cast<int32_t>(g.H);
    const int32_t main_depth = 192 * (db32 ? 2 : 4), olay_depth = 768 * 2, main_low = 192, olay_low = db32 ? 300 : 192;
    const uint32_t c1 = db32 ? 0x3bdd : 0x37bd;
    uint32_t c2 = 0, c3 = 0, ntrq = 0;

    int32_t mod = apl % 768;
    const uint32_t olay_oct = mod / 48 + (mod % 48 ? 1 : 0);
    mod = apl % 192;
    const uint32_t main_oct = mod / 12 + (mod % 12 ? 1 : 0);
    o.dib_ctl[0] = olay_oct | main_oct << 4 | 1 << 8 | uint32_t{db32} << 9;

    const int32_t total = static_cast<int32_t>(vfc_div_up(apl, 192) + vfc_div_up(apl, 768));
    if (total > 31) return VfcError::kGeometry;
    for (int32_t i = total - 1; i >= 0; i--)
        if (c1 >> i & 1) {
            c3 |= 1u << i;
            break;
        }
    for (int32_t i = total - 1; i >= 0; i--)
        if (!(c1 >> i & 1)) {
            c3 |= 1u << i;
            break;
        }
    if (!db32) {
        for (int32_t i = 0, j = 1; i < total - 1; i++, j++)
            if (j == 3 || j == total - 1) {
                c2 |= 1u << i;
                j = 0;
                ntrq++;
            }
    } else {
        for (int32_t i = 0; i < total - 1; i++)
            if (!(c1 >> i & 1) || (c1 >> (i + 1) & 1)) {
                c2 |= 1u << i;
                ntrq++;
            }
    }
    c2 |= 1u << (total - 1);
    ntrq++;

    for (uint32_t& t : o.trq) t = 0;
    uint32_t sr1 = c1, sr2 = c2;
    int32_t nextallowed = apl <= 800 ? 26 : 102, t = 0, main_level = 0, olay_level = 0;
    const int32_t min_xfr = apl <= 800 ? 100 : 175;
    for (uint32_t k = 0; k < ntrq; k++) {
        int32_t main_add = 0, olay_add = 0;
        bool done;
        do {
            if (sr1 & 1)
                main_add += 192;
            else
                olay_add += 768;
            done = sr2 & 1;
            sr1 >>= 1;
            sr2 >>= 1;
        } while (!done);

        while (t < tpl) {
            if ((main_level < main_low || olay_level < olay_low) && k) return VfcError::kTiming; // no TRQ solution
            if (t >= tpl - apl) main_level--, olay_level--;
            if (main_depth - main_level >= main_add && olay_depth - olay_level >= olay_add && t >= nextallowed) {
                main_level += main_add;
                olay_level += olay_add;
                nextallowed = t + min_xfr;
                if (k >= kVfcMaxTrq) return VfcError::kTiming;
                o.trq[k] = static_cast<uint32_t>(t++);
                break;
            }
            t++;
        }
    }
    o.dib_ctl[1] = c1;
    o.dib_ctl[2] = c2;
    o.dib_ctl[3] = c3;
    o.ntrq = ntrq;
    return VfcError::kNone;
}

// mgras.def:757-850 PLL search, exact rational form of the float search
VfcError vfc_pll(VfcGen& g) {
    constexpr uint64_t kOsc = 16500000;
    const uint64_t target = g.f;
    uint64_t best_e = 200000000, best_d = 1, best_num = 0;
    bool found = false;

    if (target > 160000000 || target < 12000000) return VfcError::kTiming;
    for (uint32_t rs = 0; rs < 2; rs++)
        for (uint32_t r = 2; r < 16; r++)
            for (uint32_t v = 2; v < 16; v++)
                for (uint32_t ps = 0; ps < 4; ps++)
                    for (uint32_t vs = 0; vs < 2; vs++)
                        for (uint32_t s = 0; s < 4; s++) {
                            const uint64_t num = kOsc * (vs + 1) * (4 * (v + 2) + s), dvco = (rs + 1) * (r + 2);
                            const uint64_t den = dvco << ps, tn = target * den, e = num > tn ? num - tn : tn - num;
                            if (e * best_d < best_e * den && num > 120000000ull * dvco && num < 260000000ull * dvco) {
                                best_e = e, best_d = den, best_num = num;
                                g.o.pll[0] = static_cast<uint8_t>(r);
                                g.o.pll[1] = static_cast<uint8_t>(v);
                                g.o.pll[2] = static_cast<uint8_t>(s * 64 + ps * 16 + (1 - vs) * 4 + rs * 2 + 1);
                                found = true;
                            }
                        }
    if (!found) return VfcError::kTiming;
    g.o.achieved_hz = static_cast<uint32_t>(best_num / best_d);
    // (hactive - 102) / f must exceed 1 us between the first TRQ and the line start
    if (uint64_t{g.m.hactive - 102} * best_d * 1000000ull <= best_num) return VfcError::kTiming;
    return VfcError::kNone;
}

int32_t vfc_take(int32_t down, int32_t x36, int32_t x9, int32_t yt) {
    down -= x36 * yt;
    return down < x36 * yt + x9 * yt ? 0 : down;
}

// mgras.def:959-1088 RDRAM banks (no stereo)
VfcError vfc_drb(VfcGen& g, bool db32, bool zbuf) {
    VfcOut& o = g.o;
    const int32_t apl = static_cast<int32_t>(g.m.hactive), rss = static_cast<int32_t>(g.m.rss);
    const int32_t x9 = static_cast<int32_t>(vfc_div_up(apl, 768)), x36 = static_cast<int32_t>(vfc_div_up(apl, 192));
    const int32_t yt = (static_cast<int32_t>(vfc_div_up(g.m.vactive, 16)) + rss - 1) / rss, len = x36 * yt;
    int32_t down = 0x400, up = 0, cd = 0, idx = 0;

    o.drb_size = static_cast<uint32_t>(x9 | x36 << 2 | (rss == 1 ? 0 : 1) << 6 | (rss == 1 ? 3 : 2) << 8);
    for (uint32_t& b : o.banks) b = 0;
    if (db32) {
        down = vfc_take(down, x36, x9, yt);
        cd = down;
    }
    down = vfc_take(down, x36, x9, yt);
    int32_t ab = down;
    if (!db32) cd = ab;
    if (!ab) ab = cd, cd = 0;
    if (db32) o.banks[idx++] = static_cast<uint32_t>(cd);
    o.banks[idx++] = static_cast<uint32_t>(ab);
    const int32_t pab = ab, pcd = cd;
    o.drb_main = static_cast<uint32_t>(ab | cd << 10);
    if (!down) up = len;
    if (!zbuf && ab && cd) {
        o.banks[idx++] = static_cast<uint32_t>(up);
        up += len;
    }
    if (zbuf) {
        o.banks[idx++] = static_cast<uint32_t>(up);
        up += len;
    }
    ab = up;
    up += x9 * yt;
    cd = ab;
    const int32_t olay = ab;
    if (cd > 0x200 - len) cd = 0x200 - len;
    o.drb_overlay = static_cast<uint32_t>(ab | cd << 10);
    o.dib_pointer = static_cast<uint32_t>(pab | pcd << 10 | olay << 20);
    while (idx < 6 && up + len <= down) {
        o.banks[idx++] = static_cast<uint32_t>(up);
        up += len;
    }
    o.total_banks = static_cast<uint32_t>(idx);
    o.visible_banks = db32 ? 2 : 1;

    // ours: the rules do not check that the buffers fit the 0x400 tiles
    if (olay + x9 * yt > 0x400) return VfcError::kLayout;
    for (int32_t i = 0; i < idx; i++) {
        const int32_t b = static_cast<int32_t>(o.banks[i]);
        if (b + len > 0x400 || (b < olay + x9 * yt && olay < b + len)) return VfcError::kLayout;
        for (int32_t j = 0; j < i; j++) {
            const int32_t c = static_cast<int32_t>(o.banks[j]);
            if (b < c + len && c < b + len) return VfcError::kLayout;
        }
    }
    return VfcError::kNone;
}

void vfc_rules(VfcGen& g) {
    const VfcMode& m = g.m;
    const int64_t H = g.H, V = g.V, VH = V * H;
    const int64_t hs = m.hsync, hbp = m.hbp, hfp = m.hfp, ha = m.hactive;
    const int64_t vs_b = 0, vs_e = m.vsync * H, vbp_b = vs_e, vbp_e = vs_e + m.vbp * H;
    const int64_t fa_b = vbp_e, fa_e = fa_b + m.vactive * H, vfp_b = fa_e;
    const int64_t d = m.rss == 2 ? 54 : 48;
    const uint32_t hl = m.hsync_pos ? 1 : 0, vl = m.vsync_pos ? 1 : 0;

    g.add(kSigVint, 0, vfc_px(fa_e) - g.us10(3));
    g.add(kSigVint, 1, vfc_px(fa_e));
    if (vfp_b < VH) g.add(kSigVstat, 0, vfc_px(vfp_b));
    if (vbp_b < VH) g.add(kSigVstat, 1, vfc_px(vbp_e));
    for (int64_t k = 0; k < V; k++) {
        g.add(kSigHblankPp, 0, vfc_px((k + 1) * H - hfp));
        g.add(kSigHblankPp, 1, vfc_px(k * H + hs + hbp));
    }
    g.add(kSigVblankPp, 1, vfc_px(fa_b));
    g.add(kSigVblankPp, 0, vfc_px(fa_e));
    g.add(kSigLdTopscan, 0, vfc_px(fa_b) - g.us10(20));
    g.add(kSigLdTopscan, 1, vfc_px(fa_b) - g.us10(10));
    g.add(kSigLeftLkout, 1, vfc_px(fa_b + H));
    g.add(kSigLeftLkout, 0, vfc_px(fa_e - H));
    // UPDATE_EN_N: front porches, then back porches starting in [fa_b, fa_e]
    const int64_t first = vfc_max(fa_b / H - 1, 0);
    for (int64_t k = first; k < V; k++) {
        const int64_t b = k * H + hs + hbp + ha;
        if (b > fa_e) break;
        if (b >= fa_b) g.add(kSigUpdateEn, 0, vfc_px(b + 50));
    }
    for (int64_t k = first; k < V; k++) {
        const int64_t b = k * H + hs;
        if (b > fa_e) break;
        if (b >= fa_b) g.add(kSigUpdateEn, 1, vfc_px(b + hbp - 50));
    }
    // DAC_CSYNC: format sync edges, vertical sync lines, back porch
    for (int64_t k = 0, level = 1; k < V; k++) {
        const bool invs = vs_b <= k * H && k * H < vs_e;
        if (level) {
            g.add(kSigDacCsync, 0, vfc_px(k * H + 12));
            level = 0;
        }
        if (!invs) {
            g.add(kSigDacCsync, 1, vfc_px(k * H + hs + 12));
            level = 1;
        }
    }
    for (int64_t k = 0; k <= vfc_min(m.vsync, V - 1); k++) g.add(kSigDacCsync, 0, vfc_px(k * H + 12));
    if (vbp_b < VH) {
        g.add(kSigDacCsync, 1, vfc_px(vbp_b - hfp + 12));
        g.add(kSigDacCsync, 0, vfc_px(vbp_b + 12));
    }
    // VID_HDRIVE_N, VID_VDRIVE_N (no video option)
    for (int64_t k = 0; k < V; k++) {
        g.add(kSigVidHdrive, 0, vfc_px((k + 1) * H - hfp + 28));
        g.add(kSigVidHdrive, 1, vfc_px(k * H + hs + hbp - 72));
    }
    g.add(kSigVidVdrive, 0, vfc_px(vs_b + 28 - hfp));
    g.add(kSigVidVdrive, 1, vfc_px(vs_e - 72 - hfp));
    // MON_HSYNC_N / MON_VSYNC_N with the sync pipeline delay
    for (int64_t k = 0; k < V; k++) {
        g.add(kSigMonHsync, hl, vfc_px(k * H + d));
        g.add(kSigMonHsync, !hl, vfc_px(k * H + hs + d));
    }
    g.add(kSigMonVsync, vl, vfc_px(vs_b + d));
    g.add(kSigMonVsync, !vl, vfc_px(vs_e + d));
    for (int64_t k = 0; k < V; k++) {
        const int64_t frac = k == V - 2 ? vfc_px(H) / 4 : vfc_px(H) / 2;
        g.add(kSigMcoVsync, 1, vfc_px(k * H));
        g.add(kSigMcoVsync, 0, vfc_px((k + 1) * H) - frac);
    }
    g.add(kSigVpos, 0, vfc_px(fa_b - 32 * H));
    g.add(kSigVpos, 1, vfc_px(fa_b - 31 * H));
    g.add(kSigEof, 0, vfc_px(0));
    g.add(kSigEof, 1, vfc_px(H));
    const int64_t start = fa_b - 31 * H;
    for (int64_t k = 0; k < V; k++) {
        const int64_t b = k * H;
        if (start <= b && b <= fa_e) {
            g.add(kSigHpos, 0, vfc_px(b + hs + hbp - 40));
            g.add(kSigHpos, 1, vfc_px(b + ha + hs + hbp));
        }
    }
    // VIS_LN_VC_N over the lines overlapping Field Active
    for (int64_t k = fa_b / H; k <= vfc_min(fa_e / H, V - 1); k++) {
        g.add(kSigVisLn, 0, vfc_px(k * H + hs + hbp - 2));
        g.add(kSigVisLn, 1, vfc_px((k + 1) * H - hfp - 2));
    }
    g.add(kSigFrameLock, 0, vfc_px(vs_b) - vfc_px(3 * H) / 4);
    g.add(kSigFrameLock, 1, vfc_px(vs_b) - vfc_px(3 * H) / 4 + g.us10(20));
    // TRQ_N per active line
    for (int64_t k = first; k < V; k++) {
        const int64_t b = k * H + hs + hbp;
        if (b > fa_e) break;
        if (b < fa_b) continue;
        for (uint32_t i = 0; i < g.o.ntrq; i++) {
            const int64_t e = b + g.o.trq[i] - hfp - hbp - hs;
            g.add(kSigTrq, 0, vfc_px(e));
            g.add(kSigTrq, 1, vfc_px(e) + g.us10(2));
        }
    }
}

bool vfc_ev_less(const VfcEv& x, const VfcEv& y) {
    if (x.clk != y.clk) return x.clk < y.clk;
    if (x.t != y.t) return x.t < y.t;
    return x.seq < y.seq;
}

void vfc_sift(VfcEv* a, size_t i, size_t n) {
    for (size_t c; (c = 2 * i + 1) < n; i = c) {
        if (c + 1 < n && vfc_ev_less(a[c], a[c + 1])) c++;
        if (!vfc_ev_less(a[i], a[c])) break;
        const VfcEv t = a[i];
        a[i] = a[c], a[c] = t;
    }
}

void vfc_heap_sort(gpu::Vec<VfcEv>& v) {
    VfcEv* a = v.data();
    const size_t n = v.size();
    for (size_t i = n / 2; i-- > 0;) vfc_sift(a, i, n);
    for (size_t e = n; e-- > 1;) {
        const VfcEv t = a[0];
        a[0] = a[e], a[e] = t;
        vfc_sift(a, 0, e);
    }
}

struct VfcLineType {
    uint32_t off, n;
};

// Signal events -> deduplicated VC3 line sequences + frame table (MS §4.3)
VfcError vfc_tables(VfcGen& g) {
    VfcOut& o = g.o;
    const uint32_t H2 = g.H2, nclk = g.V * H2;
    const int64_t frame = vfc_px(int64_t{g.V} * g.H);
    uint32_t state = kVfcInitState, prev = ~0u, ei = 0;

    for (VfcEv& e : g.ev) {
        int64_t t = e.t % frame;
        if (t < 0) t += frame;
        e.t = t;
        e.clk = static_cast<uint32_t>((t + kVfcTs) / (2 * kVfcTs)) % nclk;
    }
    vfc_heap_sort(g.ev);

    // per line at most one point per clock plus the start point
    gpu::Vec<uint32_t> pc, pst;
    gpu::Vec<uint8_t> pbc;
    gpu::Vec<uint16_t> cur;
    gpu::Vec<VfcLineType> types;
    if (!pc.reserve(H2 + 1) || !pst.reserve(H2 + 1) || !pbc.reserve(H2 + 1) || !cur.reserve(2 * (H2 + 1)) ||
        !o.lineseq.reserve(kVfcLineSeqMax) || !o.frametab.reserve(kVfcFrameTabMax))
        return VfcError::kNoMemory;
    o.lineseq.clear();
    o.frametab.clear();

    for (uint32_t k = 0; k < g.V; k++) {
        const uint32_t c0 = k * H2, start = state;
        pc.clear(), pst.clear(), pbc.clear(), cur.clear();
        (void)pc.push(0), (void)pst.push(start), (void)pbc.push(1);
        while (ei < g.ev.size() && g.ev[ei].clk < c0 + H2) {
            const uint32_t c = g.ev[ei].clk;
            bool bc = false;
            for (; ei < g.ev.size() && g.ev[ei].clk == c; ei++) {
                state = (state & ~vfc_bit(g.ev[ei].sig)) | uint32_t{g.ev[ei].lv} << g.ev[ei].sig;
                bc |= g.ev[ei].sig < 14;
            }
            // a point at clock 0 replaces the line's start point
            if (c == c0) {
                pst[0] = state;
                continue;
            }
            (void)pc.push(c - c0), (void)pst.push(state), (void)pbc.push(bc);
        }

        uint32_t last = 0;
        bool lastbc = false;
        for (uint32_t i = 0; i < pc.size(); i++) {
            const uint32_t end = i + 1 < pc.size() ? pc[i + 1] : H2;
            uint32_t n = end - pc[i];
            const uint16_t a = static_cast<uint16_t>(pst[i] >> 14 & 0x7f);
            const uint16_t bcw = static_cast<uint16_t>((pst[i] >> 7 & 0x7f) << 8 | 0x80 | (pst[i] & 0x7f));
            for (bool firstrun = true; n > 0; firstrun = false) {
                const uint32_t dlen = n < kVfcMaxRun ? n : kVfcMaxRun;
                const bool withbc = pbc[i] && firstrun;
                last = static_cast<uint32_t>(cur.size());
                lastbc = withbc;
                (void)cur.push(static_cast<uint16_t>(dlen << 8 | (withbc ? 0 : 0x80) | a));
                if (withbc) (void)cur.push(static_cast<uint16_t>(0x80 | (bcw & 0x7fff)));
                n -= dlen;
            }
        }
        if (cur.failed()) return VfcError::kNoMemory;
        // end-of-line flag on the last entry's words
        cur[last] |= 0x8000;
        if (lastbc) cur[last + 1] |= 0x8000;

        const uint32_t ncur = static_cast<uint32_t>(cur.size());
        uint32_t j = 0;
        for (; j < types.size(); j++) {
            if (types[j].n != ncur) continue;
            uint32_t w = 0;
            while (w < ncur && o.lineseq[types[j].off + w] == cur[w]) w++;
            if (w == ncur) break;
        }
        if (j == types.size()) {
            const uint32_t off = static_cast<uint32_t>(o.lineseq.size());
            if (off + ncur + 1 > kVfcLineSeqMax) return VfcError::kTables;
            if (!types.push(VfcLineType{off, ncur}) || !o.lineseq.append(cur.data(), ncur) ||
                !o.lineseq.push(static_cast<uint16_t>(off)))
                return VfcError::kNoMemory;
        }
        if (j == prev) {
            o.frametab[o.frametab.size() - 1]++;
        } else {
            if (o.frametab.size() + 4 > kVfcFrameTabMax) return VfcError::kTables;
            (void)o.frametab.push(static_cast<uint16_t>(types[j].off));
            (void)o.frametab.push(1);
            prev = j;
        }
    }
    (void)o.frametab.push(0);
    (void)o.frametab.push(0);
    return VfcError::kNone;
}

} // namespace

bool vfc_compile(const VfcMode& m, VfcOut& o, bool tables, VfcError* why) {
    VfcError e = VfcError::kNone;
    VfcGen g{m, o};
    g.H = m.hactive + m.hfp + m.hsync + m.hbp;
    g.V = m.vactive + m.vfp + m.vsync + m.vbp;
    g.H2 = g.H / 2;
    g.f = m.pixclk;
    if ((g.H & 1) || ((g.H - m.hactive) % 8) || (m.hactive % 8) || m.hactive < 128 || m.vactive < 64 || !m.vsync ||
        m.rss < 1 || m.rss > 2 || g.H > 0xffff || g.V > 0xffff)
        e = VfcError::kGeometry;
    if (e == VfcError::kNone) e = vfc_pll(g);
    if (e == VfcError::kNone) e = vfc_dib(g, m.db32);
    if (e == VfcError::kNone) e = vfc_drb(g, m.db32, m.zbuf);
    if (e == VfcError::kNone) {
        o.htotal = g.H;
        o.vtotal = g.V;
    }
    if (e == VfcError::kNone && tables) {
        if (!g.ev.reserve(size_t{g.V} * (20 + 2 * kVfcMaxTrq) + 64)) e = VfcError::kNoMemory;
        if (e == VfcError::kNone) vfc_rules(g);
        if (e == VfcError::kNone) e = g.overflow ? VfcError::kNoMemory : vfc_tables(g);
    }
    if (e == VfcError::kNone && tables) {
        o.flag = uint32_t{m.zbuf} << 16 | uint32_t{m.db32} << 17;
        o.dib_topscan = m.vactive - 1;
        o.dib_skip = 0x7ff | 0x7ff << 11;
        const uint32_t lps = static_cast<uint32_t>(m.pixclk / g.H);
        if (lps > kVfcRefPagesPerSecond) {
            o.ref_ctl = 1 | 0x3ff << 11 | (lps / kVfcRefPagesPerSecond) << 21 | 1 << 24;
        } else {
            const uint32_t q = kVfcRefPagesPerSecond / lps;
            o.ref_ctl = 1 | 0x3ff << 11 | 1 << 21 | (q * lps == kVfcRefPagesPerSecond ? q : q + 1) << 24;
        }
    }
    if (why) *why = e;
    return e == VfcError::kNone;
}

} // namespace fb::impact
