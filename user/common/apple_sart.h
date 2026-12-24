// Apple Silicon SART v2 / v3 DMA address range translator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace apple {

enum class SartVersion : uint8_t {
    kV2 = 2, // apple,t6000-sart (36-bit PA, 24-bit page count in CONFIG[23:0])
    kV3 = 3, // apple,t8112/t6020/t8122/t8132/t8142-sart (42-bit PA, separate SIZE register)
};

inline SartVersion sart_version_from_compat(const char* compat) {
    if (!compat) return SartVersion::kV2;
    auto eq = [](const char* a, const char* b) {
        while (*a && *b) {
            if (*a != *b) return false;
            ++a, ++b;
        }
        return *a == *b;
    };
    if (eq(compat, "apple,t8112-sart") || eq(compat, "apple,t6020-sart") ||
        eq(compat, "apple,t8122-sart") || eq(compat, "apple,t8132-sart") ||
        eq(compat, "apple,t8142-sart")) {
        return SartVersion::kV3;
    }
    return SartVersion::kV2;
}

struct SartMmioOps {
    void* ctx = nullptr;
    uint32_t (*read32)(void* ctx, uintptr_t off) = nullptr;
    void     (*write32)(void* ctx, uintptr_t off, uint32_t val) = nullptr;
};

inline constexpr uint32_t kSartMaxEntries  = 16u;
inline constexpr uint32_t kSartPageShift   = 12u;
inline constexpr uint64_t kSartPageSize    = uint64_t{1} << kSartPageShift;
inline constexpr uint64_t kSartPageMask    = kSartPageSize - 1u;

inline constexpr uintptr_t kSartRegConfig  = 0x00u; // + 4 * i
inline constexpr uintptr_t kSartRegPaddr   = 0x40u; // + 4 * i
inline constexpr uintptr_t kSartRegSize    = 0x80u; // + 4 * i (v3 only)

inline constexpr uint32_t kSartV2FlagsShift = 24u;
inline constexpr uint32_t kSartV2SizeMask   = 0x00FFFFFFu;
inline constexpr uint32_t kSartV2FlagsAllow = 0xFFu;
inline constexpr uint32_t kSartV3FlagsAllow = 0xFFu;
inline constexpr uint64_t kSartV2AddrLimit  = uint64_t{1} << 36;
inline constexpr uint64_t kSartV3AddrLimit  = uint64_t{1} << 42;
inline constexpr uint64_t kSartV3SizeMaxPgs = 0x3FFFFFFFULL;

class Sart {
public:
    bool init(uintptr_t mmio_base, SartVersion ver, const SartMmioOps* ops = nullptr) {
        _ver = ver;
        _protected_mask = 0u;
        _used_mask = 0u;
        for (Entry& e : _entries) e = Entry{};

        if (ops && ops->read32 && ops->write32) {
            _ops = *ops;
        } else {
            if (!mmio_base) return _ready = false;
            _ops.ctx = reinterpret_cast<void*>(mmio_base);
            _ops.read32 = hw_r32;
            _ops.write32 = hw_w32;
        }

        // Preserve any firmware-programmed protected SART entries.
        for (uint32_t i = 0; i < kSartMaxEntries; ++i) {
            const uint32_t cfg = _ops.read32(_ops.ctx, kSartRegConfig + i * 4u);
            const uint32_t flags = (_ver == SartVersion::kV2) ? (cfg >> kSartV2FlagsShift) : (cfg & 0xFFu);
            if (flags == 0u) continue;
            const uint64_t paddr = static_cast<uint64_t>(_ops.read32(_ops.ctx, kSartRegPaddr + i * 4u)) << kSartPageShift;
            const uint64_t pages = (_ver == SartVersion::kV2)
                ? static_cast<uint64_t>(cfg & kSartV2SizeMask)
                : static_cast<uint64_t>(_ops.read32(_ops.ctx, kSartRegSize + i * 4u));
            _entries[i].pa = paddr;
            _entries[i].size = pages << kSartPageShift;
            _entries[i].refs = 1u;
            _protected_mask |= uint32_t{1} << i;
            _used_mask |= uint32_t{1} << i;
        }
        _ready = true;
        return true;
    }

    bool ready() const { return _ready; }
    SartVersion version() const { return _ver; }
    uint32_t protected_mask() const { return _protected_mask; }
    uint32_t used_mask() const { return _used_mask; }

    uint32_t free_slots() const {
        uint32_t n = 0u;
        for (uint32_t i = 0; i < kSartMaxEntries; ++i) {
            if ((_used_mask & (uint32_t{1} << i)) == 0u) ++n;
        }
        return n;
    }

    bool add_allowed_region(uint64_t pa, uint64_t size) {
        if (!_ready || size == 0u || (pa & kSartPageMask) != 0u || (size & kSartPageMask) != 0u) return false;
        const uint64_t end = pa + size;
        if (end < pa) return false;
        const uint64_t pages = size >> kSartPageShift;
        if (_ver == SartVersion::kV2) {
            if (end > kSartV2AddrLimit || pages > kSartV2SizeMask) return false;
        } else {
            if (end > kSartV3AddrLimit || pages > kSartV3SizeMaxPgs) return false;
        }

        // Reuse an already-allowed identical non-protected entry (refcounted).
        for (uint32_t i = 0; i < kSartMaxEntries; ++i) {
            const uint32_t bit = uint32_t{1} << i;
            if ((_used_mask & bit) != 0u && (_protected_mask & bit) == 0u &&
                _entries[i].pa == pa && _entries[i].size == size) {
                ++_entries[i].refs;
                return true;
            }
        }

        // Find a free slot.
        uint32_t slot = kSartMaxEntries;
        for (uint32_t i = 0; i < kSartMaxEntries; ++i) {
            if ((_used_mask & (uint32_t{1} << i)) == 0u) {
                slot = i;
                break;
            }
        }
        if (slot >= kSartMaxEntries) return false;

        // Write PADDR (and SIZE on v3) before enabling CONFIG flags.
        const uint32_t paddr_word = static_cast<uint32_t>(pa >> kSartPageShift);
        _ops.write32(_ops.ctx, kSartRegPaddr + slot * 4u, paddr_word);
        if (_ver == SartVersion::kV3) {
            _ops.write32(_ops.ctx, kSartRegSize + slot * 4u, static_cast<uint32_t>(pages));
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const uint32_t cfg = (_ver == SartVersion::kV2)
            ? ((kSartV2FlagsAllow << kSartV2FlagsShift) | static_cast<uint32_t>(pages))
            : kSartV3FlagsAllow;
        _ops.write32(_ops.ctx, kSartRegConfig + slot * 4u, cfg);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);

        _entries[slot].pa = pa;
        _entries[slot].size = size;
        _entries[slot].refs = 1u;
        _used_mask |= uint32_t{1} << slot;
        return true;
    }

    bool remove_allowed_region(uint64_t pa, uint64_t size) {
        if (!_ready || size == 0u) return false;
        for (uint32_t i = 0; i < kSartMaxEntries; ++i) {
            const uint32_t bit = uint32_t{1} << i;
            if ((_used_mask & bit) == 0u || (_protected_mask & bit) != 0u) continue;
            if (_entries[i].pa != pa || _entries[i].size != size) continue;
            if (_entries[i].refs > 1u) {
                --_entries[i].refs;
                return true;
            }
            // Clear CONFIG first to revoke DMA access before clearing address/size.
            _ops.write32(_ops.ctx, kSartRegConfig + i * 4u, 0u);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            _ops.write32(_ops.ctx, kSartRegPaddr + i * 4u, 0u);
            if (_ver == SartVersion::kV3) {
                _ops.write32(_ops.ctx, kSartRegSize + i * 4u, 0u);
            }
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            _entries[i] = Entry{};
            _used_mask &= ~bit;
            return true;
        }
        return false;
    }

private:
    struct Entry {
        uint64_t pa = 0u;
        uint64_t size = 0u;
        uint32_t refs = 0u;
    };

    static uint32_t hw_r32(void* ctx, uintptr_t off) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(ctx);
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(base + off));
    }

    static void hw_w32(void* ctx, uintptr_t off, uint32_t val) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(ctx);
        *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_le32(val);
    }

    SartVersion _ver = SartVersion::kV2;
    SartMmioOps _ops{};
    Entry       _entries[kSartMaxEntries]{};
    uint32_t    _protected_mask = 0u;
    uint32_t    _used_mask = 0u;
    bool        _ready = false;
};

} // namespace apple
