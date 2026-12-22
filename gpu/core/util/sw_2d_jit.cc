// ISA-agnostic native JIT span compiler for 2D software rendering using librivr
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Specializes every (CompOp, dst_fmt, src_fmt, mask_fmt, flags) combination into
// tight native scanline loops via rivr SSA IR:
//  - SWAR 2-channel-at-a-time (0x00ff00ff) + alpha 0/255 VRAM fast-paths for 8888 Over
//  - In-JIT 16.16 fixed-point stepping for scaled nearest and bilinear (zero Tap buffer)
//  - Full coverage of all 15 Fmt2d formats (1bpp..32bpp, 10-bit) and text with background

#include "core/util/sw_2d_jit.h"
#include "codegen/jit.h"
#include "codegen/target.h"
#include "comp/compile.h"
#include "comp/ir.h"
#include "core/util/jit_vlen.h"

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
    ::Inst* ptrAdd(::Inst* base, i64 off) { return off == 0 ? base : op2(::Op::Add, base, c(off)); }
    ::Inst* loadRaw(u8 size, ::Inst* addr, bool sign = false) {
        ::Inst* i = f->newInst(::Op::Load, IT_W, bb, IRFunc::zeroLoc, addr);
        i->size = size;
        i->sign = sign;
        return add(i);
    }
    ::Inst* loadLE(u8 size, ::Inst* addr) {
        ::Inst* v = loadRaw(size, addr);
        if (big_endian && size > 1) {
            ::Inst* bs = f->newInst(::Op::Bswap, IT_W, bb, IRFunc::zeroLoc, v);
            bs->imm = static_cast<i64>(size) * 8;
            v = add(bs);
        }
        return v;
    }
    void storeRaw(u8 size, ::Inst* addr, ::Inst* val) {
        ::Inst* i = f->newInst(::Op::Store, IT_VOID, bb, IRFunc::zeroLoc, addr, val);
        i->size = size;
        add(i);
    }
    void storeLE(u8 size, ::Inst* addr, ::Inst* val) {
        if (big_endian && size > 1) {
            ::Inst* bs = f->newInst(::Op::Bswap, IT_W, bb, IRFunc::zeroLoc, val);
            bs->imm = static_cast<i64>(size) * 8;
            val = add(bs);
        }
        storeRaw(size, addr, val);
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

    // Exact round(x / 255) for 0 <= x <= 65025: t = x + 128; (t + (t >> 8)) >> 8.
    ::Inst* div255(::Inst* x) {
        ::Inst* t = op2(::Op::Add, x, c(128));
        ::Inst* s = op2(::Op::Add, t, op2(::Op::ShrL, t, c(8)));
        return op2(::Op::ShrL, s, c(8));
    }
    ::Inst* mul255(::Inst* a, ::Inst* b) { return div255(op2(::Op::Mul, a, b)); }

    ::Inst* loadPixel(::Inst* row, ::Inst* x, const Fmt2dInfo& f) {
        if (f.bpp == 1) {
            ::Inst* byteIdx = op2(::Op::ShrL, x, c(3));
            ::Inst* bitIdx = op2(::Op::Sub, c(7), op2(::Op::And, x, c(7)));
            ::Inst* b = loadRaw(1, op2(::Op::Add, row, byteIdx));
            return op2(::Op::And, op2(::Op::ShrL, b, bitIdx), c(1));
        }
        const u8 bytes = static_cast<u8>(f.bytes());
        ::Inst* off = bytes == 4 ? op2(::Op::Shl, x, c(2))
                    : bytes == 2 ? op2(::Op::Shl, x, c(1))
                    : bytes == 3 ? op2(::Op::Add, op2(::Op::Shl, x, c(1)), x)
                                 : x;
        ::Inst* addr = op2(::Op::Add, row, off);
        if (bytes == 3) {
            ::Inst* b0 = loadRaw(1, addr);
            ::Inst* b1 = loadRaw(1, ptrAdd(addr, 1));
            ::Inst* b2 = loadRaw(1, ptrAdd(addr, 2));
            return op2(::Op::Or, b0, op2(::Op::Or, op2(::Op::Shl, b1, c(8)), op2(::Op::Shl, b2, c(16))));
        }
        return loadLE(bytes, addr);
    }

    void storePixel(::Inst* row, ::Inst* x, ::Inst* val, const Fmt2dInfo& f) {
        const u8 bytes = static_cast<u8>(f.bytes());
        ::Inst* off = bytes == 4 ? op2(::Op::Shl, x, c(2))
                    : bytes == 2 ? op2(::Op::Shl, x, c(1))
                    : bytes == 3 ? op2(::Op::Add, op2(::Op::Shl, x, c(1)), x)
                                 : x;
        ::Inst* addr = op2(::Op::Add, row, off);
        if (bytes == 3) {
            storeRaw(1, addr, op2(::Op::And, val, c(0xff)));
            storeRaw(1, ptrAdd(addr, 1), op2(::Op::And, op2(::Op::ShrL, val, c(8)), c(0xff)));
            storeRaw(1, ptrAdd(addr, 2), op2(::Op::And, op2(::Op::ShrL, val, c(16)), c(0xff)));
            return;
        }
        storeLE(bytes, addr, val);
    }

    ::Inst* extractChan(::Inst* px, Chan2d ch, i64 absent) {
        if (ch.bits == 0) return c(absent);
        ::Inst* v = ch.shift ? op2(::Op::ShrL, px, c(ch.shift)) : px;
        v = op2(::Op::And, v, c((1ll << ch.bits) - 1));
        switch (ch.bits) {
        case 8: return v;
        case 5: return op2(::Op::Or, op2(::Op::Shl, v, c(3)), op2(::Op::ShrL, v, c(2)));
        case 6: return op2(::Op::Or, op2(::Op::Shl, v, c(2)), op2(::Op::ShrL, v, c(4)));
        case 4: return op2(::Op::Mul, v, c(17));
        case 3: return op2(::Op::Or, op2(::Op::Or, op2(::Op::Shl, v, c(5)), op2(::Op::Shl, v, c(2))), op2(::Op::ShrL, v, c(1)));
        case 2: return op2(::Op::Mul, v, c(85));
        case 1: return op2(::Op::Mul, v, c(255));
        case 10: {
            ::Inst* t = op2(::Op::Add, op2(::Op::Mul, v, c(255)), c(512));
            return op2(::Op::ShrL, op2(::Op::Add, t, op2(::Op::ShrL, t, c(10))), c(10));
        }
        default: return v;
        }
    }

    ::Inst* packChan(::Inst* v, Chan2d ch) {
        if (ch.bits == 0) return c(0);
        ::Inst* out = v;
        switch (ch.bits) {
        case 8: break;
        case 5: out = div255(op2(::Op::Mul, v, c(31))); break;
        case 6: out = div255(op2(::Op::Mul, v, c(63))); break;
        case 4: out = div255(op2(::Op::Mul, v, c(15))); break;
        case 3: out = div255(op2(::Op::Mul, v, c(7))); break;
        case 2: out = div255(op2(::Op::Mul, v, c(3))); break;
        case 1: out = op2(::Op::ShrL, op2(::Op::Add, v, c(128)), c(8)); break;
        case 10: out = div255(op2(::Op::Mul, v, c(1023))); break;
        default: break;
        }
        return ch.shift ? op2(::Op::Shl, out, c(ch.shift)) : out;
    }

    // Clamp signed coordinate u_fp (16.16) to [lo_fp, hi_fp] (unless in_bounds) and return (i0, i1, xf).
    void fixedTap(::Inst* uFp, ::Inst* loFp, ::Inst* hiFp, ::Inst* hiMax, bool linear, bool inBounds, ::Inst*& i0,
                  ::Inst*& i1, ::Inst*& xf) {
        ::Inst* u = uFp;
        if (!inBounds) {
            u = select(op2(::Op::LtS, u, loFp), loFp, u);
            u = select(op2(::Op::LtS, hiFp, u), hiFp, u);
        }
        if (linear) {
            ::Inst* q = op2(::Op::ShrA, op2(::Op::Add, u, c(0x80)), c(8));
            i0 = op2(::Op::ShrA, q, c(8));
            xf = op2(::Op::And, q, c(0xff));
            ::Inst* next = op2(::Op::Add, i0, c(1));
            i1 = inBounds ? next : select(op2(::Op::LtS, next, hiMax), next, i0);
        } else {
            i0 = op2(::Op::ShrA, u, c(16));
            i1 = i0;
            xf = c(0);
        }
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

static RGBA unpack_argb8888(Builder& B, ::Inst* colArg) {
    return {
        B.op2(::Op::And, B.op2(::Op::ShrL, colArg, B.c(16)), B.c(0xff)),
        B.op2(::Op::And, B.op2(::Op::ShrL, colArg, B.c(8)), B.c(0xff)),
        B.op2(::Op::And, colArg, B.c(0xff)),
        B.op2(::Op::And, B.op2(::Op::ShrL, colArg, B.c(24)), B.c(0xff)),
    };
}

static RGBA read_bilinear_fp(Builder& B, ::Inst* row0, ::Inst* row1, ::Inst* i0, ::Inst* i1, ::Inst* xf, ::Inst* yf,
                             const Fmt2dInfo& f) {
    ::Inst* ixf = B.op2(::Op::Sub, B.c(256), xf);
    ::Inst* iyf = B.op2(::Op::Sub, B.c(256), yf);

    ::Inst* w0 = B.op2(::Op::Mul, ixf, iyf);
    ::Inst* w1 = B.op2(::Op::Mul, xf, iyf);
    ::Inst* w2 = B.op2(::Op::Mul, ixf, yf);
    ::Inst* w3 = B.op2(::Op::Mul, xf, yf);

    const RGBA p0 = unpack_px(B, B.loadPixel(row0, i0, f), f);
    const RGBA p1 = unpack_px(B, B.loadPixel(row0, i1, f), f);
    const RGBA p2 = unpack_px(B, B.loadPixel(row1, i0, f), f);
    const RGBA p3 = unpack_px(B, B.loadPixel(row1, i1, f), f);

    auto mix = [&](::Inst* c0, ::Inst* c1, ::Inst* c2, ::Inst* c3) -> ::Inst* {
        ::Inst* s = B.c(0x8000);
        s = B.op2(::Op::Add, s, B.op2(::Op::Mul, c0, w0));
        s = B.op2(::Op::Add, s, B.op2(::Op::Mul, c1, w1));
        s = B.op2(::Op::Add, s, B.op2(::Op::Mul, c2, w2));
        s = B.op2(::Op::Add, s, B.op2(::Op::Mul, c3, w3));
        return B.op2(::Op::ShrL, s, B.c(16));
    };
    return {mix(p0.r, p1.r, p2.r, p3.r), mix(p0.g, p1.g, p2.g, p3.g), mix(p0.b, p1.b, p2.b, p3.b),
            mix(p0.a, p1.a, p2.a, p3.a)};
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

    ::Inst* sum = (termS && termD) ? B.op2(::Op::Add, termS, termD) : (termS ? termS : termD);
    ::Inst* res = B.div255(sum);
    ::Inst* over = B.op2(::Op::LtU, B.c(255), res);
    return B.select(over, B.c(255), res);
}

static bool emit_span_ir(IRModule& M, const Target& T, CompOp op, Fmt2d dst_fmt, Fmt2d src_fmt, Fmt2d mask_fmt,
                         uint16_t flags) {
    const Fmt2dInfo& df = fmt2d(dst_fmt);
    const Fmt2dInfo& sf = fmt2d(src_fmt);
    const Fmt2dInfo& mf = fmt2d(mask_fmt);
    const bool hasSrc = (flags & kFlagHasSrc) != 0;
    const bool hasMask = (flags & kFlagHasMask) != 0;
    const bool modColor = (flags & kFlagModColor) != 0;
    const bool straightSrc = (flags & kFlagStraightSrc) != 0 && sf.a.bits != 0;
    const bool srcSampled = (flags & kFlagSrcSampled) != 0;
    const bool srcLinear = (flags & kFlagSrcLinear) != 0;
    const bool mskSampled = (flags & kFlagMskSampled) != 0;
    const bool mskLinear = (flags & kFlagMskLinear) != 0;
    const bool textBg = (flags & kFlagTextBg) != 0;
    const bool srcInBounds = (flags & kFlagSrcInBounds) != 0;
    const bool mskInBounds = (flags & kFlagMskInBounds) != 0;

    IRFunc* f = M.A.make<IRFunc>();
    f->name = strtab.intern("sw2d_span");
    f->index = M.funcs.n;
    f->retTy = IT_VOID;
    f->retVal = false;
    f->exported = true;
    f->paramTy.push(IT_W);
    f->nparams = 1;
    M.funcs.push(f);

    const OpFactors of = kOps[static_cast<uint32_t>(op)];
    const bool needsDst = of.d != Factor::kZero || of.s == Factor::kAlpha || of.s == Factor::kInvAlpha;

    Block* bEntry = f->newBlock();
    Block* bLoop = f->newBlock();
    Block* bBody = f->newBlock();
    Block* bExit = f->newBlock();

    Builder B{f, bEntry, T.bigEndian};
    ::Inst* argsPtr = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    argsPtr->imm = 0;

    ::Inst* dstRow = B.loadRaw(sizeof(void*), B.ptrAdd(argsPtr, offsetof(SpanArgs, dst)));
    ::Inst* src0Row = hasSrc ? B.loadRaw(sizeof(void*), B.ptrAdd(argsPtr, offsetof(SpanArgs, src0))) : nullptr;
    ::Inst* src1Row = (hasSrc && srcLinear) ? B.loadRaw(sizeof(void*), B.ptrAdd(argsPtr, offsetof(SpanArgs, src1))) : nullptr;
    ::Inst* msk0Row = hasMask ? B.loadRaw(sizeof(void*), B.ptrAdd(argsPtr, offsetof(SpanArgs, msk0))) : nullptr;
    ::Inst* msk1Row = (hasMask && mskLinear) ? B.loadRaw(sizeof(void*), B.ptrAdd(argsPtr, offsetof(SpanArgs, msk1))) : nullptr;
    ::Inst* syF = (hasSrc && srcLinear) ? B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, sy_f))) : nullptr;
    ::Inst* myF = (hasMask && mskLinear) ? B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, my_f))) : nullptr;
    ::Inst* colWord = B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, color)));
    ::Inst* bgWord = textBg ? B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, bg_color))) : nullptr;
    ::Inst* nWord = B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, n)));
    ::Inst* srcX0 = (hasSrc && sf.bpp == 1 && !srcSampled && !srcLinear) ? B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, src_x0))) : nullptr;
    ::Inst* mskX0 = (hasMask && mf.bpp == 1 && !mskSampled && !mskLinear) ? B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, msk_x0))) : nullptr;

    // 16.16 fixed-point horizontal stepping (direct induction from idx, no loop-carried slot!).
    const bool useSrcFp = hasSrc && (srcSampled || srcLinear);
    const bool useMskFp = hasMask && (mskSampled || mskLinear);
    ::Inst *sU0 = nullptr, *sDu = nullptr, *sLoFp = nullptr, *sHiFp = nullptr, *sHiMax = nullptr;
    if (useSrcFp) {
        sU0 = B.loadRaw(sizeof(int64_t), B.ptrAdd(argsPtr, offsetof(SpanArgs, s_u0)), true);
        sDu = B.loadRaw(sizeof(int64_t), B.ptrAdd(argsPtr, offsetof(SpanArgs, s_du)), true);
        ::Inst* sLo = B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, s_lo)), true);
        sHiMax = B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, s_hi)), true);
        sLoFp = B.op2(::Op::Shl, sLo, B.c(16));
        sHiFp = B.op2(::Op::Shl, B.op2(::Op::Sub, sHiMax, B.c(1)), B.c(16));
    }
    ::Inst *mU0 = nullptr, *mDu = nullptr, *mLoFp = nullptr, *mHiFp = nullptr, *mHiMax = nullptr;
    if (useMskFp) {
        mU0 = B.loadRaw(sizeof(int64_t), B.ptrAdd(argsPtr, offsetof(SpanArgs, m_u0)), true);
        mDu = B.loadRaw(sizeof(int64_t), B.ptrAdd(argsPtr, offsetof(SpanArgs, m_du)), true);
        ::Inst* mLo = B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, m_lo)), true);
        mHiMax = B.loadRaw(4, B.ptrAdd(argsPtr, offsetof(SpanArgs, m_hi)), true);
        mLoFp = B.op2(::Op::Shl, mLo, B.c(16));
        mHiFp = B.op2(::Op::Shl, B.op2(::Op::Sub, mHiMax, B.c(1)), B.c(16));
    }

    const RGBA col = unpack_argb8888(B, colWord);
    const RGBA bg = textBg ? unpack_argb8888(B, bgWord) : RGBA{};

    ::Inst* solidPacked = nullptr;
    if (!hasSrc && !hasMask && !textBg && !needsDst) {
        solidPacked = (op == CompOp::kClear) ? B.c(0) : pack_px(B, col, df);
    }

    ::Inst* iSlot = B.slot(sizeof(size_t), sizeof(size_t));
    B.storeRaw(sizeof(size_t), iSlot, B.c(0));

    // Explicit 4-pixel IT_V32 SIMD fast path for 1:1 premultiplied ARGB8888 Over ARGB8888/XRGB8888.
    const bool simdOver4 = (T.features & FT_VEC) && T.vec.width(IT_V32) == 16 && !T.bigEndian &&
                           op == CompOp::kOver && hasSrc && !hasMask && !modColor && !straightSrc &&
                           !srcSampled && !srcLinear && !textBg &&
                           (dst_fmt == Fmt2d::kArgb8888 || dst_fmt == Fmt2d::kXrgb8888) &&
                           src_fmt == Fmt2d::kArgb8888;
    // Explicit 4-pixel IT_V32 SIMD fast path for 1:1 A8 glyph/mask Over ARGB8888/XRGB8888 with 4-byte zero-skip.
    const bool simdText4 = (T.features & FT_VEC) && T.vec.width(IT_V32) == 16 && !T.bigEndian &&
                           op == CompOp::kOver && !hasSrc && hasMask && !mskSampled && !mskLinear && !textBg &&
                           mask_fmt == Fmt2d::kA8 &&
                           (dst_fmt == Fmt2d::kArgb8888 || dst_fmt == Fmt2d::kXrgb8888);
    // Explicit 4-pixel IT_V32 SIMD fast path for in-bounds 1-pass bilinear ARGB8888/XRGB8888 -> ARGB8888/XRGB8888.
    const bool simdBilin4 = (T.features & FT_VEC) && T.vec.width(IT_V32) == 16 && !T.bigEndian &&
                            op == CompOp::kSrc && hasSrc && srcLinear && srcInBounds && !hasMask && !modColor &&
                            !straightSrc && !textBg &&
                            (dst_fmt == Fmt2d::kArgb8888 || dst_fmt == Fmt2d::kXrgb8888) &&
                            (src_fmt == Fmt2d::kArgb8888 || src_fmt == Fmt2d::kXrgb8888);
    if (simdOver4) {
        Block* bVLoop = f->newBlock();
        Block* bVBody = f->newBlock();
        ::Inst* vl = jit_vlen4(B, T.vec.partial);
        auto vsplat = [&](int64_t val) { return B.add(f->newInst(::Op::VSplat, IT_V32, bEntry, IRFunc::zeroLoc, B.c(val))); };
        ::Inst* vFF = vsplat(0xff);
        ::Inst* v128 = vsplat(128);
        B.br(bVLoop);

        B.bb = bVLoop;
        ::Inst* vi = B.loadRaw(sizeof(size_t), iSlot);
        B.condBr(B.op2(::Op::LeU, B.op2(::Op::Add, vi, B.c(4)), nWord), bVBody, bLoop);

        B.bb = bVBody;
        ::Inst* off = B.op2(::Op::Shl, vi, B.c(2));
        ::Inst* dAddr = B.op2(::Op::Add, dstRow, off);
        ::Inst* sAddr = B.op2(::Op::Add, src0Row, off);
        ::Inst* vs = f->newInst(::Op::VLoad, IT_V32, bVBody, IRFunc::zeroLoc, sAddr, vl);
        vs->size = 4;
        B.add(vs);
        ::Inst* vd = f->newInst(::Op::VLoad, IT_V32, bVBody, IRFunc::zeroLoc, dAddr, vl);
        vd->size = 4;
        B.add(vd);
        auto vop2 = [&](::Op o, ::Inst* a, ::Inst* b) { return B.add(f->newInst(o, IT_V32, bVBody, IRFunc::zeroLoc, a, b)); };
        ::Inst* sa = vop2(::Op::ShrL, vs, B.c(24));
        ::Inst* invA = vop2(::Op::Sub, vFF, sa);
        ::Inst* vOut = nullptr;
        const int nch = dst_fmt == Fmt2d::kArgb8888 ? 4 : 3;
        for (int c = 0; c < nch; ++c) {
            const int sh = c * 8;
            ::Inst* sc = sh ? vop2(::Op::And, vop2(::Op::ShrL, vs, B.c(sh)), vFF) : vop2(::Op::And, vs, vFF);
            ::Inst* dc = sh ? vop2(::Op::And, vop2(::Op::ShrL, vd, B.c(sh)), vFF) : vop2(::Op::And, vd, vFF);
            ::Inst* t = vop2(::Op::Add, vop2(::Op::Mul, dc, invA), v128);
            ::Inst* scaled = vop2(::Op::ShrL, vop2(::Op::Add, t, vop2(::Op::ShrL, t, B.c(8))), B.c(8));
            ::Inst* sum = vop2(::Op::Add, sc, scaled);
            ::Inst* over = vop2(::Op::LtS, vFF, sum);
            ::Inst* clamped = B.add(f->newInst(::Op::Select, IT_V32, bVBody, IRFunc::zeroLoc, over, vFF, sum));
            ::Inst* placed = sh ? vop2(::Op::Shl, clamped, B.c(sh)) : clamped;
            vOut = c == 0 ? placed : vop2(::Op::Or, vOut, placed);
        }
        ::Inst* vst = f->newInst(::Op::VStore, IT_VOID, bVBody, IRFunc::zeroLoc, dAddr, vOut, vl);
        vst->size = 4;
        B.add(vst);
        B.storeRaw(sizeof(size_t), iSlot, B.op2(::Op::Add, vi, B.c(4)));
        B.br(bVLoop);
    } else if (simdText4) {
        Block* bTLoop = f->newBlock();
        Block* bTCheck = f->newBlock();
        Block* bTSparse = f->newBlock();
        Block* bTBlend = f->newBlock();
        Block* bTNext = f->newBlock();
        ::Inst* vl = jit_vlen4(B, T.vec.partial);
        auto vsplat = [&](::Inst* sc) { return B.add(f->newInst(::Op::VSplat, IT_V32, bEntry, IRFunc::zeroLoc, sc)); };
        ::Inst* vFF = vsplat(B.c(0xff));
        ::Inst* v128 = vsplat(B.c(128));
        ::Inst* vCol[4] = {vsplat(col.b), vsplat(col.g), vsplat(col.r), vsplat(col.a)};
        ::Inst* mScratch = B.slot(16, 16);
        B.br(bTLoop);

        B.bb = bTLoop;
        ::Inst* vi = B.loadRaw(sizeof(size_t), iSlot);
        B.condBr(B.op2(::Op::LeU, B.op2(::Op::Add, vi, B.c(4)), nWord), bTCheck, bLoop);

        B.bb = bTCheck;
        ::Inst* m4 = B.loadRaw(4, B.op2(::Op::Add, msk0Row, vi));
        Block* bTNonZero = f->newBlock();
        B.condBr(B.op2(::Op::Ne, m4, B.c(0)), bTNonZero, bTNext);

        // SWAR zero-byte test: ((m4 - 0x01010101) & ~m4 & 0x80808080) == 0 -> all 4 bytes non-zero (dense glyph interior)
        B.bb = bTNonZero;
        ::Inst* hasZero = B.op2(::Op::And,
                                B.op2(::Op::And, B.op2(::Op::Sub, m4, B.c(0x01010101)), B.op1(::Op::Not, m4)),
                                B.c(static_cast<i64>(0x80808080u)));
        B.condBr(B.op2(::Op::Eq, hasZero, B.c(0)), bTBlend, bTSparse);

        // Sparse edge: only blend the non-zero bytes of the 4-byte chunk.
        B.bb = bTSparse;
        for (int k = 0; k < 4; ++k) {
            Block* bDo = f->newBlock();
            Block* bSk = f->newBlock();
            ::Inst* ma = k ? B.op2(::Op::And, B.op2(::Op::ShrL, m4, B.c(k * 8)), B.c(0xff))
                           : B.op2(::Op::And, m4, B.c(0xff));
            B.condBr(B.op2(::Op::Ne, ma, B.c(0)), bDo, bSk);
            B.bb = bDo;
            ::Inst* idxK = k ? B.op2(::Op::Add, vi, B.c(k)) : vi;
            RGBA s = {B.mul255(col.r, ma), B.mul255(col.g, ma), B.mul255(col.b, ma), B.mul255(col.a, ma)};
            RGBA dv = unpack_px(B, B.loadPixel(dstRow, idxK, df), df);
            ::Inst* inv = B.op2(::Op::Sub, B.c(255), s.a);
            RGBA out = {
                blend_chan(B, s.r, Factor::kOne, B.c(255), dv.r, Factor::kInvAlpha, inv),
                blend_chan(B, s.g, Factor::kOne, B.c(255), dv.g, Factor::kInvAlpha, inv),
                blend_chan(B, s.b, Factor::kOne, B.c(255), dv.b, Factor::kInvAlpha, inv),
                dst_fmt == Fmt2d::kArgb8888 ? blend_chan(B, s.a, Factor::kOne, B.c(255), dv.a, Factor::kInvAlpha, inv) : B.c(255),
            };
            B.storePixel(dstRow, idxK, pack_px(B, out, df), df);
            B.br(bSk);
            B.bb = bSk;
        }
        B.br(bTNext);

        B.bb = bTBlend;
        B.storeRaw(4, mScratch, B.op2(::Op::And, m4, B.c(0xff)));
        B.storeRaw(4, B.ptrAdd(mScratch, 4), B.op2(::Op::And, B.op2(::Op::ShrL, m4, B.c(8)), B.c(0xff)));
        B.storeRaw(4, B.ptrAdd(mScratch, 8), B.op2(::Op::And, B.op2(::Op::ShrL, m4, B.c(16)), B.c(0xff)));
        B.storeRaw(4, B.ptrAdd(mScratch, 12), B.op2(::Op::ShrL, m4, B.c(24)));
        ::Inst* vMa = f->newInst(::Op::VLoad, IT_V32, bTBlend, IRFunc::zeroLoc, mScratch, vl);
        vMa->size = 4;
        B.add(vMa);
        ::Inst* dAddr = B.op2(::Op::Add, dstRow, B.op2(::Op::Shl, vi, B.c(2)));
        ::Inst* vd = f->newInst(::Op::VLoad, IT_V32, bTBlend, IRFunc::zeroLoc, dAddr, vl);
        vd->size = 4;
        B.add(vd);
        auto vop2 = [&](::Op o, ::Inst* a, ::Inst* b) { return B.add(f->newInst(o, IT_V32, bTBlend, IRFunc::zeroLoc, a, b)); };
        auto vmul255 = [&](::Inst* a, ::Inst* b) {
            ::Inst* t = vop2(::Op::Add, vop2(::Op::Mul, a, b), v128);
            return vop2(::Op::ShrL, vop2(::Op::Add, t, vop2(::Op::ShrL, t, B.c(8))), B.c(8));
        };
        ::Inst* sa = vmul255(vCol[3], vMa);
        ::Inst* invA = vop2(::Op::Sub, vFF, sa);
        ::Inst* vOut = nullptr;
        const int nch = dst_fmt == Fmt2d::kArgb8888 ? 4 : 3;
        for (int c = 0; c < nch; ++c) {
            const int sh = c * 8;
            ::Inst* sc = vmul255(vCol[c], vMa);
            ::Inst* dc = sh ? vop2(::Op::And, vop2(::Op::ShrL, vd, B.c(sh)), vFF) : vop2(::Op::And, vd, vFF);
            ::Inst* sum = vop2(::Op::Add, sc, vmul255(dc, invA));
            ::Inst* over = vop2(::Op::LtS, vFF, sum);
            ::Inst* clamped = B.add(f->newInst(::Op::Select, IT_V32, bTBlend, IRFunc::zeroLoc, over, vFF, sum));
            ::Inst* placed = sh ? vop2(::Op::Shl, clamped, B.c(sh)) : clamped;
            vOut = c == 0 ? placed : vop2(::Op::Or, vOut, placed);
        }
        ::Inst* vst = f->newInst(::Op::VStore, IT_VOID, bTBlend, IRFunc::zeroLoc, dAddr, vOut, vl);
        vst->size = 4;
        B.add(vst);
        B.br(bTNext);

        B.bb = bTNext;
        B.storeRaw(sizeof(size_t), iSlot, B.op2(::Op::Add, vi, B.c(4)));
        B.br(bTLoop);
    } else if (simdBilin4) {
        Block* bBLoop = f->newBlock();
        Block* bBBody = f->newBlock();
        ::Inst* vl = jit_vlen4(B, T.vec.partial);
        auto vsplat = [&](::Inst* sc) { return B.add(f->newInst(::Op::VSplat, IT_V32, bEntry, IRFunc::zeroLoc, sc)); };
        ::Inst* vFF = vsplat(B.c(0xff));
        ::Inst* v256 = vsplat(B.c(256));
        ::Inst* vHalf = vsplat(B.c(0x8000));
        ::Inst* vyf = vsplat(syF);
        ::Inst* viyf = vsplat(B.op2(::Op::Sub, B.c(256), syF));
        ::Inst* p0Slot = B.slot(16, 16);
        ::Inst* p1Slot = B.slot(16, 16);
        ::Inst* p2Slot = B.slot(16, 16);
        ::Inst* p3Slot = B.slot(16, 16);
        ::Inst* xfSlot = B.slot(16, 16);
        B.br(bBLoop);

        B.bb = bBLoop;
        ::Inst* vi = B.loadRaw(sizeof(size_t), iSlot);
        B.condBr(B.op2(::Op::LeU, B.op2(::Op::Add, vi, B.c(4)), nWord), bBBody, bLoop);

        B.bb = bBBody;
        ::Inst* uk = B.op2(::Op::Add, sU0, B.op2(::Op::Mul, vi, sDu));
        for (int k = 0; k < 4; ++k) {
            if (k) uk = B.op2(::Op::Add, uk, sDu);
            ::Inst* qk = B.op2(::Op::ShrA, B.op2(::Op::Add, uk, B.c(0x80)), B.c(8));
            ::Inst* ik = B.op2(::Op::ShrA, qk, B.c(8));
            ::Inst* off = B.op2(::Op::Shl, ik, B.c(2));
            ::Inst* xfk = B.op2(::Op::And, qk, B.c(0xff));
            // Single 64-bit load fetches adjacent (p0, p1) from row0 and (p2, p3) from row1.
            ::Inst* pair0 = B.loadRaw(8, B.op2(::Op::Add, src0Row, off));
            ::Inst* pair1 = B.loadRaw(8, B.op2(::Op::Add, src1Row, off));
            B.storeRaw(4, B.ptrAdd(p0Slot, k * 4), pair0);
            B.storeRaw(4, B.ptrAdd(p1Slot, k * 4), B.op2(::Op::ShrL, pair0, B.c(32)));
            B.storeRaw(4, B.ptrAdd(p2Slot, k * 4), pair1);
            B.storeRaw(4, B.ptrAdd(p3Slot, k * 4), B.op2(::Op::ShrL, pair1, B.c(32)));
            B.storeRaw(4, B.ptrAdd(xfSlot, k * 4), xfk);
        }
        auto vld = [&](::Inst* addr) {
            ::Inst* ld = f->newInst(::Op::VLoad, IT_V32, bBBody, IRFunc::zeroLoc, addr, vl);
            ld->size = 4;
            return B.add(ld);
        };
        auto vop2 = [&](::Op o, ::Inst* a, ::Inst* b) { return B.add(f->newInst(o, IT_V32, bBBody, IRFunc::zeroLoc, a, b)); };
        ::Inst* vp0 = vld(p0Slot);
        ::Inst* vp1 = vld(p1Slot);
        ::Inst* vp2 = vld(p2Slot);
        ::Inst* vp3 = vld(p3Slot);
        ::Inst* vxf = vld(xfSlot);
        ::Inst* vixf = vop2(::Op::Sub, v256, vxf);
        ::Inst* vw0 = vop2(::Op::Mul, vixf, viyf);
        ::Inst* vw1 = vop2(::Op::Mul, vxf, viyf);
        ::Inst* vw2 = vop2(::Op::Mul, vixf, vyf);
        ::Inst* vw3 = vop2(::Op::Mul, vxf, vyf);
        ::Inst* vOut = nullptr;
        const bool srcHasA = src_fmt == Fmt2d::kArgb8888;
        const int nch = (dst_fmt == Fmt2d::kArgb8888 && srcHasA) ? 4 : 3;
        for (int c = 0; c < nch; ++c) {
            const int sh = c * 8;
            auto ch = [&](::Inst* v) { return sh ? vop2(::Op::And, vop2(::Op::ShrL, v, B.c(sh)), vFF) : vop2(::Op::And, v, vFF); };
            ::Inst* acc = vHalf;
            acc = vop2(::Op::Add, acc, vop2(::Op::Mul, ch(vp0), vw0));
            acc = vop2(::Op::Add, acc, vop2(::Op::Mul, ch(vp1), vw1));
            acc = vop2(::Op::Add, acc, vop2(::Op::Mul, ch(vp2), vw2));
            acc = vop2(::Op::Add, acc, vop2(::Op::Mul, ch(vp3), vw3));
            ::Inst* res = vop2(::Op::ShrL, acc, B.c(16));
            ::Inst* placed = sh ? vop2(::Op::Shl, res, B.c(sh)) : res;
            vOut = c == 0 ? placed : vop2(::Op::Or, vOut, placed);
        }
        if (dst_fmt == Fmt2d::kArgb8888 && !srcHasA)
            vOut = vop2(::Op::Or, vOut, vsplat(B.c(static_cast<i64>(0xff000000u))));
        ::Inst* dAddr = B.op2(::Op::Add, dstRow, B.op2(::Op::Shl, vi, B.c(2)));
        ::Inst* vst = f->newInst(::Op::VStore, IT_VOID, bBBody, IRFunc::zeroLoc, dAddr, vOut, vl);
        vst->size = 4;
        B.add(vst);
        B.storeRaw(sizeof(size_t), iSlot, B.op2(::Op::Add, vi, B.c(4)));
        B.br(bBLoop);
    } else {
        B.br(bLoop);
    }

    B.bb = bLoop;
    ::Inst* idx = B.loadRaw(sizeof(size_t), iSlot);
    B.condBr(B.op2(::Op::LtU, idx, nWord), bBody, bExit);

    B.bb = bBody;
    if (solidPacked) {
        B.storePixel(dstRow, idx, solidPacked, df);
    } else {
        RGBA s = col;
        if (hasSrc) {
            if (useSrcFp) {
                ::Inst* uFp = B.op2(::Op::Add, sU0, B.op2(::Op::Mul, idx, sDu));
                ::Inst *i0 = nullptr, *i1 = nullptr, *xf = nullptr;
                B.fixedTap(uFp, sLoFp, sHiFp, sHiMax, srcLinear, srcInBounds, i0, i1, xf);
                if (srcLinear) s = read_bilinear_fp(B, src0Row, src1Row, i0, i1, xf, syF, sf);
                else s = unpack_px(B, B.loadPixel(src0Row, i0, sf), sf);
            } else {
                ::Inst* xi = srcX0 ? B.op2(::Op::Add, srcX0, idx) : idx;
                s = unpack_px(B, B.loadPixel(src0Row, xi, sf), sf);
            }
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
        Block* bNext = nullptr;
        if (hasMask) {
            ::Inst* ma = nullptr;
            if (useMskFp) {
                ::Inst* uFp = B.op2(::Op::Add, mU0, B.op2(::Op::Mul, idx, mDu));
                ::Inst *i0 = nullptr, *i1 = nullptr, *xf = nullptr;
                B.fixedTap(uFp, mLoFp, mHiFp, mHiMax, mskLinear, mskInBounds, i0, i1, xf);
                if (mskLinear) ma = read_bilinear_fp(B, msk0Row, msk1Row, i0, i1, xf, myF, mf).a;
                else ma = unpack_px(B, B.loadPixel(msk0Row, i0, mf), mf).a;
            } else {
                ::Inst* xi = mskX0 ? B.op2(::Op::Add, mskX0, idx) : idx;
                ma = unpack_px(B, B.loadPixel(msk0Row, xi, mf), mf).a;
            }
            // Sparse glyph/mask VRAM fast-path: skip dst read+write when ma == 0 on Over without bg!
            if (!hasSrc && !textBg && op == CompOp::kOver) {
                Block* bDoBlend = f->newBlock();
                bNext = f->newBlock();
                B.condBr(B.op2(::Op::Eq, ma, B.c(0)), bNext, bDoBlend);
                B.bb = bDoBlend;
            }
            s.r = B.mul255(s.r, ma);
            s.g = B.mul255(s.g, ma);
            s.b = B.mul255(s.b, ma);
            s.a = B.mul255(s.a, ma);
        }
        if (textBg) {
            ::Inst* ia = B.op2(::Op::Sub, B.c(255), s.a);
            s.r = blend_chan(B, s.r, Factor::kOne, B.c(255), bg.r, Factor::kInvAlpha, ia);
            s.g = blend_chan(B, s.g, Factor::kOne, B.c(255), bg.g, Factor::kInvAlpha, ia);
            s.b = blend_chan(B, s.b, Factor::kOne, B.c(255), bg.b, Factor::kInvAlpha, ia);
            s.a = blend_chan(B, s.a, Factor::kOne, B.c(255), bg.a, Factor::kInvAlpha, ia);
        }

        RGBA out = s;
        if (needsDst) {
            ::Inst* dpx = B.loadPixel(dstRow, idx, df);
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

        B.storePixel(dstRow, idx, pack_px(B, out, df), df);
        if (bNext) {
            B.br(bNext);
            B.bb = bNext;
        }
    }

    B.storeRaw(sizeof(size_t), iSlot, B.op2(::Op::Add, idx, B.c(1)));
    B.br(bLoop);

    B.bb = bExit;
    B.add(f->newInst(::Op::Ret, IT_VOID, bExit));
    return true;
}

constexpr uint32_t kCacheCap = 128;

struct CacheEntry {
    uint64_t key = 0;
    JitImage img;
    Obj obj;
    SpanFn fn = nullptr;
    bool failed = false;
    std::atomic<bool> ready{false};
};

static std::atomic_flag gCacheLock = ATOMIC_FLAG_INIT;
static CacheEntry gCache[kCacheCap];

static uint64_t make_key(CompOp op, Fmt2d dst_fmt, Fmt2d src_fmt, Fmt2d mask_fmt, uint16_t flags) {
    return (static_cast<uint64_t>(op) << 0) | (static_cast<uint64_t>(dst_fmt) << 8) |
           (static_cast<uint64_t>(src_fmt) << 16) | (static_cast<uint64_t>(mask_fmt) << 24) |
           (static_cast<uint64_t>(flags) << 32) | (1ull << 48);
}

} // namespace

SpanFn lookup_or_compile(CompOp op, Fmt2d dst_fmt, Fmt2d src_fmt, Fmt2d mask_fmt, uint16_t flags) {
    if (op >= CompOp::kCount || op == CompOp::kDst) return nullptr;
    if (!fmt2d_valid(dst_fmt) || fmt2d(dst_fmt).bpp < 8) return nullptr;
    if ((flags & kFlagHasSrc) && !fmt2d_valid(src_fmt)) return nullptr;
    if ((flags & kFlagHasMask) && !fmt2d_valid(mask_fmt)) return nullptr;

    const Fmt2d normSrc = (flags & kFlagHasSrc) ? src_fmt : Fmt2d::kNative;
    const Fmt2d normMsk = (flags & kFlagHasMask) ? mask_fmt : Fmt2d::kNative;
    const uint64_t key = make_key(op, dst_fmt, normSrc, normMsk, flags);

    // Lock-free fast path on cache hit.
    for (uint32_t i = 0; i < kCacheCap; ++i) {
        if (gCache[i].ready.load(std::memory_order_acquire) && gCache[i].key == key)
            return gCache[i].failed ? nullptr : gCache[i].fn;
    }

    while (gCacheLock.test_and_set(std::memory_order_acquire))
        ;
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } guard;

    CacheEntry* freeSlot = nullptr;
    for (uint32_t i = 0; i < kCacheCap; ++i) {
        if (gCache[i].ready.load(std::memory_order_relaxed)) {
            if (gCache[i].key == key) return gCache[i].failed ? nullptr : gCache[i].fn;
        } else if (!freeSlot) {
            freeSlot = &gCache[i];
        }
    }
    if (!freeSlot) return nullptr;

    freeSlot->key = key;
    const char* targetName = hostTarget();
    Target* T = targetName ? targetByName(targetName) : nullptr;
    if (T) enableHostExts(*T, false);
    if (!T) {
        freeSlot->failed = true;
        freeSlot->ready.store(true, std::memory_order_release);
        return nullptr;
    }

    IRModule M;
    M.wordBits = T->wordBits();
    M.cc = T->cc;

    if (!emit_span_ir(M, *T, op, dst_fmt, normSrc, normMsk, flags)) {
        freeSlot->failed = true;
        freeSlot->ready.store(true, std::memory_order_release);
        return nullptr;
    }

    CompileOptions opt;
    opt.optLevel = 2;
    StrBuf err;
    if (!jitCompileIR(M, *T, opt, freeSlot->img, freeSlot->obj, &err)) {
        freeSlot->failed = true;
        freeSlot->ready.store(true, std::memory_order_release);
        return nullptr;
    }

    freeSlot->fn = reinterpret_cast<SpanFn>(freeSlot->img.lookup(freeSlot->obj, "sw2d_span"));
    freeSlot->failed = (freeSlot->fn == nullptr);
    freeSlot->ready.store(true, std::memory_order_release);
    return freeSlot->fn;
}

namespace {
struct RawCacheEntry {
    JitImage img;
    Obj obj;
    void* fn = nullptr;
    bool failed = false;
    std::atomic<bool> ready{false};
};
static RawCacheEntry gFillCache[5];
static RawCacheEntry gCopyCache;
} // namespace

// rivr expands MemCopy and MemSet with VLen even on fixed-width SIMD.
// Share the explicit full-vector loop and scalar tail for those byte rows.
static void emit_row(Builder& B, const Target& T, uint8_t bytes, ::Inst* dstArg, ::Inst* src,
                     ::Inst* pxArg, ::Inst* cntArg) {
    auto* f = B.f;
    const bool useVec = (T.features & FT_VEC) && T.vec.width(IT_V32) == 16;
    if (bytes == 1 && (!useVec || T.vec.partial || !(T.features & FT_MISALIGNED) || T.bigEndian)) {
        B.add(f->newInst(src ? ::Op::MemCopy : ::Op::MemSet, IT_VOID, B.bb, IRFunc::zeroLoc,
                         dstArg, src ? src : pxArg, cntArg));
        B.add(f->newInst(::Op::Ret, IT_VOID, B.bb));
        return;
    }
    const unsigned shift = bytes == 4 ? 2 : bytes == 2 ? 1 : 0;
    auto offset = [&](::Inst* idx) { return shift ? B.op2(::Op::Shl, idx, B.c(shift)) : idx; };
    ::Inst* n = src ? cntArg : B.op2(::Op::And, cntArg, B.c(0xffffffffll));
    ::Inst* iSlot = B.slot(sizeof(size_t), sizeof(size_t));
    B.storeRaw(sizeof(size_t), iSlot, B.c(0));

    Block* bVecLoop = nullptr;
    Block* bScalarLoop = f->newBlock();
    Block* bScalarBody = f->newBlock();
    Block* bExit = f->newBlock();

    if (useVec) {
        ::Inst* px32 = pxArg;
        if (!src && bytes < 4) {
            const auto mask = bytes == 1 ? 0xff : 0xffff;
            const auto repeat = bytes == 1 ? 0x01010101 : 0x00010001;
            px32 = B.op2(::Op::Mul, B.op2(::Op::And, pxArg, B.c(mask)), B.c(repeat));
        }
        const uint32_t perVec = 16 / bytes;
        bVecLoop = f->newBlock();
        Block* bVecBody = f->newBlock();
        B.br(bVecLoop);

        B.bb = bVecLoop;
        ::Inst* idx = B.loadRaw(sizeof(size_t), iSlot);
        ::Inst* rem = B.op2(::Op::Sub, n, idx);
        B.condBr(B.op2(::Op::LeU, B.c(perVec), rem), bVecBody, bScalarLoop);

        B.bb = bVecBody;
        ::Inst* vl = jit_vlen4(B, T.vec.partial);
        ::Inst* off = offset(idx);
        ::Inst* vpx;
        if (src) {
            vpx = f->newInst(::Op::VLoad, IT_V32, bVecBody, IRFunc::zeroLoc, B.op2(::Op::Add, src, off), vl);
            vpx->size = 4;
            B.add(vpx);
        } else {
            vpx = B.add(f->newInst(::Op::VSplat, IT_V32, bVecBody, IRFunc::zeroLoc, px32));
        }
        ::Inst* vst = f->newInst(::Op::VStore, IT_VOID, bVecBody, IRFunc::zeroLoc, B.op2(::Op::Add, dstArg, off), vpx, vl);
        vst->size = 4;
        B.add(vst);
        B.storeRaw(sizeof(size_t), iSlot, B.op2(::Op::Add, idx, B.c(perVec)));
        B.br(bVecLoop);
    } else {
        B.br(bScalarLoop);
    }

    B.bb = bScalarLoop;
    ::Inst* idxS = B.loadRaw(sizeof(size_t), iSlot);
    B.condBr(B.op2(::Op::LtU, idxS, n), bScalarBody, bExit);

    B.bb = bScalarBody;
    ::Inst* offS = offset(idxS);
    ::Inst* px = src ? B.loadRaw(1, B.op2(::Op::Add, src, offS)) : pxArg;
    B.storeRaw(bytes, B.op2(::Op::Add, dstArg, offS), px);
    B.storeRaw(sizeof(size_t), iSlot, B.op2(::Op::Add, idxS, B.c(1)));
    B.br(bScalarLoop);

    B.bb = bExit;
    B.add(f->newInst(::Op::Ret, IT_VOID, bExit));
}

FillRowFn lookup_fill(uint8_t bytes) {
    if (bytes != 1 && bytes != 2 && bytes != 4) return nullptr;
    RawCacheEntry& e = gFillCache[bytes];
    if (e.ready.load(std::memory_order_acquire)) return e.failed ? nullptr : reinterpret_cast<FillRowFn>(e.fn);
    while (gCacheLock.test_and_set(std::memory_order_acquire))
        ;
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } guard;

    if (e.ready.load(std::memory_order_relaxed)) return e.failed ? nullptr : reinterpret_cast<FillRowFn>(e.fn);

    const char* targetName = hostTarget();
    Target* T = targetName ? targetByName(targetName) : nullptr;
    if (T) enableHostExts(*T, false);
    if (!T || T->bigEndian) {
        e.failed = true;
        e.ready.store(true, std::memory_order_release);
        return nullptr;
    }

    IRModule M;
    M.wordBits = T->wordBits();
    M.cc = T->cc;
    IRFunc* f = M.A.make<IRFunc>();
    f->name = strtab.intern("sw2d_fill_row");
    f->index = M.funcs.n;
    f->retTy = IT_VOID;
    f->retVal = false;
    f->exported = true;
    for (int i = 0; i < 3; ++i) f->paramTy.push(IT_W);
    f->nparams = 3;
    M.funcs.push(f);

    Block* bEntry = f->newBlock();
    Builder B{f, bEntry, false};
    ::Inst* dstArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    dstArg->imm = 0;
    ::Inst* pxArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    pxArg->imm = 1;
    ::Inst* cntArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    cntArg->imm = 2;

    emit_row(B, *T, bytes, dstArg, nullptr, pxArg, cntArg);

    CompileOptions opt;
    opt.optLevel = 2;
    StrBuf err;
    if (!jitCompileIR(M, *T, opt, e.img, e.obj, &err)) {
        e.failed = true;
        e.ready.store(true, std::memory_order_release);
        return nullptr;
    }
    e.fn = e.img.lookup(e.obj, "sw2d_fill_row");
    e.failed = (e.fn == nullptr);
    e.ready.store(true, std::memory_order_release);
    return reinterpret_cast<FillRowFn>(e.fn);
}

CopyRowFn lookup_copy() {
    if (gCopyCache.ready.load(std::memory_order_acquire))
        return gCopyCache.failed ? nullptr : reinterpret_cast<CopyRowFn>(gCopyCache.fn);
    while (gCacheLock.test_and_set(std::memory_order_acquire))
        ;
    struct Unlock {
        ~Unlock() { gCacheLock.clear(std::memory_order_release); }
    } guard;

    if (gCopyCache.ready.load(std::memory_order_relaxed))
        return gCopyCache.failed ? nullptr : reinterpret_cast<CopyRowFn>(gCopyCache.fn);

    const char* targetName = hostTarget();
    Target* T = targetName ? targetByName(targetName) : nullptr;
    if (T) enableHostExts(*T, false);
    if (!T) {
        gCopyCache.failed = true;
        gCopyCache.ready.store(true, std::memory_order_release);
        return nullptr;
    }

    IRModule M;
    M.wordBits = T->wordBits();
    M.cc = T->cc;
    IRFunc* f = M.A.make<IRFunc>();
    f->name = strtab.intern("sw2d_copy_row");
    f->index = M.funcs.n;
    f->retTy = IT_VOID;
    f->retVal = false;
    f->exported = true;
    for (int i = 0; i < 3; ++i) f->paramTy.push(IT_W);
    f->nparams = 3;
    M.funcs.push(f);

    Block* bEntry = f->newBlock();
    Builder B{f, bEntry, false};
    ::Inst* dstArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    dstArg->imm = 0;
    ::Inst* srcArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    srcArg->imm = 1;
    ::Inst* lenArg = B.add(f->newInst(::Op::Arg, IT_W, bEntry));
    lenArg->imm = 2;
    emit_row(B, *T, 1, dstArg, srcArg, nullptr, lenArg);

    CompileOptions opt;
    opt.optLevel = 2;
    StrBuf err;
    if (!jitCompileIR(M, *T, opt, gCopyCache.img, gCopyCache.obj, &err)) {
        gCopyCache.failed = true;
        gCopyCache.ready.store(true, std::memory_order_release);
        return nullptr;
    }
    gCopyCache.fn = gCopyCache.img.lookup(gCopyCache.obj, "sw2d_copy_row");
    gCopyCache.failed = (gCopyCache.fn == nullptr);
    gCopyCache.ready.store(true, std::memory_order_release);
    return reinterpret_cast<CopyRowFn>(gCopyCache.fn);
}

} // namespace gpu::sw2d::jit
