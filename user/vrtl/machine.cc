// vrtl: the PC around the virtual CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "machine.h"

#include "hw/x86_regs.h"
#include "libc/poll.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/time.h"

namespace vrtl {

using namespace hw;

constexpr uint32_t kIrqTimer = 0, kIrqKbd = 1, kIrqUart = 4, kIrqAux = 12, kIrqFpu = 13;
constexpr int kFullMs = 100;
constexpr uint16_t kResetPort = 0xCF9, kPort92 = 0x92, kFpuBusy = 0xF0;
constexpr uint16_t kAcpiPm1a = 0x604; // as QEMU's PC: S5 powers off
constexpr uint32_t kAcpiSleep = 1u << 13;

static uint64_t min(uint64_t a, uint64_t b) { return a < b ? a : b; }

uint64_t now_ns() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1'000'000'000u + static_cast<uint64_t>(t.tv_nsec);
}

static uint64_t rdtsc() {
    uint32_t lo, hi;
    asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return static_cast<uint64_t>(hi) << 32 | lo;
}

static uint32_t measure_tsc_khz() {
    const uint64_t t0 = now_ns(), c0 = rdtsc();
    uint64_t t1 = t0;
    while (t1 - t0 < 20'000'000) t1 = now_ns();
    return static_cast<uint32_t>((rdtsc() - c0) * 1'000'000u / (t1 - t0));
}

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
void Machine::wait() {
    uart_.flush(1);
    console_.flush();
    for (uint64_t now = now_ns(); stop_ == Stop::kNone; now = now_ns()) {
        update_irqs(now);
        if (pics_.pending()) return;
        const uint64_t due = min(pit_.next_irq(), devices_due());
        const int ms = due == kNever ? (console_.at_end() ? 1000 : -1) : due <= now ? 0 : static_cast<int>((due - now + 999'999u) / 1'000'000u);
        take_input(ms);
    }
}

Machine::Stop Machine::run() {
    tsc_khz_ = measure_tsc_khz();
    pics_.set_level(pci_.level_irqs());
    abi::VmRun r{};
    while (stop_ == Stop::kNone) {
        const uint64_t now = now_ns();
        if (now >= next_input_ || now >= devices_due()) {
            uart_.flush(1);
            console_.flush();
            input_ns_ = take_input(0) ? kBusyInputNs : input_ns_ < kInputNs / 2u ? input_ns_ * 2u : kInputNs;
            next_input_ = now + input_ns_;
        }
        update_irqs(now);
        if (pics_.pending()) {
            if (r.exit.irq_ready && !(r.event & abi::kVmEventValid)) r.event = abi::kVmEventIrq | pics_.ack();
            else r.flags |= abi::kVmRunIrqWindow;
        }
        const uint64_t until = min(min(pit_.next_irq(), devices_due()), next_input_);
        r.limit_us = until > now ? static_cast<uint32_t>((until - now) / 1000u + 1u) : 1u;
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
        r.event = abi::kVmEventSoftInt | static_cast<uint32_t>(ex.mmio_gpa & 0xFFu);
        return true;
    case abi::kVmExitIo: {
        if (firmware_ && ex.io_port == kFirmwarePort && !ex.io_is_in) {
            abi::VmRegs regs{};
            if (!vm_.get_regs(regs)) return false;
            firmware_->service(*this, regs);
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
        return ex.mmio_gpa >= vm_.ram_size() && skip_mmio(vm_);
    case abi::kVmExitShutdown: // a triple fault is how some guests reset
        stop_ = Stop::kReset;
        return true;
    default:
        return false;
    }
}

void Machine::port_io(uint16_t port, bool in, uint32_t size, uint32_t& v) {
    if (in) v = 0xFFFFFFFFu; // nothing there
    if (pci_.io(port, in, size, v)) return;
    if (port == kAcpiPm1a && !in && (v & kAcpiSleep)) stop_ = Stop::kPowerOff;
    for (uint32_t i = 0; i < size; ++i) {
        uint8_t b = static_cast<uint8_t>(v >> i * 8u);
        if (port_byte(static_cast<uint16_t>(port + i), in, b) && in) v = (v & ~(0xFFu << i * 8u)) | static_cast<uint32_t>(b) << i * 8u;
    }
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

// The host's CPU without what this machine or the kernel's VM does not have: APIC, XSAVE and what builds on it, TSC_AUX,
// machine check, MTRRs, performance counters, nested virtualization.
void Machine::cpuid(abi::VmRun& r) const {
    const uint32_t leaf = static_cast<uint32_t>(r.rax), sub = static_cast<uint32_t>(r.rcx);
    constexpr uint32_t kMaxLeaf = 7, kHypervisor = 0x40000000, kTscLeaf = 0x40000010, kExtended = 0x80000000, kMaxExtended = 0x80000008;
    uint32_t a = leaf, b = 0, c = sub, d = 0;
    auto bits = [](auto... n) { return ((1u << n) | ...); };
    if (leaf >= kHypervisor && leaf < kExtended) {
        a = b = c = d = 0;
        if (leaf == kHypervisor) {
            a = kTscLeaf;
            memcpy(&b, "vrtl", 4);
            c = d = b;
        } else if (leaf == kTscLeaf) {
            a = tsc_khz_;
        }
    } else if (leaf > kMaxExtended || (leaf > kMaxLeaf && leaf < kExtended)) {
        a = b = c = d = 0;
    } else {
        asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    }
    switch (leaf) {
    case 0:
        if (a > kMaxLeaf) a = kMaxLeaf;
        break;
    case 1: {
        b = (b & 0xFF00u) | 1u << 16; // CLFLUSH size, one CPU with APIC ID 0
        c &= ~bits(2, 3, 5, 6, 7, 8, 12, 15, 17, 21, 24, 26, 27, 28, 29); // DTES64 MONITOR VMX SMX EST TM2 FMA PDCM PCID x2APIC TSC-deadline XSAVE OSXSAVE AVX F16C
        c |= bits(31);
        d &= ~bits(7, 9, 12, 14, 21, 22, 28, 29, 31); // MCE APIC MTRR MCA DS ACPI HTT TM PBE
        break;
    }
    case 4:
        a &= 0x3FFFu; // caches of one core
        break;
    case 5:
    case 6:
        a = b = c = d = 0;
        break;
    case 7:
        if (sub != 0) {
            a = b = c = d = 0;
            break;
        }
        a = 0;
        b &= bits(0, 3, 7, 8, 9, 18, 19, 20, 23, 24, 29); // FSGSBASE BMI1 SMEP BMI2 ERMS RDSEED ADX SMAP CLFLUSHOPT CLWB SHA
        c &= bits(2, 8);                                 // UMIP GFNI
        d = 0;
        break;
    case kExtended:
        if (a > kMaxExtended) a = kMaxExtended;
        break;
    case 0x80000001:
        c &= bits(0, 4, 5, 6, 7, 8);      // LAHF CR8 LZCNT SSE4A MISALIGNSSE PREFETCHW
        d &= ~bits(7, 9, 12, 14, 27);     // MCE APIC MTRR MCA RDTSCP
        break;
    case 0x80000007:
        a = b = c = 0;
        d &= bits(8); // invariant TSC
        break;
    case 0x80000008:
        b = c = d = 0;
        break;
    default:
        break;
    }
    r.rax = a, r.rbx = b, r.rcx = c, r.rdx = d;
}

bool Machine::msr(uint32_t index, bool read, uint64_t& v) {
    switch (index) {
    case kMsrEfer: {
        abi::VmRegs regs{};
        if (!vm_.get_regs(regs)) return false;
        if (read) {
            v = regs.efer;
            return true;
        }
        if (v & ~(kEferSce | kEferLme | kEferLma | kEferNxe)) return false;
        regs.efer = (v & ~kEferLma) | (regs.efer & kEferLma);
        return vm_.set_regs(regs);
    }
    case kMsrTsc:
        if (read) v = rdtsc();
        return true;
    case kMsrApicBase: // no local APIC
        if (read) v = apic_base_;
        else apic_base_ = 0;
        return true;
    case kMsrMiscEnable:
        if (read) v = misc_enable_;
        else misc_enable_ = v;
        return true;
    default:
        return false;
    }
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
