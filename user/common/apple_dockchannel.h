// Apple Silicon DockChannel hardware byte-stream FIFO controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace apple {

// Contiguous single-base fallback stride between IRQ, Config, and Data regions.
inline constexpr uintptr_t kDcRegionStride   = 0x4000u;

// Config region register offsets.
inline constexpr uintptr_t kDcConfigTxThresh = 0x0000u;
inline constexpr uintptr_t kDcConfigRxThresh = 0x0004u;

// Data FIFO region register offsets.
inline constexpr uintptr_t kDcDataTx8        = 0x0004u;
inline constexpr uintptr_t kDcDataTx32       = 0x0010u;
inline constexpr uintptr_t kDcDataTxFree     = 0x0014u;
inline constexpr uintptr_t kDcDataRx8        = 0x001Cu;
inline constexpr uintptr_t kDcDataRx32       = 0x0028u;
inline constexpr uintptr_t kDcDataRxCount    = 0x002Cu;

// Interrupt region register offsets.
inline constexpr uintptr_t kDcIrqMask        = 0x0000u;
inline constexpr uintptr_t kDcIrqFlag        = 0x0004u;

// Interrupt bit masks in IRQ_MASK / IRQ_FLAG.
inline constexpr uint32_t  kDcIrqTx          = 1u << 2;
inline constexpr uint32_t  kDcIrqRx          = 1u << 3;
inline constexpr uint32_t  kDcIrqAll         = kDcIrqTx | kDcIrqRx;

// FIFO byte count field mask (DATA_TX_FREE / DATA_RX_COUNT).
inline constexpr uint32_t  kDcCountMask      = 0x00FFFFFFu;

enum class DockChannelRegion : uint8_t {
    kIrq    = 0,
    kConfig = 1,
    kData   = 2,
};

// Pluggable 3-region MMIO hooks so DockChannel is directly host-testable.
struct DockChannelMmioOps {
    void* ctx = nullptr;
    uint32_t (*read32)(void* ctx, DockChannelRegion region, uintptr_t off) = nullptr;
    void     (*write32)(void* ctx, DockChannelRegion region, uintptr_t off, uint32_t val) = nullptr;
};

inline bool dockchannel_compat_match(const char* compat) {
    if (!compat) return false;
    auto eq = [](const char* a, const char* b) {
        while (*a && *b) {
            if (*a != *b) return false;
            ++a, ++b;
        }
        return *a == *b;
    };
    return eq(compat, "apple,dockchannel")       ||
           eq(compat, "apple,t8112-dockchannel") ||
           eq(compat, "apple,t8122-dockchannel") ||
           eq(compat, "apple,t8132-dockchannel") ||
           eq(compat, "apple,t8142-dockchannel");
}

// Apple DockChannel byte-stream FIFO transport (M2/M3/M4/M5 MTP/HID & coprocessor channels).
class DockChannel {
public:
    // Initialize with explicit 3-region MMIO bases (irq, config, data) or host-test ops.
    bool init(uintptr_t irq_base, uintptr_t config_base, uintptr_t data_base,
              const DockChannelMmioOps* ops = nullptr) {
        _bases[0] = irq_base;
        _bases[1] = config_base;
        _bases[2] = data_base;
        _ops = DockChannelMmioOps{};

        if (ops && ops->read32 && ops->write32) {
            _ops = *ops;
            _ready = true;
            return true;
        }
        if (!irq_base || !config_base || !data_base) {
            _ready = false;
            return false;
        }
        _ready = true;
        return true;
    }

    // Initialize with a contiguous single-base layout using 0x4000 region strides:
    // irq = base + 0x0000, config = base + 0x4000, data = base + 0x8000.
    bool init(uintptr_t base, const DockChannelMmioOps* ops = nullptr) {
        if (!ops && !base) {
            _ready = false;
            return false;
        }
        return init(base, base + kDcRegionStride, base + 2u * kDcRegionStride, ops);
    }

    bool ready() const { return _ready; }

    uint32_t tx_free() const {
        if (!_ready) return 0u;
        const uint32_t v = r32(DockChannelRegion::kData, kDcDataTxFree);
        return (v == 0xFFFFFFFFu) ? 0u : (v & kDcCountMask);
    }

    uint32_t rx_count() const {
        if (!_ready) return 0u;
        const uint32_t v = r32(DockChannelRegion::kData, kDcDataRxCount);
        return (v == 0xFFFFFFFFu) ? 0u : (v & kDcCountMask);
    }

    // Write up to `len` bytes into the TX FIFO without blocking; returns bytes written.
    size_t write_bytes(const uint8_t* src, size_t len) {
        if (!_ready || !src || len == 0u) return 0u;
        const uint32_t avail = tx_free();
        if (avail == 0u) return 0u;
        const size_t n = len < avail ? len : static_cast<size_t>(avail);

        size_t pos = 0u;
        while (pos + 4u <= n) {
            w32(DockChannelRegion::kData, kDcDataTx32, abi::rd_le32(src + pos));
            pos += 4u;
        }
        while (pos < n) {
            w32(DockChannelRegion::kData, kDcDataTx8, static_cast<uint32_t>(src[pos]));
            ++pos;
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return pos;
    }

    // Read up to `len` available bytes from the RX FIFO without blocking; returns bytes read.
    size_t read_bytes(uint8_t* dst, size_t len) {
        if (!_ready || !dst || len == 0u) return 0u;
        const uint32_t avail = rx_count();
        if (avail == 0u) return 0u;
        const size_t n = len < avail ? len : static_cast<size_t>(avail);

        size_t pos = 0u;
        while (pos + 4u <= n) {
            abi::wr_le32(dst + pos, r32(DockChannelRegion::kData, kDcDataRx32));
            pos += 4u;
        }
        while (pos < n) {
            dst[pos] = static_cast<uint8_t>(r32(DockChannelRegion::kData, kDcDataRx8) & 0xFFu);
            ++pos;
        }
        return pos;
    }

    // Program TX and RX FIFO watermark thresholds.
    void set_thresholds(uint32_t tx_thresh, uint32_t rx_thresh) {
        if (!_ready) return;
        w32(DockChannelRegion::kConfig, kDcConfigTxThresh, tx_thresh);
        w32(DockChannelRegion::kConfig, kDcConfigRxThresh, rx_thresh);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }

    // Read pending interrupt flags.
    uint32_t irq_flags() const {
        if (!_ready) return 0u;
        return r32(DockChannelRegion::kIrq, kDcIrqFlag);
    }

    // Acknowledge (write-1-to-clear) pending interrupt flags matching `mask`; returns cleared flags.
    uint32_t ack_irq(uint32_t mask = kDcIrqAll) {
        if (!_ready) return 0u;
        const uint32_t pending = r32(DockChannelRegion::kIrq, kDcIrqFlag) & mask;
        if (pending) {
            w32(DockChannelRegion::kIrq, kDcIrqFlag, pending);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
        }
        return pending;
    }

    // Write the interrupt enable mask register (IRQ_MASK).
    void mask_irq(uint32_t mask) {
        if (!_ready) return;
        w32(DockChannelRegion::kIrq, kDcIrqMask, mask);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }

private:
    uint32_t r32(DockChannelRegion region, uintptr_t off) const {
        if (_ops.read32) return _ops.read32(_ops.ctx, region, off);
        const uintptr_t addr = _bases[static_cast<uint8_t>(region)] + off;
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
    }

    void w32(DockChannelRegion region, uintptr_t off, uint32_t val) const {
        if (_ops.write32) {
            _ops.write32(_ops.ctx, region, off, val);
            return;
        }
        const uintptr_t addr = _bases[static_cast<uint8_t>(region)] + off;
        *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
    }

    uintptr_t          _bases[3]{};
    DockChannelMmioOps _ops{};
    bool               _ready = false;
};

} // namespace apple
