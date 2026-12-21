// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT
#define TNL_RIVR_MVP 1
#include "codegen/jit.h"
#include "codegen/target.h"
#include "comp/compile.h"
#include "comp/ir.h"

namespace fb::tnl::mvp_jit {

// Process four consecutive xyz vertices per call. Only stride is specialized;
// projection and modelview matrices can change without recompilation.
using Kernel = void (*)(const float*, const void*, float*);
// Fused 4-vertex MVP + viewport projection: vp8 = {sx, sy, sz, 0, cx, cy, cz, 0}.
using ProjKernel = void (*)(const float* mvp, const void* verts, const float* vp8, float* clip_out, float* win_out);
struct Program {
    JitImage image;
    Obj object;
    Kernel kernel = nullptr;
    ProjKernel proj = nullptr;
    unsigned stride = 0;
};

inline ProjKernel compile_proj(Program& p) {
    const char* name = hostTarget();
    auto* target = name ? targetByName(name) : nullptr;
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
    f->retTy = IT_VOID;
    f->retVal = false;
    f->exported = true;
    for (unsigned i = 0; i < 5; ++i) f->paramTy.push(IT_W);
    f->nparams = 5;
    m.funcs.push(f);
    Block* bb = f->newBlock();
    auto add = [&](::Inst* i) { bb->insts.push(i); return i; };
    auto op = [&](::Op code, u8 ty, ::Inst* a, ::Inst* b = nullptr, ::Inst* c = nullptr) {
        return add(f->newInst(code, ty, bb, IRFunc::zeroLoc, a, b, c));
    };
    auto at = [&](::Inst* addr, unsigned off) {
        return off ? op(::Op::Add, IT_W, addr, add(f->newConst(off, IT_W, bb))) : addr;
    };
    ::Inst* args[5];
    for (unsigned i = 0; i < 5; ++i) {
        args[i] = add(f->newInst(::Op::Arg, IT_W, bb));
        args[i]->imm = i;
    }
    auto* lanes = add(f->newConst(4, IT_W, bb));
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
    auto* vpScale = op(::Op::VLoad, IT_VF32, args[2], lanes);
    vpScale->size = 4;
    auto* vpBias = op(::Op::VLoad, IT_VF32, at(args[2], 16), lanes);
    vpBias->size = 4;
    uint32_t oneBits = 0x3f800000u;
    auto* oneF = add(f->newConst(oneBits, IT_F32, bb));
    const bool hasFma = (target->features & FT_FMA) != 0;
    for (unsigned i = 0; i < 4; ++i) {
        ::Inst* acc = cols[3];
        for (unsigned j = 0; j < 3; ++j) {
            auto* sp = op(::Op::VSplat, IT_VF32, ldF(args[1], i * p.stride + 4 * j));
            acc = hasFma ? op(::Op::FMA, IT_VF32, cols[j], sp, acc)
                         : op(::Op::FAdd, IT_VF32, acc, op(::Op::FMul, IT_VF32, cols[j], sp));
        }
        auto* clipAddr = at(args[3], 16 * i);
        op(::Op::VStore, IT_VOID, clipAddr, acc, lanes)->size = 4;
        auto* wVal = ldF(clipAddr, 12);
        auto* invW = op(::Op::FDiv, IT_F32, oneF, wVal);
        auto* vInvW = op(::Op::VSplat, IT_VF32, invW);
        auto* ndc = op(::Op::FMul, IT_VF32, acc, vInvW);
        auto* win = hasFma ? op(::Op::FMA, IT_VF32, ndc, vpScale, vpBias)
                           : op(::Op::FAdd, IT_VF32, op(::Op::FMul, IT_VF32, ndc, vpScale), vpBias);
        auto* winAddr = at(args[4], 16 * i);
        op(::Op::VStore, IT_VOID, winAddr, win, lanes)->size = 4;
        op(::Op::Store, IT_VOID, at(winAddr, 12), invW)->size = 4;
    }
    add(f->newInst(::Op::Ret, IT_VOID, bb));
    CompileOptions opt;
    opt.optLevel = 2;
    StrBuf err;
    if (!jitCompileIR(m, *target, opt, p.image, p.object, &err)) return nullptr;
    return reinterpret_cast<ProjKernel>(p.image.lookup(p.object, "tnl_mvp_proj4"));
}

inline Kernel compile(Program& p) {
    const char* name = hostTarget();
    auto* target = name ? targetByName(name) : nullptr;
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
    Block* bb = f->newBlock();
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
    const bool hasFma = (target->features & FT_FMA) != 0;
    for (unsigned i = 0; i < 4; ++i) {
        ::Inst* acc = cols[3];
        for (unsigned j = 0; j < 3; ++j) {
            auto* input = op(::Op::Load, IT_F32, at(args[1], i * p.stride + 4 * j));
            input->size = 4;
            auto* sp = op(::Op::VSplat, IT_VF32, input);
            acc = hasFma ? op(::Op::FMA, IT_VF32, cols[j], sp, acc)
                         : op(::Op::FAdd, IT_VF32, acc, op(::Op::FMul, IT_VF32, cols[j], sp));
        }
        op(::Op::VStore, IT_VOID, at(args[2], 16 * i), acc, lanes)->size = 4;
    }
    add(f->newInst(::Op::Ret, IT_VOID, bb));
    CompileOptions opt;
    opt.optLevel = 2;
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

} // namespace fb::tnl::mvp_jit
#endif
