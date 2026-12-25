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
    case FlagOp::kShl: return _b.op(::Op::And, _b.op(::Op::ShrL, f.a, _b.op(::Op::Sub, _b.c(f.size * 8u), f.b)), _b.c(1));
    case FlagOp::kShr:
    case FlagOp::kSar: return _b.op(::Op::And, _b.op(::Op::ShrL, f.a, _b.op(::Op::Sub, f.b, _b.c(1))), _b.c(1));
    case FlagOp::kProduct: return f.a;
    default: break;
    }
    constexpr uint32_t kBelow = 2;
    constexpr uint32_t kAdd32 = static_cast<uint32_t>(FlagOp::kAdd) | (4u << 8);
    flush_flags();
    Block *const settled = _b.block(), *const not_settled = _b.block(), *const is_incdec = _b.block(), *const chk_logic = _b.block(),
          *const is_logic = _b.block(), *const chk_sub = _b.block(), *const is_sub = _b.block(), *const chk_add = _b.block(), *const is_add = _b.block(),
          *const slow = _b.block(), *const join = _b.block();
    const Value pending = _b.load(4, _flag_slot[0]);
    const Value op = _b.op(::Op::And, pending, _b.c(0xFFu));
    _b.br(is(::Op::Eq, op, _b.c(0)), settled, not_settled, RirBuilder::kLikely);
    _b.bb = settled;
    const Value fast = _b.op(::Op::And, kept(4, offsetof(JitState, g) + offsetof(abi::x86::VmRegs, rflags)), _b.c(1));
    _b.br(join);
    _b.bb = not_settled;
    const Value is_step = _b.op(::Op::Or, is(::Op::Eq, op, _b.c(static_cast<uint32_t>(FlagOp::kInc))), is(::Op::Eq, op, _b.c(static_cast<uint32_t>(FlagOp::kDec))));
    _b.br(is_step, is_incdec, chk_logic, RirBuilder::kLikely);
    _b.bb = is_incdec;
    const Value kept_cf = _b.load(4, _flag_slot[2]);
    _b.br(join);
    _b.bb = chk_logic;
    _b.br(is(::Op::Eq, op, _b.c(static_cast<uint32_t>(FlagOp::kLogic))), is_logic, chk_sub, RirBuilder::kLikely);
    _b.bb = is_logic;
    const Value zero_cf = _b.c(0);
    _b.br(join);
    _b.bb = chk_sub;
    const Value sub_noc = _b.op(::Op::And, is(::Op::Eq, op, _b.c(static_cast<uint32_t>(FlagOp::kSub))), is(::Op::Eq, _b.load(4, _flag_slot[3]), _b.c(0)));
    _b.br(sub_noc, is_sub, chk_add, RirBuilder::kLikely);
    _b.bb = is_sub;
    const Value sub_cf = is(::Op::LtU, _b.load(4, _flag_slot[1]), _b.load(4, _flag_slot[2]));
    _b.br(join);
    _b.bb = chk_add;
    const Value add_noc = _b.op(::Op::And, is(::Op::Eq, pending, _b.c(kAdd32)), is(::Op::Eq, _b.load(4, _flag_slot[3]), _b.c(0)));
    _b.br(add_noc, is_add, slow, RirBuilder::kLikely);
    _b.bb = is_add;
    const Value aa = _b.load(4, _flag_slot[1]), ab = _b.load(4, _flag_slot[2]);
    const Value add_cf = is(::Op::LtU, _b.sum(aa, ab), aa);
    _b.br(join);
    _b.bb = slow;
    sync_flags();
    const Value called = _b.call(_calls.condition, {_state, _b.c(kBelow)}, true);
    _b.store(4, _flag_slot[0], _b.c(0));
    _b.br(join);
    _b.bb = join;
    const Value v = _b.f->newInst(::Op::Phi, IT_W, join);
    addArg(v, fast), addArg(v, kept_cf), addArg(v, zero_cf), addArg(v, sub_cf), addArg(v, add_cf), addArg(v, called);
    return _b.add(v);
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
    case FlagOp::kShl: return _b.op(::Op::Xor, top(f.r, f.size), carry());
    case FlagOp::kShr: return top(f.a, f.size);
    case FlagOp::kSar: return _b.c(0);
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
    flush_flags();
    Block *const settled = _b.block(), *const not_settled = _b.block(), *const slow = _b.block(), *const join = _b.block();
    const Value pending = _b.load(4, _flag_slot[0]);
    _b.br(is(::Op::Eq, pending, _b.c(0)), settled, not_settled, RirBuilder::kLikely);
    _b.bb = settled;
    const Value rf = kept(4, offsetof(JitState, g) + offsetof(abi::x86::VmRegs, rflags));
    auto bit = [&](uint32_t shift) { return _b.op(::Op::And, shift ? _b.op(::Op::ShrL, rf, _b.c(shift)) : rf, _b.c(1)); };
    Value fast = nullptr;
    switch (cc) {
    case 0x0: fast = bit(11); break; // OF
    case 0x2: fast = bit(0); break;  // CF
    case 0x4: fast = bit(6); break;  // ZF
    case 0x6: fast = is(::Op::Ne, _b.op(::Op::And, rf, _b.c(0x41u)), _b.c(0)); break; // CF | ZF
    case 0x8: fast = bit(7); break;  // SF
    case 0xA: fast = bit(2); break;  // PF
    case 0xC: fast = _b.op(::Op::Xor, bit(7), bit(11)); break; // SF != OF
    default: fast = _b.op(::Op::Or, _b.op(::Op::Xor, bit(7), bit(11)), bit(6)); break; // (SF != OF) | ZF
    }
    Value phi_vals[6]{};
    uint32_t nphi = 0;
    auto join_val = [&](Value x) {
        phi_vals[nphi++] = x;
        _b.br(join);
    };
    join_val(fast);
    _b.bb = not_settled;
    const Value fop = _b.op(::Op::And, pending, _b.c(0xFFu));
    constexpr uint32_t kLogic32 = static_cast<uint32_t>(FlagOp::kLogic) | (4u << 8);
    constexpr uint32_t kSub32 = static_cast<uint32_t>(FlagOp::kSub) | (4u << 8);
    constexpr uint32_t kAdd32 = static_cast<uint32_t>(FlagOp::kAdd) | (4u << 8);
    constexpr uint32_t kInc32 = static_cast<uint32_t>(FlagOp::kInc) | (4u << 8);
    constexpr uint32_t kDec32 = static_cast<uint32_t>(FlagOp::kDec) | (4u << 8);
    if (cc == 0x4) {
        Block *const is_logic = _b.block(), *const chk_sub = _b.block(), *const is_sub = _b.block(), *const chk_dec = _b.block(), *const is_dec = _b.block(),
              *const chk_add = _b.block(), *const is_add = _b.block();
        _b.br(is(::Op::Eq, fop, _b.c(static_cast<uint32_t>(FlagOp::kLogic))), is_logic, chk_sub, RirBuilder::kLikely);
        _b.bb = is_logic;
        join_val(is(::Op::Eq, _b.load(4, _flag_slot[1]), _b.c(0)));
        _b.bb = chk_sub;
        const Value sub_noc = _b.op(::Op::And, is(::Op::Eq, fop, _b.c(static_cast<uint32_t>(FlagOp::kSub))), is(::Op::Eq, _b.load(4, _flag_slot[3]), _b.c(0)));
        _b.br(sub_noc, is_sub, chk_dec, RirBuilder::kLikely);
        _b.bb = is_sub;
        join_val(is(::Op::Eq, _b.load(4, _flag_slot[1]), _b.load(4, _flag_slot[2])));
        _b.bb = chk_dec;
        _b.br(is(::Op::Eq, fop, _b.c(static_cast<uint32_t>(FlagOp::kDec))), is_dec, chk_add, RirBuilder::kLikely);
        _b.bb = is_dec;
        join_val(is(::Op::Eq, _b.load(4, _flag_slot[1]), _b.c(1)));
        _b.bb = chk_add;
        const Value add_noc = _b.op(::Op::And, is(::Op::Eq, pending, _b.c(kAdd32)), is(::Op::Eq, _b.load(4, _flag_slot[3]), _b.c(0)));
        const Value is_inc = is(::Op::Eq, pending, _b.c(kInc32));
        _b.br(_b.op(::Op::Or, add_noc, is_inc), is_add, slow, RirBuilder::kLikely);
        _b.bb = is_add;
        const Value add_b = _b.select(is_inc, _b.c(1), _b.load(4, _flag_slot[2]));
        join_val(is(::Op::Eq, _b.sum(_b.load(4, _flag_slot[1]), add_b), _b.c(0)));
    } else if (cc == 0x2 || cc == 0x6) {
        Block *const is_sub = _b.block(), *const chk_logic = _b.block(), *const is_logic = _b.block();
        const Value sub_noc = _b.op(::Op::And, is(::Op::Eq, fop, _b.c(static_cast<uint32_t>(FlagOp::kSub))), is(::Op::Eq, _b.load(4, _flag_slot[3]), _b.c(0)));
        _b.br(sub_noc, is_sub, chk_logic, RirBuilder::kLikely);
        _b.bb = is_sub;
        const Value a = _b.load(4, _flag_slot[1]), b = _b.load(4, _flag_slot[2]);
        join_val(cc == 0x2 ? is(::Op::LtU, a, b) : is(::Op::LeU, a, b));
        _b.bb = chk_logic;
        _b.br(is(::Op::Eq, fop, _b.c(static_cast<uint32_t>(FlagOp::kLogic))), is_logic, slow, RirBuilder::kLikely);
        _b.bb = is_logic;
        join_val(cc == 0x2 ? _b.c(0) : is(::Op::Eq, _b.load(4, _flag_slot[1]), _b.c(0)));
    } else if (cc == 0xC || cc == 0xE) {
        Block *const is_sub = _b.block(), *const chk_logic = _b.block(), *const is_logic = _b.block();
        const Value sub_noc = _b.op(::Op::And, is(::Op::Eq, pending, _b.c(kSub32)), is(::Op::Eq, _b.load(4, _flag_slot[3]), _b.c(0)));
        _b.br(sub_noc, is_sub, chk_logic, RirBuilder::kLikely);
        _b.bb = is_sub;
        const Value a = _b.load(4, _flag_slot[1]), b = _b.load(4, _flag_slot[2]);
        join_val(is(cc == 0xC ? ::Op::LtS : ::Op::LeS, _b.sext(a, 4), _b.sext(b, 4)));
        _b.bb = chk_logic;
        _b.br(is(::Op::Eq, pending, _b.c(kLogic32)), is_logic, slow, RirBuilder::kLikely);
        _b.bb = is_logic;
        const Value la = _b.load(4, _flag_slot[1]);
        join_val(cc == 0xC ? top(la, 4) : _b.op(::Op::Or, top(la, 4), is(::Op::Eq, la, _b.c(0))));
    } else if (cc == 0x8) {
        Block *const is_logic = _b.block(), *const chk_sub = _b.block(), *const is_sub = _b.block(), *const chk_add = _b.block(), *const is_add = _b.block();
        _b.br(is(::Op::Eq, pending, _b.c(kLogic32)), is_logic, chk_sub, RirBuilder::kLikely);
        _b.bb = is_logic;
        join_val(top(_b.load(4, _flag_slot[1]), 4));
        _b.bb = chk_sub;
        const Value sub_noc = _b.op(::Op::And, is(::Op::Eq, pending, _b.c(kSub32)), is(::Op::Eq, _b.load(4, _flag_slot[3]), _b.c(0)));
        _b.br(sub_noc, is_sub, chk_add, RirBuilder::kLikely);
        _b.bb = is_sub;
        join_val(top(_b.zext(_b.op(::Op::Sub, _b.load(4, _flag_slot[1]), _b.load(4, _flag_slot[2])), 4), 4));
        _b.bb = chk_add;
        const Value add_noc = _b.op(::Op::And, is(::Op::Eq, pending, _b.c(kAdd32)), is(::Op::Eq, _b.load(4, _flag_slot[3]), _b.c(0)));
        const Value is_dec = is(::Op::Eq, pending, _b.c(kDec32));
        _b.br(_b.op(::Op::Or, add_noc, is_dec), is_add, slow, RirBuilder::kLikely);
        _b.bb = is_add;
        const Value add_b = _b.select(is_dec, _b.c(0xFFFFFFFFu), _b.load(4, _flag_slot[2]));
        join_val(top(_b.sum(_b.load(4, _flag_slot[1]), add_b), 4));
    } else {
        _b.br(slow);
    }
    _b.bb = slow;
    sync_flags();
    const Value called = _b.call(_calls.condition, {_state, _b.c(cc)}, true);
    _b.store(4, _flag_slot[0], _b.c(0));
    join_val(called);
    _b.bb = join;
    const Value v = _b.f->newInst(::Op::Phi, IT_W, join);
    for (uint32_t i = 0; i < nphi; ++i) addArg(v, phi_vals[i]);
    return _b.add(v);
}

} // namespace vrtl
