// vrtl: the local APIC of a vCPU (Intel SDM 3A, chapter 12)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "lapic.h"

#include "hw/x86_regs.h"
#include "libc/string.h"
#include "machine.h"

namespace vrtl {

using namespace hw;

// The timer counts nanoseconds.
constexpr uint32_t kVersion = 0x14, kLvtTimer = 0, kLvtLint0 = 2;

// INIT leaves its mode and what follows from the ID.
void Lapic::reset() {
    memset(_irr, 0, sizeof(_irr)), memset(_isr, 0, sizeof(_isr)), memset(_tmr, 0, sizeof(_tmr));
    _tpr = _icr_high = _icr_low = _initial = _divide = 0;
    _svr = 0xFF, _dfr = ~0u;
    for (uint32_t& v : _lvts) v = kApicLvtMasked;
    if (_id == 0) _lvts[kLvtLint0] = kApicExtInt << kApicModeShift; // as a BIOS leaves it
    _due = kNever, _tsc_deadline = 0;
    set_mode(_base);
}

void Lapic::set_mode(uint64_t v) {
    __atomic_store_n(&_base, static_cast<uint32_t>(v & (kApicBaseEnable | kApicBaseX2)) | kLapicBase | (_id == 0 ? static_cast<uint32_t>(kApicBaseBsp) : 0u), __ATOMIC_RELAXED);
    __atomic_store_n(&_ldr, x2() ? _id >> 4 << 16 | 1u << (_id & 15u) : 0u, __ATOMIC_RELAXED);
}

int32_t Lapic::highest(const uint32_t (&bits)[kWords]) {
    for (int32_t i = kWords; i-- > 0;)
        if (const uint32_t w = __atomic_load_n(&bits[i], __ATOMIC_SEQ_CST)) return i * 32 + 31 - __builtin_clz(w);
    return -1;
}

bool Lapic::raise(uint32_t vector, bool level) {
    const uint32_t bit = 1u << vector % 32u;
    level ? __atomic_or_fetch(&_tmr[vector / 32u], bit, __ATOMIC_SEQ_CST) : __atomic_and_fetch(&_tmr[vector / 32u], ~bit, __ATOMIC_SEQ_CST);
    return !(__atomic_fetch_or(&_irr[vector / 32u], bit, __ATOMIC_SEQ_CST) & bit);
}

bool Lapic::accepts(uint32_t dest, bool logical) const {
    const uint32_t ldr = __atomic_load_n(&_ldr, __ATOMIC_RELAXED);
    if (!logical) return dest == _id || dest == (x2() ? ~0u : 0xFFu);
    if (x2()) return dest == ~0u || (dest >> 16 == ldr >> 16 && (dest & ldr & 0xFFFFu));
    const bool flat = __atomic_load_n(&_dfr, __ATOMIC_RELAXED) >> 28 == 15u;
    return flat ? (ldr >> 24 & dest) != 0 : (dest >> 4 == ldr >> 28 || dest >> 4 == 15u) && (dest & ldr >> 24 & 15u);
}

uint32_t Lapic::priority() const {
    const int32_t serving = highest(_isr);
    const uint32_t in_service = serving < 0 ? 0u : static_cast<uint32_t>(serving) & 0xF0u;
    return (_tpr & 0xF0u) >= in_service ? _tpr : in_service;
}

int32_t Lapic::pending() const {
    const int32_t vector = enabled() ? highest(_irr) : -1;
    return vector >= 0 && static_cast<uint32_t>(vector) >> 4 > priority() >> 4 ? vector : -1;
}

void Lapic::ack(uint32_t vector) {
    __atomic_and_fetch(&_irr[vector / 32u], ~(1u << vector % 32u), __ATOMIC_SEQ_CST);
    _isr[vector / 32u] |= 1u << vector % 32u;
}

bool Lapic::takes_pic() const {
    if (!(_base & kApicBaseEnable)) return true;
    const uint32_t lint0 = _lvts[kLvtLint0];
    return !(lint0 & kApicLvtMasked) && (lint0 & kApicModeMask) == kApicExtInt << kApicModeShift;
}

void Lapic::eoi() {
    const int32_t vector = highest(_isr);
    if (vector < 0) return;
    const uint32_t word = static_cast<uint32_t>(vector) / 32u, bit = 1u << vector % 32;
    _isr[word] &= ~bit;
    if (__atomic_load_n(&_tmr[word], __ATOMIC_SEQ_CST) & bit) _machine.end_of_interrupt(static_cast<uint32_t>(vector));
}

void Lapic::command(uint64_t icr) {
    const uint32_t low = static_cast<uint32_t>(icr), dest = static_cast<uint32_t>(icr >> 32), mode = (low & kApicModeMask) >> kApicModeShift;
    if (mode == kApicInit && (low & kApicLevel) && !(low & kApicAssert)) return; // INIT de-assert
    const Interrupt i{.dest = dest, .vector = low & 0xFFu, .mode = static_cast<ApicMode>(mode), .logical = (low & kApicLogical) != 0, .level = false};
    _machine.interrupt(i, low >> kApicShorthandShift & 3u, _id);
}

uint32_t* Lapic::lvt(uint32_t reg) {
    constexpr uint32_t kRegs[kLvts] = {kApicLvtTimer, kApicLvtPerf, kApicLvtLint0, kApicLvtLint1, kApicLvtError, kApicLvtThermal};
    for (uint32_t i = 0; i < kLvts; ++i)
        if (kRegs[i] == reg) return &_lvts[i];
    return nullptr;
}

uint32_t Lapic::divisor() const { return 1u << (((_divide & 3u) | (_divide >> 1 & 4u)) + 1u & 7u); }

void Lapic::start_timer(uint64_t now) {
    if (_lvts[kLvtTimer] & kApicLvtDeadline) return;
    _due = _initial ? now + static_cast<uint64_t>(_initial) * divisor() : kNever;
}

void Lapic::tick(uint64_t now) {
    if (now < _due) return;
    const uint32_t timer = _lvts[kLvtTimer];
    if (!(timer & kApicLvtMasked)) raise(timer & 0xFFu, false);
    _tsc_deadline = 0;
    const uint64_t period = static_cast<uint64_t>(_initial) * divisor();
    _due = (timer & (kApicLvtPeriodic | kApicLvtDeadline)) == kApicLvtPeriodic && period ? _due + ((now - _due) / period + 1u) * period : kNever;
}

uint32_t Lapic::read(uint32_t reg) const {
    if (reg >= kApicIsr && reg < kApicIsr + kWords * 16u) return _isr[(reg - kApicIsr) / 16u];
    if (reg >= kApicTmr && reg < kApicTmr + kWords * 16u) return __atomic_load_n(&_tmr[(reg - kApicTmr) / 16u], __ATOMIC_SEQ_CST);
    if (reg >= kApicIrr && reg < kApicIrr + kWords * 16u) return __atomic_load_n(&_irr[(reg - kApicIrr) / 16u], __ATOMIC_SEQ_CST);
    switch (reg) {
    case kApicId: return x2() ? _id : _id << 24;
    case kApicVersion: return kVersion | (kLvts - 1u) << 16;
    case kApicTpr: return _tpr;
    case kApicPpr: return priority();
    case kApicLdr: return _ldr;
    case kApicDfr: return _dfr;
    case kApicSvr: return _svr;
    case kApicIcrLow: return _icr_low;
    case kApicIcrHigh: return _icr_high;
    case kApicTimerInit: return _initial;
    case kApicTimerDiv: return _divide;
    case kApicTimerCount: {
        const uint64_t now = now_ns();
        return _due == kNever || _due <= now || (_lvts[kLvtTimer] & kApicLvtDeadline) ? 0 : static_cast<uint32_t>((_due - now) / divisor());
    }
    default: {
        const uint32_t* v = const_cast<Lapic*>(this)->lvt(reg);
        return v ? *v : 0;
    }
    }
}

void Lapic::write(uint32_t reg, uint32_t v) {
    switch (reg) {
    case kApicTpr: _tpr = v & 0xFFu; break;
    case kApicEoi: eoi(); break;
    case kApicLdr:
        if (!x2()) __atomic_store_n(&_ldr, v & 0xFF000000u, __ATOMIC_RELAXED);
        break;
    case kApicDfr: __atomic_store_n(&_dfr, v | 0x0FFFFFFFu, __ATOMIC_RELAXED); break;
    case kApicSvr: _svr = v & 0x1FFu; break;
    case kApicIcrHigh: _icr_high = v; break;
    case kApicIcrLow:
        _icr_low = v & ~kApicPending;
        command(static_cast<uint64_t>(x2() ? _icr_high : _icr_high >> 24) << 32 | v);
        break;
    case kApicTimerInit:
        _initial = v;
        start_timer(now_ns());
        break;
    case kApicTimerDiv: _divide = v & 0xBu; break;
    case kApicSelfIpi:
        if (x2()) raise(v & 0xFFu, false);
        break;
    default:
        if (uint32_t* entry = lvt(reg)) {
            if (entry == &_lvts[kLvtTimer] && ((*entry ^ v) & kApicLvtDeadline)) _due = kNever, _tsc_deadline = 0;
            *entry = v & 0x7FFFFu & ~kApicPending;
        }
        break;
    }
}

bool Lapic::msr(uint32_t index, bool read, uint64_t& v) {
    if (index == kMsrApicBase) {
        if (read) v = _base;
        else set_mode(v);
        return true;
    }
    if (index == kMsrTscDeadline) {
        if (read) {
            v = _tsc_deadline;
            return true;
        }
        if (!(_lvts[kLvtTimer] & kApicLvtDeadline)) return true;
        _tsc_deadline = v;
        if (v == 0) {
            _due = kNever;
            return true;
        }
        const uint64_t now = now_ns(), tsc = rdtsc(), left = v > tsc ? v - tsc : 0;
        const uint64_t khz = _tsc_khz ? _tsc_khz : 1u, room = kNever - now;
        const uint64_t q = left / khz, r = left % khz;
        if (q > room / 1'000'000u) _due = kNever;
        else {
            const uint64_t hi = q * 1'000'000u, lo = r * 1'000'000u / khz;
            _due = lo >= room - hi ? kNever : now + hi + lo;
        }
        return true;
    }
    if (!x2() || index < kMsrX2Apic || index >= kMsrX2ApicEnd) return false;
    const uint32_t reg = (index - kMsrX2Apic) * 16u;
    if (reg == kApicIcrHigh || reg == kApicDfr) return false;
    if (read) {
        v = this->read(reg);
        if (reg == kApicIcrLow) v |= static_cast<uint64_t>(_icr_high) << 32;
        return true;
    }
    if (reg == kApicIcrLow) _icr_high = static_cast<uint32_t>(v >> 32);
    write(reg, static_cast<uint32_t>(v));
    return true;
}

} // namespace vrtl
