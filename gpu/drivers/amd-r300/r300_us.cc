// amd-r300: fragment programs of the fixed-function state, R300 and R500 instruction words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-r300/r300_us.h"

namespace fb::r300::us {

using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;

namespace {

// Registers of the two source slot tables (RGB_ADDR and ALPHA_ADDR), -1: free
struct Slots {
    int16_t part[2][3] = {{-1, -1, -1}, {-1, -1, -1}};
};
enum Part : uint8_t { kRgbPart, kAlphaPart };

int16_t code(const Arg& a) { return static_cast<int16_t>(a.kind == kConst ? 0x100 | a.index : a.index); }
bool reg(const Arg& a) { return a.kind == kTemp || a.kind == kConst; }
// The tables an input reads, bit 0 RGB_ADDR, bit 1 ALPHA_ADDR: alpha components come from ALPHA_ADDR, red, green and
// blue from RGB_ADDR, in both units and on both generations (r5xx 8.4.3.1, r3xx US_ALU_RGB_INST, US_ALU_ALPHA_INST)
uint8_t parts_of(const Arg& a, Part own) {
    if (a.swz != kSwzAny) return a.swz == kAaa ? 2u : 1u;
    uint8_t m = 0;
    for (uint32_t i = 0; i < (own == kRgbPart ? 3u : 1u); ++i) {
        const uint32_t c = a.sel >> 3 * i & 7u;
        m |= c < 3 ? 1u : c == 3 ? 2u : 0u;
    }
    return m;
}

bool place(Slots& s, Part p, int16_t c, int fixed, uint8_t& slot) {
    if (fixed >= 0) {
        if (s.part[p][fixed] != -1 && s.part[p][fixed] != c) return false;
        s.part[p][fixed] = c, slot = static_cast<uint8_t>(fixed);
        return true;
    }
    for (uint8_t i = 0; i < 3; ++i)
        if (s.part[p][i] == c) return slot = i, true;
    for (uint8_t i = 0; i < 3; ++i)
        if (s.part[p][i] == -1) return s.part[p][i] = c, slot = i, true;
    return false;
}
// A register in the tables of parts (bit 0 RGB, bit 1 alpha), in one slot of both if it takes both
bool place_parts(Slots& s, uint8_t parts, int16_t c, uint8_t& slot) {
    if (parts != 3u) return place(s, parts == 2u ? kAlphaPart : kRgbPart, c, -1, slot);
    auto fits = [&](uint8_t i) { return (s.part[0][i] == -1 || s.part[0][i] == c) && (s.part[1][i] == -1 || s.part[1][i] == c); };
    for (int pass = 0; pass < 2; ++pass) // a slot that has it already first
        for (uint8_t i = 0; i < 3; ++i)
            if (fits(i) && (pass || s.part[0][i] == c || s.part[1][i] == c)) return s.part[0][i] = s.part[1][i] = c, slot = i, true;
    return false;
}

// Slots of the inputs a, b, c of a half; own: the table of its presubtract
bool place_half(Slots& s, const Half& h, Part own, uint8_t* slot) {
    if (!h.used()) return true;
    if (h.pre != kNoPre) {
        uint8_t dummy;
        if (!place(s, own, code(h.p0), 0, dummy)) return false;
        if (h.pre != kBias && h.pre != kInv && !place(s, own, code(h.p1), 1, dummy)) return false;
    }
    const Arg* in[3] = {&h.a, &h.b, &h.c};
    // MDH and MDV take A and C from src0 of their unit's table, whatever the selects say (r5xx US_OP_RGB_MDH)
    const bool md = h.op == kMdh || h.op == kMdv;
    if (md && (!reg(h.a) || !place(s, own, code(h.a), 0, slot[0]))) return false;
    for (int i = md ? 1 : 0; i < 3; ++i)
        if (reg(*in[i]) && !place_parts(s, parts_of(*in[i], own), code(*in[i]), slot[i])) return false;
    return true;
}

bool allocate(const Alu& a, Slots& s, uint8_t* rgb_slot, uint8_t* alpha_slot) {
    s = Slots{};
    return place_half(s, a.rgb, kRgbPart, rgb_slot) && place_half(s, a.alpha, kAlphaPart, alpha_slot);
}

bool reads(const Half& h, uint8_t t) {
    auto is = [t](const Arg& a) { return a.kind == kTemp && a.index == t; };
    if (h.used() && (h.op == kMdh || h.op == kMdv) && is(h.a)) return true;
    return h.pre != kNoPre && (is(h.p0) || (h.pre != kBias && h.pre != kInv && is(h.p1)));
}
// The next instruction's presubtract, MDH or MDV reads a register this one writes (r3xx US_ALU_RGB_INST.NOP, r5xx 8.4.2,
// US_OP_RGB_MDH)
bool needs_nop(const Alu& a, const Alu* next) {
    if (!next) return false;
    const Half* half[2] = {&a.rgb, &a.alpha};
    for (const Half* w : half)
        if (w->dst != 0xff && (reads(next->rgb, w->dst) || reads(next->alpha, w->dst))) return true;
    return false;
}

// --- The program of the fixed-function state ---

constexpr uint32_t kResult0 = kCoord0 + abi::kPipeFixedUnits, kScratch0 = kResult0 + 2, kScratches = 5;

struct HalfList {
    Half op[kScratches + 2];
    uint32_t n = 0;
    void add(const Half& h) { op[n++] = h; }
};

Half mad(const Arg& a, const Arg& b, const Arg& c, uint8_t dst) {
    Half h;
    h.a = a, h.b = b, h.c = c, h.dst = dst;
    return h;
}

struct Unit {
    Program& p;
    const abi::PipeTexEnv& e;
    uint32_t unit;
    uint32_t prev;      // temporary of the previous result
    uint32_t constant;  // of the environment colour, ~0u: none yet
    uint32_t scratch = kScratch0;

    uint32_t env_const() {
        if (constant == ~0u) constant = p.add_const(e.constant);
        return constant;
    }
    // Argument i of the half, complemented operands as such
    Arg arg(bool alpha, uint32_t i, bool& complement) {
        const uint32_t s = alpha ? e.src_a[i] : e.src_rgb[i], o = alpha ? e.operand_a[i] : e.operand_rgb[i];
        const auto src = static_cast<PipeEnvSrc>(s);
        const uint8_t swz = alpha || o >= static_cast<uint32_t>(PipeEnvOperand::kAlpha) ? kAaa : kRgb;
        complement = o & 1u;
        if (src == PipeEnvSrc::kConstant) return cnst(env_const(), swz);
        if (src == PipeEnvSrc::kPrimary) return temp(kPrimary, swz);
        if (src == PipeEnvSrc::kPrevious) return temp(prev, swz);
        const uint32_t t = src >= PipeEnvSrc::kTexture0 ? s - static_cast<uint32_t>(PipeEnvSrc::kTexture0) : unit;
        return temp(kCoord0 + (t < abi::kPipeFixedUnits ? t : unit), swz);
    }

    // The ops of one half into l, the result into dst
    void half(bool alpha, uint32_t dst, HalfList& l) {
        auto op = static_cast<PipeEnvOp>(alpha ? e.op_a : e.op_rgb);
        if (alpha && (op == PipeEnvOp::kDot3Rgb || op == PipeEnvOp::kDot3Rgba)) op = PipeEnvOp::kReplace; // not an alpha mode
        scratch = kScratch0; // the halves have channels of their own
        const uint32_t n = op == PipeEnvOp::kReplace ? 1u : op == PipeEnvOp::kInterpolate ? 3u : 2u;
        const uint8_t natural = alpha ? kAaa : kRgb;
        Arg a[3];
        bool comp[3] = {}, plain[3] = {};
        uint32_t ncomp = 0;
        for (uint32_t i = 0; i < n; ++i) a[i] = arg(alpha, i, comp[i]), ncomp += comp[i];
        const bool own_pre = op == PipeEnvOp::kAddSigned || op == PipeEnvOp::kInterpolate || op == PipeEnvOp::kDot3Rgb ||
                             op == PipeEnvOp::kDot3Rgba;
        int inv = -1; // the one complement the presubtract takes
        for (uint32_t i = 0; i < n; ++i) {
            if (!comp[i]) continue;
            if (ncomp == 1 && !own_pre && a[i].swz == natural) {
                inv = static_cast<int>(i);
                continue;
            }
            const uint32_t t = scratch++;
            Half h = mad(a[i], inl(kOne), inl(kOne), static_cast<uint8_t>(t)); // 1 - x
            h.a.mod = kNeg;
            l.add(h), a[i] = temp(t, natural);
        }
        for (uint32_t i = 0; i < n; ++i) plain[i] = a[i].swz == natural && static_cast<int>(i) != inv;
        Half f;
        if (inv >= 0) f.pre = kInv, f.p0 = a[inv], a[inv] = srcp(natural);
        const Arg zero = inl(kZero), one = inl(kOne);
        switch (op) {
        case PipeEnvOp::kModulate: f.a = a[0], f.b = a[1], f.c = zero; break;
        case PipeEnvOp::kAdd: f.a = a[0], f.b = one, f.c = a[1]; break;
        case PipeEnvOp::kSubtract: f.a = a[0], f.b = one, f.c = a[1], f.c.mod ^= kNeg; break;
        case PipeEnvOp::kAddSigned: // a0 + a1 - 0.5
            if (plain[0] && plain[1]) {
                f.pre = kAdd, f.p0 = a[0], f.p1 = a[1], f.a = srcp(natural), f.b = one, f.c = inl(kHalf, kNeg);
            } else {
                const uint32_t t = scratch++;
                l.add(mad(a[0], one, a[1], static_cast<uint8_t>(t)));
                f.a = temp(t, natural), f.b = one, f.c = inl(kHalf, kNeg);
            }
            break;
        case PipeEnvOp::kInterpolate: // (a0 - a1) * a2 + a1
            if (plain[0] && plain[1]) {
                f.pre = kSub, f.p0 = a[1], f.p1 = a[0], f.a = srcp(natural), f.b = a[2], f.c = a[1];
            } else {
                const uint32_t t = scratch++;
                Arg neg = a[2];
                neg.mod ^= kNeg;
                l.add(mad(a[1], neg, a[1], static_cast<uint8_t>(t))); // a1 (1 - a2)
                f.a = a[0], f.b = a[2], f.c = temp(t, natural);
            }
            break;
        case PipeEnvOp::kDot3Rgb:
        case PipeEnvOp::kDot3Rgba: { // (2 a0 - 1) . (2 a1 - 1)
            const uint32_t t = scratch++;
            l.add(mad(a[0], inl(kOne), inl(kOne, kNeg), static_cast<uint8_t>(t)));
            l.op[l.n - 1].omod = 1; // (a0 - 0.5) * 2
            l.op[l.n - 1].c = inl(kHalf, kNeg);
            f.op = kDp3, f.a = temp(t, kRgb), f.c = zero;
            if (plain[1]) {
                f.pre = kBias, f.p0 = a[1], f.b = srcp(kRgb), f.b.mod = kNeg;
            } else {
                const uint32_t t2 = scratch++;
                l.add(mad(a[1], one, inl(kHalf, kNeg), static_cast<uint8_t>(t2)));
                l.op[l.n - 1].omod = 1;
                f.b = temp(t2, kRgb);
            }
            break;
        }
        default: f.a = a[0], f.b = one, f.c = zero; break;
        }
        const uint32_t shift = alpha ? e.shift_a : e.shift_rgb;
        f.dst = static_cast<uint8_t>(dst), f.clamp = true, f.omod = static_cast<uint8_t>(shift < 3u ? shift : 0u);
        l.add(f);
    }
};

// Pairs the halves into instructions; those whose sources do not fit the slots go one after the other
void pair(Program& p, const HalfList& rgb, const HalfList& alpha, uint32_t alpha_start) {
    const uint32_t n = rgb.n > alpha_start + alpha.n ? rgb.n : alpha_start + alpha.n;
    for (uint32_t i = 0; i < n; ++i) {
        Alu a;
        if (i < rgb.n) a.rgb = rgb.op[i];
        if (i >= alpha_start && i - alpha_start < alpha.n) a.alpha = alpha.op[i - alpha_start];
        Slots s;
        uint8_t rs[3], as[3];
        if (allocate(a, s, rs, as) || !a.rgb.used() || !a.alpha.used()) {
            p.ok &= p.alu.push(a);
            continue;
        }
        Alu r, al;
        r.rgb = a.rgb, al.alpha = a.alpha;
        p.ok &= p.alu.push(r) && p.alu.push(al);
    }
}

} // namespace

void fixed_program(const FixedIn& in, Program& p) {
    p.clear();
    uint32_t prev = kPrimary, result = kResult0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(in.units >> u & 1u)) continue;
        Tex t;
        t.op = in.proj >> u & 1u ? kTexProj : kTexLd, t.unit = static_cast<uint8_t>(u);
        t.src = t.dst = static_cast<uint8_t>(kCoord0 + u);
        p.ok &= p.tex.push(t);
    }
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(in.units >> u & 1u)) continue;
        const abi::PipeTexEnv& e = in.ff->unit[u].env;
        Unit unit{p, e, u, prev, ~0u};
        HalfList rgb, alpha;
        unit.half(false, result, rgb);
        uint32_t start = 0;
        if (static_cast<PipeEnvOp>(e.op_rgb) == PipeEnvOp::kDot3Rgba) { // the alpha of the dot product
            Half h;
            h.op = kDp, h.a = h.b = h.c = inl(kZero), h.dst = static_cast<uint8_t>(result), h.clamp = true;
            h.omod = static_cast<uint8_t>(e.shift_a < 3u ? e.shift_a : 0u);
            alpha.add(h), start = rgb.n - 1u;
        } else {
            unit.half(true, result, alpha);
        }
        pair(p, rgb, alpha, start);
        prev = result, result = result == kResult0 ? kResult0 + 1 : kResult0;
    }
    // secondary colour and fog, then the output
    HalfList rgb, alpha;
    Arg cur = temp(prev);
    if (in.color_sum) {
        Half h = mad(cur, inl(kOne), temp(kSecondary), static_cast<uint8_t>(kScratch0));
        h.clamp = true;
        rgb.add(h), cur = temp(kScratch0);
    }
    Half out;
    if (in.fog) { // (c - fog) * f + fog, f in the alpha of the secondary colour
        const float fc[4] = {in.fog_color[0], in.fog_color[1], in.fog_color[2], 0.0f};
        const Arg fog = cnst(p.add_const(fc));
        out.pre = kSub, out.p0 = fog, out.p1 = cur, out.a = srcp(kRgb), out.b = temp(kSecondary, kAaa), out.c = fog;
    } else {
        out.a = cur, out.b = inl(kOne), out.c = inl(kZero);
    }
    out.out = true, out.clamp = true;
    rgb.add(out);
    Half a = mad(temp(prev, kAaa), inl(kOne), inl(kZero), 0xff);
    a.out = true, a.clamp = true;
    alpha.add(a);
    pair(p, rgb, alpha, rgb.n - 1u);
    p.temps = kScratch0 + kScratches;
}

// --- R300 and R400 ---

namespace {

uint32_t r300_rgb_sel(const Arg& a, uint8_t slot) {
    switch (a.kind) {
    case kSrcp: return a.swz == kAaa ? 19u : 15u + a.swz;
    case kZero: return 20u;
    case kOne: return 21u;
    case kHalf: return 22u;
    case kNone: return 20u;
    default: return a.swz == kAaa ? 12u + slot : a.swz == kGbr ? 23u + slot : a.swz == kBrg ? 26u + slot : slot * 4u + a.swz;
    }
}
uint32_t r300_alpha_sel(const Arg& a, uint8_t slot) {
    const uint32_t c = a.swz == kAaa ? 3u : a.swz == kRgb ? 0u : a.swz - 1u; // r, g, b, a
    switch (a.kind) {
    case kSrcp: return 12u + c;
    case kZero: return 16u;
    case kOne: return 17u;
    case kHalf: return 18u;
    case kNone: return 16u;
    default: return c == 3u ? 9u + slot : slot * 3u + c;
    }
}
uint32_t addr6(int16_t c) { return c < 0 ? 0u : c & 0x100 ? 32u + (c & 0xff) : static_cast<uint32_t>(c); }
constexpr uint8_t kR300RgbOp[] = {0, 1, 2, 4, 5, 7, 8, 9, 0, 10, 10, 10, 10, 10, 10, 11, 12};
constexpr uint8_t kR300AlphaOp[] = {0, 0, 0, 2, 3, 5, 6, 7, 1, 8, 9, 10, 11, 12, 13, 14, 15};
bool r300_op(const Half& h) { return !h.used() || (h.op <= kRsq && h.a.swz != kSwzAny && h.b.swz != kSwzAny && h.c.swz != kSwzAny); }

uint32_t inst(const Half& h, uint32_t op, uint32_t (*sel)(const Arg&, uint8_t), const uint8_t* slot) {
    return sel(h.a, slot[0]) | uint32_t{h.a.mod} << 5 | sel(h.b, slot[1]) << 7 | uint32_t{h.b.mod} << 12 | sel(h.c, slot[2]) << 14 |
           uint32_t{h.c.mod} << 19 | (h.pre != kNoPre ? uint32_t{h.pre} : 0u) << 21 | op << 23 | uint32_t{h.omod} << 27 |
           (h.clamp ? 1u << 30 : 0u);
}

} // namespace

bool encode_r300(const Program& p, R300Code& o) {
    if (!fits(p, kR300Limits) || p.alu.size() == 0) return false;
    o.ntex = static_cast<uint32_t>(p.tex.size()), o.nalu = static_cast<uint32_t>(p.alu.size());
    for (uint32_t i = 0; i < o.ntex; ++i) {
        const Tex& t = p.tex[i];
        if (t.unscaled) return false;
        o.tex[i] = t.src | uint32_t{t.dst} << 6 | uint32_t{t.unit} << 11 | uint32_t{t.op} << 15;
    }
    for (uint32_t i = 0; i < o.nalu; ++i) {
        const Alu& a = p.alu[i];
        Slots s;
        uint8_t rs[3] = {}, as[3] = {};
        if (!allocate(a, s, rs, as) || !r300_op(a.rgb) || !r300_op(a.alpha)) return false;
        const uint32_t addr = addr6(s.part[0][0]) | addr6(s.part[0][1]) << 6 | addr6(s.part[0][2]) << 12;
        const uint32_t aaddr = addr6(s.part[1][0]) | addr6(s.part[1][1]) << 6 | addr6(s.part[1][2]) << 12;
        const Half &r = a.rgb, &al = a.alpha;
        o.rgb_addr[i] = addr | (r.dst != 0xff ? uint32_t{r.dst} << 18 | uint32_t{r.wmask} << 23 : 0u) |
                        (r.out ? uint32_t{r.omask} << 26 | uint32_t{r.target} << 29 : 0u);
        o.alpha_addr[i] = aaddr | (al.dst != 0xff ? uint32_t{al.dst} << 18 | 1u << 23 : 0u) |
                          (al.out ? 1u << 24 | uint32_t{al.target} << 25 : 0u) | (al.wout ? 1u << 27 : 0u);
        o.rgb_inst[i] = inst(r, kR300RgbOp[r.op], r300_rgb_sel, rs) | (needs_nop(a, i + 1u < o.nalu ? &p.alu[i + 1u] : nullptr) ? 1u << 31 : 0u);
        o.alpha_inst[i] = inst(al, kR300AlphaOp[al.op], r300_alpha_sel, as);
    }
    // indirection levels end at level 3
    const Node whole{static_cast<uint16_t>(o.ntex), static_cast<uint16_t>(o.nalu)};
    const uint32_t nodes = p.nodes.size() ? static_cast<uint32_t>(p.nodes.size()) : 1u;
    if (nodes > 4) return false;
    o.addr[0] = o.addr[1] = o.addr[2] = o.addr[3] = 0;
    uint32_t tex = 0, alu = 0;
    for (uint32_t n = 0; n < nodes; ++n) {
        const Node& e = p.nodes.size() ? p.nodes[n] : whole;
        if (e.alu_end <= alu || e.tex_end < tex || e.alu_end > o.nalu || e.tex_end > o.ntex || (n && e.tex_end == tex)) return false;
        bool rgba = false, w = false;
        for (uint32_t i = alu; i < e.alu_end; ++i) rgba |= p.alu[i].rgb.out || p.alu[i].alpha.out, w |= p.alu[i].alpha.wout;
        const uint32_t ntex = e.tex_end - tex;
        o.addr[4 - nodes + n] = alu | (e.alu_end - alu - 1u) << 6 | (ntex ? tex | (ntex - 1u) << 5 : 0u) << 12 | (rgba ? 1u << 22 : 0u) |
                                (w ? 1u << 23 : 0u);
        tex = e.tex_end, alu = e.alu_end;
    }
    if (tex != o.ntex || alu != o.nalu) return false;
    const bool first_tex = (p.nodes.size() ? p.nodes[0].tex_end : o.ntex) != 0;
    o.config = (nodes - 1u) | (first_tex ? 1u << 3 : 0u);
    o.offset = (o.nalu - 1u) << 6 | (o.ntex ? o.ntex - 1u : 0u) << 18;
    return true;
}

// --- R500 ---

namespace {

// SEL (src0 to 2, 3: srcp) and three swizzles of an RGB input
uint32_t r500_rgb_in(const Arg& a, uint8_t slot, uint32_t& sel) {
    sel = a.kind == kSrcp ? 3u : reg(a) ? slot : 0u;
    if (a.swz == kSwzAny) return a.sel & 0x1ffu;
    uint32_t c[3];
    switch (a.kind) {
    case kZero: case kNone: c[0] = c[1] = c[2] = 4; break;
    case kHalf: c[0] = c[1] = c[2] = 5; break;
    case kOne: c[0] = c[1] = c[2] = 6; break;
    default:
        if (a.swz == kRgb) c[0] = 0, c[1] = 1, c[2] = 2;
        else if (a.swz == kGbr) c[0] = 1, c[1] = 2, c[2] = 0;
        else if (a.swz == kBrg) c[0] = 2, c[1] = 0, c[2] = 1;
        else c[0] = c[1] = c[2] = a.swz == kAaa ? 3u : a.swz - 1u;
    }
    return c[0] | c[1] << 3 | c[2] << 6;
}
uint32_t r500_alpha_in(const Arg& a, uint8_t slot, uint32_t& sel) {
    sel = a.kind == kSrcp ? 3u : reg(a) ? slot : 0u;
    if (a.swz == kSwzAny) return a.sel & 7u;
    switch (a.kind) {
    case kZero: case kNone: return 4;
    case kHalf: return 5;
    case kOne: return 6;
    default: return a.swz == kAaa ? 3u : a.swz == kRgb ? 0u : a.swz - 1u;
    }
}
uint32_t addr8(const Slots& s, int part) {
    uint32_t v = 0;
    for (int i = 0; i < 3; ++i) {
        const int16_t c = s.part[part][i];
        if (c >= 0) v |= ((c & 0xff) | (c & 0x100 ? 0x100u : 0u)) << (10 * i);
    }
    return v;
}

} // namespace

// R500: the texture then the ALU instructions of each node; reads of texture results wait for the semaphore
bool encode_r500(const Program& p, gpu::Vec<uint32_t>& out) {
    out.clear();
    if (!fits(p, kR500Limits) || p.alu.size() == 0) return false;
    const uint32_t ntex = static_cast<uint32_t>(p.tex.size()), nalu = static_cast<uint32_t>(p.alu.size());
    bool ok = true;
    gpu::Vec<uint8_t> pending; // temporaries a texture instruction writes before the next wait
    ok &= pending.resize(128);
    if (!ok) return false;
    bool any_pending = false;
    auto clear = [&]() {
        for (uint32_t k = 0; k < 128; ++k) pending[k] = 0;
        any_pending = false;
    };
    clear();
    // The last lookup of a run, or one whose result the next lookup reads, takes the semaphore and so waits for it as
    // well; a later instruction that reads a result waits for it (r5xx 8.4.5, TEX_SEM_ACQUIRE and TEX_SEM_WAIT)
    auto tex = [&](const Tex& t, const Tex* next) {
        bool wait = any_pending && pending[t.src];
        if (wait) clear();
        pending[t.dst] = 1, any_pending = true;
        const bool acquire = !next || pending[next->src];
        wait |= acquire;
        const uint32_t cmn = 3u | (wait ? 1u << 2 : 0u) | 7u << 11 | 1u << 14; // TEX, all components
        const uint32_t ti = uint32_t{t.unit} << 16 | uint32_t{t.op} << 22 | (acquire ? 1u << 25 : 0u) | (t.unscaled ? 1u << 27 : 0u);
        const uint32_t ta = t.src | (0u << 8 | 1u << 10 | 2u << 12 | 3u << 14) | uint32_t{t.dst} << 16 | (0u << 24 | 1u << 26 | 2u << 28 | 3u << 30);
        const uint32_t w[6] = {cmn, ti, ta, 0, 0, 0};
        ok &= out.append(w, 6);
    };
    auto alu = [&](uint32_t i) {
        const Alu& a = p.alu[i];
        const bool last = i + 1u == nalu;
        Slots s;
        uint8_t rs[3] = {}, as[3] = {};
        if (!allocate(a, s, rs, as)) return false;
        const Half &r = a.rgb, &al = a.alpha;
        const bool output = r.out || al.out || al.wout;
        bool wait = last && any_pending;
        for (int t = 0; t < 2 && any_pending; ++t)
            for (int n = 0; n < 3; ++n) wait |= s.part[t][n] >= 0 && s.part[t][n] < 0x100 && pending[s.part[t][n]];
        if (wait) clear();
        uint32_t cmn = (output ? 1u : 0u) | (wait ? 1u << 2 : 0u) | (last ? 1u << 8 : 0u) |
                       (needs_nop(a, last ? nullptr : &p.alu[i + 1u]) ? 1u << 9 : 0u);
        cmn |= (r.dst != 0xff ? uint32_t{r.wmask} << 11 : 0u) | (al.dst != 0xff ? 1u << 14 : 0u) | (r.out ? uint32_t{r.omask} << 15 : 0u) |
               (al.out ? 1u << 18 : 0u);
        cmn |= (r.clamp ? 1u << 19 : 0u) | (al.clamp ? 1u << 20 : 0u);
        const uint32_t rgb_addr = addr8(s, 0) | (r.pre != kNoPre ? uint32_t{r.pre} << 30 : 0u);
        const uint32_t alpha_addr = addr8(s, 1) | (al.pre != kNoPre ? uint32_t{al.pre} << 30 : 0u);
        uint32_t sa, sb, sc, asel, bsel, csel;
        const uint32_t swa = r500_rgb_in(r.a, rs[0], sa), swb = r500_rgb_in(r.b, rs[1], sb), swc = r500_rgb_in(r.c, rs[2], sc);
        const uint32_t rgb_inst = sa | swa << 2 | uint32_t{r.a.mod} << 11 | sb << 13 | swb << 15 | uint32_t{r.b.mod} << 24 | uint32_t{r.omod} << 26 |
                                  (r.out ? uint32_t{r.target} << 29 : 0u);
        const uint32_t aa = r500_alpha_in(al.a, as[0], asel), ab = r500_alpha_in(al.b, as[1], bsel), ac = r500_alpha_in(al.c, as[2], csel);
        const uint32_t alpha_inst = kR300AlphaOp[al.op] | (al.dst != 0xff ? uint32_t{al.dst} : 0u) << 4 | asel << 12 | aa << 14 |
                                    uint32_t{al.a.mod} << 17 | bsel << 19 | ab << 21 | uint32_t{al.b.mod} << 24 | uint32_t{al.omod} << 26 |
                                    (al.out ? uint32_t{al.target} << 29 : 0u) | (al.wout ? 1u << 31 : 0u);
        const uint32_t rgba_inst = kR300RgbOp[r.op] | (r.dst != 0xff ? uint32_t{r.dst} : 0u) << 4 | sc << 12 | swc << 14 |
                                   uint32_t{r.c.mod} << 23 | csel << 25 | ac << 27 | uint32_t{al.c.mod} << 30;
        const uint32_t w[6] = {cmn, rgb_addr, alpha_addr, rgb_inst, alpha_inst, rgba_inst};
        ok &= out.append(w, 6);
        return true;
    };
    const Node whole{static_cast<uint16_t>(ntex), static_cast<uint16_t>(nalu)};
    const uint32_t nodes = p.nodes.size() ? static_cast<uint32_t>(p.nodes.size()) : 1u;
    uint32_t t0 = 0, a0 = 0;
    for (uint32_t n = 0; n < nodes; ++n) {
        const Node& e = p.nodes.size() ? p.nodes[n] : whole;
        if (e.tex_end < t0 || e.alu_end < a0 || e.tex_end > ntex || e.alu_end > nalu) return false;
        for (; t0 < e.tex_end; ++t0) tex(p.tex[t0], t0 + 1u < e.tex_end ? &p.tex[t0 + 1u] : nullptr);
        for (; a0 < e.alu_end; ++a0)
            if (!alu(a0)) return false;
    }
    return ok && t0 == ntex && a0 == nalu;
}

uint32_t float24(float f) {
    uint32_t b;
    __builtin_memcpy(&b, &f, 4);
    const uint32_t sign = b >> 31, e = b >> 23 & 0xffu;
    if (!e) return sign << 23; // zero and denormals
    uint32_t m = (b & 0x7fffffu) + 0x40u; // to nearest
    int32_t exp = static_cast<int32_t>(e) - 127 + 63;
    if (m & 0x800000u) m = 0, ++exp;
    if (exp <= 0) return sign << 23;
    if (exp > 127) return sign << 23 | 0x7fffffu;
    return sign << 23 | static_cast<uint32_t>(exp) << 16 | m >> 7;
}

} // namespace fb::r300::us
