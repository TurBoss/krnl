// V3D shader compiler: instruction selection from the krnl shader IR, and the compile entry points
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "cg_lir.h"

namespace fb::v3d {
namespace cg {

int num_src(const Inst& i) {
    if (i.kind != Inst::Kind::kAlu) return 0;
    switch (i.unit) {
    case Unit::kMov: return 1;
    case Unit::kAddSub: return 2;
    case Unit::kAdd: return qpu::num_src(i.aop);
    case Unit::kMul: return qpu::num_src(i.mop);
    }
    return 0;
}

namespace {

namespace sh = gpu::shader;
using gpu::Vec;
using qpu::BranchCond;
using qpu::Cond;
using qpu::PushFlag;
using qpu::Unpack;
using qpu::UpdateFlag;
namespace W = qpu::waddr;

constexpr uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }

// Selection-private vreg flags: a variable (IR temp or output component), a cached value
constexpr uint8_t kVarTag = 0x40, kCachedTag = 0x80;

// Mesa nir_to_vir.c TLB specifiers
constexpr uint32_t kTlbF16 = 3u << 6, kTlbF32 = 0u << 6, kTlbPerPixel = 1u << 2, kTlbF16Swap = 1u << 1,
                   kTlbF16Vec4 = 1u << 0, kTlbRtShift = 3, kTlbDepth = 2u << 6, kTlbDepthPerPixel = 1u << 3;
// Mesa nir_to_vir.c general TMU lookup config: regular op 15 << 3, per pixel 1 << 7, vec4 type 4
constexpr uint32_t kTmuGeneralVec4 = 0xffffff00u | 15u << 3 | 4u, kTmuGeneralPerPixel = 1u << 7;
// TMU config parameter 1 (cle/v3d_packet.xml): output 32-bit, unnormalized coordinates, per-pixel mask enable
constexpr uint32_t kP1Out32 = 1, kP1Unnorm = 2, kP1PerPixel = 4;
// TMU config parameter 2: op 23:20 (15 regular), offsets R 19:16, T 15:12, S 11:8, disable autolod bit 1
constexpr uint32_t kP2Default = 15u << 20, kP2DisableAutoLod = 1u << 1;

// Coordinate layout of a texture target (as gpu/core/util/sw_tex.cc): coordinates, layer, reference
constexpr uint8_t kNo = 0xff, kRefS1 = 0xfe;
struct TexLayout {
    uint8_t dims, layer, ref;
    bool cube, rect, ok;
};

TexLayout tex_layout(sh::TexTarget t) {
    using T = sh::TexTarget;
    switch (t) {
    case T::k1D: return {1, kNo, kNo, false, false, true};
    case T::k2D: return {2, kNo, kNo, false, false, true};
    case T::k3D: return {3, kNo, kNo, false, false, true};
    case T::kCube: return {3, kNo, kNo, true, false, true};
    case T::k1DArray: return {1, 1, kNo, false, false, true};
    case T::k2DArray: return {2, 2, kNo, false, false, true};
    case T::kCubeArray: return {3, 3, kNo, true, false, true};
    case T::kRect: return {2, kNo, kNo, false, true, true};
    case T::kShadow1D: return {1, kNo, 2, false, false, true};
    case T::kShadow2D: return {2, kNo, 2, false, false, true};
    case T::kShadowCube: return {3, kNo, 3, true, false, true};
    case T::kShadow2DArray: return {2, 2, 3, false, false, true};
    case T::kShadowRect: return {2, kNo, 2, false, true, true};
    case T::kShadow1DArray: return {1, 1, 2, false, false, true};
    case T::kShadowCubeArray: return {3, 3, kRefS1, true, false, true};
    default: return {0, kNo, kNo, false, false, false};
    }
}

struct FOpd {
    Opd o;
    bool neg = false;
};

struct Cf {
    bool loop;
    uint32_t id_a, id_b;   // if: else, endif ids; loop: continue, break ids
    uint32_t lbl_a, lbl_b; // if: else, endif labels; loop: top label
    bool has_else;
};

struct UKey {
    Uniform u;
    uint32_t v;
};

bool same(const Uniform& a, const Uniform& b) {
    return a.kind == b.kind && a.a == b.a && a.b == b.b && a.value == b.value;
}

struct Sel {
    uint32_t ver;
    const sh::Module& m;
    Func& f;
    Program& out;
    bool fs, coord;
    const FsKey* fk;
    const VsKey* vk;
    const char* why = nullptr;
    bool oom = false;
    Inst dummy;

    Vec<uint32_t> lbl; // label -> block
    Vec<uint32_t> temps, outs, ins;
    Vec<Cf> cf;
    Vec<UKey> ucache;    // uniforms loaded in the current block
    Vec<uint32_t> vpm;   // VS input row -> vreg loaded at the top level
    uint32_t exec = kNone, depth = 0, lbl_end = kNone;
    bool ret_in_cf = false, flags_exec = false, dead = false, any_thrsw = false;
    uint32_t ir_start = 0, ir_vstart = 0;
    uint32_t moved_from = ~0u, moved_to = ~0u;
    uint32_t last_thrsw = kNone; // code index of the last thrsw, while it is at the top level
    uint32_t pay_w = kNone, pay_wc = kNone, pay_z = kNone;
    uint32_t point_x = kNone, point_y = kNone;
    uint32_t vid_row = kNone, iid_row = kNone;
    uint32_t attr_row[kMaxVsAttribs] = {};
    bool reads_z = false;

    Sel(uint32_t v, const sh::Module& mod, Func& fn, Program& o, bool is_fs, bool is_coord, const FsKey* fkey,
        const VsKey* vkey)
        : ver(v), m(mod), f(fn), out(o), fs(is_fs), coord(is_coord), fk(fkey), vk(vkey) {}

    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }
    bool v71() const { return ver == qpu::kVer71; }

    // Vregs and instructions
    uint32_t nv(uint8_t flags = 0) {
        VregInfo vi;
        vi.flags = flags;
        if (!f.vregs.push(vi)) oom = true;
        return static_cast<uint32_t>(f.vregs.size() - 1);
    }
    Inst& emit(const Inst& i) {
        if (!f.code.push(i)) {
            oom = true;
            return dummy = i;
        }
        return f.code.back();
    }
    // Two different immediates, or two on 7.1, do not fit one instruction
    void fix2(Opd& a, Opd& b) {
        if (a.k == Opd::K::kImm && b.k == Opd::K::kImm && (v71() || a.v != b.v)) b = konst(qpu::small_imm_value(uint8_t(b.v)));
    }
    Inst& A(AddOp op, Dst d, Opd a = {}, Opd b = {}) {
        fix2(a, b);
        Inst i;
        i.unit = Unit::kAdd, i.aop = op, i.dst = d, i.src[0] = a, i.src[1] = b;
        return emit(i);
    }
    Inst& M(MulOp op, Dst d, Opd a = {}, Opd b = {}) {
        fix2(a, b);
        Inst i;
        i.unit = Unit::kMul, i.mop = op, i.dst = d, i.src[0] = a, i.src[1] = b;
        return emit(i);
    }
    Inst& MOV(Dst d, Opd a) {
        Inst i;
        i.unit = Unit::kMov, i.dst = d, i.src[0] = a;
        return emit(i);
    }
    Inst& IADD(Dst d, Opd a, Opd b, bool sub = false) {
        fix2(a, b);
        Inst i;
        i.unit = Unit::kAddSub, i.aop = sub ? AddOp::kSub : AddOp::kAdd, i.mop = sub ? MulOp::kSub : MulOp::kAdd;
        i.dst = d, i.src[0] = a, i.src[1] = b;
        return emit(i);
    }
    Inst& SIG(uint32_t s) {
        Inst i;
        i.kind = Inst::Kind::kSig, i.sig = s;
        return emit(i);
    }
    void pushf(Inst& i, PushFlag p) {
        i.pf = p;
        flags_exec = false;
    }
    void updf(Inst& i, UpdateFlag u) {
        i.uf = u;
        flags_exec = false;
    }

    uint32_t aop(AddOp op, Opd a, Opd b = {}) {
        const uint32_t d = nv();
        A(op, dvreg(d), a, b);
        return d;
    }
    uint32_t mop(MulOp op, Opd a, Opd b = {}) {
        const uint32_t d = nv();
        M(op, dvreg(d), a, b);
        return d;
    }
    uint32_t addsub(Opd a, Opd b, bool sub) {
        const uint32_t d = nv();
        IADD(dvreg(d), a, b, sub);
        return d;
    }
    uint32_t mov(Opd a) {
        const uint32_t d = nv();
        MOV(dvreg(d), a);
        return d;
    }
    // SFU results go to the register file (Mesa vir_register_allocate.c)
    uint32_t sfu(AddOp op, Opd a) {
        const uint32_t d = nv(kRfOnly);
        A(op, dvreg(d), plainop(a)).flags |= kSfu;
        return d;
    }
    // Operand without unpack, for ops that take none
    Opd plainop(Opd a) {
        if (a.up == Unpack::kNone) return a;
        return vreg(mop(MulOp::kFmov, a));
    }

    // Uniforms: one ldunifrf each, shared within a block
    Opd unif(const Uniform& u) {
        for (const UKey& c : ucache)
            if (same(c.u, u)) return vreg(c.v);
        const uint32_t d = nv(kRfOnly | kCachedTag);
        Inst& i = SIG(qpu::sig::kLdunifrf);
        i.sig_dst = dvreg(d), i.unif = true, i.u = u;
        if (!ucache.push({u, d})) oom = true;
        return vreg(d);
    }
    Opd konst(uint32_t value) {
        Uniform u;
        u.value = value;
        return unif(u);
    }
    Opd k(uint32_t value) {
        uint8_t idx;
        if (qpu::small_imm_index(value, idx)) return simm(idx);
        return konst(value);
    }
    Opd kf(float v) { return k(f2u(v)); }
    Opd ukind(UniformKind kind, uint32_t a = 0) {
        Uniform u;
        u.kind = kind, u.a = a;
        return unif(u);
    }

    bool diverged() const { return exec != kNone && (depth > 0 || ret_in_cf); }
    void exec_flags() {
        if (flags_exec) return;
        MOV(Dst{}, vreg(exec)).pf = PushFlag::kPushZ;
        flags_exec = true;
    }

    // Blocks and labels; the current block is always the last one
    uint32_t label() {
        if (!lbl.push(kNone)) oom = true;
        return static_cast<uint32_t>(lbl.size() - 1);
    }
    uint32_t cur_block() const { return f.blocks() - 1; }
    void new_block() {
        ucache.clear();
        if (!f.block_start.empty() && f.block_start.back() == f.code.size()) return;
        if (!f.block_start.push(static_cast<uint32_t>(f.code.size()))) oom = true;
    }
    void start(uint32_t l) {
        new_block();
        lbl[l] = cur_block();
        flags_exec = false;
    }
    void branch(BranchCond c, uint32_t l, bool loop_back = false) {
        Inst i;
        i.kind = Inst::Kind::kBranch, i.bcond = c, i.target = l, i.unif = true;
        // pixels not dispatched or discarded do not keep a loop going (Mesa ntq_emit_nonuniform_loop)
        if (loop_back && fs) i.msfign = qpu::Msfign::kP;
        emit(i);
        const bool keep = flags_exec;
        new_block();
        flags_exec = keep;
    }
    void thrsw() {
        Inst& i = SIG(qpu::sig::kThrsw);
        (void)i;
        last_thrsw = depth == 0 && !dead ? static_cast<uint32_t>(f.code.size() - 1) : kNone;
        any_thrsw = true;
        flags_exec = false;
        ucache.clear();
    }

    // Variables
    uint32_t var(Vec<uint32_t>& v, uint32_t i) {
        if (i >= v.size()) return kNone;
        if (v[i] == kNone) v[i] = nv(kVarTag);
        return v[i];
    }
    bool is_var(const Opd& o) const { return o.k == Opd::K::kV && (f.vregs[o.v].flags & kVarTag); }

    static bool reads(const Inst& i, uint32_t v) {
        for (int s = 0; s < num_src(i); ++s)
            if (i.src[s].k == Opd::K::kV && i.src[s].v == v) return true;
        return cond_write(i) && i.dst.k == Dst::K::kV && i.dst.v == v;
    }
    static bool writes(const Inst& i, uint32_t v) {
        return (i.dst.k == Dst::K::kV && i.dst.v == v) || (i.sig_dst.k == Dst::K::kV && i.sig_dst.v == v);
    }

    // Moves the single definition of fresh temp t of this IR instruction onto variable v
    bool retarget(uint32_t t, uint32_t v) {
        if (t < ir_vstart || (f.vregs[t].flags & (kCachedTag | kVarTag)) || f.vregs[t].fixed >= 0) return false;
        if (ir_start < f.block_start.back()) return false;
        uint32_t def = kNone;
        for (uint32_t i = ir_start; i < f.code.size(); ++i) {
            if (!writes(f.code[i], t)) continue;
            if (def != kNone || cond_write(f.code[i])) return false;
            def = i;
        }
        if (def == kNone) return false;
        for (uint32_t i = def + 1; i < f.code.size(); ++i)
            if (reads(f.code[i], v) || writes(f.code[i], v)) return false;
        Inst& d = f.code[def];
        if (d.dst.k == Dst::K::kV && d.dst.v == t) d.dst = dvreg(v);
        else d.sig_dst = dvreg(v);
        f.vregs[v].flags |= f.vregs[t].flags & kRfOnly;
        for (uint32_t i = def + 1; i < f.code.size(); ++i)
            for (Opd& o : f.code[i].src)
                if (o.k == Opd::K::kV && o.v == t) o.v = v;
        moved_from = t, moved_to = v;
        return true;
    }
    void set_var(uint32_t v, Opd val) {
        if (diverged()) {
            exec_flags();
            MOV(dvreg(v), val).cond = Cond::kIfA;
            return;
        }
        if (val.k == Opd::K::kV && val.up == Unpack::kNone && val.v == v) return;
        if (val.k == Opd::K::kV && val.up == Unpack::kNone && retarget(val.v, v)) return;
        MOV(dvreg(v), val);
    }

    // Operand values
    Opd bitmods(Opd o, bool abs, bool neg) {
        if (abs && neg) return vreg(aop(AddOp::kOr, o, k(0x80000000u)));
        if (abs) return vreg(aop(AddOp::kAnd, o, k(0x7fffffffu)));
        if (neg) return vreg(aop(AddOp::kXor, o, k(0x80000000u)));
        return o;
    }
    Opd plain(FOpd s) {
        Opd o = s.o;
        if (o.up == Unpack::kAbs) {
            o.up = Unpack::kNone;
            return bitmods(o, true, s.neg);
        }
        return bitmods(o, false, s.neg);
    }
    // Abs as input unpack where the op takes it: f32 add ops, fmul, fmov; the round group only on 7.1
    Opd fin(FOpd s, bool abs_ok = true) {
        if (s.neg || (s.o.up == Unpack::kAbs && !abs_ok)) return plain(s);
        return s.o;
    }

    const sh::ConstBuf* find_cbuf(uint16_t binding) const {
        for (const sh::ConstBuf& c : m.cbufs)
            if (c.binding == binding) return &c;
        return nullptr;
    }
    const sh::TempArray* find_array(uint32_t index) const {
        for (const sh::TempArray& a : m.arrays)
            if (index >= a.first && index < a.first + a.len) return &a;
        return nullptr;
    }

    // Constant buffer vec4 with a dynamic index through a general TMU lookup; out of range reads 0
    Opd rel_const(const sh::Src& s, uint32_t comp) {
        const sh::ConstBuf* cb = find_cbuf(s.buf);
        const uint32_t relv = var(temps, s.rel * 4 + s.rel_comp);
        if (!cb || !cb->vec4s || relv == kNone) return fail("bad relative constant read"), simm(0);
        const uint32_t idx = addsub(vreg(relv), k(s.index), false);
        // C: idx < vec4s unsigned (Mesa's ult pattern)
        pushf(A(AddOp::kSub, Dst{}, vreg(idx), k(cb->vec4s)), PushFlag::kPushC);
        const uint32_t cl = nv(), ok = nv();
        MOV(dvreg(cl), simm(0));
        MOV(dvreg(cl), vreg(idx)).cond = Cond::kIfA;
        MOV(dvreg(ok), simm(0));
        MOV(dvreg(ok), k(~0u)).cond = Cond::kIfA;
        const uint32_t off = aop(AddOp::kShl, vreg(cl), simm(4));
        const Opd base = ukind(UniformKind::kCbufAddr, s.buf);
        Inst& t = IADD(dmagic(W::kTmuau), base, vreg(off));
        t.flags |= kTmu, t.unif = true;
        t.u.value = kTmuGeneralVec4 | (fs ? 0 : kTmuGeneralPerPixel);
        thrsw();
        uint32_t w[4];
        for (uint32_t c = 0; c < 4; ++c) {
            w[c] = nv(kRfOnly);
            Inst& l = SIG(qpu::sig::kLdtmu);
            l.sig_dst = dvreg(w[c]), l.flags |= kTmu;
        }
        pushf(MOV(Dst{}, vreg(ok)), PushFlag::kPushZ);
        const uint32_t z = nv();
        MOV(dvreg(z), vreg(w[comp]));
        MOV(dvreg(z), simm(0)).cond = Cond::kIfA;
        return vreg(z);
    }

    // Dynamically indexed temp: compare chain, out of range reads 0
    Opd array_read(const sh::Src& s, uint32_t comp) {
        const sh::TempArray* a = find_array(s.index);
        const uint32_t relv = var(temps, s.rel * 4 + s.rel_comp);
        if (!a || relv == kNone) return fail("relative temp outside a declared array"), simm(0);
        const uint32_t idx = addsub(vreg(relv), k(s.index - a->first), false);
        const uint32_t r = nv();
        MOV(dvreg(r), simm(0));
        for (uint32_t e = 0; e < a->len; ++e) {
            pushf(A(AddOp::kXor, Dst{}, vreg(idx), k(e)), PushFlag::kPushZ);
            MOV(dvreg(r), vreg(var(temps, (a->first + e) * 4 + comp))).cond = Cond::kIfA;
        }
        return vreg(r);
    }
    void array_write(const sh::Dst& d, uint32_t comp, Opd val) {
        const sh::TempArray* a = find_array(d.index);
        const uint32_t relv = var(temps, d.rel * 4 + d.rel_comp);
        if (!a || relv == kNone) {
            fail("relative temp outside a declared array");
            return;
        }
        const uint32_t idx = addsub(vreg(relv), k(d.index - a->first), false);
        const uint32_t v = mov(val);
        for (uint32_t e = 0; e < a->len; ++e) {
            if (diverged()) {
                MOV(Dst{}, vreg(exec)).pf = PushFlag::kPushZ;
                updf(A(AddOp::kXor, Dst{}, vreg(idx), k(e)), UpdateFlag::kAndZ);
            } else {
                pushf(A(AddOp::kXor, Dst{}, vreg(idx), k(e)), PushFlag::kPushZ);
            }
            MOV(dvreg(var(temps, (a->first + e) * 4 + comp)), vreg(v)).cond = Cond::kIfA;
        }
        flags_exec = false;
    }

    // Raw 32-bit value of component c of a source
    Opd raw(const sh::Src& s, uint32_t c) {
        const uint32_t comp = sh::swz_comp(s.swizzle, static_cast<uint8_t>(c));
        switch (s.file) {
        case sh::File::kTemp: {
            if (s.rel != sh::kNoRel) return array_read(s, comp);
            const uint32_t v = var(temps, s.index * 4 + comp);
            if (v == kNone) return fail("temp index out of range"), simm(0);
            return vreg(v);
        }
        case sh::File::kInput:
            if (s.rel != sh::kNoRel) return fail("relative input indexing unsupported"), simm(0);
            return input(s.index, comp);
        case sh::File::kOutput: {
            const uint32_t v = var(outs, s.index * 4 + comp);
            if (v == kNone || s.rel != sh::kNoRel) return fail("bad output read"), simm(0);
            return vreg(v);
        }
        case sh::File::kConst: {
            if (s.rel != sh::kNoRel) return rel_const(s, comp);
            if (!find_cbuf(s.buf)) return fail("constant buffer not declared"), simm(0);
            Uniform u;
            u.kind = UniformKind::kCbufWord, u.a = s.buf, u.b = (s.index * 4 + comp) * 4;
            return unif(u);
        }
        case sh::File::kImm: {
            const size_t i = static_cast<size_t>(s.index) * 4 + comp;
            if (i >= m.imm.size()) return fail("immediate out of range"), simm(0);
            return k(m.imm[i]);
        }
        default:
            return fail("bad source file"), simm(0);
        }
    }
    FOpd fsrc(const sh::Src& s, uint32_t c) {
        FOpd r;
        r.o = raw(s, c);
        if (s.abs) r.o.up = Unpack::kAbs;
        r.neg = s.neg;
        return r;
    }
    Opd asrc(const sh::Src& s, uint32_t c) { return bitmods(raw(s, c), s.abs, s.neg); }

    // Inputs
    Opd input(uint32_t i, uint32_t comp) {
        if (i >= m.inputs.size()) return fail("input index out of range"), simm(0);
        if (fs) {
            const uint32_t v = ins[i * 4 + comp];
            return v == kNone ? simm(0) : vreg(v);
        }
        const sh::Io& io = m.inputs[i];
        uint32_t row = kNone;
        if (io.sem == sh::Sem::kVertexId) {
            row = comp == 0 ? vid_row : kNone;
        } else if (io.sem == sh::Sem::kInstanceId) {
            row = comp == 0 ? iid_row : kNone;
        } else if (io.sem == sh::Sem::kGeneric && io.index < kMaxVsAttribs) {
            uint32_t cc = comp;
            if ((vk->swap_rb >> io.index & 1) && (cc == 0 || cc == 2)) cc = 2 - cc;
            if (cc < out.vattr_sizes[io.index]) row = attr_row[io.index] + cc;
            else if (cc == 3) return k(vk->attr_int >> io.index & 1 ? 1u : f2u(1.0f));
        } else {
            return fail("vertex input semantic unsupported"), simm(0);
        }
        if (row == kNone) return simm(0);
        if (row < vpm.size() && vpm[row] != kNone) return vreg(vpm[row]);
        const uint32_t d = nv(kRfOnly);
        A(AddOp::kLdvpmvIn, dvreg(d), k(row)).flags |= kVpm;
        if (depth == 0 && !dead) {
            if (vpm.size() <= row) {
                const size_t n = vpm.size();
                if (!vpm.resize(row + 1)) oom = true;
                for (size_t r = n; r < vpm.size(); ++r) vpm[r] = kNone;
            }
            if (row < vpm.size()) vpm[row] = d, f.vregs[d].flags |= kCachedTag;
        }
        return vreg(d);
    }

    // Destination writes: all results first, since a destination may be a source of the same instruction
    void wr(const sh::Dst& d, uint32_t c, Opd val) {
        if (d.sat) {
            const uint32_t lo = aop(AddOp::kFmax, val, simm(0));
            val = vreg(aop(AddOp::kFmin, vreg(lo), kf(1.0f)));
        }
        if (d.file == sh::File::kTemp && d.rel != sh::kNoRel) return array_write(d, c, val);
        if (d.rel != sh::kNoRel) {
            fail("relative destination unsupported");
            return;
        }
        uint32_t v = kNone;
        if (d.file == sh::File::kTemp) v = var(temps, d.index * 4 + c);
        else if (d.file == sh::File::kOutput) v = var(outs, d.index * 4 + c);
        else if (d.file == sh::File::kNone) return;
        if (v == kNone) {
            fail("bad destination");
            return;
        }
        set_var(v, val);
    }
    void write_all(const sh::Dst& d, Opd* r) {
        uint32_t dv[4] = {kNone, kNone, kNone, kNone};
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(d.mask >> c & 1) || d.rel != sh::kNoRel) continue;
            if (d.file == sh::File::kTemp) dv[c] = var(temps, d.index * 4 + c);
            else if (d.file == sh::File::kOutput) dv[c] = var(outs, d.index * 4 + c);
        }
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(d.mask >> c & 1) || !is_var(r[c])) continue;
            bool clash = d.rel != sh::kNoRel;
            for (uint32_t o = 0; o < 4; ++o) clash |= o != c && dv[o] == r[c].v;
            if (clash) r[c] = vreg(mov(r[c]));
        }
        // a temp moved onto one component's variable is read from there by the others
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(d.mask >> c & 1)) continue;
            moved_from = kNone;
            wr(d, c, r[c]);
            for (uint32_t o = c + 1; o < 4 && moved_from != kNone; ++o)
                if (r[o].k == Opd::K::kV && r[o].v == moved_from) r[o].v = moved_to;
        }
    }

    uint32_t bool_of(Cond cond) {
        const uint32_t t = nv();
        MOV(dvreg(t), simm(0));
        MOV(dvreg(t), k(~0u)).cond = cond;
        return t;
    }
    Opd select(Cond cond, Opd yes, Opd no) {
        const uint32_t t = nv();
        MOV(dvreg(t), no);
        MOV(dvreg(t), yes).cond = cond;
        return vreg(t);
    }

    // Flag patterns of the comparisons (Mesa nir_to_vir.c ntq_emit_comparison)
    Opd compare(const sh::Inst& in, uint32_t c) {
        using O = sh::Op;
        const O op = in.op;
        if (op == O::kSlt || op == O::kSle || op == O::kSeq || op == O::kSne || op == O::kSge || op == O::kSgt) {
            Opd a = fin(fsrc(in.src[0], c)), b = fin(fsrc(in.src[1], c));
            fix2(a, b);
            if (op == O::kSge || op == O::kSgt) {
                Opd t = a;
                a = b, b = t;
            }
            Inst& i = A(AddOp::kFcmp, Dst{}, a, b);
            PushFlag p = op == O::kSeq || op == O::kSne ? PushFlag::kPushZ
                         : op == O::kSlt || op == O::kSgt ? PushFlag::kPushN
                                                          : PushFlag::kPushC;
            pushf(i, p);
            return vreg(bool_of(op == O::kSne ? Cond::kIfNA : Cond::kIfA));
        }
        const Opd a = raw(in.src[0], c), b = raw(in.src[1], c);
        switch (op) {
        case O::kIEq: case O::kINe:
            pushf(A(AddOp::kXor, Dst{}, a, b), PushFlag::kPushZ);
            return vreg(bool_of(op == O::kIEq ? Cond::kIfA : Cond::kIfNA));
        case O::kILt: case O::kIGe:
            // min(b, a).pushc: C when a < b
            pushf(A(AddOp::kMin, Dst{}, b, a), PushFlag::kPushC);
            return vreg(bool_of(op == O::kILt ? Cond::kIfA : Cond::kIfNA));
        default: // ULt / UGe: sub(a, b).pushc: C when a < b unsigned
            pushf(A(AddOp::kSub, Dst{}, a, b), PushFlag::kPushC);
            return vreg(bool_of(op == O::kULt ? Cond::kIfA : Cond::kIfNA));
        }
    }

    // a + b with pending negations folded into fadd / fsub
    Opd fadd(FOpd a, FOpd b) {
        if (a.neg && b.neg) return vreg(aop(AddOp::kFadd, plain(a), plain(b)));
        if (b.neg) return vreg(aop(AddOp::kFsub, a.o, b.o));
        if (a.neg) return vreg(aop(AddOp::kFsub, b.o, a.o));
        return vreg(aop(AddOp::kFadd, a.o, b.o));
    }
    // a * b: the sign of the product stays pending
    FOpd fmul(FOpd a, FOpd b) {
        FOpd r;
        Opd x = a.o, y = b.o;
        fix2(x, y);
        r.o = vreg(mop(MulOp::kFmul, x, y));
        r.neg = a.neg != b.neg;
        return r;
    }
    Opd round(AddOp op, FOpd a) { return vreg(aop(op, fin(a, v71()))); }

    uint32_t imul(Opd a, Opd b) {
        // multop leaves the high partial products in rtop for umul24 (Mesa vir_UMUL)
        fix2(a, b);
        M(MulOp::kMultop, Dst{}, a, b).flags |= kRtop;
        const uint32_t d = nv();
        M(MulOp::kUmul24, dvreg(d), a, b).flags |= kRtop;
        return d;
    }
    // Unsigned n / d: two float estimates kept below the quotient by a reciprocal biased 2^-18 low, then
    // remainder corrections; x / 0 = x % 0 = 0 as the IR defines
    void udivmod(Opd n, Opd d, Opd& q, Opd& rem) {
        const uint32_t rc = sfu(AddOp::kRecip, vreg(aop(AddOp::kUtof, d)));
        const Opd rb = vreg(mop(MulOp::kFmul, vreg(rc), kf(1.0f - 1.0f / 262144.0f)));
        const uint32_t qv = nv(), rv = nv();
        A(AddOp::kFtouz, dvreg(qv), vreg(mop(MulOp::kFmul, vreg(aop(AddOp::kUtof, n)), rb)));
        A(AddOp::kSub, dvreg(rv), n, vreg(imul(vreg(qv), d)));
        const uint32_t q1 = aop(AddOp::kFtouz, vreg(mop(MulOp::kFmul, vreg(aop(AddOp::kUtof, vreg(rv))), rb)));
        A(AddOp::kAdd, dvreg(qv), vreg(qv), vreg(q1));
        A(AddOp::kSub, dvreg(rv), vreg(rv), vreg(imul(vreg(q1), d)));
        for (int i = 0; i < 2; ++i) {
            // C: rem < d unsigned
            pushf(A(AddOp::kSub, Dst{}, vreg(rv), d), PushFlag::kPushC);
            A(AddOp::kAdd, dvreg(qv), vreg(qv), simm(1)).cond = Cond::kIfNA;
            A(AddOp::kSub, dvreg(rv), vreg(rv), d).cond = Cond::kIfNA;
        }
        pushf(MOV(Dst{}, d), PushFlag::kPushZ);
        MOV(dvreg(qv), simm(0)).cond = Cond::kIfA;
        MOV(dvreg(rv), simm(0)).cond = Cond::kIfA;
        q = vreg(qv), rem = vreg(rv);
    }

    Opd sin_cos(FOpd x, bool cos) {
        // sin(pi y) of y in [-0.5, 0.5]; the sign flips with each period (Mesa ntq_fsincos)
        FOpd in = fmul(x, FOpd{kf(0.318309886f)});
        Opd t = plain(in);
        if (cos) t = vreg(aop(AddOp::kFadd, t, kf(0.5f)));
        const Opd periods = vreg(aop(AddOp::kFround, t));
        const uint32_t s = sfu(AddOp::kSin, vreg(aop(AddOp::kFsub, t, periods)));
        const uint32_t odd = aop(AddOp::kShl, vreg(aop(AddOp::kFtoin, periods)), k(~0u));
        return vreg(aop(AddOp::kXor, vreg(s), vreg(odd)));
    }

    bool alu(const sh::Inst& in);
    bool tex(const sh::Inst& in);
    bool txs(const sh::Inst& in);
    bool control(const sh::Inst& in);
    bool run();
    bool fs_prologue();
    bool fs_epilogue();
    bool vs_prologue();
    bool vs_epilogue();
    void last_thrsw_mark();
    uint32_t ldvary(sh::Interp ip, bool centroid);
    void varying(sh::Sem sem, uint8_t index, uint8_t comp, sh::Interp ip, bool centroid, uint32_t& dst);
};

bool Sel::alu(const sh::Inst& in) {
    using O = sh::Op;
    Opd r[4];
    const uint8_t mask = in.dst.mask;
    const sh::Src* s = in.src;
    auto F = [&](int i, uint32_t c) { return fsrc(s[i], c); };
    if (in.op == O::kDp2 || in.op == O::kDp3 || in.op == O::kDp4) {
        if (!mask) return true;
        const uint32_t n = in.op == O::kDp2 ? 2 : in.op == O::kDp3 ? 3 : 4;
        FOpd acc = fmul(F(0, 0), F(1, 0));
        for (uint32_t c = 1; c < n; ++c) acc = FOpd{fadd(acc, fmul(F(0, c), F(1, c)))};
        const Opd v = acc.neg ? plain(acc) : acc.o;
        for (uint32_t c = 0; c < 4; ++c) r[c] = v;
        write_all(in.dst, r);
        return true;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        if (!(mask >> c & 1)) continue;
        switch (in.op) {
        case O::kMov: r[c] = asrc(s[0], c); break;
        case O::kSel: {
            const Opd cond = asrc(s[0], c), a = asrc(s[1], c), b = asrc(s[2], c);
            pushf(MOV(Dst{}, cond), PushFlag::kPushZ);
            r[c] = select(Cond::kIfNA, a, b);
            break;
        }
        case O::kAdd: r[c] = fadd(F(0, c), F(1, c)); break;
        case O::kMul: r[c] = plain(fmul(F(0, c), F(1, c))); break;
        case O::kMad: r[c] = fadd(fmul(F(0, c), F(1, c)), F(2, c)); break;
        case O::kDiv: {
            const FOpd a = F(0, c), b = F(1, c);
            const uint32_t rb = sfu(AddOp::kRecip, plain(FOpd{b.o, false}));
            r[c] = plain(fmul(a, FOpd{vreg(rb), b.neg}));
            break;
        }
        case O::kMin: case O::kMax: {
            Opd a = fin(F(0, c)), b = fin(F(1, c));
            // fmax tells itself from fmin by operand order: equal operands are a move (qpu.cc)
            if (a.k == b.k && a.v == b.v && a.up == b.up) r[c] = vreg(mop(MulOp::kFmov, a));
            else r[c] = vreg(aop(in.op == O::kMin ? AddOp::kFmin : AddOp::kFmax, a, b));
            break;
        }
        case O::kRcp: r[c] = vreg(sfu(AddOp::kRecip, plain(F(0, c)))); break;
        case O::kRsq: r[c] = vreg(sfu(AddOp::kRsqrt, plain(F(0, c)))); break;
        case O::kSqrt: r[c] = vreg(sfu(AddOp::kRecip, vreg(sfu(AddOp::kRsqrt, plain(F(0, c)))))); break;
        case O::kExp2: r[c] = vreg(sfu(AddOp::kExp, plain(F(0, c)))); break;
        case O::kLog2: r[c] = vreg(sfu(AddOp::kLog, plain(F(0, c)))); break;
        case O::kPow: {
            const uint32_t l = sfu(AddOp::kLog, plain(F(0, c)));
            r[c] = vreg(sfu(AddOp::kExp, plain(fmul(FOpd{vreg(l)}, F(1, c)))));
            break;
        }
        case O::kSin: r[c] = sin_cos(F(0, c), false); break;
        case O::kCos: r[c] = sin_cos(F(0, c), true); break;
        case O::kFloor: r[c] = round(AddOp::kFfloor, F(0, c)); break;
        case O::kCeil: r[c] = round(AddOp::kFceil, F(0, c)); break;
        case O::kTrunc: r[c] = round(AddOp::kFtrunc, F(0, c)); break;
        case O::kRound: r[c] = round(AddOp::kFround, F(0, c)); break;
        case O::kFract: {
            const Opd x = plain(F(0, c));
            r[c] = vreg(aop(AddOp::kFsub, x, vreg(aop(AddOp::kFfloor, x))));
            break;
        }
        case O::kSign: {
            const Opd x = plain(F(0, c));
            const uint32_t t = nv();
            MOV(dvreg(t), simm(0));
            pushf(A(AddOp::kFcmp, Dst{}, simm(0), x), PushFlag::kPushN);
            MOV(dvreg(t), kf(1.0f)).cond = Cond::kIfA;
            pushf(A(AddOp::kFcmp, Dst{}, x, simm(0)), PushFlag::kPushN);
            MOV(dvreg(t), kf(-1.0f)).cond = Cond::kIfA;
            r[c] = vreg(t);
            break;
        }
        case O::kDdx: case O::kDdy: {
            if (!fs) {
                r[c] = simm(0);
                break;
            }
            const Opd d = round(in.op == O::kDdx ? AddOp::kFdx : AddOp::kFdy, F(0, c));
            // window y = scale * hardware y + offset: derivatives along y take the scale
            r[c] = in.op == O::kDdx ? d : vreg(mop(MulOp::kFmul, d, ukind(UniformKind::kFragCoordYScale)));
            break;
        }
        case O::kSlt: case O::kSle: case O::kSeq: case O::kSne: case O::kSge: case O::kSgt:
        case O::kILt: case O::kIGe: case O::kIEq: case O::kINe: case O::kULt: case O::kUGe:
            r[c] = compare(in, c);
            break;
        case O::kIAdd: r[c] = vreg(addsub(raw(s[0], c), raw(s[1], c), false)); break;
        case O::kISub: r[c] = vreg(addsub(raw(s[0], c), raw(s[1], c), true)); break;
        case O::kIMul: r[c] = vreg(imul(raw(s[0], c), raw(s[1], c))); break;
        case O::kINeg: r[c] = vreg(aop(AddOp::kNeg, raw(s[0], c))); break;
        case O::kIAbs: {
            const Opd x = raw(s[0], c);
            r[c] = vreg(aop(AddOp::kMax, x, vreg(aop(AddOp::kNeg, x))));
            break;
        }
        case O::kIMin: r[c] = vreg(aop(AddOp::kMin, raw(s[0], c), raw(s[1], c))); break;
        case O::kIMax: r[c] = vreg(aop(AddOp::kMax, raw(s[0], c), raw(s[1], c))); break;
        case O::kUMin: r[c] = vreg(aop(AddOp::kUmin, raw(s[0], c), raw(s[1], c))); break;
        case O::kUMax: r[c] = vreg(aop(AddOp::kUmax, raw(s[0], c), raw(s[1], c))); break;
        case O::kShl: r[c] = vreg(aop(AddOp::kShl, raw(s[0], c), raw(s[1], c))); break;
        case O::kIShr: r[c] = vreg(aop(AddOp::kAsr, raw(s[0], c), raw(s[1], c))); break;
        case O::kUShr: r[c] = vreg(aop(AddOp::kShr, raw(s[0], c), raw(s[1], c))); break;
        case O::kAnd: r[c] = vreg(aop(AddOp::kAnd, raw(s[0], c), raw(s[1], c))); break;
        case O::kOr: r[c] = vreg(aop(AddOp::kOr, raw(s[0], c), raw(s[1], c))); break;
        case O::kXor: r[c] = vreg(aop(AddOp::kXor, raw(s[0], c), raw(s[1], c))); break;
        case O::kNot: r[c] = vreg(aop(AddOp::kNot, raw(s[0], c))); break;
        case O::kI2F: r[c] = vreg(aop(AddOp::kItof, raw(s[0], c))); break;
        case O::kU2F: r[c] = vreg(aop(AddOp::kUtof, raw(s[0], c))); break;
        case O::kF2I: r[c] = vreg(aop(AddOp::kFtoiz, raw(s[0], c))); break;
        case O::kF2U: r[c] = vreg(aop(AddOp::kFtouz, raw(s[0], c))); break;
        case O::kUDiv: case O::kUMod: {
            Opd q, rem;
            udivmod(raw(s[0], c), raw(s[1], c), q, rem);
            r[c] = in.op == O::kUDiv ? q : rem;
            break;
        }
        case O::kIDiv: case O::kIMod: {
            // magnitudes divided, the sign applied as (x ^ s) - s
            const Opd a = raw(s[0], c), b = raw(s[1], c);
            Opd q, rem;
            udivmod(vreg(aop(AddOp::kMax, a, vreg(aop(AddOp::kNeg, a)))), vreg(aop(AddOp::kMax, b, vreg(aop(AddOp::kNeg, b)))), q, rem);
            const Opd sg = vreg(aop(AddOp::kAsr, in.op == O::kIDiv ? vreg(aop(AddOp::kXor, a, b)) : a, k(~0u)));
            r[c] = vreg(aop(AddOp::kSub, vreg(aop(AddOp::kXor, in.op == O::kIDiv ? q : rem, sg)), sg));
            break;
        }
        default:
            return fail("IR op unsupported by the V3D backend");
        }
    }
    write_all(in.dst, r);
    return true;
}

bool Sel::txs(const sh::Inst& in) {
    const TexLayout L = tex_layout(in.target);
    const Opd lod = raw(in.src[0], 0);
    const Opd levels = ukind(UniformKind::kTexLevels, in.unit);
    auto minify = [&](UniformKind kind) {
        return vreg(aop(AddOp::kUmax, vreg(aop(AddOp::kShr, ukind(kind, in.unit), lod)), simm(1)));
    };
    using T = sh::TexTarget;
    Opd v[4] = {simm(0), simm(0), simm(0), levels};
    v[0] = minify(UniformKind::kTexWidth);
    if (in.target == T::k1DArray || in.target == T::kShadow1DArray) v[1] = ukind(UniformKind::kTexLayers, in.unit);
    else if (L.dims >= 2 || L.cube) v[1] = minify(UniformKind::kTexHeight);
    if (in.target == T::k3D) v[2] = minify(UniformKind::kTexDepth);
    else if (in.target == T::k2DArray || in.target == T::kShadow2DArray || in.target == T::kCubeArray ||
             in.target == T::kShadowCubeArray)
        v[2] = ukind(UniformKind::kTexLayers, in.unit);
    Opd r[4];
    for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        // C: lod < levels unsigned, else all zero (as gpu/core/util/sw_tex.cc)
        pushf(A(AddOp::kSub, Dst{}, lod, levels), PushFlag::kPushC);
        r[c] = select(Cond::kIfA, v[c], simm(0));
    }
    write_all(in.dst, r);
    return true;
}

bool Sel::tex(const sh::Inst& in) {
    using O = sh::Op;
    if (in.op == O::kTxd || in.op == O::kTg4 || in.op == O::kLodq) return fail("Txd, Tg4 and Lodq unsupported");
    const TexLayout L = tex_layout(in.target);
    if (!L.ok) return fail("texture target unsupported");
    if (in.op == O::kTxs) return txs(in);
    const uint8_t mask = in.dst.mask & 0xf;
    if (!mask) return true;
    const bool txf = in.op == O::kTxf;
    if (txf && L.cube) return fail("Txf on a cube map");
    const sh::Src& s0 = in.src[0];
    auto C = [&](uint32_t c) { return txf ? raw(s0, c) : plain(fsrc(s0, c)); };
    Opd coord[3], layer, ref, lodb;
    bool has_layer = L.layer != kNo, has_ref = L.ref != kNo, has_lodb = false;
    Opd q;
    if (in.op == O::kTxp) q = vreg(sfu(AddOp::kRecip, plain(fsrc(s0, 3))));
    for (uint32_t c = 0; c < L.dims; ++c) {
        coord[c] = C(c);
        if (in.op == O::kTxp) coord[c] = vreg(mop(MulOp::kFmul, coord[c], q));
        if (txf && in.offset[c]) coord[c] = vreg(addsub(coord[c], k(static_cast<uint32_t>(int32_t(in.offset[c]))), false));
    }
    if (has_layer) layer = C(L.layer);
    if (has_ref) {
        ref = L.ref == kRefS1 ? plain(fsrc(in.src[1], 1)) : C(L.ref);
        if (in.op == O::kTxp && L.ref != 3) ref = vreg(mop(MulOp::kFmul, ref, q));
    }
    if (in.op == O::kTxb || in.op == O::kTxl) lodb = plain(fsrc(in.src[1], 0)), has_lodb = true;
    if (txf) lodb = raw(in.src[1], 0), has_lodb = true;

    uint32_t p2 = kP2Default;
    if (!txf)
        for (uint32_t c = 0; c < 3; ++c) p2 |= (static_cast<uint32_t>(in.offset[c]) & 0xf) << (8 + 4 * c);
    if (in.op == O::kTxl && L.cube) p2 |= kP2DisableAutoLod;

    // register writes in Mesa's order, S last as the retiring write (Mesa v3d_tex.c)
    uint32_t writes = 1;
    auto tmu = [&](uint8_t w, Opd v) {
        MOV(dmagic(w), v).flags |= kTmu;
        ++writes;
    };
    if (L.dims > 1) tmu(W::kTmut, coord[1]);
    if (L.dims > 2) tmu(W::kTmur, coord[2]);
    if (has_layer) tmu(W::kTmui, layer);
    if (has_lodb) tmu(W::kTmub, lodb);
    if (has_ref) tmu(W::kTmudref, ref);
    auto wrtmuc = [&](UniformKind kind, uint32_t value) {
        Inst& w = SIG(qpu::sig::kWrtmuc);
        w.unif = true, w.u.kind = kind, w.u.a = in.unit, w.u.value = value, w.flags |= kTmu;
    };
    wrtmuc(UniformKind::kTexConfigP0, mask);
    const uint32_t p1 = kP1Out32 | (L.rect ? kP1Unnorm : 0) | (fs ? 0 : kP1PerPixel);
    wrtmuc(txf ? UniformKind::kConstant : UniformKind::kTexConfigP1, p1);
    if (p2 != kP2Default) wrtmuc(UniformKind::kConstant, p2);
    const uint8_t retire = txf ? W::kTmusf : L.cube ? W::kTmuscm : in.op == O::kTxl ? W::kTmuslod : W::kTmus;
    MOV(dmagic(retire), coord[0]).flags |= kTmu;
    // the input FIFO has 16 entries across the threads (Mesa v3d_tex.c)
    const uint32_t t = writes <= 4 ? 4 : writes <= 8 ? 2 : 1;
    if (t < f.max_threads) f.max_threads = t;
    thrsw();
    Opd r[4];
    for (uint32_t c = 0; c < 4; ++c) {
        if (!(mask >> c & 1)) continue;
        const uint32_t d = nv(kRfOnly);
        Inst& l = SIG(qpu::sig::kLdtmu);
        l.sig_dst = dvreg(d), l.flags |= kTmu;
        r[c] = vreg(d);
    }
    write_all(in.dst, r);
    return true;
}

bool Sel::control(const sh::Inst& in) {
    using O = sh::Op;
    switch (in.op) {
    case O::kIf: {
        const Opd c = asrc(in.src[0], 0);
        Cf e{false, 2 * depth + 1, 2 * depth + 2, label(), label(), false};
        // A: active and the condition is false
        if (diverged()) {
            exec_flags();
            updf(MOV(Dst{}, c), UpdateFlag::kAndZ);
        } else {
            pushf(MOV(Dst{}, c), PushFlag::kPushZ);
        }
        MOV(dvreg(exec), k(e.id_a)).cond = Cond::kIfA;
        flags_exec = false;
        if (!cf.push(e)) oom = true;
        ++depth;
        exec_flags();
        branch(BranchCond::kAllNa, e.lbl_a);
        return true;
    }
    case O::kElse: {
        if (cf.empty() || cf.back().loop || cf.back().has_else) return fail("unbalanced Else");
        Cf& e = cf.back();
        e.has_else = true;
        const Cf ec = e;
        exec_flags();
        MOV(dvreg(exec), k(ec.id_b)).cond = Cond::kIfA;
        flags_exec = false;
        start(ec.lbl_a);
        pushf(A(AddOp::kXor, Dst{}, vreg(exec), k(ec.id_a)), PushFlag::kPushZ);
        MOV(dvreg(exec), simm(0)).cond = Cond::kIfA;
        exec_flags();
        branch(BranchCond::kAllNa, ec.lbl_b);
        return true;
    }
    case O::kEndIf: {
        if (cf.empty() || cf.back().loop) return fail("unbalanced EndIf");
        const Cf e = cf.back();
        cf.pop();
        --depth;
        start(e.has_else ? e.lbl_b : e.lbl_a);
        pushf(A(AddOp::kXor, Dst{}, vreg(exec), k(e.has_else ? e.id_b : e.id_a)), PushFlag::kPushZ);
        MOV(dvreg(exec), simm(0)).cond = Cond::kIfA;
        flags_exec = false;
        return true;
    }
    case O::kLoop: {
        Cf e{true, 2 * depth + 1, 2 * depth + 2, label(), kNone, false};
        start(e.lbl_a);
        if (!cf.push(e)) oom = true;
        ++depth;
        return true;
    }
    case O::kBreak: case O::kCont: {
        uint32_t i = static_cast<uint32_t>(cf.size());
        while (i > 0 && !cf[i - 1].loop) --i;
        if (!i) return fail("Break or Cont outside a loop");
        exec_flags();
        MOV(dvreg(exec), k(in.op == O::kBreak ? cf[i - 1].id_b : cf[i - 1].id_a)).cond = Cond::kIfA;
        flags_exec = false;
        return true;
    }
    case O::kEndLoop: {
        if (cf.empty() || !cf.back().loop) return fail("unbalanced EndLoop");
        const Cf e = cf.back();
        pushf(A(AddOp::kXor, Dst{}, vreg(exec), k(e.id_a)), PushFlag::kPushZ);
        MOV(dvreg(exec), simm(0)).cond = Cond::kIfA;
        flags_exec = false;
        exec_flags();
        branch(BranchCond::kAnyA, e.lbl_a, true);
        cf.pop();
        --depth;
        pushf(A(AddOp::kXor, Dst{}, vreg(exec), k(e.id_b)), PushFlag::kPushZ);
        MOV(dvreg(exec), simm(0)).cond = Cond::kIfA;
        flags_exec = false;
        return true;
    }
    case O::kRet:
        if (depth == 0) {
            branch(BranchCond::kAlways, lbl_end);
            dead = true;
        } else {
            exec_flags();
            MOV(dvreg(exec), k(~0u)).cond = Cond::kIfA;
            flags_exec = false;
            ret_in_cf = true;
        }
        return true;
    case O::kKill: {
        if (!fs) return fail("Kill outside a fragment shader");
        out.discards = true;
        const bool always = in.src[0].file == sh::File::kNone;
        Cond cond = Cond::kIfA;
        if (diverged()) {
            exec_flags();
            if (!always) updf(MOV(Dst{}, asrc(in.src[0], 0)), UpdateFlag::kAndNZ);
        } else if (!always) {
            pushf(MOV(Dst{}, asrc(in.src[0], 0)), PushFlag::kPushZ);
            cond = Cond::kIfNA;
        } else {
            cond = Cond::kNone;
        }
        Inst& i = A(AddOp::kSetmsf, Dst{}, simm(0));
        i.cond = cond, i.flags |= kTlb;
        return true;
    }
    case O::kNop:
        return true;
    default:
        return fail("IR control op unsupported by the V3D backend");
    }
}

uint32_t Sel::ldvary(sh::Interp ip, bool centroid) {
    const uint32_t vary = nv(kRfOnly);
    SIG(qpu::sig::kLdvary).sig_dst = dvreg(vary);
    // smooth: vary * W + C, noperspective: vary + C, flat: C (Mesa emit_fragment_varying)
    if (ip == sh::Interp::kFlat) return mov(coef());
    if (ip == sh::Interp::kNoPerspective) return aop(AddOp::kFadd, vreg(vary), coef());
    const uint32_t t = mop(MulOp::kFmul, vreg(vary), vreg(centroid ? pay_wc : pay_w));
    out.uses_center_w |= !centroid;
    return aop(AddOp::kFadd, vreg(t), coef());
}

void Sel::varying(sh::Sem sem, uint8_t index, uint8_t comp, sh::Interp ip, bool centroid, uint32_t& dst) {
    VaryingSlot v;
    v.sem = sem, v.index = index, v.comp = comp, v.interp = ip, v.centroid = centroid;
    if (out.fs_inputs.size() >= kMaxFsInputs) {
        fail("too many fragment shader inputs");
        return;
    }
    if (!out.fs_inputs.push(v)) oom = true;
    dst = ldvary(ip, centroid);
}

bool Sel::fs_prologue() {
    // payload (Mesa nir_to_vir.c): 4.2 rf0 W, rf1 centroid W, rf2 Z; 7.1 rf3 W, rf1 centroid W, rf2 Z
    pay_w = nv(kRfOnly), pay_wc = nv(kRfOnly), pay_z = nv(kRfOnly);
    f.vregs[pay_w].fixed = v71() ? 3 : 0, f.vregs[pay_wc].fixed = 1, f.vregs[pay_z].fixed = 2;
    if (!ins.resize(m.inputs.size() * 4)) oom = true;
    for (uint32_t& v : ins) v = kNone;
    bool point_coord = false;
    for (const sh::Io& io : m.inputs) point_coord |= io.sem == sh::Sem::kPointCoord;
    const bool msaa = fk->msaa;
    for (const sh::Io& io : m.inputs)
        if (io.sem == sh::Sem::kPrimitiveId) return fail("primitive id input unsupported");
    // implicit varyings come first, they are not counted (Mesa nir_to_vir.c)
    if (point_coord && fk->is_points) {
        point_x = ldvary(sh::Interp::kSmooth, false);
        point_y = ldvary(sh::Interp::kSmooth, false);
        out.uses_implicit_point_line_varyings = true;
    }
    for (uint32_t i = 0; i < m.inputs.size(); ++i) {
        const sh::Io& io = m.inputs[i];
        if (io.sample && msaa) return fail("per-sample inputs unsupported");
        uint32_t* d = &ins[i * 4];
        const uint8_t mask = io.mask & 0xf;
        switch (io.sem) {
        case sh::Sem::kFragCoord:
            if (mask & 1) d[0] = aop(AddOp::kFxcd, Opd{});
            if (mask & 2) {
                const uint32_t y = aop(AddOp::kFycd, Opd{});
                const uint32_t t = mop(MulOp::kFmul, vreg(y), ukind(UniformKind::kFragCoordYScale));
                d[1] = aop(AddOp::kFadd, vreg(t), ukind(UniformKind::kFragCoordYOffset));
            }
            if (mask & 4) d[2] = pay_z, reads_z = true;
            if (mask & 8) d[3] = sfu(AddOp::kRecip, vreg(pay_w)), out.uses_center_w = true;
            break;
        case sh::Sem::kFrontFace:
            d[0] = addsub(vreg(aop(AddOp::kRevf, Opd{})), k(~0u), false);
            break;
        case sh::Sem::kPointCoord:
            if (point_x == kNone) {
                d[0] = mov(simm(0)), d[1] = mov(simm(0));
            } else {
                d[0] = point_x;
                d[1] = fk->point_coord_upper_left ? aop(AddOp::kFsub, kf(1.0f), vreg(point_y)) : point_y;
            }
            break;
        case sh::Sem::kSampleMask:
            d[0] = aop(AddOp::kMsf, Opd{});
            f.code.back().flags |= kTlb;
            break;
        case sh::Sem::kHelper: {
            Inst& i = A(AddOp::kMsf, Dst{}, Opd{});
            i.flags |= kTlb;
            pushf(i, PushFlag::kPushZ);
            d[0] = bool_of(Cond::kIfA);
            break;
        }
        case sh::Sem::kSampleId:
            d[0] = msaa ? aop(AddOp::kSampid, Opd{}) : mov(simm(0));
            break;
        case sh::Sem::kSamplePos: case sh::Sem::kLayer: case sh::Sem::kViewport:
            return fail("fragment input semantic unsupported");
        default: {
            const bool cen = io.centroid && msaa;
            for (uint8_t c = 0; c < 4; ++c)
                if (mask >> c & 1) varying(io.sem, io.index, c, io.interp, cen, d[c]);
            if (io.sem == sh::Sem::kColor && fk->two_side) {
                uint32_t back[4] = {kNone, kNone, kNone, kNone};
                for (uint8_t c = 0; c < 4; ++c)
                    if (mask >> c & 1) varying(sh::Sem::kBackColor, io.index, c, io.interp, cen, back[c]);
                // revf is set for back faces (Mesa load_front_face: revf - 1)
                for (uint8_t c = 0; c < 4; ++c) {
                    if (!(mask >> c & 1)) continue;
                    Inst& rv = A(AddOp::kRevf, Dst{}, Opd{});
                    pushf(rv, PushFlag::kPushZ);
                    const Opd v = select(Cond::kIfA, vreg(d[c]), vreg(back[c]));
                    d[c] = v.v;
                }
            }
            break;
        }
        }
    }
    return true;
}

void Sel::last_thrsw_mark() {
    if (last_thrsw != kNone) {
        f.code[last_thrsw].flags |= kLastThrsw;
        return;
    }
    SIG(qpu::sig::kThrsw).flags |= kLastThrsw;
    ucache.clear();
    flags_exec = false;
}

bool Sel::fs_epilogue() {
    last_thrsw_mark();
    int depth_out = -1, mask_out = -1;
    for (uint32_t i = 0; i < m.outputs.size(); ++i) {
        const sh::Io& io = m.outputs[i];
        if (io.sem == sh::Sem::kDepth) depth_out = int(i);
        else if (io.sem == sh::Sem::kSampleMask) mask_out = int(i);
        else if (io.sem != sh::Sem::kColor) return fail("fragment output semantic unsupported");
    }
    const uint32_t max_rt = v71() ? kMaxRenderTargets71 : kMaxRenderTargets42;
    auto color_out = [&](uint32_t rt) -> int {
        for (uint32_t i = 0; i < m.outputs.size(); ++i)
            if (m.outputs[i].sem == sh::Sem::kColor && m.outputs[i].index == (m.color0_all ? 0 : rt)) return int(i);
        return -1;
    };
    bool any_color = false;
    for (uint32_t rt = 0; rt < max_rt; ++rt) any_color |= fk->rt[rt] != RtWrite::kNone && color_out(rt) >= 0;
    if (mask_out >= 0) {
        const uint32_t msf = aop(AddOp::kMsf, Opd{});
        f.code.back().flags |= kTlb;
        const uint32_t v = aop(AddOp::kAnd, vreg(msf), vreg(var(outs, uint32_t(mask_out) * 4)));
        A(AddOp::kSetmsf, Dst{}, vreg(v)).flags |= kTlb;
    }
    // alpha to coverage narrows the mask by ftoc of colour 0 alpha (Mesa emit_frag_end)
    const bool a2c = fk->sample_alpha_to_coverage && color_out(0) >= 0;
    if (a2c) {
        const uint32_t msf = aop(AddOp::kMsf, Opd{});
        f.code.back().flags |= kTlb;
        const uint32_t cov = aop(AddOp::kFtoc, vreg(var(outs, uint32_t(color_out(0)) * 4 + 3)));
        A(AddOp::kSetmsf, Dst{}, vreg(aop(AddOp::kAnd, vreg(msf), vreg(cov)))).flags |= kTlb;
    }
    // early tests are promoted for shaders without depth or mask output (Mesa emit_frag_end)
    bool early = m.early_depth;
    if (depth_out < 0 && mask_out < 0 && !a2c && any_color) early |= !out.discards || fk->earlyz_with_discard;
    out.disable_ez = !early;
    if (!early || reads_z || !any_color) {
        out.writes_z = true;
        Inst& z = depth_out >= 0 && !m.early_depth ? MOV(dmagic(W::kTlbu), vreg(var(outs, uint32_t(depth_out) * 4)))
                                                    : MOV(dmagic(W::kTlbu), simm(0));
        const bool per_pixel = depth_out >= 0 && !m.early_depth;
        z.unif = true, z.flags |= kTlb;
        z.u.value = 0xffffff00u | kTlbDepth | (per_pixel ? kTlbDepthPerPixel : 0) | kTlbPerPixel;
        if (!any_color) out.discards = true;
    }
    for (uint32_t rt = 0; rt < max_rt; ++rt) {
        const int o = color_out(rt);
        if (fk->rt[rt] == RtWrite::kNone || o < 0) continue;
        out.rt_written |= uint8_t(1u << rt);
        const sh::Io& io = m.outputs[uint32_t(o)];
        uint32_t n = 1;
        for (uint32_t c = 0; c < 4; ++c)
            if (io.mask >> c & 1) n = c + 1;
        Opd v[4];
        for (uint32_t c = 0; c < 4; ++c) {
            v[c] = vreg(var(outs, uint32_t(o) * 4 + c));
            if (fk->clamp_color) v[c] = vreg(aop(AddOp::kFmin, vreg(aop(AddOp::kFmax, v[c], simm(0))), kf(1.0f)));
        }
        if (fk->swap_rb >> rt & 1) {
            n = n < 3 ? 3 : n;
            const Opd t = v[0];
            v[0] = v[2], v[2] = t;
        }
        if (fk->sample_alpha_to_one) v[3] = kf(1.0f);
        uint32_t conf = 0xffffff00u | kTlbPerPixel | (7 - rt) << kTlbRtShift;
        if (fk->rt[rt] == RtWrite::kF32) {
            conf |= kTlbF32 | (n - 1);
            Inst& i = MOV(dmagic(W::kTlbu), v[0]);
            i.unif = true, i.u.value = conf, i.flags |= kTlb;
            for (uint32_t c = 1; c < n; ++c) MOV(dmagic(W::kTlb), v[c]).flags |= kTlb;
        } else {
            conf |= kTlbF16 | kTlbF16Swap | (n >= 3 ? kTlbF16Vec4 : 0);
            Inst& i = A(AddOp::kVfpack, dmagic(W::kTlbu), v[0], v[1]);
            i.unif = true, i.u.value = conf, i.flags |= kTlb;
            if (n >= 3) A(AddOp::kVfpack, dmagic(W::kTlb), v[2], v[3]).flags |= kTlb;
        }
    }
    SIG(qpu::sig::kThrsw).flags |= kThrend;
    return true;
}

bool Sel::vs_prologue() {
    bool vid = false, iid = false;
    for (const sh::Io& io : m.inputs) {
        if (io.sem == sh::Sem::kVertexId) vid = true;
        else if (io.sem == sh::Sem::kInstanceId) iid = true;
        else if (io.sem == sh::Sem::kGeneric && io.index < kMaxVsAttribs) {
            uint32_t n = 0;
            for (uint32_t c = 0; c < 4; ++c)
                if (io.mask >> c & 1) n = c + 1;
            if ((vk->swap_rb >> io.index & 1) && (io.mask & 5)) n = n < 3 ? 3 : n;
            const uint32_t have = vk->attr_size[io.index] ? vk->attr_size[io.index] : 4;
            if (n > have) n = have;
            if (n > out.vattr_sizes[io.index]) out.vattr_sizes[io.index] = uint8_t(n);
        } else {
            return fail("vertex input semantic unsupported");
        }
    }
    // rows: instance id, base instance, vertex id, then the attributes (Mesa ntq_setup_vs_inputs)
    uint32_t row = 0;
    out.uses_iid = iid, out.uses_vid = vid;
    if (iid) iid_row = row++;
    if (vid) vid_row = row++;
    for (uint32_t a = 0; a < kMaxVsAttribs; ++a) {
        attr_row[a] = row;
        // GFXH-1602: the driver makes attribute 0 read one value when builtins are read
        if (a == 0 && coord && out.vattr_sizes[0] == 0 && row > 0) row += 1;
        else row += out.vattr_sizes[a];
    }
    // at least one row: the driver's GFXH-930 / dummy attribute record reads one
    out.vpm_input_size = row ? row : 1;
    return true;
}

bool Sel::vs_epilogue() {
    // without lookups the shader starts in its last segment (Mesa vir_emit_last_thrsw)
    if (any_thrsw) last_thrsw_mark();
    out.single_seg = !any_thrsw;
    int pos = -1, psiz = -1;
    for (uint32_t i = 0; i < m.outputs.size(); ++i) {
        const sh::Io& io = m.outputs[i];
        if (io.sem == sh::Sem::kPosition) pos = int(i);
        else if (io.sem == sh::Sem::kPointSize) psiz = int(i);
        else if (io.sem == sh::Sem::kLayer || io.sem == sh::Sem::kViewport)
            return fail("layer and viewport outputs need a geometry shader");
    }
    if (pos < 0) return fail("vertex shader without position");
    Opd p[4];
    for (uint32_t c = 0; c < 4; ++c) p[c] = vreg(var(outs, uint32_t(pos) * 4 + c));
    const Opd rcp = vreg(sfu(AddOp::kRecip, p[3]));
    uint32_t row = 0;
    auto st = [&](Opd v) {
        A(AddOp::kStvpmv, Dst{}, k(row), v).flags |= kVpm;
        ++row;
    };
    if (coord)
        for (uint32_t c = 0; c < 4; ++c) st(p[c]);
    // screen xy in 1/256 (4.2) or 1/64 (7.1) pixels; 4.2 floors against its double rounding (Mesa v3d_nir_lower_io.c)
    for (uint32_t c = 0; c < 2; ++c) {
        const Opd s = ukind(c ? UniformKind::kViewportYScale : UniformKind::kViewportXScale);
        const Opd t = vreg(mop(MulOp::kFmul, vreg(mop(MulOp::kFmul, p[c], s)), rcp));
        st(v71() ? vreg(aop(AddOp::kFtoin, t)) : vreg(aop(AddOp::kFtoiz, vreg(aop(AddOp::kFfloor, t)))));
    }
    if (!coord) {
        const Opd z = vreg(mop(MulOp::kFmul, vreg(mop(MulOp::kFmul, p[2], ukind(UniformKind::kViewportZScale))), rcp));
        st(vreg(aop(AddOp::kFadd, z, ukind(UniformKind::kViewportZOffset))));
        st(rcp);
    }
    if (vk->point_size && psiz >= 0) {
        st(vreg(var(outs, uint32_t(psiz) * 4)));
        out.point_size_in_vpm = true;
    }
    if (!coord) {
        for (uint32_t i = 0; i < vk->num_varyings; ++i) {
            const VaryingSlot& v = vk->varyings[i];
            Opd val = simm(0);
            for (uint32_t o = 0; o < m.outputs.size(); ++o)
                if (m.outputs[o].sem == v.sem && m.outputs[o].index == v.index && v.comp < 4)
                    val = vreg(var(outs, o * 4 + v.comp));
            st(val);
        }
    }
    // GFXH-1684: VPM writes complete before the end on 4.2 (Mesa emit_vert_end)
    if (!v71()) A(AddOp::kVpmwt, Dst{}).flags |= kVpm;
    out.vpm_output_size = row;
    SIG(qpu::sig::kThrsw).flags |= kThrend;
    return true;
}

bool Sel::run() {
    new_block();
    lbl_end = label();
    if (!temps.resize(size_t(m.temps) * 4) || !outs.resize(m.outputs.size() * 4)) oom = true;
    for (uint32_t& v : temps) v = kNone;
    for (uint32_t& v : outs) v = kNone;
    bool has_cf = false;
    for (const sh::Inst& in : m.code) has_cf |= in.op == sh::Op::kIf || in.op == sh::Op::kLoop;
    if (has_cf) {
        exec = nv();
        MOV(dvreg(exec), simm(0));
    }
    if (fs ? !fs_prologue() : !vs_prologue()) return false;
    for (const sh::Inst& in : m.code) {
        ir_start = static_cast<uint32_t>(f.code.size());
        ir_vstart = static_cast<uint32_t>(f.vregs.size());
        const sh::OpClass cls = sh::op_info(in.op).cls;
        bool ok;
        if (cls == sh::OpClass::kCtl) ok = control(in);
        else if (cls == sh::OpClass::kTex) ok = tex(in);
        else if (cls == sh::OpClass::kD) ok = fail("double ops: lower_doubles() first");
        else if (cls == sh::OpClass::kMem) ok = fail("memory and image ops unsupported");
        else if (sh::is_interp(in.op)) ok = fail("interpolation ops unsupported");
        else if (in.op == sh::Op::kVoteAny) ok = fail("VoteAny unsupported");
        else ok = alu(in);
        if (!ok || why || oom) return false;
    }
    if (!cf.empty()) return fail("unbalanced control flow");
    start(lbl_end);
    if (fs ? !fs_epilogue() : !vs_epilogue()) return false;
    for (Inst& i : f.code) {
        if (i.kind != Inst::Kind::kBranch) continue;
        if (i.target >= lbl.size() || lbl[i.target] == kNone) return fail("branch to an unplaced label");
        i.target = lbl[i.target];
    }
    for (VregInfo& v : f.vregs) v.flags &= ~(kVarTag | kCachedTag);
    return !why && !oom && !f.code.failed() && !f.vregs.failed() && !f.block_start.failed();
}

void reset(Program& p) {
    p.code.clear(), p.uniforms.clear(), p.fs_inputs.clear();
    p.threads = 4, p.single_seg = false, p.spills = 0;
    for (uint8_t& s : p.vattr_sizes) s = 0;
    p.vpm_input_size = p.vpm_output_size = 0;
    p.separate_segments = false;
    p.uses_vid = p.uses_iid = p.uses_biid = p.point_size_in_vpm = false;
    p.rt_written = 0;
    p.writes_z = p.disable_ez = p.uses_center_w = p.uses_pid = false;
    p.uses_implicit_point_line_varyings = p.lock_scoreboard_on_first_thrsw = p.discards = false;
}

bool compile(uint32_t ver, const sh::Module& ir, bool fs, const FsKey* fk, const VsKey* vk, bool coord, Program& out,
             const char** why) {
    const char* w = nullptr;
    reset(out);
    if (ver != qpu::kVer42 && ver != qpu::kVer71) w = "unsupported V3D version";
    else if (!sh::validate(ir, &w)) w = w ? w : "invalid shader IR";
    else if (ir.stage != (fs ? sh::Stage::kFragment : sh::Stage::kVertex)) w = "stage does not match the compile call";
    else if (!fs && vk->num_varyings && !vk->varyings) w = "varyings missing";
    if (w) {
        if (why) *why = w;
        return false;
    }
    Func f;
    f.ver = ver, f.fs = fs;
    Sel s(ver, ir, f, out, fs, coord, fk, vk);
    if (!s.run()) {
        if (why) *why = s.why ? s.why : "out of memory";
        return false;
    }
    if (!fs) {
        // shared input and output segments (Mesa v3d_vs_set_prog_data), sizes in sectors of 8 rows
        const uint32_t in = (out.vpm_input_size + 7) / 8, outs = (out.vpm_output_size + 7) / 8;
        out.vpm_output_size = outs > in ? outs : in;
        if (!out.vpm_output_size) out.vpm_output_size = 1;
        out.vpm_input_size = 0;
        out.separate_segments = false;
    }
    if (!prepare(f, &w)) {
        if (why) *why = w;
        return false;
    }
    if (f.max_threads < 2) {
        if (why) *why = "TMU lookup needs more FIFO entries than two threads have";
        return false;
    }
    for (uint32_t threads = f.max_threads; threads >= 2; threads /= 2) {
        Vec<Loc> loc;
        w = nullptr;
        if (!allocate(f, threads, loc, &w)) continue;
        out.threads = threads;
        if (!schedule(f, loc, threads, out, &w)) break;
        return true;
    }
    if (why) *why = w ? w : "register allocation failed";
    return false;
}

} // namespace
} // namespace cg

bool compile_fs(uint32_t ver, const gpu::shader::Module& ir, const FsKey& key, Program& out, const char** why) {
    return cg::compile(ver, ir, true, &key, nullptr, false, out, why);
}

bool compile_vs(uint32_t ver, const gpu::shader::Module& ir, const VsKey& key, bool coord, Program& out,
                const char** why) {
    return cg::compile(ver, ir, false, nullptr, &key, coord, out, why);
}

} // namespace fb::v3d
