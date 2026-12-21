// ISA-agnostic native JIT compiler for 3D software ROP (depth test + color blend/pack)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/util/sw_pipe_rast_jit.h"

#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT

#include "codegen/jit.h"
#include "codegen/target.h"
#include "comp/compile.h"
#include "comp/ir.h"

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace gpu::sw::detail::jit_rop {
namespace {

struct Builder {
    IRFunc* f;
    Block* bb;
    bool big_endian;

    ::Inst* add(::Inst* i) {
        bb->insts.push(i);
        return i;
    }
    ::Inst* c64(i64 v) { return add(f->newConst(v, IT_W, bb)); }
    ::Inst* cf32(float v) {
        uint32_t b = 0;
        memcpy(&b, &v, 4);
        return add(f->newConst(static_cast<i64>(b), IT_F32, bb));
    }
    ::Inst* op1(::Op op, u8 ty, ::Inst* a) { return add(f->newInst(op, ty, bb, IRFunc::zeroLoc, a)); }
    ::Inst* op2(::Op op, u8 ty, ::Inst* a, ::Inst* b) { return add(f->newInst(op, ty, bb, IRFunc::zeroLoc, a, b)); }
    ::Inst* ptrAdd(::Inst* base, i64 off) { return off == 0 ? base : op2(::Op::Add, IT_W, base, c64(off)); }
    ::Inst* loadRaw(u8 ty, u8 size, ::Inst* addr, bool sign = false) {
        ::Inst* i = f->newInst(::Op::Load, ty, bb, IRFunc::zeroLoc, addr);
        i->size = size;
        i->sign = sign;
        return add(i);
    }
    ::Inst* loadLE32(::Inst* addr) {
        ::Inst* v = loadRaw(IT_W, 4, addr);
        if (big_endian) {
            ::Inst* bs = f->newInst(::Op::Bswap, IT_W, bb, IRFunc::zeroLoc, v);
            bs->imm = 32;
            v = add(bs);
        }
        return v;
    }
    void storeRaw(u8 size, ::Inst* addr, ::Inst* val) {
        ::Inst* i = f->newInst(::Op::Store, IT_VOID, bb, IRFunc::zeroLoc, addr, val);
        i->size = size;
        add(i);
    }
    void storeLE32(::Inst* addr, ::Inst* val) {
        if (big_endian) {
            ::Inst* bs = f->newInst(::Op::Bswap, IT_W, bb, IRFunc::zeroLoc, val);
            bs->imm = 32;
            val = add(bs);
        }
        storeRaw(4, addr, val);
    }
    ::Inst* slot(u32 size, u32 align) {
        u32 idx = f->slots.n;
        f->slots.push(Slot{size, align});
        ::Inst* i = f->newInst(::Op::Slot, IT_W, bb);
        i->imm = idx;
        return add(i);
    }
    ::Inst* select(::Inst* cond, ::Inst* tv, ::Inst* fv) {
        return add(f->newInst(::Op::Select, IT_W, bb, IRFunc::zeroLoc, cond, tv, fv));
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
    ::Inst* f2i(::Inst* fv) {
        ::Inst* i = f->newInst(::Op::FToI, IT_W, bb, IRFunc::zeroLoc, fv);
        i->sign = true;
        return add(i);
    }
    ::Inst* i2f(::Inst* iv) {
        ::Inst* i = f->newInst(::Op::IToF, IT_F32, bb, IRFunc::zeroLoc, iv);
        i->sign = true;
        return add(i);
    }
    ::Inst* clamp01(::Inst* fv) {
        return op2(::Op::FMax, IT_F32, cf32(0.0f), op2(::Op::FMin, IT_F32, cf32(1.0f), fv));
    }
    // unorm8(f) = (int)(clamp01(f) * 255.0f + 0.5f)
    ::Inst* packUnorm8(::Inst* fv) {
        ::Inst* scaled = op2(::Op::FAdd, IT_F32, op2(::Op::FMul, IT_F32, clamp01(fv), cf32(255.0f)), cf32(0.5f));
        return op2(::Op::And, IT_W, f2i(scaled), c64(0xff));
    }
    // unpack8(word, shift) = float((word >> shift) & 0xff) * (1.0f / 255.0f)
    ::Inst* unpackUnorm8(::Inst* word, int shift) {
        ::Inst* ch = shift ? op2(::Op::ShrL, IT_W, word, c64(shift)) : word;
        ch = op2(::Op::And, IT_W, ch, c64(0xff));
        return op2(::Op::FMul, IT_F32, i2f(ch), cf32(1.0f / 255.0f));
    }
};

static bool supported_rt_fmt(PipeFmt fmt, int& rShift, int& bShift, bool& hasAlpha) {
    switch (fmt) {
    case PipeFmt::kB8G8R8A8Unorm: rShift = 16; bShift = 0; hasAlpha = true; return true;
    case PipeFmt::kR8G8B8A8Unorm: rShift = 0; bShift = 16; hasAlpha = true; return true;
    default: return false;
    }
}

static ::Inst* emit_blend_factor(Builder& B, PipeBlendFactor bf, int c, ::Inst* const s[4], ::Inst* const s1[4],
                                 ::Inst* const d[4], ::Inst* const bc[4]) {
    ::Inst* one = B.cf32(1.0f);
    switch (bf) {
    case PipeBlendFactor::kZero: return B.cf32(0.0f);
    case PipeBlendFactor::kOne: return one;
    case PipeBlendFactor::kSrcColor: return s[c];
    case PipeBlendFactor::kOneMinusSrcColor: return B.op2(::Op::FSub, IT_F32, one, s[c]);
    case PipeBlendFactor::kDstColor: return d[c];
    case PipeBlendFactor::kOneMinusDstColor: return B.op2(::Op::FSub, IT_F32, one, d[c]);
    case PipeBlendFactor::kSrcAlpha: return s[3];
    case PipeBlendFactor::kOneMinusSrcAlpha: return B.op2(::Op::FSub, IT_F32, one, s[3]);
    case PipeBlendFactor::kDstAlpha: return d[3];
    case PipeBlendFactor::kOneMinusDstAlpha: return B.op2(::Op::FSub, IT_F32, one, d[3]);
    case PipeBlendFactor::kConstColor: return bc[c];
    case PipeBlendFactor::kOneMinusConstColor: return B.op2(::Op::FSub, IT_F32, one, bc[c]);
    case PipeBlendFactor::kConstAlpha: return bc[3];
    case PipeBlendFactor::kOneMinusConstAlpha: return B.op2(::Op::FSub, IT_F32, one, bc[3]);
    case PipeBlendFactor::kSrcAlphaSaturate:
        return c == 3 ? one : B.op2(::Op::FMin, IT_F32, s[3], B.op2(::Op::FSub, IT_F32, one, d[3]));
    case PipeBlendFactor::kSrc1Color: return s1[c];
    case PipeBlendFactor::kOneMinusSrc1Color: return B.op2(::Op::FSub, IT_F32, one, s1[c]);
    case PipeBlendFactor::kSrc1Alpha: return s1[3];
    case PipeBlendFactor::kOneMinusSrc1Alpha: return B.op2(::Op::FSub, IT_F32, one, s1[3]);
    }
    return B.cf32(0.0f);
}

static ::Inst* emit_blend_eq(Builder& B, PipeBlendEq eq, ::Inst* s, ::Inst* sf, ::Inst* d, ::Inst* df) {
    switch (eq) {
    case PipeBlendEq::kSubtract:
        return B.op2(::Op::FSub, IT_F32, B.op2(::Op::FMul, IT_F32, s, sf), B.op2(::Op::FMul, IT_F32, d, df));
    case PipeBlendEq::kReverseSubtract:
        return B.op2(::Op::FSub, IT_F32, B.op2(::Op::FMul, IT_F32, d, df), B.op2(::Op::FMul, IT_F32, s, sf));
    case PipeBlendEq::kMin: return B.op2(::Op::FMin, IT_F32, s, d);
    case PipeBlendEq::kMax: return B.op2(::Op::FMax, IT_F32, s, d);
    default:
        return B.op2(::Op::FAdd, IT_F32, B.op2(::Op::FMul, IT_F32, s, sf), B.op2(::Op::FMul, IT_F32, d, df));
    }
}

static bool uses_src1(PipeBlendFactor bf) {
    return bf == PipeBlendFactor::kSrc1Color || bf == PipeBlendFactor::kOneMinusSrc1Color ||
           bf == PipeBlendFactor::kSrc1Alpha || bf == PipeBlendFactor::kOneMinusSrc1Alpha;
}

static bool emit_rt_ir(IRModule& M, const Target& T, PipeFmt fmt, const pipe::Blend& b, bool full) {
    int rShift = 0, bShift = 0;
    bool hasAlpha = true;
    if (!supported_rt_fmt(fmt, rShift, bShift, hasAlpha)) return false;

    IRFunc* f = M.A.make<IRFunc>();
    f->name = strtab.intern("sw_rt_quad");
    f->index = M.funcs.n;
    f->retTy = IT_VOID;
    f->retVal = false;
    f->exported = true;
    // (const Rt& rt, uint8_t* px, uint32_t pitch, const ip::Reg& col, const ip::Reg& src1, uint32_t mask)
    for (int i = 0; i < 6; ++i) f->paramTy.push(IT_W);
    f->nparams = 6;
    M.funcs.push(f);

    const bool blendEn = b.enable;
    const bool needSrc1 = blendEn && (uses_src1(b.src_rgb) || uses_src1(b.dst_rgb) || uses_src1(b.src_a) || uses_src1(b.dst_a));

    Block* bEntry = f->newBlock();
    Builder B{f, bEntry, T.bigEndian};

    ::Inst* rtPtr = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    rtPtr->imm = 0;
    ::Inst* pxBase = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    pxBase->imm = 1;
    ::Inst* pitchArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    pitchArg->imm = 2;
    ::Inst* colPtr = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    colPtr->imm = 3;
    ::Inst* src1Ptr = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    src1Ptr->imm = 4;
    ::Inst* maskArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    maskArg->imm = 5;

    ::Inst* pitch = B.op2(::Op::And, IT_W, pitchArg, B.c64(0xffffffffll));
    ::Inst* wmask = full ? nullptr : B.loadLE32(B.ptrAdd(rtPtr, offsetof(Rt, wmask)));
    ::Inst* bc[4] = {};
    if (blendEn) {
        for (int c = 0; c < 4; ++c) bc[c] = B.loadRaw(IT_F32, 4, B.ptrAdd(rtPtr, offsetof(Rt, bc) + c * 4));
    }

    // Unrolled 4-pixel quad loop (l = 0..3) with per-lane mask check.
    for (int l = 0; l < 4; ++l) {
        Block* bLane = f->newBlock();
        Block* bNext = f->newBlock();
        ::Inst* active = B.op2(::Op::And, IT_W, maskArg, B.c64(1ll << l));
        B.condBr(B.op2(::Op::Ne, IT_W, active, B.c64(0)), bLane, bNext);

        B.bb = bLane;
        ::Inst* addr = pxBase;
        if (l >> 1) addr = B.op2(::Op::Add, IT_W, addr, pitch);
        if (l & 1) addr = B.ptrAdd(addr, 4);

        ::Inst* s[4];
        for (int c = 0; c < 4; ++c) s[c] = B.clamp01(B.loadRaw(IT_F32, 4, B.ptrAdd(colPtr, c * 16 + l * 4)));

        ::Inst* dWord = (blendEn || !full) ? B.loadLE32(addr) : nullptr;
        if (blendEn) {
            ::Inst* s1[4] = {};
            if (needSrc1)
                for (int c = 0; c < 4; ++c) s1[c] = B.clamp01(B.loadRaw(IT_F32, 4, B.ptrAdd(src1Ptr, c * 16 + l * 4)));
            ::Inst* d[4] = {
                B.unpackUnorm8(dWord, rShift),
                B.unpackUnorm8(dWord, 8),
                B.unpackUnorm8(dWord, bShift),
                hasAlpha ? B.unpackUnorm8(dWord, 24) : B.cf32(1.0f),
            };
            ::Inst* out[4];
            for (int c = 0; c < 4; ++c) {
                const bool isA = c == 3;
                ::Inst* sf = emit_blend_factor(B, isA ? b.src_a : b.src_rgb, c, s, s1, d, bc);
                ::Inst* df = emit_blend_factor(B, isA ? b.dst_a : b.dst_rgb, c, s, s1, d, bc);
                out[c] = emit_blend_eq(B, isA ? b.eq_a : b.eq_rgb, s[c], sf, d[c], df);
            }
            for (int c = 0; c < 4; ++c) s[c] = out[c];
        }

        ::Inst* r8 = B.packUnorm8(s[0]);
        ::Inst* g8 = B.packUnorm8(s[1]);
        ::Inst* b8 = B.packUnorm8(s[2]);
        ::Inst* a8 = hasAlpha ? B.packUnorm8(s[3]) : B.c64(0xff);
        ::Inst* packed = B.op2(::Op::Or, IT_W, rShift ? B.op2(::Op::Shl, IT_W, r8, B.c64(rShift)) : r8,
                               B.op2(::Op::Shl, IT_W, g8, B.c64(8)));
        packed = B.op2(::Op::Or, IT_W, packed, bShift ? B.op2(::Op::Shl, IT_W, b8, B.c64(bShift)) : b8);
        packed = B.op2(::Op::Or, IT_W, packed, B.op2(::Op::Shl, IT_W, a8, B.c64(24)));

        if (!full) {
            ::Inst* kept = B.op2(::Op::And, IT_W, dWord, B.op1(::Op::Not, IT_W, wmask));
            packed = B.op2(::Op::Or, IT_W, kept, B.op2(::Op::And, IT_W, packed, wmask));
        }
        B.storeLE32(addr, packed);
        B.br(bNext);
        B.bb = bNext;
    }

    B.add(f->newInst(::Op::Ret, IT_VOID, B.bb));
    return true;
}

static bool emit_ds_ir(IRModule& M, const Target& T, PipeFmt fmt, PipeCompare zfunc, bool write) {
    if (fmt != PipeFmt::kZ32Float && fmt != PipeFmt::kZ24UnormS8Uint) return false;
    const bool isZ24 = fmt == PipeFmt::kZ24UnormS8Uint;

    IRFunc* f = M.A.make<IRFunc>();
    f->name = strtab.intern("sw_ds_quad");
    f->index = M.funcs.n;
    f->retTy = IT_W;
    f->retVal = true;
    f->exported = true;
    // (const Ds& ds, int32_t qx, int32_t qy, const float z[4], uint32_t mask, bool front)
    for (int i = 0; i < 6; ++i) f->paramTy.push(IT_W);
    f->nparams = 6;
    M.funcs.push(f);

    Block* bEntry = f->newBlock();
    Builder B{f, bEntry, T.bigEndian};

    ::Inst* dsPtr = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    dsPtr->imm = 0;
    ::Inst* qxArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    qxArg->imm = 1;
    ::Inst* qyArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    qyArg->imm = 2;
    ::Inst* zPtr = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    zPtr->imm = 3;
    ::Inst* maskArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    maskArg->imm = 4;

    if (zfunc == PipeCompare::kNever) {
        B.add(f->newInst(::Op::Ret, IT_VOID, bEntry, IRFunc::zeroLoc, B.c64(0)));
        return true;
    }

    ::Inst* zBase = B.loadRaw(IT_W, sizeof(void*), B.ptrAdd(dsPtr, offsetof(Ds, z) + offsetof(DsPlane, base)));
    ::Inst* pitch = B.loadRaw(IT_W, 4, B.ptrAdd(dsPtr, offsetof(Ds, z) + offsetof(DsPlane, pitch)));
    ::Inst* qx = B.op2(::Op::And, IT_W, qxArg, B.c64(0xffffffffll));
    ::Inst* qy = B.op2(::Op::And, IT_W, qyArg, B.c64(0xffffffffll));
    ::Inst* pxBase = B.op2(::Op::Add, IT_W, zBase,
                           B.op2(::Op::Add, IT_W, B.op2(::Op::Mul, IT_W, qy, pitch), B.op2(::Op::Shl, IT_W, qx, B.c64(2))));

    ::Inst* passSlot = B.slot(4, 4);
    B.storeRaw(4, passSlot, B.c64(0));

    for (int l = 0; l < 4; ++l) {
        Block* bLane = f->newBlock();
        Block* bNext = f->newBlock();
        ::Inst* active = B.op2(::Op::And, IT_W, maskArg, B.c64(1ll << l));
        B.condBr(B.op2(::Op::Ne, IT_W, active, B.c64(0)), bLane, bNext);

        B.bb = bLane;
        ::Inst* addr = pxBase;
        if (l >> 1) addr = B.op2(::Op::Add, IT_W, addr, pitch);
        if (l & 1) addr = B.ptrAdd(addr, 4);

        ::Inst* zf = B.loadRaw(IT_F32, 4, B.ptrAdd(zPtr, l * 4));
        ::Inst* ok = nullptr;
        ::Inst* newWord = nullptr;

        if (isZ24) {
            ::Inst* scaled = B.op2(::Op::FAdd, IT_F32, B.op2(::Op::FMul, IT_F32, B.clamp01(zf), B.cf32(16777215.0f)), B.cf32(0.5f));
            ::Inst* zi = B.op2(::Op::And, IT_W, B.f2i(scaled), B.c64(0xffffff));
            ::Inst* oldW = B.loadLE32(addr);
            ::Inst* zs = B.op2(::Op::And, IT_W, oldW, B.c64(0xffffff));
            newWord = B.op2(::Op::Or, IT_W, zi, B.op2(::Op::And, IT_W, oldW, B.c64(0xff000000ll)));
            switch (zfunc) {
            case PipeCompare::kLess: ok = B.op2(::Op::LtU, IT_W, zi, zs); break;
            case PipeCompare::kEqual: ok = B.op2(::Op::Eq, IT_W, zi, zs); break;
            case PipeCompare::kLessEqual: ok = B.op2(::Op::LeU, IT_W, zi, zs); break;
            case PipeCompare::kGreater: ok = B.op2(::Op::LtU, IT_W, zs, zi); break;
            case PipeCompare::kNotEqual: ok = B.op2(::Op::Ne, IT_W, zi, zs); break;
            case PipeCompare::kGreaterEqual: ok = B.op2(::Op::LeU, IT_W, zs, zi); break;
            default: ok = B.c64(1); break;
            }
        } else {
            ::Inst* oldW = B.loadLE32(addr);
            ::Inst* zsf = B.op1(::Op::Bitcast, IT_F32, oldW);
            newWord = B.op1(::Op::Bitcast, IT_W, zf);
            switch (zfunc) {
            case PipeCompare::kLess: ok = B.op2(::Op::FLt, IT_W, zf, zsf); break;
            case PipeCompare::kEqual: ok = B.op2(::Op::FEq, IT_W, zf, zsf); break;
            case PipeCompare::kLessEqual: ok = B.op2(::Op::FLe, IT_W, zf, zsf); break;
            case PipeCompare::kGreater: ok = B.op2(::Op::FLt, IT_W, zsf, zf); break;
            case PipeCompare::kNotEqual: ok = B.op2(::Op::FNe, IT_W, zf, zsf); break;
            case PipeCompare::kGreaterEqual: ok = B.op2(::Op::FLe, IT_W, zsf, zf); break;
            default: ok = B.c64(1); break;
            }
        }

        Block* bPass = f->newBlock();
        B.condBr(ok, bPass, bNext);
        B.bb = bPass;
        if (write) B.storeLE32(addr, newWord);
        ::Inst* prev = B.loadRaw(IT_W, 4, passSlot);
        B.storeRaw(4, passSlot, B.op2(::Op::Or, IT_W, prev, B.c64(1ll << l)));
        B.br(bNext);
        B.bb = bNext;
    }

    ::Inst* retVal = B.loadRaw(IT_W, 4, passSlot);
    B.add(f->newInst(::Op::Ret, IT_VOID, B.bb, IRFunc::zeroLoc, retVal));
    return true;
}

constexpr uint32_t kRopCacheCap = 64;
struct RopEntry {
    uint64_t key = 0;
    JitImage img;
    Obj obj;
    void* fn = nullptr;
    bool used = false;
    bool failed = false;
};
static std::atomic_flag gRopLock = ATOMIC_FLAG_INIT;
static RopEntry gRtCache[kRopCacheCap];
static RopEntry gDsCache[kRopCacheCap];

} // namespace

RtFn lookup_rt(PipeFmt fmt, const pipe::Blend& b, bool full) {
    int rShift = 0, bShift = 0;
    bool hasAlpha = true;
    if (!supported_rt_fmt(fmt, rShift, bShift, hasAlpha)) return nullptr;

    uint64_t key = (static_cast<uint64_t>(fmt) << 0) | (uint64_t{b.enable ? 1u : 0u} << 8) |
                   (uint64_t{full ? 1u : 0u} << 9) | (1ull << 63);
    if (b.enable) {
        key |= (static_cast<uint64_t>(b.src_rgb) << 16) | (static_cast<uint64_t>(b.dst_rgb) << 24) |
               (static_cast<uint64_t>(b.eq_rgb) << 32) | (static_cast<uint64_t>(b.src_a) << 40) |
               (static_cast<uint64_t>(b.dst_a) << 48) | (static_cast<uint64_t>(b.eq_a) << 56);
    }

    while (gRopLock.test_and_set(std::memory_order_acquire))
        ;
    struct Unlock {
        ~Unlock() { gRopLock.clear(std::memory_order_release); }
    } guard;

    RopEntry* freeSlot = nullptr;
    for (uint32_t i = 0; i < kRopCacheCap; ++i) {
        if (gRtCache[i].used && gRtCache[i].key == key) return gRtCache[i].failed ? nullptr : reinterpret_cast<RtFn>(gRtCache[i].fn);
        if (!gRtCache[i].used && !freeSlot) freeSlot = &gRtCache[i];
    }
    if (!freeSlot) return nullptr;

    const char* targetName = hostTarget();
    Target* T = targetName ? targetByName(targetName) : nullptr;
    if (!T) {
        freeSlot->used = true;
        freeSlot->key = key;
        freeSlot->failed = true;
        return nullptr;
    }

    IRModule M;
    M.wordBits = T->wordBits();
    M.cc = T->cc;
    if (!emit_rt_ir(M, *T, fmt, b, full)) {
        freeSlot->used = true;
        freeSlot->key = key;
        freeSlot->failed = true;
        return nullptr;
    }

    CompileOptions opt;
    opt.optLevel = 2;
    StrBuf err;
    if (!jitCompileIR(M, *T, opt, freeSlot->img, freeSlot->obj, &err)) {
        freeSlot->used = true;
        freeSlot->key = key;
        freeSlot->failed = true;
        return nullptr;
    }

    freeSlot->fn = freeSlot->img.lookup(freeSlot->obj, "sw_rt_quad");
    freeSlot->key = key;
    freeSlot->used = true;
    freeSlot->failed = (freeSlot->fn == nullptr);
    return reinterpret_cast<RtFn>(freeSlot->fn);
}

DsFn lookup_ds(PipeFmt fmt, PipeCompare zfunc, bool write) {
    if (fmt != PipeFmt::kZ32Float && fmt != PipeFmt::kZ24UnormS8Uint) return nullptr;
    const uint64_t key = (static_cast<uint64_t>(fmt) << 0) | (static_cast<uint64_t>(zfunc) << 8) |
                         (uint64_t{write ? 1u : 0u} << 16) | (1ull << 63);

    while (gRopLock.test_and_set(std::memory_order_acquire))
        ;
    struct Unlock {
        ~Unlock() { gRopLock.clear(std::memory_order_release); }
    } guard;

    RopEntry* freeSlot = nullptr;
    for (uint32_t i = 0; i < kRopCacheCap; ++i) {
        if (gDsCache[i].used && gDsCache[i].key == key) return gDsCache[i].failed ? nullptr : reinterpret_cast<DsFn>(gDsCache[i].fn);
        if (!gDsCache[i].used && !freeSlot) freeSlot = &gDsCache[i];
    }
    if (!freeSlot) return nullptr;

    const char* targetName = hostTarget();
    Target* T = targetName ? targetByName(targetName) : nullptr;
    if (!T) {
        freeSlot->used = true;
        freeSlot->key = key;
        freeSlot->failed = true;
        return nullptr;
    }

    IRModule M;
    M.wordBits = T->wordBits();
    M.cc = T->cc;
    if (!emit_ds_ir(M, *T, fmt, zfunc, write)) {
        freeSlot->used = true;
        freeSlot->key = key;
        freeSlot->failed = true;
        return nullptr;
    }

    CompileOptions opt;
    opt.optLevel = 2;
    StrBuf err;
    if (!jitCompileIR(M, *T, opt, freeSlot->img, freeSlot->obj, &err)) {
        freeSlot->used = true;
        freeSlot->key = key;
        freeSlot->failed = true;
        return nullptr;
    }

    freeSlot->fn = freeSlot->img.lookup(freeSlot->obj, "sw_ds_quad");
    freeSlot->key = key;
    freeSlot->used = true;
    freeSlot->failed = (freeSlot->fn == nullptr);
    return reinterpret_cast<DsFn>(freeSlot->fn);
}

} // namespace gpu::sw::detail::jit_rop

#else

namespace gpu::sw::detail::jit_rop {

RtFn lookup_rt(PipeFmt, const pipe::Blend&, bool) { return nullptr; }
DsFn lookup_ds(PipeFmt, PipeCompare, bool) { return nullptr; }

} // namespace gpu::sw::detail::jit_rop

#endif
