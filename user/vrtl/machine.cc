// vrtl: the PC around the virtual CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "machine.h"

#include "hw/i8254.h"
#include "hw/i8259.h"
#include "hw/mc146818.h"
#include "hw/x86_regs.h"
#include "libc/poll.h"
#include "libc/stdio.h"
#include "libc/string.h"

namespace vrtl {

using namespace hw;

constexpr uint32_t kIrqTimer = 0, kIrqKbd = 1, kIrqUart = 4, kIrqAux = 12, kIrqFpu = 13;
constexpr int kFullMs = 100;
constexpr uint16_t kResetPort = 0xCF9, kPort92 = 0x92, kFpuBusy = 0xF0;
constexpr uint16_t kAcpiPm1a = 0x604; // as QEMU's PC: S5 powers off
constexpr uint32_t kAcpiSleep = 1u << 13;

static uint64_t min(uint64_t a, uint64_t b) { return a < b ? a : b; }

bool Machine::take_input(int ms) {
    // The guest may not have read what came before; DOS reads a file or pipe itself.
    const bool input = !_console.at_end() && (!_firmware || _console.is_terminal());
    auto room = [this] { return _firmware ? _firmware->room(*this) : _uart.room() != 0; };
    const bool typing = input && room();
    _fds.clear();
    if (typing) _fds.push({0, POLLIN, 0});
    for (size_t i = 0; i < _pci.size(); ++i) _pci[i].add_fds(_fds);
    if (!typing && input && (ms < 0 || ms > kFullMs)) ms = kFullMs;
    if (_fds.size() || ms) poll(_fds.data(), static_cast<nfds_t>(_fds.size()), ms);
    if (typing && _fds[0].revents) {
        for (int c = 0; room() && (c = _console.read(0)) >= 0;) {
            if (_firmware) _firmware->type(*this, static_cast<uint8_t>(c));
            else _uart.receive(static_cast<uint8_t>(c));
        }
        if (_console.quit()) _stop = Stop::kQuit;
    }
    bool any = false;
    const pollfd* fds = _fds.data() + typing;
    const uint64_t now = now_ns();
    for (size_t i = 0; i < _pci.size(); ++i) any |= _pci[i].service(fds, now);
    return any;
}

void Machine::update_irqs(uint64_t now) {
    if (_pit.irq_due(now)) {
        _pics.set_irq(kIrqTimer, false);
        _pics.set_irq(kIrqTimer, true);
    }
    if (!_pics.in_service(kIrqKbd)) _ps2.next_key();
    _pics.set_irq(kIrqKbd, _ps2.irq());
    _pics.set_irq(kIrqUart, _uart.irq());
    _pics.set_irq(kIrqAux, _ps2.aux_irq());
    uint32_t pci = 0;
    for (size_t i = 0; i < _pci.size(); ++i) pci |= static_cast<uint32_t>(_pci[i].irq()) << _pci[i].irq_line();
    for (uint32_t lines = _pci.level_irqs(); lines; lines &= lines - 1u) {
        const uint32_t irq = static_cast<uint32_t>(__builtin_ctz(lines));
        _pics.set_irq(irq, pci >> irq & 1u);
    }
}

uint64_t Machine::devices_due() const {
    uint64_t t = kNever;
    for (size_t i = 0; i < _pci.size(); ++i)
        if (_pci[i].deadline() < t) t = _pci[i].deadline();
    return t;
}

void Machine::start_devices() {
    auto out = [this](uint16_t port, uint8_t v) { port_byte(port, false, v); };
    constexpr uint8_t kMasterBase = 0x08, kSlaveBase = 0x70;
    out(kPic1Cmd, kPicIcw1 | kPicIcw1Icw4), out(kPic1Data, kMasterBase), out(kPic1Data, 1u << kPicCascadeIrq), out(kPic1Data, 1);
    out(kPic2Cmd, kPicIcw1 | kPicIcw1Icw4), out(kPic2Data, kSlaveBase), out(kPic2Data, kPicCascadeIrq), out(kPic2Data, 1);
    out(kPic1Data, static_cast<uint8_t>(~(1u << kIrqTimer | 1u << kIrqKbd | 1u << kPicCascadeIrq)));
    out(kPitCmd, 0x36), out(kPitCh0, 0), out(kPitCh0, 0); // 18.2 Hz
    _ps2.enable();
}

// HLT: until an interrupt comes.
void Machine::show_frame(uint64_t now) {
    if (now < _next_frame) return;
    _screen->frame(*this, now);
    _next_frame = now_ns() + kFrameNs;
}

void Machine::wait() {
    _uart.flush(1);
    _console.flush();
    for (uint64_t now = now_ns(); _stop == Stop::kNone; now = now_ns()) {
        show_frame(now);
        update_irqs(now);
        if (_pics.pending()) return;
        const uint64_t due = min(min(_pit.next_irq(), devices_due()), _next_frame);
        const int ms = due == kNever ? (_console.at_end() ? 1000 : -1) : due <= now ? 0 : static_cast<int>((due - now + 999'999u) / 1'000'000u);
        take_input(ms);
    }
}

Machine::Stop Machine::run() {
    _tsc_khz = measure_tsc_khz();
    _pics.set_level(_pci.level_irqs());
    if (_screen) _next_frame = 0;
    abi::VmRun r{};
    while (_stop == Stop::kNone) {
        const uint64_t now = now_ns();
        if (now >= _next_input || now >= devices_due()) {
            _uart.flush(1);
            _console.flush();
            _input_ns = take_input(0) ? kBusyInputNs : _input_ns < kInputNs / 2u ? _input_ns * 2u : kInputNs;
            _next_input = now + _input_ns;
        }
        show_frame(now);
        update_irqs(now);
        if (_pics.pending()) {
            if (r.exit.irq_ready && !(r.event & abi::kVmEventValid)) {
                const uint32_t vector = _pics.ack();
                if (!interrupt(r, vector)) r.event = abi::kVmEventIrq | vector;
            }
            else r.flags |= abi::kVmRunIrqWindow;
        }
        _until = min(min(_pit.next_irq(), devices_due()), min(_next_input, _next_frame));
        // With interrupts off the CPU would not tell about a POPF that opens them.
        if (_firmware && _firmware->protected_mode() && !r.exit.irq_ready && _interpreter.run(_until, true)) continue;
        r.limit_us = _until > now ? static_cast<uint32_t>((_until - now) / 1000u + 1u) : 1u;
        if (!_vm.run(r)) {
            fprintf(stderr, "vrtl: the kernel cannot run the VM\n");
            _stop = Stop::kError;
            break;
        }
        r.flags = 0;
        r.event = 0;
        if (!handle(r)) {
            report(r);
            _stop = Stop::kError;
        }
    }
    _uart.flush(1);
    _console.flush();
    return _stop;
}

bool Machine::handle(abi::VmRun& r) {
    const abi::VmExit& ex = r.exit;
    switch (ex.reason) {
    case abi::kVmExitIntr:
        return true;
    case abi::kVmExitInt: // VM86: the CPU leaves INT n to us
        // Those of the timer, Ctrl-C and critical errors go to protected mode as the devices' do.
        if ((ex.mmio_gpa == 0x1C || ex.mmio_gpa == 0x23 || ex.mmio_gpa == 0x24) && interrupt(r, static_cast<uint32_t>(ex.mmio_gpa))) return true;
        r.event = abi::kVmEventSoftInt | static_cast<uint32_t>(ex.mmio_gpa & 0xFFu);
        return true;
    case abi::kVmExitIo: {
        if (_firmware && ex.io_port == kFirmwarePort && !ex.io_is_in) {
            abi::VmRegs regs{};
            if (!_vm.get_regs(regs)) return false;
            _firmware->service(*this, regs);
            r.exit.irq_ready = 0;
            return _vm.set_regs(regs);
        }
        uint32_t v = ex.io_data;
        port_io(static_cast<uint16_t>(ex.io_port), ex.io_is_in, ex.io_size, v);
        if (!ex.io_is_in) return true;
        const uint64_t mask = ex.io_size == 4 ? ~0ull : (1ull << ex.io_size * 8u) - 1u;
        r.rax = (r.rax & ~mask) | (v & (mask & 0xFFFFFFFFu));
        r.flags |= abi::kVmRunGprs;
        return true;
    }
    case abi::kVmExitHlt:
        if (r.rflags & kEflagsIf) wait();
        else _stop = Stop::kHalted;
        return true;
    case abi::kVmExitFpu:
        _pics.set_irq(kIrqFpu, true);
        if (r.rflags & kEflagsIf) return true;
        report(r);
        _stop = Stop::kHalted; // the CPU would wait for ever
        return true;
    case abi::kVmExitCpuid:
        cpuid(r);
        r.flags |= abi::kVmRunGprs;
        return true;
    case abi::kVmExitMsr: {
        uint64_t v = (r.rdx << 32) | (r.rax & 0xFFFFFFFFu);
        if (!msr(static_cast<uint32_t>(ex.mmio_gpa), ex.io_is_in, v)) {
            r.rip -= ex.insn_len;
            r.event = abi::kVmEventFault | abi::kVmEventError | kVecGp;
            r.event_error = 0;
        } else if (ex.io_is_in) {
            r.rax = v & 0xFFFFFFFFu;
            r.rdx = v >> 32;
        }
        r.flags |= abi::kVmRunGprs;
        return true;
    }
    case abi::kVmExitMmio:
        r.exit.irq_ready = 0; // the kernel tells after the instructions done here
        if (device(ex.mmio_gpa) && _interpreter.run(_until)) return true;
        return fault(r, kVecPf, static_cast<uint32_t>(ex.vendor_info1));
    case abi::kVmExitFault:
        r.exit.irq_ready = 0;
        // Ports and flags
        if (ex.mmio_gpa == kVecGp && ex.vendor_info1 == 0 && _interpreter.run(_until)) return true;
        return fault(r, static_cast<uint32_t>(ex.mmio_gpa), static_cast<uint32_t>(ex.vendor_info1));
    case abi::kVmExitShutdown: // a triple fault is how some guests reset
        _stop = Stop::kReset;
        return true;
    default:
        return false;
    }
}

bool Machine::update_window() {
    if (_vga.planar() == _window) return false;
    _window = !_window;
    uint8_t* const ram = _vm.at(Vga::kWindow, Vga::kPlane);
    _window ? _vga.unchain(ram) : _vga.chain(ram);
    if (!_vm.map(Vga::kWindow, Vga::kPlane, !_window)) {
        fprintf(stderr, "vrtl: the kernel cannot map the VGA's memory\n");
        _stop = Stop::kError;
    }
    return true;
}

bool Machine::port_io(uint16_t port, bool in, uint32_t size, uint32_t& v) {
    if (in) v = 0xFFFFFFFFu; // nothing there
    if (_pci.io(port, in, size, v)) return false;
    if (port == kAcpiPm1a && !in && (v & kAcpiSleep)) _stop = Stop::kPowerOff;
    for (uint32_t i = 0; i < size; ++i) {
        uint8_t b = static_cast<uint8_t>(v >> i * 8u);
        if (port_byte(static_cast<uint16_t>(port + i), in, b) && in) v = (v & ~(0xFFu << i * 8u)) | static_cast<uint32_t>(b) << i * 8u;
    }
    return !in && Vga::has(port) && update_window();
}

bool Machine::port_byte(uint16_t port, bool in, uint8_t& v) {
    if (port >= kCom1 && port < kCom1 + kUartRegs) {
        _uart.io(port - kCom1, in, v);
        return true;
    }
    if (port == kCmosIndex || port == kCmosData) {
        _rtc.io(port, in, v);
        return true;
    }
    if (Vga::has(port)) {
        _vga.io(port, in, v, now_ns());
        return true;
    }
    if (port == kPort92) {
        if (in) v = _port92;
        else _port92 = v;
        if (!in && (v & 1u)) _stop = Stop::kReset;
        return true;
    }
    if (port == kPs2Data || port == kPs2Stat) {
        _ps2.io(port, in, v);
        if (_ps2.reset()) _stop = Stop::kReset;
        return true;
    }
    if (port == kFpuBusy) {
        if (!in) _pics.set_irq(kIrqFpu, false);
        return true;
    }
    if (!in && port == kResetPort && (v & 4u)) _stop = Stop::kReset;
    return _pics.io(port, in, v) || _pit.io(port, in, v, now_ns());
}

// To the firmware, if that delivers this vector
bool Machine::interrupt(abi::VmRun& r, uint32_t vector) {
    if (!_firmware || !_firmware->takes(vector)) return false;
    abi::VmRegs regs{};
    if (!_vm.get_regs(regs)) return false;
    _firmware->interrupt(regs, vector);
    r.exit.irq_ready = 0;
    return _vm.set_regs(regs);
}

bool Machine::fault(abi::VmRun& r, uint32_t vector, uint32_t error) {
    abi::VmRegs regs{};
    if (!_firmware || !_firmware->protected_mode() || !_vm.get_regs(regs)) return false;
    _firmware->fault(regs, vector, error);
    r.exit.irq_ready = 0;
    return _vm.set_regs(regs);
}

void Machine::report(const abi::VmRun& r) {
    _uart.flush(1);
    _console.flush();
    const abi::VmExit& ex = r.exit;
    auto x = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    if (ex.reason == abi::kVmExitMmio) fprintf(stderr, "\r\nvrtl: cannot emulate the guest's %s 0x%llx", ex.io_is_in ? "read of" : "write to", x(ex.mmio_gpa));
    else if (ex.reason == abi::kVmExitFpu) fprintf(stderr, "\r\nvrtl: x87 error with interrupts off");
    else fprintf(stderr, "\r\nvrtl: unhandled exit %u", ex.reason);
    fprintf(stderr, " (%s code 0x%llx info 0x%llx 0x%llx)\r\n", abi::vm_backend_name(_vm.caps().backend), x(ex.vendor_code), x(ex.vendor_info1), x(ex.vendor_info2));
    abi::VmRegs g{};
    if (!_vm.get_regs(g)) return;
    fprintf(stderr, "rip %04x:%016llx rflags %llx rsp %04x:%016llx\r\ncr0 %llx cr3 %llx cr4 %llx efer %llx\r\n", g.cs.selector, x(g.rip), x(g.rflags), g.ss.selector, x(g.rsp),
            x(g.cr0), x(g.cr3), x(g.cr4), x(g.efer));
    fprintf(stderr, "rax %016llx rbx %016llx rcx %016llx rdx %016llx\r\nrsi %016llx rdi %016llx rbp %016llx\r\n", x(g.rax), x(g.rbx), x(g.rcx), x(g.rdx), x(g.rsi), x(g.rdi), x(g.rbp));
}

} // namespace vrtl
