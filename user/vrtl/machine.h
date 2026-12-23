// vrtl: the PC around the virtual CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "console.h"
#include "clock.h"
#include "pci.h"
#include "pic.h"
#include "pit.h"
#include "ps2.h"
#include "rtc.h"
#include "screen.h"
#include "uart.h"
#include "vga.h"
#include "vm.h"

namespace vrtl {

// Services of a BIOS in the host: an OUT to this port calls it.
class Machine;
constexpr uint16_t kFirmwarePort = 0xE5;
class Firmware {
public:
    virtual void service(Machine& machine, abi::VmRegs& regs) = 0;
    virtual void type(Machine& machine, uint8_t c) = 0; // a byte of the terminal, which is the keyboard
    virtual bool room(Machine& machine) const = 0;      // for such a byte

protected:
    ~Firmware() = default;
};

class Machine {
public:
    enum class Stop { kNone, kPowerOff, kReset, kHalted, kQuit, kError };

    Machine(Vm& vm, Console& console, PciBus& pci, Firmware* firmware = nullptr, Screen* screen = nullptr) : vm_(vm), console_(console), pci_(pci), firmware_(firmware), screen_(screen) {}

    // Runs the guest until it stops; the registers have been set.
    Stop run();
    void stop(Stop why) { stop_ = why; }

    Vm& vm() { return vm_; }
    Ps2& ps2() { return ps2_; }
    Vga& vga() { return vga_; }
    bool screen_shown() const { return screen_ && screen_->shows(vga_); }
    void start_devices(); // sets them up as a BIOS does

private:
    // Input is polled for this often while the guest runs, and while some comes
    static constexpr uint64_t kInputNs = 10'000'000, kBusyInputNs = 200'000;
    static constexpr uint64_t kFrameNs = 1'000'000'000 / 60;

    void wait();
    // Input for the UART and the devices, waiting for it up to ms (-1: until there is some); true if there was any
    bool take_input(int ms);
    void update_irqs(uint64_t now);
    void show_frame(uint64_t now);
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
    Firmware* firmware_;
    Screen* screen_;
    Pics pics_;
    Pit pit_;
    Uart uart_;
    Ps2 ps2_;
    Rtc rtc_;
    Vga vga_;
    uint8_t port92_ = 2; // A20 is open
    usr::Vec<pollfd> fds_;
    uint64_t next_frame_ = kNever;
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

constexpr uint64_t kRealMemory = 0x110000; // what real mode can address

} // namespace vrtl
