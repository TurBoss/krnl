// vrtl: lowers a region of the guest's code to RIR: blocks, registers and exits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "jit_lower.h"

#include "codegen/jit.h"
#include "comp/compile.h"

#include <memory>
#include <stddef.h>
#include <utility>

namespace vrtl {

static constexpr size_t kGprOffset[] = {offsetof(abi::x86::VmRegs, rax), offsetof(abi::x86::VmRegs, rcx), offsetof(abi::x86::VmRegs, rdx), offsetof(abi::x86::VmRegs, rbx),
                                        offsetof(abi::x86::VmRegs, rsp), offsetof(abi::x86::VmRegs, rbp), offsetof(abi::x86::VmRegs, rsi), offsetof(abi::x86::VmRegs, rdi)};
static constexpr size_t kRegs = offsetof(JitState, g);

void Lowering::flush_flags() {
    const Flags& f = _env.flags;
    if (!_env.flags_dirty) return;
    _b.store(4, _flag_slot[0], _b.c(static_cast<uint32_t>(f.op) | static_cast<uint32_t>(f.size) << 8));
    if (f.a) _b.store(4, _flag_slot[1], f.a);
    if (f.b) _b.store(4, _flag_slot[2], f.b);
    if (f.op == FlagOp::kAdd || f.op == FlagOp::kSub || f.c) _b.store(4, _flag_slot[3], f.c ? f.c : _b.c(0));
    _env.flags_dirty = false;
}

void Lowering::flush() {
    for (uint32_t i = 0; i < kGprs; ++i)
        if (_env.dirty >> i & 1u) _b.store(4, _gpr_slot[i], _env.gpr[i]);
    _env.dirty = 0;
    flush_flags();
}

void Lowering::sync_flags() {
    flush_flags();
    keep(4, offsetof(JitState, flags), _b.load(4, _flag_slot[0]));
    keep(4, offsetof(JitState, a), _b.load(4, _flag_slot[1]));
    keep(4, offsetof(JitState, b), _b.load(4, _flag_slot[2]));
    keep(4, offsetof(JitState, c), _b.load(4, _flag_slot[3]));
}

void Lowering::sync_state() {
    flush();
    for (uint32_t i = 0; i < kGprs; ++i) keep(4, kRegs + kGprOffset[i], _b.load(4, _gpr_slot[i]));
    keep(4, offsetof(JitState, budget), _b.load(4, _budget_slot));
    sync_flags();
}

Block* Lowering::leaving(Value rip, bool retry) {
    Block *const here = _b.bb, *const leave = _b.block();
    const Env env = _env;
    _b.bb = leave;
    if (rip->op == ::Op::Const) rip = _b.word(static_cast<intptr_t>(rip->imm));
    sync_state();
    keep(4, kRegs + offsetof(abi::x86::VmRegs, rip), rip);
    if (retry) keep(4, offsetof(JitState, retry), _b.c(1));
    _b.ret();
    _b.bb = here;
    _env = env;
    return leave;
}

void Lowering::leave(Value rip) {
    sync_state();
    keep(4, kRegs + offsetof(abi::x86::VmRegs, rip), rip);
    _b.ret();
}

Value Lowering::gpr(uint32_t n) {
    if (!_env.gpr[n]) _env.gpr[n] = _b.load(4, _gpr_slot[n]);
    return _env.gpr[n];
}

Value Lowering::reg(uint32_t n, uint32_t bytes) {
    if (bytes == 1 && n >= 4) return _b.zext(_b.op(::Op::ShrL, gpr(n - 4u), _b.c(8)), 1);
    return bytes == 4 ? gpr(n) : _b.zext(gpr(n), bytes);
}

// v is zero extended.
void Lowering::set_reg(uint32_t n, uint32_t bytes, Value v) {
    const bool high = bytes == 1 && n >= 4;
    if (high) n -= 4;
    if (bytes != 4) {
        const uint32_t mask = high ? 0xFF00u : bytes == 1 ? 0xFFu : 0xFFFFu;
        v = _b.op(::Op::Or, _b.op(::Op::And, gpr(n), _b.c(~mask)), high ? _b.op(::Op::Shl, v, _b.c(8)) : v);
    }
    _env.gpr[n] = v;
    _env.dirty = static_cast<uint8_t>(_env.dirty | 1u << n);
}

void Lowering::step(const JitInsn& n) {
    sync_state();
    keep(4, kRegs + offsetof(abi::x86::VmRegs, rip), _b.c(n.rip));
    const Value ok = _b.call(_calls.step, {_state, _b.word(reinterpret_cast<intptr_t>(&n.in))}, true);
    Block *const next = _b.block(), *const leave = _b.block();
    _b.br(ok, next, leave, RirBuilder::kLikely);
    _b.bb = leave;
    _b.ret();
    _b.bb = next;
    for (uint32_t i = 0; i < kGprs; ++i) _b.store(4, _gpr_slot[i], kept(4, kRegs + kGprOffset[i]));
    _b.store(4, _flag_slot[0], kept(4, offsetof(JitState, flags)));
    _b.store(4, _flag_slot[1], kept(4, offsetof(JitState, a)));
    _b.store(4, _flag_slot[2], kept(4, offsetof(JitState, b)));
    _b.store(4, _flag_slot[3], kept(4, offsetof(JitState, c)));
    _env = Env{};
}

// Where to go on in a block or outside; one with other edges, too, expects everything in the state.
Block* Lowering::target(int32_t block, uint32_t rip) {
    if (block < 0) return leaving(_b.c(rip), false);
    const uint32_t i = static_cast<uint32_t>(block);
    if (!_blocks[i]) {
        _blocks[i] = _b.block();
        _todo.push_back({i, joins(block) ? Env{} : _env});
    }
    return _blocks[i];
}

Value Lowering::checked(Value rip, uint32_t bytes) {
    rip = _b.zext(rip, bytes);
    if (bytes != 4) return rip; // a segment smaller than 64 KiB is rare and faults at the target
    Block* const inside = _b.block();
    _b.br(is(::Op::LeU, rip, kept(4, kRegs + offsetof(abi::x86::VmRegs, cs) + offsetof(abi::x86::VmSeg, limit))), inside, retry(), RirBuilder::kLikely);
    _b.bb = inside;
    return rip;
}

// The last instruction of a block
void Lowering::end(const JitBlock& b, const JitInsn& n) {
    constexpr uint8_t kCx = 1, kSp = 4;
    const Insn& in = n.in;
    const uint32_t which = in.reg & 7u;
    Value k = nullptr;
    bool flip = false;
    switch (flow(in)) {
    case Flow::kJump:
    case Flow::kPlain: {
        const bool jump = flow(in) == Flow::kJump;
        const int32_t to = jump ? b.taken : b.next;
        const uint32_t rip = jump ? b.taken_rip : b.next_rip;
        if (to < 0) return leave(_b.c(rip));
        if (joins(to)) flush();
        return _b.br(target(to, rip));
    }
    case Flow::kLeave: {
        if (in.op == 0xE8) {
            push(in.size, _b.c(b.next_rip));
            return leave(_b.c(branch_target(in, n.rip)));
        }
        if (in.op == 0xFF) {
            const Value to = checked(get(place(in), in.size), in.size);
            if (which == 2) push(in.size, _b.c(b.next_rip));
            return leave(to);
        }
        const Value sp = stack(0), to = checked(load(kSs, sp, in.size), in.size);
        const uint32_t freed = in.size + (static_cast<uint32_t>(in.imm) & 0xFFFFu);
        set_reg(kSp, _shape.stack, _b.zext(_b.op(::Op::Add, sp, _b.c(freed)), _shape.stack));
        return leave(to);
    }
    default: break;
    }
    if (in.op >= 0xE0 && in.op <= 0xE3) {
        Value count = reg(kCx, in.address);
        if (in.op != 0xE3) {
            const Value z = in.op == 0xE2 ? nullptr : condition(in.op == 0xE1 ? 4 : 5);
            count = _b.zext(_b.op(::Op::Sub, count, _b.c(1)), in.address);
            set_reg(kCx, in.address, count);
            k = is(::Op::Ne, count, _b.c(0));
            if (z) k = _b.op(::Op::And, k, z);
        } else {
            k = is(::Op::Eq, count, _b.c(0));
        }
    } else {
        k = condition(in.op & 14u);
        flip = in.op & 1u;
    }
    if (joins(b.taken) || joins(b.next)) flush();
    Block *const taken = target(b.taken, b.taken_rip), *const next = target(b.next, b.next_rip);
    flip ? _b.br(k, next, taken) : _b.br(k, taken, next);
}

bool Lowering::flags_dead_after(const JitBlock& b, uint32_t k) const {
    for (uint32_t j = k + 1u; j < b.first + b.count; ++j) {
        const Insn& in = _region.insns[j].in;
        if (flow(in) != Flow::kPlain) return false;
        const uint32_t op = in.op;
        if (op & kOp0F) return false;
        // Stop before any memory operand (could fault/retry) or flag reader.
        if (in.mod != 3) return false;
        if (op < 0x40) {
            const uint32_t kind = op >> 3;
            if (kind == 2 || kind == 3) return false; // ADC / SBB read CF
            return true;                              // ADD/OR/AND/SUB/XOR/CMP overwrite all 6 flags
        }
        if (op == 0x80 || op == 0x81 || op == 0x83) {
            const uint32_t kind = in.reg & 7u;
            if (kind == 2 || kind == 3) return false;
            return true;
        }
        if (op == 0x84 || op == 0x85 || op == 0xA8 || op == 0xA9) return true; // TEST
        // Safe reg-only non-flag-reading ops we can look past: MOV/XCHG/B0..BF/NOP
        if (op == 0x86 || op == 0x87 || op == 0x88 || op == 0x89 || op == 0x8A || op == 0x8B ||
            (op >= 0x90 && op <= 0x99) || (op >= 0xB0 && op <= 0xBF))
            continue;
        return false;
    }
    return false;
}

void Lowering::block(uint32_t i) {
    const JitBlock& b = _region.blocks[i];
    if (b.loop) {
        const Value budget = _b.op(::Op::Sub, _b.sext(_b.load(4, _budget_slot), 4), _b.c(b.loop));
        _b.store(4, _budget_slot, budget);
        Block* const on = _b.block();
        _b.br(is(::Op::LtS, budget, _b.c(0)), leaving(_b.c(_region.insns[b.first].rip), false), on, 1);
        _b.bb = on;
    }
    for (uint32_t k = b.first; k < b.first + b.count; ++k) {
        const JitInsn& n = _region.insns[k];
        _insn = &n;
        const bool last = k + 1u == b.first + b.count;
        if (flow(n.in) == Flow::kPlain && !(n.in.op & kOp0F ? plain_0f(n) : plain(n, flags_dead_after(b, k)))) step(n);
        if (last) end(b, n);
    }
}

void Lowering::run() {
    _blocks.resize(_region.blocks.size());
    _b.bb = _b.block();
    _state = _b.add(_b.f->newInst(::Op::Arg, IT_W, _b.bb));
    _state->imm = 0;
    for (uint32_t i = 0; i < kGprs; ++i) {
        _gpr_slot[i] = _b.slot(4, 4);
        _b.store(4, _gpr_slot[i], kept(4, kRegs + kGprOffset[i]));
    }
    _budget_slot = _b.slot(4, 4);
    _b.store(4, _budget_slot, kept(4, offsetof(JitState, budget)));
    _flag_slot[0] = _b.slot(4, 4);
    _b.store(4, _flag_slot[0], kept(4, offsetof(JitState, flags)));
    _flag_slot[1] = _b.slot(4, 4);
    _b.store(4, _flag_slot[1], kept(4, offsetof(JitState, a)));
    _flag_slot[2] = _b.slot(4, 4);
    _b.store(4, _flag_slot[2], kept(4, offsetof(JitState, b)));
    _flag_slot[3] = _b.slot(4, 4);
    _b.store(4, _flag_slot[3], kept(4, offsetof(JitState, c)));
    for (uint32_t s = 0; s < 6; ++s) {
        if (_shape.flat >> s & 1u) continue;
        const size_t off = offsetof(JitState, segments) + s * sizeof(JitState::Segment);
        _seg_base[s] = kept(4, off + offsetof(JitState::Segment, base));
        _seg_load_end[s] = kept(4, off + offsetof(JitState::Segment, load_end));
        _seg_store_end[s] = kept(4, off + offsetof(JitState::Segment, store_end));
    }
    if (_shape.direct) {
        _direct_ram = kept(sizeof(uintptr_t), offsetof(JitState, direct_ram));
        _direct_end = kept(4, offsetof(JitState, direct_end));
        _code_map = kept(sizeof(uintptr_t), offsetof(JitState, code_map));
    }
    _b.br(target(0, _region.rip));
    while (!_todo.empty()) {
        const Todo t = _todo.back();
        _todo.pop_back();
        _env = t.env;
        _b.bb = _blocks[t.block];
        block(t.block);
    }
}

static IRFunc* function(IRModule& m, const char* name, u8 result, uint32_t params) {
    IRFunc* const f = m.A.make<IRFunc>();
    f->name = strtab.intern(name);
    f->index = m.funcs.n;
    f->retTy = result;
    f->retVal = result != IT_VOID;
    for (uint32_t i = 0; i < params; ++i) f->paramTy.push(IT_W);
    f->nparams = params;
    m.funcs.push(f);
    return f;
}

Region::Region() = default;
Region::~Region() = default;

void Region::drop() {
    code = nullptr;
    image.reset();
    verified_gen = 0;
}

bool compile(Region& r) {
    const char* const host = hostTarget();
    const std::unique_ptr<Target> owned(host ? targetByName(host) : nullptr); // one for each compilation, as they keep state
    Target* const t = owned.get();
    if (!t) return false;
    IRModule m;
    m.wordBits = t->wordBits();
    m.cc = t->cc;
    ::Vec<JitSym> symbols;
    auto call = [&](const char* name, u8 result, uint32_t params, void* address) {
        symbols.push(JitSym{name, address});
        return function(m, name, result, params)->index;
    };
    const Lowering::Calls calls{call("vrtl_load", IT_W, 4, reinterpret_cast<void*>(&JitCalls::load)), call("vrtl_store", IT_VOID, 5, reinterpret_cast<void*>(&JitCalls::store)),
                                call("vrtl_condition", IT_W, 2, reinterpret_cast<void*>(&JitCalls::condition)), call("vrtl_step", IT_W, 2, reinterpret_cast<void*>(&JitCalls::step))};
    constexpr const char* kEntry = "vrtl_region";
    IRFunc* const f = function(m, kEntry, IT_VOID, 1);
    f->exported = true;
    Lowering(f, m.wordBits == 64, r, calls).run();

    CompileOptions options;
    options.optLevel = 2;
    options.noLoopVec = options.noSlp = true;
    auto image = std::make_unique<JitImage>();
    Obj object;
    StrBuf error;
    if (!jitCompileIR(m, *t, options, *image, object, &error, &symbols)) return false;
    r.code = reinterpret_cast<void (*)(JitState*)>(image->lookup(object, kEntry));
    r.image = std::move(image);
    return r.code != nullptr;
}

} // namespace vrtl
