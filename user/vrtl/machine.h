// vrtl: the PC around the virtual CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "console.h"
#include "devices.h"
#include "pci.h"
#include "vm.h"

namespace vrtl {

uint64_t now_ns();

class Machine {
public:
    enum class Stop { kNone, kPowerOff, kReset, kHalted, kQuit, kError };

    Machine(Vm& vm, Console& console, PciBus& pci) : vm_(vm), console_(console), pci_(pci) {}

    // Runs the guest until it stops; the registers have been set.
    Stop run();

private:
    // Input is polled for this often while the guest runs, and while some comes
    static constexpr uint64_t kInputNs = 10'000'000, kBusyInputNs = 200'000;

    void wait();
    // Input for the UART and the devices, waiting for it up to ms (-1: until there is some); true if there was any
    bool take_input(int ms);
    void update_irqs(uint64_t now);
    uint64_t devices_due() const;
    bool handle(abi::VmRun& r);
    void port_io(uint16_t port, bool in, uint32_t size, uint32_t& v);
    bool port_byte(uint16_t port, bool in, uint8_t& v);
    void cpuid(abi::VmRun& r) const;
    bool msr(uint32_t index, bool read, uint64_t& v);
    void report(const abi::VmRun& r);

    Vm& vm_;
    Console& console_;
    PciBus& pci_;
    Pics pics_;
    Pit pit_;
    Uart uart_;
    Ps2 ps2_;
    Rtc rtc_;
    uint8_t port92_ = 2; // A20 is open
    usr::Vec<pollfd> fds_;
    uint64_t next_input_ = 0, input_ns_ = kInputNs;
    uint64_t apic_base_ = 0, misc_enable_ = 0;
    uint32_t tsc_khz_ = 0;
    Stop stop_ = Stop::kNone;
};

// Steps over the guest's instruction that accesses an address without RAM or a device.
bool skip_mmio(Vm& vm);

// Load a guest and set the registers for its entry; print why they cannot.
struct Image {
    uint8_t* data = nullptr;
    size_t size = 0;
    ~Image();
    bool read(const char* path);
};
bool load_kernel(Vm& vm, const Image& kernel, const Image& initrd, const char* cmdline);

// Runs a DOS .COM program; returns its exit code or -1.
int run_dos(Vm& vm, Console& console, const Image& program, int argc, char** argv);
constexpr uint64_t kDosMemory = 0x110000; // with the HMA

} // namespace vrtl
