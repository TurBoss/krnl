// Host test of the IMPACT mode setting: VFC against the shipped IRIX formats, PLL, layouts, MgrasSetTiming, DDC
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-impact/impact.h"
#include "drivers/sgi-impact/test/pcf8584.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <string>
#include <vector>

namespace usr { // the allocator of gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace fb::impact {
bool mode_boot_timing(ImpactDev* d); // impact_mode.cc
} // namespace fb::impact

using namespace fb::impact;

namespace {

int g_fail = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                   \
            ++g_fail;                                                                                                  \
        }                                                                                                              \
    } while (0)

// Recording board: what the mode code writes through the functions of the other driver files
struct Board {
    uint64_t clock = 0;
    emu::Pcf8584 pcf;
    bool credit = false;
    uint32_t ddc_uncredited = 0, ddc_wide = 0, dcb_waits = 0, wait_idles = 0, rss_inits = 0, dctl = 0, sleep_ms = 0;
    std::vector<std::string> ops;
    std::vector<uint64_t> fifo;
    std::vector<std::pair<uint16_t, std::vector<uint16_t>>> sram;
    std::vector<std::pair<uint8_t, uint16_t>> vc3;
    std::vector<std::pair<uint8_t, uint8_t>> dac;
    std::vector<std::pair<uint8_t, uint32_t>> dib;
    std::vector<uint8_t> pcd;
    std::vector<uint32_t> did_layouts, clockcfg;
    std::vector<std::string> missing;
    void reset_log() {
        ops.clear(), fifo.clear(), sram.clear(), vc3.clear(), dac.clear(), dib.clear(), pcd.clear(),
            did_layouts.clear();
        clockcfg.clear();
        wait_idles = rss_inits = dctl = sleep_ms = 0;
    }
};
Board g;

Chip make_chip() {
    Chip c{};
    c.name = "HQ4 test";
    c.xmap = kHq4Xmap, c.vc3 = kHq4Vc3, c.dac_index = kHq4DacIndex, c.dac_data = kHq4DacData,
    c.monitor_id = kHq4MonitorId;
    c.ddc = true, c.ddc_s0 = kHq4DdcS0, c.ddc_s1 = kHq4DdcS1;
    c.pcd = kHq4Pcd, c.clockcfg = kHq4ClockCfg, c.clk_pll = 0xc8000000, c.clk_run = 0xe8000000;
    c.giostatus = kHq4GioStatus, c.dcb_halved = true, c.xio = true;
    return c;
}
const Chip kChip = make_chip();

bool is_ddc(uint32_t off) { return off == kChip.ddc_s0 || off == kChip.ddc_s1; }
void ddc_credit() {
    if (!g.credit) ++g.ddc_uncredited;
    g.credit = false;
}

} // namespace

namespace fb::impact {

uint64_t now_us(ImpactDev*) { return ++g.clock; }
void sleep_ms(ImpactDev*, uint32_t ms) { g.sleep_ms += ms, g.clock += uint64_t{ms} * 1000, g.ops.push_back("sleep"); }
bool dcb_wait(ImpactDev*, uint32_t limit) {
    ++g.dcb_waits;
    g.credit = limit == 8;
    return true;
}
bool wait_idle(ImpactDev*) { return ++g.wait_idles, g.ops.push_back("idle"), true; }
bool wait_fifo(ImpactDev*, uint32_t) { return g.ops.push_back("wait_fifo"), true; }
bool fifo_write(ImpactDev*, const uint64_t* w, uint32_t n) {
    g.fifo.insert(g.fifo.end(), w, w + n);
    g.ops.push_back("fifo");
    return true;
}
void vc3_write(ImpactDev*, uint8_t reg, uint16_t data) { g.vc3.push_back({reg, data}), g.ops.push_back("vc3"); }
void vc3_load(ImpactDev*, uint16_t addr, const uint16_t* w, uint32_t n) {
    g.sram.push_back({addr, std::vector<uint16_t>(w, w + n)});
}
uint32_t vc3_verify(ImpactDev*, uint16_t, const uint16_t*, uint32_t) { return 0; }
void xmap_write(ImpactDev*, uint8_t idx, uint32_t reg, uint32_t v) {
    g.ops.push_back("xmap " + std::to_string(idx) + " " + std::to_string(reg) + " " + std::to_string(v));
}
void xmap_dib(ImpactDev*, uint8_t idx, uint32_t v) { g.dib.push_back({idx, v}), g.ops.push_back("dib"); }
void dac_write(ImpactDev*, uint8_t idx, uint8_t v) { g.dac.push_back({idx, v}); }
void rss_init(ImpactDev*) { ++g.rss_inits, g.ops.push_back("rss_init"); }
void slots_sync(ImpactDev*) { g.ops.push_back("slots_sync"); }
bool slots_reset(ImpactDev*) { return g.ops.push_back("slots_reset"), true; }
bool ge_screenres(ImpactDev*) { return true; } // a board without the GE
bool ge_x_ctx(ImpactDev*) { return true; }
void did_layout(ImpactDev* d, uint32_t h) {
    g.did_layouts.push_back(h);
    d->did_frame[0] = 0x111, d->did_frame[1] = 0x222;
}
void vc3_dctl_write(ImpactDev*) { ++g.dctl, g.ops.push_back("dctl"); }

uint32_t r32(uintptr_t, uint32_t off) {
    if (is_ddc(off)) ++g.ddc_wide;
    return 0;
}
uint16_t r16(uintptr_t, uint32_t off) {
    if (is_ddc(off)) ++g.ddc_wide;
    return 0;
}
uint8_t r8(uintptr_t, uint32_t off) {
    if (!is_ddc(off)) return 0;
    ddc_credit();
    return g.pcf.read(off == kChip.ddc_s1);
}
void w32(uintptr_t, uint32_t off, uint32_t v) {
    if (is_ddc(off)) ++g.ddc_wide;
    if (off == kChip.clockcfg) g.clockcfg.push_back(v), g.ops.push_back("clockcfg");
}
void w64(uintptr_t, uint32_t off, uint64_t) {
    if (is_ddc(off)) ++g.ddc_wide;
}
void w16(uintptr_t, uint32_t off, uint16_t) {
    if (is_ddc(off)) ++g.ddc_wide;
}
void w8(uintptr_t, uint32_t off, uint8_t v) {
    if (is_ddc(off)) {
        ddc_credit();
        g.pcf.write(off == kChip.ddc_s1, v);
    } else if (off == kChip.pcd) {
        g.pcd.push_back(v);
    } else if (off >= kChip.xmap && off < kChip.xmap + 0x400) {
        g.ops.push_back("xmap8 " + std::to_string(off - kChip.xmap) + " " + std::to_string(v));
    }
}

} // namespace fb::impact

namespace {

// ---------------------------------------------------------------- IRIX .sdb presets (docs/vfc-sdb-format.md)
struct Sym {
    uint32_t type = 0, count = 0;
    std::vector<uint32_t> u;
    std::vector<double> d;
    std::string s;
};
using Sdb = std::map<std::string, Sym>;

struct Xdr {
    const std::vector<uint8_t>& b;
    size_t p = 0;
    bool bad = false;
    uint32_t u32() {
        if (p + 4 > b.size()) return bad = true, 0;
        const uint32_t v = uint32_t{b[p]} << 24 | uint32_t{b[p + 1]} << 16 | uint32_t{b[p + 2]} << 8 | b[p + 3];
        p += 4;
        return v;
    }
    double dbl() {
        const uint64_t hi = u32(), lo = u32();
        const uint64_t v = hi << 32 | lo;
        double d;
        std::memcpy(&d, &v, 8);
        return d;
    }
    std::string str() {
        const uint32_t n = u32();
        if (p + n > b.size()) return bad = true, std::string();
        std::string s(reinterpret_cast<const char*>(&b[p]), n);
        p += (n + 3) & ~3u;
        return s;
    }
    void value(uint32_t type, Sym& s) {
        if (type == 15)
            s.s = str();
        else if (type == 17)
            s.d.push_back(dbl());
        else
            s.u.push_back(u32());
    }
};

bool read_sdb(const std::string& path, Sdb& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> b;
    for (int c; (c = std::fgetc(f)) != EOF;) b.push_back(static_cast<uint8_t>(c));
    std::fclose(f);
    Xdr x{b};
    if (x.str() != "sdb ") return false;
    for (int i = 0; i < 4; i++) x.u32();
    x.str();
    const uint32_t nsym = x.u32();
    x.u32();
    const uint32_t dir = x.u32();
    for (uint32_t i = 0, n = x.u32(); i < n && !x.bad; i++) x.u32();
    x.p = dir;
    if (x.u32() != nsym) return false;
    for (uint32_t i = 0; i < nsym && !x.bad; i++) {
        const std::string name = x.str();
        Sym s;
        s.type = x.u32();
        s.count = x.u32();
        const size_t off = x.u32(), save = x.p;
        x.p = off;
        if (s.count) {
            if (x.u32() != s.count) return false;
            for (uint32_t k = 0; k < s.count; k++) x.value(s.type, s);
        } else {
            x.value(s.type, s);
        }
        x.p = save;
        out[name] = s;
    }
    return !x.bad;
}

uint32_t U(const Sdb& s, const char* n, uint32_t i = 0) {
    auto it = s.find(n);
    return it == s.end() || it->second.u.size() <= i ? ~0u : it->second.u[i];
}
double D(const Sdb& s, const char* n) {
    auto it = s.find(n);
    return it == s.end() || it->second.d.empty() ? -1 : it->second.d[0];
}
std::string S(const Sdb& s, const char* n) {
    auto it = s.find(n);
    return it == s.end() ? std::string() : it->second.s;
}

// Per frame clock: the signal changes the VC3 tables produce (mgras_vc3.py transitions)
struct Change {
    uint32_t clk, sig, lv;
};
bool decode_tables(const std::vector<uint16_t>& ls, const std::vector<uint16_t>& ft, uint32_t H2,
                   std::vector<Change>& out) {
    uint32_t state = 0, line = 0;
    bool have = false;
    for (size_t f = 0; f + 1 < ft.size(); f += 2) {
        if (!ft[f] && !ft[f + 1]) return true;
        for (uint32_t r = 0; r < ft[f + 1]; r++, line++) {
            uint32_t i = ft[f], t = 0;
            for (;;) {
                if (i >= ls.size()) return false;
                const uint16_t w = ls[i++];
                uint32_t bc = state & 0x3fff;
                if (!(w & 0x80)) {
                    if (i >= ls.size()) return false;
                    const uint16_t b = ls[i++];
                    bc = (b >> 8 & 0x7f) << 7 | (b & 0x7f);
                }
                const uint32_t ns = (w & 0x7fu) << 14 | bc;
                if (have)
                    for (uint32_t s = 0; s < 21; s++)
                        if ((ns ^ state) >> s & 1) out.push_back({line * H2 + t, s, ns >> s & 1});
                state = ns, have = true;
                t += w >> 8 & 0x7f;
                if (w & 0x8000) break;
            }
            if (t != H2 || i >= ls.size() || ls[i] != ft[f]) return false;
        }
    }
    return false;
}

// Every change of the preset within +-1 clock of a change of the same signal and level
bool tables_close(const std::vector<Change>& a, const std::vector<Change>& b, uint32_t nclk, uint32_t& worst) {
    if (a.size() != b.size()) return false;
    std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> ma, mb;
    for (const Change& c : a) ma[{c.sig, c.lv}].push_back(c.clk);
    for (const Change& c : b) mb[{c.sig, c.lv}].push_back(c.clk);
    worst = 0;
    for (auto& [k, va] : ma) {
        auto& vb = mb[k];
        if (va.size() != vb.size()) return false;
        std::sort(va.begin(), va.end()), std::sort(vb.begin(), vb.end());
        for (size_t i = 0; i < va.size(); i++) {
            const uint32_t d = va[i] > vb[i] ? va[i] - vb[i] : vb[i] - va[i];
            worst = std::max(worst, std::min(d, nclk - d));
        }
    }
    return worst <= 1;
}

std::vector<std::string> vof_files() {
    std::vector<std::string> dirs;
    if (const char* e = std::getenv("IMPACT_VOF_DIRS")) {
        for (std::string s = e; !s.empty();) {
            const size_t c = s.find(':');
            dirs.push_back(s.substr(0, c));
            s = c == std::string::npos ? "" : s.substr(c + 1);
        }
    } else {
        const std::string base = "/home/ai/src/sgi/";
        for (const char* r : {"irix6.5.22instToolsOverlays1of3Nov2003/OUT2", "irix6.5Foundation1Jun98/dist/OUT2"}) {
            dirs.push_back(base + r + "/usr/gfx/ucode/MGRAS/vof");
            dirs.push_back(base + r + "/usr/gfx/ucode/MGRAS/vof/2RSS");
        }
    }
    std::vector<std::string> out;
    for (const std::string& d : dirs) {
        DIR* dp = opendir(d.c_str());
        if (!dp) continue;
        std::vector<std::string> names;
        while (dirent* e = readdir(dp)) {
            const std::string n = e->d_name;
            if (n.size() > 4 && n.substr(n.size() - 4) == ".sdb") names.push_back(d + "/" + n);
        }
        closedir(dp);
        std::sort(names.begin(), names.end());
        out.insert(out.end(), names.begin(), names.end());
    }
    return out;
}

struct VofResult {
    std::string name;
    bool exact = false, close = false, scalars = false;
};

// vfc-verify for the formats the port covers: progressive, one field, no stereo or video option
void test_vof(std::vector<VofResult>& res) {
    const auto files = vof_files();
    if (files.empty()) {
        std::printf("vof: SKIP (no IRIX MGRAS vof directories; set IMPACT_VOF_DIRS)\n");
        return;
    }
    uint32_t total = 0, skipped = 0, exact = 0, close = 0, scalar_bad = 0;
    for (const std::string& path : files) {
        Sdb s;
        if (!read_sdb(path, s)) {
            std::printf("vof: unreadable %s\n", path.c_str());
            ++g_fail;
            continue;
        }
        const uint32_t H = U(s, "FormatInfo_H_Active") + U(s, "FormatInfo_H_FrontPorch") + U(s, "FormatInfo_H_Sync") +
                           U(s, "FormatInfo_H_BackPorch");
        const uint32_t flag = U(s, "MgrasFlag");
        const std::string opt = S(s, "OptionHardware");
        const bool vint = !(U(s, "FormatInfo_F_0_V_Sync") % H) && !(U(s, "FormatInfo_F_0_V_BackPorch") % H) &&
                          !(U(s, "FormatInfo_F_0_V_FrontPorch") % H);
        if (U(s, "FieldsPerFrame") != 1 || U(s, "MgrasInterlaced") || (flag & 0x10) || U(s, "FormatInfo_Stereo") ||
            (opt != "None" && opt != "Gal_Video") || D(s, "FramesPerSecond") != D(s, "VerticalRetraceRate") || !vint) {
            std::printf("vof: skip  %s: %u fields, interlaced %u, stereo %u, option %s\n",
                        path.substr(path.find("MGRAS/vof/") + 10).c_str(), U(s, "FieldsPerFrame"),
                        U(s, "MgrasInterlaced"), U(s, "FormatInfo_Stereo") | (flag >> 4 & 1), opt.c_str());
            ++skipped;
            continue;
        }
        ++total;
        VfcMode m{};
        m.pixclk = U(s, "FormatInfo_PixelClock");
        m.hactive = U(s, "FormatInfo_H_Active"), m.hfp = U(s, "FormatInfo_H_FrontPorch"),
        m.hsync = U(s, "FormatInfo_H_Sync");
        m.hbp = U(s, "FormatInfo_H_BackPorch");
        m.vactive = U(s, "FormatInfo_F_0_ActiveLineCount");
        m.vsync = U(s, "FormatInfo_F_0_V_Sync") / H, m.vbp = U(s, "FormatInfo_F_0_V_BackPorch") / H;
        m.vfp = U(s, "FormatInfo_F_0_V_FrontPorch") / H;
        m.rss = U(s, "RECount"), m.db32 = U(s, "BuffABCD"), m.zbuf = flag >> 16 & 1;
        VfcOut o;
        VfcError why;
        const std::string name =
            path.substr(path.find("MGRAS/vof/") + 10) + " (" + path.substr(path.find("irix"), 12) + ")";
        if (!vfc_compile(m, o, true, &why)) {
            std::printf("vof: DIFF  %-40s refused (%d)\n", name.c_str(), static_cast<int>(why));
            res.push_back({name});
            ++g_fail;
            continue;
        }
        std::string bad;
        auto cmp = [&](const char* n, uint32_t a, uint32_t b) {
            if (a != b) bad += std::string(" ") + n;
        };
        cmp("DacPll_r", U(s, "DacPll_r"), o.pll[0]), cmp("DacPll_v", U(s, "DacPll_v"), o.pll[1]);
        cmp("DacPll_cntl", U(s, "DacPll_cntl"), o.pll[2]);
        if (std::fabs(D(s, "AchievedFrequency") * 1e6 - o.achieved_hz) > 1.0) bad += " AchievedFrequency";
        cmp("DIBControl0", U(s, "DIBControl0"), o.dib_ctl[0]), cmp("DIBControl1", U(s, "DIBControl1"), o.dib_ctl[1]);
        cmp("DIBControl2", U(s, "DIBControl2"), o.dib_ctl[2]), cmp("DIBControl3", U(s, "DIBControl3"), o.dib_ctl[3]);
        cmp("iTotalTRQ_Ns", U(s, "iTotalTRQ_Ns"), o.ntrq);
        for (uint32_t i = 0; i < 14; i++) cmp("iTxTRQ_Ns", U(s, "iTxTRQ_Ns", i), o.trq[i]);
        cmp("DIBTopScan", U(s, "DIBTopScan"), o.dib_topscan), cmp("DIBSkip", U(s, "DIBSkip"), o.dib_skip);
        cmp("REFControl", U(s, "REFControl"), o.ref_ctl), cmp("MgrasFlag", flag, o.flag);
        cmp("DRBsize", U(s, "DRBsize"), o.drb_size), cmp("DRBpointers_main", U(s, "DRBpointers_main"), o.drb_main);
        cmp("DRBpointers_overlay", U(s, "DRBpointers_overlay"), o.drb_overlay);
        for (uint32_t i = 0; i < 6; i++) cmp("DRB_banks", U(s, "DRB_banks", i), o.banks[i]);
        cmp("DRB_total_bank_count", U(s, "DRB_total_bank_count"), o.total_banks);
        cmp("DRB_visible_bank_count", U(s, "DRB_visible_bank_count"), o.visible_banks);
        cmp("DIBPointer", U(s, "DIBPointer"), o.dib_pointer);
        cmp("TotalPixelsPerLine", U(s, "TotalPixelsPerLine"), o.htotal);
        cmp("TotalLinesPerFrame", U(s, "TotalLinesPerFrame"), o.vtotal);
        const auto& rl = s["LineSeqTab"].u;
        const auto& rf = s["FrameTab"].u;
        const std::vector<uint16_t> pl(rl.begin(), rl.end()), pf(rf.begin(), rf.end());
        const std::vector<uint16_t> gl(o.lineseq.data(), o.lineseq.data() + o.lineseq.size());
        const std::vector<uint16_t> gf(o.frametab.data(), o.frametab.data() + o.frametab.size());
        const bool tex = pl == gl && pf == gf;
        std::vector<Change> ca, cb;
        uint32_t worst = ~0u;
        const bool dec = decode_tables(pl, pf, o.htotal / 2, ca) && decode_tables(gl, gf, o.htotal / 2, cb);
        const bool tclose = tex || (dec && tables_close(ca, cb, o.vtotal * (o.htotal / 2), worst));
        VofResult r{name, tex && bad.empty(), tclose && bad.empty(), bad.empty()};
        res.push_back(r);
        exact += r.exact, close += r.close && !r.exact, scalar_bad += !bad.empty();
        std::printf("vof: %s %-40s %u Hz %u/%u/%u/%u %u/%u/%u/%u %s%s%s\n",
                    r.exact   ? "EXACT"
                    : r.close ? "CLOSE"
                              : "DIFF ",
                    name.c_str(), m.pixclk, m.hactive, m.hfp, m.hsync, m.hbp, m.vactive, m.vfp, m.vsync, m.vbp,
                    tex   ? ""
                    : dec ? (worst <= 1 ? "tables +-1 clock" : "tables differ")
                          : "tables undecodable",
                    bad.empty() ? "" : " values:", bad.c_str());
    }
    std::printf(
        "vof: %u progressive formats (%u others skipped): %u byte-exact, %u within +-1 clock, %u with other values\n",
        total, skipped, exact, close, scalar_bad);
    CHECK(exact + close == total);
    // the presets of impact_mode.cc: byte-exact for 1 and 2 RSS
    for (const char* p : {"640x480_60.sdb", "1280x1024_49.sdb", "1280x1024_50.sdb"})
        for (const char* dir : {"", "2RSS/"}) {
            const std::string n = std::string(dir) + p;
            bool hit = false;
            for (const VofResult& r : res) hit |= r.name.compare(0, n.size() + 1, n + " ") == 0 && r.exact;
            CHECK(hit);
        }
}

// ---------------------------------------------------------------- PLL
// mgras.def's float search (mgras_vfc.py pll)
bool pll_float(double mhz, uint8_t out[3]) {
    double minerror = 200.0;
    bool found = false;
    for (int rs = 0; rs < 2; rs++)
        for (int r = 2; r < 16; r++)
            for (int v = 2; v < 16; v++)
                for (int ps = 0; ps < 4; ps++)
                    for (int vs = 0; vs < 2; vs++)
                        for (int s = 0; s < 4; s++) {
                            const double vco = (16.5 * (vs + 1) * (4 * (v + 2) + s)) / ((rs + 1) * (r + 2));
                            const double freq = vco / double(1 << ps), err = std::fabs(freq - mhz);
                            if (err < minerror && vco > 120.0 && vco < 260.0) {
                                minerror = err, found = true;
                                out[0] = static_cast<uint8_t>(r), out[1] = static_cast<uint8_t>(v);
                                out[2] = static_cast<uint8_t>(s * 64 + ps * 16 + (1 - vs) * 4 + rs * 2 + 1);
                            }
                        }
    return found;
}

VfcMode base_mode(uint32_t hz) {
    VfcMode m{};
    m.pixclk = hz;
    m.hactive = 1280, m.hfp = 48, m.hsync = 112, m.hbp = 248, m.vactive = 1024, m.vfp = 1, m.vsync = 3, m.vbp = 38;
    m.rss = 2;
    return m;
}

void test_pll() {
    uint32_t n = 0, diff = 0, ties = 0;
    double worst = 0, worst15 = 0;
    for (uint32_t hz = 12000000; hz <= 160000000; hz += 12345) {
        VfcOut o;
        VfcError why;
        if (!vfc_compile(base_mode(hz), o, false, &why)) {
            // (hactive - 102) / f > 1 us fails above 1178 MHz only: every clock in range has a setting
            std::printf("pll: %u Hz refused (%d)\n", hz, static_cast<int>(why));
            ++g_fail;
            continue;
        }
        ++n;
        const uint32_t r = o.pll[0], v = o.pll[1], c = o.pll[2], s = c >> 6, ps = c >> 4 & 3, vs = 1 - (c >> 2 & 1),
                       rs = c >> 1 & 1;
        const double vco = 16.5e6 * (vs + 1) * (4 * (v + 2) + s) / ((rs + 1) * (r + 2)), f = vco / (1 << ps);
        CHECK(vco > 120e6 && vco < 260e6);
        CHECK(std::fabs(f - o.achieved_hz) < 1.0);
        worst = std::max(worst, std::fabs(f - hz) / hz);
        if (hz >= 15000000) worst15 = std::max(worst15, std::fabs(f - hz) / hz);
        uint8_t ref[3];
        CHECK(pll_float(hz / 1e6, ref));
        if (std::memcmp(ref, o.pll, 3)) {
            // a different setting is only allowed for an equally close frequency (float rounding of a tie)
            const uint32_t rr = ref[0], rv = ref[1], rc = ref[2];
            const double rf = 16.5e6 * (2 - (rc >> 2 & 1)) * (4 * (rv + 2) + (rc >> 6)) /
                              ((1 + (rc >> 1 & 1)) * (rr + 2)) / (1 << (rc >> 4 & 3));
            if (std::fabs(std::fabs(rf - hz) - std::fabs(f - hz)) < 1e-3)
                ++ties;
            else
                ++diff;
        }
    }
    CHECK(diff == 0);
    for (uint32_t hz : {11999999u, 160000001u, 6000000u, 200000000u}) {
        VfcOut o;
        VfcError why;
        CHECK(!vfc_compile(base_mode(hz), o, false, &why) && why == VfcError::kTiming);
    }
    // the VCO (120..260 MHz) over at most 8 gives 15 MHz at the least: slower clocks get 15 MHz, as in mgras.def
    CHECK(worst15 < 0.01);
    std::printf("pll: %u clocks 12..160 MHz: %u differ from the float search, %u equal-error ties, worst error %.3f%% "
                "(%.3f%% from 15 MHz)\n",
                n, diff, ties, worst * 100, worst15 * 100);
}

// ---------------------------------------------------------------- devices
ImpactDev* new_dev(uint32_t rss, uint32_t monitor = 2) {
    static ImpactDev* d = nullptr;
    delete d;
    d = new ImpactDev();
    d->chip = &kChip;
    d->num_rss = rss;
    d->monitor_id = monitor;
    d->base.mode_missing = [](const fb::FbDev*, const char* m) { g.missing.push_back(m); };
    g.missing.clear();
    g.reset_log();
    return d;
}

abi::DrmModeInfo drm(uint32_t khz, uint32_t ha, uint32_t hfp, uint32_t hs, uint32_t hbp, uint32_t va, uint32_t vfp,
                     uint32_t vs, uint32_t vbp) {
    abi::DrmModeInfo m{};
    m.width = ha, m.height = va, m.clock_khz = khz;
    m.hsync_start = static_cast<uint16_t>(ha + hfp), m.hsync_end = static_cast<uint16_t>(ha + hfp + hs);
    m.htotal = static_cast<uint16_t>(ha + hfp + hs + hbp);
    m.vsync_start = static_cast<uint16_t>(va + vfp), m.vsync_end = static_cast<uint16_t>(va + vfp + vs);
    m.vtotal = static_cast<uint16_t>(va + vfp + vs + vbp);
    m.refresh_hz = static_cast<uint32_t>((uint64_t{khz} * 1000 + m.htotal * m.vtotal / 2) / (m.htotal * m.vtotal));
    return m;
}

const char* layout_name(bool db32, bool z) { return db32 ? (z ? "DB32+Z" : "DB32") : (z ? "Z" : "single"); }

// The first layout of the preference order that the rules lay out
bool expect_layout(const abi::DrmModeInfo& m, uint32_t rss, uint32_t first, bool& db32, bool& z, VfcError& why) {
    static const bool kL[4][2] = {{true, true}, {true, false}, {false, true}, {false, false}};
    for (uint32_t i = first; i < 4; i++) {
        VfcMode v{};
        v.pixclk = m.clock_khz * 1000, v.hactive = m.width, v.hfp = m.hsync_start - m.width,
        v.hsync = m.hsync_end - m.hsync_start;
        v.hbp = m.htotal - m.hsync_end, v.vactive = m.height, v.vfp = m.vsync_start - m.height;
        v.vsync = m.vsync_end - m.vsync_start, v.vbp = m.vtotal - m.vsync_end, v.rss = rss;
        v.db32 = kL[i][0], v.zbuf = kL[i][1];
        VfcOut o;
        if (vfc_compile(v, o, false, &why)) return db32 = v.db32, z = v.zbuf, true;
        if (why != VfcError::kLayout) return false;
    }
    return false;
}

void test_layouts() {
    // PROM mode 1280x1024@60 in IRIX's built-in layouts (DIR §6.7 [T]): 1 RSS Z, DIB 0x1bb/0x37bd/0x124/0x140,
    // drbsize 0x31e; 2 RSS DB32 + Z with 4 banks, DRBpointers_main 0xc8240 (fbdev [T])
    ImpactDev* d = new_dev(1);
    CHECK(mode_boot_timing(d));
    CHECK(!d->db32 && d->zbuf);
    CHECK(d->timing.dib_ctl[0] == 0x1bb && d->timing.dib_ctl[1] == 0x37bd && d->timing.dib_ctl[2] == 0x124 &&
          d->timing.dib_ctl[3] == 0x140 && d->timing.drb_size == 0x31e);
    std::printf("layout: 1 RSS PROM %s, DIB %#x/%#x/%#x/%#x drbsize %#x, %u/%u banks\n", layout_name(d->db32, d->zbuf),
                d->timing.dib_ctl[0], d->timing.dib_ctl[1], d->timing.dib_ctl[2], d->timing.dib_ctl[3],
                d->timing.drb_size, d->visible_banks, d->total_banks);
    d = new_dev(2);
    CHECK(mode_boot_timing(d));
    CHECK(d->db32 && d->zbuf && d->total_banks == 4 && d->drb_draw == 0xc8240);
    std::printf("layout: 2 RSS PROM %s, DRBpointers_main %#x, %u/%u banks\n", layout_name(d->db32, d->zbuf),
                d->drb_draw, d->visible_banks, d->total_banks);

    // preference order DB32+Z, DB32, Z, single for new sizes
    const abi::DrmModeInfo modes[] = {
        drm(25175, 640, 16, 96, 48, 480, 10, 2, 33),    drm(40000, 800, 40, 128, 88, 600, 1, 4, 23),
        drm(65000, 1024, 24, 136, 160, 768, 3, 6, 29),  drm(108000, 1280, 48, 112, 248, 1024, 1, 3, 38),
        drm(108000, 1152, 64, 128, 256, 864, 1, 3, 32), drm(162000, 1600, 64, 192, 304, 1200, 1, 3, 46),
        drm(154000, 1920, 48, 32, 80, 1200, 3, 6, 26),  drm(148500, 1920, 88, 44, 148, 1080, 4, 5, 36),
    };
    for (uint32_t rss = 1; rss <= 2; rss++)
        for (const abi::DrmModeInfo& m : modes) {
            d = new_dev(rss);
            d->mode_set = true, d->width = 1, d->height = 1;
            bool db32 = false, z = false;
            VfcError why = VfcError::kNone;
            const bool want = expect_layout(m, rss, 0, db32, z, why);
            const bool got = mode_set(d, m);
            CHECK(got == want);
            if (got) CHECK(d->db32 == db32 && d->zbuf == z);
            std::printf("layout: %u RSS %ux%u %u kHz: %s", rss, m.width, m.height, m.clock_khz,
                        got ? layout_name(d->db32, d->zbuf) : "refused");
            if (!got)
                std::printf(" (%s)", why == VfcError::kTiming   ? "timing"
                                     : why == VfcError::kLayout ? "layout"
                                                                : "other");
            if (got) std::printf(", %u/%u banks, DRB main %#x", d->visible_banks, d->total_banks, d->drb_draw);
            std::printf("\n");
        }

    // same size: the PROM's layout before the first mode set (1 RSS Z, not the preferred DB32), then the current one
    d = new_dev(1);
    const abi::DrmModeInfo m72 = drm(135000, 1280, 16, 144, 248, 1024, 1, 3, 38);
    CHECK(mode_set(d, m72));
    CHECK(!d->db32 && d->zbuf && g.did_layouts.empty() && g.fifo.empty());
    CHECK(mode_set(d, drm(108000, 1280, 48, 112, 248, 1024, 1, 3, 38)));
    CHECK(!d->db32 && d->zbuf && g.fifo.empty());
}

// ---------------------------------------------------------------- MgrasSetTiming sequences
size_t find_op(const std::string& op, size_t from = 0) {
    for (size_t i = from; i < g.ops.size(); i++)
        if (g.ops[i] == op) return i;
    return ~size_t{0};
}

void test_set_timing() {
    // new size: the non-X path
    ImpactDev* d = new_dev(2);
    d->blanked = false;
    const abi::DrmModeInfo m = drm(65000, 1024, 24, 136, 160, 768, 3, 6, 29);
    CHECK(mode_set(d, m));
    const VfcOut& o = d->timing;
    CHECK(g.wait_idles == 1 && g.ops[0] == "slots_sync" && g.ops[1] == "idle");
    CHECK(g.dib.size() >= 2 && g.dib[0] == std::make_pair(uint8_t{0x20}, 0u) &&
          g.dib[1] == std::make_pair(uint8_t{0x0c}, 0u));
    CHECK(g.clockcfg.size() == 2 && g.clockcfg[0] == kChip.clk_pll && g.clockcfg[1] == kChip.clk_run);
    CHECK(g.dac.size() == 4 && g.dac[0] == std::make_pair(uint8_t{0x0c}, o.pll[0]) &&
          g.dac[1] == std::make_pair(uint8_t{0x0f}, o.pll[1]) && g.dac[2] == std::make_pair(uint8_t{0x09}, o.pll[2]) &&
          g.dac[3] == std::make_pair(uint8_t{4}, uint8_t{0xff}));
    CHECK(g.sleep_ms == 101);
    // PCD: 65 MHz takes the 100 MHz row {01 00 00 25 04 02 03}, LSB first, latch on the last bit
    static const uint8_t kRow[7] = {0x01, 0x00, 0x00, 0x25, 0x04, 0x02, 0x03};
    bool pcd_ok = g.pcd.size() == 56;
    for (uint32_t i = 0; pcd_ok && i < 56; i++) pcd_ok = g.pcd[i] == ((kRow[i / 8] >> (i % 8) & 1) | (i == 55 ? 2 : 0));
    CHECK(pcd_ok);
    CHECK(g.vc3.size() >= 2 && g.vc3[0] == std::make_pair(uint8_t{kVc3Config}, uint16_t{1}) &&
          g.vc3[1] == std::make_pair(uint8_t{kVc3Config}, uint16_t{3}));
    CHECK(g.sram.size() == 2 && g.sram[0].first == 0 && g.sram[1].first == kVc3FrameTabSram);
    CHECK(g.sram[0].second == std::vector<uint16_t>(o.lineseq.data(), o.lineseq.data() + o.lineseq.size()));
    CHECK(g.sram[1].second == std::vector<uint16_t>(o.frametab.data(), o.frametab.data() + o.frametab.size()));
    CHECK(g.did_layouts.size() == 1 && g.did_layouts[0] == 768);
    auto has_vc3 = [](uint8_t r, uint16_t v) {
        return std::find(g.vc3.begin(), g.vc3.end(), std::make_pair(r, v)) != g.vc3.end();
    };
    CHECK(has_vc3(kVc3FrameTab, kVc3FrameTabSram) && has_vc3(kVc3ScanLen, static_cast<uint16_t>(1024 << 5)));
    CHECK(has_vc3(kVc3DidFrame0, 0x111) && has_vc3(kVc3DidFrame1, 0x222) && has_vc3(kVc3DisplayCtl, 0));
    CHECK(g.fifo.size() == 2 && g.fifo[0] == wr_rss(kRssDrbSize, o.drb_size) &&
          g.fifo[1] == wr_rss(kRssDrbPointers, o.drb_main));
    CHECK(find_op("wait_fifo") < find_op("fifo"));
    const std::vector<std::pair<uint8_t, uint32_t>> dib = {{0x20, 0},
                                                           {0x0c, 0},
                                                           {0x20, o.ref_ctl},
                                                           {0x08, o.dib_skip},
                                                           {0x00, o.dib_pointer},
                                                           {0x04, o.dib_topscan},
                                                           {0x0c, o.dib_ctl[0] | 0x100},
                                                           {0x10, o.dib_ctl[1]},
                                                           {0x14, o.dib_ctl[2]},
                                                           {0x18, o.dib_ctl[3]}};
    CHECK(g.dib == dib);
    CHECK(find_op("xmap8 8 1") != ~size_t{0} && find_op("xmap8 136 1") != ~size_t{0} &&
          find_op("xmap8 264 72") != ~size_t{0});
    CHECK(find_op("xmap 0 256 " + std::to_string(0x8073f | 1 << 20)) != ~size_t{0});
    CHECK(find_op("fifo") < find_op("xmap8 8 1"));
    CHECK(g.rss_inits == 1 && g.ops.back() == "slots_reset" && g.ops[g.ops.size() - 2] == "rss_init" && find_op("slots_sync") < find_op("fifo"));
    CHECK(d->width == 1024 && d->height == 768 && d->mode_set && d->drb_draw == o.drb_main && d->dib_topscan == 767);
    CHECK(d->base.width == 1024 && d->base.height == 768 && d->base.pitch == 4096 && d->base.bpp == 32 &&
          d->base.fb_bytes == 4096u * 768);
    CHECK(d->db32 == (o.flag >> 17 & 1) && d->zbuf == (o.flag >> 16 & 1) && d->visible_banks == o.visible_banks &&
          d->total_banks == o.total_banks);
    std::printf("timing: 1024x768 65 MHz: PLL %02x %02x %02x, %zu/%zu table words, %s, %zu DCB waits\n", o.pll[0],
                o.pll[1], o.pll[2], o.lineseq.size(), o.frametab.size(), layout_name(d->db32, d->zbuf),
                size_t{g.dcb_waits});

    // same size (X path): no RDRAM geometry, DID layout or DIB pointer, DIBTopScan of the start format at the end
    g.reset_log();
    const uint32_t top = d->dib_topscan;
    CHECK(mode_set(d, drm(78750, 1024, 16, 96, 176, 768, 1, 3, 28)));
    CHECK(g.fifo.empty() && g.did_layouts.empty());
    CHECK(g.dib.size() == 9 && g.dib.back() == std::make_pair(uint8_t{0x04}, top));
    CHECK(g.vc3[1] == std::make_pair(uint8_t{kVc3Config}, uint16_t{3}) && g.rss_inits == 1);

    // boot after a reset (full): the kernel's DID frame tables, RDRAM geometry, no idle wait, no GE hook
    d = new_dev(1);
    CHECK(mode_boot_timing(d));
    CHECK(g.wait_idles == 0 && g.did_layouts.empty() && d->did_frame[0] == 0x500 && d->did_frame[1] == 0x93e);
    CHECK(g.fifo.size() == 2 && !d->mode_set && g.rss_inits == 0);
    CHECK(g.vc3[1] == std::make_pair(uint8_t{kVc3Config}, uint16_t{1})); // 107 MHz

    // the PROM timing with no tables of ours writes nothing
    d = new_dev(2, 1);
    abi::DrmModeInfo p;
    prom_mode(d, p);
    CHECK(p.clock_khz == 129250 && p.refresh_hz == 72 && p.hsync_start == 1310 && p.hsync_end == 1450);
    CHECK(mode_set(d, p) && g.ops.empty() && !d->mode_set);
    d->monitor_id = 2;
    prom_mode(d, p);
    CHECK(p.clock_khz == 107352 && p.refresh_hz == 60);
}

// ---------------------------------------------------------------- EDID builder
struct Dtd {
    uint32_t khz, ha, hfp, hs, hbp, va, vfp, vs, vbp;
    bool interlace = false;
};

void put_dtd(uint8_t* p, const Dtd& t) {
    const uint32_t c = t.khz / 10, hb = t.hfp + t.hs + t.hbp, vb = t.vfp + t.vs + t.vbp;
    p[0] = c & 0xff, p[1] = c >> 8;
    p[2] = t.ha & 0xff, p[3] = hb & 0xff, p[4] = static_cast<uint8_t>((t.ha >> 8) << 4 | hb >> 8);
    p[5] = t.va & 0xff, p[6] = vb & 0xff, p[7] = static_cast<uint8_t>((t.va >> 8) << 4 | vb >> 8);
    p[8] = t.hfp & 0xff, p[9] = t.hs & 0xff, p[10] = static_cast<uint8_t>((t.vfp & 15) << 4 | (t.vs & 15));
    p[11] = static_cast<uint8_t>((t.hfp >> 8) << 6 | (t.hs >> 8) << 4 | (t.vfp >> 4) << 2 | t.vs >> 4);
    p[12] = 0x40, p[13] = 0x2c, p[14] = 0x11, p[15] = p[16] = 0;
    p[17] = static_cast<uint8_t>(0x18 | (t.interlace ? 0x80 : 0));
}

void fix_sum(uint8_t* e) {
    uint8_t s = 0;
    for (int i = 0; i < 127; i++) s = static_cast<uint8_t>(s + e[i]);
    e[127] = static_cast<uint8_t>(-s);
}

std::vector<uint8_t> make_edid(const std::vector<Dtd>& dtds, bool range, uint8_t est1, uint8_t est2) {
    std::vector<uint8_t> e(128, 0);
    const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    std::memcpy(e.data(), hdr, 8);
    e[8] = 0x10, e[9] = 0xac, e[10] = 0x34, e[11] = 0x12;
    e[18] = 1, e[19] = 3, e[20] = 0x0e, e[21] = 34, e[22] = 27, e[23] = 0x78, e[24] = 0xea;
    e[35] = est1, e[36] = est2;
    for (int i = 38; i < 54; i++) e[i] = 1;
    for (size_t k = 0; k < 4; k++) {
        uint8_t* p = &e[54 + k * 18];
        if (k < dtds.size()) {
            put_dtd(p, dtds[k]);
        } else if (range && k == dtds.size()) {
            p[3] = 0xfd, p[5] = 50, p[6] = 160, p[7] = 30, p[8] = 96, p[9] = 17, p[10] = 0, p[11] = 0x0a;
            for (int i = 12; i < 18; i++) p[i] = 0x20;
        } else {
            p[3] = 0x10;
        }
    }
    fix_sum(e.data());
    return e;
}

std::vector<uint8_t> sgi_edid(uint8_t product, uint8_t w, uint8_t h) {
    auto e = make_edid({{108000, 1280, 48, 112, 248, 1024, 1, 3, 38}}, false, 0x21, 0);
    e[8] = 0x4c, e[9] = 0xe9, e[10] = 0x00, e[11] = product, e[0x15] = w, e[0x16] = h;
    fix_sum(e.data());
    return e;
}

uint8_t sum(const uint8_t* e) {
    uint8_t s = 0;
    for (int i = 0; i < 128; i++) s = static_cast<uint8_t>(s + e[i]);
    return s;
}

void set_edid(ImpactDev* d, const std::vector<uint8_t>& e) {
    d->edid.clear();
    (void)d->edid.append(e.data(), e.size());
}

void test_hooks() {
    // 1280x1024@60 preferred, a 1024x768 timing outside the rules (blanking not a multiple of 8), interlaced and
    // too fast timings, 640x480/800x600/1024x768 established, range limits
    const std::vector<Dtd> dtds = {{108000, 1280, 48, 112, 248, 1024, 1, 3, 38},
                                   {65000, 1024, 21, 136, 159, 768, 3, 6, 29},
                                   {202500, 1600, 64, 192, 304, 1200, 1, 3, 46}};
    ImpactDev* d = new_dev(2);
    set_edid(d, make_edid(dtds, true, 0x21, 0x08));
    gpu::Vec<abi::DrmModeInfo> modes;
    hw_get_modes_hook(&d->base, modes);
    bool m1280 = false, m640 = false, m800 = false, m1024 = false, bad = false, cur = false;
    uint32_t pref = 0;
    for (size_t i = 0; i < modes.size(); i++) {
        const abi::DrmModeInfo& m = modes[i];
        std::printf("modes: %ux%u@%u %u kHz%s%s\n", m.width, m.height, m.refresh_hz, m.clock_khz,
                    m.flags & abi::kDrmModeFlagPreferred ? " preferred" : "",
                    m.flags & abi::kDrmModeFlagCurrent ? " current" : "");
        m1280 |= m.width == 1280 && m.height == 1024 && m.refresh_hz == 60;
        m640 |= m.width == 640, m800 |= m.width == 800;
        m1024 |= m.width == 1024 && m.htotal == 1344;
        bad |= (m.width == 1024 && m.htotal == 1340) || m.width == 1600;
        pref += (m.flags & abi::kDrmModeFlagPreferred) != 0;
        cur |= m.width == 1280 && (m.flags & abi::kDrmModeFlagCurrent);
    }
    CHECK(m1280 && m640 && m800 && m1024 && !bad && pref == 1 && cur);

    CHECK(!hw_set_mode_hook(&d->base, 1024, 768, 16));
    CHECK(hw_set_mode_hook(&d->base, 1280, 1024, 32) && g.ops.empty()); // the PROM size: nothing to write
    CHECK(hw_set_mode_hook(&d->base, 1024, 768, 32));
    CHECK(d->width == 1024 && d->timing.htotal == 1344 && g.missing.size() == 1);
    CHECK(!hw_set_mode_hook(&d->base, 1600, 1200, 32));
    CHECK(hw_set_mode_hook(&d->base, 640, 480, 32));
    // 640x480@60 DMT (25.175 MHz) runs on the shipped 640x480_60 format's 25.163040 MHz
    VfcMode v{};
    v.pixclk = 25163040, v.hactive = 640, v.hfp = 16, v.hsync = 96, v.hbp = 48, v.vactive = 480, v.vfp = 10,
    v.vsync = 2, v.vbp = 33;
    v.rss = 2, v.db32 = d->db32, v.zbuf = d->zbuf;
    VfcOut ref;
    CHECK(vfc_compile(v, ref, true, nullptr));
    CHECK(d->timing.achieved_hz == ref.achieved_hz && d->timing.lineseq.size() == ref.lineseq.size());
    CHECK(hw_set_mode_hook(&d->base, 800, 600, 32) && d->width == 800);

    // no EDID: VESA timings
    d = new_dev(1);
    CHECK(hw_set_mode_hook(&d->base, 1152, 864, 32) && d->width == 1152 && g.missing.empty());
    modes.clear();
    hw_get_modes_hook(&d->base, modes);
    CHECK(modes.size() == 1 && modes[0].width == 1280 && (modes[0].flags & abi::kDrmModeFlagPreferred));

    // compile cost of a full table set, for the mode list
    const auto t0 = std::chrono::steady_clock::now();
    VfcOut o;
    for (int i = 0; i < 20; i++) (void)vfc_compile(base_mode(108000000), o, true, nullptr);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 20;
    std::printf("modes: 1280x1024 tables in %.2f ms on the host\n", ms);
}

// ---------------------------------------------------------------- DDC
void load_eeprom(const std::vector<uint8_t>& eeprom, uint32_t polls = 0) {
    g.pcf = emu::Pcf8584{};
    g.pcf.mon.edid = eeprom;
    g.pcf.pin_polls = polls;
    g.ddc_uncredited = g.ddc_wide = 0;
}

void ddc_case(const char* name, const std::vector<uint8_t>& eeprom, bool want, const std::vector<uint8_t>* expect,
              void (*tweak)(emu::Pcf8584&) = nullptr, uint32_t polls = 0) {
    ImpactDev* d = new_dev(2);
    gpu::Vec<uint8_t> out;
    load_eeprom(eeprom, polls);
    if (tweak) tweak(g.pcf);
    const bool ok = ddc_read_edid(d, out);
    bool same = true;
    if (ok && expect) same = out.size() == expect->size() && !std::memcmp(out.data(), expect->data(), expect->size());
    const bool good = ok == want && same && g.pcf.errors.empty() && !g.ddc_uncredited && !g.ddc_wide &&
                      !g.pcf.stop_while_sending && (!ok || !sum(out.data()));
    if (!good) ++g_fail;
    std::printf("ddc: %-34s %s: %s, %zu bytes, %u starts %u restarts %u stops, %u bytes in%s%s\n", name,
                good ? "ok" : "FAIL", ok ? "EDID" : "none", out.size(), g.pcf.starts, g.pcf.restarts, g.pcf.stops,
                g.pcf.bytes_read,
                g.pcf.errors.empty() ? "" : ", model: ", g.pcf.errors.empty() ? "" : g.pcf.errors[0].c_str());
    if (!good) std::printf("ddc:   result %d same %d stop while sending %u\n", ok, same, g.pcf.stop_while_sending);
    if (g.ddc_uncredited || g.ddc_wide)
        std::printf("ddc:   %u accesses without DCB credit, %u wider than 8 bits\n", g.ddc_uncredited, g.ddc_wide);
}

void test_ddc() {
    const auto plain = make_edid({{108000, 1280, 48, 112, 248, 1024, 1, 3, 38}}, true, 0x21, 0x08);
    ddc_case("generic 1280x1024 CRT", plain, true, &plain);
    ddc_case("generic, PIN for 3 polls a byte", plain, true, &plain, nullptr, 3);

    // DPMS feature bit
    {
        auto e = plain;
        e[0x18] |= 0x20;
        fix_sum(e.data());
        ImpactDev* d = new_dev(2);
        gpu::Vec<uint8_t> out;
        load_eeprom(e);
        CHECK(ddc_read_edid(d, out) && d->edid_dpms);
    }

    // extension blocks; the monitor model has no E-DDC segment pointer (0x30): with two extensions the second, which
    // needs segment 1, is dropped
    for (uint8_t ext = 1; ext <= 2; ext++) {
        auto e = plain;
        e[0x7e] = ext;
        fix_sum(e.data());
        for (uint8_t b = 1; b <= ext; b++) {
            std::vector<uint8_t> blk(128, b);
            blk[0] = 0x02, blk[1] = 0x03;
            fix_sum(blk.data());
            e.insert(e.end(), blk.begin(), blk.end());
        }
        const std::vector<uint8_t> want(e.begin(), e.begin() + 256);
        ddc_case(ext == 1 ? "base + 1 extension" : "base + 2 extensions, no segment", e, true, &want);
    }

    // generic with a bad checksum: rejected, as by IRIX
    auto badsum = plain;
    badsum[0x7f] ^= 0x55;
    ddc_case("generic, bad checksum", badsum, false, nullptr);

    // SGI 0x0100 38x29: valid as served; bad checksum accepted with 1280x1024@75 added; header byte 0 rewritten
    const auto sgi = sgi_edid(0x01, 38, 29);
    ddc_case("SGI 0x0100 38x29", sgi, true, &sgi);
    auto sgi_sum = sgi;
    sgi_sum[0x7f] ^= 0x5a;
    auto want = sgi;
    want[0x24] |= 1;
    fix_sum(want.data());
    ddc_case("SGI 0x0100 38x29, bad checksum", sgi_sum, true, &want);
    auto sgi_hdr = sgi;
    sgi_hdr[0] = 0x12;
    ddc_case("SGI 0x0100 38x29, header byte 0 bad", sgi_hdr, true, &want);
    auto sgi_33 = sgi_edid(0x10, 33, 24);
    sgi_33[0x7f] ^= 1;
    auto want33 = sgi_edid(0x10, 33, 24);
    want33[0x24] |= 1;
    fix_sum(want33.data());
    ddc_case("SGI 0x1000 33x24, bad checksum", sgi_33, true, &want33);
    auto sgi_wrong = sgi_edid(0x10, 38, 29);
    sgi_wrong[0x7f] ^= 1;
    ddc_case("SGI 0x1000 38x29 (size mismatch)", sgi_wrong, false, nullptr);
    // mgrasFixupSony24: product 0x0100 with a 48 cm image becomes 0x1100
    const auto sony = sgi_edid(0x01, 48, 31);
    auto want_sony = sony;
    want_sony[0x0b] = 0x11;
    fix_sum(want_sony.data());
    ddc_case("SGI 0x0100 48x31 (Sony 24)", sony, true, &want_sony);

    ddc_case("blank EEPROM", std::vector<uint8_t>(256, 0xff), false, nullptr);
    ddc_case("no device", plain, false, nullptr, [](emu::Pcf8584& p) { p.present = false; });
    // a read that does not start at the header (findStartOfEDID): the EEPROM content rotated by 0x30
    {
        std::vector<uint8_t> rot(128);
        for (uint32_t i = 0; i < 128; i++) rot[(i + 0x30) % 128] = plain[i];
        ddc_case("header at 0x30, realigned", rot, true, &plain);
    }
    // no controller: the echo test fails, nothing else is touched
    {
        ImpactDev* d = new_dev(2);
        Chip c = kChip;
        c.ddc = false;
        d->chip = &c;
        gpu::Vec<uint8_t> out;
        load_eeprom(plain);
        CHECK(!ddc_read_edid(d, out) && g.pcf.starts == 0);
    }
}

} // namespace

int main() {
    std::vector<VofResult> vof;
    test_vof(vof);
    test_pll();
    test_layouts();
    test_set_timing();
    test_hooks();
    test_ddc();
    std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "PASSED", g_fail);
    return g_fail ? 1 : 0;
}
