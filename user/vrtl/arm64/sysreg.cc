// vrtl: the system registers of an AArch64 guest that trap: the physical timer, debug and auxiliary registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vcpu.h"

#include "hw/arm_el2.h"

namespace vrtl::arm64 {

using namespace hw::arm;

// The timer counts the host's counter (DDI 0487, "The Generic Timer in AArch64 state"); its interrupt follows in work().
// Debug registers and ACTLR_EL1 read as zero and ignore writes, as do the cache instructions by set and way: what
// the guest has in its caches is the host's to keep. All else is not there (the PMU, IMPLEMENTATION DEFINED registers).
bool Vcpu::system_register(abi::VmRun& r) {
    const abi::VmExit& ex = r.exit;
    const uint64_t reg = ex.esr & kIssSysRegister, now = count();
    uint64_t value = 0;
    if (reg == kSysCntpCtl) {
        const bool due = (_physical_control & kTimerEnable) && now >= _physical_at;
        if (ex.mmio_write) _physical_control = ex.mmio_data & (kTimerEnable | kTimerMask);
        else value = _physical_control | (due ? kTimerStatus : 0);
    } else if (reg == kSysCntpCval) {
        if (ex.mmio_write) _physical_at = ex.mmio_data;
        else value = _physical_at;
    } else if (reg == kSysCntpTval) { // 32 bits with a sign, from now
        if (ex.mmio_write) _physical_at = now + static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(ex.mmio_data)));
        else value = static_cast<uint32_t>(_physical_at - now);
    } else if ((reg & kSysOp0Mask) != kSysOp0Debug && reg != kSysActlrEl1 && (reg & kSysDcSetWayMask) != kSysDcSetWay) {
        return inject_undefined();
    }
    r.load = value;
    r.flags |= abi::kVmRunMmio;
    return true;
}

// An exception of an unknown reason to EL1 (DDI 0487, AArch64.TakeException): the flags stay, interrupts are masked.
bool Vcpu::inject_undefined() {
    abi::VmRegs regs{};
    if (_vm.call(_ring, abi::kVmGetRegs, &regs, _index) != 0) return false;
    const uint64_t mode = regs.pstate & kSpsrMode;
    regs.elr_el1 = regs.pc, regs.spsr_el1 = regs.pstate, regs.esr_el1 = kEsrUnknown;
    regs.pc = regs.vbar_el1 + (mode == kSpsrEl1h ? kVectorEl1h : mode == kSpsrEl1t ? kVectorEl1t : mode == kSpsrUser32 ? kVectorEl0User32 : kVectorEl0);
    regs.pstate = (regs.pstate & (kSpsrNzcv | kSpsrDit | kSpsrPan)) | kSpsrDaif | kSpsrEl1h | (regs.sctlr_el1 & kSctlrSpan ? 0 : kSpsrPan) |
                  (regs.sctlr_el1 & kSctlrDssbs ? kSpsrSsbs : 0);
    return _vm.call(_ring, abi::kVmSetRegs, &regs, _index) == 0;
}

} // namespace vrtl::arm64
