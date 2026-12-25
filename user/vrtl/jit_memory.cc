// vrtl: memory accesses of translated code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "jit_lower.h"

#include <stddef.h>

namespace vrtl {

// Goes to slow unless it is direct RAM (non-paged, SMC-safe) or RAM within one page that JitState::lines has.
Value Lowering::access(Seg seg, Value offset, uint32_t bytes, bool write, Block* slow) {
    Value va = offset;
    if (!(_shape.flat >> seg & 1u)) {
        Block* const inside = _b.block();
        const Value end = write ? _seg_store_end[seg] : _seg_load_end[seg];
        _b.br(is(::Op::LtU, offset, end), inside, slow, RirBuilder::kLikely);
        _b.bb = inside;
        va = _b.sum(offset, _seg_base[seg]);
    }
    if (_shape.direct) {
        Block* const in_ram = _b.block();
        _b.br(is(::Op::LtU, va, _direct_end), in_ram, slow, RirBuilder::kLikely);
        _b.bb = in_ram;
        if (write) {
            Block* const clean = _b.block();
            const Value mark = _b.load(1, _b.op(::Op::Add, _code_map, _b.op(::Op::ShrL, va, _b.c(Jit::kCodeGranuleShift))));
            _b.br(is(::Op::Eq, mark, _b.c(0)), clean, slow, RirBuilder::kLikely);
            _b.bb = clean;
        }
        return _b.op(::Op::Add, _direct_ram, va);
    }
    static_assert(sizeof(JitState::Line) == 16);
    const Value index = _b.op(::Op::And, _b.op(::Op::ShrL, va, _b.c(JitState::kPageShift - 4u)), _b.c((JitState::kLines - 1u) << 4));
    const Value line = _b.op(::Op::Add, _b.at(_state, offsetof(JitState, lines)), index);
    const Value tag = _b.load(4, _b.at(line, write ? offsetof(JitState::Line, store) : offsetof(JitState::Line, load)));
    const Value last = bytes == 1 ? va : _b.sum(va, _b.c(bytes - 1u)), page = _b.op(::Op::And, last, _b.c(0u - (1u << JitState::kPageShift)));
    Block* const fast = _b.block();
    _b.br(is(::Op::Eq, tag, page), fast, slow);
    _b.bb = fast;
    return _b.op(::Op::Add, _b.load(sizeof(uintptr_t), _b.at(line, offsetof(JitState::Line, host))), va);
}

Value Lowering::load(Seg seg, Value offset, uint32_t bytes) {
    Block *const slow = _b.block(), *const join = _b.block();
    const Value fast = _b.load(bytes, access(seg, offset, bytes, false, slow));
    _b.br(join);
    _b.bb = slow;
    const Value called = _b.call(_calls.load, {_state, _b.c(seg), offset, _b.c(bytes)}, true);
    _b.br(kept(4, offsetof(JitState, failed)), retry(), join, 1);
    _b.bb = join;
    const Value v = _b.f->newInst(::Op::Phi, IT_W, join);
    addArg(v, fast), addArg(v, called);
    return _b.add(v);
}

void Lowering::store(Seg seg, Value offset, uint32_t bytes, Value v) {
    Block *const slow = _b.block(), *const join = _b.block();
    _b.store(bytes, access(seg, offset, bytes, true, slow), v);
    _b.br(join);
    _b.bb = slow;
    _b.call(_calls.store, {_state, _b.c(seg), offset, _b.c(bytes), v}, false);
    _b.br(kept(4, offsetof(JitState, failed)), retry(), join, 1);
    _b.bb = join;
}

Value Lowering::offset(const Insn& in) {
    Value a = nullptr;
    auto add = [&](Value v) { a = a ? _b.op(::Op::Add, a, v) : v; };
    if (in.base != kNoReg) add(gpr(in.base));
    if (in.index != kNoReg) add(in.scale ? _b.op(::Op::Shl, gpr(in.index), _b.c(in.scale)) : gpr(in.index));
    if (_insn->patched && in.disp_bytes) add(_b.load(4, _b.word(reinterpret_cast<intptr_t>(&in.disp))));
    else if (in.disp || !a) add(_b.c(static_cast<uint32_t>(in.disp)));
    return _b.zext(a, in.address);
}

Lowering::Place Lowering::place(const Insn& in) {
    if (in.mod == 3) return {false, in.rm, kDs, nullptr};
    return {true, 0, in.seg, offset(in)};
}

Value Lowering::stack(int32_t offset) {
    constexpr uint8_t kSp = 4;
    const Value sp = gpr(kSp);
    return _b.zext(offset ? _b.op(::Op::Add, sp, _b.c(static_cast<uint32_t>(offset))) : sp, _shape.stack);
}

void Lowering::push(uint32_t bytes, Value v) {
    constexpr uint8_t kSp = 4;
    const Value sp = stack(-static_cast<int32_t>(bytes));
    store(kSs, sp, bytes, v);
    set_reg(kSp, _shape.stack, sp);
}

} // namespace vrtl
