// Hardware random number generators of the BCM2835 to BCM2711, at the same address in the peripherals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

namespace hal::bcm {

constexpr uint32_t kRngOffset = 0x104000u;

// Registers: Linux drivers/char/hw_random/bcm2835-rng.c:16-31 and iproc-rng200.c:21-46
struct Rng {
    uintptr_t base = 0;
    bool rng200 = false; // BCM2711

    void init() const {
        if (rng200) return enable200();
        reg(kStatus) = kWarmUp; // the first numbers are less random
        reg(kControl) = 1u;
    }

    // Soon after init() there are none yet.
    bool get(uint64_t* out) const {
        uint64_t v = 0;
        for (uint32_t word = 0; word < 2u; ++word) {
            uint32_t tries = 0;
            while (!available()) if (++tries > kTries) return false;
            v = v << 32 | reg(rng200 ? kData200 : kData);
        }
        *out = v;
        return true;
    }

private:
    static constexpr uint32_t kControl = 0x00u, kStatus = 0x04u, kData = 0x08u, kWarmUp = 0x40000u;
    static constexpr uint32_t kReset200 = 0x04u, kGenReset200 = 0x08u, kFault200 = 0x18u, kData200 = 0x20u, kCount200 = 0x24u;
    static constexpr uint32_t kFaults = 1u << 31 | 1u << 5; // lock-out after failures, failed self test
    static constexpr uint32_t kTries = 2000u;

    volatile uint32_t& reg(uint32_t off) const { return *reinterpret_cast<volatile uint32_t*>(base + off); }

    void enable200() const { reg(kControl) = (reg(kControl) & ~0x1FFFu) | 1u; }

    bool available() const {
        if (!rng200) return reg(kStatus) >> 24 != 0u;
        if (reg(kFault200) & kFaults) {
            reg(kControl) = reg(kControl) & ~0x1FFFu;
            reg(kFault200) = ~0u;
            reg(kGenReset200) = 1u;
            reg(kReset200) = 1u;
            reg(kReset200) = 0u;
            reg(kGenReset200) = 0u;
            enable200();
            return false;
        }
        return (reg(kCount200) & 0xFFu) != 0u;
    }
};

} // namespace hal::bcm
