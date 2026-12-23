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

    Machine(Vm& vm, Console& console, PciBus& pci, Firmware* firmware = nullptr, Screen* screen = nullptr) : _vm(vm), _console(console), _pci(pci), _firmware(firmware), _screen(screen) {}

    // Runs the guest until it stops; the registers have been set.
    Stop run();
    void stop(Stop why) { _stop = why; }
    void translate(bool on) { _interpreter.translate(on); }

    Vm& vm() { return _vm; }
    Ps2& ps2() { return _ps2; }
    Vga& vga() { return _vga; }
    bool screen_shown() const { return _screen && _screen->shows(_vga); }
    void wait(); // HLT
    bool stopped() const { return _stop != Stop::kNone; }

    // For the interpreter: memory of a device, or of nothing, and the ports; true if the devices' memory has changed its place
    bool device(uint64_t gpa) const { return (_window && gpa - Vga::kWindow < Vga::kPlane) || gpa >= _vm.ram_size(); }
    uint8_t device_load(uint64_t gpa) { return _window && gpa - Vga::kWindow < Vga::kPlane ? _vga.load(static_cast<uint32_t>(gpa - Vga::kWindow)) : 0xFF; }
    void device_store(uint64_t gpa, uint8_t v) {
        if (_window && gpa - Vga::kWindow < Vga::kPlane) _vga.store(static_cast<uint32_t>(gpa - Vga::kWindow), v);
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

    Vm& _vm;
    Console& _console;
    PciBus& _pci;
    Firmware* _firmware;
    Screen* _screen;
    Pics _pics;
    Pit _pit;
    Uart _uart;
    Ps2 _ps2;
    Rtc _rtc;
    Vga _vga;
    bool _window = false; // the VGA has the memory at Vga::kWindow
    Interpreter _interpreter{*this};
    uint64_t _until = 0;
    uint8_t _port92 = 2; // A20 is open
    usr::Vec<pollfd> _fds;
    uint64_t _next_frame = kNever;
    uint64_t _next_input = 0, _input_ns = kInputNs;
    uint64_t _apic_base = 0, _misc_enable = 0;
    uint32_t _tsc_khz = 0;
    Stop _stop = Stop::kNone;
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
