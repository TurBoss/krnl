// Apple Silicon DART IOMMU driver: t8020/t8103 (M1), t6000 (M1 Pro/Max/Ultra), t8110 (M2)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace hal::apple {

enum class DartType : uint8_t {
    kT8020 = 0, // M1 (t8103/t8020): 16 streams, 4 TTBRs/stream, 36-bit PA
    kT6000 = 1, // M1 Pro/Max/Ultra (t6000): 16 streams, 4 TTBRs/stream, 42-bit PA + subpage prot
    kT8110 = 2, // M2/M2 Pro/Max/Ultra (t8110): up to 256 streams, 1 TTBR/stream, 42-bit PA + subpage prot
};

// DART PTE mapping flags passed to map_page() / format_pte().
inline constexpr uint32_t kDartProtRead     = 1u << 0;
inline constexpr uint32_t kDartProtWrite    = 1u << 1;
inline constexpr uint32_t kDartProtUncached = 1u << 2;

struct DartPageAlloc {
    void* ctx = nullptr;
    // Allocate a zeroed page of `page_size` bytes, returning its physical address (0 on failure).
    uint64_t (*alloc_page)(void* ctx, size_t page_size) = nullptr;
    // Convert a physical address to a CPU-accessible pointer.
    void* (*phys_to_virt)(void* ctx, uint64_t phys) = nullptr;
};

struct AppleDart {
    // Common parameter registers
    static constexpr uint32_t kParams1 = 0x00u;
    static constexpr uint32_t kParams2 = 0x04u;
    static constexpr uint32_t kParams3 = 0x08u; // t8110
    static constexpr uint32_t kParams4 = 0x0Cu; // t8110

    // t8020 / t6000 register offsets
    static constexpr uint32_t kT8020StreamCmd    = 0x20u;
    static constexpr uint32_t kT8020StreamSelect = 0x34u;
    static constexpr uint32_t kT8020Error        = 0x40u;
    static constexpr uint32_t kT8020ErrorAddrLo  = 0x50u;
    static constexpr uint32_t kT8020ErrorAddrHi  = 0x54u;
    static constexpr uint32_t kT8020TcrBase      = 0x100u; // + 4 * sid
    static constexpr uint32_t kT8020TtbrBase     = 0x200u; // + 16 * sid + 4 * idx

    static constexpr uint32_t kT8020CmdInvalidate = 1u << 20;
    static constexpr uint32_t kT8020CmdBusy       = 1u << 2;
    static constexpr uint32_t kT8020TcrTranslate  = 1u << 7;
    static constexpr uint32_t kT8020TcrBypassDart = 1u << 8;
    static constexpr uint32_t kT8020TcrBypassDapf = 1u << 12;
    static constexpr uint32_t kT8020TtbrValid     = 1u << 31;

    // t8110 register offsets
    static constexpr uint32_t kT8110TlbCmd        = 0x80u;
    static constexpr uint32_t kT8110Error         = 0x100u;
    static constexpr uint32_t kT8110ErrorMask     = 0x104u;
    static constexpr uint32_t kT8110ErrorAddrLo   = 0x170u;
    static constexpr uint32_t kT8110ErrorAddrHi   = 0x174u;
    static constexpr uint32_t kT8110EnableStreams = 0xC00u; // 8 x 32-bit words (256 streams)
    static constexpr uint32_t kT8110TcrBase       = 0x1000u; // + 4 * sid
    static constexpr uint32_t kT8110TtbrBase      = 0x1400u; // + 4 * sid

    static constexpr uint32_t kT8110TlbCmdBusy     = 1u << 31;
    static constexpr uint32_t kT8110TlbOpFlushAll  = 0u << 20;
    static constexpr uint32_t kT8110TlbOpFlushSid  = 1u << 20;
    static constexpr uint32_t kT8110TcrTranslate   = 1u << 0;
    static constexpr uint32_t kT8110TcrBypassDart  = 1u << 1;
    static constexpr uint32_t kT8110TcrBypassDapf  = 1u << 2;
    static constexpr uint32_t kT8110TtbrValid      = 1u << 0;
    static constexpr uint32_t kT8110TtbrAddrShift  = 2u; // (phys >> 14) << 2

    // PTE bit fields
    static constexpr uint64_t kPteValid            = 0x3ULL;       // Valid L1/L2 entry
    static constexpr uint64_t kPteUncached         = 1ULL << 5;    // Non-coherent / uncached
    static constexpr uint64_t kPteNoWrite          = 1ULL << 7;    // Write protect
    static constexpr uint64_t kPteNoRead           = 1ULL << 8;    // Read protect
    static constexpr uint64_t kPteT8020PaMask      = 0x0000000FFFFFF000ULL; // Bits [35:12]
    static constexpr uint64_t kPteT6000PaMask      = 0x0000003FFFFFFF00ULL; // Bits [37:8] (4K/16K PA >> 4)
    static constexpr uint64_t kPteSubpageEndFull   = 0xFFFULL << 40;        // SP_END [51:40] = full page
    static constexpr uint32_t kPteT6000PaShift     = 4u;

    uintptr_t base        = 0;
    DartType  type        = DartType::kT8020;
    uint32_t  page_size   = 16384u;
    uint32_t  page_shift  = 14u;
    uint32_t  max_streams = 16u;
    uint32_t  ttbr_count  = 4u;

    static uint32_t rd32(uintptr_t addr) {
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
    }

    static void wr32(uintptr_t addr, uint32_t val) {
        *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
    }

    static uint64_t rd_pte(const uint64_t* slot) {
        return abi::le64_to_cpu(*slot);
    }

    static void wr_pte(uint64_t* slot, uint64_t pte) {
        *slot = abi::cpu_to_le64(pte);
    }

    bool active() const { return base != 0; }
    bool uses_dart2_pte() const { return type == DartType::kT6000 || type == DartType::kT8110; }
    uint32_t level_bits() const { return page_shift - 3u; }
    uint32_t entries_per_table() const { return 1u << level_bits(); }

    void init(uintptr_t reg_base, DartType dart_type, uint32_t pg_size = 16384u) {
        base = reg_base;
        type = dart_type;
        page_size = (pg_size == 4096u) ? 4096u : 16384u;
        page_shift = (page_size == 4096u) ? 12u : 14u;

        if (type == DartType::kT8110) {
            const uint32_t p4 = rd32(base + kParams4);
            const uint32_t reported = p4 & 0x1FFu;
            max_streams = (reported > 0u && reported <= 256u) ? reported : 256u;
            ttbr_count = 1u;
        } else {
            max_streams = 16u;
            ttbr_count = 4u;
        }
        clear_error();
    }

    uint32_t tcr_offset(uint32_t sid) const {
        return (type == DartType::kT8110) ? (kT8110TcrBase + 4u * sid) : (kT8020TcrBase + 4u * sid);
    }

    uint32_t ttbr_offset(uint32_t sid, uint32_t idx) const {
        if (type == DartType::kT8110) return kT8110TtbrBase + 4u * sid;
        return kT8020TtbrBase + 16u * sid + 4u * idx;
    }

    uint32_t format_ttbr(uint64_t l1_phys) const {
        if (type == DartType::kT8110) {
            return static_cast<uint32_t>(((l1_phys >> 14) << kT8110TtbrAddrShift) | kT8110TtbrValid);
        }
        const uint32_t shift = (type == DartType::kT6000) ? 14u : 12u;
        return static_cast<uint32_t>((l1_phys >> shift) & 0x7FFFFFFFu) | kT8020TtbrValid;
    }

    uint64_t ttbr_to_phys(uint32_t ttbr) const {
        if (type == DartType::kT8110) {
            if ((ttbr & kT8110TtbrValid) == 0u) return 0u;
            return static_cast<uint64_t>(ttbr >> kT8110TtbrAddrShift) << 14;
        }
        if ((ttbr & kT8020TtbrValid) == 0u) return 0u;
        const uint32_t shift = (type == DartType::kT6000) ? 14u : 12u;
        return static_cast<uint64_t>(ttbr & 0x7FFFFFFFu) << shift;
    }

    uint64_t format_pte(uint64_t phys, uint32_t flags, bool is_leaf = true) const {
        uint64_t pte = kPteValid;
        if (uses_dart2_pte()) {
            pte |= (phys >> kPteT6000PaShift) & kPteT6000PaMask;
            if (is_leaf) pte |= kPteSubpageEndFull;
        } else {
            pte |= phys & kPteT8020PaMask;
        }
        if (is_leaf) {
            if ((flags & kDartProtRead) == 0u) pte |= kPteNoRead;
            if ((flags & kDartProtWrite) == 0u) pte |= kPteNoWrite;
            if ((flags & kDartProtUncached) != 0u) pte |= kPteUncached;
        }
        return pte;
    }

    uint64_t pte_to_phys(uint64_t pte) const {
        if ((pte & 1ULL) == 0u) return 0u;
        if (uses_dart2_pte()) {
            return (pte & kPteT6000PaMask) << kPteT6000PaShift;
        }
        return pte & kPteT8020PaMask;
    }

    void enable_stream_bit(uint32_t sid, bool enable) const {
        if (type != DartType::kT8110 || sid >= max_streams) return;
        const uintptr_t reg = base + kT8110EnableStreams + (sid / 32u) * 4u;
        const uint32_t bit = 1u << (sid & 31u);
        const uint32_t cur = rd32(reg);
        wr32(reg, enable ? (cur | bit) : (cur & ~bit));
    }

    bool enable_bypass(uint32_t sid) const {
        if (!active() || sid >= max_streams) return false;
        for (uint32_t i = 0; i < ttbr_count; ++i) wr32(base + ttbr_offset(sid, i), 0u);
        if (type == DartType::kT8110) {
            enable_stream_bit(sid, true);
            wr32(base + tcr_offset(sid), kT8110TcrBypassDart | kT8110TcrBypassDapf);
        } else {
            wr32(base + tcr_offset(sid), kT8020TcrBypassDart | kT8020TcrBypassDapf);
        }
        flush_tlb(sid);
        return true;
    }

    void enable_bypass_all() const {
        if (!active()) return;
        for (uint32_t sid = 0; sid < max_streams; ++sid) {
            for (uint32_t i = 0; i < ttbr_count; ++i) wr32(base + ttbr_offset(sid, i), 0u);
            if (type == DartType::kT8110) {
                enable_stream_bit(sid, true);
                wr32(base + tcr_offset(sid), kT8110TcrBypassDart | kT8110TcrBypassDapf);
            } else {
                wr32(base + tcr_offset(sid), kT8020TcrBypassDart | kT8020TcrBypassDapf);
            }
        }
        flush_tlb_all();
    }

    bool enable_translation(uint32_t sid, const uint64_t* l1_phys, uint32_t count) const {
        if (!active() || sid >= max_streams || !l1_phys || count == 0u || count > ttbr_count) return false;
        for (uint32_t i = 0; i < ttbr_count; ++i) {
            const uint32_t val = (i < count && l1_phys[i] != 0u) ? format_ttbr(l1_phys[i]) : 0u;
            wr32(base + ttbr_offset(sid, i), val);
        }
        if (type == DartType::kT8110) {
            enable_stream_bit(sid, true);
            wr32(base + tcr_offset(sid), kT8110TcrTranslate);
        } else {
            wr32(base + tcr_offset(sid), kT8020TcrTranslate);
        }
        flush_tlb(sid);
        return true;
    }

    void disable_stream(uint32_t sid) const {
        if (!active() || sid >= max_streams) return;
        wr32(base + tcr_offset(sid), 0u);
        for (uint32_t i = 0; i < ttbr_count; ++i) wr32(base + ttbr_offset(sid, i), 0u);
        if (type == DartType::kT8110) enable_stream_bit(sid, false);
        flush_tlb(sid);
    }

    // 2-level page table (L1 -> L2) mapping of one page (4 KiB or 16 KiB).
    bool map_page(uint32_t sid, uint64_t iova, uint64_t phys, uint32_t flags, const DartPageAlloc& alloc) const {
        if (!active() || sid >= max_streams || !alloc.alloc_page || !alloc.phys_to_virt) return false;
        const uint64_t align_mask = static_cast<uint64_t>(page_size) - 1u;
        if ((iova & align_mask) != 0u || (phys & align_mask) != 0u) return false;

        const uint32_t lbits = level_bits();
        const uint64_t idx_mask = (1ULL << lbits) - 1u;
        const uint64_t l2_idx = (iova >> page_shift) & idx_mask;
        const uint64_t l1_idx = (iova >> (page_shift + lbits)) & idx_mask;
        const uint64_t ttbr_idx = iova >> (page_shift + 2u * lbits);
        if (ttbr_idx >= ttbr_count) return false;

        const uintptr_t ttbr_reg = base + ttbr_offset(sid, static_cast<uint32_t>(ttbr_idx));
        uint64_t l1_phys = ttbr_to_phys(rd32(ttbr_reg));
        if (l1_phys == 0u) {
            l1_phys = alloc.alloc_page(alloc.ctx, page_size);
            if (l1_phys == 0u) return false;
            wr32(ttbr_reg, format_ttbr(l1_phys));
            if (type == DartType::kT8110) {
                enable_stream_bit(sid, true);
                wr32(base + tcr_offset(sid), kT8110TcrTranslate);
            } else {
                wr32(base + tcr_offset(sid), kT8020TcrTranslate);
            }
        }

        auto* l1 = static_cast<uint64_t*>(alloc.phys_to_virt(alloc.ctx, l1_phys));
        if (!l1) return false;
        uint64_t l2_phys = pte_to_phys(rd_pte(&l1[l1_idx]));
        if (l2_phys == 0u) {
            l2_phys = alloc.alloc_page(alloc.ctx, page_size);
            if (l2_phys == 0u) return false;
            wr_pte(&l1[l1_idx], format_pte(l2_phys, kDartProtRead | kDartProtWrite, false));
        }

        auto* l2 = static_cast<uint64_t*>(alloc.phys_to_virt(alloc.ctx, l2_phys));
        if (!l2) return false;
        wr_pte(&l2[l2_idx], format_pte(phys, flags, true));
        return true;
    }

    bool unmap_page(uint32_t sid, uint64_t iova, const DartPageAlloc& alloc) const {
        if (!active() || sid >= max_streams || !alloc.phys_to_virt) return false;
        const uint64_t align_mask = static_cast<uint64_t>(page_size) - 1u;
        if ((iova & align_mask) != 0u) return false;

        const uint32_t lbits = level_bits();
        const uint64_t idx_mask = (1ULL << lbits) - 1u;
        const uint64_t l2_idx = (iova >> page_shift) & idx_mask;
        const uint64_t l1_idx = (iova >> (page_shift + lbits)) & idx_mask;
        const uint64_t ttbr_idx = iova >> (page_shift + 2u * lbits);
        if (ttbr_idx >= ttbr_count) return false;

        const uint64_t l1_phys = ttbr_to_phys(rd32(base + ttbr_offset(sid, static_cast<uint32_t>(ttbr_idx))));
        if (l1_phys == 0u) return false;
        auto* l1 = static_cast<uint64_t*>(alloc.phys_to_virt(alloc.ctx, l1_phys));
        if (!l1) return false;
        const uint64_t l2_phys = pte_to_phys(rd_pte(&l1[l1_idx]));
        if (l2_phys == 0u) return false;
        auto* l2 = static_cast<uint64_t*>(alloc.phys_to_virt(alloc.ctx, l2_phys));
        if (!l2) return false;
        const bool was_valid = (rd_pte(&l2[l2_idx]) & 1ULL) != 0u;
        wr_pte(&l2[l2_idx], 0u);
        return was_valid;
    }

    bool query_page(uint32_t sid, uint64_t iova, const DartPageAlloc& alloc, uint64_t* out_phys = nullptr) const {
        if (!active() || sid >= max_streams || !alloc.phys_to_virt) return false;
        const uint32_t lbits = level_bits();
        const uint64_t idx_mask = (1ULL << lbits) - 1u;
        const uint64_t l2_idx = (iova >> page_shift) & idx_mask;
        const uint64_t l1_idx = (iova >> (page_shift + lbits)) & idx_mask;
        const uint64_t ttbr_idx = iova >> (page_shift + 2u * lbits);
        if (ttbr_idx >= ttbr_count) return false;

        const uint64_t l1_phys = ttbr_to_phys(rd32(base + ttbr_offset(sid, static_cast<uint32_t>(ttbr_idx))));
        if (l1_phys == 0u) return false;
        auto* l1 = static_cast<uint64_t*>(alloc.phys_to_virt(alloc.ctx, l1_phys));
        if (!l1) return false;
        const uint64_t l2_phys = pte_to_phys(rd_pte(&l1[l1_idx]));
        if (l2_phys == 0u) return false;
        auto* l2 = static_cast<uint64_t*>(alloc.phys_to_virt(alloc.ctx, l2_phys));
        if (!l2) return false;
        const uint64_t pte = rd_pte(&l2[l2_idx]);
        if ((pte & 1ULL) == 0u) return false;
        if (out_phys) *out_phys = pte_to_phys(pte);
        return true;
    }

    void flush_tlb(uint32_t sid) const {
        if (!active() || sid >= max_streams) return;
        if (type == DartType::kT8110) {
            wr32(base + kT8110TlbCmd, kT8110TlbOpFlushSid | (sid & 0xFFu));
            for (uint32_t i = 0; i < 100000u; ++i) {
                if ((rd32(base + kT8110TlbCmd) & kT8110TlbCmdBusy) == 0u) break;
            }
        } else {
            wr32(base + kT8020StreamSelect, 1u << (sid & 31u));
            wr32(base + kT8020StreamCmd, kT8020CmdInvalidate);
            for (uint32_t i = 0; i < 100000u; ++i) {
                if ((rd32(base + kT8020StreamCmd) & kT8020CmdBusy) == 0u) break;
            }
        }
    }

    void flush_tlb_all() const {
        if (!active()) return;
        if (type == DartType::kT8110) {
            wr32(base + kT8110TlbCmd, kT8110TlbOpFlushAll);
            for (uint32_t i = 0; i < 100000u; ++i) {
                if ((rd32(base + kT8110TlbCmd) & kT8110TlbCmdBusy) == 0u) break;
            }
        } else {
            const uint32_t mask = (max_streams >= 32u) ? 0xFFFFFFFFu : ((1u << max_streams) - 1u);
            wr32(base + kT8020StreamSelect, mask);
            wr32(base + kT8020StreamCmd, kT8020CmdInvalidate);
            for (uint32_t i = 0; i < 100000u; ++i) {
                if ((rd32(base + kT8020StreamCmd) & kT8020CmdBusy) == 0u) break;
            }
        }
    }

    void read_error(uint32_t* out_status, uint64_t* out_addr) const {
        if (!active()) return;
        if (type == DartType::kT8110) {
            if (out_status) *out_status = rd32(base + kT8110Error);
            if (out_addr) {
                const uint64_t lo = rd32(base + kT8110ErrorAddrLo);
                const uint64_t hi = rd32(base + kT8110ErrorAddrHi);
                *out_addr = lo | (hi << 32);
            }
        } else {
            if (out_status) *out_status = rd32(base + kT8020Error);
            if (out_addr) {
                const uint64_t lo = rd32(base + kT8020ErrorAddrLo);
                const uint64_t hi = rd32(base + kT8020ErrorAddrHi);
                *out_addr = lo | (hi << 32);
            }
        }
    }

    void clear_error() const {
        if (!active()) return;
        if (type == DartType::kT8110) {
            wr32(base + kT8110Error, rd32(base + kT8110Error));
        } else {
            wr32(base + kT8020Error, rd32(base + kT8020Error));
        }
    }
};

} // namespace hal::apple
