// Self-test of the fragment shader unit (US) of the R300 to R500 card model: programs encoded by hand from the register
// references (r3xx 1.9, r5xx chapter 8 and US registers), not from the driver's encoders.
// us_model_test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-r300/test/emu.h"
#include <cstdarg>

namespace {

int g_checks = 0, g_failed = 0;
std::string g_error; // the last error of the program

void check(bool ok, const char* f, ...) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    va_list ap;
    va_start(ap, f);
    printf("FAIL ");
    vprintf(f, ap);
    printf("\n");
    va_end(ap);
}
bool near(double a, double b, double e = 1e-6) { return std::fabs(a - b) <= e; }

void reset(emu::UsQuad& q) {
    for (auto& lane : q.t) std::fill(std::begin(lane), std::end(lane), emu::Vec4{});
    g_error.clear();
    q.fail = [](const std::string& s) {
        if (g_error.empty()) g_error = s;
    };
}
bool failed_with(const char* what) { return g_error.find(what) != std::string::npos; }

// --- R300/R400 (r3xx US_TEX_INST, US_ALU_RGB_ADDR, US_ALU_ALPHA_ADDR, US_ALU_RGB_INST, US_ALU_ALPHA_INST) ---

// RGB selects: src0.rgb 0, srcN.rgb 4N, srcN.aaa 12+N, 0.0 20, 1.0 21, srcN.gbr 23+N, srcN.brg 26+N, srcN.abg 29+N
// alpha selects: srcN.r 3N, srcN.a 9+N, 0.0 16, 1.0 17; constants are addresses 32 to 63
constexpr uint32_t kRgb0 = 0, kRgb1 = 4, kRgb2 = 8, kRZero = 20, kROne = 21, kA0 = 9, kA1 = 10, kA2 = 11, kAZero = 16, kAOne = 17;
uint32_t r3_tex(uint32_t src, uint32_t dst, uint32_t id, uint32_t inst) { return src | dst << 6 | id << 11 | inst << 15; }
uint32_t r3_raddr(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t d, uint32_t wmask, uint32_t omask, uint32_t target = 0) {
    return a0 | a1 << 6 | a2 << 12 | d << 18 | wmask << 23 | omask << 26 | target << 29;
}
uint32_t r3_aaddr(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t d, bool wmask, bool omask, uint32_t target = 0, bool w = false) {
    return a0 | a1 << 6 | a2 << 12 | d << 18 | (wmask ? 1u << 23 : 0u) | (omask ? 1u << 24 : 0u) | target << 25 | (w ? 1u << 27 : 0u);
}
// SEL_A 4:0, MOD_A 6:5, SEL_B 11:7, MOD_B 13:12, SEL_C 18:14, MOD_C 20:19, SRCP_OP 22:21, OP 26:23, OMOD 29:27, CLAMP 30
uint32_t r3_inst(uint32_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t omod = 0, bool clamp = false) {
    return a | b << 7 | c << 14 | op << 23 | omod << 27 | (clamp ? 1u << 30 : 0u);
}
// S16E7: sign 23, exponent 22:16 with bias 63, mantissa 15:0
uint32_t s16e7(double v) {
    if (v == 0) return 0;
    int e;
    const double m = std::frexp(std::fabs(v), &e);
    return (v < 0 ? 1u << 23 : 0u) | static_cast<uint32_t>(e - 1 + 63) << 16 | (static_cast<uint32_t>(std::lround((m * 2 - 1) * 65536)) & 0xffff);
}

struct R300Code {
    std::vector<uint32_t> tex, raddr, aaddr, rinst, ainst, consts;
    void alu(uint32_t ra, uint32_t aa, uint32_t ri, uint32_t ai) { raddr.push_back(ra), aaddr.push_back(aa), rinst.push_back(ri), ainst.push_back(ai); }
    emu::R300Prog prog() const {
        return {tex.data(), raddr.data(), aaddr.data(), rinst.data(), ainst.data(), static_cast<uint32_t>(tex.size()), static_cast<uint32_t>(raddr.size()),
                consts.data(), static_cast<uint32_t>(consts.size() / 4)};
    }
};
// the last instruction: t[src] to all components of target A
void r3_out(R300Code& c, uint32_t src) { c.alu(r3_raddr(src, 0, 0, 0, 0, 7), r3_aaddr(src, 0, 0, 0, false, true), r3_inst(0, kRgb0, kROne, kRZero), r3_inst(0, kA0, kAOne, kAZero)); }

// Two indirection levels, the second level's lookup depends on the first level's ALU, through the card's registers
void test_r300_levels() {
    emu::Card card;
    card.chip = emu::Card::kRv350;
    card.error = [](const std::string& s) { g_error = "card: " + s; };
    emu::UsQuad q;
    reset(q);
    auto set = [&](uint32_t off, uint32_t v) { card.reg[off / 4] = v; };
    // level 2: TEX 0 t1 = unit 0 (t0); ALU 0 t2 = t1 * c0. Level 3: TEX 1 t3 = unit 1 (t2); ALU 1 target A = t3.
    set(0x4620, r3_tex(0, 1, 0, 1)), set(0x4624, r3_tex(2, 3, 1, 1));
    set(0x46c0, r3_raddr(1, 32, 0, 2, 7, 0)), set(0x47c0, r3_aaddr(1, 32, 0, 2, true, false));
    set(0x48c0, r3_inst(0, kRgb0, kRgb1, kRZero)), set(0x49c0, r3_inst(0, kA0, kA1, kAZero));
    set(0x46c4, r3_raddr(3, 0, 0, 0, 0, 7)), set(0x47c4, r3_aaddr(3, 0, 0, 0, false, true));
    set(0x48c4, r3_inst(0, kRgb0, kROne, kRZero)), set(0x49c4, r3_inst(0, kA0, kAOne, kAZero));
    const double c0[4] = {0.5, 0.25, 2, 1};
    for (int k = 0; k < 4; ++k) card.poke(0x4c00 + 4 * k, s16e7(c0[k]), false);
    set(0x4600, 1 | 8);                                    // NLEVEL 1: levels 2 and 3, FIRST_TEX
    set(0x4618, 0 | 0 << 6 | 0 << 12 | 0 << 17);           // level 2: ALU 0, one; TEX 0, one
    set(0x461c, 1 | 0 << 6 | 1 << 12 | 0 << 17 | 1 << 22); // level 3: ALU 1, TEX 1, RGBA_OUT
    set(0x4608, 1 << 6 | 1 << 18);                         // two ALU and two TEX instructions
    set(0x4604, 3), set(0x46a4, 0), set(0x46a8, 15), set(0x46ac, 15), set(0x46b0, 15), set(0x46b4, 0);
    emu::R300Prog p;
    check(card.us_prog(p) && g_error.empty(), "R300 levels: us_prog %s", g_error.c_str());
    check(p.levels.size() == 2 && p.levels[0].ntex == 1 && p.levels[1].tex == 1 && p.levels[1].alu == 1 && p.levels[1].rgba_out && !p.levels[0].rgba_out,
          "R300 levels: decoded levels");
    check(p.temps == 4 && p.targets == 1 && !p.w, "R300 levels: PIXSIZE, targets, W");
    q.sample = [](uint32_t u, uint32_t op, const emu::Vec4* c, emu::Vec4* o) {
        check(op == 1, "R300 levels: LD, op %u", op);
        for (int l = 0; l < emu::kLanes; ++l)
            for (int k = 0; k < 4; ++k) o[l].v[k] = u == 0 ? 2 * c[l].v[k] : c[l].v[k] + 0.1 * (k + 1);
    };
    for (int l = 0; l < emu::kLanes; ++l)
        for (int k = 0; k < 4; ++k) q.t[l][0].v[k] = 0.1 * (l + 1) + 0.01 * k;
    emu::us_r300(p, q);
    check(g_error.empty(), "R300 levels: %s", g_error.c_str());
    for (int l = 0; l < emu::kLanes; ++l)
        for (int k = 0; k < 4; ++k) {
            const double want = 2 * q.t[l][0].v[k] * c0[k] + 0.1 * (k + 1);
            check(near(q.out[l].v[k], want, 1e-4), "R300 levels: lane %d component %d %f, want %f", l, k, q.out[l].v[k], want);
        }
    // a lookup that depends on a lookup of its own level
    set(0x4628, r3_tex(3, 4, 1, 1)), set(0x461c, card.R(0x461c) | 1 << 17), set(0x4608, 1 << 6 | 2 << 18), set(0x4604, 4);
    reset(q), check(card.us_prog(p), "R300 levels: us_prog");
    emu::us_r300(p, q);
    check(failed_with("own indirection level"), "R300 levels: dependent lookup within a level: %s", g_error.c_str());
    // RGBA_OUT missing in the level that writes target A
    set(0x461c, (card.R(0x461c) & ~(1u << 22)) & ~(1u << 17)), set(0x4608, 1 << 6 | 1 << 18), set(0x4604, 3);
    reset(q), card.us_prog(p), emu::us_r300(p, q);
    check(failed_with("RGBA_OUT"), "R300 levels: RGBA_OUT: %s", g_error.c_str());
    // t3 beyond PIXSIZE 2
    set(0x461c, card.R(0x461c) | 1 << 22), set(0x4604, 2);
    reset(q), card.us_prog(p), emu::us_r300(p, q);
    check(failed_with("beyond US_PIXSIZE"), "R300 levels: PIXSIZE: %s", g_error.c_str());
    // c1, never loaded
    set(0x4604, 3), set(0x46c0, r3_raddr(1, 33, 0, 2, 7, 0));
    reset(q), card.us_prog(p), emu::us_r300(p, q);
    check(failed_with("not loaded"), "R300 levels: constant not loaded: %s", g_error.c_str());
}

void test_r300_kil() {
    emu::UsQuad q;
    reset(q);
    R300Code c;
    c.tex = {r3_tex(0, 0, 0, 2)}; // TEXKILL t0
    r3_out(c, 1);
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{0.5, 0.5, l == 1 ? -0.25 : 0.5, l == 3 ? -1e-6 : 0}};
    q.sample = [](uint32_t, uint32_t, const emu::Vec4*, emu::Vec4*) { check(false, "R300 KIL: no lookup"); };
    emu::us_r300(c.prog(), q);
    check(g_error.empty(), "R300 KIL: %s", g_error.c_str());
    check(!q.killed[0] && q.killed[1] && !q.killed[2] && q.killed[3], "R300 KIL: killed %d %d %d %d", q.killed[0], q.killed[1], q.killed[2], q.killed[3]);
}

void test_r300_cmp_cnd() {
    emu::UsQuad q;
    reset(q);
    R300Code c;
    // RGB CMP (C >= 0) ? 1 : 0 of t0; alpha CND (C > 0.5) ? 1 : 0 of t0.a; to target A
    c.alu(r3_raddr(0, 0, 0, 0, 0, 7), r3_aaddr(0, 0, 0, 0, false, true), r3_inst(8, kROne, kRZero, kRgb0), r3_inst(5, kAOne, kAZero, kA0));
    const double v[4] = {-1, 0, 0.5, 0.75};
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{v[l], -v[l], v[l], v[l]}};
    emu::us_r300(c.prog(), q);
    check(g_error.empty(), "R300 CMP/CND: %s", g_error.c_str());
    for (int l = 0; l < emu::kLanes; ++l) {
        check(q.out[l].v[0] == (v[l] >= 0 ? 1 : 0) && q.out[l].v[1] == (-v[l] >= 0 ? 1 : 0), "R300 CMP: lane %d %f %f", l, q.out[l].v[0], q.out[l].v[1]);
        check(q.out[l].v[3] == (v[l] > 0.5 ? 1 : 0), "R300 CND: lane %d %f", l, q.out[l].v[3]);
    }
    // the other way round: RGB CND, alpha CMP
    reset(q);
    c = {};
    c.alu(r3_raddr(0, 0, 0, 0, 0, 7), r3_aaddr(0, 0, 0, 0, false, true), r3_inst(7, kROne, kRZero, kRgb0), r3_inst(6, kAOne, kAZero, kA0));
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{v[l], v[l], v[l], v[l]}};
    emu::us_r300(c.prog(), q);
    for (int l = 0; l < emu::kLanes; ++l)
        check(q.out[l].v[2] == (v[l] > 0.5 ? 1 : 0) && q.out[l].v[3] == (v[l] >= 0 ? 1 : 0), "R300 CND/CMP: lane %d %f %f", l, q.out[l].v[2], q.out[l].v[3]);
}

void test_r300_swizzles() {
    emu::UsQuad q;
    reset(q);
    R300Code c;
    c.alu(r3_raddr(0, 0, 0, 2, 7, 0), r3_aaddr(0, 0, 0, 0, false, false), r3_inst(0, 23, kROne, kRZero), r3_inst(0, kAZero, kAZero, kAZero)); // t2 = t0.gbr
    c.alu(r3_raddr(1, 0, 0, 3, 7, 0), r3_aaddr(0, 0, 0, 0, false, false), r3_inst(0, 27, kROne, kRZero), r3_inst(0, kAZero, kAZero, kAZero)); // t3 = src1.brg = t0.brg
    c.alu(r3_raddr(0, 0, 0, 4, 7, 0), r3_aaddr(1, 0, 0, 0, false, false), r3_inst(0, 29, kROne, kRZero), r3_inst(0, kAZero, kAZero, kAZero)); // t4 = (t1.a, t0.b, t0.g)
    r3_out(c, 0);
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{0.1, 0.2, 0.3, 0.4}}, q.t[l][1] = {{0.5, 0.6, 0.7, 0.8}};
    emu::us_r300(c.prog(), q);
    check(g_error.empty(), "R300 swizzles: %s", g_error.c_str());
    const double want[3][3] = {{0.2, 0.3, 0.1}, {0.3, 0.1, 0.2}, {0.8, 0.3, 0.2}};
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) check(near(q.t[0][2 + i].v[k], want[i][k], 1e-5), "R300 swizzle %d component %d: %f, want %f", i, k, q.t[0][2 + i].v[k], want[i][k]);
}

// D2A, SOP of EX2 and RCP, target B, depth, fp24
void test_r300_outputs() {
    emu::UsQuad q;
    reset(q);
    R300Code c;
    // target B: rgb D2A t0.r * t1.r + t0.g * t1.g + t2.b, alpha EX2 t0.a; target A: SOP of RCP t0.a, alpha and W the same
    c.alu(r3_raddr(0, 1, 2, 0, 0, 7, 1), r3_aaddr(0, 0, 0, 0, false, true, 1), r3_inst(3, kRgb0, kRgb1, kRgb2), r3_inst(8, kA0, kAZero, kAZero));
    c.alu(r3_raddr(0, 0, 0, 0, 0, 7, 0), r3_aaddr(0, 0, 0, 0, false, true, 0, true), r3_inst(10, kRZero, kRZero, kRZero), r3_inst(10, kA0, kAZero, kAZero));
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{0.25, 0.5, 0.75, 3.0 + l}}, q.t[l][1] = {{2, 4, 8, 1}}, q.t[l][2] = {{9, 9, 1.0 / 3, 9}};
    emu::R300Prog p = c.prog();
    p.targets = 3, p.w = true;
    emu::us_r300(p, q);
    check(g_error.empty(), "R300 outputs: %s", g_error.c_str());
    for (int l = 0; l < emu::kLanes; ++l) {
        const double d2a = emu::fp24(0.25 * 2 + 0.5 * 4 + emu::fp24(1.0 / 3)), rcp = emu::fp24(1 / (3.0 + l));
        for (int k = 0; k < 3; ++k) check(q.mrt[0][l].v[k] == d2a, "R300 D2A: lane %d %.9f, want %.9f", l, q.mrt[0][l].v[k], d2a);
        check(q.mrt[0][l].v[3] == emu::fp24(std::exp2(3.0 + l)), "R300 EX2: lane %d", l);
        for (int k = 0; k < 4; ++k) check(q.out[l].v[k] == rcp, "R300 SOP/RCP: lane %d component %d", l, k);
        check(q.depth[l] == rcp, "R300 W: lane %d", l);
    }
    check(emu::fp24(1.0 / 3) != 1.0 / 3 && std::fabs(emu::fp24(1.0 / 3) - 1.0 / 3) <= 0x1p-18, "fp24 of 1/3");
    // the same program without the W in US_W_FMT, and with target B unused
    reset(q), p.w = false, emu::us_r300(p, q);
    check(failed_with("render target 1") || failed_with("depth"), "R300 outputs: unexpected outputs: %s", g_error.c_str());
}

// --- R500 (r5xx US_CMN_INST, US_ALU_*, US_TEX_*) ---

// swizzles: R 0, G 1, B 2, A 3, 0 4, 0.5 5, 1 6; modifiers: NEG 1
constexpr uint32_t kSwRgb = 0 | 1 << 3 | 2 << 6, kSwOne = 6 | 6 << 3 | 6 << 6, kSwZero = 4 | 4 << 3 | 4 << 6, kSwAaa = 3 | 3 << 3 | 3 << 6;
struct R500Inst {
    uint32_t w[6] = {};
};
// US_CMN_INST: TYPE 1:0, TEX_SEM_WAIT 2, LAST 8, NOP 9, RGB_WMASK 13:11, ALPHA_WMASK 14, RGB_OMASK 17:15, ALPHA_OMASK 18
uint32_t r5_cmn(uint32_t type, uint32_t wmask, bool awmask, uint32_t omask, bool aomask, bool wait = false, bool last = false, bool nop = false) {
    return type | (wait ? 4u : 0u) | (last ? 1u << 8 : 0u) | (nop ? 1u << 9 : 0u) | wmask << 11 | (awmask ? 1u << 14 : 0u) | omask << 15 | (aomask ? 1u << 18 : 0u);
}
// address n of US_ALU_RGB_ADDR/US_ALU_ALPHA_ADDR: ADDR 7:0, CONST 8; inline constants set bit 7 with CONST clear
uint32_t r5_src(uint32_t n, uint32_t a, bool cst = false) { return (a | (cst ? 1u << 8 : 0u)) << (10 * n); }
// US_ALU_RGB_INST: SEL_A 1:0, SWIZ_A 10:2, MOD_A 12:11, SEL_B 14:13, SWIZ_B 23:15, MOD_B 25:24, OMOD 28:26, TARGET 30:29
uint32_t r5_rgb(uint32_t sa, uint32_t wa, uint32_t ma, uint32_t sb, uint32_t wb, uint32_t mb, uint32_t target = 0) {
    return sa | wa << 2 | ma << 11 | sb << 13 | wb << 15 | mb << 24 | target << 29;
}
// US_ALU_ALPHA_INST: OP 3:0, ADDRD 10:4, SEL_A 13:12, SWIZ_A 16:14, MOD_A 18:17, SEL_B 20:19, SWIZ_B 23:21, MOD_B 25:24,
// OMOD 28:26, TARGET 30:29, W_OMASK 31
uint32_t r5_alpha(uint32_t op, uint32_t d, uint32_t sa, uint32_t wa, uint32_t ma, uint32_t sb, uint32_t wb, uint32_t mb, uint32_t target = 0, bool w = false) {
    return op | d << 4 | sa << 12 | wa << 14 | ma << 17 | sb << 19 | wb << 21 | mb << 24 | target << 29 | (w ? 1u << 31 : 0u);
}
// US_ALU_RGBA_INST: RGB_OP 3:0, ADDRD 10:4, RGB_SEL_C 13:12, SWIZ_C 22:14, MOD_C 24:23, ALPHA_SEL_C 26:25, ALPHA_SWIZ_C 29:27, ALPHA_MOD_C 31:30
uint32_t r5_rgba(uint32_t op, uint32_t d, uint32_t sc, uint32_t wc, uint32_t mc, uint32_t asc, uint32_t awc, uint32_t amc) {
    return op | d << 4 | sc << 12 | wc << 14 | mc << 23 | asc << 25 | awc << 27 | amc << 30;
}
emu::R500Prog r5_prog(const std::vector<R500Inst>& v) { return {v.front().w, 0, static_cast<uint32_t>(v.size() - 1), nullptr, 0}; }

void test_r500() {
    emu::UsQuad q;
    reset(q);
    std::vector<R500Inst> v(6);
    // 0: TEX t5 = unit 2 (t0) with LOD and UNSCALED (US_TEX_INST: TEX_ID 19:16, INST 24:22, ACQUIRE 25, UNSCALED 27;
    // US_TEX_ADDR: SRC 6:0, SRC swizzles 15:8, DST 22:16, DST swizzles 31:24)
    v[0].w[0] = r5_cmn(3, 7, true, 0, false, true);
    v[0].w[1] = 2u << 16 | 5u << 22 | 1u << 25 | 1u << 27;
    v[0].w[2] = 0 | (0 | 1 << 2 | 2 << 4 | 3 << 6) << 8 | 5u << 16 | (0u | 1 << 2 | 2 << 4 | 3 << 6) << 24;
    // 1: t1.rgb = MDH of t0 (topright - topleft: B = -1), t1.a = MDV of t0.a (bottomleft - topleft); waits for t5
    v[1].w[0] = r5_cmn(0, 7, true, 0, false, true);
    v[1].w[1] = r5_src(0, 0), v[1].w[2] = r5_src(0, 0);
    v[1].w[3] = r5_rgb(0, kSwRgb, 0, 0, kSwOne, 1);
    v[1].w[4] = r5_alpha(15, 1, 0, 3, 0, 0, 6, 1);
    v[1].w[5] = r5_rgba(11, 1, 0, kSwRgb, 0, 0, 3, 0);
    // 2: t2.a = SIN of the inline constant 0.25 (exponent 5, mantissa 0), t2.rgb = SOP
    v[2].w[0] = r5_cmn(0, 7, true, 0, false);
    v[2].w[2] = r5_src(0, 0x80 | 5 << 3);
    v[2].w[3] = r5_rgb(0, kSwZero, 0, 0, kSwZero, 0);
    v[2].w[4] = r5_alpha(12, 2, 0, 3, 0, 0, 4, 0);
    v[2].w[5] = r5_rgba(10, 2, 0, kSwZero, 0, 0, 4, 0);
    // 3: t3.a = COS of 0.125 (exponent 4); t3.rgb = 480 (0x7f) * 2^-9 (denormal 0x01) + 2^-10 (0x00)
    v[3].w[0] = r5_cmn(0, 7, true, 0, false);
    v[3].w[1] = r5_src(0, 0x80 | 0x7f) | r5_src(1, 0x80 | 0x01) | r5_src(2, 0x80);
    v[3].w[2] = r5_src(0, 0x80 | 4 << 3);
    v[3].w[3] = r5_rgb(0, kSwRgb, 0, 1, kSwRgb, 0);
    v[3].w[4] = r5_alpha(13, 3, 0, 3, 0, 0, 4, 0);
    v[3].w[5] = r5_rgba(0, 3, 2, kSwRgb, 0, 0, 4, 0);
    // 4: target A = t1.rgb, t2.a
    v[4].w[0] = r5_cmn(1, 0, false, 7, true);
    v[4].w[1] = r5_src(0, 1), v[4].w[2] = r5_src(0, 2);
    v[4].w[3] = r5_rgb(0, kSwRgb, 0, 0, kSwOne, 0, 0);
    v[4].w[4] = r5_alpha(0, 0, 0, 3, 0, 0, 6, 0, 0);
    v[4].w[5] = r5_rgba(0, 0, 0, kSwZero, 0, 0, 4, 0);
    // 5: target B = t3, W = t3.a
    v[5].w[0] = r5_cmn(1, 0, false, 7, true, true, true);
    v[5].w[1] = r5_src(0, 3), v[5].w[2] = r5_src(0, 3);
    v[5].w[3] = r5_rgb(0, kSwRgb, 0, 0, kSwOne, 0, 1);
    v[5].w[4] = r5_alpha(0, 0, 0, 3, 0, 0, 6, 0, 1, true);
    v[5].w[5] = r5_rgba(0, 0, 0, kSwZero, 0, 0, 4, 0);
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{0.1 * l, 0.2 * l * l, 0.5 - 0.1 * l, 0.03 * l * l + 0.2}};
    uint32_t seen_op = 0, seen_unit = 0;
    q.sample = [&](uint32_t u, uint32_t op, const emu::Vec4* c, emu::Vec4* o) {
        seen_op = op, seen_unit = u;
        for (int l = 0; l < emu::kLanes; ++l) o[l] = {{c[l].v[3], 0, 0, 1}};
    };
    emu::R500Prog p = r5_prog(v);
    p.targets = 3, p.w = true;
    emu::us_r500(p, q);
    check(g_error.empty(), "R500: %s", g_error.c_str());
    check(seen_op == (5 | 8) && seen_unit == 2, "R500 TEX: op %x unit %u", seen_op, seen_unit);
    const double rgb3 = 480 * 0x1p-9 + 0x1p-10, cos3 = static_cast<float>(std::cos(std::numbers::pi / 4));
    for (int l = 0; l < emu::kLanes; ++l) {
        for (int k = 0; k < 3; ++k) {
            const double mdh = static_cast<float>(q.t[1][0].v[k] - q.t[0][0].v[k]);
            check(near(q.out[l].v[k], mdh, 1e-7), "R500 MDH: lane %d component %d %f, want %f", l, k, q.out[l].v[k], mdh);
            check(q.mrt[0][l].v[k] == rgb3, "R500 inline constants: lane %d %.10f, want %.10f", l, q.mrt[0][l].v[k], rgb3);
            check(near(q.t[l][2].v[k], 1, 1e-7), "R500 SOP of SIN: lane %d %f", l, q.t[l][2].v[k]);
        }
        const double mdv = static_cast<float>(q.t[2][0].v[3] - q.t[0][0].v[3]);
        check(near(q.t[l][1].v[3], mdv, 1e-7), "R500 MDV: lane %d %f, want %f", l, q.t[l][1].v[3], mdv);
        check(near(q.out[l].v[3], 1, 1e-7), "R500 SIN: lane %d %f", l, q.out[l].v[3]);
        check(q.mrt[0][l].v[3] == cos3 && q.depth[l] == cos3, "R500 COS and W: lane %d %f %f", l, q.mrt[0][l].v[3], q.depth[l]);
        check(near(q.t[l][5].v[0], q.t[l][0].v[3], 1e-7), "R500 TEX: lane %d", l);
    }
    check(emu::us_inline(0) == 0x1p-10 && emu::us_inline(0x38) == 1 && emu::us_inline(0x78) == 256 && emu::us_inline(0x7f) == 480 &&
              emu::us_inline(0x04) == 0x1p-7 && emu::us_inline(0x08) == 0x1p-6,
          "R500 inline constants of r5xx 8.4.1");
    // MDH of a temporary the previous instruction wrote needs its NOP
    std::vector<R500Inst> u(v.begin() + 1, v.end());
    u[0].w[0] &= ~4u;
    u[1].w[1] = r5_src(0, 1), u[1].w[2] = r5_src(0, 1), u[1].w[5] = (u[1].w[5] & ~15u) | 11; // 2: RGB MDH of t1
    u[1].w[4] = (u[1].w[4] & ~15u) | 8, u[1].w[5] = (u[1].w[5] & ~(3u << 25)) | 0; // alpha EX2 instead of SIN, RGB not SOP
    reset(q), p = r5_prog(u), p.targets = 3, p.w = true;
    emu::us_r500(p, q);
    check(failed_with("without NOP"), "R500 MDH without NOP: %s", g_error.c_str());
    u[0].w[0] |= 1u << 9;
    reset(q), emu::us_r500(p, q);
    check(g_error.empty(), "R500 MDH after NOP: %s", g_error.c_str());
}

// KIL of the R500: the write masks select the components (r5xx 8.5.1)
void test_r500_kil() {
    emu::UsQuad q;
    reset(q);
    std::vector<R500Inst> v(2);
    v[0].w[0] = r5_cmn(3, 0, true, 0, false); // only alpha
    v[0].w[1] = 2u << 22;
    v[1].w[0] = r5_cmn(1, 0, false, 7, true, true, true);
    v[1].w[3] = r5_rgb(0, kSwOne, 0, 0, kSwOne, 0), v[1].w[4] = r5_alpha(0, 0, 0, 6, 0, 0, 6, 0), v[1].w[5] = r5_rgba(0, 0, 0, kSwZero, 0, 0, 4, 0);
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{-1, -1, -1, l == 2 ? -0.5 : 0.5}};
    emu::us_r500(r5_prog(v), q);
    check(g_error.empty(), "R500 KIL: %s", g_error.c_str());
    check(!q.killed[0] && !q.killed[1] && q.killed[2] && !q.killed[3], "R500 KIL: killed %d %d %d %d", q.killed[0], q.killed[1], q.killed[2], q.killed[3]);
    check(q.out[0].v[0] == 1 && q.out[0].v[3] == 1, "R500 KIL: output");
}

// r5xx 8.4.3.1: the RGB unit's A of src0 from the alpha address, the alpha unit's R from the RGB address (mixed_sources);
// OMOD 7 of MAX copies without the clamp (r5xx 8.4.5.1)
void test_r500_sources() {
    emu::UsQuad q;
    reset(q);
    q.mixed_sources = true;
    std::vector<R500Inst> v(1);
    v[0].w[0] = r5_cmn(1, 0, false, 7, true, true, true) | 1u << 19 | 1u << 20; // both clamps set
    v[0].w[1] = r5_src(0, 0), v[0].w[2] = r5_src(0, 1);
    v[0].w[3] = r5_rgb(0, kSwAaa, 0, 0, kSwAaa, 0) | 7u << 26;                        // MAX(src0.aaa, src0.aaa), OMOD disabled
    v[0].w[4] = r5_alpha(3, 0, 0, 0, 0, 0, 0, 0) | 7u << 26;                          // MAX(src0.r, src0.r)
    v[0].w[5] = r5_rgba(5, 0, 0, kSwZero, 0, 0, 4, 0);
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{3, 0, 0, -1}}, q.t[l][1] = {{-2, 0, 0, 5}};
    emu::us_r500(r5_prog(v), q);
    check(g_error.empty(), "R500 sources: %s", g_error.c_str());
    check(q.out[0].v[0] == 5 && q.out[0].v[2] == 5 && q.out[0].v[3] == 3, "R500 mixed sources, OMOD disabled: %f %f", q.out[0].v[0], q.out[0].v[3]);
    reset(q), q.mixed_sources = false;
    for (int l = 0; l < emu::kLanes; ++l) q.t[l][0] = {{3, 0, 0, -1}}, q.t[l][1] = {{-2, 0, 0, 5}};
    emu::us_r500(r5_prog(v), q);
    check(q.out[0].v[0] == -1 && q.out[0].v[3] == -2, "R500 own tables: %f %f", q.out[0].v[0], q.out[0].v[3]);
    v[0].w[5] = (v[0].w[5] & ~15u) | 0; // MAD with OMOD disabled
    reset(q), emu::us_r500(r5_prog(v), q);
    check(failed_with("output modifier disabled"), "R500 OMOD 7 of MAD: %s", g_error.c_str());
}

// LD, LODBIAS, LOD, DXDY and UNSCALED of Card::sample on a texture of four levels of distinct red
void test_sample() {
    for (const emu::Card::Chip chip : {emu::Card::kRv350, emu::Card::kRv515}) {
        emu::Card card;
        card.chip = chip;
        card.vram.assign(1u << 16, 0);
        card.error = [](const std::string& s) { g_error = "card: " + s; };
        g_error.clear();
        auto set = [&](uint32_t off, uint32_t v) { card.reg[off / 4] = v; };
        set(0x4104, 1);
        set(0x4400, 1u << 9 | 1u << 11 | 1u << 13);             // TX_FILTER0: repeat, point, nearest level
        set(0x4440, 0);                                          // TX_FILTER1: no bias
        set(0x4480, 7u | 7u << 11 | 3u << 26);                   // TX_FORMAT0: 8x8, four levels
        set(0x44c0, 12u | 0u << 12 | 1u << 15 | 2u << 18 | 3u << 9); // TX_FORMAT1: 32 bits, R, G, B, A
        set(0x4500, 0), set(0x4540, 0x1000);
        check(card.latch(0), "sample: latch %s", g_error.c_str());
        const emu::Card::Unit& t = card.unit[0];
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t y = 0; y < (8u >> l); ++y)
                for (uint32_t x = 0; x < (8u >> l); ++x) {
                    const uint32_t texel = 64 * l + 10;
                    memcpy(&card.vram[0x1000 + t.off[l] + y * t.pitch[l] + x * 4], &texel, 4);
                }
        auto level = [&](uint32_t op, double w, bool unscaled = false, double slope = 0) {
            std::vector<emu::Vec4> c(3 * emu::kLanes);
            const double sc = unscaled ? 8 : 1;
            for (int l = 0; l < emu::kLanes; ++l) {
                c[l] = {{(0.3 + 0.125 * (l & 1)) * sc, (0.3 + 0.125 * (l >> 1)) * sc, 0, w}};
                c[emu::kLanes + l] = {{slope * sc, 0, 0, 0}}, c[2 * emu::kLanes + l] = {{0, slope * sc, 0, 0}};
            }
            emu::Vec4 o[emu::kLanes];
            card.sample(0, op | (unscaled ? 8 : 0), c.data(), o);
            return static_cast<int>(std::lround((o[0].v[0] * 255 - 10) / 64));
        };
        const char* name = chip == emu::Card::kRv350 ? "RV350" : "RV515";
        check(level(1, 0) == 0, "%s sample LD", name);
        check(level(4, 2) == 2 && level(4, 1) == 1, "%s sample LODBIAS", name);
        if (chip == emu::Card::kRv515) {
            check(level(5, 3) == 3 && level(5, 1.2) == 1, "%s sample LOD", name);
            check(level(6, 0, false, 0.5) == 2, "%s sample DXDY", name);
            check(level(1, 0, true) == 0 && level(4, 1, true) == 1, "%s sample UNSCALED", name);
        }
        check(g_error.empty(), "%s sample: %s", name, g_error.c_str());
    }
}

} // namespace

int main() {
    test_r300_levels();
    test_r300_kil();
    test_r300_cmp_cnd();
    test_r300_swizzles();
    test_r300_outputs();
    test_r500();
    test_r500_kil();
    test_r500_sources();
    test_sample();
    printf("US MODEL TEST %s (%d checks, %d failed)\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
