// ISA-agnostic native JIT compiler for GPU shader IR using librivr
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Lowers gpu::shader::Module into rivr SSA IR:
//  - On targets with 16-byte SIMD (FT_VEC, width(IT_VF32) == 16), emits 4-lane
//    IT_VF32/IT_V32 vector IR matching gpu::shader::kLanes == 4.
//  - On all other targets (e.g. scalar RISC-V, i386, SPARC, ARMv7), emits
//    4-lane scalar IT_F32/IT_W IR so rivr's backend performs all per-ISA
//    instruction selection, register allocation, and optimization.

#include "core/shader/jit.h"

#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT

#include "core/mem.h"
#include "core/shader/fmath.h"
#include "core/vec.h"

#include "codegen/jit.h"
#include "codegen/target.h"
#include "comp/compile.h"
#include "comp/ir.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace gpu::shader::jit {
namespace {

using EntryFn = void (*)(RunCtx* ctx);

// Host helper callbacks bound via JitSym (works with -DRIVR_NO_DLOPEN on all targets).
extern "C" {

static void gpu_jit_rsq4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::rsqrt(src[i]);
}
static void gpu_jit_exp2_4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::exp2(src[i]);
}
static void gpu_jit_log2_4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::log2(src[i]);
}
static void gpu_jit_sin4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::sin(src[i]);
}
static void gpu_jit_cos4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::cos(src[i]);
}
static void gpu_jit_floor4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::floor(src[i]);
}
static void gpu_jit_ceil4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::ceil(src[i]);
}
static void gpu_jit_fract4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::fract(src[i]);
}
static void gpu_jit_trunc4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::trunc(src[i]);
}
static void gpu_jit_round4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::round_even(src[i]);
}
static void gpu_jit_sign4(float* dst, const float* src) {
    for (int i = 0; i < 4; ++i) dst[i] = src[i] > 0.0f ? 1.0f : src[i] < 0.0f ? -1.0f : 0.0f;
}
static void gpu_jit_pow4(float* dst, const float* a, const float* b) {
    for (int i = 0; i < 4; ++i) dst[i] = fmath::pow(a[i], b[i]);
}
static void gpu_jit_u2f4(float* dst, const uint32_t* src) {
    for (int i = 0; i < 4; ++i) dst[i] = static_cast<float>(src[i]);
}
static void gpu_jit_f2i4(int32_t* dst, const float* src) {
    for (int i = 0; i < 4; ++i) {
        const float f = src[i];
        if (fmath::isnan(f)) dst[i] = 0;
        else if (f >= 2147483648.0f) dst[i] = 0x7fffffff;
        else if (f <= -2147483648.0f) dst[i] = static_cast<int32_t>(0x80000000u);
        else dst[i] = static_cast<int32_t>(f);
    }
}
static void gpu_jit_f2u4(uint32_t* dst, const float* src) {
    for (int i = 0; i < 4; ++i) {
        const float f = src[i];
        if (!(f > 0.0f)) dst[i] = 0;
        else if (f >= 4294967296.0f) dst[i] = 0xffffffffu;
        else dst[i] = static_cast<uint32_t>(f);
    }
}
static void gpu_jit_idiv4(int32_t* dst, const int32_t* a, const int32_t* b) {
    for (int i = 0; i < 4; ++i) {
        const int32_t y = b[i];
        dst[i] = !y ? 0 : (y == -1 ? static_cast<int32_t>(0u - static_cast<uint32_t>(a[i])) : a[i] / y);
    }
}
static void gpu_jit_udiv4(uint32_t* dst, const uint32_t* a, const uint32_t* b) {
    for (int i = 0; i < 4; ++i) dst[i] = b[i] ? a[i] / b[i] : 0u;
}
static void gpu_jit_imod4(int32_t* dst, const int32_t* a, const int32_t* b) {
    for (int i = 0; i < 4; ++i) {
        const int32_t y = b[i];
        dst[i] = (!y || y == -1) ? 0 : a[i] % y;
    }
}
static void gpu_jit_umod4(uint32_t* dst, const uint32_t* a, const uint32_t* b) {
    for (int i = 0; i < 4; ++i) dst[i] = b[i] ? a[i] % b[i] : 0u;
}
static void gpu_jit_shl4(uint32_t* dst, const uint32_t* a, const uint32_t* b) {
    for (int i = 0; i < 4; ++i) dst[i] = a[i] << (b[i] & 31u);
}
static void gpu_jit_ishr4(int32_t* dst, const int32_t* a, const uint32_t* b) {
    for (int i = 0; i < 4; ++i) dst[i] = a[i] >> (b[i] & 31u);
}
static void gpu_jit_ushr4(uint32_t* dst, const uint32_t* a, const uint32_t* b) {
    for (int i = 0; i < 4; ++i) dst[i] = a[i] >> (b[i] & 31u);
}
static void gpu_jit_ddx4(float* dst, const float* src, uint32_t quad) {
    const float d0 = quad ? src[1] - src[0] : 0.0f;
    const float d1 = quad ? src[3] - src[2] : 0.0f;
    dst[0] = d0;
    dst[1] = d0;
    dst[2] = d1;
    dst[3] = d1;
}
static void gpu_jit_ddy4(float* dst, const float* src, uint32_t quad) {
    const float d0 = quad ? src[2] - src[0] : 0.0f;
    const float d1 = quad ? src[3] - src[1] : 0.0f;
    dst[0] = d0;
    dst[1] = d1;
    dst[2] = d0;
    dst[3] = d1;
}
static void gpu_jit_tex(RunCtx* ctx, uint64_t packed, uint32_t g, uint32_t exec4, const interp::Reg* a,
                        const interp::Reg* b, const interp::Reg* c, interp::Reg* out) {
    if (!ctx->tex_fn || !exec4) {
        *out = interp::Reg{};
        return;
    }
    if (ctx->group_ptr) *ctx->group_ptr = g;
    const auto op = static_cast<gpu::shader::Op>(packed & 0xffu);
    const uint8_t unit = static_cast<uint8_t>((packed >> 8) & 0xffu);
    const auto target = static_cast<TexTarget>((packed >> 16) & 0xffu);
    const auto ret = static_cast<TexRet>((packed >> 24) & 0xffu);
    const int8_t off[3] = {
        static_cast<int8_t>((packed >> 32) & 0xffu),
        static_cast<int8_t>((packed >> 40) & 0xffu),
        static_cast<int8_t>((packed >> 48) & 0xffu),
    };
    const interp::TexReq q{op, unit, target, ret, exec4 & 0xfu, ctx->quad != 0, {a, b, c}, out, off};
    ctx->tex_fn(ctx->tex_user, q);
}
static void gpu_jit_interp(RunCtx* ctx, uint32_t op_u, uint32_t input_idx, uint32_t g, const interp::Reg* at,
                           interp::Reg* out) {
    const auto op = static_cast<gpu::shader::Op>(op_u);
    *out = ctx->regs[(ctx->in_base + input_idx) * interp::kGroups + g];
    if (ctx->interp_fn) {
        if (ctx->group_ptr) *ctx->group_ptr = g;
        ctx->interp_fn(ctx->interp_user, op, input_idx, op == gpu::shader::Op::kInterpC ? nullptr : at, out);
    }
}

} // extern "C"

struct HelperIds {
    u32 rsq4 = 0, exp2_4 = 0, log2_4 = 0, sin4 = 0, cos4 = 0;
    u32 floor4 = 0, ceil4 = 0, fract4 = 0, trunc4 = 0, round4 = 0, sign4 = 0;
    u32 pow4 = 0, u2f4 = 0, f2i4 = 0, f2u4 = 0;
    u32 idiv4 = 0, udiv4 = 0, imod4 = 0, umod4 = 0, shl4 = 0, ishr4 = 0, ushr4 = 0;
    u32 ddx4 = 0, ddy4 = 0, tex = 0, interp = 0;
};

static IRFunc* declExt(IRModule& M, const char* name, u8 retTy, std::initializer_list<u8> params) {
    IRFunc* f = M.A.make<IRFunc>();
    f->name = strtab.intern(name);
    f->index = M.funcs.n;
    f->retTy = retTy;
    f->retVal = retTy != IT_VOID;
    f->exported = false;
    for (u8 t : params) f->paramTy.push(t);
    f->nparams = f->paramTy.n;
    M.funcs.push(f);
    return f;
}

static bool float_mods(gpu::shader::Op op) {
    const OpClass c = op_info(op).cls;
    if (c == OpClass::kMem) return false;
    if (c == OpClass::kTex) return op != gpu::shader::Op::kTxf && op != gpu::shader::Op::kTxs;
    return c == OpClass::kF || c == OpClass::kAny;
}

static bool float_result(gpu::shader::Op op) {
    if (op >= gpu::shader::Op::kSlt && op <= gpu::shader::Op::kSgt) return false;
    const OpClass c = op_info(op).cls;
    if (c == OpClass::kMem) return false;
    return c == OpClass::kF || c == OpClass::kAny || (c == OpClass::kTex && op != gpu::shader::Op::kTxs);
}

static bool find_cb_base(const uint32_t* cb_bases, const uint16_t* cb_bindings, uint32_t cb_count, uint16_t binding,
                         uint32_t& base) {
    for (uint32_t i = 0; i < cb_count; ++i)
        if (cb_bindings[i] == binding) {
            base = cb_bases[i];
            return true;
        }
    return false;
}

static bool can_jit(const Module& m, const uint32_t* cb_bases, const uint16_t* cb_bindings, uint32_t cb_count,
                    uint32_t vertices) {
    if (m.code.empty() || m.code.size() > 4096) return false;
    if (m.stage == Stage::kGeometry || m.stage == Stage::kTessCtrl || m.stage == Stage::kTessEval) return false;
    if (vertices != 1) return false;
    const uint32_t total_regs = m.temps + static_cast<uint32_t>(m.inputs.size()) + static_cast<uint32_t>(m.outputs.size());
    if (total_regs > 512) return false;

    for (const gpu::shader::Inst& in : m.code) {
        if (in.op >= gpu::shader::Op::kCount) return false;
        const OpInfo& oi = op_info(in.op);
        if (oi.cls == OpClass::kMem || oi.cls == OpClass::kD) return false;
        switch (in.op) {
        case gpu::shader::Op::kLoop:
        case gpu::shader::Op::kEndLoop:
        case gpu::shader::Op::kBreak:
        case gpu::shader::Op::kCont:
        case gpu::shader::Op::kBarrier:
        case gpu::shader::Op::kMemBar:
        case gpu::shader::Op::kEmit:
        case gpu::shader::Op::kEndPrim:
        case gpu::shader::Op::kVoteAny:
        case gpu::shader::Op::kOrder:
            return false;
        default: break;
        }
        if (oi.cls != OpClass::kCtl) {
            if (in.dst.rel != kNoRel) return false;
            if (in.dst.file != File::kTemp && in.dst.file != File::kOutput) return false;
        }
        for (uint8_t s = 0; s < oi.srcs; ++s) {
            if (in.src[s].rel != kNoRel) return false;
            if (in.src[s].file == File::kConst) {
                uint32_t b = 0;
                if (!find_cb_base(cb_bases, cb_bindings, cb_count, in.src[s].buf, b)) return false;
            }
        }
    }
    return true;
}

// 4-lane value: 1 vector Inst* when use_vec==true, or 4 scalar Inst* when use_vec==false.
struct Lane4 {
    ::Inst* v[4] = {};
    bool valid() const { return v[0] != nullptr; }
};

struct Builder {
    IRFunc* f;
    Block* bb;
    bool use_vec;
    ::Inst* vl = nullptr;
    ::Inst* scratch = nullptr;

    uint32_t nslots() const { return use_vec ? 1u : 4u; }
    u8 fty() const { return use_vec ? IT_VF32 : IT_F32; }
    u8 ity() const { return use_vec ? IT_V32 : IT_W; }

    ::Inst* add(::Inst* i) {
        bb->insts.push(i);
        return i;
    }
    ::Inst* c64(i64 v) { return add(f->newConst(v, IT_W, bb)); }
    ::Inst* cf32(float v) {
        uint32_t bits = 0;
        memcpy(&bits, &v, 4);
        return add(f->newConst(static_cast<i64>(bits), IT_F32, bb));
    }
    ::Inst* op1(::Op op, u8 ty, ::Inst* a) { return add(f->newInst(op, ty, bb, IRFunc::zeroLoc, a)); }
    ::Inst* op2(::Op op, u8 ty, ::Inst* a, ::Inst* b) { return add(f->newInst(op, ty, bb, IRFunc::zeroLoc, a, b)); }
    ::Inst* load(u8 ty, u8 size, bool sign, ::Inst* addr) {
        ::Inst* i = f->newInst(::Op::Load, ty, bb, IRFunc::zeroLoc, addr);
        i->size = size;
        i->sign = sign;
        return add(i);
    }
    void store(u8 size, ::Inst* addr, ::Inst* val) {
        ::Inst* i = f->newInst(::Op::Store, IT_VOID, bb, IRFunc::zeroLoc, addr, val);
        i->size = size;
        add(i);
    }
    ::Inst* ptrAdd(::Inst* base, i64 off) { return off == 0 ? base : op2(::Op::Add, IT_W, base, c64(off)); }
    ::Inst* slot(u32 size, u32 align) {
        u32 idx = f->slots.n;
        f->slots.push(Slot{size, align});
        ::Inst* i = f->newInst(::Op::Slot, IT_W, bb);
        i->imm = idx;
        return add(i);
    }
    ::Inst* vlen4() {
        ::Inst* i = f->newInst(::Op::VLen, IT_W, bb, IRFunc::zeroLoc, c64(4));
        i->imm = 4;
        return add(i);
    }
    Lane4 splatF(::Inst* sc) {
        Lane4 r;
        if (use_vec) r.v[0] = op1(::Op::VSplat, IT_VF32, sc);
        else
            for (int i = 0; i < 4; ++i) r.v[i] = sc;
        return r;
    }
    Lane4 splatI(::Inst* sc) {
        Lane4 r;
        if (use_vec) r.v[0] = op1(::Op::VSplat, IT_V32, sc);
        else
            for (int i = 0; i < 4; ++i) r.v[i] = sc;
        return r;
    }
    Lane4 loadF(::Inst* addr) {
        Lane4 r;
        if (use_vec) {
            ::Inst* i = f->newInst(::Op::VLoad, IT_VF32, bb, IRFunc::zeroLoc, addr, vl);
            i->size = 4;
            r.v[0] = add(i);
        } else {
            for (int l = 0; l < 4; ++l) r.v[l] = load(IT_F32, 4, false, ptrAdd(addr, l * 4));
        }
        return r;
    }
    Lane4 loadI(::Inst* addr) {
        Lane4 r;
        if (use_vec) {
            ::Inst* i = f->newInst(::Op::VLoad, IT_V32, bb, IRFunc::zeroLoc, addr, vl);
            i->size = 4;
            r.v[0] = add(i);
        } else {
            for (int l = 0; l < 4; ++l) r.v[l] = load(IT_W, 4, false, ptrAdd(addr, l * 4));
        }
        return r;
    }
    void storeF(::Inst* addr, const Lane4& val) {
        if (use_vec) {
            ::Inst* i = f->newInst(::Op::VStore, IT_VOID, bb, IRFunc::zeroLoc, addr, val.v[0], vl);
            i->size = 4;
            add(i);
        } else {
            for (int l = 0; l < 4; ++l) store(4, ptrAdd(addr, l * 4), val.v[l]);
        }
    }
    void storeI(::Inst* addr, const Lane4& val) {
        if (use_vec) {
            ::Inst* i = f->newInst(::Op::VStore, IT_VOID, bb, IRFunc::zeroLoc, addr, val.v[0], vl);
            i->size = 4;
            add(i);
        } else {
            for (int l = 0; l < 4; ++l) store(4, ptrAdd(addr, l * 4), val.v[l]);
        }
    }
    Lane4 f2iBits(const Lane4& x) {
        if (use_vec) {
            storeF(scratch, x);
            return loadI(scratch);
        }
        Lane4 r;
        for (int l = 0; l < 4; ++l) r.v[l] = op1(::Op::Bitcast, IT_W, x.v[l]);
        return r;
    }
    Lane4 i2fBits(const Lane4& x) {
        if (use_vec) {
            storeI(scratch, x);
            return loadF(scratch);
        }
        Lane4 r;
        for (int l = 0; l < 4; ++l) r.v[l] = op1(::Op::Bitcast, IT_F32, x.v[l]);
        return r;
    }
    Lane4 fOp1(::Op op, const Lane4& a) {
        Lane4 r;
        for (uint32_t l = 0; l < nslots(); ++l) r.v[l] = op1(op, fty(), a.v[l]);
        return r;
    }
    Lane4 fOp2(::Op op, const Lane4& a, const Lane4& b) {
        Lane4 r;
        for (uint32_t l = 0; l < nslots(); ++l) r.v[l] = op2(op, fty(), a.v[l], b.v[l]);
        return r;
    }
    // Float compare returning 0xffffffff / 0 lane masks in integer domain.
    Lane4 fCmp(::Op op, const Lane4& a, const Lane4& b) {
        if (use_vec) {
            Lane4 c;
            c.v[0] = op2(op, IT_VF32, a.v[0], b.v[0]);
            return f2iBits(c);
        }
        Lane4 r;
        for (int l = 0; l < 4; ++l) {
            ::Inst* bit = op2(op, IT_W, a.v[l], b.v[l]);
            r.v[l] = op2(::Op::And, IT_W, op2(::Op::Sub, IT_W, c64(0), bit), c64(static_cast<i64>(0xffffffffu)));
        }
        return r;
    }
    Lane4 iOp1(::Op op, const Lane4& a) {
        Lane4 r;
        for (uint32_t l = 0; l < nslots(); ++l) r.v[l] = op1(op, ity(), a.v[l]);
        return r;
    }
    Lane4 iOp2(::Op op, const Lane4& a, const Lane4& b) {
        Lane4 r;
        for (uint32_t l = 0; l < nslots(); ++l) r.v[l] = op2(op, ity(), a.v[l], b.v[l]);
        return r;
    }
    // 32-bit integer compare returning 0xffffffff / 0 masks.
    Lane4 iCmp(::Op op, bool isSigned, const Lane4& a, const Lane4& b) {
        if (use_vec) {
            Lane4 r;
            r.v[0] = op2(op, IT_V32, a.v[0], b.v[0]);
            return r;
        }
        Lane4 r;
        for (int l = 0; l < 4; ++l) {
            ::Inst* la = a.v[l];
            ::Inst* lb = b.v[l];
            if (isSigned) {
                ::Inst* sa = f->newInst(::Op::SExt, IT_W, bb, IRFunc::zeroLoc, la);
                sa->imm = 32;
                la = add(sa);
                ::Inst* sb = f->newInst(::Op::SExt, IT_W, bb, IRFunc::zeroLoc, lb);
                sb->imm = 32;
                lb = add(sb);
            } else {
                la = op2(::Op::And, IT_W, la, c64(static_cast<i64>(0xffffffffu)));
                lb = op2(::Op::And, IT_W, lb, c64(static_cast<i64>(0xffffffffu)));
            }
            ::Inst* bit = op2(op, IT_W, la, lb);
            r.v[l] = op2(::Op::And, IT_W, op2(::Op::Sub, IT_W, c64(0), bit), c64(static_cast<i64>(0xffffffffu)));
        }
        return r;
    }
    Lane4 selectI(const Lane4& mask, const Lane4& tv, const Lane4& fv) {
        Lane4 r;
        for (uint32_t l = 0; l < nslots(); ++l) {
            ::Inst* a = op2(::Op::And, ity(), mask.v[l], tv.v[l]);
            ::Inst* b = op2(::Op::And, ity(), op1(::Op::Not, ity(), mask.v[l]), fv.v[l]);
            r.v[l] = op2(::Op::Or, ity(), a, b);
        }
        return r;
    }
    Lane4 i2f(const Lane4& a) {
        Lane4 r;
        for (uint32_t l = 0; l < nslots(); ++l) {
            ::Inst* x = a.v[l];
            if (!use_vec) {
                ::Inst* sx = f->newInst(::Op::SExt, IT_W, bb, IRFunc::zeroLoc, x);
                sx->imm = 32;
                x = add(sx);
            }
            ::Inst* cv = f->newInst(::Op::IToF, fty(), bb, IRFunc::zeroLoc, x);
            cv->sign = true;
            r.v[l] = add(cv);
        }
        return r;
    }
    void call2(u32 fnIdx, ::Inst* a, ::Inst* b) {
        ::Inst* i = f->newInst(::Op::Call, IT_VOID, bb, IRFunc::zeroLoc, a, b);
        i->imm = fnIdx;
        add(i);
    }
    void call3(u32 fnIdx, ::Inst* a, ::Inst* b, ::Inst* c) {
        ::Inst* i = f->newInst(::Op::Call, IT_VOID, bb, IRFunc::zeroLoc, a, b, c);
        i->imm = fnIdx;
        add(i);
    }
    void call6(u32 fnIdx, ::Inst* a0, ::Inst* a1, ::Inst* a2, ::Inst* a3, ::Inst* a4, ::Inst* a5) {
        ::Inst* i = f->newInst(::Op::Call, IT_VOID, bb);
        i->imm = fnIdx;
        i->args.push(a0);
        i->args.push(a1);
        i->args.push(a2);
        i->args.push(a3);
        i->args.push(a4);
        i->args.push(a5);
        add(i);
    }
    void call8(u32 fnIdx, ::Inst* a0, ::Inst* a1, ::Inst* a2, ::Inst* a3, ::Inst* a4, ::Inst* a5, ::Inst* a6,
               ::Inst* a7) {
        ::Inst* i = f->newInst(::Op::Call, IT_VOID, bb);
        i->imm = fnIdx;
        i->args.push(a0);
        i->args.push(a1);
        i->args.push(a2);
        i->args.push(a3);
        i->args.push(a4);
        i->args.push(a5);
        i->args.push(a6);
        i->args.push(a7);
        add(i);
    }
    void br(Block* target) {
        ::Inst* i = f->newInst(::Op::Br, IT_VOID, bb);
        i->tgt[0] = target;
        add(i);
        bb->succs.push(target);
        target->preds.push(bb);
    }
    void condBr(::Inst* cond, Block* t, Block* e) {
        ::Inst* i = f->newInst(::Op::CondBr, IT_VOID, bb, IRFunc::zeroLoc, cond);
        i->tgt[0] = t;
        i->tgt[1] = e;
        add(i);
        bb->succs.push(t);
        bb->succs.push(e);
        t->preds.push(bb);
        e->preds.push(bb);
    }
};

static bool emit_shader(IRModule& M, bool use_vec, const Module& m, const uint32_t* cb_bases,
                        const uint16_t* cb_bindings, uint32_t cb_count, const HelperIds& H) {
    IRFunc* f = M.A.make<IRFunc>();
    f->name = strtab.intern("gpu_shader_entry");
    f->index = M.funcs.n;
    f->retTy = IT_VOID;
    f->retVal = false;
    f->exported = true;
    f->paramTy.push(IT_W);
    f->nparams = 1;
    M.funcs.push(f);

    const uint32_t in_base = m.temps;
    const uint32_t out_base = in_base + static_cast<uint32_t>(m.inputs.size());
    const uint32_t total_regs = out_base + static_cast<uint32_t>(m.outputs.size());

    bool has_cf = false;
    for (const gpu::shader::Inst& in : m.code)
        if (in.op == gpu::shader::Op::kIf || in.op == gpu::shader::Op::kKill || in.op == gpu::shader::Op::kRet) {
            has_cf = true;
            break;
        }

    Block* bEntry = f->newBlock();
    Block* bLoop = f->newBlock();
    Block* bBody = f->newBlock();
    Block* bExit = f->newBlock();

    Builder B{f, bEntry, use_vec, nullptr, nullptr};
    ::Inst* ctxPtr = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    ctxPtr->imm = 0;

    ::Inst* regsBase = B.load(IT_W, sizeof(void*), false, B.ptrAdd(ctxPtr, offsetof(RunCtx, regs)));
    ::Inst* uniBase = B.load(IT_W, sizeof(void*), false, B.ptrAdd(ctxPtr, offsetof(RunCtx, uni)));
    ::Inst* lanesWord = B.load(IT_W, 4, false, B.ptrAdd(ctxPtr, offsetof(RunCtx, lanes)));
    ::Inst* ngWord = B.load(IT_W, 4, false, B.ptrAdd(ctxPtr, offsetof(RunCtx, ng)));
    ::Inst* quadWord = B.load(IT_W, 4, false, B.ptrAdd(ctxPtr, offsetof(RunCtx, quad)));

    ::Inst* scratchA = B.slot(64, 16);
    ::Inst* scratchB = B.slot(64, 16);
    ::Inst* scratchC = B.slot(64, 16);
    ::Inst* scratchR = B.slot(64, 16);
    B.scratch = scratchR;
    ::Inst* execSlot = has_cf ? B.slot(16, 16) : nullptr;
    ::Inst* killSlot = has_cf ? B.slot(16, 16) : nullptr;
    ::Inst* killedAccSlot = has_cf ? B.slot(4, 4) : nullptr;
    if (has_cf) B.store(4, killedAccSlot, B.c64(0));

    ::Inst* gSlot = B.slot(4, 4);
    B.store(4, gSlot, B.c64(0));
    B.br(bLoop);

    B.bb = bLoop;
    ::Inst* gVal = B.load(IT_W, 4, false, gSlot);
    ::Inst* condLoop = B.op2(::Op::LtU, IT_W, gVal, ngWord);
    B.condBr(condLoop, bBody, bExit);

    B.bb = bBody;
    if (use_vec) B.vl = B.vlen4();
    ::Inst* gOff = B.op2(::Op::Shl, IT_W, gVal, B.c64(6));
    ::Inst* regsG = B.op2(::Op::Add, IT_W, regsBase, gOff);

    const Lane4 vfZero = B.splatF(B.cf32(0.0f));
    const Lane4 vfOne = B.splatF(B.cf32(1.0f));
    const Lane4 viZero = B.splatI(B.c64(0));
    const Lane4 viAll = B.splatI(B.c64(static_cast<i64>(0xffffffffu)));
    const Lane4 viAbsMask = B.splatI(B.c64(0x7fffffff));
    const Lane4 viSignBit = B.splatI(B.c64(static_cast<i64>(0x80000000u)));

    Lane4 execV = viAll;
    Lane4 doneV = viZero;
    Lane4 killedV = viZero;
    if (has_cf) {
        ::Inst* shift = B.op2(::Op::Shl, IT_W, gVal, B.c64(2));
        ::Inst* e4 = B.op2(::Op::ShrL, IT_W, lanesWord, shift);
        for (int l = 0; l < 4; ++l) {
            ::Inst* bit = B.op2(::Op::And, IT_W, B.op2(::Op::ShrL, IT_W, e4, B.c64(l)), B.c64(1));
            ::Inst* m = B.op2(::Op::And, IT_W, B.op2(::Op::Sub, IT_W, B.c64(0), bit), B.c64(static_cast<i64>(0xffffffffu)));
            B.store(4, B.ptrAdd(execSlot, l * 4), m);
            B.store(4, B.ptrAdd(killSlot, l * 4), B.c64(0));
        }
        execV = B.loadI(execSlot);
        doneV = B.iOp1(::Op::Not, execV);
        killedV = viZero;
    }

    struct CacheSlot {
        Lane4 vf;
        Lane4 vi;
        bool dirty = false;
    };
    Vec<CacheSlot> cache;
    if (!cache.resize(size_t{total_regs} * 4)) return false;

    auto regAddr = [&](uint32_t regIdx, uint32_t comp) -> ::Inst* {
        const i64 off = static_cast<i64>(regIdx) * static_cast<i64>(interp::kGroups * sizeof(interp::Reg)) +
                        static_cast<i64>(comp * 16);
        return B.ptrAdd(regsG, off);
    };

    auto loadRegF = [&](uint32_t regIdx, uint32_t comp) -> Lane4 {
        CacheSlot& cs = cache[regIdx * 4 + comp];
        if (cs.vf.valid()) return cs.vf;
        if (cs.vi.valid()) {
            cs.vf = B.i2fBits(cs.vi);
            return cs.vf;
        }
        cs.vf = B.loadF(regAddr(regIdx, comp));
        return cs.vf;
    };
    auto loadRegI = [&](uint32_t regIdx, uint32_t comp) -> Lane4 {
        CacheSlot& cs = cache[regIdx * 4 + comp];
        if (cs.vi.valid()) return cs.vi;
        if (cs.vf.valid()) {
            cs.vi = B.f2iBits(cs.vf);
            return cs.vi;
        }
        cs.vi = B.loadI(regAddr(regIdx, comp));
        return cs.vi;
    };
    auto flushOutputs = [&]() {
        for (uint32_t r = out_base; r < total_regs; ++r) {
            for (uint32_t c = 0; c < 4; ++c) {
                CacheSlot& cs = cache[r * 4 + c];
                if (!cs.dirty) continue;
                if (cs.vf.valid()) B.storeF(regAddr(r, c), cs.vf);
                else if (cs.vi.valid()) B.storeI(regAddr(r, c), cs.vi);
                cs.dirty = false;
            }
        }
    };

    auto regIndexOf = [&](File file, uint32_t idx) -> uint32_t {
        if (file == File::kTemp) return idx;
        if (file == File::kInput) return in_base + idx;
        return out_base + idx;
    };

    auto fetchF = [&](const Src& s, uint32_t comp, bool mods) -> Lane4 {
        const uint32_t sw = swz_comp(s.swizzle, static_cast<uint8_t>(comp));
        Lane4 v;
        switch (s.file) {
        case File::kNone: v = vfZero; break;
        case File::kTemp:
        case File::kInput:
        case File::kOutput: v = loadRegF(regIndexOf(s.file, s.index), sw); break;
        case File::kImm: {
            const uint32_t idx = s.index * 4 + sw;
            const uint32_t bits = idx < m.imm.size() ? m.imm[idx] : 0u;
            float fv = 0.0f;
            memcpy(&fv, &bits, 4);
            v = B.splatF(B.cf32(fv));
            break;
        }
        case File::kConst: {
            uint32_t base = 0;
            find_cb_base(cb_bases, cb_bindings, cb_count, s.buf, base);
            const i64 off = static_cast<i64>((base + s.index) * 4 + sw) * 4;
            v = B.splatF(B.load(IT_F32, 4, false, B.ptrAdd(uniBase, off)));
            break;
        }
        }
        if (mods && (s.abs || s.neg)) {
            if (s.abs) v = B.fOp1(::Op::FAbs, v);
            if (s.neg) v = B.fOp1(::Op::FNeg, v);
        }
        return v;
    };

    auto fetchI = [&](const Src& s, uint32_t comp, bool mods) -> Lane4 {
        const uint32_t sw = swz_comp(s.swizzle, static_cast<uint8_t>(comp));
        Lane4 v;
        switch (s.file) {
        case File::kNone: v = viZero; break;
        case File::kTemp:
        case File::kInput:
        case File::kOutput: v = loadRegI(regIndexOf(s.file, s.index), sw); break;
        case File::kImm: {
            const uint32_t idx = s.index * 4 + sw;
            const uint32_t bits = idx < m.imm.size() ? m.imm[idx] : 0u;
            v = B.splatI(B.c64(static_cast<i64>(bits)));
            break;
        }
        case File::kConst: {
            uint32_t base = 0;
            find_cb_base(cb_bases, cb_bindings, cb_count, s.buf, base);
            const i64 off = static_cast<i64>((base + s.index) * 4 + sw) * 4;
            v = B.splatI(B.load(IT_W, 4, false, B.ptrAdd(uniBase, off)));
            break;
        }
        }
        if (mods && (s.abs || s.neg)) {
            if (s.abs) v = B.iOp2(::Op::And, v, viAbsMask);
            if (s.neg) v = B.iOp2(::Op::Xor, v, viSignBit);
        }
        return v;
    };

    auto storeDstF = [&](const Dst& d, uint32_t comp, Lane4 val, bool sat) {
        if (sat) val = B.fOp2(::Op::FMax, vfZero, B.fOp2(::Op::FMin, vfOne, val));
        const uint32_t ri = regIndexOf(d.file, d.index);
        CacheSlot& cs = cache[ri * 4 + comp];
        if (has_cf) {
            cs.vi = B.selectI(execV, B.f2iBits(val), loadRegI(ri, comp));
            cs.vf = Lane4{};
            cs.dirty = true;
        } else {
            cs.vf = val;
            cs.vi = Lane4{};
            cs.dirty = true;
        }
    };

    auto storeDstI = [&](const Dst& d, uint32_t comp, const Lane4& val) {
        const uint32_t ri = regIndexOf(d.file, d.index);
        CacheSlot& cs = cache[ri * 4 + comp];
        if (has_cf) {
            cs.vi = B.selectI(execV, val, loadRegI(ri, comp));
            cs.vf = Lane4{};
            cs.dirty = true;
        } else {
            cs.vi = val;
            cs.vf = Lane4{};
            cs.dirty = true;
        }
    };

    auto callUnaryF = [&](u32 fnIdx, const Lane4& x) -> Lane4 {
        B.storeF(scratchA, x);
        B.call2(fnIdx, scratchR, scratchA);
        return B.loadF(scratchR);
    };
    auto callBinaryF = [&](u32 fnIdx, const Lane4& x, const Lane4& y) -> Lane4 {
        B.storeF(scratchA, x);
        B.storeF(scratchB, y);
        B.call3(fnIdx, scratchR, scratchA, scratchB);
        return B.loadF(scratchR);
    };
    auto callBinaryI = [&](u32 fnIdx, const Lane4& x, const Lane4& y) -> Lane4 {
        B.storeI(scratchA, x);
        B.storeI(scratchB, y);
        B.call3(fnIdx, scratchR, scratchA, scratchB);
        return B.loadI(scratchR);
    };

    struct CfFrame {
        Lane4 saved;
        Lane4 alt;
    };
    Vec<CfFrame> cfStack;

    for (const gpu::shader::Inst& in : m.code) {
        const uint8_t dm = in.dst.mask & kMaskAll;
        const bool mods = float_mods(in.op);
        const bool sat = in.dst.sat && float_result(in.op);

        Lane4 resF[4];
        Lane4 resI[4];
        bool writeF = false, writeI = false;

        switch (in.op) {
        case gpu::shader::Op::kNop: break;

        case gpu::shader::Op::kMov:
            writeI = !sat;
            writeF = sat;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    if (sat) resF[c] = fetchF(in.src[0], c, mods);
                    else resI[c] = fetchI(in.src[0], c, mods);
                }
            break;

        case gpu::shader::Op::kSel:
            writeI = !sat;
            writeF = sat;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    const Lane4 cond = B.iCmp(::Op::Ne, false, fetchI(in.src[0], c, mods), viZero);
                    const Lane4 sel = B.selectI(cond, fetchI(in.src[1], c, mods), fetchI(in.src[2], c, mods));
                    if (sat) resF[c] = B.i2fBits(sel);
                    else resI[c] = sel;
                }
            break;

        case gpu::shader::Op::kAdd:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = B.fOp2(::Op::FAdd, fetchF(in.src[0], c, mods), fetchF(in.src[1], c, mods));
            break;

        case gpu::shader::Op::kMul:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = B.fOp2(::Op::FMul, fetchF(in.src[0], c, mods), fetchF(in.src[1], c, mods));
            break;

        case gpu::shader::Op::kMad:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1)
                    resF[c] = B.fOp2(::Op::FAdd, B.fOp2(::Op::FMul, fetchF(in.src[0], c, mods), fetchF(in.src[1], c, mods)),
                                     fetchF(in.src[2], c, mods));
            break;

        case gpu::shader::Op::kDiv:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = B.fOp2(::Op::FDiv, fetchF(in.src[0], c, mods), fetchF(in.src[1], c, mods));
            break;

        case gpu::shader::Op::kDp2:
        case gpu::shader::Op::kDp3:
        case gpu::shader::Op::kDp4: {
            writeF = true;
            const uint32_t nc = in.op == gpu::shader::Op::kDp2 ? 2 : in.op == gpu::shader::Op::kDp3 ? 3 : 4;
            Lane4 acc = B.fOp2(::Op::FMul, fetchF(in.src[0], 0, mods), fetchF(in.src[1], 0, mods));
            for (uint32_t k = 1; k < nc; ++k)
                acc = B.fOp2(::Op::FAdd, acc, B.fOp2(::Op::FMul, fetchF(in.src[0], k, mods), fetchF(in.src[1], k, mods)));
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = acc;
            break;
        }

        case gpu::shader::Op::kMin:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = B.fOp2(::Op::FMin, fetchF(in.src[0], c, mods), fetchF(in.src[1], c, mods));
            break;

        case gpu::shader::Op::kMax:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = B.fOp2(::Op::FMax, fetchF(in.src[0], c, mods), fetchF(in.src[1], c, mods));
            break;

        case gpu::shader::Op::kRcp:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = B.fOp2(::Op::FDiv, vfOne, fetchF(in.src[0], c, mods));
            break;

        case gpu::shader::Op::kSqrt:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = B.fOp1(::Op::FSqrt, fetchF(in.src[0], c, mods));
            break;

        case gpu::shader::Op::kRsq:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.rsq4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kExp2:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.exp2_4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kLog2:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.log2_4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kPow:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callBinaryF(H.pow4, fetchF(in.src[0], c, mods), fetchF(in.src[1], c, mods));
            break;
        case gpu::shader::Op::kSin:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.sin4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kCos:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.cos4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kFloor:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.floor4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kCeil:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.ceil4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kFract:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.fract4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kTrunc:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.trunc4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kRound:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.round4, fetchF(in.src[0], c, mods));
            break;
        case gpu::shader::Op::kSign:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = callUnaryF(H.sign4, fetchF(in.src[0], c, mods));
            break;

        case gpu::shader::Op::kDdx:
        case gpu::shader::Op::kDdy: {
            writeF = true;
            const u32 fn = in.op == gpu::shader::Op::kDdx ? H.ddx4 : H.ddy4;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    B.storeF(scratchA, fetchF(in.src[0], c, mods));
                    B.call3(fn, scratchR, scratchA, quadWord);
                    resF[c] = B.loadF(scratchR);
                }
            break;
        }

        case gpu::shader::Op::kSlt:
        case gpu::shader::Op::kSle:
        case gpu::shader::Op::kSeq:
        case gpu::shader::Op::kSne:
        case gpu::shader::Op::kSge:
        case gpu::shader::Op::kSgt:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    const Lane4 a = fetchF(in.src[0], c, mods);
                    const Lane4 b = fetchF(in.src[1], c, mods);
                    if (in.op == gpu::shader::Op::kSlt) resI[c] = B.fCmp(::Op::FLt, a, b);
                    else if (in.op == gpu::shader::Op::kSle) resI[c] = B.fCmp(::Op::FLe, a, b);
                    else if (in.op == gpu::shader::Op::kSeq) resI[c] = B.fCmp(::Op::FEq, a, b);
                    else if (in.op == gpu::shader::Op::kSne) resI[c] = B.fCmp(::Op::FNe, a, b);
                    else if (in.op == gpu::shader::Op::kSge) resI[c] = B.fCmp(::Op::FLe, b, a);
                    else resI[c] = B.fCmp(::Op::FLt, b, a);
                }
            break;

        case gpu::shader::Op::kIAdd:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iOp2(::Op::Add, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kISub:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iOp2(::Op::Sub, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kIMul:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iOp2(::Op::Mul, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kINeg:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iOp2(::Op::Sub, viZero, fetchI(in.src[0], c, false));
            break;
        case gpu::shader::Op::kIAbs:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    const Lane4 x = fetchI(in.src[0], c, false);
                    resI[c] = B.selectI(B.iCmp(::Op::LtS, true, x, viZero), B.iOp2(::Op::Sub, viZero, x), x);
                }
            break;
        case gpu::shader::Op::kIMin:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    const Lane4 a = fetchI(in.src[0], c, false), b = fetchI(in.src[1], c, false);
                    resI[c] = B.selectI(B.iCmp(::Op::LtS, true, a, b), a, b);
                }
            break;
        case gpu::shader::Op::kIMax:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    const Lane4 a = fetchI(in.src[0], c, false), b = fetchI(in.src[1], c, false);
                    resI[c] = B.selectI(B.iCmp(::Op::LtS, true, b, a), a, b);
                }
            break;
        case gpu::shader::Op::kUMin:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    const Lane4 a = fetchI(in.src[0], c, false), b = fetchI(in.src[1], c, false);
                    resI[c] = B.selectI(B.iCmp(::Op::LtU, false, a, b), a, b);
                }
            break;
        case gpu::shader::Op::kUMax:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    const Lane4 a = fetchI(in.src[0], c, false), b = fetchI(in.src[1], c, false);
                    resI[c] = B.selectI(B.iCmp(::Op::LtU, false, b, a), a, b);
                }
            break;
        case gpu::shader::Op::kIDiv:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = callBinaryI(H.idiv4, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kUDiv:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = callBinaryI(H.udiv4, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kIMod:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = callBinaryI(H.imod4, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kUMod:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = callBinaryI(H.umod4, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kShl:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = callBinaryI(H.shl4, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kIShr:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = callBinaryI(H.ishr4, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kUShr:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = callBinaryI(H.ushr4, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kAnd:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iOp2(::Op::And, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kOr:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iOp2(::Op::Or, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kXor:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iOp2(::Op::Xor, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kNot:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iOp1(::Op::Not, fetchI(in.src[0], c, false));
            break;

        case gpu::shader::Op::kILt:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iCmp(::Op::LtS, true, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kIGe:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1)
                    resI[c] = B.iOp1(::Op::Not, B.iCmp(::Op::LtS, true, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false)));
            break;
        case gpu::shader::Op::kIEq:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iCmp(::Op::Eq, false, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kINe:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iCmp(::Op::Ne, false, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kULt:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resI[c] = B.iCmp(::Op::LtU, false, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false));
            break;
        case gpu::shader::Op::kUGe:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1)
                    resI[c] = B.iOp1(::Op::Not, B.iCmp(::Op::LtU, false, fetchI(in.src[0], c, false), fetchI(in.src[1], c, false)));
            break;

        case gpu::shader::Op::kI2F:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) resF[c] = B.i2f(fetchI(in.src[0], c, false));
            break;

        case gpu::shader::Op::kU2F:
            writeF = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    B.storeI(scratchA, fetchI(in.src[0], c, false));
                    B.call2(H.u2f4, scratchR, scratchA);
                    resF[c] = B.loadF(scratchR);
                }
            break;

        case gpu::shader::Op::kF2I:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    B.storeF(scratchA, fetchF(in.src[0], c, false));
                    B.call2(H.f2i4, scratchR, scratchA);
                    resI[c] = B.loadI(scratchR);
                }
            break;

        case gpu::shader::Op::kF2U:
            writeI = true;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    B.storeF(scratchA, fetchF(in.src[0], c, false));
                    B.call2(H.f2u4, scratchR, scratchA);
                    resI[c] = B.loadI(scratchR);
                }
            break;

        case gpu::shader::Op::kTex:
        case gpu::shader::Op::kTxb:
        case gpu::shader::Op::kTxl:
        case gpu::shader::Op::kTxp:
        case gpu::shader::Op::kTxd:
        case gpu::shader::Op::kTxf:
        case gpu::shader::Op::kTxs:
        case gpu::shader::Op::kTg4:
        case gpu::shader::Op::kLodq: {
            for (uint32_t c = 0; c < 4; ++c) {
                B.storeI(B.ptrAdd(scratchA, c * 16), fetchI(in.src[0], c, mods));
                B.storeI(B.ptrAdd(scratchB, c * 16), fetchI(in.src[1], c, mods));
                B.storeI(B.ptrAdd(scratchC, c * 16), fetchI(in.src[2], c, mods));
            }
            TexRet ret = TexRet::kFloat;
            for (const Sampler& s : m.samplers)
                if (s.unit == in.unit) ret = s.ret;
            const uint64_t packed = static_cast<uint64_t>(in.op) | (static_cast<uint64_t>(in.unit) << 8) |
                                    (static_cast<uint64_t>(in.target) << 16) | (static_cast<uint64_t>(ret) << 24) |
                                    (static_cast<uint64_t>(static_cast<uint8_t>(in.offset[0])) << 32) |
                                    (static_cast<uint64_t>(static_cast<uint8_t>(in.offset[1])) << 40) |
                                    (static_cast<uint64_t>(static_cast<uint8_t>(in.offset[2])) << 48);
            ::Inst* exec4 = nullptr;
            if (has_cf) {
                B.storeI(execSlot, execV);
                exec4 = B.c64(0);
                for (int l = 0; l < 4; ++l) {
                    ::Inst* w = B.load(IT_W, 4, false, B.ptrAdd(execSlot, l * 4));
                    ::Inst* bit = B.op2(::Op::Shl, IT_W, B.op2(::Op::And, IT_W, w, B.c64(1)), B.c64(l));
                    exec4 = B.op2(::Op::Or, IT_W, exec4, bit);
                }
            } else {
                ::Inst* shift = B.op2(::Op::Shl, IT_W, gVal, B.c64(2));
                exec4 = B.op2(::Op::And, IT_W, B.op2(::Op::ShrL, IT_W, lanesWord, shift), B.c64(0xf));
            }
            B.call8(H.tex, ctxPtr, B.c64(static_cast<i64>(packed)), gVal, exec4, scratchA, scratchB, scratchC, scratchR);
            writeI = !sat;
            writeF = sat;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    if (sat) resF[c] = B.loadF(B.ptrAdd(scratchR, c * 16));
                    else resI[c] = B.loadI(B.ptrAdd(scratchR, c * 16));
                }
            break;
        }

        case gpu::shader::Op::kInterpC:
        case gpu::shader::Op::kInterpS:
        case gpu::shader::Op::kInterpO: {
            for (uint32_t c = 0; c < 4; ++c) B.storeI(B.ptrAdd(scratchB, c * 16), fetchI(in.src[1], c, mods));
            B.call6(H.interp, ctxPtr, B.c64(static_cast<i64>(in.op)), B.c64(in.src[0].index), gVal, scratchB, scratchR);
            writeI = !sat;
            writeF = sat;
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) {
                    const uint32_t sw = swz_comp(in.src[0].swizzle, static_cast<uint8_t>(c));
                    if (sat) resF[c] = B.loadF(B.ptrAdd(scratchR, sw * 16));
                    else resI[c] = B.loadI(B.ptrAdd(scratchR, sw * 16));
                }
            break;
        }

        case gpu::shader::Op::kIf: {
            const Lane4 cond = B.iCmp(::Op::Ne, false, fetchI(in.src[0], 0, false), viZero);
            const Lane4 alt = B.iOp2(::Op::And, execV, B.iOp1(::Op::Not, cond));
            if (!cfStack.push(CfFrame{execV, alt})) return false;
            execV = B.iOp2(::Op::And, execV, cond);
            break;
        }
        case gpu::shader::Op::kElse:
            if (cfStack.empty()) return false;
            execV = cfStack.back().alt;
            break;
        case gpu::shader::Op::kEndIf:
            if (cfStack.empty()) return false;
            execV = B.iOp2(::Op::And, cfStack.back().saved, B.iOp1(::Op::Not, doneV));
            cfStack.pop();
            break;
        case gpu::shader::Op::kKill: {
            Lane4 t = execV;
            if (in.src[0].file != File::kNone) {
                const Lane4 cond = B.iCmp(::Op::Ne, false, fetchI(in.src[0], 0, false), viZero);
                t = B.iOp2(::Op::And, execV, cond);
            }
            killedV = B.iOp2(::Op::Or, killedV, t);
            doneV = B.iOp2(::Op::Or, doneV, t);
            execV = B.iOp2(::Op::And, execV, B.iOp1(::Op::Not, t));
            break;
        }
        case gpu::shader::Op::kRet:
            doneV = B.iOp2(::Op::Or, doneV, execV);
            execV = viZero;
            break;

        default: return false;
        }

        if (writeF) {
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) storeDstF(in.dst, c, resF[c], sat);
        } else if (writeI) {
            for (uint32_t c = 0; c < 4; ++c)
                if (dm >> c & 1) storeDstI(in.dst, c, resI[c]);
        }
    }

    if (!cfStack.empty()) return false;

    flushOutputs();

    if (has_cf) {
        B.storeI(killSlot, killedV);
        ::Inst* k4 = B.c64(0);
        for (int l = 0; l < 4; ++l) {
            ::Inst* w = B.load(IT_W, 4, false, B.ptrAdd(killSlot, l * 4));
            ::Inst* bit = B.op2(::Op::Shl, IT_W, B.op2(::Op::And, IT_W, w, B.c64(1)), B.c64(l));
            k4 = B.op2(::Op::Or, IT_W, k4, bit);
        }
        ::Inst* shift = B.op2(::Op::Shl, IT_W, gVal, B.c64(2));
        ::Inst* prevK = B.load(IT_W, 4, false, killedAccSlot);
        B.store(4, killedAccSlot, B.op2(::Op::Or, IT_W, prevK, B.op2(::Op::Shl, IT_W, k4, shift)));
    }

    B.store(4, gSlot, B.op2(::Op::Add, IT_W, gVal, B.c64(1)));
    B.br(bLoop);

    B.bb = bExit;
    if (has_cf) {
        ::Inst* finalK = B.load(IT_W, 4, false, killedAccSlot);
        B.store(4, B.ptrAdd(ctxPtr, offsetof(RunCtx, killed)), finalK);
    } else {
        B.store(4, B.ptrAdd(ctxPtr, offsetof(RunCtx, killed)), B.c64(0));
    }
    B.add(f->newInst(::Op::Ret, IT_VOID, bExit));
    return true;
}

} // namespace

struct Compiled {
    JitImage img;
    Obj obj;
    EntryFn entry = nullptr;
};

Compiled* compile(const Module& m, const uint32_t* cb_bases, const uint16_t* cb_bindings, uint32_t cb_count,
                  uint32_t vertices) {
    if (!can_jit(m, cb_bases, cb_bindings, cb_count, vertices)) return nullptr;

    const char* targetName = hostTarget();
    if (!targetName) return nullptr;
    Target* T = targetByName(targetName);
    if (!T) return nullptr;

    // Emit 4-lane vector IR when the target exposes a 16-byte float32 vector unit,
    // otherwise emit ISA-agnostic 4-lane scalar IR for rivr's backend to lower.
    const bool use_vec = (T->features & FT_VEC) && T->vec.width(IT_VF32) == 16;

    IRModule M;
    M.wordBits = T->wordBits();
    M.cc = T->cc;

    HelperIds H{};
    H.rsq4 = declExt(M, "gpu_jit_rsq4", IT_VOID, {IT_W, IT_W})->index;
    H.exp2_4 = declExt(M, "gpu_jit_exp2_4", IT_VOID, {IT_W, IT_W})->index;
    H.log2_4 = declExt(M, "gpu_jit_log2_4", IT_VOID, {IT_W, IT_W})->index;
    H.sin4 = declExt(M, "gpu_jit_sin4", IT_VOID, {IT_W, IT_W})->index;
    H.cos4 = declExt(M, "gpu_jit_cos4", IT_VOID, {IT_W, IT_W})->index;
    H.floor4 = declExt(M, "gpu_jit_floor4", IT_VOID, {IT_W, IT_W})->index;
    H.ceil4 = declExt(M, "gpu_jit_ceil4", IT_VOID, {IT_W, IT_W})->index;
    H.fract4 = declExt(M, "gpu_jit_fract4", IT_VOID, {IT_W, IT_W})->index;
    H.trunc4 = declExt(M, "gpu_jit_trunc4", IT_VOID, {IT_W, IT_W})->index;
    H.round4 = declExt(M, "gpu_jit_round4", IT_VOID, {IT_W, IT_W})->index;
    H.sign4 = declExt(M, "gpu_jit_sign4", IT_VOID, {IT_W, IT_W})->index;
    H.pow4 = declExt(M, "gpu_jit_pow4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.u2f4 = declExt(M, "gpu_jit_u2f4", IT_VOID, {IT_W, IT_W})->index;
    H.f2i4 = declExt(M, "gpu_jit_f2i4", IT_VOID, {IT_W, IT_W})->index;
    H.f2u4 = declExt(M, "gpu_jit_f2u4", IT_VOID, {IT_W, IT_W})->index;
    H.idiv4 = declExt(M, "gpu_jit_idiv4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.udiv4 = declExt(M, "gpu_jit_udiv4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.imod4 = declExt(M, "gpu_jit_imod4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.umod4 = declExt(M, "gpu_jit_umod4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.shl4 = declExt(M, "gpu_jit_shl4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.ishr4 = declExt(M, "gpu_jit_ishr4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.ushr4 = declExt(M, "gpu_jit_ushr4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.ddx4 = declExt(M, "gpu_jit_ddx4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.ddy4 = declExt(M, "gpu_jit_ddy4", IT_VOID, {IT_W, IT_W, IT_W})->index;
    H.tex = declExt(M, "gpu_jit_tex", IT_VOID, {IT_W, IT_W, IT_W, IT_W, IT_W, IT_W, IT_W, IT_W})->index;
    H.interp = declExt(M, "gpu_jit_interp", IT_VOID, {IT_W, IT_W, IT_W, IT_W, IT_W, IT_W})->index;

    if (!emit_shader(M, use_vec, m, cb_bases, cb_bindings, cb_count, H)) return nullptr;

    ::Vec<JitSym> hostSyms;
    auto regSym = [&](const char* name, void* addr) { hostSyms.push(JitSym{name, addr}); };
    regSym("gpu_jit_rsq4", reinterpret_cast<void*>(&gpu_jit_rsq4));
    regSym("gpu_jit_exp2_4", reinterpret_cast<void*>(&gpu_jit_exp2_4));
    regSym("gpu_jit_log2_4", reinterpret_cast<void*>(&gpu_jit_log2_4));
    regSym("gpu_jit_sin4", reinterpret_cast<void*>(&gpu_jit_sin4));
    regSym("gpu_jit_cos4", reinterpret_cast<void*>(&gpu_jit_cos4));
    regSym("gpu_jit_floor4", reinterpret_cast<void*>(&gpu_jit_floor4));
    regSym("gpu_jit_ceil4", reinterpret_cast<void*>(&gpu_jit_ceil4));
    regSym("gpu_jit_fract4", reinterpret_cast<void*>(&gpu_jit_fract4));
    regSym("gpu_jit_trunc4", reinterpret_cast<void*>(&gpu_jit_trunc4));
    regSym("gpu_jit_round4", reinterpret_cast<void*>(&gpu_jit_round4));
    regSym("gpu_jit_sign4", reinterpret_cast<void*>(&gpu_jit_sign4));
    regSym("gpu_jit_pow4", reinterpret_cast<void*>(&gpu_jit_pow4));
    regSym("gpu_jit_u2f4", reinterpret_cast<void*>(&gpu_jit_u2f4));
    regSym("gpu_jit_f2i4", reinterpret_cast<void*>(&gpu_jit_f2i4));
    regSym("gpu_jit_f2u4", reinterpret_cast<void*>(&gpu_jit_f2u4));
    regSym("gpu_jit_idiv4", reinterpret_cast<void*>(&gpu_jit_idiv4));
    regSym("gpu_jit_udiv4", reinterpret_cast<void*>(&gpu_jit_udiv4));
    regSym("gpu_jit_imod4", reinterpret_cast<void*>(&gpu_jit_imod4));
    regSym("gpu_jit_umod4", reinterpret_cast<void*>(&gpu_jit_umod4));
    regSym("gpu_jit_shl4", reinterpret_cast<void*>(&gpu_jit_shl4));
    regSym("gpu_jit_ishr4", reinterpret_cast<void*>(&gpu_jit_ishr4));
    regSym("gpu_jit_ushr4", reinterpret_cast<void*>(&gpu_jit_ushr4));
    regSym("gpu_jit_ddx4", reinterpret_cast<void*>(&gpu_jit_ddx4));
    regSym("gpu_jit_ddy4", reinterpret_cast<void*>(&gpu_jit_ddy4));
    regSym("gpu_jit_tex", reinterpret_cast<void*>(&gpu_jit_tex));
    regSym("gpu_jit_interp", reinterpret_cast<void*>(&gpu_jit_interp));

    Compiled* c = gpu::make<Compiled>();
    if (!c) return nullptr;

    CompileOptions opt;
    opt.optLevel = 2;
    StrBuf err;
    if (!jitCompileIR(M, *T, opt, c->img, c->obj, &err, &hostSyms)) {
        gpu::destroy(c);
        return nullptr;
    }
    c->entry = reinterpret_cast<EntryFn>(c->img.lookup(c->obj, "gpu_shader_entry"));
    if (!c->entry) {
        gpu::destroy(c);
        return nullptr;
    }
    return c;
}

void destroy(Compiled* c) { gpu::destroy(c); }

void run(const Compiled* c, RunCtx* ctx) {
    if (c && c->entry) c->entry(ctx);
}

} // namespace gpu::shader::jit

#else

namespace gpu::shader::jit {

Compiled* compile(const Module&, const uint32_t*, const uint16_t*, uint32_t, uint32_t) { return nullptr; }
void destroy(Compiled*) {}
void run(const Compiled*, RunCtx*) {}

} // namespace gpu::shader::jit

#endif
