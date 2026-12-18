// Generic AGP GART bridge discovery, capability negotiation, and page-table preparation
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
constexpr uint32_t kRate4x    = 1u << 2; // AGP 2.0 4x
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

struct AgpMode {
    uint8_t rate = 0;       // 1, 2, 4, or 8
    bool    sba = false;    // Side-Band Addressing
    bool    fw = false;     // Fast Writes
    bool    agp3 = false;   // AGP 3.0 signaling
    uint8_t rq_depth = 0;   // Negotiated request queue depth (0..255)
    uint32_t cmd_word = 0;  // Ready-to-write AGP_COMMAND dword (with kEnable)
};

struct AgpBridge {
    bool        present = false;
    bool        gart_ready = false;
    Chipset     chipset = Chipset::kNone;
    const char* name = nullptr;
    uint32_t    bdf = 0;
    uint16_t    vendor = 0;
    uint16_t    device = 0;
    uint64_t    aper_pa = 0;
    uint64_t    aper_size = 0;
    // GART page table (allocated by alloc_gart)
    uint32_t*   gart_table = nullptr;
    uint64_t    gart_pa = 0;
    uint32_t    gart_bytes = 0;
    uint32_t    num_pages = 0;
    uintptr_t   scratch_va = 0;
    uint64_t    scratch_pa = 0;
};

// Scan /dev/pci for a supported AGP host bridge and read its aperture BAR0.
bool probe(abi::IoRing& ring, AgpBridge* out);

// Negotiate highest common AGP rate/SBA/FW/RQ between bridge and GPU AGP_STATUS dwords.
AgpMode negotiate(uint32_t bridge_status, uint32_t dev_status);

// Allocate a < 4 GiB contiguous GART page table and scratch page for the bridge aperture.
bool alloc_gart(abi::IoRing& ring, AgpBridge* b);

// Bind/unbind 4 KiB physical pages into the GART aperture and flush chipset GART TLB.
bool bind_pages(abi::IoRing& ring, AgpBridge* b, uint32_t pg_start, const uint64_t* phys_addrs, uint32_t count);
bool unbind_pages(abi::IoRing& ring, AgpBridge* b, uint32_t pg_start, uint32_t count);
void flush_tlb(abi::IoRing& ring, const AgpBridge* b);

// Release GART table and scratch page allocations.
void release(abi::IoRing& ring, AgpBridge* b);

} // namespace fb::agp
