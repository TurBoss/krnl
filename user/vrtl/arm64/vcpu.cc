// vrtl: a CPU of an AArch64 machine: its thread and the exits of its guest
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vcpu.h"
#include "machine.h"

#include "hw/arm_el2.h"
#include "libc/stdio.h"

namespace vrtl {

using namespace hw::arm;

void Vcpu::signal() {
    __atomic_add_fetch(&_signals, 1u, __ATOMIC_SEQ_CST);
    switch (__atomic_exchange_n(&_state, uint32_t{kBusy}, __ATOMIC_SEQ_CST)) {
    case kGuest: _vm.kick(_index); break;
    case kIdle: futex_wake(_state); break;
    default: break;
    }
}

void Vcpu::set_irq(bool on) {
    if (__atomic_exchange_n(&_irq, on, __ATOMIC_SEQ_CST) != on) signal();
}

bool Vcpu::power_on(uint64_t pc, uint64_t x0) {
    {
        Guard guard(_start_mutex);
        if (running()) return false;
        _start_pc = pc, _start_x0 = x0;
        __atomic_store_n(&_start, true, __ATOMIC_SEQ_CST);
        __atomic_store_n(&_running, true, __ATOMIC_SEQ_CST);
    }
    signal();
    return true;
}

void Vcpu::wait(uint32_t seen, uint64_t ns) {
    __atomic_store_n(&_state, uint32_t{kIdle}, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&_signals, __ATOMIC_SEQ_CST) == seen) futex_wait(_state, kIdle, ns);
    __atomic_store_n(&_state, uint32_t{kBusy}, __ATOMIC_SEQ_CST);
}

// The interrupts of the timers follow their outputs; that of the virtual one is the kernel's to tell while the guest runs.
void Vcpu::set_timers(uint64_t now) {
    const bool physical = (_physical_control & (kTimerEnable | kTimerMask)) == kTimerEnable && now >= _physical_at;
    if (physical != _physical_high) _machine.set_private(_index, kPhysicalTimerPpi, _physical_high = physical);
    if (_waits && !_virtual_high && now >= _virtual_at) _machine.set_private(_index, kVirtualTimerPpi, _virtual_high = true);
}

// As the boot protocol of Linux and PSCI's CPU_ON want it: in EL1 with the MMU off and interrupts masked
void Vcpu::take_signals(abi::VmRun& r) {
    if (__atomic_load_n(&_start, __ATOMIC_SEQ_CST)) {
        abi::VmRegs regs{};
        {
            Guard guard(_start_mutex);
            regs.pc = _start_pc, regs.x[0] = _start_x0;
            __atomic_store_n(&_start, false, __ATOMIC_SEQ_CST);
        }
        regs.pstate = KRNL_SPSR_EL1H, regs.sctlr_el1 = KRNL_SCTLR_EL1;
        regs.mpidr_el1 = kMpidrRes1 | _index;
        regs.cntvoff = _machine.count_offset();
        if (_vm.call(_ring, abi::kVmSetRegs, &regs, _index) != 0) _machine.stop(Stop::kError);
        r = abi::VmRun{};
        _waits = false, _physical_control = 0, _virtual_at = kNever;
        if (_virtual_high) _machine.set_private(_index, kVirtualTimerPpi, _virtual_high = false);
        set_timers(0);
    }
    r.flags |= abi::kVmRunIrqs;
    const bool irq = __atomic_load_n(&_irq, __ATOMIC_SEQ_CST);
    r.irq_set = irq ? abi::kVmIrqIrq : 0, r.irq_clear = irq ? 0 : abi::kVmIrqIrq;
}

void Vcpu::work() {
    abi::VmRun r{};
    const uint64_t hz = _vm.caps().counter_hz;
    constexpr uint64_t kSecond = 1'000'000'000;
    while (!_machine.stopped()) {
        if (running()) set_timers(count());
        const uint32_t seen = __atomic_load_n(&_signals, __ATOMIC_SEQ_CST);
        take_signals(r);
        if (!running()) {
            wait(seen, kNever);
            continue;
        }
        // Until the next timer that is still to come; split so that no part overflows
        const uint64_t now = count();
        uint64_t at = (_physical_control & (kTimerEnable | kTimerMask)) == kTimerEnable && !_physical_high ? _physical_at : kNever;
        if (_waits && !_virtual_high && _virtual_at < at) at = _virtual_at;
        const uint64_t left = at > now ? at - now : 0;
        const uint64_t ns = at == kNever || left / hz >= kNever / kSecond ? kNever : left / hz * kSecond + left % hz * kSecond / hz;
        if (_waits && !r.irq_set) {
            wait(seen, ns);
            continue;
        }
        _waits = false, _virtual_at = kNever;
        constexpr uint64_t kMostUs = 1'000'000;
        r.limit_us = ns == kNever ? 0 : static_cast<uint32_t>(ns / 1000u >= kMostUs ? kMostUs : ns / 1000u + 1u);
        __atomic_store_n(&_state, uint32_t{kGuest}, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&_signals, __ATOMIC_SEQ_CST) != seen) {
            __atomic_store_n(&_state, uint32_t{kBusy}, __ATOMIC_SEQ_CST);
            continue;
        }
        const int32_t e = _vm.call(_ring, abi::kVmRun, &r, _index);
        __atomic_store_n(&_state, uint32_t{kBusy}, __ATOMIC_SEQ_CST);
        r.flags = 0;
        if (e != 0) {
            fprintf(stderr, "\r\nvrtl: the kernel cannot run CPU %u: error %d%s\r\n", _index, e, e == abi::kErrNoMem ? " (no memory left)" : "");
            return _machine.stop(Stop::kError);
        }
        if ((r.timer_fired != 0) != _virtual_high) _machine.set_private(_index, kVirtualTimerPpi, _virtual_high = r.timer_fired != 0);
        if (!handle(r)) {
            const abi::VmExit& ex = r.exit;
            fprintf(stderr, "\r\nvrtl: CPU %u cannot go on at %llx: exit %u, syndrome %llx, address %llx, fault address %llx\r\n", _index,
                    static_cast<unsigned long long>(r.pc), ex.reason, static_cast<unsigned long long>(ex.esr),
                    static_cast<unsigned long long>(ex.mmio_gpa), static_cast<unsigned long long>(ex.far));
            return _machine.stop(Stop::kError);
        }
    }
}

// WFI ends with an interrupt of the controller. The virtual timer does not count while the kernel does not run the
// guest: its registers tell when it is due.
bool Vcpu::wait_for_interrupt(const abi::VmRun& r) {
    _waits = true, _virtual_at = kNever;
    if (r.timer_fired) return true;
    abi::VmRegs regs{};
    if (_vm.call(_ring, abi::kVmGetRegs, &regs, _index) != 0) return false;
    if ((regs.cntv_ctl_el0 & (kTimerEnable | kTimerMask)) == kTimerEnable && regs.cntv_cval_el0 < kNever - regs.cntvoff) _virtual_at = regs.cntv_cval_el0 + regs.cntvoff;
    return true;
}

bool Vcpu::handle(abi::VmRun& r) {
    const abi::VmExit& ex = r.exit;
    switch (ex.reason) {
    case abi::kVmExitIntr:
        return true;
    case abi::kVmExitHlt:
        return wait_for_interrupt(r);
    case abi::kVmExitVmmcall:
        firmware_call(r);
        return true;
    case abi::kVmExitMsr:
        return system_register(r);
    case abi::kVmExitMmio:
        if (!ex.mmio_size) return false;
        r.load = _machine.device(_index, ex.mmio_gpa, ex.mmio_write, ex.mmio_size, ex.mmio_data);
        r.flags |= abi::kVmRunMmio;
        return true;
    default:
        return false;
    }
}

} // namespace vrtl
