// vrtl: flags of translated code, from the operation that set them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "jit_lower.h"

namespace vrtl {

// The carry as 0 or 1
Value Lowering::carry() {
    const Flags& f = _env.flags;
    switch (f.op) {
    case FlagOp::kAdd: return f.c ? _b.op(::Op::Or, is(::Op::LtU, f.r, f.a), _b.op(::Op::And, f.c, is(::Op::Eq, f.r, f.a))) : is(::Op::LtU, f.r, f.a);
    case FlagOp::kSub: return f.c ? _b.op(::Op::Or, is(::Op::LtU, f.a, f.b), _b.op(::Op::And, f.c, is(::Op::Eq, f.a, f.b))) : is(::Op::LtU, f.a, f.b);
    case FlagOp::kLogic: return _b.c(0);
    case FlagOp::kInc:
    case FlagOp::kDec: return f.b;
    case FlagOp::kProduct: return f.a;
    default: break;
    }
    constexpr uint32_t kBelow = 2;
    sync_flags();
    const Value r = _b.call(_calls.condition, {_state, _b.c(kBelow)}, true);
    _b.store(4, _flag_slot[0], _b.c(0));
    return r;
}

// As 0 or 1, or nullptr if that takes a call
Value Lowering::overflow() {
    const Flags& f = _env.flags;
    const uint32_t sign = f.size ? 1u << (f.size * 8u - 1u) : 0;
    auto differ = [&](Value a, Value b) { return _b.op(::Op::Xor, a, b); };
    switch (f.op) {
    case FlagOp::kAdd: return top(_b.op(::Op::And, differ(f.a, f.r), differ(f.b, f.r)), f.size);
    case FlagOp::kSub: return top(_b.op(::Op::And, differ(f.a, f.b), differ(f.a, f.r)), f.size);
    case FlagOp::kLogic: return _b.c(0);
    case FlagOp::kInc: return is(::Op::Eq, f.r, _b.c(sign));
    case FlagOp::kDec: return is(::Op::Eq, f.r, _b.c(sign - 1u));
    case FlagOp::kProduct: return f.a;
    default: return nullptr;
    }
}

// The condition cc of Jcc, SETcc and CMOVcc as 0 or 1
Value Lowering::condition(uint32_t cc) {
    const Flags& f = _env.flags;
    if (cc & 1u) return _b.flip(condition(cc & 14u));
    const bool compare = f.op == FlagOp::kSub && !f.c;
    auto zero = [&] { return f.op == FlagOp::kProduct ? _b.c(0) : compare ? is(::Op::Eq, f.a, f.b) : is(::Op::Eq, f.r, _b.c(0)); };
    auto sign = [&] { return f.op == FlagOp::kProduct ? _b.c(0) : top(f.r, f.size); };
    if (f.op != FlagOp::kNone) {
        Value less = nullptr;
        switch (cc) {
        case 0x0:
            if (const Value o = overflow()) return o;
            break;
        case 0x2: return carry();
        case 0x4: return zero();
        case 0x6: return compare ? is(::Op::LeU, f.a, f.b) : _b.op(::Op::Or, carry(), zero());
        case 0x8: return sign();
        case 0xC:
        case 0xE:
            if (compare) return is(cc == 0xC ? ::Op::LtS : ::Op::LeS, _b.sext(f.a, f.size), _b.sext(f.b, f.size));
            if (const Value o = overflow()) less = _b.op(::Op::Xor, sign(), o);
            if (less) return cc == 0xC ? less : _b.op(::Op::Or, less, zero());
            break;
        default: break;
        }
    }
    sync_flags();
    const Value r = _b.call(_calls.condition, {_state, _b.c(cc)}, true);
    _b.store(4, _flag_slot[0], _b.c(0));
    return r;
}

} // namespace vrtl
