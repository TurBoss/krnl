// Samsung MAGIC Station II: 82380 DMA channels and the DMA buffer SRAM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/platform.h"
#include "common/pci_client.h"

// The 82380 moves bytes between a device and the SRAM (fly-by), never to DRAM: the target address is a byte
// offset into the SRAM, which the CPU sees as one 32 bit word per 8 bytes of its window. Register sequence
// and values as the firmware (dma_init, dma_setup) and arch/i860/kernel/dma.c of the Linux port.

namespace blk::magicst2 {

constexpr uint32_t kDmaFloppy = 0u, kDmaScsi = 1u;

// Parts of the SRAM by channel, as in the Linux port
constexpr uint32_t kSramScsi = 0x00000u, kSramScsiBytes = 0x30000u;
constexpr uint32_t kSramFloppy = 0x30000u, kSramFloppyBytes = 0x08000u;

constexpr char kCompatDma[] = "intel,82380-dma";
constexpr char kCompatSram[] = "samsung,magicst2-dma-sram";

class Dma {
public:
    // Maps the controller and the SRAM and sets the channel up; false if the HAL lists neither.
    bool attach(abi::IoRing& ring, uint32_t ch) {
        if (ch >= sizeof(kRegs) / sizeof(kRegs[0])) return false;
        usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& part) {
            if (!part.mmio_va) return true;
            if (usr::dt_compat_is(part, kCompatDma) && part.mmio_size >= kIspBytes) isp_ = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(part.mmio_va));
            else if (usr::dt_compat_is(part, kCompatSram)) sram_ = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(part.mmio_va)), sram_bytes_ = part.mmio_size / 2u;
            return true;
        }, abi::kPlatformMagicst2Dma);
        if (!isp_ || !sram_) return false;
        ch_ = ch;
        // Group 0-3 on, 4-7 off; these are the same for every channel
        isp_[kCommand1] = 0x00u;
        isp_[kCommand1Hi] = 0x04u;
        isp_[kCommand2] = 0x0Fu;
        isp_[kCommand2Hi] = 0x0Fu;
        isp_[kMask] = static_cast<uint8_t>(ch | kMaskSet);
        isp_[kMode2] = static_cast<uint8_t>(0x50u | ch); // fly-by, I/O requester, memory target
        isp_[kBusSize] = static_cast<uint8_t>(0xF0u | ch); // 8 bit requester and target
        isp_[kClearFlipFlop] = 0u;
        wr16(kRegs[ch].requester_lo, 0u);
        wr16(kRegs[ch].requester_hi, 0u);
        return true;
    }

    // The SRAM keeps data at off and the channel its count; nothing moves without a request of the device.
    bool self_test(uint32_t off) {
        if (!isp_ || !sram_ || off + 8u > sram_bytes_) return false;
        const uint8_t pattern[8] = {0x5Au, 0xA5u, 0x3Cu, 0xC3u, 0x01u, 0x02u, 0x04u, 0x08u};
        uint8_t saved[8], back[8];
        from_sram(saved, off, sizeof(saved));
        to_sram(off, pattern, sizeof(pattern));
        from_sram(back, off, sizeof(back));
        to_sram(off, saved, sizeof(saved));
        start(off, kTestCount, false);
        stop();
        return __builtin_memcmp(pattern, back, sizeof(back)) == 0 && residue() == kTestCount;
    }

    uint32_t sram_bytes() const { return sram_bytes_; }

    // Lets the device move len bytes (1 .. 2^24) from or to the SRAM at byte offset off.
    void start(uint32_t off, uint32_t len, bool to_device) {
        const Regs& r = kRegs[ch_];
        isp_[kMask] = static_cast<uint8_t>(ch_ | kMaskSet);
        // the transfer ends when the count goes below zero
        isp_[kClearFlipFlop] = 0u;
        wr16(r.count_lo, len - 1u);
        isp_[r.count_hi] = static_cast<uint8_t>((len - 1u) >> 16);
        isp_[kClearFlipFlop] = 0u;
        wr16(r.target_lo, off);
        isp_[r.target_mid] = static_cast<uint8_t>(off >> 16);
        isp_[r.target_hi] = 0u;
        isp_[kMode1] = static_cast<uint8_t>((to_device ? kMode1ToDevice : kMode1ToMemory) | ch_);
        isp_[kMask] = static_cast<uint8_t>(ch_);
    }

    void stop() { isp_[kMask] = static_cast<uint8_t>(ch_ | kMaskSet); }

    // Bytes that were not moved. The status register is not read: that would clear the terminal count of the other channels.
    uint32_t residue() const {
        const Regs& r = kRegs[ch_];
        isp_[kClearFlipFlop] = 0u;
        uint32_t count = isp_[r.count_lo];
        count |= static_cast<uint32_t>(isp_[r.count_lo]) << 8;
        count |= static_cast<uint32_t>(isp_[r.count_hi]) << 16;
        return (count + 1u) & 0xFFFFFFu;
    }

    void to_sram(uint32_t off, const void* buf, size_t len) {
        auto* p = static_cast<const uint8_t*>(buf);
        if (!((off | reinterpret_cast<uintptr_t>(p)) & 3u)) {
            auto* s = reinterpret_cast<volatile uint32_t*>(at(off));
            for (; len >= 4u; len -= 4u, p += 4, off += 4u, s += 2) *s = *reinterpret_cast<const uint32_t*>(p);
        }
        for (; len; --len, ++off, ++p) *at(off) = *p;
    }

    void from_sram(void* buf, uint32_t off, size_t len) const {
        auto* p = static_cast<uint8_t*>(buf);
        if (!((off | reinterpret_cast<uintptr_t>(p)) & 3u)) {
            auto* s = reinterpret_cast<const volatile uint32_t*>(at(off));
            for (; len >= 4u; len -= 4u, p += 4, off += 4u, s += 2) *reinterpret_cast<uint32_t*>(p) = *s;
        }
        for (; len; --len, ++off, ++p) *p = *at(off);
    }

private:
    // Register R of the 82380 is at ((R & 0xfc) << 1) + ((R & 3) << 9)
    static constexpr uint32_t kCommand1 = 0x010u;      // 08h
    static constexpr uint32_t kCommand1Hi = 0x190u;    // C8h
    static constexpr uint32_t kMask = 0x410u;          // 0Ah
    static constexpr uint32_t kMode1 = 0x610u;         // 0Bh
    static constexpr uint32_t kClearFlipFlop = 0x018u; // 0Ch
    static constexpr uint32_t kBusSize = 0x030u;       // 18h
    static constexpr uint32_t kCommand2 = 0x430u;      // 1Ah
    static constexpr uint32_t kCommand2Hi = 0x5B0u;    // DAh
    static constexpr uint32_t kMode2 = 0x630u;         // 1Bh
    static constexpr uint32_t kIspBytes = 0x800u;
    static constexpr uint32_t kTestCount = 0x012345u;

    static constexpr uint8_t kMaskSet = 0x04u;
    static constexpr uint8_t kMode1ToMemory = 0x04u, kMode1ToDevice = 0x08u; // demand mode

    struct Regs {
        uint16_t target_lo, target_mid, target_hi; // A0-A15 (two writes), A16-A23, A24-A31
        uint16_t count_lo, count_hi;               // B0-B15 (two writes), B16-B23
        uint16_t requester_lo, requester_hi;
    };
    static constexpr Regs kRegs[] = {
        {0x000u, 0x708u, 0x020u, 0x200u, 0x220u, 0x120u, 0x320u},
        {0x400u, 0x700u, 0x420u, 0x600u, 0x620u, 0x520u, 0x720u},
    };

    void wr16(uint32_t reg, uint32_t v) {
        isp_[reg] = static_cast<uint8_t>(v);
        isp_[reg] = static_cast<uint8_t>(v >> 8);
    }
    volatile uint8_t* at(uint32_t off) const { return sram_ + ((off & ~3u) << 1) + (off & 3u); }

    volatile uint8_t* isp_ = nullptr;
    volatile uint8_t* sram_ = nullptr;
    uint32_t sram_bytes_ = 0;
    uint32_t ch_ = 0;
};

} // namespace blk::magicst2
