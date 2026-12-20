// Generic SD Host Controller (SDHCI v2/v3) PIO block driver (platform MMIO & PCI)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/mem.h"
#include "drivers/blk_drv.h"

namespace blk {
namespace {

// Standard SDHCI register offsets (32-bit aligned accesses for widest hardware compatibility,
// including BCM2835 Arasan SDHCI which requires 32-bit MMIO reads/writes).
constexpr uint32_t kRegBlkSizeCnt  = 0x04u; // [15:0]=BLKSIZE, [31:16]=BLKCNT
constexpr uint32_t kRegArg1        = 0x08u;
constexpr uint32_t kRegXferCmd     = 0x0Cu; // [15:0]=XFER_MODE, [31:16]=CMD
constexpr uint32_t kRegResp0       = 0x10u;
constexpr uint32_t kRegResp1       = 0x14u;
constexpr uint32_t kRegResp2       = 0x18u;
constexpr uint32_t kRegResp3       = 0x1Cu;
constexpr uint32_t kRegDataPort    = 0x20u;
constexpr uint32_t kRegPresent     = 0x24u;
constexpr uint32_t kRegHostPwr     = 0x28u; // [7:0]=HOST_CTRL1, [15:8]=PWR_CTRL
constexpr uint32_t kRegClkToutRst  = 0x2Cu; // [15:0]=CLK_CTRL, [23:16]=TIMEOUT, [31:24]=SW_RESET
constexpr uint32_t kRegIntStatus   = 0x30u;
constexpr uint32_t kRegIntStatEn   = 0x34u;
constexpr uint32_t kRegIntSigEn    = 0x38u;

// PRESENT_STATE bits
constexpr uint32_t kPresCmdInhibit = 1u << 0;
constexpr uint32_t kPresDatInhibit = 1u << 1;

// INT_STATUS bits
constexpr uint32_t kIntCmdDone     = 1u << 0;
constexpr uint32_t kIntXferDone    = 1u << 1;
constexpr uint32_t kIntBufWrReady  = 1u << 4;
constexpr uint32_t kIntBufRdReady  = 1u << 5;
constexpr uint32_t kIntErrMask     = 0xFFFF8000u;

// XFER_MODE bits (low 16 bits of kRegXferCmd)
constexpr uint32_t kXferRead       = 1u << 4;

// CMD bits (high 16 bits of kRegXferCmd)
constexpr uint32_t kCmdRespNone    = 0u << 16;
constexpr uint32_t kCmdResp136     = 1u << 16;
constexpr uint32_t kCmdResp48      = 2u << 16;
constexpr uint32_t kCmdResp48Busy  = 3u << 16;
constexpr uint32_t kCmdCrcCheck    = 1u << 19;
constexpr uint32_t kCmdIdxCheck    = 1u << 20;
constexpr uint32_t kCmdDataPresent = 1u << 21;

struct SdhciDev : BlkDev {
    volatile uint32_t* regs = nullptr;
    uint32_t rca = 0;
    bool sdhc = false;

    uint32_t r32(uint32_t off) const { return abi::le32_to_cpu(regs[off / 4u]); }
    void w32(uint32_t off, uint32_t v) { regs[off / 4u] = abi::cpu_to_le32(v); }

    bool wait_clear(uint32_t off, uint32_t mask, uint32_t loops = 200000u) const {
        for (uint32_t i = 0; i < loops; ++i) {
            if ((r32(off) & mask) == 0u) return true;
        }
        return false;
    }

    bool wait_set(uint32_t off, uint32_t mask, uint32_t loops = 200000u) const {
        for (uint32_t i = 0; i < loops; ++i) {
            const uint32_t v = r32(off);
            if (v & kIntErrMask) return false;
            if ((v & mask) == mask) return true;
        }
        return false;
    }

    bool cmd(uint32_t idx, uint32_t arg, uint32_t flags, uint32_t* r0 = nullptr, uint32_t* r1 = nullptr,
             uint32_t* r2 = nullptr, uint32_t* r3 = nullptr) {
        const uint32_t inhibit = kPresCmdInhibit | ((flags & kCmdDataPresent) ? kPresDatInhibit : 0u);
        if (!wait_clear(kRegPresent, inhibit)) return false;

        w32(kRegIntStatus, 0xFFFFFFFFu);
        w32(kRegArg1, arg);
        w32(kRegXferCmd, ((idx & 0x3Fu) << 24) | flags);

        if (!wait_set(kRegIntStatus, kIntCmdDone)) {
            w32(kRegIntStatus, 0xFFFFFFFFu);
            return false;
        }
        w32(kRegIntStatus, kIntCmdDone);
        if (r0) *r0 = r32(kRegResp0);
        if (r1) *r1 = r32(kRegResp1);
        if (r2) *r2 = r32(kRegResp2);
        if (r3) *r3 = r32(kRegResp3);
        return true;
    }

    bool init(abi::IoRing& ring) {
        // Software reset all
        w32(kRegClkToutRst, 0x01000000u);
        if (!wait_clear(kRegClkToutRst, 0x01000000u)) return false;

        // Power on 3.3V (PWR_CTRL = 0x0F at byte offset +1 of 0x28)
        w32(kRegHostPwr, 0x00000F00u);

        // Enable internal clock (bit 0) + max timeout (0x0E at byte offset +2)
        w32(kRegClkToutRst, 0x000E0001u | (0x40u << 8));
        for (uint32_t i = 0; i < 100000u; ++i) {
            if (r32(kRegClkToutRst) & 0x2u) break; // Internal Clock Stable
        }
        // Enable SD clock (bit 2)
        w32(kRegClkToutRst, r32(kRegClkToutRst) | 0x4u);

        // Enable all normal & error status bits (polling mode, IRQs masked in signal enable)
        w32(kRegIntStatEn, 0x01FF01FFu);
        w32(kRegIntSigEn, 0u);
        w32(kRegIntStatus, 0xFFFFFFFFu);

        // CMD0: GO_IDLE_STATE
        if (!cmd(0u, 0u, kCmdRespNone)) return false;

        // CMD8: SEND_IF_COND (SD v2.0 voltage check)
        uint32_t r0 = 0;
        const bool v2 = cmd(8u, 0x000001AAu, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck, &r0) && ((r0 & 0xFFu) == 0xAAu);

        // ACMD41: SD_SEND_OP_COND
        uint32_t ocr = 0;
        const uint32_t acmd41_arg = (v2 ? (1u << 30) : 0u) | 0x00300000u; // HCS + 3.2-3.4V
        for (uint32_t tries = 0; tries < 200u; ++tries) {
            if (!cmd(55u, 0u, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck)) return false;
            if (!cmd(41u, acmd41_arg, kCmdResp48, &ocr)) return false;
            if (ocr & (1u << 31)) break;
            usr::sleep_ms(ring, 5u);
        }
        if (!(ocr & (1u << 31))) return false;
        sdhc = (ocr & (1u << 30)) != 0u;

        // CMD2: ALL_SEND_CID
        if (!cmd(2u, 0u, kCmdResp136 | kCmdCrcCheck)) return false;

        // CMD3: SEND_RELATIVE_ADDR
        if (!cmd(3u, 0u, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck, &r0)) return false;
        rca = r0 & 0xFFFF0000u;

        // CMD9: SEND_CSD (128-bit response shifted right by 8 bits in SDHCI RESP0..3)
        uint32_t csd[4]{};
        if (!cmd(9u, rca, kCmdResp136 | kCmdCrcCheck, &csd[0], &csd[1], &csd[2], &csd[3])) return false;
        const uint32_t csd_struct = (csd[3] >> 22) & 0x3u;
        if (csd_struct == 1u) {
            // CSD Version 2.0 (SDHC/SDXC): C_SIZE in bits [69:48] -> shifted by 8 -> [61:40]
            const uint64_t c_size = (static_cast<uint64_t>(csd[2] & 0x3Fu) << 16) | ((csd[1] >> 16) & 0xFFFFu);
            sectors = (c_size + 1ULL) * 1024ULL;
        } else {
            // CSD Version 1.0 (SDSC)
            const uint32_t read_bl_len = (csd[2] >> 8) & 0xFu;
            const uint32_t c_size = ((csd[2] & 0x3u) << 10) | ((csd[1] >> 22) & 0x3FFu);
            const uint32_t c_size_mult = (csd[1] >> 7) & 0x7u;
            const uint64_t block_nr = static_cast<uint64_t>(c_size + 1u) << (c_size_mult + 2u);
            sectors = (block_nr << read_bl_len) / 512ULL;
        }
        if (sectors == 0) return false;

        // CMD7: SELECT_CARD
        if (!cmd(7u, rca, kCmdResp48Busy | kCmdCrcCheck | kCmdIdxCheck)) return false;
        if (!wait_clear(kRegPresent, kPresDatInhibit)) return false;

        // CMD16: SET_BLOCKLEN = 512 (required for SDSC, harmless for SDHC)
        if (!sdhc) (void)cmd(16u, 512u, kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck);

        // Increase clock speed (divider = 1 -> base clock)
        w32(kRegClkToutRst, (r32(kRegClkToutRst) & ~0xFFC0u) | 0x5u);
        return true;
    }

    bool rw_sector(uint64_t lba, uint8_t* buf, bool write) {
        if (lba >= sectors) return false;
        const uint32_t arg = sdhc ? static_cast<uint32_t>(lba) : static_cast<uint32_t>(lba * 512ULL);
        w32(kRegBlkSizeCnt, (1u << 16) | 512u); // 1 block x 512 bytes
        const uint32_t flags = kCmdResp48 | kCmdCrcCheck | kCmdIdxCheck | kCmdDataPresent | (write ? 0u : kXferRead);
        if (!cmd(write ? 24u : 17u, arg, flags)) return false;

        if (!wait_set(kRegIntStatus, write ? kIntBufWrReady : kIntBufRdReady)) {
            w32(kRegIntStatus, 0xFFFFFFFFu);
            return false;
        }
        w32(kRegIntStatus, write ? kIntBufWrReady : kIntBufRdReady);

        for (uint32_t i = 0; i < 128u; ++i) {
            if (write) {
                const uint32_t w = abi::rd_le32(buf + i * 4u);
                w32(kRegDataPort, w);
            } else {
                const uint32_t w = r32(kRegDataPort);
                abi::wr_le32(buf + i * 4u, w);
            }
        }

        const bool ok = wait_set(kRegIntStatus, kIntXferDone);
        w32(kRegIntStatus, 0xFFFFFFFFu);
        return ok;
    }
};

bool sdhci_read(BlkDev* dev, abi::IoRing&, uint64_t sector, char* buf, size_t len) {
    auto* sd = static_cast<SdhciDev*>(dev);
    if (!buf || !len) return false;
    uint8_t tmp[512];
    size_t done = 0;
    while (done < len) {
        const size_t chunk = (len - done < 512u) ? (len - done) : 512u;
        uint8_t* dst = (chunk == 512u) ? reinterpret_cast<uint8_t*>(buf + done) : tmp;
        if (!sd->rw_sector(sector + done / 512u, dst, false)) return false;
        if (chunk < 512u) {
            for (size_t i = 0; i < chunk; ++i) buf[done + i] = static_cast<char>(tmp[i]);
        }
        done += chunk;
    }
    return true;
}

bool sdhci_write(BlkDev* dev, abi::IoRing&, uint64_t sector, const char* buf, size_t len) {
    auto* sd = static_cast<SdhciDev*>(dev);
    if (!buf || !len || (len & 511u) != 0u) return false;
    for (size_t done = 0; done < len; done += 512u) {
        if (!sd->rw_sector(sector + done / 512u, const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(buf + done)), true)) {
            return false;
        }
    }
    return true;
}

SdhciDev* attach_sdhci(abi::IoRing& ring, uintptr_t mmio_va) {
    auto* sd = usr::make<SdhciDev>();
    if (!sd) return nullptr;
    sd->regs = reinterpret_cast<volatile uint32_t*>(mmio_va);
    sd->name = "sdhci";
    sd->sector_size = 512u;
    sd->max_copy_bytes = 65536u;
    sd->read_sector = sdhci_read;
    sd->write_sector = sdhci_write;
    if (!sd->init(ring)) {
        usr::destroy(sd);
        return nullptr;
    }
    usr::KlogLine(ring).s("sdhci: ").s(sd->sdhc ? "SDHC " : "SDSC ").u(static_cast<uint32_t>(sd->sectors >> 11)).s(" MiB (PIO)");
    return sd;
}

} // namespace

BlkDev* probe_sdhci_platform(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va || dev.mmio_size < 0x100u) return nullptr;
    return attach_sdhci(ring, static_cast<uintptr_t>(dev.mmio_va));
}

BlkDev* probe_sdhci_pci(abi::IoRing& ring, const abi::PciDevInfo& pci) {
    if (!abi::pci_bar_is_mem(pci, 0) || !abi::pci_bar_va(pci, 0)) return nullptr;
    return attach_sdhci(ring, static_cast<uintptr_t>(abi::pci_bar_va(pci, 0)));
}

} // namespace blk
