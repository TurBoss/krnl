// SDIO card on a standard SD host controller (SDHCI), programmed I/O
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/sdhci.h"
#include "common/sdio.h"

namespace usr {

struct SdhciSdioHost final : SdioHost {
    // Without a base clock the set-up of the firmware stays, without an interrupt line the card is asked.
    SdhciSdioHost(abi::IoRing& ring, uint64_t regs, uint32_t base_hz, uint32_t irq_line) : base_hz_(base_hz) {
        sd.regs = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(regs));
        sd.gap_ring = &ring;
        irq = irq_line;
    }

    bool set_bus(uint32_t hz, bool wide) override {
        using namespace sdhci;
        if (!base_hz_) return false;
        sd.gap_us = 10u; // four clocks at 400 kHz
        if (!up_) {
            sd.w32(kRegClkToutRst, kResetAll);
            if (!sd.wait_clear(kRegClkToutRst, kResetAll)) return false;
            sd.w32(kRegHostPwr, kPower33);
            sd.w32(kRegIntSigEn, 0u);
            sd.w32(kRegIntStatEn, ~kIntCard);
            up_ = true;
        }
        const uint32_t ctrl = sd.r32(kRegHostPwr);
        sd.w32(kRegHostPwr, wide ? ctrl | kHostWide4 : ctrl & ~kHostWide4);
        uint32_t div = hz >= base_hz_ ? 0u : (base_hz_ + 2u * hz - 1u) / (2u * hz);
        if (div > kClkDivMax) div = kClkDivMax;
        const uint32_t clk = kTimeoutMax | (div & 0xFFu) << 8 | (div >> 8) << 6;
        sd.w32(kRegClkToutRst, kTimeoutMax);
        sd.w32(kRegClkToutRst, clk | kClkInternal);
        bool stable = false;
        for (uint32_t i = 0; i < 200000u && !stable; ++i) stable = sd.r32(kRegClkToutRst) & kClkStable;
        if (!stable) return false;
        sd.w32(kRegClkToutRst, clk | kClkInternal | kClkCard);
        if (hz > sdio::kIdentHz) sd.gap_us = 0;
        return true;
    }

    // The status follows the line while it is enabled; only the signal of the controller is masked.
    bool enable_card_irq(bool on) override {
        using namespace sdhci;
        sd.w32(kRegIntStatEn, on ? ~0u : ~kIntCard);
        sd.w32(kRegIntSigEn, on ? kIntCard : 0u);
        return true;
    }
    bool card_irq() const override { return sd.r32(sdhci::kRegIntStatus) & sdhci::kIntCard; }

    bool command(uint32_t op, uint32_t arg, SdioResp type, uint32_t* resp) override {
        using namespace sdhci;
        const uint32_t check = type == SdioResp::kR4 ? 0u : kCmdCrcCheck | kCmdIdxCheck;
        return sd.cmd(op, arg, kCmdResp48 | check, resp);
    }

    bool transfer(uint32_t arg, uint32_t* resp, uint8_t* buf, uint32_t block_bytes, uint32_t blocks, bool write) override {
        using namespace sdhci;
        sd.w32(kRegBlkSizeCnt, blocks << 16 | block_bytes);
        const uint32_t flags = kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck | kCmdDataPresent | (write ? 0u : kXferRead) |
                               (blocks > 1u ? kXferBlkCntEn | kXferMultiBlk : 0u);
        bool ok = sd.cmd(53u, arg, flags, resp);
        const uint32_t ready = write ? kIntBufWrReady : kIntBufRdReady;
        for (uint32_t b = 0; ok && b < blocks; ++b, buf += block_bytes) {
            ok = sd.wait_set(kRegIntStatus, ready);
            if (!ok) break;
            sd.w32(kRegIntStatus, ready);
            write ? put(buf, block_bytes) : get(buf, block_bytes);
        }
        ok = ok && sd.wait_set(kRegIntStatus, kIntXferDone);
        sd.w32(kRegIntStatus, 0xFFFFFFFFu);
        if (!ok) reset_lines();
        return ok;
    }

    SdhciRegs sd;

private:
    void put(const uint8_t* buf, uint32_t len) {
        for (uint32_t i = 0; i < len; i += 4u) {
            uint32_t w = 0;
            for (uint32_t b = 0; b < 4u && i + b < len; ++b) w |= static_cast<uint32_t>(buf[i + b]) << (b * 8u);
            sd.w32(sdhci::kRegDataPort, w);
        }
    }
    void get(uint8_t* buf, uint32_t len) {
        for (uint32_t i = 0; i < len; i += 4u) {
            const uint32_t w = sd.r32(sdhci::kRegDataPort);
            for (uint32_t b = 0; b < 4u && i + b < len; ++b) buf[i + b] = static_cast<uint8_t>(w >> (b * 8u));
        }
    }
    // After a failed transfer the controller does not take the next one before.
    void reset_lines() {
        constexpr uint32_t lines = sdhci::kResetCmdLine | sdhci::kResetDatLine;
        sd.w32(sdhci::kRegClkToutRst, sd.r32(sdhci::kRegClkToutRst) | lines);
        (void)sd.wait_clear(sdhci::kRegClkToutRst, lines);
    }

    uint32_t base_hz_;
    bool up_ = false;
};

} // namespace usr
