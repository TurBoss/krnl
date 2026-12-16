// TGSI text backend for the shader IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/tgsi.h"

namespace gpu::shader {
namespace {

constexpr uint32_t kNone = 0xffffffffu;

struct Text {
    Vec<char>& v;
    void s(const char* t) {
        while (*t) v.push(*t++);
    }
    void c(char ch) { v.push(ch); }
    void u(uint32_t x) {
        char b[10];
        int n = 0;
        do b[n++] = static_cast<char>('0' + x % 10), x /= 10;
        while (x);
        while (n) v.push(b[--n]);
    }
    void i(int32_t x) {
        if (x < 0) c('-'), u(0u - static_cast<uint32_t>(x));
        else u(static_cast<uint32_t>(x));
    }
};

const char* tex_name(TexTarget t) {
    switch (t) {
    case TexTarget::k1D: return "1D";
    case TexTarget::kBuffer: return "BUFFER";
    case TexTarget::k2D: return "2D";
    case TexTarget::k3D: return "3D";
    case TexTarget::kCube: return "CUBE";
    case TexTarget::k1DArray: return "1D_ARRAY";
    case TexTarget::k2DArray: return "2D_ARRAY";
    case TexTarget::kCubeArray: return "CUBEARRAY";
    case TexTarget::kRect: return "RECT";
    case TexTarget::kShadow1D: return "SHADOW1D";
    case TexTarget::kShadow2D: return "SHADOW2D";
    case TexTarget::kShadowCube: return "SHADOWCUBE";
    case TexTarget::kShadow2DArray: return "SHADOW2D_ARRAY";
    case TexTarget::kShadowRect: return "SHADOWRECT";
    case TexTarget::kShadow1DArray: return "SHADOW1D_ARRAY";
    case TexTarget::kShadowCubeArray: return "SHADOWCUBEARRAY";
    }
    return "2D";
}

// Targets whose coordinates fill all four components (bias / lod go to a separate operand).
bool full_coord(TexTarget t) {
    return t == TexTarget::kCubeArray || t == TexTarget::kShadowCube || t == TexTarget::kShadow2DArray ||
           t == TexTarget::kShadowCubeArray;
}

struct Reg {
    char kind; // 't' temp, 'i' input, 's' system value, 'o' output
    uint32_t index;
};

struct Addr {
    uint32_t rel, lo, hi;
    uint8_t comp;
};

class Emitter {
public:
    Emitter(const Module& m, const TgsiOptions& o, Vec<char>& out) : m_(m), o_(o), out_(out) {}
    bool run(const char** err);

private:
    const Module& m_;
    const TgsiOptions& o_;
    Vec<char>& out_;
    Vec<char> body_;
    Text b_{body_};
    Vec<Reg> in_, outr_;
    Vec<uint32_t> shadow_;   // output -> shadow temp or kNone
    Vec<uint32_t> arr_id_;   // temp -> array declaration id (0: none)
    Vec<uint32_t> arr_lo_, arr_hi_; // per array id: first / last temp
    Vec<uint32_t> imm_;      // extra immediates, 4 lanes each
    Vec<uint32_t> hash_;
    Vec<Addr> addr_;
    uint32_t scratch_base_ = 0, scratch_used_ = 0, scratch_max_ = 0, addr_max_ = 0;
    bool bad_ = false;
    const char* why_ = nullptr;

    bool fail(const char* e) {
        if (!bad_) why_ = e;
        bad_ = true;
        return false;
    }
    uint32_t scratch() {
        const uint32_t t = scratch_base_ + scratch_used_++;
        if (scratch_used_ > scratch_max_) scratch_max_ = scratch_used_;
        return t;
    }
    uint32_t imm(uint32_t x, uint32_t y, uint32_t z, uint32_t w);
    uint32_t imm_s(uint32_t v) { return imm(v, v, v, v); }
    void temp_name(uint32_t t, int addr);
    void src(const Src& s, bool mods, int addr);
    void dst(const Dst& d, int addr);
    void tmp_src(uint32_t t, uint8_t sw = kSwzId) {
        temp_name(t, -1);
        swizzle(sw);
    }
    void swizzle(uint8_t sw) {
        static constexpr char kC[4] = {'x', 'y', 'z', 'w'};
        b_.c('.');
        for (uint8_t c = 0; c < 4; ++c) b_.c(kC[swz_comp(sw, c)]);
    }
    void mask(uint8_t mk) {
        static constexpr char kC[4] = {'x', 'y', 'z', 'w'};
        if (mk == kMaskAll) return;
        b_.c('.');
        for (uint8_t c = 0; c < 4; ++c)
            if (mk & (1u << c)) b_.c(kC[c]);
    }
    void op(const char* name, bool sat) {
        b_.s(name);
        if (sat) b_.s("_SAT");
        b_.c(' ');
    }
    void sep() { b_.s(", "); }
    void nl() { b_.c('\n'); }
    int addr_for(uint32_t rel, uint8_t comp, uint32_t index, bool is_const, uint16_t buf);
    void prepare_addr(const Inst& in, int* sa, int& da);
    void copy_outputs();
    bool inst(const Inst& in);
    bool inst_impl(const Inst& in);
    bool inst_body_int(const Inst& in, const int* sa, int da);
    void simple(const char* name, const Inst& in, uint8_t nsrc, bool mods, const int* sa, int da);
    void repl(const char* name, const Inst& in, uint8_t nsrc, const int* sa, int da);
    void tex(const Inst& in, const int* sa, int da);
    bool declare(Text& d);
    void append_labeled(Text& d);
};

uint32_t Emitter::imm(uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    const uint32_t base = static_cast<uint32_t>(m_.imm.size() / 4);
    const uint32_t l[4] = {x, y, z, w};
    // Reuse a module immediate equal to the requested lanes first.
    uint32_t h = 2166136261u;
    for (uint32_t v : l) h = (h ^ v) * 16777619u;
    if (hash_.size() < 2 * (imm_.size() / 4 + 1)) {
        Vec<uint32_t> nh;
        if (!nh.resize(hash_.size() ? hash_.size() * 4 : 64)) return fail("out of memory"), base;
        for (uint32_t& e : nh) e = kNone;
        for (uint32_t k = 0; k < imm_.size() / 4; ++k) {
            uint32_t hh = 2166136261u;
            for (uint32_t c = 0; c < 4; ++c) hh = (hh ^ imm_[4 * k + c]) * 16777619u;
            uint32_t p = hh & static_cast<uint32_t>(nh.size() - 1);
            while (nh[p] != kNone) p = (p + 1) & static_cast<uint32_t>(nh.size() - 1);
            nh[p] = k;
        }
        hash_ = static_cast<Vec<uint32_t>&&>(nh);
    }
    uint32_t p = h & static_cast<uint32_t>(hash_.size() - 1);
    for (; hash_[p] != kNone; p = (p + 1) & static_cast<uint32_t>(hash_.size() - 1)) {
        const uint32_t* e = &imm_[4 * hash_[p]];
        if (e[0] == x && e[1] == y && e[2] == z && e[3] == w) return base + hash_[p];
    }
    hash_[p] = static_cast<uint32_t>(imm_.size() / 4);
    imm_.append(l, 4);
    if (imm_.failed()) fail("out of memory");
    return base + hash_[p];
}

void Emitter::temp_name(uint32_t t, int addr) {
    b_.s("TEMP[");
    if (addr >= 0) {
        b_.s("ADDR[");
        b_.u(static_cast<uint32_t>(addr));
        b_.s("].x+");
    }
    b_.u(t);
    b_.c(']');
    if (t < arr_id_.size() && arr_id_[t]) {
        b_.c('(');
        b_.u(arr_id_[t]);
        b_.c(')');
    }
}

void Emitter::src(const Src& s, bool mods, int addr) {
    const bool ng = mods && s.neg, ab = mods && s.abs;
    if (ng) b_.c('-');
    if (ab) b_.c('|');
    switch (s.file) {
    case File::kTemp: temp_name(s.index, addr); break;
    case File::kInput: {
        const Reg& r = in_[s.index];
        if (r.kind == 't') temp_name(r.index, -1);
        else b_.s(r.kind == 's' ? "SV[" : "IN["), b_.u(r.index), b_.c(']');
        break;
    }
    case File::kOutput:
        if (shadow_[s.index] != kNone) temp_name(shadow_[s.index], -1);
        else b_.s("OUT["), b_.u(outr_[s.index].index), b_.c(']');
        break;
    case File::kConst:
        b_.s("CONST[");
        b_.u(s.buf);
        b_.s("][");
        if (addr >= 0) b_.s("ADDR["), b_.u(static_cast<uint32_t>(addr)), b_.s("].x+");
        b_.u(s.index);
        b_.c(']');
        break;
    case File::kImm: b_.s("IMM["), b_.u(s.index), b_.c(']'); break;
    default: b_.s("IMM["), b_.u(imm_s(0)), b_.c(']'); break;
    }
    swizzle(s.swizzle);
    if (ab) b_.c('|');
}

void Emitter::dst(const Dst& d, int addr) {
    if (d.file == File::kOutput) {
        if (shadow_[d.index] != kNone) temp_name(shadow_[d.index], -1);
        else b_.s("OUT["), b_.u(outr_[d.index].index), b_.c(']');
    } else {
        temp_name(d.index, addr);
    }
    mask(d.mask);
}

// Loads a clamped relative index into an address register (shared by operands with the same index).
int Emitter::addr_for(uint32_t rel, uint8_t comp, uint32_t index, bool is_const, uint16_t buf) {
    uint32_t lo = 0, hi = 0;
    if (is_const) {
        for (const ConstBuf& c : m_.cbufs)
            if (c.binding == buf) hi = c.vec4s - 1;
    } else {
        const uint32_t id = arr_id_[index];
        lo = arr_lo_[id], hi = arr_hi_[id];
    }
    const uint32_t l = lo - index, h = hi - index; // signed offsets relative to index
    for (size_t a = 0; a < addr_.size(); ++a)
        if (addr_[a].rel == rel && addr_[a].comp == comp && addr_[a].lo == l && addr_[a].hi == h) return static_cast<int>(a);
    const uint32_t a = static_cast<uint32_t>(addr_.size());
    addr_.push({rel, l, h, comp});
    if (a + 1 > addr_max_) addr_max_ = a + 1;
    const uint32_t t = scratch();
    op("IMAX", false);
    temp_name(t, -1), b_.s(".x"), sep();
    tmp_src(rel, swz_rep(comp & 3)), sep();
    b_.s("IMM["), b_.u(imm_s(l)), b_.s("].xxxx"), nl();
    op("IMIN", false);
    temp_name(t, -1), b_.s(".x"), sep();
    tmp_src(t, swz_rep(0)), sep();
    b_.s("IMM["), b_.u(imm_s(h)), b_.s("].xxxx"), nl();
    op("UARL", false);
    b_.s("ADDR["), b_.u(a), b_.s("].x"), sep();
    tmp_src(t, swz_rep(0)), nl();
    return static_cast<int>(a);
}

void Emitter::prepare_addr(const Inst& in, int* sa, int& da) {
    addr_.clear();
    const uint8_t n = op_info(in.op).srcs;
    for (uint8_t i = 0; i < 3; ++i) {
        const Src& s = in.src[i];
        sa[i] = i < n && s.rel != kNoRel ? addr_for(s.rel, s.rel_comp, s.index, s.file == File::kConst, s.buf) : -1;
    }
    da = in.dst.rel != kNoRel ? addr_for(in.dst.rel, in.dst.rel_comp, in.dst.index, false, 0) : -1;
}

void Emitter::copy_outputs() {
    for (uint32_t i = 0; i < m_.outputs.size(); ++i) {
        if (shadow_[i] == kNone) continue;
        const bool depth = m_.outputs[i].sem == Sem::kDepth;
        op("MOV", false);
        b_.s("OUT["), b_.u(outr_[i].index), b_.c(']');
        if (depth) b_.s(".z");
        else mask(m_.outputs[i].mask);
        sep();
        tmp_src(shadow_[i], depth ? swz_rep(0) : kSwzId), nl();
    }
}

void Emitter::simple(const char* name, const Inst& in, uint8_t nsrc, bool mods, const int* sa, int da) {
    op(name, in.dst.sat);
    dst(in.dst, da);
    for (uint8_t i = 0; i < nsrc; ++i) sep(), src(in.src[i], mods, sa[i]);
    nl();
}

// TGSI REPL opcodes read only .x: one instruction per group of components using the same source lanes.
void Emitter::repl(const char* name, const Inst& in, uint8_t nsrc, const int* sa, int da) {
    uint8_t done = 0, groups = 0;
    for (uint8_t c = 0; c < 4; ++c)
        if ((in.dst.mask & (1u << c)) && !(done & (1u << c))) {
            ++groups;
            for (uint8_t k = c; k < 4; ++k) {
                bool same = (in.dst.mask & (1u << k)) != 0;
                for (uint8_t i = 0; i < nsrc && same; ++i)
                    same = swz_comp(in.src[i].swizzle, k) == swz_comp(in.src[i].swizzle, c);
                if (same) done |= static_cast<uint8_t>(1u << k);
            }
        }
    bool alias = false;
    if (groups > 1 && in.dst.file == File::kTemp)
        for (uint8_t i = 0; i < nsrc; ++i) {
            const Src& s = in.src[i];
            if (s.file != File::kTemp) continue;
            if (s.index == in.dst.index || ((s.rel != kNoRel || in.dst.rel != kNoRel) && arr_id_[s.index] && arr_id_[s.index] == arr_id_[in.dst.index]))
                alias = true;
        }
    if (groups > 1 && in.dst.file == File::kOutput)
        for (uint8_t i = 0; i < nsrc; ++i)
            if (in.src[i].file == File::kOutput && in.src[i].index == in.dst.index) alias = true;
    const uint32_t t = alias ? scratch() : 0;
    done = 0;
    for (uint8_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask & (1u << c)) || (done & (1u << c))) continue;
        uint8_t g = 0;
        for (uint8_t k = c; k < 4; ++k) {
            bool same = (in.dst.mask & (1u << k)) != 0;
            for (uint8_t i = 0; i < nsrc && same; ++i)
                same = swz_comp(in.src[i].swizzle, k) == swz_comp(in.src[i].swizzle, c);
            if (same) g |= static_cast<uint8_t>(1u << k);
        }
        done |= g;
        op(name, in.dst.sat && !alias);
        if (alias) temp_name(t, -1), mask(g);
        else {
            Dst d = in.dst;
            d.mask = g;
            dst(d, da);
        }
        for (uint8_t i = 0; i < nsrc; ++i) {
            Src s = in.src[i];
            s.swizzle = swz_rep(swz_comp(s.swizzle, c));
            sep(), src(s, true, sa[i]);
        }
        nl();
    }
    if (alias) {
        op("MOV", in.dst.sat);
        dst(in.dst, da), sep(), tmp_src(t), nl();
    }
}

void Emitter::tex(const Inst& in, const int* sa, int da) {
    const TexTarget tg = in.target;
    const Op o = in.op;
    // IR places the shadow reference right after the coordinates; TGSI SHADOW1D expects it in .z.
    Src c = in.src[0];
    if (tg == TexTarget::kShadow1D) c = swizzled(c, o == Op::kTxp ? swz(0, 1, 1, 3) : swz(0, 1, 1, 1));
    const bool route = in.dst.sat && (o == Op::kTxs || o == Op::kTxf);
    const uint32_t rt = route ? scratch() : 0;
    auto put_dst = [&]() {
        if (route) temp_name(rt, -1);
        else dst(in.dst, da);
    };
    auto tail = [&]() {
        sep(), b_.s("SAMP["), b_.u(in.unit), b_.s("], "), b_.s(tex_name(tg)), nl();
        if (route) op("MOV", true), dst(in.dst, da), sep(), tmp_src(rt), nl();
    };
    const bool sat = in.dst.sat && !route;
    if (o == Op::kTxs) {
        Src l = in.src[0];
        l.swizzle = swz_rep(swz_comp(l.swizzle, 0));
        op("TXQ", sat), put_dst(), sep(), src(l, false, sa[0]);
        tail();
        return;
    }
    if (o == Op::kTg4) {
        // shadow cube arrays: the reference takes the component operand's place
        const bool scube = tg == TexTarget::kShadowCubeArray;
        op("TG4", sat), put_dst(), sep(), src(c, true, sa[0]), sep(), src(scube ? swizzled(in.src[1], swz_rep(1)) : in.src[1], scube, sa[1]);
        tail();
        return;
    }
    if (o == Op::kTex || o == Op::kTxp || o == Op::kLodq) {
        op(o == Op::kTex ? "TEX" : o == Op::kTxp ? "TXP" : "LODQ", sat), put_dst(), sep(), src(c, true, sa[0]);
        tail();
        return;
    }
    if (o == Op::kTxd) {
        op("TXD", sat), put_dst(), sep(), src(c, true, sa[0]), sep(), src(in.src[1], true, sa[1]), sep(), src(in.src[2], true, sa[2]);
        tail();
        return;
    }
    // TXB / TXL / TXF: second operand in .w, or TXB2 / TXL2 for four-component coordinates.
    Src l = in.src[1];
    if (tg != TexTarget::kShadowCubeArray) l.swizzle = swz_rep(swz_comp(l.swizzle, 0)); // else TXB2 / TXL2 reference in .y
    if (o != Op::kTxf && full_coord(tg)) {
        op(o == Op::kTxb ? "TXB2" : "TXL2", sat), put_dst(), sep(), src(c, true, sa[0]), sep(), src(l, true, sa[1]);
        tail();
        return;
    }
    const uint32_t t = scratch();
    op("MOV", false), temp_name(t, -1), b_.s(".xyz"), sep(), src(c, true, sa[0]), nl();
    op("MOV", false), temp_name(t, -1), b_.s(".w"), sep(), src(l, true, sa[1]), nl();
    op(o == Op::kTxb ? "TXB" : o == Op::kTxl ? "TXL" : "TXF", sat), put_dst(), sep(), tmp_src(t);
    tail();
}

bool Emitter::inst(const Inst& in) {
    scratch_used_ = 0;
    if (in.dst.rel == kNoRel || o_.indirect_temp_writes) return inst_impl(in);
    // Relative write as a select per array element; out-of-range indices write nothing.
    const uint32_t r = scratch(), c = scratch(), id = arr_id_[in.dst.index];
    Inst y = in;
    y.dst.file = File::kTemp, y.dst.index = r, y.dst.rel = kNoRel;
    if (!inst_impl(y)) return false;
    for (uint32_t e = arr_lo_[id]; e <= arr_hi_[id]; ++e) {
        op("USEQ", false), temp_name(c, -1), b_.s(".x"), sep(), tmp_src(in.dst.rel, swz_rep(in.dst.rel_comp & 3)), sep();
        b_.s("IMM["), b_.u(imm_s(e - in.dst.index)), b_.s("].xxxx"), nl();
        op("UCMP", false), temp_name(e, -1), mask(in.dst.mask), sep(), tmp_src(c, swz_rep(0)), sep(), tmp_src(r), sep(), tmp_src(e), nl();
    }
    return !bad_;
}

bool Emitter::inst_impl(const Inst& in) {
    int sa[3], da;
    prepare_addr(in, sa, da);
    const OpInfo& oi = op_info(in.op);
    const uint8_t n = oi.srcs;
    // Integer and select ops: float modifiers / saturation are applied through extra moves.
    Inst x = in;
    if (oi.cls == OpClass::kI || in.op == Op::kSel) {
        for (uint8_t i = 0; i < n; ++i) {
            Src& s = x.src[i];
            if (oi.cls == OpClass::kI) {
                s.neg = s.abs = false;
                continue;
            }
            if (!s.neg && !s.abs) continue;
            const uint32_t t = scratch();
            op("MOV", false), temp_name(t, -1), sep(), src(s, true, sa[i]), nl();
            s = rsrc(t), sa[i] = -1;
        }
        if (x.dst.sat) {
            const uint32_t t = scratch();
            x.dst = rdst(t, in.dst.mask);
            Inst y = x;
            y.dst.sat = false;
            if (!inst_body_int(y, sa, -1)) return false;
            op("MOV", true), dst(in.dst, da), sep(), tmp_src(t), nl();
            return !bad_;
        }
        return inst_body_int(x, sa, da);
    }
    switch (in.op) {
    case Op::kNop: break;
    case Op::kMov: simple("MOV", in, 1, true, sa, da); break;
    case Op::kAdd: simple("ADD", in, 2, true, sa, da); break;
    case Op::kMul: simple("MUL", in, 2, true, sa, da); break;
    case Op::kMad: simple("MAD", in, 3, true, sa, da); break;
    case Op::kDiv: simple("DIV", in, 2, true, sa, da); break;
    case Op::kDp2: simple("DP2", in, 2, true, sa, da); break;
    case Op::kDp3: simple("DP3", in, 2, true, sa, da); break;
    case Op::kDp4: simple("DP4", in, 2, true, sa, da); break;
    case Op::kMin: simple("MIN", in, 2, true, sa, da); break;
    case Op::kMax: simple("MAX", in, 2, true, sa, da); break;
    case Op::kRcp: repl("RCP", in, 1, sa, da); break;
    case Op::kRsq: repl("RSQ", in, 1, sa, da); break;
    case Op::kSqrt: repl("SQRT", in, 1, sa, da); break;
    case Op::kExp2: repl("EX2", in, 1, sa, da); break;
    case Op::kLog2: repl("LG2", in, 1, sa, da); break;
    case Op::kPow: repl("POW", in, 2, sa, da); break;
    case Op::kSin: repl("SIN", in, 1, sa, da); break;
    case Op::kCos: repl("COS", in, 1, sa, da); break;
    case Op::kFloor: simple("FLR", in, 1, true, sa, da); break;
    case Op::kCeil: simple("CEIL", in, 1, true, sa, da); break;
    case Op::kFract: simple("FRC", in, 1, true, sa, da); break;
    case Op::kTrunc: simple("TRUNC", in, 1, true, sa, da); break;
    case Op::kRound: simple("ROUND", in, 1, true, sa, da); break;
    case Op::kSign: simple("SSG", in, 1, true, sa, da); break;
    case Op::kDdx: simple("DDX", in, 1, true, sa, da); break;
    case Op::kDdy: simple("DDY", in, 1, true, sa, da); break;
    case Op::kSlt:
    case Op::kSle:
    case Op::kSeq:
    case Op::kSne:
    case Op::kSge:
    case Op::kSgt: {
        // Boolean results: saturation of ~0 / 0 as floats yields NaN handling differences, route through MOV_SAT.
        const bool swap = in.op == Op::kSle || in.op == Op::kSgt;
        const char* nm = in.op == Op::kSlt || in.op == Op::kSgt ? "FSLT" : in.op == Op::kSeq ? "FSEQ" : in.op == Op::kSne ? "FSNE" : "FSGE";
        uint32_t t = 0;
        if (in.dst.sat) t = scratch(), op(nm, false), temp_name(t, -1), mask(in.dst.mask);
        else op(nm, false), dst(in.dst, da);
        sep(), src(in.src[swap ? 1 : 0], true, sa[swap ? 1 : 0]), sep(), src(in.src[swap ? 0 : 1], true, sa[swap ? 0 : 1]), nl();
        if (in.dst.sat) op("MOV", true), dst(in.dst, da), sep(), tmp_src(t), nl();
        break;
    }
    case Op::kTex:
    case Op::kTxb:
    case Op::kTxl:
    case Op::kTxp:
    case Op::kTxd:
    case Op::kTxf:
    case Op::kTxs:
    case Op::kTg4:
    case Op::kLodq: tex(in, sa, da); break;
    case Op::kIf: b_.s("UIF "), src(in.src[0], false, sa[0]), nl(); break;
    case Op::kElse: b_.s("ELSE\n"); break;
    case Op::kEndIf: b_.s("ENDIF\n"); break;
    case Op::kLoop: b_.s("BGNLOOP\n"); break;
    case Op::kEndLoop: b_.s("ENDLOOP\n"); break;
    case Op::kBreak: b_.s("BRK\n"); break;
    case Op::kCont: b_.s("CONT\n"); break;
    case Op::kKill:
        if (in.src[0].file == File::kNone) b_.s("KILL\n");
        else b_.s("UIF "), src(in.src[0], false, sa[0]), b_.s("\nKILL\nENDIF\n");
        break;
    case Op::kRet: copy_outputs(), b_.s("RET\n"); break;
    default: return fail("unsupported opcode");
    }
    return !bad_;
}

// Integer ops and select; sources carry no modifiers and the destination no saturation here.
bool Emitter::inst_body_int(const Inst& in, const int* sa, int da) {
    switch (in.op) {
    case Op::kSel: simple("UCMP", in, 3, false, sa, da); return !bad_;
    case Op::kIAdd: simple("UADD", in, 2, false, sa, da); return !bad_;
    case Op::kISub: {
        Inst x = in;
        x.src[1].neg = true; // integer negate modifier
        simple("UADD", x, 2, true, sa, da);
        return !bad_;
    }
    case Op::kIMul: simple("UMUL", in, 2, false, sa, da); return !bad_;
    case Op::kINeg: simple("INEG", in, 1, false, sa, da); return !bad_;
    case Op::kIAbs: simple("IABS", in, 1, false, sa, da); return !bad_;
    case Op::kIMin: simple("IMIN", in, 2, false, sa, da); return !bad_;
    case Op::kIMax: simple("IMAX", in, 2, false, sa, da); return !bad_;
    case Op::kUMin: simple("UMIN", in, 2, false, sa, da); return !bad_;
    case Op::kUMax: simple("UMAX", in, 2, false, sa, da); return !bad_;
    case Op::kAnd: simple("AND", in, 2, false, sa, da); return !bad_;
    case Op::kOr: simple("OR", in, 2, false, sa, da); return !bad_;
    case Op::kXor: simple("XOR", in, 2, false, sa, da); return !bad_;
    case Op::kNot: simple("NOT", in, 1, false, sa, da); return !bad_;
    case Op::kILt: simple("ISLT", in, 2, false, sa, da); return !bad_;
    case Op::kIGe: simple("ISGE", in, 2, false, sa, da); return !bad_;
    case Op::kIEq: simple("USEQ", in, 2, false, sa, da); return !bad_;
    case Op::kINe: simple("USNE", in, 2, false, sa, da); return !bad_;
    case Op::kULt: simple("USLT", in, 2, false, sa, da); return !bad_;
    case Op::kUGe: simple("USGE", in, 2, false, sa, da); return !bad_;
    case Op::kI2F: simple("I2F", in, 1, false, sa, da); return !bad_;
    case Op::kU2F: simple("U2F", in, 1, false, sa, da); return !bad_;
    case Op::kF2I: simple("F2I", in, 1, false, sa, da); return !bad_;
    case Op::kF2U: simple("F2U", in, 1, false, sa, da); return !bad_;
    case Op::kIDiv:
    case Op::kUDiv:
    case Op::kIMod:
    case Op::kUMod: {
        // IR defines x / 0 = x % 0 = 0.
        const char* nm = in.op == Op::kIDiv ? "IDIV" : in.op == Op::kUDiv ? "UDIV" : in.op == Op::kIMod ? "MOD" : "UMOD";
        const uint32_t z = scratch(), q = scratch();
        op("USEQ", false), temp_name(z, -1), mask(in.dst.mask), sep(), src(in.src[1], false, sa[1]);
        sep(), b_.s("IMM["), b_.u(imm_s(0)), b_.s("].xxxx"), nl();
        op(nm, false), temp_name(q, -1), mask(in.dst.mask), sep(), src(in.src[0], false, sa[0]), sep(), src(in.src[1], false, sa[1]), nl();
        op("UCMP", false), dst(in.dst, da), sep(), tmp_src(z), sep(), b_.s("IMM["), b_.u(imm_s(0)), b_.s("].xxxx"), sep(), tmp_src(q), nl();
        return !bad_;
    }
    case Op::kShl:
    case Op::kIShr:
    case Op::kUShr: {
        const char* nm = in.op == Op::kShl ? "SHL" : in.op == Op::kIShr ? "ISHR" : "USHR";
        bool small = in.src[1].file == File::kImm;
        for (uint8_t c = 0; c < 4 && small; ++c)
            if ((in.dst.mask & (1u << c)) && m_.imm[4 * in.src[1].index + swz_comp(in.src[1].swizzle, c)] > 31) small = false;
        if (small) {
            simple(nm, in, 2, false, sa, da);
            return !bad_;
        }
        const uint32_t t = scratch();
        op("AND", false), temp_name(t, -1), mask(in.dst.mask), sep(), src(in.src[1], false, sa[1]);
        sep(), b_.s("IMM["), b_.u(imm_s(31)), b_.s("].xxxx"), nl();
        op(nm, false), dst(in.dst, da), sep(), src(in.src[0], false, sa[0]), sep(), tmp_src(t), nl();
        return !bad_;
    }
    default: return fail("unsupported opcode");
    }
}

bool Emitter::declare(Text& d) {
    const bool fs = m_.stage == Stage::kFragment;
    d.s(fs ? "FRAG\n" : "VERT\n");
    if (fs) {
        d.s("PROPERTY FS_COORD_ORIGIN "), d.s(o_.origin_upper_left ? "UPPER_LEFT\n" : "LOWER_LEFT\n");
        d.s("PROPERTY FS_COORD_PIXEL_CENTER "), d.s(o_.pixel_center_integer ? "INTEGER\n" : "HALF_INTEGER\n");
        if (m_.early_depth) d.s("PROPERTY FS_EARLY_DEPTH_STENCIL 1\n");
        if (m_.color0_all) d.s("PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n");
    } else {
        uint32_t clip = o_.clip_distances;
        if (!clip)
            for (const Io& io : m_.outputs)
                if (io.sem == Sem::kClipDist)
                    for (uint32_t c = 0; c < 4; ++c)
                        if ((io.mask & (1u << c)) && 4u * io.index + c + 1 > clip) clip = 4u * io.index + c + 1;
        if (clip > 8) return fail("too many clip distances");
        if (clip) d.s("PROPERTY NUM_CLIPDIST_ENABLED "), d.u(clip), d.c('\n');
    }
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const Io& io = m_.inputs[i];
        const Reg& r = in_[i];
        if (r.kind == 's') {
            d.s("DCL SV["), d.u(r.index), d.s(io.sem == Sem::kVertexId ? "], VERTEXID\n" : "], INSTANCEID\n");
            continue;
        }
        const uint32_t idx = fs ? i : r.index;
        d.s("DCL IN["), d.u(idx), d.c(']');
        if (!fs) {
            d.c('\n');
            continue;
        }
        const char* interp = io.interp == Interp::kFlat ? "CONSTANT" : io.interp == Interp::kNoPerspective ? "LINEAR" : "PERSPECTIVE";
        switch (io.sem) {
        case Sem::kGeneric: d.s(", GENERIC["), d.u(io.index), d.s("], "); break;
        case Sem::kColor:
            d.s(", COLOR["), d.u(io.index), d.s("], ");
            if (io.interp == Interp::kSmooth) interp = "COLOR";
            break;
        case Sem::kTexCoord: d.s(", TEXCOORD["), d.u(io.index), d.s("], "); break;
        case Sem::kFog: d.s(", FOG, "); break;
        case Sem::kFragCoord: d.s(", POSITION, "), interp = "LINEAR"; break;
        case Sem::kFrontFace: d.s(", FACE, "), interp = "CONSTANT"; break;
        case Sem::kPointCoord: d.s(", PCOORD, "), interp = "LINEAR"; break;
        default: return fail("unsupported fragment input");
        }
        d.s(interp);
        if (io.centroid) d.s(", CENTROID");
        d.c('\n');
    }
    for (uint32_t i = 0; i < m_.outputs.size(); ++i) {
        const Io& io = m_.outputs[i];
        d.s("DCL OUT["), d.u(i), d.s("], ");
        switch (io.sem) {
        case Sem::kPosition: d.s("POSITION"); break;
        case Sem::kGeneric: d.s("GENERIC["), d.u(io.index), d.c(']'); break;
        case Sem::kColor: d.s("COLOR["), d.u(io.index), d.c(']'); break;
        case Sem::kBackColor: d.s("BCOLOR["), d.u(io.index), d.c(']'); break;
        case Sem::kTexCoord: d.s("TEXCOORD["), d.u(io.index), d.c(']'); break;
        case Sem::kFog: d.s("FOG"); break;
        case Sem::kPointSize: d.s("PSIZE"); break;
        case Sem::kClipDist: d.s("CLIPDIST["), d.u(io.index), d.c(']'); break;
        case Sem::kDepth: d.s("POSITION"); break;
        default: return fail("unsupported output semantic");
        }
        d.c('\n');
    }
    for (const Sampler& s : m_.samplers) {
        d.s("DCL SAMP["), d.u(s.unit), d.s("]\nDCL SVIEW["), d.u(s.unit), d.s("], "), d.s(tex_name(s.target));
        d.s(s.ret == TexRet::kInt ? ", SINT\n" : s.ret == TexRet::kUint ? ", UINT\n" : ", FLOAT\n");
    }
    for (const ConstBuf& c : m_.cbufs) d.s("DCL CONST["), d.u(c.binding), d.s("][0.."), d.u(c.vec4s - 1), d.s("]\n");
    const uint32_t total = scratch_base_ + scratch_max_;
    for (uint32_t t = 0; t < total;) {
        const uint32_t id = t < arr_id_.size() ? arr_id_[t] : 0;
        uint32_t e = t;
        if (id) e = arr_hi_[id];
        else
            while (e + 1 < total && !(e + 1 < arr_id_.size() && arr_id_[e + 1])) ++e;
        d.s("DCL TEMP["), d.u(t);
        if (e != t) d.s(".."), d.u(e);
        d.c(']');
        if (id) d.s(", ARRAY("), d.u(id), d.c(')');
        d.c('\n');
        t = e + 1;
    }
    if (addr_max_) {
        d.s("DCL ADDR[0");
        if (addr_max_ > 1) d.s(".."), d.u(addr_max_ - 1);
        d.s("]\n");
    }
    const uint32_t nimm = static_cast<uint32_t>(m_.imm.size() / 4);
    for (uint32_t i = 0; i < nimm + imm_.size() / 4; ++i) {
        const uint32_t* l = i < nimm ? &m_.imm[4 * i] : &imm_[4 * (i - nimm)];
        d.s("IMM["), d.u(i), d.s("] UINT32 {");
        for (uint32_t c = 0; c < 4; ++c) {
            if (c) d.s(", ");
            d.u(l[c]);
        }
        d.s("}\n");
    }
    return !bad_;
}

// Appends the body with branch labels (instruction numbers): UIF -> its ELSE or ENDIF, ELSE -> ENDIF.
void Emitter::append_labeled(Text& d) {
    auto starts = [&](size_t at, const char* w) {
        for (size_t k = 0; w[k]; ++k)
            if (at + k >= body_.size() || body_[at + k] != w[k]) return false;
        return true;
    };
    Vec<uint32_t> line_start, label, open; // label per line (kNone: no label), open UIF / ELSE lines
    for (size_t at = 0; at < body_.size();) {
        const uint32_t ln = static_cast<uint32_t>(line_start.size());
        line_start.push(static_cast<uint32_t>(at));
        label.push(kNone);
        if (starts(at, "UIF ")) {
            open.push(ln);
        } else if (starts(at, "ELSE\n") && !open.empty()) {
            label[open.back()] = ln;
            open.back() = ln;
        } else if (starts(at, "ENDIF\n") && !open.empty()) {
            label[open.back()] = ln;
            open.pop();
        }
        while (at < body_.size() && body_[at] != '\n') ++at;
        ++at;
    }
    if (line_start.failed() || label.failed() || open.failed()) {
        fail("out of memory");
        return;
    }
    for (size_t ln = 0; ln < line_start.size(); ++ln) {
        const size_t b = line_start[ln], e = ln + 1 < line_start.size() ? line_start[ln + 1] - 1 : body_.size() - 1;
        out_.append(body_.data() + b, e - b);
        if (label[ln] != kNone) d.s(" :"), d.u(label[ln]);
        d.c('\n');
    }
}

bool Emitter::run(const char** err) {
    const char* verr = nullptr;
    if (!validate(m_, &verr)) {
        if (err) *err = verr;
        return false;
    }
    const bool fs = m_.stage == Stage::kFragment;
    uint32_t next = m_.temps, sv = 0;
    if (!in_.resize(m_.inputs.size()) || !outr_.resize(m_.outputs.size()) || !shadow_.resize(m_.outputs.size()))
        return fail("out of memory"), (err ? *err = why_ : nullptr), false;
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const Io& io = m_.inputs[i];
        if (io.sem == Sem::kVertexId || io.sem == Sem::kInstanceId) {
            if (fs) fail("system value input in fragment shader");
            in_[i] = {'s', sv++};
        } else if (!fs) {
            if (io.sem != Sem::kGeneric) fail("unsupported vertex input");
            in_[i] = {'i', io.index};
        } else {
            in_[i] = io.sem == Sem::kFrontFace ? Reg{'t', next++} : Reg{'i', i};
        }
    }
    for (uint32_t i = 0; i < m_.outputs.size(); ++i) outr_[i] = {'o', i}, shadow_[i] = kNone;
    for (const Inst& in : m_.code)
        for (uint8_t k = 0; k < op_info(in.op).srcs; ++k)
            if (in.src[k].file == File::kOutput && shadow_[in.src[k].index] == kNone) shadow_[in.src[k].index] = next++;
    for (uint32_t i = 0; i < m_.outputs.size(); ++i)
        if (m_.outputs[i].sem == Sem::kDepth && shadow_[i] == kNone) shadow_[i] = next++;
    scratch_base_ = next;

    // Temp arrays: overlapping declarations merge into one TGSI array.
    Vec<uint32_t> cover, ends;
    if (!arr_id_.resize(m_.temps) || !cover.resize(m_.temps + 1) || !ends.resize(m_.temps + 1) || !arr_lo_.resize(1) || !arr_hi_.resize(1))
        return fail("out of memory"), (err ? *err = why_ : nullptr), false;
    for (const TempArray& a : m_.arrays) ++cover[a.first], --cover[a.first + a.len], ++ends[a.first + a.len - 1];
    int32_t cov = 0, prev = 0;
    uint32_t id = 0;
    for (uint32_t t = 0; t < m_.temps; ++t) {
        cov += static_cast<int32_t>(cover[t]);
        if (cov > 0) {
            if (prev - static_cast<int32_t>(t ? ends[t - 1] : 0) <= 0) ++id, arr_lo_.push(t), arr_hi_.push(t);
            arr_id_[t] = id, arr_hi_[id] = t;
        }
        prev = cov;
    }
    if (arr_lo_.failed() || arr_hi_.failed()) return fail("out of memory"), (err ? *err = why_ : nullptr), false;

    for (uint32_t i = 0; i < m_.inputs.size(); ++i)
        if (in_[i].kind == 't') {
            b_.s("FSLT "), temp_name(in_[i].index, -1), b_.s(", IMM["), b_.u(imm_s(0)), b_.s("].xxxx, IN["), b_.u(i), b_.s("].xxxx\n");
        }
    for (const Inst& in : m_.code)
        if (!inst(in)) break;
    copy_outputs();
    b_.s("END\n");
    Text d{out_};
    out_.clear();
    if (!bad_) declare(d);
    append_labeled(d);
    out_.push('\0');
    if (body_.failed() || out_.failed() || imm_.failed() || hash_.failed() || addr_.failed()) fail("out of memory");
    if (bad_) {
        out_.clear();
        if (err) *err = why_;
        return false;
    }
    return true;
}

} // namespace

bool emit_tgsi(const Module& m, const TgsiOptions& o, Vec<char>& out, const char** err) {
    Emitter e(m, o, out);
    return e.run(err);
}

} // namespace gpu::shader
