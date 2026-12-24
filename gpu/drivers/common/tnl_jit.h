// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#if GPU_HAVE_RIVR_JIT
#define TNL_RIVR_MVP 1
#include "codegen/jit.h"
#include "codegen/target.h"
#include "comp/compile.h"
#include "comp/ir.h"
#endif

#include <memory>

namespace fb::tnl::mvp_jit {

// Process four consecutive xyz vertices per call. Only stride is specialized;
// projection and modelview matrices can change without recompilation.
using Kernel = void (*)(const float*, const void*, float*);
// Fused 4-vertex MVP + frustum inside-test + NDC clamp + viewport projection.
// vp16 = {lo[4], hi[4], scale[4], bias[4]}.
// Returns 4-bit mask: bit i is 1 iff vertex i is inside the frustum (win_out[i] valid).
using ProjKernel = uint32_t (*)(const float* mvp, const void* verts, const float* vp16, float* clip_out, float* win_out);
#ifdef TNL_RIVR_MVP
struct Program {
    JitImage image;
    Obj object;
    Kernel kernel = nullptr;
    ProjKernel proj = nullptr;
    unsigned stride = 0;
};

inline ProjKernel compile_proj(Program& p) {
    const char* name = hostTarget();
    const std::unique_ptr<Target> owned(name ? targetByName(name) : nullptr); // keeps state: one for each compilation
    Target* const target = owned.get();
    if (!target) return nullptr;
    enableHostExts(*target, false);
    if (!(target->features & FT_VEC) || target->vec.partial || target->vec.width(IT_VF32) != 16)
        return nullptr;
    IRModule m;
    m.wordBits = target->wordBits();
    m.cc = target->cc;
    IRFunc* f = m.A.make<IRFunc>();
    f->name = strtab.intern("tnl_mvp_proj4");
    f->index = m.funcs.n;
    f->retTy = IT_W;
    f->retVal = true;
    f->exported = true;
    for (unsigned i = 0; i < 5; ++i) f->paramTy.push(IT_W);
    f->nparams = 5;
    m.funcs.push(f);
    Block* bb = f->newBlock(nullptr);
    auto add = [&](::Inst* i) { bb->insts.push(i); return i; };
    auto op = [&](::Op code, u8 ty, ::Inst* a, ::Inst* b = nullptr, ::Inst* c = nullptr) {
        return add(f->newInst(code, ty, bb, IRFunc::zeroLoc, a, b, c));
    };
    auto cW = [&](i64 v) { return add(f->newConst(v, IT_W, bb)); };
    auto at = [&](::Inst* addr, unsigned off) {
        return off ? op(::Op::Add, IT_W, addr, cW(off)) : addr;
    };
    ::Inst* args[5];
    for (unsigned i = 0; i < 5; ++i) {
        args[i] = add(f->newInst(::Op::Arg, IT_W, bb));
        args[i]->imm = i;
    }
    auto* lanes = cW(4);
    ::Inst* cols[4];
    for (unsigned i = 0; i < 4; ++i) {
        cols[i] = op(::Op::VLoad, IT_VF32, at(args[0], 16 * i), lanes);
        cols[i]->size = 4;
    }
    auto ldF = [&](::Inst* ptr, unsigned off) {
        auto* l = op(::Op::Load, IT_F32, at(ptr, off));
        l->size = 4;
        return l;
    };
    auto ldV = [&](::Inst* ptr, unsigned off) {
        auto* l = op(::Op::VLoad, IT_VF32, at(ptr, off), lanes);
        l->size = 4;
        return l;
    };
    auto* vpLo = ldV(args[2], 0);
    auto* vpHi = ldV(args[2], 16);
    auto* vpScale = ldV(args[2], 32);
    auto* vpBias = ldV(args[2], 48);
    auto* zeroF = add(f->newConst(0, IT_F32, bb));
    auto* oneF = add(f->newConst(0x3f800000u, IT_F32, bb));
    auto* epsF = add(f->newConst(0x1e3ce508u, IT_F32, bb)); // 1e-20f
    auto* vZero = op(::Op::VSplat, IT_VF32, zeroF);
    ::Inst* insideMask = cW(0);
    for (unsigned i = 0; i < 4; ++i) {
        ::Inst* acc = nullptr;
        for (unsigned j = 0; j < 3; ++j) {
            auto* prod = op(::Op::FMul, IT_VF32, cols[j], op(::Op::VSplat, IT_VF32, ldF(args[1], i * p.stride + 4 * j)));
            acc = acc ? op(::Op::FAdd, IT_VF32, acc, prod) : prod;
        }
        acc = op(::Op::FAdd, IT_VF32, acc, cols[3]);
        auto* clipAddr = at(args[3], 16 * i);
        op(::Op::VStore, IT_VOID, clipAddr, acc, lanes)->size = 4;
        auto* wVal = ldF(clipAddr, 12);
        auto* vW = op(::Op::VSplat, IT_VF32, wVal);
        auto* okLo = op(::Op::FLe, IT_V32, vZero, op(::Op::FSub, IT_VF32, acc, op(::Op::FMul, IT_VF32, vpLo, vW)));
        auto* okHi = op(::Op::FLe, IT_V32, vZero, op(::Op::FSub, IT_VF32, op(::Op::FMul, IT_VF32, vpHi, vW), acc));
        auto* m3 = op(::Op::And, IT_W, op(::Op::VMask, IT_W, op(::Op::And, IT_V32, okLo, okHi)), cW(7));
        auto* isIn = op(::Op::Eq, IT_W, m3, cW(7));
        insideMask = op(::Op::Or, IT_W, insideMask, i ? op(::Op::Shl, IT_W, isIn, cW(i)) : isIn);
        auto* safeW = op(::Op::FMax, IT_F32, wVal, epsF);
        auto* invW = op(::Op::FDiv, IT_F32, oneF, safeW);
        auto* vInvW = op(::Op::VSplat, IT_VF32, invW);
        auto* ndc = op(::Op::FMin, IT_VF32, op(::Op::FMax, IT_VF32, op(::Op::FMul, IT_VF32, acc, vInvW), vpLo), vpHi);
        auto* win = op(::Op::FAdd, IT_VF32, op(::Op::FMul, IT_VF32, ndc, vpScale), vpBias);
        auto* winAddr = at(args[4], 16 * i);
        op(::Op::VStore, IT_VOID, winAddr, win, lanes)->size = 4;
        op(::Op::Store, IT_VOID, at(winAddr, 12), op(::Op::FMax, IT_F32, invW, epsF))->size = 4;
    }
    add(f->newInst(::Op::Ret, IT_VOID, bb, IRFunc::zeroLoc, insideMask));
    CompileOptions opt;
    opt.optLevel = 2;
    opt.contract = false; // the order and rounding of mul3() and window() in tnl.cc, built with -ffp-contract=off
    StrBuf err;
    if (!jitCompileIR(m, *target, opt, p.image, p.object, &err)) return nullptr;
    return reinterpret_cast<ProjKernel>(p.image.lookup(p.object, "tnl_mvp_proj4"));
}

inline Kernel compile(Program& p) {
    const char* name = hostTarget();
    const std::unique_ptr<Target> owned(name ? targetByName(name) : nullptr); // keeps state: one for each compilation
    Target* const target = owned.get();
    if (!target) return nullptr;
    enableHostExts(*target, false);
    if (!(target->features & FT_VEC) || target->vec.partial || target->vec.width(IT_VF32) != 16)
        return nullptr;
    IRModule m;
    m.wordBits = target->wordBits();
    m.cc = target->cc;
    IRFunc* f = m.A.make<IRFunc>();
    f->name = strtab.intern("tnl_mvp4");
    f->index = m.funcs.n;
    f->retTy = IT_VOID;
    f->retVal = false;
    f->exported = true;
    for (unsigned i = 0; i < 3; ++i) f->paramTy.push(IT_W);
    f->nparams = 3;
    m.funcs.push(f);
    Block* bb = f->newBlock(nullptr);
    auto add = [&](::Inst* i) { bb->insts.push(i); return i; };
    auto op = [&](::Op code, u8 ty, ::Inst* a, ::Inst* b = nullptr, ::Inst* c = nullptr) {
        return add(f->newInst(code, ty, bb, IRFunc::zeroLoc, a, b, c));
    };
    auto at = [&](::Inst* addr, unsigned off) {
        return off ? op(::Op::Add, IT_W, addr, add(f->newConst(off, IT_W, bb))) : addr;
    };
    ::Inst* args[3];
    for (unsigned i = 0; i < 3; ++i) {
        args[i] = add(f->newInst(::Op::Arg, IT_W, bb));
        args[i]->imm = i;
    }
    auto* lanes = add(f->newConst(4, IT_W, bb));
    ::Inst* cols[4];
    for (unsigned i = 0; i < 4; ++i) {
        cols[i] = op(::Op::VLoad, IT_VF32, at(args[0], 16 * i), lanes);
        cols[i]->size = 4;
    }
    for (unsigned i = 0; i < 4; ++i) {
        ::Inst* acc = nullptr;
        for (unsigned j = 0; j < 3; ++j) {
            auto* input = op(::Op::Load, IT_F32, at(args[1], i * p.stride + 4 * j));
            input->size = 4;
            auto* prod = op(::Op::FMul, IT_VF32, cols[j], op(::Op::VSplat, IT_VF32, input));
            acc = acc ? op(::Op::FAdd, IT_VF32, acc, prod) : prod;
        }
        acc = op(::Op::FAdd, IT_VF32, acc, cols[3]);
        op(::Op::VStore, IT_VOID, at(args[2], 16 * i), acc, lanes)->size = 4;
    }
    add(f->newInst(::Op::Ret, IT_VOID, bb));
    CompileOptions opt;
    opt.optLevel = 2;
    opt.contract = false; // the order and rounding of mul3() and window() in tnl.cc, built with -ffp-contract=off
    StrBuf err;
    if (!jitCompileIR(m, *target, opt, p.image, p.object, &err)) return nullptr;
    return reinterpret_cast<Kernel>(p.image.lookup(p.object, "tnl_mvp4"));
}

// Accessed only by the service thread that owns the fixed-function Engine.
// Bound both successful and failed compilations across arbitrary clients.
inline Kernel lookup(unsigned stride) {
    static Program cache[8];
    if (stride < 12 || stride > 256) return nullptr;
    for (auto& p : cache) {
        if (!p.stride) {
            p.stride = stride;
            p.kernel = compile(p);
        }
        if (p.stride == stride) return p.kernel;
    }
    return nullptr;
}

inline ProjKernel lookup_proj(unsigned stride) {
    static Program cache[8];
    if (stride < 12 || stride > 256) return nullptr;
    for (auto& p : cache) {
        if (!p.stride) {
            p.stride = stride;
            p.proj = compile_proj(p);
        }
        if (p.stride == stride) return p.proj;
    }
    return nullptr;
}
#else
inline Kernel lookup(unsigned) { return nullptr; }
inline ProjKernel lookup_proj(unsigned) { return nullptr; }
#endif

} // namespace fb::tnl::mvp_jit
