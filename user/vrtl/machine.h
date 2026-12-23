// vrtl: the PC around the virtual CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "console.h"
#include "clock.h"
#include "interp.h"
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
    // Protected mode in ring 3 (kVmCapUser32), where the CPU leaves all interrupts and exceptions to the firmware
    virtual bool protected_mode() const { return false; }
    virtual bool takes(uint32_t /*vector*/) const { return false; }
    virtual void interrupt(abi::VmRegs& /*regs*/, uint32_t /*vector*/) {}
    virtual void fault(abi::VmRegs& /*regs*/, uint32_t /*vector*/, uint32_t /*error*/) {}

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
    void wait(); // HLT
    bool stopped() const { return stop_ != Stop::kNone; }

    // For the interpreter: memory of a device, or of nothing, and the ports; true if the devices' memory has changed its place
    bool device(uint64_t gpa) const { return (window_ && gpa - Vga::kWindow < Vga::kPlane) || gpa >= vm_.ram_size(); }
    uint8_t device_load(uint64_t gpa) { return window_ && gpa - Vga::kWindow < Vga::kPlane ? vga_.load(static_cast<uint32_t>(gpa - Vga::kWindow)) : 0xFF; }
    void device_store(uint64_t gpa, uint8_t v) {
        if (window_ && gpa - Vga::kWindow < Vga::kPlane) vga_.store(static_cast<uint32_t>(gpa - Vga::kWindow), v);
    }
    bool port_io(uint16_t port, bool in, uint32_t size, uint32_t& v);
    void update_irqs(uint64_t now);
    bool update_window(); // after a change of the VGA's registers

    void start_devices(); // sets them up as a BIOS does

private:
    // Input is polled for this often while the guest runs, and while some comes
    static constexpr uint64_t kInputNs = 10'000'000, kBusyInputNs = 200'000;
    static constexpr uint64_t kFrameNs = 1'000'000'000 / 60;

    // Input for the UART and the devices, waiting for it up to ms (-1: until there is some); true if there was any
    bool take_input(int ms);
    void show_frame(uint64_t now);
    uint64_t devices_due() const;
    bool handle(abi::VmRun& r);
    bool port_byte(uint16_t port, bool in, uint8_t& v);
    void cpuid(abi::VmRun& r) const;
    bool msr(uint32_t index, bool read, uint64_t& v);
    bool interrupt(abi::VmRun& r, uint32_t vector);
    bool fault(abi::VmRun& r, uint32_t vector, uint32_t error);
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
    bool window_ = false; // the VGA has the memory at Vga::kWindow
    Interpreter interpreter_{*this};
    uint64_t until_ = 0;
    uint8_t port92_ = 2; // A20 is open
    usr::Vec<pollfd> fds_;
    uint64_t next_frame_ = kNever;
    uint64_t next_input_ = 0, input_ns_ = kInputNs;
    uint64_t apic_base_ = 0, misc_enable_ = 0;
    uint32_t tsc_khz_ = 0;
    Stop stop_ = Stop::kNone;
};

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
