// x86 Memory Type Range Registers (P6+ variable MTRRs and AMD K6 UWCCR)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "x86_cpu.h"

namespace hal::x86 {

enum class MtrrKind : uint8_t { kNone = 0, kP6, kAmdK6 };

enum class MtrrType : uint8_t {
    kUncached     = 0,
    kWriteCombine = 1,
    kWriteThrough = 4,
    kWriteProtect = 5,
    kWriteBack    = 6,
};

struct MtrrSlot {
    uint64_t base = 0;
    uint64_t size = 0;
    MtrrType type = MtrrType::kUncached;
    bool     valid = false;
    bool     firmware = false;
    uint32_t refs = 0;
};

struct MtrrState {
    static constexpr uint32_t kMaxSlots = 16;
    static constexpr uint32_t kMsrMtrrCap     = 0x000000FEu;
    static constexpr uint32_t kMsrMtrrDefType = 0x000002FFu;
    static constexpr uint32_t kMsrMtrrBase0   = 0x00000200u;
    static constexpr uint32_t kMsrK6Uwccr     = 0xC0000085u;

    MtrrKind kind = MtrrKind::kNone;
    uint32_t count = 0;
    uint32_t phys_bits = 36;
    uint64_t phys_mask = 0x0000000FFFFFF000ULL;
    uint64_t def_type = 0;
    bool     wc_supported = false;
    MtrrSlot slots[kMaxSlots]{};

    static bool is_pow2(uint64_t v) { return v != 0 && (v & (v - 1u)) == 0; }

    void init(const CpuidSource& src) {
        const CpuIdent id = identify(src);
        kind = MtrrKind::kNone;
        count = 0;
        wc_supported = false;
        for (auto& s : slots) s = {};

        // 1. P6+ architectural MTRRs (CPUID.01H:EDX[12])
        if ((id.leaf1_edx & (1u << 12)) != 0u) {
            uint64_t cap = 0, def = 0;
            if (src.rdmsr(src.ctx, kMsrMtrrCap, &cap) && src.rdmsr(src.ctx, kMsrMtrrDefType, &def)) {
                const uint32_t vcnt = static_cast<uint32_t>(cap & 0xFFu);
                if (vcnt > 0 && (def & (1ULL << 11)) != 0u) {
                    kind = MtrrKind::kP6;
                    count = vcnt < kMaxSlots ? vcnt : kMaxSlots;
                    wc_supported = (cap & (1ULL << 10)) != 0u;
                    def_type = def;
                    phys_bits = 36u;
                    if (id.max_ext >= 0x80000008u) {
                        const uint32_t pb = src.cpuid(src.ctx, 0x80000008u, 0).a & 0xFFu;
                        if (pb >= 32u && pb <= 52u) phys_bits = pb;
                    }
                    phys_mask = ((1ULL << phys_bits) - 1ULL) & ~0xFFFULL;
                    for (uint32_t i = 0; i < count; ++i) {
                        uint64_t base_r = 0, mask_r = 0;
                        if (!src.rdmsr(src.ctx, kMsrMtrrBase0 + i * 2u, &base_r) ||
                            !src.rdmsr(src.ctx, kMsrMtrrBase0 + i * 2u + 1u, &mask_r))
                            continue;
                        if ((mask_r & (1ULL << 11)) == 0u) continue;
                        const uint64_t m = mask_r & phys_mask;
                        const uint64_t size = (~m & phys_mask) + 0x1000ULL;
                        slots[i].base = base_r & phys_mask;
                        slots[i].size = size;
                        slots[i].type = static_cast<MtrrType>(base_r & 0xFFu);
                        slots[i].valid = true;
                        slots[i].firmware = true;
                    }
                    return;
                }
            }
        }

        // 2. AMD K6-2 (stepping >= 8), K6-III, K6-2+, K6-III+ UWCCR (2 variable 128 KiB-aligned MTRRs)
        if (id.vendor == Vendor::kAmd && id.family == 5u &&
            ((id.model == 8u && id.stepping >= 8u) || id.model == 9u || id.model == 13u)) {
            uint64_t uwccr = 0;
            if (src.rdmsr(src.ctx, kMsrK6Uwccr, &uwccr)) {
                kind = MtrrKind::kAmdK6;
                count = 2u;
                phys_bits = 32u;
                phys_mask = 0xFFFFF000ULL;
                wc_supported = true;
                for (uint32_t i = 0; i < 2u; ++i) {
                    const uint32_t w = static_cast<uint32_t>(uwccr >> (i * 32u));
                    const uint32_t tb = w & 3u;
                    if (tb == 0u) continue;
                    const uint32_t m15 = (w >> 2) & 0x7FFFu;
                    const uint64_t mask32 = static_cast<uint64_t>(m15) << 17;
                    const uint64_t size = ((~mask32) & 0xFFFE0000ULL) + 0x20000ULL;
                    slots[i].base = static_cast<uint64_t>(w & 0xFFFE0000u);
                    slots[i].size = size;
                    slots[i].type = (tb & 2u) ? MtrrType::kWriteCombine : MtrrType::kUncached;
                    slots[i].valid = true;
                    slots[i].firmware = true;
                }
            }
        }
    }

    const char* kind_name() const {
        switch (kind) {
        case MtrrKind::kP6:    return "mtrr";
        case MtrrKind::kAmdK6: return "k6-uwccr";
        default:               return "none";
        }
    }

    bool covers_wc(uint64_t pa) const {
        if (kind == MtrrKind::kNone) return false;
        for (uint32_t i = 0; i < count; ++i) {
            const MtrrSlot& s = slots[i];
            if (s.valid && s.type == MtrrType::kWriteCombine && pa >= s.base && pa - s.base < s.size) {
                return true;
            }
        }
        return false;
    }

    uint64_t encode_k6_uwccr() const {
        uint64_t v = 0;
        for (uint32_t i = 0; i < 2u; ++i) {
            const MtrrSlot& s = slots[i];
            if (!s.valid || s.size < 0x20000ULL) continue;
            const uint32_t tb = s.type == MtrrType::kWriteCombine ? 2u : 1u;
            const uint32_t mask_bits = static_cast<uint32_t>((~(s.size - 1u) >> 17) & 0x7FFFu);
            const uint32_t w = static_cast<uint32_t>(s.base & 0xFFFE0000u) | (mask_bits << 2) | tb;
            v |= static_cast<uint64_t>(w) << (i * 32u);
        }
        return v;
    }

    void apply_cpu() const {
        if (kind == MtrrKind::kNone) return;
#if defined(__i386__) || defined(__x86_64__)
        uintptr_t flags = 0;
        asm volatile("pushf; pop %0; cli" : "=r"(flags) : : "memory");
        if (kind == MtrrKind::kAmdK6) {
            const uint64_t v = encode_k6_uwccr();
            const uint32_t lo = static_cast<uint32_t>(v);
            const uint32_t hi = static_cast<uint32_t>(v >> 32);
            asm volatile("wbinvd" ::: "memory");
            asm volatile("wrmsr" : : "c"(kMsrK6Uwccr), "a"(lo), "d"(hi) : "memory");
            asm volatile("wbinvd" ::: "memory");
        } else if (kind == MtrrKind::kP6) {
            uintptr_t cr0 = 0, cr3 = 0;
            asm volatile("mov %%cr0, %0" : "=r"(cr0));
            asm volatile("mov %%cr3, %0" : "=r"(cr3));
            const uintptr_t cr0_cd = (cr0 | (uintptr_t{1} << 30)) & ~(uintptr_t{1} << 29);
            asm volatile("mov %0, %%cr0; wbinvd" : : "r"(cr0_cd) : "memory");
            asm volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
            const uint64_t def_off = def_type & ~(1ULL << 11);
            asm volatile("wrmsr" : : "c"(kMsrMtrrDefType), "a"(static_cast<uint32_t>(def_off)),
                         "d"(static_cast<uint32_t>(def_off >> 32)) : "memory");
            for (uint32_t i = 0; i < count; ++i) {
                if (slots[i].firmware) continue;
                uint64_t base_r = 0, mask_r = 0;
                if (slots[i].valid) {
                    base_r = (slots[i].base & phys_mask) | static_cast<uint64_t>(slots[i].type);
                    mask_r = ((~(slots[i].size - 1u)) & phys_mask) | (1ULL << 11);
                }
                asm volatile("wrmsr" : : "c"(kMsrMtrrBase0 + i * 2u), "a"(static_cast<uint32_t>(base_r)),
                             "d"(static_cast<uint32_t>(base_r >> 32)) : "memory");
                asm volatile("wrmsr" : : "c"(kMsrMtrrBase0 + i * 2u + 1u), "a"(static_cast<uint32_t>(mask_r)),
                             "d"(static_cast<uint32_t>(mask_r >> 32)) : "memory");
            }
            asm volatile("wbinvd" ::: "memory");
            asm volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
            asm volatile("wrmsr" : : "c"(kMsrMtrrDefType), "a"(static_cast<uint32_t>(def_type)),
                         "d"(static_cast<uint32_t>(def_type >> 32)) : "memory");
            asm volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
        }
        asm volatile("push %0; popf" : : "r"(flags) : "memory", "cc");
#endif
    }

    // Allocates or reuses a slot for [base, base + size). Returns slot index (>= 0) or -1 on error.
    int32_t add(uint64_t base, uint64_t size, MtrrType type) {
        if (kind == MtrrKind::kNone || !is_pow2(size) || (base & (size - 1u)) != 0u) return -1;
        if (type == MtrrType::kWriteCombine && !wc_supported) return -1;
        if (kind == MtrrKind::kAmdK6) {
            if (size < 0x20000ULL || base + size > 0x100000000ULL) return -1;
            if (type != MtrrType::kUncached && type != MtrrType::kWriteCombine) return -1;
        } else {
            if (size < 0x1000ULL || (base & ~phys_mask) != 0u) return -1;
        }
        // Reuse existing identical or covering slot.
        for (uint32_t i = 0; i < count; ++i) {
            MtrrSlot& s = slots[i];
            if (!s.valid || s.type != type) continue;
            if (base >= s.base && base + size <= s.base + s.size) {
                if (!s.firmware) ++s.refs;
                return static_cast<int32_t>(i);
            }
        }
        // Find a free slot.
        for (uint32_t i = 0; i < count; ++i) {
            if (slots[i].valid) continue;
            slots[i] = {base, size, type, true, false, 1u};
            apply_cpu();
            return static_cast<int32_t>(i);
        }
        return -1;
    }

    bool del(int32_t handle) {
        if (kind == MtrrKind::kNone || handle < 0 || static_cast<uint32_t>(handle) >= count) return false;
        MtrrSlot& s = slots[handle];
        if (!s.valid || s.firmware) return true;
        if (s.refs > 1u) {
            --s.refs;
            return true;
        }
        s = {};
        apply_cpu();
        return true;
    }
};

} // namespace hal::x86
