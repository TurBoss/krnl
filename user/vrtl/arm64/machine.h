// vrtl: the AArch64 machine around the CPUs: memory, a GICv2, a 16550 and PCI, described by a device tree
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "board.h"
#include "gic.h"
#include "vcpu.h"

#include "hw/arm_gic.h"
#include "hw/uart16550.h"

#include <memory>
#include <vector>

namespace vrtl {

class Machine final : public Board {
public:
    using Stop = vrtl::Stop;
    static const char* stop_name(Stop s) { return vrtl::stop_name(s); }

    // Where things are, as far as it goes as on QEMU's virt machine, which kernels know
    static constexpr uint64_t kRam = 0x40000000, kGicDistributor = 0x08000000, kGicCpu = 0x08010000, kUart = 0x09000000;
    static constexpr uint64_t kUartBytes = hw::kUartRegs, kEcam = 0x3F000000, kPorts = 0x3EFF0000;
    static constexpr uint32_t kPciMemory = 0x10000000;
    static constexpr uint8_t kUartIrq = 33, kPciIrq = 35; // interrupts of the GIC, where the shared ones begin at 32
    static constexpr uint32_t kMaxCpus = hw::gic::kMaxCpus;

    Machine(Vm& vm, Console& console, PciBus& pci, uint32_t cpus);
    // Puts the kernel, the initial RAM disk and the device tree into memory, and CPU 0 at the entry; prints why not.
    bool load(const Image& kernel, const Image& initrd, const char* cmdline);

    uint32_t cpus() const { return static_cast<uint32_t>(_cpus.size()); }
    Vcpu& cpu(uint32_t i) { return *_cpus[i]; }
    uint64_t count_offset() const { return _count_offset; } // the virtual counters of the CPUs began at 0 with the machine

    // For the CPUs: a load or store of a device, or of nothing; the interrupt of one of their timers
    uint64_t device(uint32_t cpu, uint64_t gpa, bool write, uint32_t bytes, uint64_t v);
    void set_private(uint32_t cpu, uint32_t irq, bool on);

private:
    std::vector<uint8_t> device_tree(const char* cmdline, const Image& initrd) const;
    bool start_cpus() override;
    void signal_cpus() override;
    void join_cpus() override;
    void update_lines() override;

    std::vector<std::unique_ptr<Vcpu>> _cpus;
    Gic _gic;
    uint64_t _count_offset = Vcpu::count();
};

} // namespace vrtl
