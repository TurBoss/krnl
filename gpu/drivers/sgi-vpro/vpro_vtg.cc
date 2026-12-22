// SGI VPro (Odyssey) video format generator: VPro_Board.def waveforms, VTG1 table codec, PLLs, genlock words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The vendor video format compiler and odyssey.so rules (modesetting reference sections 3, 5-7, 9; port of
// tools/irixemu/odsy_vfc.py via the Linux odyssey_vtg.c). Integer and rational arithmetic only.

#include "drivers/sgi-vpro/vpro_vtg.h"

namespace fb::vpro {

namespace {

// VPro_Board.def channels: C0..C6, B7..B13, A14..A20
enum : uint32_t {
    MON_HCSYNC, MON_VSYNC, XTK_KSYNC, STEREO, DAC_CSYNC_N, DAC_CBLANK_N,
    OPT_HDRIVE, OPT_VDRIVE, GEN_PDEN, LOC_HSYNC, CURS_HPOS, CURS_VPOS,
    DMA_RESET_N, HIF_H_UPDATE_EN, VINT, SWP_RDY_LCK, END_OF_LINE,
    HIF_V_UPDATE_EN, XMP_CBLANK_N, END_OF_FIELD, REQUEST_SRC,
};

constexpr uint32_t kInitHigh = 1u << STEREO | 1u << DAC_CSYNC_N | 1u << LOC_HSYNC | 1u << HIF_H_UPDATE_EN |
                               1u << HIF_V_UPDATE_EN | 1u << END_OF_FIELD;
constexpr uint32_t kMaxDur = 127;

struct GField {
    uint32_t l0, vs, vbp, vact, vfp; // first line of the field, its sections
    VsyncStyle style;
    uint32_t eye;
};

// Field lines [l0, fend), active lines [fact0, fact1)
uint32_t fact0(const GField& f) { return f.l0 + f.vs + f.vbp; }
uint32_t fact1(const GField& f) { return fact0(f) + f.vact; }
uint32_t fend(const GField& f) { return fact1(f) + f.vfp; }

struct Gen {
    const Timing* t;
    gpu::Vec<GField> f;
    uint32_t nf, vs0; // fields, VSyncLines (field 0)
    uint32_t tp, tl, F;
    gpu::Vec<uint64_t> ev; // time << 33 | channel << 28 | seq << 1 | level
    uint32_t seq;
};

// Heap sort; the keys are unique (sequence number or line), so any correct sort gives the vendor order
void sort_u64(uint64_t* a, uint32_t n) {
    auto sift = [a](uint32_t i, uint32_t end) {
        for (uint32_t c; (c = 2 * i + 1) < end; i = c) {
            if (c + 1 < end && a[c + 1] > a[c]) c++;
            if (a[i] >= a[c]) return;
            const uint64_t x = a[i];
            a[i] = a[c], a[c] = x;
        }
    };
    for (uint32_t i = n / 2; i-- > 0;) sift(i, n);
    for (uint32_t e = n; e > 1; e--) {
        const uint64_t x = a[0];
        a[0] = a[e - 1], a[e - 1] = x;
        sift(0, e - 1);
    }
}

int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    if (q * b != a && a < 0) q--;
    return q;
}

uint32_t frame_mod(const Gen& g, int64_t t) {
    t -= floor_div(t, g.F) * g.F;
    return static_cast<uint32_t>(t);
}

// Event at t4 quarter pixel clocks, resolved rounding half up (floor(t + 0.5))
bool ev_add(Gen& g, uint32_t ch, int64_t t4, uint32_t level) {
    const uint32_t t = frame_mod(g, floor_div(t4 + 2, 4));
    return g.ev.push(uint64_t(t) << 33 | uint64_t(ch) << 28 | uint64_t(g.seq++) << 1 | level);
}

// Resolved time of an event, as ev_add stores it
uint64_t ev_key(Gen& g, int64_t t4, uint32_t level) {
    return uint64_t(frame_mod(g, floor_div(t4 + 2, 4))) << 33 | uint64_t(g.seq++) << 1 | level;
}

struct Pulse {
    uint32_t p0, p1;
};

// odsy_vfc.pulses() of the resolved GEN_PDEN events (init level 0, insertion order kept)
uint32_t pden_pulses(const Gen& g, uint64_t* pe, uint32_t ne, Pulse* out) {
    uint32_t n = 0, rise = 0, lvl = 0;
    bool have = false;

    sort_u64(pe, ne);
    for (uint32_t i = 0; i < ne; i++) {
        const uint32_t t = static_cast<uint32_t>(pe[i] >> 33), v = pe[i] & 1;
        if (v && !lvl) {
            rise = t;
            have = true;
        }
        if (!v && lvl && have) out[n++] = {rise, t};
        lvl = v;
    }
    if (lvl && have) out[n++] = {rise, g.F};
    return n;
}

int loc_hsync(Gen& g, const Pulse& p) {
    const uint32_t tp = g.tp, tl = g.tl;
    gpu::Vec<uint64_t> keys;

    if (!keys.reserve(tl)) return kVtgNoMem;
    for (uint32_t l = 0; l < tl; l++) {
        const uint32_t a = l * tp, b = a + tp;
        const bool ov = p.p1 > p.p0 ? (a < p.p1 && b > p.p0) : (b > p.p0 || a < p.p1);
        if (ov) keys.push(uint64_t(frame_mod(g, int64_t(b) - p.p0)) << 24 | l);
    }
    const uint32_t n = static_cast<uint32_t>(keys.size());
    sort_u64(keys.data(), n);
    const uint32_t end = tl > g.vs0 ? tl - g.vs0 : 0;
    for (uint32_t i = 1; i < n && i < end; i++) {
        const int64_t t0 = int64_t(keys[i] & 0xffffff) * tp;
        if (!ev_add(g, LOC_HSYNC, 4 * (t0 + 10), 0) || !ev_add(g, LOC_HSYNC, 4 * (t0 + g.t->hs + 10), 1))
            return kVtgNoMem;
    }
    return 0;
}

// VPro_Board.def board_hardware rules for option None (odsy_vfc.waveforms): single field formats, and multi-field
// formats with FieldColor 7 and no line offset/skip (the stereo presets); times in quarter pixel clocks.
int waveforms(Gen& g) {
    const Timing& t = *g.t;
    const uint32_t tp = g.tp, tl = g.tl, act = t.hact, nf = g.nf, a = t.hs + t.hbp;
    const uint32_t non64 = (64 - act % 64) % 64, npk = (act + 127) / 128;
    const uint32_t dmaoff = tp > 800 ? tp / 2 : 400;
    gpu::Vec<uint64_t> pe;
    gpu::Vec<Pulse> p;
    bool ok = true;

    if (!pe.resize(2 * nf) || !p.resize(2 * nf + 1)) return kVtgNoMem;
    auto E = [&g, &ok](uint32_t ch, int64_t t4, uint32_t v) { ok = ev_add(g, ch, t4, v) && ok; };
    auto fl0 = [&g](uint32_t fi) { return int64_t(g.f[fi].l0); };

    for (uint32_t l = 0; l < tl; l++) {
        const int64_t t0 = int64_t(l) * tp;
        E(MON_HCSYNC, 4 * t0, 1);
        E(MON_HCSYNC, 4 * (t0 + t.hs), 0);
    }
    for (uint32_t fi = 0; fi < nf; fi++) {
        E(MON_VSYNC, 4 * fl0(fi) * tp, 1);
        E(MON_VSYNC, 4 * (fl0(fi) + g.f[fi].vs) * tp, 0);
    }
    if (nf == 2) {
        // per field, 0.25 line before the end of its last line (FieldLineOffset 0)
        for (uint32_t fi = 0; fi < nf; fi++)
            for (uint32_t l = g.f[fi].l0; l < fend(g.f[fi]); l++) {
                const int64_t t0 = int64_t(l) * tp;
                E(XTK_KSYNC, 4 * t0, 1);
                E(XTK_KSYNC, 4 * (t0 + tp) - (l + 1 == fend(g.f[fi]) ? tp : 2 * tp), 0);
            }
    } else {
        for (uint32_t l = 0; l < tl; l++) {
            const int64_t t0 = int64_t(l) * tp;
            E(XTK_KSYNC, 4 * t0, 1);
            // 0.25 line before the end on the second to last line, else 0.5
            E(XTK_KSYNC, 4 * (t0 + tp) - (l + 1 == tl - 1 ? tp : 2 * tp), 0);
        }
    }
    for (uint32_t fi = 0; fi < nf; fi++) {
        if (g.f[fi].eye == kEyeLeft) E(STEREO, 4 * fl0(fi) * tp, 0);
        if (g.f[fi].eye == kEyeRight) E(STEREO, 4 * fl0(fi) * tp, 1);
    }
    for (uint32_t fi = 0; fi < nf; fi++) {
        const GField& f = g.f[fi];
        for (uint32_t l = f.l0; l < fend(f); l++) {
            const int64_t t0 = int64_t(l) * tp;
            const uint32_t j = l - f.l0;
            if (j >= f.vs) {
                E(DAC_CSYNC_N, 4 * t0, 0);
                E(DAC_CSYNC_N, 4 * (t0 + t.hs), 1);
            } else if (f.style == VsyncStyle::Serrated) {
                E(DAC_CSYNC_N, 4 * t0, 0);
                E(DAC_CSYNC_N, 4 * (t0 + tp - t.hs), 1);
            } else {
                if (j == 0) E(DAC_CSYNC_N, 4 * t0, 0);
                if (f.style == VsyncStyle::BlockSer && j == f.vs - 1) E(DAC_CSYNC_N, 4 * (t0 + tp - t.hs), 1);
            }
        }
    }
    for (uint32_t fi = 0; fi < nf; fi++)
        for (uint32_t l = fact0(g.f[fi]); l < fact1(g.f[fi]); l++) {
            const int64_t b = int64_t(l) * tp + a;
            E(DAC_CBLANK_N, 4 * b, 1);
            E(DAC_CBLANK_N, 4 * (b + act), 0);
        }
    for (uint32_t l = 0; l < tl; l++) {
        const int64_t t0 = int64_t(l) * tp;
        E(OPT_HDRIVE, 4 * t0, 1);
        E(OPT_HDRIVE, 4 * (t0 + t.hs), 0);
    }
    for (uint32_t fi = 0; fi < nf; fi++) {
        E(OPT_VDRIVE, 4 * fl0(fi) * tp, 1);
        E(OPT_VDRIVE, 4 * (fl0(fi) + g.f[fi].vs) * tp, 0);
    }
    // end of user blank: dropped past the end of the field's active section
    for (uint32_t fi = 0; fi < nf; fi++) {
        const int64_t fa1 = int64_t(fact1(g.f[fi])) * tp;
        for (uint32_t l = fact0(g.f[fi]); l < fact1(g.f[fi]); l++) {
            const int64_t e = int64_t(l) * tp + a + act;
            if (e + 4 + non64 < fa1) E(END_OF_LINE, 4 * (e + 4 + non64), 1);
            if (e + 8 + non64 < fa1) E(END_OF_LINE, 4 * (e + 8 + non64), 0);
        }
    }
    for (uint32_t fi = 0; fi < nf; fi++) {
        const int64_t t1 = (fl0(fi) + 1) * tp;
        E(END_OF_LINE, 4 * (t1 + 4) + 2 * tp, 1);
        E(END_OF_LINE, 4 * (t1 + 8) + 2 * tp, 0);
    }
    // GEN_PDEN low from vsync start - 1.5 lines to vsync end + 1.5 lines, per field
    uint32_t ne = 0;
    for (uint32_t fi = 0; fi < nf; fi++) {
        const int64_t b = 4 * fl0(fi) * tp - 6 * int64_t(tp);
        const int64_t e = 4 * (fl0(fi) + g.f[fi].vs) * tp + 6 * int64_t(tp);
        pe[ne++] = ev_key(g, b, 0);
        E(GEN_PDEN, b, 0);
        pe[ne++] = ev_key(g, e, 1);
        E(GEN_PDEN, e, 1);
    }
    if (!ok) return kVtgNoMem;
    const uint32_t np = pden_pulses(g, pe.data(), ne, p.data());
    for (uint32_t i = 0; i < np; i++)
        if (const int ret = loc_hsync(g, p[i])) return ret;
    for (uint32_t fi = 0; fi < nf; fi++)
        for (uint32_t l = fact0(g.f[fi]); l < fact1(g.f[fi]); l++) {
            const int64_t b = int64_t(l) * tp + a;
            E(CURS_HPOS, 4 * (b - 3), 1);
            E(CURS_HPOS, 4 * (b + act - 3), 0);
        }
    // every line starting within [first active, end of active], the next one included
    for (uint32_t fi = 0; fi < nf; fi++)
        for (uint32_t l = fact0(g.f[fi]); l <= fact1(g.f[fi]) && l < tl; l++) {
            const int64_t b = int64_t(l) * tp + a;
            E(CURS_VPOS, 4 * (b - 8), 1);
            E(CURS_VPOS, 4 * (b - 4), 0);
        }
    // multi-field formats reset per field, from the field start
    for (uint32_t fi = 0; fi < nf; fi++) {
        if (nf > 1) E(DMA_RESET_N, 4 * fl0(fi) * tp, 0);
        E(DMA_RESET_N, 4 * (int64_t(fact0(g.f[fi])) * tp - dmaoff), 1);
        if (nf == 1) break;
    }
    for (uint32_t fi = 0; fi < nf; fi++)
        for (uint32_t l = fact0(g.f[fi]); l < fact1(g.f[fi]); l++) {
            const int64_t b = int64_t(l) * tp + a;
            E(HIF_H_UPDATE_EN, 4 * (b - 46), 0);
            E(HIF_H_UPDATE_EN, 4 * (b + act - 16), 1);
        }
    E(VINT, 4 * int64_t(tp), 1);
    E(VINT, 8 * int64_t(tp), 0);
    E(SWP_RDY_LCK, 0, 1);
    E(SWP_RDY_LCK, 12 * int64_t(tp), 0);
    for (uint32_t fi = 0; fi < nf; fi++) {
        E(HIF_V_UPDATE_EN, 4 * int64_t(fact0(g.f[fi])) * tp, 0);
        E(HIF_V_UPDATE_EN, 4 * int64_t(fact1(g.f[fi])) * tp, 1);
    }
    for (uint32_t fi = 0; fi < nf; fi++)
        for (uint32_t l = fact0(g.f[fi]); l < fact1(g.f[fi]); l++) {
            const int64_t b = int64_t(l) * tp + a;
            E(XMP_CBLANK_N, 4 * (b - 26), 1);
            E(XMP_CBLANK_N, 4 * (b + act - 26 + non64), 0);
        }
    for (uint32_t fi = 0; fi < nf; fi++) {
        E(END_OF_FIELD, 4 * fl0(fi) * tp, 0);
        E(END_OF_FIELD, 4 * fl0(fi) * tp + 7 * int64_t(tp), 1);
    }
    for (uint32_t fi = 0; fi < nf; fi++)
        for (uint32_t l = fact0(g.f[fi]); l < fact1(g.f[fi]); l++) {
            const int64_t b = int64_t(l) * tp + a;
            for (uint32_t i = 0; i < npk; i++) {
                E(REQUEST_SRC, 4 * (b + 128 * i - 98), 1);
                E(REQUEST_SRC, 4 * (b + 128 * i + 64 - 98), 0);
            }
        }
    return ok ? 0 : kVtgNoMem;
}

struct Chg {
    uint32_t t, s;
};

// Per line changes, offsets within the line; start has tl + 1 indices into c
struct Lines {
    gpu::Vec<Chg> c;
    gpu::Vec<uint32_t> start;
};

uint32_t apply_ev(uint32_t state, uint64_t ev) {
    const uint32_t ch = (ev >> 28) & 0x1f;
    return (state & ~(1u << ch)) | uint32_t(ev & 1) << ch;
}

bool line_eq(const Lines& L, uint32_t a, uint32_t b) {
    const uint32_t na = L.start[a + 1] - L.start[a], nb = L.start[b + 1] - L.start[b];
    if (na != nb) return false;
    for (uint32_t i = 0; i < na; i++) {
        const Chg& x = L.c[L.start[a] + i];
        const Chg& y = L.c[L.start[b] + i];
        if (x.t != y.t || x.s != y.s) return false;
    }
    return true;
}

bool push16(gpu::Vec<uint16_t>& v, uint32_t w) {
    return v.push(static_cast<uint16_t>(w));
}

// odsy_vfc.encode_line(): one line block without pad and address
int encode_line(Vtg& v, const Chg* c, uint32_t n, uint32_t length) {
    uint32_t prev_bc = ~0u;

    for (uint32_t k = 0; k < n; k++) {
        const uint32_t end = k + 1 < n ? c[k + 1].t : length;
        if (end <= c[k].t) return kVtgInvalid;
        const uint32_t d = end - c[k].t, bc = c[k].s & 0x3fff;
        const uint32_t nch = d / kMaxDur + (d % kMaxDur ? 1 : 0);
        for (uint32_t j = 0; j < nch; j++) {
            const uint32_t dur = j < d / kMaxDur ? kMaxDur : d % kMaxDur;
            const uint32_t last = k + 1 == n && j + 1 == nch;
            const uint32_t cw = j == 0 && bc != prev_bc;
            if (v.line.size() + 1 + cw > kVtgLineHw) return kVtgTooBig;
            if (!push16(v.line, last << 15 | dur << 8 | !cw << 7 | ((c[k].s >> 14) & 0x7f))) return kVtgNoMem;
            if (cw && !push16(v.line, last << 15 | ((bc >> 7) & 0x7f) << 8 | 0x80 | (bc & 0x7f))) return kVtgNoMem;
        }
        prev_bc = bc;
    }
    return 0;
}

int tables(Gen& g, Vtg& v) {
    const uint32_t tp = g.tp, tl = g.tl, n = static_cast<uint32_t>(g.ev.size());
    const uint64_t* ev = g.ev.data();
    gpu::Vec<Chg> chg;
    Lines L;
    gpu::Vec<uint32_t> run_line, run_cnt, blk_line, blk_addr;
    uint32_t state = kInitHigh, i = 0, nl = 0;

    sort_u64(g.ev.data(), n);
    if (!chg.reserve(n + 1) || !L.c.resize(n + 1 + tl) || !L.start.resize(tl + 1) || !run_line.reserve(tl) ||
        !run_cnt.reserve(tl) || !blk_line.reserve(tl) || !blk_addr.reserve(tl) || !v.frame.reserve(kVtgFrameHw) ||
        !v.line.reserve(kVtgLineHw))
        return kVtgNoMem;

    // state changes on the frame timeline, time 0 always present
    while (i < n && !(ev[i] >> 33)) state = apply_ev(state, ev[i++]);
    chg.push({0, state});
    while (i < n) {
        const uint32_t t = static_cast<uint32_t>(ev[i] >> 33);
        while (i < n && uint32_t(ev[i] >> 33) == t) state = apply_ev(state, ev[i++]);
        if (chg.back().s != state) chg.push({t, state});
    }
    const uint32_t nchg = static_cast<uint32_t>(chg.size());
    // per line change lists
    uint32_t cur = chg[0].s;
    for (uint32_t l = 0, j = 0; l < tl; l++) {
        const uint32_t a = l * tp, first = nl;
        L.start[l] = nl;
        L.c[nl++] = {0, cur};
        while (j < nchg && chg[j].t < a + tp) {
            if (chg[j].t == a)
                L.c[first] = {0, chg[j].s};
            else if (chg[j].t > a)
                L.c[nl++] = {chg[j].t - a, chg[j].s};
            cur = chg[j++].s;
        }
        // drop entries that repeat the previous state
        uint32_t keep = first + 1;
        for (uint32_t k = first + 1; k < nl; k++)
            if (L.c[k].s != L.c[keep - 1].s) L.c[keep++] = L.c[k];
        nl = keep;
    }
    L.start[tl] = nl;
    // runs of identical lines
    for (uint32_t l = 0; l < tl; l++) {
        if (run_line.size() && line_eq(L, run_line.back(), l)) {
            run_cnt.back()++;
            continue;
        }
        run_line.push(l);
        run_cnt.push(1);
    }
    // identical lines share one block, also across runs
    for (uint32_t r = 0; r < run_line.size(); r++) {
        uint32_t addr = ~0u;
        for (uint32_t b = 0; b < blk_line.size(); b++)
            if (line_eq(L, blk_line[b], run_line[r])) addr = blk_addr[b];
        if (addr == ~0u) {
            const uint32_t l = run_line[r];
            addr = static_cast<uint32_t>(v.line.size());
            if (const int ret = encode_line(v, &L.c[L.start[l]], L.start[l + 1] - L.start[l], tp)) return ret;
            if (v.line.size() + 2 > kVtgLineHw) return kVtgTooBig;
            if (v.line.size() % 2 == 0) push16(v.line, 0);
            push16(v.line, addr);
            blk_line.push(l);
            blk_addr.push(addr);
        }
        if (v.frame.size() + 4 > kVtgFrameHw || run_cnt[r] > 0xffff) return kVtgTooBig;
        push16(v.frame, addr / 2);
        push16(v.frame, run_cnt[r]);
    }
    push16(v.frame, 0);
    push16(v.frame, 0);
    return 0;
}

// Pixel clock searches (VPro_Board.def:1-291). The vendor rule compares ppm errors |12 fd / rd - df| / df; here
// as exact rationals |12e6 fd - hz rd| / rd, cross multiplied.
struct PllBest {
    uint64_t num = 0, den = 0; // error = num / den
    int err = -1;              // bit count score, -1 none
    uint32_t fd = 0, rd = 0, ps = 0, code = 0;
};

uint64_t absdiff(uint64_t a, uint64_t b) {
    return a > b ? a - b : b - a;
}

int bits_over(uint32_t v, int top) {
    int n = 0;
    for (int k = 1; k <= top; k++) n += v > (1u << k);
    return n;
}

void pll_consider(PllBest& b, uint32_t hz, uint32_t fd, uint32_t rd, int err, uint32_t ps, uint32_t code) {
    const uint64_t num = absdiff(12000000ull * fd, uint64_t(hz) * rd), den = rd;

    // fe <= gfe: first candidate or not worse
    if (b.err != -1 && num * b.den > b.num * den) return;
    if (b.err != -1 && num * b.den < b.num * den) b.err = -1;
    if (b.err == -1 || err < b.err) b = {num, den, err, fd, rd, ps, code};
}

// fd window [lo, up] of the reference: VCO limits vlo..vhi MHz for post divider ps
void fd_window(uint32_t hz, uint32_t rd, uint32_t ps, uint32_t vlo, uint32_t vhi, uint32_t& lo, uint32_t& up) {
    uint64_t l = uint64_t(hz) * rd / 12000000, u = l + 1;
    const uint64_t m = 12ull * ps;

    // v = vhi rd / (12 ps): above it both clamp to int(v)
    if (u * m > uint64_t(vhi) * rd) u = uint64_t(vhi) * rd / m;
    if (l * m > uint64_t(vhi) * rd) l = uint64_t(vhi) * rd / m;
    // v = vlo rd / (12 ps) + 1: below it both clamp to int(v)
    if ((u - 1) * m < uint64_t(vlo) * rd || u == 0) u = uint64_t(vlo) * rd / m + 1;
    if (l == 0 || (l - 1) * m < uint64_t(vlo) * rd) l = uint64_t(vlo) * rd / m + 1;
    lo = l > 0xffffffffull ? 0xffffffffu : static_cast<uint32_t>(l);
    up = u > 0xffffffffull ? 0xffffffffu : static_cast<uint32_t>(u);
}

uint32_t pll_khz(const PllBest& b) {
    return static_cast<uint32_t>((12000000ull * b.fd / b.rd + 500) / 1000);
}

int ics_pll(uint32_t hz, Vtg& v) {
    static constexpr uint32_t post[] = {16, 8, 4, 2};
    PllBest b;
    uint32_t lo, up;

    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t ps = post[i];
        // rd 129..24; f_ref / rd < 0.5 MHz drops 24
        for (uint32_t rd = 129; rd >= 24; rd--) {
            fd_window(hz, rd, ps, 125, 500, lo, up);
            up = up < 12 ? 12 : up > 4103 ? 4103 : up;
            lo = lo < 12 ? 12 : lo > 4103 ? 4103 : lo;
            for (uint32_t fd = up; fd >= lo; fd--) {
                const uint64_t vco = 12ull * fd * ps;
                if (vco > 125ull * rd && vco < 500ull * rd && rd > 24)
                    pll_consider(b, hz, fd, rd, bits_over(fd, 12) + bits_over(rd, 7), ps, i);
                if (!fd) break;
            }
        }
    }
    if (b.err == -1) return kVtgRange;
    const int k = static_cast<int>(b.fd) - 8;
    v.ics[0] = 0;                                         // DPAControl
    v.ics[1] = 0;                                         // DPAOffset
    v.ics[2] = static_cast<uint8_t>(k & 0xff);            // FdBkDiv0
    v.ics[3] = static_cast<uint8_t>((k & 0xf00) >> 8);    // FdBkDiv1
    v.ics[4] = 1;                                         // InputControl
    v.ics[5] = static_cast<uint8_t>(2 | (3 - b.code) << 4); // LoopControl: post 2/4/8/16 -> 0..3
    v.ics[6] = static_cast<uint8_t>(128 + b.rd - 2);      // Osc_Div
    v.ics[7] = 1;                                         // OutputEnables
    v.ics_khz = pll_khz(b);
    return 0;
}

int ami_pll(uint32_t hz, Vtg& v, PllBest& res) {
    static constexpr uint32_t t2[] = {1, 3, 5, 4}, t3[] = {1, 3};
    PllBest b;
    uint32_t lo, up;

    for (uint32_t rd = 4096; rd >= 1; rd--)
        for (int p1 = 3; p1 >= 0; p1--)
            for (int p2 = 3; p2 >= 0; p2--)
                for (int p3 = 1; p3 >= 0; p3--) {
                    const uint32_t ps = (1u << p1) * t2[p2] * t3[p3];
                    fd_window(hz, rd, ps, 40, 230, lo, up);
                    up = up > 16384 ? 16384 : up;
                    lo = lo > 16384 ? 16384 : lo;
                    if (up < 56) up = (up & ~7u) + 7;
                    if (lo < 56) lo &= ~7u;
                    for (uint32_t fd = up; fd >= lo && fd; fd--) {
                        const uint64_t vco = 12ull * fd * ps;
                        if ((fd >> 3) >= (fd & 7) && vco > 40ull * rd && vco < 230ull * rd)
                            pll_consider(b, hz, fd, rd, bits_over(fd, 13) + bits_over(rd, 11) + (ps == 1), ps,
                                         uint32_t(p3 << 4 | p2 << 2 | p1));
                    }
                }
    if (b.err == -1) return kVtgRange;
    v.ami[0] = b.rd & 0xff;
    v.ami[1] = (b.rd >> 8) & 0xf;
    v.ami[2] = static_cast<uint8_t>(b.code);
    v.ami[3] = b.fd & 0xff;
    v.ami[4] = (b.fd & 0x3f00) >> 8;
    v.ami[5] = 12ull * b.fd * b.ps > 140ull * b.rd ? 0 : 0x10;
    v.ami[6] = 0;
    v.ami[7] = 0;
    v.ami_khz = pll_khz(b);
    res = b;
    return 0;
}

// The genlock words truncate products the VFC/odyssey.so code computes in IEEE double precision; a minimal
// correctly rounded (nearest even) double for positive values reproduces them in the vendor's order.
struct Sd {
    uint64_t m; // 0, or 2^52 <= m < 2^53
    int e;      // value m * 2^e
};

uint64_t mask_bits(int n) {
    return n >= 64 ? ~0ull : (1ull << n) - 1;
}

// Round hi:lo * 2^e (+ sticky below) to 53 bits
Sd sd_round(uint64_t hi, uint64_t lo, int e, bool sticky) {
    const int len = hi ? 128 - __builtin_clzll(hi) : lo ? 64 - __builtin_clzll(lo) : 0;
    if (!len) return {0, 0};
    if (len <= 53) return {lo << (53 - len), e - (53 - len)};
    const int s = len - 53;
    uint64_t m = s >= 64 ? hi >> (s - 64) : (lo >> s) | hi << (64 - s);
    const bool g = s - 1 >= 64 ? (hi >> (s - 65)) & 1 : (lo >> (s - 1)) & 1;
    const bool rest = s - 1 > 64 ? (lo || (hi & mask_bits(s - 65))) : (lo & mask_bits(s - 1)) != 0;
    if (g && (rest || sticky || (m & 1))) m++;
    Sd r = {m, e + s};
    if (r.m >> 53) {
        r.m >>= 1;
        r.e++;
    }
    return r;
}

Sd sd_int(uint64_t n) {
    return sd_round(0, n, 0, false);
}

Sd sd_mul(Sd a, Sd b) {
    const uint64_t a0 = a.m & 0xffffffff, a1 = a.m >> 32, b0 = b.m & 0xffffffff, b1 = b.m >> 32;
    const uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    const uint64_t mid = (p00 >> 32) + (p01 & 0xffffffff) + (p10 & 0xffffffff);
    const uint64_t lo = (p00 & 0xffffffff) | mid << 32;
    const uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return sd_round(hi, lo, a.e + b.e, false);
}

Sd sd_div(Sd a, Sd b) {
    uint64_t r = a.m, q = 0;

    if (!a.m) return a;
    // 56 quotient bits by restoring division, remainder as sticky
    for (int i = 0; i < 56; i++) {
        q <<= 1;
        if (r >= b.m) {
            q |= 1;
            r -= b.m;
        }
        r <<= 1;
    }
    return sd_round(0, q, a.e - b.e - 55, r != 0);
}

// a + b, both positive
Sd sd_add(Sd a, Sd b) {
    if (!b.m) return a;
    if (!a.m) return b;
    if (a.e < b.e) {
        const Sd t = a;
        a = b, b = t;
    }
    const int d = a.e - b.e;
    if (d > 63) return sd_round(0, a.m, a.e, true);
    uint64_t hi = d ? a.m >> (64 - d) : 0, lo = a.m << d;
    lo += b.m;
    hi += lo < b.m;
    return sd_round(hi, lo, b.e, false);
}

// int(): truncation toward zero
uint64_t sd_trunc(Sd a) {
    if (!a.m) return 0;
    return a.e >= 0 ? a.m << a.e : (-a.e >= 64 ? 0 : a.m >> -a.e);
}

constexpr Sd kSd0_2 = {0x1999999999999aull, -55}; // 0.20
constexpr Sd kSd0_4 = {0x1999999999999aull, -54}; // 40 / 100.0
constexpr Sd kSd0_5 = {1ull << 52, -53};

// GENScanFormat rows used here (VPro_Board.def genlock postprocess)
struct GenScan {
    uint32_t el, lhi, llo; // EnableLow (EnableHigh, FirstPulseLevel 0), PFD_HI/LO
    Sd gain;               // LinesToGain / 100.0
};

constexpr GenScan kGenScan1 = {1, 0x355558, 0x355552, kSd0_4};
constexpr GenScan kGenScan5 = {1, 0xd56554, 0xd54556, kSd0_2};

bool gen_fields(const Timing& t, Gen& g) {
    uint32_t l0 = 0;

    g.nf = t.nfield > 1 ? t.nfield : 1;
    if (!g.f.reserve(g.nf)) return false;
    if (t.nfield > 1) {
        for (uint32_t i = 0; i < g.nf; i++) {
            const Field& f = t.field[i];
            g.f.push({l0, f.vs, f.vbp, f.vact, f.vfp, f.style, f.eye});
            l0 += f.vs + f.vbp + f.vact + f.vfp;
        }
    } else {
        g.f.push({0, t.vs, t.vbp, t.vact, t.vfp, t.style, kEyeBoth});
        l0 = t.vs + t.vbp + t.vact + t.vfp;
    }
    g.tl = l0;
    g.vs0 = g.f[0].vs;
    return true;
}

int build(const Timing& t, Gen& g, Vtg& v) {
    const GenScan& gs = t.gen_scan == 5 ? kGenScan5 : kGenScan1;
    const uint32_t hz = t.clock_hz, hblank = t.hfp + t.hs + t.hbp;
    PllBest a;
    int ret = ics_pll(hz, v);

    if (!ret) ret = ami_pll(hz, v, a);
    if (ret) return ret;
    // AchievedFrequency 12 fd / rd MHz (AMI, also with the ICS PLL programmed)
    const uint64_t af_num = 12000000ull * a.fd, af_den = a.rd;
    if (af_num > 202600000ull * af_den || af_num < 12000000ull * af_den) return kVtgRange;
    // FramesPerSecond: the achieved rate within 1 %, else the desired one
    const bool case_a = 100 * absdiff(af_num, uint64_t(hz) * af_den) < uint64_t(hz) * af_den;
    const uint64_t tt = uint64_t(g.tl) * g.tp;
    // the vendor's double precision values: af, fps, pmhz = tl tp fps / 1e6
    const Sd af = sd_div(sd_mul(sd_int(12), sd_int(a.fd)), sd_int(a.rd));
    const Sd df = hz % 1000 ? sd_div(sd_int(hz), sd_int(1000000)) : sd_div(sd_int(hz / 1000), sd_int(1000));
    const Sd fps = sd_div(sd_mul(case_a ? af : df, sd_int(1000000)), sd_int(tt));
    const Sd pmhz = sd_div(sd_mul(sd_int(tt), fps), sd_int(1000000));
    // HBlank = int(blank / pmhz * af + 0.5)
    const uint32_t min_hblank = t.hact % 64 ? 128 - t.hact % 64 : 64;
    if (sd_trunc(sd_add(sd_mul(sd_div(sd_int(hblank), pmhz), af), kSd0_5)) < min_hblank) return kVtgInvalid;

    // clock dividers (DCB 266 MHz / 8 << dcb, I2C < 0.4, DDC < 0.1 MHz)
    uint32_t dcb = 0, i = 0;
    while (dcb < 4 && !(af_num * (8u << dcb) > 266000000ull * af_den)) dcb++;
    if (dcb == 4) return kVtgRange;
    static constexpr uint32_t i2cdv[] = {20, 24, 48, 96, 192, 384};
    static constexpr uint32_t ddcdv[] = {20, 24, 28, 96, 192, 384, 768};
    while (i < 6 && !(2660 < 4 * (8u << dcb) * i2cdv[i])) i++;
    v.i2c = i;
    i = 0;
    while (i < 7 && !(2660 < (8u << dcb) * ddcdv[i])) i++;
    if (i == 7) return kVtgRange;
    v.ddc = i;
    v.dcb = dcb;

    // genlock postprocess (VPro_Board.def), the vendor's operation order
    const Sd my_dcb = sd_div(sd_int(250), sd_int(8u << dcb));
    const Sd cr = sd_div(my_dcb, af);
    const uint64_t hsp = sd_trunc(sd_add(sd_mul(sd_div(sd_int(t.hs), pmhz), df), kSd0_5));
    const uint32_t eps = static_cast<uint32_t>(sd_trunc(sd_mul(sd_mul(sd_int(hsp), kSd0_2), cr)));
    const uint32_t skip = t.vact / 2 > 0xff ? 0xff : t.vact / 2;
    v.gen[0] = skip << 24 | gs.el << 21 | 1 << 19 | (eps & 0x3ffff) << 1; // lPFD
    v.gen[1] = 1;                                                        // hPFD
    v.gen[2] = gs.lhi;                                                   // lPFD_HI
    v.gen[3] = 0;
    v.gen[4] = gs.llo;                                                   // lPFD_LO
    v.gen[5] = 0;
    const Sd period = sd_mul(sd_mul(sd_div(sd_int(1), fps), my_dcb), sd_int(1000000));
    const uint32_t dur = static_cast<uint32_t>(sd_trunc(period));
    const uint32_t lines = static_cast<uint32_t>(sd_trunc(sd_mul(sd_int(g.tl), gs.gain)));
    v.gen[6] = (lines & 0xff) << 24 | (dur & 0xffffff);              // lPSD
    v.gen[7] = 1 << 10 | 6 << 7 | 3 << 4 | (lines & 0xf00) >> 8;     // hPSD
    const uint32_t hl = static_cast<uint32_t>(sd_trunc(sd_mul(sd_int(g.tp), cr)));
    const uint32_t hst = static_cast<uint32_t>(sd_trunc(sd_mul(sd_int(hsp), cr)));
    const uint32_t hw = static_cast<uint32_t>(sd_trunc(sd_mul(sd_int(3 * hsp), cr)));
    v.gen[8] = (hst & 0xff) << 24 | (hl & 0x7fff) << 1;              // lHMASK
    v.gen[9] = (hw & 0x7fff) << 7 | (hst & 0x7f00) >> 8;             // hHMASK
    v.gen[10] = (hst & 0x7fff) << 1 | 1;                             // BP_CLAMP
    v.gen[11] = 0;                                                   // GENLOCK
    // odsy_timings.o records carry no genlock words (MS §11.3, T)
    if (t.builtin) {
        for (uint32_t& w : v.gen) w = 0;
        v.gen[1] = 1;
    }

    v.vtg_control = 0x1f0;
    v.vtg_init = 0;
    v.vtg_chanen = 0x3fffff;
    v.dac = t.builtin ? 0x6 : 0x4; // bit 1: RS343A_Levels term (MS §11.3)
    v.dp = 0x2 | 0x300;
    if (t.ttl_sync & 4) v.dp |= 0x8;
    if (t.ttl_sync & 2) v.dp |= 0x30;
    if (t.ttl_sync) v.dp |= 0x4;
    if (t.stereo) v.dp |= 0x40;
    v.sm = 0x10120000;
    v.width = t.hact;
    v.height = t.vact;

    // waveform events: per line 12, per active line 12 + 2 per fetch request, per field 32
    const uint32_t npk = (t.hact + 127) / 128;
    uint32_t vact_all = 0;
    for (uint32_t fi = 0; fi < g.nf; fi++) vact_all += g.f[fi].vact;
    if (!g.ev.reserve(g.tl * 12 + vact_all * (12 + 2 * npk) + 32 * g.nf + 32)) return kVtgNoMem;
    ret = waveforms(g);
    return ret ? ret : tables(g, v);
}

} // namespace

int vtg_check(const Timing& t) {
    const uint32_t hblank = t.hfp + t.hs + t.hbp;
    const uint32_t min_hblank = t.hact % 64 ? 128 - t.hact % 64 : 64;

    // the achieved clock is within 1% of the desired one: exact check in build
    if (t.clock_hz < 12000000 || t.clock_hz > 202600000) return kVtgRange;
    if (t.hact < 640 || t.hact > 4096 || t.vact < 480 || t.vact > 2048) return kVtgInvalid;
    if (hblank < min_hblank || t.vs < 2 || !t.hs) return kVtgInvalid;
    if (t.gen_scan != 1 && t.gen_scan != 5) return kVtgInvalid;
    if (t.nfield > 1) {
        if (t.nfield > kVtgMaxFields || !t.field) return kVtgInvalid;
        // field 0 is the format's ActiveLinesPerFrame and VSyncLines
        if (t.field[0].vact != t.vact || t.field[0].vs != t.vs) return kVtgInvalid;
        for (uint32_t i = 0; i < t.nfield; i++)
            if (t.field[i].vs < 2 || !t.field[i].vact || t.field[i].eye < kEyeLeft || t.field[i].eye > kEyeBoth)
                return kVtgInvalid;
    }
    return 0;
}

int vtg_build(const Timing& t, Vtg& v) {
    Gen g = {};

    v = Vtg{};
    if (const int ret = vtg_check(t)) return ret;
    g.t = &t;
    g.tp = t.hact + t.hfp + t.hs + t.hbp;
    if (g.tp > 32768) return kVtgInvalid;
    if (!gen_fields(t, g)) return kVtgNoMem;
    g.F = g.tp * g.tl;
    const int ret = build(t, g, v);
    if (ret) {
        v.frame.reset();
        v.line.reset();
    }
    return ret;
}

} // namespace fb::vpro
