// ISA-agnostic native JIT span compiler for 2D software rendering using librivr
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Specializes (CompOp, dst_fmt, src_fmt, mask_fmt, flags) into tight native
// scanline loops via rivr SSA IR, letting rivr's backend handle instruction
// selection, register allocation, loop optimization, and vectorization per ISA.

#include "core/util/sw_2d_jit.h"

#if defined(GPU_HAVE_RIVR_JIT) && GPU_HAVE_RIVR_JIT

#include "codegen/jit.h"
#include "codegen/target.h"
#include "comp/compile.h"
#include "comp/ir.h"

#include <atomic>
#include <stddef.h>
#include <stdint.h>

namespace gpu::sw2d::jit {
namespace {

using abi::CompOp;
using abi::Fmt2d;

enum class Factor : uint8_t { kZero, kOne, kAlpha, kInvAlpha };
struct OpFactors {
    Factor s, d;
};
constexpr OpFactors kOps[] = {
    {Factor::kZero, Factor::kZero},     {Factor::kOne, Factor::kZero},      {Factor::kZero, Factor::kOne},
    {Factor::kOne, Factor::kInvAlpha},  {Factor::kInvAlpha, Factor::kOne},  {Factor::kAlpha, Factor::kZero},
    {Factor::kZero, Factor::kAlpha},    {Factor::kInvAlpha, Factor::kZero}, {Factor::kZero, Factor::kInvAlpha},
    {Factor::kAlpha, Factor::kInvAlpha}, {Factor::kInvAlpha, Factor::kAlpha}, {Factor::kInvAlpha, Factor::kInvAlpha},
    {Factor::kOne, Factor::kOne},
};
static_assert(sizeof(kOps) / sizeof(kOps[0]) == static_cast<uint32_t>(CompOp::kCount));

static bool supported_pixel_fmt(Fmt2d f) {
    const Fmt2dInfo& info = fmt2d(f);
    if (info.bpp == 32 && info.r.bits == 8 && info.g.bits == 8 && info.b.bits == 8 &&
        (info.a.bits == 0 || info.a.bits == 8))
        return true;
    if (info.bpp == 16 && info.r.bits == 5 && info.g.bits == 6 && info.b.bits == 5 && info.a.bits == 0)
        return true;
    return false;
}

static bool supported_mask_fmt(Fmt2d f) {
    const Fmt2dInfo& info = fmt2d(f);
    return info.bpp == 8 && info.a.bits == 8 && info.a.shift == 0;
}

struct Builder {
    IRFunc* f;
    Block* bb;
    bool big_endian;

    ::Inst* add(::Inst* i) {
        bb->insts.push(i);
        return i;
    }
    ::Inst* c(i64 v) { return add(f->newConst(v, IT_W, bb)); }
    ::Inst* op1(::Op op, ::Inst* a) { return add(f->newInst(op, IT_W, bb, IRFunc::zeroLoc, a)); }
    ::Inst* op2(::Op op, ::Inst* a, ::Inst* b) { return add(f->newInst(op, IT_W, bb, IRFunc::zeroLoc, a, b)); }
    ::Inst* load(u8 size, ::Inst* addr) {
        ::Inst* i = f->newInst(::Op::Load, IT_W, bb, IRFunc::zeroLoc, addr);
        i->size = size;
        i->sign = false;
        ::Inst* v = add(i);
        if (big_endian && size > 1) {
            ::Inst* bs = f->newInst(::Op::Bswap, IT_W, bb, IRFunc::zeroLoc, v);
            bs->imm = static_cast<i64>(size) * 8;
            v = add(bs);
        }
        return v;
    }
    void store(u8 size, ::Inst* addr, ::Inst* val) {
        if (big_endian && size > 1) {
            ::Inst* bs = f->newInst(::Op::Bswap, IT_W, bb, IRFunc::zeroLoc, val);
            bs->imm = static_cast<i64>(size) * 8;
            val = add(bs);
        }
        ::Inst* i = f->newInst(::Op::Store, IT_VOID, bb, IRFunc::zeroLoc, addr, val);
        i->size = size;
        add(i);
    }
    ::Inst* slot(u32 size, u32 align) {
        u32 idx = f->slots.n;
        f->slots.push(Slot{size, align});
        ::Inst* i = f->newInst(::Op::Slot, IT_W, bb);
        i->imm = idx;
        return add(i);
    }
    ::Inst* select(::Inst* cond, ::Inst* tv, ::Inst* fv) {
        ::Inst* i = f->newInst(::Op::Select, IT_W, bb, IRFunc::zeroLoc, cond, tv, fv);
        return add(i);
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

    // Exact round(x / 255) for 0 <= x <= 65025: t = x + 128; (t + (t >> 8)) >> 8.
    ::Inst* div255(::Inst* x) {
        ::Inst* t = op2(::Op::Add, x, c(128));
        ::Inst* s = op2(::Op::Add, t, op2(::Op::ShrL, t, c(8)));
        return op2(::Op::ShrL, s, c(8));
    }
    ::Inst* mul255(::Inst* a, ::Inst* b) { return div255(op2(::Op::Mul, a, b)); }

    ::Inst* extractChan(::Inst* px, Chan2d ch, i64 absent) {
        if (ch.bits == 0) return c(absent);
        ::Inst* v = ch.shift ? op2(::Op::ShrL, px, c(ch.shift)) : px;
        v = op2(::Op::And, v, c((1ll << ch.bits) - 1));
        if (ch.bits == 8) return v;
        if (ch.bits == 5) return op2(::Op::Or, op2(::Op::Shl, v, c(3)), op2(::Op::ShrL, v, c(2)));
        if (ch.bits == 6) return op2(::Op::Or, op2(::Op::Shl, v, c(2)), op2(::Op::ShrL, v, c(4)));
        return v;
    }

    ::Inst* packChan(::Inst* v, Chan2d ch) {
        if (ch.bits == 0) return c(0);
        ::Inst* out = v;
        if (ch.bits == 5) out = div255(op2(::Op::Mul, v, c(31)));
        else if (ch.bits == 6) out = div255(op2(::Op::Mul, v, c(63)));
        return ch.shift ? op2(::Op::Shl, out, c(ch.shift)) : out;
    }
};

struct RGBA {
    ::Inst* r = nullptr;
    ::Inst* g = nullptr;
    ::Inst* b = nullptr;
    ::Inst* a = nullptr;
};

static RGBA unpack_px(Builder& B, ::Inst* px, const Fmt2dInfo& f) {
    return {B.extractChan(px, f.r, 0), B.extractChan(px, f.g, 0), B.extractChan(px, f.b, 0),
            B.extractChan(px, f.a, 255)};
}

static ::Inst* pack_px(Builder& B, const RGBA& p, const Fmt2dInfo& f) {
    ::Inst* v = B.packChan(p.r, f.r);
    v = B.op2(::Op::Or, v, B.packChan(p.g, f.g));
    v = B.op2(::Op::Or, v, B.packChan(p.b, f.b));
    if (f.a.bits) v = B.op2(::Op::Or, v, B.packChan(p.a, f.a));
    return v;
}

static ::Inst* factor_val(Builder& B, Factor f, ::Inst* alpha) {
    switch (f) {
    case Factor::kZero: return B.c(0);
    case Factor::kOne: return B.c(255);
    case Factor::kAlpha: return alpha;
    case Factor::kInvAlpha: return B.op2(::Op::Sub, B.c(255), alpha);
    }
    return B.c(0);
}

static ::Inst* blend_chan(Builder& B, ::Inst* s, Factor fs_kind, ::Inst* fs, ::Inst* d, Factor fd_kind, ::Inst* fd) {
    if (fs_kind == Factor::kZero && fd_kind == Factor::kZero) return B.c(0);
    if (fs_kind == Factor::kOne && fd_kind == Factor::kZero) return s;
    if (fs_kind == Factor::kZero && fd_kind == Factor::kOne) return d;

    ::Inst* termS = nullptr;
    if (fs_kind == Factor::kOne) termS = B.op2(::Op::Mul, s, B.c(255));
    else if (fs_kind != Factor::kZero) termS = B.op2(::Op::Mul, s, fs);

    ::Inst* termD = nullptr;
    if (fd_kind == Factor::kOne) termD = B.op2(::Op::Mul, d, B.c(255));
    else if (fd_kind != Factor::kZero) termD = B.op2(::Op::Mul, d, fd);

    ::Inst* sum = nullptr;
    if (termS && termD) sum = B.op2(::Op::Add, termS, termD);
    else sum = termS ? termS : termD;

    // Clamp to 255*255 = 65025 before dividing by 255 (prevents overflow on Add/Over).
    ::Inst* res = B.div255(sum);
    ::Inst* over = B.op2(::Op::LtU, B.c(255), res);
    return B.select(over, B.c(255), res);
}

static bool emit_span_ir(IRModule& M, const Target& T, CompOp op, Fmt2d dst_fmt, Fmt2d src_fmt, uint8_t flags) {
    IRFunc* f = M.A.make<IRFunc>();
    f->name = strtab.intern("sw2d_span");
    f->index = M.funcs.n;
    f->retTy = IT_VOID;
    f->retVal = false;
    f->exported = true;
    // (uint8_t* dst, const uint8_t* src, const uint8_t* mask, uint32_t color, uint32_t n)
    for (int i = 0; i < 5; ++i) f->paramTy.push(IT_W);
    f->nparams = 5;
    M.funcs.push(f);

    const Fmt2dInfo& df = fmt2d(dst_fmt);
    const Fmt2dInfo& sf = fmt2d(src_fmt);
    const u8 dstBytes = static_cast<u8>(df.bytes());
    const u8 srcBytes = static_cast<u8>(sf.bytes());
    const bool hasSrc = (flags & kFlagHasSrc) != 0;
    const bool hasMask = (flags & kFlagHasMask) != 0;
    const bool modColor = (flags & kFlagModColor) != 0;
    const bool straightSrc = (flags & kFlagStraightSrc) != 0 && sf.a.bits != 0;
    const OpFactors of = kOps[static_cast<uint32_t>(op)];
    const bool needsDst = of.d != Factor::kZero || of.s == Factor::kAlpha || of.s == Factor::kInvAlpha;

    Block* bEntry = f->newBlock();
    Block* bLoop = f->newBlock();
    Block* bBody = f->newBlock();
    Block* bExit = f->newBlock();

    Builder B{f, bEntry, T.bigEndian};
    ::Inst* dstArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    dstArg->imm = 0;
    ::Inst* srcArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    srcArg->imm = 1;
    ::Inst* mskArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    mskArg->imm = 2;
    ::Inst* colArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    colArg->imm = 3;
    ::Inst* nArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    nArg->imm = 4;

    // Mask n to 32 bits (in case upper bits are non-zero on 64-bit ABIs).
    ::Inst* n32 = B.op2(::Op::And, nArg, B.c(0xffffffffll));

    // Pre-unpack solid/modulation color outside the loop.
    const RGBA col{
        B.op2(::Op::And, B.op2(::Op::ShrL, colArg, B.c(16)), B.c(0xff)),
        B.op2(::Op::And, B.op2(::Op::ShrL, colArg, B.c(8)), B.c(0xff)),
        B.op2(::Op::And, colArg, B.c(0xff)),
        B.op2(::Op::And, B.op2(::Op::ShrL, colArg, B.c(24)), B.c(0xff)),
    };

    // Fast path for solid Src / Clear: pre-pack the pixel outside the loop!
    ::Inst* solidPacked = nullptr;
    if (!hasSrc && !hasMask && !needsDst) {
        if (op == CompOp::kClear) solidPacked = B.c(0);
        else solidPacked = pack_px(B, col, df);
    }

    ::Inst* iSlot = B.slot(sizeof(size_t), sizeof(size_t));
    B.store(sizeof(size_t), iSlot, B.c(0));
    B.br(bLoop);

    B.bb = bLoop;
    ::Inst* idx = B.load(sizeof(size_t), iSlot);
    ::Inst* cond = B.op2(::Op::LtU, idx, n32);
    B.condBr(cond, bBody, bExit);

    B.bb = bBody;
    ::Inst* dstOff = dstBytes == 4 ? B.op2(::Op::Shl, idx, B.c(2))
                   : dstBytes == 2 ? B.op2(::Op::Shl, idx, B.c(1))
                                   : idx;
    ::Inst* dstPtr = B.op2(::Op::Add, dstArg, dstOff);

    if (solidPacked) {
        B.store(dstBytes, dstPtr, solidPacked);
    } else {
        RGBA s = col;
        if (hasSrc) {
            ::Inst* srcOff = srcBytes == 4 ? B.op2(::Op::Shl, idx, B.c(2))
                           : srcBytes == 2 ? B.op2(::Op::Shl, idx, B.c(1))
                                           : idx;
            ::Inst* spx = B.load(srcBytes, B.op2(::Op::Add, srcArg, srcOff));
            s = unpack_px(B, spx, sf);
            if (straightSrc) {
                s.r = B.mul255(s.r, s.a);
                s.g = B.mul255(s.g, s.a);
                s.b = B.mul255(s.b, s.a);
            }
            if (modColor) {
                s.r = B.mul255(s.r, col.r);
                s.g = B.mul255(s.g, col.g);
                s.b = B.mul255(s.b, col.b);
                s.a = B.mul255(s.a, col.a);
            }
        }
        if (hasMask) {
            ::Inst* ma = B.load(1, B.op2(::Op::Add, mskArg, idx));
            s.r = B.mul255(s.r, ma);
            s.g = B.mul255(s.g, ma);
            s.b = B.mul255(s.b, ma);
            s.a = B.mul255(s.a, ma);
        }

        RGBA out = s;
        if (needsDst) {
            ::Inst* dpx = B.load(dstBytes, dstPtr);
            const RGBA d = unpack_px(B, dpx, df);
            ::Inst* fs = factor_val(B, of.s, d.a);
            ::Inst* fd = factor_val(B, of.d, s.a);
            out.r = blend_chan(B, s.r, of.s, fs, d.r, of.d, fd);
            out.g = blend_chan(B, s.g, of.s, fs, d.g, of.d, fd);
            out.b = blend_chan(B, s.b, of.s, fs, d.b, of.d, fd);
            out.a = blend_chan(B, s.a, of.s, fs, d.a, of.d, fd);
        } else if (op == CompOp::kClear) {
            out = {B.c(0), B.c(0), B.c(0), B.c(0)};
        }

        B.store(dstBytes, dstPtr, pack_px(B, out, df));
    }

    B.store(sizeof(size_t), iSlot, B.op2(::Op::Add, idx, B.c(1)));
    B.br(bLoop);

    B.bb = bExit;
    B.add(f->newInst(::Op::Ret, IT_VOID, bExit));
    return true;
}

constexpr uint32_t kCacheCap = 64;

struct CacheEntry {
    uint64_t key = 0;
    JitImage img;
    Obj obj;
    SpanFn fn = nullptr;
    bool used = false;
    bool failed = false;
};

static std::atomic_flag gCacheLock = ATOMIC_FLAG_INIT;
static CacheEntry gCache[kCacheCap];

static uint64_t make_key(CompOp op, Fmt2d dst_fmt, Fmt2d src_fmt, Fmt2d mask_fmt, uint8_t flags) {
    return (static_cast<uint64_t>(op) << 0) | (static_cast<uint64_t>(dst_fmt) << 8) |
           (static_cast<uint64_t>(src_fmt) << 16) | (static_cast<uint64_t>(mask_fmt) << 24) |
           (static_cast<uint64_t>(flags) << 32) | (1ull << 40);
}

} // namespace

SpanFn lookup_or_compile(CompOp op, Fmt2d dst_fmt, Fmt2d src_fmt, Fmt2d mask_fmt, uint8_t flags) {
    if (op >= CompOp::kCount || op == CompOp::kDst) return nullptr;
    if (!supported_pixel_fmt(dst_fmt)) return nullptr;
    if ((flags & kFlagHasSrc) && !supported_pixel_fmt(src_fmt)) return nullptr;
    if ((flags & kFlagHasMask) && !supported_mask_fmt(mask_fmt)) return nullptr;

    const Fmt2d normSrc = (flags & kFlagHasSrc) ? src_fmt : Fmt2d::kNative;
    const Fmt2d normMsk = (flags & kFlagHasMask) ? mask_fmt : Fmt2d::kNative;
    const uint64_t key = make_key(op, dst_fmt, normSrc, normMsk, flags);

    while (gCacheLock.test_and_set(std::memory_order_acquire))
        ;
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } guard;

    CacheEntry* freeSlot = nullptr;
    for (uint32_t i = 0; i < kCacheCap; ++i) {
        if (gCache[i].used && gCache[i].key == key) return gCache[i].failed ? nullptr : gCache[i].fn;
        if (!gCache[i].used && !freeSlot) freeSlot = &gCache[i];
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

    if (!emit_span_ir(M, *T, op, dst_fmt, normSrc, flags)) {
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

    freeSlot->fn = reinterpret_cast<SpanFn>(freeSlot->img.lookup(freeSlot->obj, "sw2d_span"));
    freeSlot->key = key;
    freeSlot->used = true;
    freeSlot->failed = (freeSlot->fn == nullptr);
    return freeSlot->fn;
}

} // namespace gpu::sw2d::jit

#else

namespace gpu::sw2d::jit {

SpanFn lookup_or_compile(abi::CompOp, abi::Fmt2d, abi::Fmt2d, abi::Fmt2d, uint8_t) { return nullptr; }

} // namespace gpu::sw2d::jit

#endif
