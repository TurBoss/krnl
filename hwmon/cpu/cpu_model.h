// x86 CPU model description shared by the intel-temp and amd-temp decode logic
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hwmon::cpu {

enum class Vendor : uint8_t { kOther, kIntel, kAmd, kHygon };

struct CpuModel {
    Vendor   vendor = Vendor::kOther;
    uint32_t family = 0;
    uint32_t model = 0;
    uint32_t stepping = 0;
    uint32_t leaf6_eax = 0;   // CPUID.06H:EAX thermal and power management
    uint32_t ext1_ebx = 0;    // CPUID.80000001H:EBX (AMD package type)
    bool     hypervisor = false;
    char     brand[49]{};     // CPUID.80000002H..4H model name, leading blanks removed

    uint32_t vfm() const { return (family << 8) | model; }
};

// strstr() for the model name tables.
inline bool contains(const char* hay, const char* needle) {
    for (; *hay; ++hay) {
        size_t i = 0;
        while (needle[i] && hay[i] == needle[i]) ++i;
        if (!needle[i]) return true;
    }
    return !*needle;
}

} // namespace hwmon::cpu
