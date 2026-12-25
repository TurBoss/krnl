// Interrupt controllers of the BCM2835 to BCM2837 (Raspberry Pi 0 to 3)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

namespace hal::bcm {

inline uint32_t intc_r(uintptr_t a) { return *reinterpret_cast<const volatile uint32_t*>(a); }
inline void intc_w(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = v; }

// The controller behind the peripherals. Interrupts 0 to 63 are those of the VideoCore, 64 to 71 the ARM ones ("basic"),
// as hal::fdt numbers them. Offsets: BCM2835 ARM Peripherals 7.5, Linux drivers/irqchip/irq-bcm2835.c:63-90
struct Bcm2835Intc {
    static constexpr uint32_t kLines = 72u;
    uintptr_t base = 0; // of the registers, ARM physical 0xB200 in the peripherals

    static constexpr uint32_t kBasicPending = 0x00u, kFiqControl = 0x0Cu, kBasicMask = 0xFFu;
    static uint32_t bank(uint32_t irq) { return irq < 64u ? irq / 32u : 2u; }
    static constexpr uint32_t kPending[] = {0x04u, 0x08u, kBasicPending}, kEnable[] = {0x10u, 0x14u, 0x18u}, kDisable[] = {0x1Cu, 0x20u, 0x24u};

    void init() const {
        intc_w(base + kFiqControl, 0u);
        for (const uint32_t reg : kDisable) intc_w(base + reg, ~0u);
    }
    bool enable(uint32_t irq) const {
        if (irq >= kLines) return false;
        intc_w(base + kEnable[bank(irq)], 1u << irq % 32u);
        return true;
    }
    void disable(uint32_t irq) const { intc_w(base + kDisable[bank(irq)], 1u << irq % 32u); }

    // fn(irq) for each pending one, masked until the next enable(): the lines are levels
    template <class Fn>
    void take(Fn&& fn) const {
        for (uint32_t b = 0; b < 3u; ++b) {
            uint32_t bits = intc_r(base + kPending[b]);
            if (b == 2u) bits &= kBasicMask; // the others repeat the banks
            for (; bits; bits &= bits - 1u) {
                const uint32_t irq = b * 32u + static_cast<uint32_t>(__builtin_ctz(bits));
                disable(irq);
                fn(irq);
            }
        }
    }
};

// The controller of the cores of the BCM2836 and BCM2837 at 0x40000000: their timers, mailboxes and the way to the one
// above. QA7 Quad-A7 core, Linux include/linux/irqchip/irq-bcm2836.h
struct Bcm2836Local {
    uintptr_t base = 0;

    static constexpr uint32_t kControl = 0x00u, kPrescaler = 0x08u, kGpuRouting = 0x0Cu, kTimerControl = 0x40u, kMailboxControl = 0x50u,
                              kIrqSource = 0x60u, kMailboxSet = 0x80u, kMailboxClear = 0xC0u;
    static constexpr uint32_t kTimerSecure = 1u << 0, kTimer = 1u << 1, kTimerVirtual = 1u << 3, kMailbox0 = 1u << 4, kGpu = 1u << 8; // of kIrqSource

    // The counter runs from the 19.2 MHz crystal; the peripherals interrupt core 0.
    void init() const {
        intc_w(base + kControl, 0u);
        intc_w(base + kPrescaler, 0x80000000u);
        intc_w(base + kGpuRouting, 0u);
    }
    // Physical timer, secure or not as the core runs, and mailbox 0 of this core
    void init_cpu(uint32_t cpu) const {
        intc_w(base + kMailboxClear + cpu * 16u, ~0u);
        intc_w(base + kTimerControl + cpu * 4u, kTimerSecure | kTimer);
        intc_w(base + kMailboxControl + cpu * 4u, 1u);
    }
    // Of guests: on the core itself, so nobody else writes the register
    void enable_virtual_timer(uint32_t cpu, bool on) const {
        const uintptr_t at = base + kTimerControl + cpu * 4u;
        const uint32_t v = intc_r(at);
        intc_w(at, on ? v | kTimerVirtual : v & ~kTimerVirtual);
    }
    uint32_t pending(uint32_t cpu) const { return intc_r(base + kIrqSource + cpu * 4u); }
    // A core that waits in the firmware jumps to the physical address it finds in its mailbox 3.
    void start_cpu(uint32_t cpu, uint32_t entry) const { intc_w(base + kMailboxSet + 12u + cpu * 16u, entry); }
    void send_ipi(uint32_t cpu) const { intc_w(base + kMailboxSet + cpu * 16u, 1u); }
    void ack_ipi(uint32_t cpu) const { intc_w(base + kMailboxClear + cpu * 16u, ~0u); }
};

} // namespace hal::bcm
