// SDIO card on a standard SD host controller (SDHCI) that the firmware has set up, programmed I/O
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/sdhci.h"
#include "common/sdio.h"

namespace usr {

// The interrupt line belongs to the driver of the SD card slot on the BCM2711, so the card is asked instead.
struct SdhciSdioHost final : SdioHost {
    explicit SdhciSdioHost(uint64_t regs) { sd.regs = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(regs)); }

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
};

} // namespace usr
