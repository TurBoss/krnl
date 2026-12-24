// vrtl: the RISC-V machine around the harts: memory, a PLIC, a 16550 and PCI, described by a device tree
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "console.h"
#include "hart.h"
#include "image.h"
#include "pci.h"
#include "plic.h"
#include "stop.h"
#include "uart.h"

#include <memory>
#include <vector>

namespace vrtl {

class Machine final : public IrqSink {
public:
    using Stop = vrtl::Stop;
    static const char* stop_name(Stop s) { return vrtl::stop_name(s); }

    // Where things are, as far as it goes as on QEMU's virt machine, which kernels know
    static constexpr uint64_t kRam = 0x80000000, kPlic = 0x0C000000, kPlicBytes = 0x600000, kUart = 0x10000000, kUartBytes = 0x100;
    static constexpr uint64_t kEcam = 0x30000000, kPorts = 0x03000000;
    static constexpr uint32_t kPciMemory = 0x40000000;
    static constexpr uint8_t kUartIrq = 10, kPciIrq = 32;

    Machine(Vm& vm, Console& console, PciBus& pci, uint32_t harts);
    // Puts the kernel, the initial RAM disk and the device tree into memory, and hart 0 at the entry; prints why not.
    bool load(const Image& kernel, const Image& initrd, const char* cmdline);
    Stop run();
    void stop(Stop why); // from any thread; the first reason counts
    bool stopped() const { return __atomic_load_n(&_stop, __ATOMIC_RELAXED) != Stop::kNone; }

    uint32_t harts() const { return static_cast<uint32_t>(_harts.size()); }
    Hart& hart(uint32_t i) { return *_harts[i]; }

    // For the harts: a load or store of a device, or of nothing; console output of the SBI
    uint64_t device(uint64_t gpa, bool write, uint32_t bytes, uint64_t v);
    void console_write(const uint8_t* p, size_t n);

    void message(uint64_t, uint32_t) override {} // there is no controller for message-signaled interrupts
    void lines_changed() override;

private:
    std::vector<uint8_t> device_tree(const char* cmdline, uint64_t initrd, uint64_t initrd_bytes) const;
    void update_lines(); // with the mutex

    Vm& _vm;
    Console& _console;
    PciBus& _pci;
    std::vector<std::unique_ptr<Hart>> _harts;
    Mutex _mutex; // for the devices below
    Plic _plic;
    Uart _uart{_console, false};
    Waker _waker; // of the thread of the console
    bool _full = false; // input waits for room in the UART
    Stop _stop = Stop::kNone;
};

} // namespace vrtl
