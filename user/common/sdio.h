// SDIO cards: enumeration, register access and data transfers over any SD host controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "common/ring_client.h"

namespace usr {

enum class SdioResp : uint8_t { kR1, kR4, kR5, kR6 };

// A host controller with one SDIO card soldered to it
struct SdioHost {
    virtual bool command(uint32_t op, uint32_t arg, SdioResp type, uint32_t* resp) = 0;
    // CMD53 with its data: `blocks` of `block_bytes`, a single one of any length in byte mode
    virtual bool transfer(uint32_t arg, uint32_t* resp, uint8_t* buf, uint32_t block_bytes, uint32_t blocks, bool write) = 0;
    // Clock and bus width; false where the firmware has set both up and they stay
    virtual bool set_bus(uint32_t, bool) { return false; }
    // Interrupts of the card (DAT1) reach the line `irq`; false where the card has to be asked
    virtual bool enable_card_irq(bool) { return false; }
    virtual bool card_irq() const { return false; }
    uint32_t irq = 0;

protected:
    ~SdioHost() = default;
};

// CCCR and FBR: Linux include/linux/mmc/sdio.h:67-192
namespace sdio {
constexpr uint32_t kIoEnable = 0x02u, kIoReady = 0x03u, kIntEnable = 0x04u, kIntPending = 0x05u, kAbort = 0x06u;
constexpr uint32_t kBusControl = 0x07u, kCaps = 0x08u, kCisPtr = 0x09u, kFbrBlockSize = 0x10u;
constexpr uint8_t kAbortReset = 1u << 3, kBusWidthMask = 3u, kBus4Bit = 2u, kBusNoCardDetect = 1u << 7;
constexpr uint8_t kCapLowSpeed = 1u << 6, kCapLowSpeed4Bit = 1u << 7;
constexpr uint32_t kOcrReady = 1u << 31, kOcr33 = 0x00300000u, kOcrMask = 0x00FFFF80u;
constexpr uint32_t kR5Errors = 0x0B00u; // error, function number, out of range
constexpr uint32_t kMaxByteCount = 512u, kMaxBlockCount = 511u;
constexpr uint32_t kIdentHz = 400'000u, kDefaultHz = 25'000'000u;
} // namespace sdio

class SdioCard {
public:
    void attach(SdioHost* host) { host_ = host; }
    SdioHost* host() const { return host_; }

    // Finds the card and selects it; `again`: a card that was in use. False without an SDIO card.
    bool start(abi::IoRing& ring, bool again = false) {
        for (uint16_t& b : block_) b = 0;
        // where the bus is ours the card has just got its power or is still in use by a driver that has ended
        const bool ours = host_->set_bus(sdio::kIdentHz, false);
        if (ours || again) (void)write8(0, sdio::kAbort, sdio::kAbortReset);
        uint32_t ocr = 0;
        bool found = host_->command(5u, 0u, SdioResp::kR4, &ocr);
        for (uint32_t i = 0; (ours || again) && !found && i < 10u; ++i) {
            sleep_ms(ring, 10u);
            found = host_->command(5u, 0u, SdioResp::kR4, &ocr);
        }
        if (!found || ((ocr >> 28) & 7u) == 0u) return false;
        const uint32_t volt = (ocr & sdio::kOcrMask) && !(ocr & sdio::kOcr33) ? ocr & sdio::kOcrMask : sdio::kOcr33;
        for (uint32_t i = 0; i < 100u; ++i) {
            if (!host_->command(5u, volt, SdioResp::kR4, &ocr)) return false;
            if (ocr & sdio::kOcrReady) break;
            sleep_ms(ring, 5u);
        }
        if (!(ocr & sdio::kOcrReady)) return false;
        uint32_t r = 0;
        if (!host_->command(3u, 0u, SdioResp::kR6, &r) || !host_->command(7u, r & 0xFFFF0000u, SdioResp::kR1, nullptr)) return false;
        return !ours || widen();
    }

    // Manufacturer and device from the common CIS
    bool read_ids(uint16_t* vendor, uint16_t* device) {
        uint8_t p[3]{};
        for (uint32_t i = 0; i < 3u; ++i)
            if (!read8(0, sdio::kCisPtr + i, &p[i])) return false;
        uint32_t ptr = p[0] | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16;
        if (!ptr || ptr >= 0x17000u) return false;
        for (uint32_t step = 0; step < 32u; ++step) {
            uint8_t code = 0, len = 0;
            if (!read8(0, ptr++, &code) || code == 0xFFu) break;
            if (code == 0x00u) continue;
            if (!read8(0, ptr++, &len)) break;
            if (code == 0x20u && len >= 4u) {
                uint8_t id[4]{};
                for (uint32_t i = 0; i < 4u; ++i)
                    if (!read8(0, ptr + i, &id[i])) return false;
                *vendor = abi::rd_le16(id);
                *device = abi::rd_le16(id + 2u);
                return true;
            }
            ptr += len;
        }
        return false;
    }

    // Enables the functions of the mask, which are then all that are on; waits for `fn`.
    bool enable(abi::IoRing& ring, uint8_t mask, uint8_t fn, uint32_t tries, uint32_t step_ms) {
        if (!write8(0, sdio::kIoEnable, mask)) return false;
        for (uint32_t i = 0; i < tries; ++i) {
            uint8_t ready = 0;
            if (read8(0, sdio::kIoReady, &ready) && (ready >> fn & 1u)) return true;
            sleep_ms(ring, step_ms);
        }
        return false;
    }

    // From then on transfers of at least one block use block mode.
    bool set_block_size(uint8_t fn, uint16_t bytes) {
        const uint32_t fbr = fn * 0x100u + sdio::kFbrBlockSize;
        if (!write8(0, fbr, static_cast<uint8_t>(bytes)) || !write8(0, fbr + 1u, static_cast<uint8_t>(bytes >> 8))) return false;
        block_[fn & 7u] = bytes;
        return true;
    }

    bool read8(uint8_t fn, uint32_t addr, uint8_t* val) { return direct(false, fn, addr, 0, val); }
    bool write8(uint8_t fn, uint32_t addr, uint8_t val) { return direct(true, fn, addr, val, nullptr); }

    bool read(uint8_t fn, uint32_t addr, bool incr, uint8_t* buf, uint32_t len) { return extended(false, fn, addr, incr, buf, len); }
    bool write(uint8_t fn, uint32_t addr, bool incr, const uint8_t* buf, uint32_t len) {
        return extended(true, fn, addr, incr, const_cast<uint8_t*>(buf), len);
    }

    // What the card asks for, where its interrupt has no line
    bool irq_pending(uint8_t functions) {
        uint8_t pending = 0;
        return read8(0, sdio::kIntPending, &pending) && (pending & functions);
    }

private:
    bool widen() {
        uint8_t caps = 0, bus = 0;
        if (!read8(0, sdio::kCaps, &caps) || !read8(0, sdio::kBusControl, &bus)) return false;
        const bool wide = !(caps & sdio::kCapLowSpeed) || (caps & sdio::kCapLowSpeed4Bit);
        if (wide && !write8(0, sdio::kBusControl, static_cast<uint8_t>((bus & ~sdio::kBusWidthMask) | sdio::kBus4Bit | sdio::kBusNoCardDetect)))
            return false;
        return host_->set_bus(caps & sdio::kCapLowSpeed ? sdio::kIdentHz : sdio::kDefaultHz, wide);
    }

    bool direct(bool write, uint8_t fn, uint32_t addr, uint8_t val, uint8_t* out) {
        uint32_t r = 0;
        const uint32_t arg = (write ? 1u << 31 : 0u) | (fn & 7u) << 28 | (addr & 0x1FFFFu) << 9 | (write ? val : 0u);
        if (!host_->command(52u, arg, SdioResp::kR5, &r) || (r & sdio::kR5Errors)) return false;
        if (out) *out = static_cast<uint8_t>(r);
        return true;
    }

    bool extended(bool write, uint8_t fn, uint32_t addr, bool incr, uint8_t* buf, uint32_t len) {
        const uint32_t block = block_[fn & 7u];
        while (len) {
            const bool by_block = block && len >= block;
            uint32_t blocks = by_block ? len / block : 1u;
            if (blocks > sdio::kMaxBlockCount) blocks = sdio::kMaxBlockCount;
            const uint32_t size = by_block ? block : len < sdio::kMaxByteCount ? len : sdio::kMaxByteCount;
            const uint32_t arg = (write ? 1u << 31 : 0u) | (fn & 7u) << 28 | (by_block ? 1u << 27 : 0u) | (incr ? 1u << 26 : 0u) |
                                 (addr & 0x1FFFFu) << 9 | ((by_block ? blocks : size) & 0x1FFu); // 0 stands for 512 bytes
            uint32_t r = 0;
            if (!host_->transfer(arg, &r, buf, size, blocks, write) || (r & sdio::kR5Errors)) return false;
            const uint32_t done = blocks * size;
            buf += done;
            len -= done;
            if (incr) addr += done;
        }
        return true;
    }

    SdioHost* host_ = nullptr;
    uint16_t block_[8]{};
};

} // namespace usr
