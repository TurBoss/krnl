// vrtl: the firmware of an AArch64 guest, which it calls with HVC or SMC: PSCI 1.0 (DEN 0022)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vcpu.h"
#include "machine.h"

#include "hw/arm_psci.h"

namespace vrtl {

using namespace hw::psci;

namespace {

constexpr uint64_t kFunctions[] = {kVersion, kCpuSuspend32, kCpuSuspend, kCpuOff, kCpuOn32, kCpuOn, kAffinityInfo32,
                                   kAffinityInfo, kMigrateInfoType, kSystemOff, kSystemReset, kFeatures};

} // namespace

// A function that is not known returns kNotSupported, as SMCCC (DEN 0028) has it for all calls. A CPU has its number
// as its MPIDR, and nothing above it in the hierarchy of the affinity levels.
void Vcpu::firmware_call(abi::VmRun& r) {
    const uint64_t function = static_cast<uint32_t>(r.x[0]);
    const bool wide = function & kCallWide;
    const auto arg = [&r, wide](unsigned n) { return wide ? r.x[n] : static_cast<uint32_t>(r.x[n]); };
    int64_t result = kNotSupported;
    r.flags |= abi::kVmRunGprs;
    switch (function) {
    case kVersion:
        result = kVersion1_0;
        break;
    case kFeatures: // of CPU_SUSPEND: the original format of its states, no OS-initiated mode
        for (const uint64_t known : kFunctions)
            if (known == arg(1)) result = 0;
        break;
    case kMigrateInfoType:
        result = kMigrateNotNeeded;
        break;
    case kSystemOff:
        return _machine.stop(Stop::kPowerOff);
    case kSystemReset:
        return _machine.stop(Stop::kReset);
    case kCpuOff: // it does not return
        __atomic_store_n(&_running, false, __ATOMIC_SEQ_CST);
        return;
    case kCpuSuspend32:
    case kCpuSuspend: // every state is a standby: it returns at the next interrupt with all it had
        result = wait_for_interrupt(r) ? kSuccess : kInternalFailure;
        break;
    case kCpuOn32:
    case kCpuOn:
        if (arg(1) >= _machine.cpus()) result = kInvalidParameters;
        else result = _machine.cpu(static_cast<uint32_t>(arg(1))).power_on(arg(2), arg(3)) ? kSuccess : kAlreadyOn;
        break;
    case kAffinityInfo32:
    case kAffinityInfo:
        if (arg(1) >= _machine.cpus() || arg(2) != 0) result = kInvalidParameters;
        else result = _machine.cpu(static_cast<uint32_t>(arg(1))).running() ? kAffinityOn : kAffinityOff;
        break;
    default:
        break;
    }
    r.x[0] = static_cast<uint64_t>(result);
}

} // namespace vrtl
