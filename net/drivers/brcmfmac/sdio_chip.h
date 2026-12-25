// Broadcom Wi-Fi chip behind SDIO function 1: backplane access, cores, clocks and firmware download
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/sdio.h"
#include "common/vec.h"
#include "drivers/brcmfmac/backplane.h"

namespace net::brcm {

struct SdioChipInfo {
    uint16_t id;          // of the ChipCommon core
    uint16_t revisions;   // a bit for each
    const char* name;
    const char* firmware; // <firmware>.bin and .txt, with the board in between first
    // Cortex-R4: its memory and wrapper. Without a wrapper the chip has a Cortex-M3 that runs from the SOCRAM core.
    uint32_t ram_base, ram_size, cr4_wrap;
    uint32_t ram_flag;    // of the addresses that RAM is written at
    uint16_t f1_block;    // block size of function 1, 0: byte mode
    uint8_t watermark;    // of function 2, in words
    uint8_t busy_words;   // room in the receive FIFO that ends its busy state, 0: chip default
    bool idle_clock_off;  // the backplane clock is requested only while there is work
    bool bank3_remap;     // of the SOCRAM, has to go
};

const SdioChipInfo* find_sdio_chip(uint16_t id, uint8_t revision);

// SDIO function 1 and 2 registers, Linux brcmfmac/sdio.h:70-114
constexpr uint32_t kSbWatermark = 0x10008u, kSbDeviceCtl = 0x10009u, kSbWindowLow = 0x1000Au, kSbWindowMid = 0x1000Bu;
constexpr uint32_t kSbWindowHigh = 0x1000Cu, kSbFrameCtrl = 0x1000Du, kSbChipClk = 0x1000Eu, kSbPullUp = 0x1000Fu;
constexpr uint32_t kSbWriteCountLow = 0x10019u, kSbReadCountLow = 0x1001Bu, kSbMesBusyCtrl = 0x1001Du, kSbSleepCsr = 0x1001Fu;
constexpr uint32_t kSbOffsetMask = 0x7FFFu, kSbWordAccess = 0x8000u;

// SDIO device core, Linux brcmfmac/sdio.c:201-310
constexpr uint32_t kSdIntStatus = 0x20u, kSdHostIntMask = 0x24u, kSdToSbMailbox = 0x40u;
constexpr uint32_t kSdToSbMailboxData = 0x48u, kSdToHostMailboxData = 0x4Cu;
constexpr uint32_t kIntFcState = 1u << 4, kIntFcChange = 1u << 5, kIntFrame = 1u << 6, kIntHostMail = 1u << 7, kIntChipActive = 1u << 29;
constexpr uint32_t kHostIntMask = kIntFcState | kIntFcChange | kIntFrame | kIntHostMail | kIntChipActive;
constexpr uint32_t kSbMailNak = 1u << 0, kSbMailAck = 1u << 1;
constexpr uint32_t kHostMailNakHandled = 1u << 0, kHostMailReady = 1u << 1 | 1u << 3, kHostMailFlow = 1u << 2, kHostMailHalt = 1u << 4;
constexpr uint8_t kReadTerminate = 1u << 0, kWriteTerminate = 1u << 1;
constexpr uint32_t kSdpcmVersion = 4u;

enum class FirmwareResult : uint8_t { kRunning, kNoFile, kFailed };

class SdioChip {
public:
    explicit SdioChip(abi::IoRing& ring) : ring_(ring) {}
    void attach(usr::SdioHost* host) { card_.attach(host); }

    // Finds the card, enables function 1 and identifies the chip; `again`: after its firmware has stopped.
    bool start(bool again = false);
    // Stops the processor of the chip, loads firmware and NVRAM, and waits until frames can be exchanged.
    FirmwareResult load(const char* board);
    // While on, frames can be exchanged. Chips with idle_clock_off raise their interrupt without the clock as well.
    bool clock(bool on);

    uint16_t id() const { return id_; }
    uint8_t revision() const { return rev_; }
    const SdioChipInfo* info() const { return info_; }
    const char* error() const { return error_; }
    uint32_t firmware_bytes() const { return fw_bytes_; }
    bool have_nvram() const { return have_nvram_; }
    usr::SdioCard& card() { return card_; }
    bool find_file(const char* board, const char* ext, usr::Vec<char>& out);

    bool read32(uint32_t addr, uint32_t* val);
    bool write32(uint32_t addr, uint32_t val);
    bool sd_read(uint32_t reg, uint32_t* val) { return read32(sdio_base_ + reg, val); }
    bool sd_write(uint32_t reg, uint32_t val) { return write32(sdio_base_ + reg, val); }

    // Function 2 carries the frames; `len` is a multiple of four.
    bool read_frame(uint8_t* buf, uint32_t len) { return window(kChipCommonBase) && card_.read(2, kSbWordAccess, false, buf, len); }
    bool write_frame(const uint8_t* buf, uint32_t len) { return window(kChipCommonBase) && card_.write(2, kSbWordAccess, true, buf, len); }

private:
    struct Core {
        uint16_t id;
        uint8_t rev;
        uint32_t base, wrap;
    };

    bool fail(const char* what) { error_ = what; return false; }
    bool window(uint32_t addr);
    bool write_ram(uint32_t addr, const uint8_t* data, size_t len);
    bool prepare();
    bool wait_clock(uint8_t mask, uint32_t tries);
    bool scan_cores();
    const Core* core(uint16_t id) const;
    bool disable_core(const Core& c, uint32_t prereset, uint32_t reset);
    bool reset_core(const Core& c, uint32_t prereset, uint32_t reset, uint32_t postreset);
    bool halt();
    bool run(uint32_t first_word);
    bool socram_size(const Core& ram, uint32_t* bytes);
    bool enable_frames();
    void spin_us(uint32_t us);

    abi::IoRing& ring_;
    usr::SdioCard card_;
    const SdioChipInfo* info_ = nullptr;
    usr::Vec<Core> cores_;
    uint32_t window_ = ~0u;
    uint32_t ram_base_ = 0, ram_size_ = 0, sdio_base_ = 0;
    uint32_t fw_bytes_ = 0;
    uint16_t id_ = 0;
    uint8_t rev_ = 0, sdio_rev_ = 0;
    bool have_nvram_ = false, clock_on_ = false;
    const char* error_ = nullptr;
};

} // namespace net::brcm
