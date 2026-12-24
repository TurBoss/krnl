// AGP host bridge discovery and the client of the kernel's GART (kDevMapAgpGart)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/pci.h"
#include "common/ring_client.h"

namespace fb::agp {

// PCI AGP Capability (ID 0x02) register offsets
constexpr uint8_t kCapStatus = 0x04u;
constexpr uint8_t kCapCmd    = 0x08u;

// AGP Status / Command bits
constexpr uint32_t kRate1x    = 1u << 0; // AGP 2.0 1x (or AGP 3.0 4x when kMode30 set)
constexpr uint32_t kRate2x    = 1u << 1; // AGP 2.0 2x (or AGP 3.0 8x when kMode30 set)
constexpr uint32_t kRate4x    = 1u << 2; // AGP 2.0 4x (reserved when kMode30 set)
constexpr uint32_t kMode30    = 1u << 3; // AGP 3.0 mode
constexpr uint32_t kFastWrite = 1u << 4;
constexpr uint32_t kEnable    = 1u << 8;
constexpr uint32_t kSba       = 1u << 9;
constexpr uint32_t kRqMask    = 0xFF000000u;

enum class Chipset : uint8_t {
    kNone = 0,
    kAli,   // ALi M1541 Aladdin V / M1621 / M1647
    kIntel, // Intel 440LX / 440BX / 440GX / i815 / i845 / i865
    kVia,   // VIA Apollo MVP3 / Pro133 / KT133 / KT266 / KT400
    kAmd,   // AMD-751 Irongate / AMD-761
    kSis,   // SiS 530 / 630 / 735 / 645
};

struct AgpBridge {
    bool        present = false;
    Chipset     chipset = Chipset::kNone;
    const char* name = nullptr;
    uint32_t    bdf = 0;
    uint16_t    vendor = 0;
    uint16_t    device = 0;
    uint64_t    aper_pa = 0;   // probe: BAR0; enable: the aperture's bus address, 0 = no CPU view, bus addresses only
    uint64_t    aper_size = 0;
    // Set by enable: the kernel holds the GART for the display device dev_bdf
    bool        on = false;
    uint32_t    dev_bdf = 0;
    uint32_t    command = 0; // AGP command the kernel wrote to bridge and device
};

// Scan /dev/pci for a supported AGP host bridge and read its aperture BAR0.
bool probe(abi::IoRing& ring, AgpBridge* out);

// The kernel's GART for the bound display device dev_bdf: translation on, AGP enabled with the best mode both ends
// support within `mode` (AGP command bits, 0 = any; with both ends in AGP 3.0 mode kRate1x is 4x and kRate2x 8x).
// Fills aper_pa, aper_size and command. No probe needed: the kernel finds the chipset.
bool enable(abi::IoRing& ring, AgpBridge* b, uint32_t dev_bdf, uint32_t mode = 0);

// Aperture pages [page, page + count) to pages of shared memory shm from shm_page on, which the caller pinned for DMA
bool bind(abi::IoRing& ring, const AgpBridge* b, uint32_t page, uint32_t shm, uint64_t shm_page, uint32_t count);
bool unbind(abi::IoRing& ring, const AgpBridge* b, uint32_t page, uint32_t count);

// Everything unbound, AGP and translation off
void disable(abi::IoRing& ring, AgpBridge* b);

} // namespace fb::agp
