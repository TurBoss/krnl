// I/O APIC: interrupt lines with the trigger mode and polarity of each
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "acpi.h"
#include "../../kern/spinlock.h"

namespace hal::x86 {

// Interrupt numbers below 16 are ISA interrupts, which the MADT may move to other lines, higher ones are the line.
class IoApic {
public:
    static constexpr uint32_t kLines = 24, kFirstVector = 0x20;

    // Masks all lines except that of the timer, interrupt 0.
    void init(uintptr_t base, const AcpiInfo& acpi, uint32_t apic_id) {
        regs_ = reinterpret_cast<volatile uint32_t*>(base);
        acpi_ = &acpi;
        for (uint32_t line = 0; line < kLines; ++line) {
            low_[line] = kMasked | (kFirstVector + line);
            write(kTable + line * 2u + 1u, apic_id << 24);
            write(kTable + line * 2u, low_[line]);
        }
        for (uint32_t irq = kLines - 1; irq; --irq) // a moved ISA interrupt has priority on its line
            if (const uint32_t line = line_of(irq); line < kLines) low_[line] = kMasked | (kFirstVector + irq) | ioapic_line_mode(acpi, irq);
        if (const uint32_t line = line_of(0); line < kLines) write(kTable + line * 2u, low_[line] = kFirstVector);
    }

    bool active() const { return regs_ != nullptr; }

    bool open(uint32_t irq) { return set(irq, kMasked, 0); }
    void mask(uint32_t irq) { (void)set(irq, 0, kMasked); }

    // The interrupt number of a line, 0 when it is out of reach or the timer's.
    uint32_t irq_of(uint32_t line) const {
        if (line >= kLines || line == line_of(0)) return 0;
        for (uint32_t irq = 1; irq < 16; ++irq) if (line_of(irq) == line) return irq;
        return line < 16 ? 0 : line;
    }

    // Leaves lines alone that the MADT describes.
    void set_mode(uint32_t irq, bool level, bool low) {
        if (irq < 16 && acpi_->iso_flags[irq]) return;
        (void)set(irq, kLevel | kLow, (level ? kLevel : 0u) | (low ? kLow : 0u));
    }

private:
    static constexpr uint32_t kTable = 0x10, kLow = 1u << 13, kLevel = 1u << 15, kMasked = 1u << 16;

    uint32_t line_of(uint32_t irq) const { return irq < 16 ? acpi_->iso_gsi[irq] : irq; }

    void write(uint32_t reg, uint32_t v) {
        regs_[0] = reg;
        regs_[4] = v;
    }

    bool set(uint32_t irq, uint32_t clear, uint32_t bits) {
        const uint32_t line = irq < kLines ? line_of(irq) : kLines;
        if (line >= kLines) return false;
        kern::SpinLockGuard guard(lock_); // a register takes two accesses, and interrupts arrive outside the kernel lock
        low_[line] = (low_[line] & ~clear) | bits;
        write(kTable + line * 2u, low_[line]);
        return true;
    }

    volatile uint32_t* regs_ = nullptr;
    const AcpiInfo* acpi_ = nullptr;
    uint32_t low_[kLines]{}; // low half of the redirection entries
    kern::SpinLock lock_;
};

} // namespace hal::x86
