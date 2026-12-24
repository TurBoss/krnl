// vrtl: a CPU of an AArch64 machine, with its thread, its timers and the firmware calls of its guest
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "clock.h"
#include "sync.h"
#include "vm.h"

namespace vrtl {

class Machine;

class Vcpu {
public:
    Vcpu(Machine& machine, Vm& vm, uint32_t index) : _machine(machine), _vm(vm), _index(index) { usr::ring_init(_ring); }

    bool start() { return _thread.start<Vcpu, &Vcpu::work>(*this); }
    void join() { _thread.join(); }

    // From any thread
    void signal();                           // something has changed that it has to look at
    void set_irq(bool on);                   // what the interrupt controller tells it
    bool power_on(uint64_t pc, uint64_t x0); // false if it runs
    bool running() const { return __atomic_load_n(&_running, __ATOMIC_SEQ_CST); }

    static uint64_t count() { // the host's counter, which is the physical one of the guest
        uint64_t t;
        asm volatile("mrs %0, cntvct_el0" : "=r"(t));
        return t;
    }

private:
    enum State : uint32_t { kBusy, kGuest, kIdle };

    void work();
    void wait(uint32_t seen, uint64_t ns);
    void take_signals(abi::VmRun& r);
    void set_timers(uint64_t now);
    bool handle(abi::VmRun& r);
    bool wait_for_interrupt(const abi::VmRun& r);
    bool system_register(abi::VmRun& r);
    bool inject_undefined();
    void firmware_call(abi::VmRun& r);

    Machine& _machine;
    Vm& _vm;
    uint32_t _index;
    abi::IoRing _ring;
    Thread _thread;
    uint32_t _state = kBusy, _signals = 0;
    bool _running = false, _waits = false; // _waits: in WFI
    bool _irq = false, _start = false;
    Mutex _start_mutex;
    uint64_t _start_pc = 0, _start_x0 = 0;
    // The physical timer is emulated; the virtual one is the kernel's while the guest runs, and waited for here in WFI
    uint64_t _physical_control = 0, _physical_at = 0, _virtual_at = kNever; // of count()
    bool _physical_high = false, _virtual_high = false;                     // their interrupts
};

} // namespace vrtl
