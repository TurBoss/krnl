// DEC Alpha SRM HWRPB (Hardware Restart Parameter Block) and EV56/EV6 CPU detection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "hal/hal.h"

namespace alpha {

// Architectural SRM HWRPB address (physical 0x10000 on SRM, 0x18000 on QEMU palcode).
constexpr uint64_t kHwrpbPa      = 0x0000000000010000ULL;
constexpr uint64_t kHwrpbMagicLe = 0x0000004250525748ULL; // "HWRPB\0\0\0" (DEC SRM)
constexpr uint64_t kHwrpbMagicBe = 0x4857525042000000ULL; // QEMU palcode-clipper

// HWRPB sys_type values (DEC Alpha System Reference Manual).
constexpr uint64_t kSysEb164   = 26ULL; // EB164 / PC164 / AlphaPC 164LX / AlphaPC 164SX
constexpr uint64_t kSysTsunami = 34ULL; // DP264 / Clipper / DS10 / DS20 / XP1000 / Webbrick
constexpr uint64_t kSysTitan   = 38ULL; // Titan / DS25 / ES45

// ST_DEC_EB164 sys_variation[15:10] subtypes.
constexpr uint64_t kEb164VarEb164 = 0ULL;
constexpr uint64_t kEb164VarPc164 = 1ULL;
constexpr uint64_t kEb164Var164Lx = 2ULL; // Compaq / Digital AlphaPC 164LX (EV56 + 21174 Pyxis)
constexpr uint64_t kEb164Var164Sx = 3ULL; // Compaq / Digital AlphaPC 164SX (PCA56 + 21174 Pyxis)

// ST_DEC_TSUNAMI sys_variation[15:10] subtypes.
constexpr uint64_t kTsunamiVarDp264   = 1ULL;
constexpr uint64_t kTsunamiVarMonet   = 4ULL;
constexpr uint64_t kTsunamiVarClipper = 5ULL;
constexpr uint64_t kTsunamiVarWebbrick = 7ULL;

enum class Chipset : uint8_t {
    kTyphoon, // 21272 Tsunami/Typhoon/Titan (EV6: Clipper, DP264, DS10/DS20, XP1000)
    kPyxis,   // 21174 Pyxis / CIA family (EV56: AlphaPC 164LX, 164SX)
};

struct Hwrpb {
    uint64_t phys_addr;        // 0x00
    uint64_t id;               // 0x08: "HWRPB\0\0\0"
    uint64_t revision;         // 0x10
    uint64_t size;             // 0x18
    uint64_t cpuid;            // 0x20
    uint64_t pagesize;         // 0x28: 8192
    uint64_t pa_bits;          // 0x30: 40 (EV56) or 43/44 (EV6)
    uint64_t max_asn;          // 0x38
    char     ssn[16];          // 0x40: system serial number
    uint64_t sys_type;         // 0x50
    uint64_t sys_variation;    // 0x58
    uint64_t sys_revision;     // 0x60
    uint64_t intr_freq;        // 0x68: interval clock Hz * 4096
    uint64_t cycle_freq;       // 0x70: CPU cycle counter Hz
    uint64_t vptb;             // 0x78
    uint64_t res1;             // 0x80
    uint64_t tbhb_offset;      // 0x88
    uint64_t nr_processors;    // 0x90
    uint64_t processor_size;   // 0x98
    uint64_t processor_offset; // 0xA0
    uint64_t ctb_nr;           // 0xA8
    uint64_t ctb_size;         // 0xB0
    uint64_t ctbt_offset;      // 0xB8
    uint64_t crb_offset;       // 0xC0
    uint64_t mddt_offset;      // 0xC8
};
static_assert(offsetof(Hwrpb, sys_type) == 0x50);
static_assert(offsetof(Hwrpb, intr_freq) == 0x68);
static_assert(offsetof(Hwrpb, mddt_offset) == 0xC8);

struct MemCluster {
    uint64_t start_pfn;
    uint64_t numpages;
    uint64_t numtested;
    uint64_t bitmap_va;
    uint64_t bitmap_pa;
    uint64_t bitmap_chksum;
    uint64_t usage; // 0 = OS-usable RAM, 1 = console/PALcode, 2 = NVRAM
};
static_assert(sizeof(MemCluster) == 56);

struct MemDescTable {
    uint64_t   checksum;
    uint64_t   imp_data_pa;
    uint64_t   numclusters;
    MemCluster clusters[1];
};

// Architectural Alpha CPU identification via implver + amask.
// implver: 0 = EV4, 1 = EV5/EV56/PCA56, 2 = EV6/EV67/EV68.
inline uint64_t cpu_implver() {
    uint64_t v = 0;
    asm volatile("implver %0" : "=r"(v));
    return v;
}

// amask: bit = 0 means extension is supported; bit = 1 means unsupported.
// bit 0 = BWX (EV56+), bit 1 = FIX (EV6+), bit 2 = CIX (EV67+), bit 8 = MVI (PCA56/EV6+).
inline uint64_t cpu_amask(uint64_t query = 0x107ULL) {
    uint64_t res = 0;
    asm volatile("amask %1, %0" : "=r"(res) : "r"(query));
    return res;
}

inline bool cpu_has_bwx() { return (cpu_amask(1ULL) & 1ULL) == 0; }
inline bool cpu_is_ev6()  { return cpu_implver() >= 2ULL; }

inline const char* cpu_model_name() {
    const uint64_t iv = cpu_implver();
    const uint64_t am = cpu_amask(0x107ULL);
    if (iv == 0ULL) return "EV4 (21064)";
    if (iv == 1ULL) {
        if ((am & 0x101ULL) == 0ULL) return "PCA56 (21164PC)";
        if ((am & 0x001ULL) == 0ULL) return "EV56 (21164A)";
        return "EV5 (21164)";
    }
    if (iv >= 2ULL) {
        if ((am & 0x004ULL) == 0ULL) return "EV67/EV68 (21264A)";
        return "EV6 (21264)";
    }
    return "Alpha";
}

inline bool valid_hwrpb(const Hwrpb* h, uint64_t expected_pa) {
    return h && h->phys_addr == expected_pa &&
           (h->id == kHwrpbMagicLe || h->id == kHwrpbMagicBe) &&
           h->pagesize == 8192ULL && h->size >= sizeof(Hwrpb) && h->size <= 65536ULL;
}

// Locate and validate the SRM HWRPB in KSEG low physical RAM (never faults on unmapped VAs).
inline const Hwrpb* find_hwrpb(uint64_t kseg_base) {
    const auto* std_h = reinterpret_cast<const Hwrpb*>(kseg_base | kHwrpbPa);
    if (valid_hwrpb(std_h, kHwrpbPa)) return std_h;
    for (uint64_t pa = 0; pa < 0x300000ULL; pa += 8192ULL) {
        const auto* h = reinterpret_cast<const Hwrpb*>(kseg_base | pa);
        if (valid_hwrpb(h, pa)) return h;
    }
    return nullptr;
}

inline Chipset detect_chipset(const Hwrpb* h) {
    if (h) {
        if (h->sys_type == kSysEb164) return Chipset::kPyxis;
        if (h->sys_type == kSysTsunami || h->sys_type == kSysTitan) return Chipset::kTyphoon;
    }
    // Fallback when booted without HWRPB: compile-time platform default, or CPU family.
#ifdef KRNL_ALPHA_164LX
    return Chipset::kPyxis;
#else
    return cpu_is_ev6() ? Chipset::kTyphoon : Chipset::kPyxis;
#endif
}

inline const char* platform_name(const Hwrpb* h, Chipset chipset) {
    if (h) {
        const uint64_t var = (h->sys_variation >> 10) & 0x3Fu;
        if (h->sys_type == kSysEb164) {
            if (var == kEb164Var164Lx) return "164lx";
            if (var == kEb164Var164Sx) return "164sx";
            if (var == kEb164VarPc164) return "pc164";
            return "eb164";
        }
        if (h->sys_type == kSysTsunami) {
            if (var == kTsunamiVarClipper) return "clipper";
            if (var == kTsunamiVarDp264)   return "dp264";
            if (var == kTsunamiVarMonet)   return "monet";
            if (var == kTsunamiVarWebbrick) return "webbrick";
            return "tsunami";
        }
        if (h->sys_type == kSysTitan) return "titan";
    }
    return chipset == Chipset::kPyxis ? "164lx" : "clipper";
}

inline uint64_t clock_hz_from_hwrpb(const Hwrpb* h) {
    if (h && h->intr_freq >= 4096ULL) {
        const uint64_t hz = (h->intr_freq + 2048ULL) / 4096ULL;
        if (hz >= 64ULL && hz <= 8192ULL) return hz;
    }
    return 1024ULL;
}

// Collect OS-usable RAM regions above `min_pa` from HWRPB MDDT.
inline uint32_t collect_mem_regions(const Hwrpb* h, uint64_t min_pa, hal::MemRegion* out, uint32_t cap) {
    if (!h || !h->mddt_offset || h->mddt_offset >= 0x100000ULL) return 0;
    const auto* mddt = reinterpret_cast<const MemDescTable*>(reinterpret_cast<const uint8_t*>(h) + h->mddt_offset);
    const uint64_t n = mddt->numclusters;
    if (n == 0 || n > 64ULL) return 0;

    uint32_t count = 0;
    for (uint64_t i = 0; i < n && count < cap; ++i) {
        const MemCluster& c = mddt->clusters[i];
        if (c.usage != 0 || c.numpages == 0) continue;
        uint64_t base = c.start_pfn * 8192ULL;
        const uint64_t end = base + c.numpages * 8192ULL;
        if (end <= min_pa) continue;
        if (base < min_pa) base = min_pa;
        // Keep within direct-mapped DMA window (2 GiB) for now.
        constexpr uint64_t kMaxDmaRam = 0x80000000ULL;
        if (base >= kMaxDmaRam) continue;
        const uint64_t clipped_end = end > kMaxDmaRam ? kMaxDmaRam : end;
        if (clipped_end <= base) continue;
        out[count++] = hal::MemRegion{
            .base = base,
            .size = clipped_end - base,
            .kind = hal::kMemUsable,
            .reserved = 0,
        };
    }
    return count;
}

} // namespace alpha
