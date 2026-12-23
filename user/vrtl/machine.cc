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
    const bool input = !console_.at_end() && (!firmware_ || console_.is_terminal());
    auto room = [this] { return firmware_ ? firmware_->room(*this) : uart_.room() != 0; };
    const bool typing = input && room();
    fds_.clear();
    if (typing) fds_.push({0, POLLIN, 0});
    for (size_t i = 0; i < pci_.size(); ++i) pci_[i].add_fds(fds_);
    if (!typing && input && (ms < 0 || ms > kFullMs)) ms = kFullMs;
    if (fds_.size() || ms) poll(fds_.data(), static_cast<nfds_t>(fds_.size()), ms);
    if (typing && fds_[0].revents) {
        for (int c = 0; room() && (c = console_.read(0)) >= 0;) {
            if (firmware_) firmware_->type(*this, static_cast<uint8_t>(c));
            else uart_.receive(static_cast<uint8_t>(c));
        }
        if (console_.quit()) stop_ = Stop::kQuit;
    }
    bool any = false;
    const pollfd* fds = fds_.data() + typing;
    const uint64_t now = now_ns();
    for (size_t i = 0; i < pci_.size(); ++i) any |= pci_[i].service(fds, now);
    return any;
}

void Machine::update_irqs(uint64_t now) {
    if (pit_.irq_due(now)) {
        pics_.set_irq(kIrqTimer, false);
        pics_.set_irq(kIrqTimer, true);
    }
    if (!pics_.in_service(kIrqKbd)) ps2_.next_key();
    pics_.set_irq(kIrqKbd, ps2_.irq());
    pics_.set_irq(kIrqUart, uart_.irq());
    pics_.set_irq(kIrqAux, ps2_.aux_irq());
    uint32_t pci = 0;
    for (size_t i = 0; i < pci_.size(); ++i) pci |= static_cast<uint32_t>(pci_[i].irq()) << pci_[i].irq_line();
    for (uint32_t lines = pci_.level_irqs(); lines; lines &= lines - 1u) {
        const uint32_t irq = static_cast<uint32_t>(__builtin_ctz(lines));
        pics_.set_irq(irq, pci >> irq & 1u);
    }
}

uint64_t Machine::devices_due() const {
    uint64_t t = kNever;
    for (size_t i = 0; i < pci_.size(); ++i)
        if (pci_[i].deadline() < t) t = pci_[i].deadline();
    return t;
}

void Machine::start_devices() {
    auto out = [this](uint16_t port, uint8_t v) { port_byte(port, false, v); };
    constexpr uint8_t kMasterBase = 0x08, kSlaveBase = 0x70;
    out(kPic1Cmd, kPicIcw1 | kPicIcw1Icw4), out(kPic1Data, kMasterBase), out(kPic1Data, 1u << kPicCascadeIrq), out(kPic1Data, 1);
    out(kPic2Cmd, kPicIcw1 | kPicIcw1Icw4), out(kPic2Data, kSlaveBase), out(kPic2Data, kPicCascadeIrq), out(kPic2Data, 1);
    out(kPic1Data, static_cast<uint8_t>(~(1u << kIrqTimer | 1u << kIrqKbd | 1u << kPicCascadeIrq)));
    out(kPitCmd, 0x36), out(kPitCh0, 0), out(kPitCh0, 0); // 18.2 Hz
    ps2_.enable();
}

// HLT: until an interrupt comes.
void Machine::show_frame(uint64_t now) {
    if (now < next_frame_) return;
    screen_->frame(*this, now);
    next_frame_ = now_ns() + kFrameNs;
}

void Machine::wait() {
    uart_.flush(1);
    console_.flush();
    for (uint64_t now = now_ns(); stop_ == Stop::kNone; now = now_ns()) {
        show_frame(now);
        update_irqs(now);
        if (pics_.pending()) return;
        const uint64_t due = min(min(pit_.next_irq(), devices_due()), next_frame_);
        const int ms = due == kNever ? (console_.at_end() ? 1000 : -1) : due <= now ? 0 : static_cast<int>((due - now + 999'999u) / 1'000'000u);
        take_input(ms);
    }
}

Machine::Stop Machine::run() {
    tsc_khz_ = measure_tsc_khz();
    pics_.set_level(pci_.level_irqs());
    if (screen_) next_frame_ = 0;
    abi::VmRun r{};
    while (stop_ == Stop::kNone) {
        const uint64_t now = now_ns();
        if (now >= next_input_ || now >= devices_due()) {
            uart_.flush(1);
            console_.flush();
            input_ns_ = take_input(0) ? kBusyInputNs : input_ns_ < kInputNs / 2u ? input_ns_ * 2u : kInputNs;
            next_input_ = now + input_ns_;
        }
        show_frame(now);
        update_irqs(now);
        if (pics_.pending()) {
            if (r.exit.irq_ready && !(r.event & abi::kVmEventValid)) {
                const uint32_t vector = pics_.ack();
                if (!interrupt(r, vector)) r.event = abi::kVmEventIrq | vector;
            }
            else r.flags |= abi::kVmRunIrqWindow;
        }
        until_ = min(min(pit_.next_irq(), devices_due()), min(next_input_, next_frame_));
        // With interrupts off the CPU would not tell about a POPF that opens them.
        if (firmware_ && firmware_->protected_mode() && !r.exit.irq_ready && interpreter_.run(until_, true)) continue;
        r.limit_us = until_ > now ? static_cast<uint32_t>((until_ - now) / 1000u + 1u) : 1u;
        if (!vm_.run(r)) {
            fprintf(stderr, "vrtl: the kernel cannot run the VM\n");
            stop_ = Stop::kError;
            break;
        }
        r.flags = 0;
        r.event = 0;
        if (!handle(r)) {
            report(r);
            stop_ = Stop::kError;
        }
    }
    uart_.flush(1);
    console_.flush();
    return stop_;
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
        if (firmware_ && ex.io_port == kFirmwarePort && !ex.io_is_in) {
            abi::VmRegs regs{};
            if (!vm_.get_regs(regs)) return false;
            firmware_->service(*this, regs);
            r.exit.irq_ready = 0;
            return vm_.set_regs(regs);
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
        else stop_ = Stop::kHalted;
        return true;
    case abi::kVmExitFpu:
        pics_.set_irq(kIrqFpu, true);
        if (r.rflags & kEflagsIf) return true;
        report(r);
        stop_ = Stop::kHalted; // the CPU would wait for ever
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
        if (device(ex.mmio_gpa) && interpreter_.run(until_)) return true;
        return fault(r, kVecPf, static_cast<uint32_t>(ex.vendor_info1));
    case abi::kVmExitFault:
        r.exit.irq_ready = 0;
        // Ports and flags
        if (ex.mmio_gpa == kVecGp && ex.vendor_info1 == 0 && interpreter_.run(until_)) return true;
        return fault(r, static_cast<uint32_t>(ex.mmio_gpa), static_cast<uint32_t>(ex.vendor_info1));
    case abi::kVmExitShutdown: // a triple fault is how some guests reset
        stop_ = Stop::kReset;
        return true;
    default:
        return false;
    }
}

bool Machine::update_window() {
    if (vga_.planar() == window_) return false;
    window_ = !window_;
    uint8_t* const ram = vm_.at(Vga::kWindow, Vga::kPlane);
    window_ ? vga_.unchain(ram) : vga_.chain(ram);
    if (!vm_.map(Vga::kWindow, Vga::kPlane, !window_)) {
        fprintf(stderr, "vrtl: the kernel cannot map the VGA's memory\n");
        stop_ = Stop::kError;
    }
    return true;
}

bool Machine::port_io(uint16_t port, bool in, uint32_t size, uint32_t& v) {
    if (in) v = 0xFFFFFFFFu; // nothing there
    if (pci_.io(port, in, size, v)) return false;
    if (port == kAcpiPm1a && !in && (v & kAcpiSleep)) stop_ = Stop::kPowerOff;
    for (uint32_t i = 0; i < size; ++i) {
        uint8_t b = static_cast<uint8_t>(v >> i * 8u);
        if (port_byte(static_cast<uint16_t>(port + i), in, b) && in) v = (v & ~(0xFFu << i * 8u)) | static_cast<uint32_t>(b) << i * 8u;
    }
    return !in && Vga::has(port) && update_window();
}

bool Machine::port_byte(uint16_t port, bool in, uint8_t& v) {
    if (port >= kCom1 && port < kCom1 + kUartRegs) {
        uart_.io(port - kCom1, in, v);
        return true;
    }
    if (port == kCmosIndex || port == kCmosData) {
        rtc_.io(port, in, v);
        return true;
    }
    if (Vga::has(port)) {
        vga_.io(port, in, v, now_ns());
        return true;
    }
    if (port == kPort92) {
        if (in) v = port92_;
        else port92_ = v;
        if (!in && (v & 1u)) stop_ = Stop::kReset;
        return true;
    }
    if (port == kPs2Data || port == kPs2Stat) {
        ps2_.io(port, in, v);
        if (ps2_.reset()) stop_ = Stop::kReset;
        return true;
    }
    if (port == kFpuBusy) {
        if (!in) pics_.set_irq(kIrqFpu, false);
        return true;
    }
    if (!in && port == kResetPort && (v & 4u)) stop_ = Stop::kReset;
    return pics_.io(port, in, v) || pit_.io(port, in, v, now_ns());
}

// To the firmware, if that delivers this vector
bool Machine::interrupt(abi::VmRun& r, uint32_t vector) {
    if (!firmware_ || !firmware_->takes(vector)) return false;
    abi::VmRegs regs{};
    if (!vm_.get_regs(regs)) return false;
    firmware_->interrupt(regs, vector);
    r.exit.irq_ready = 0;
    return vm_.set_regs(regs);
}

bool Machine::fault(abi::VmRun& r, uint32_t vector, uint32_t error) {
    abi::VmRegs regs{};
    if (!firmware_ || !firmware_->protected_mode() || !vm_.get_regs(regs)) return false;
    firmware_->fault(regs, vector, error);
    r.exit.irq_ready = 0;
    return vm_.set_regs(regs);
}

void Machine::report(const abi::VmRun& r) {
    uart_.flush(1);
    console_.flush();
    const abi::VmExit& ex = r.exit;
    auto x = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    if (ex.reason == abi::kVmExitMmio) fprintf(stderr, "\r\nvrtl: cannot emulate the guest's %s 0x%llx", ex.io_is_in ? "read of" : "write to", x(ex.mmio_gpa));
    else if (ex.reason == abi::kVmExitFpu) fprintf(stderr, "\r\nvrtl: x87 error with interrupts off");
    else fprintf(stderr, "\r\nvrtl: unhandled exit %u", ex.reason);
    fprintf(stderr, " (%s code 0x%llx info 0x%llx 0x%llx)\r\n", abi::vm_backend_name(vm_.caps().backend), x(ex.vendor_code), x(ex.vendor_info1), x(ex.vendor_info2));
    abi::VmRegs g{};
    if (!vm_.get_regs(g)) return;
    fprintf(stderr, "rip %04x:%016llx rflags %llx rsp %04x:%016llx\r\ncr0 %llx cr3 %llx cr4 %llx efer %llx\r\n", g.cs.selector, x(g.rip), x(g.rflags), g.ss.selector, x(g.rsp),
            x(g.cr0), x(g.cr3), x(g.cr4), x(g.efer));
    fprintf(stderr, "rax %016llx rbx %016llx rcx %016llx rdx %016llx\r\nrsi %016llx rdi %016llx rbp %016llx\r\n", x(g.rax), x(g.rbx), x(g.rcx), x(g.rdx), x(g.rsi), x(g.rdi), x(g.rbp));
}

} // namespace vrtl
