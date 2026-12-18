// ALi M1533/M1541/M1543C/M7101 (ali15x3) SMBus host controller driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "busses/busses.h"

namespace i2c {
namespace {

// PCI configuration registers on ALi M7101 (10b9:7101)
constexpr uint16_t kCfgSmbBa     = 0x14; // 16-bit SMBus I/O base address (bits 15:5)
constexpr uint16_t kCfgSmbCfg    = 0xD0; // bit 0: SMBus enable
constexpr uint16_t kCfgSmbHstCfg = 0xE0; // bit 0: SMBus host controller enable
constexpr uint16_t kCfgSmbRev    = 0xE2; // SMBus revision

// I/O register offsets from SMBBA (Linux drivers/i2c/busses/i2c-ali15x3.c)
constexpr uint8_t kRegSts   = 0x00; // SMBHSTSTS
constexpr uint8_t kRegCnt   = 0x01; // SMBHSTCNT
constexpr uint8_t kRegStart = 0x02; // SMBHSTSTART (write 0xFF to start)
constexpr uint8_t kRegAdd   = 0x03; // SMBHSTADD
constexpr uint8_t kRegDat0  = 0x04; // SMBHSTDAT0
constexpr uint8_t kRegDat1  = 0x05; // SMBHSTDAT1
constexpr uint8_t kRegBlk   = 0x06; // SMBBLKDAT
constexpr uint8_t kRegCmd   = 0x07; // SMBHSTCMD

// SMBHSTSTS bits
constexpr uint8_t kStsIdle   = 0x04u;
constexpr uint8_t kStsBusy   = 0x08u;
constexpr uint8_t kStsDone   = 0x10u;
constexpr uint8_t kStsDev    = 0x20u; // Device error / NACK
constexpr uint8_t kStsBusErr = 0x40u; // Bus collision
constexpr uint8_t kStsFail   = 0x80u; // Failed transaction
constexpr uint8_t kStsErrs   = kStsDev | kStsBusErr | kStsFail;
constexpr uint8_t kStsClear  = 0xFFu;

// SMBHSTCNT protocol & control bits
constexpr uint8_t kCntKill      = 0x04u;
constexpr uint8_t kCntQuick     = 0x00u;
constexpr uint8_t kCntByte      = 0x10u;
constexpr uint8_t kCntByteData  = 0x20u;
constexpr uint8_t kCntWordData  = 0x30u;
constexpr uint8_t kCntBlockData = 0x40u;
constexpr uint8_t kCntBlockClr  = 0x80u;

constexpr uint32_t kPollUs = 250u;

int32_t ali_transaction(SmbusHost& h, uint8_t proto) {
    // Clear any stale status bits and ensure controller is idle
    h.wr(kRegSts, kStsClear);
    uint8_t s = h.rd(kRegSts);
    if ((s & kStsIdle) == 0u) {
        for (uint32_t w = 0; w < 20000u && (s & kStsIdle) == 0u; w += kPollUs) {
            udelay(kPollUs);
            s = h.rd(kRegSts);
        }
        if ((s & kStsIdle) == 0u) {
            h.wr(kRegCnt, kCntKill);
            udelay(1000);
            h.wr(kRegSts, kStsClear);
            return abi::kI2cErrBusy;
        }
    }

    h.wr(kRegCnt, proto);
    h.wr(kRegStart, 0xFFu);

    udelay(kPollUs);
    for (uint32_t waited = kPollUs;; waited += kPollUs) {
        s = h.rd(kRegSts);
        if ((s & kStsBusy) == 0u && ((s & (kStsDone | kStsErrs)) != 0u || (s & kStsIdle) != 0u)) break;
        if (waited >= h.ad.timeout_us) {
            h.wr(kRegCnt, kCntKill);
            udelay(1000);
            h.wr(kRegSts, kStsClear);
            return abi::kErrTimedOut;
        }
        udelay(kPollUs);
    }

    h.wr(kRegSts, kStsClear);
    if (s & kStsBusErr) return abi::kI2cErrArbLost;
    if (s & kStsDev) return abi::kI2cErrNak;
    if (s & kStsFail) return abi::kI2cErrProto;
    return 0;
}

int32_t ali_xfer(Adapter& ad, uint16_t addr, uint16_t /*flags*/, bool read, uint8_t cmd, SmbusOp op, SmbusData* d) {
    auto& h = *static_cast<SmbusHost*>(ad.priv);
    h.wr(kRegAdd, static_cast<uint8_t>(((addr & 0x7Fu) << 1) | (read ? 1u : 0u)));

    uint8_t proto = 0u;
    switch (op) {
        case SmbusOp::kQuick:
            proto = kCntQuick;
            break;
        case SmbusOp::kByte:
            if (!read) h.wr(kRegCmd, cmd);
            proto = kCntByte;
            break;
        case SmbusOp::kByteData:
            if (!d) return abi::kErrInval;
            h.wr(kRegCmd, cmd);
            if (!read) h.wr(kRegDat0, d->byte);
            proto = kCntByteData;
            break;
        case SmbusOp::kWordData:
            if (!d) return abi::kErrInval;
            h.wr(kRegCmd, cmd);
            if (!read) {
                h.wr(kRegDat0, static_cast<uint8_t>(d->word & 0xFFu));
                h.wr(kRegDat1, static_cast<uint8_t>(d->word >> 8));
            }
            proto = kCntWordData;
            break;
        case SmbusOp::kBlockData: {
            if (!d) return abi::kErrInval;
            h.wr(kRegCmd, cmd);
            if (!read) {
                uint8_t len = d->block[0];
                if (len == 0u || len > 32u) return abi::kI2cErrProto;
                h.wr(kRegDat0, len);
                h.wr(kRegCnt, kCntBlockClr);
                for (uint8_t i = 0; i < len; ++i) h.wr(kRegBlk, d->block[i + 1u]);
            }
            proto = kCntBlockData;
            break;
        }
        default:
            return abi::kErrNotImpl;
    }

    const int32_t r = ali_transaction(h, proto);
    if (r < 0 || !read || op == SmbusOp::kQuick) return r;

    switch (op) {
        case SmbusOp::kByte:
        case SmbusOp::kByteData:
            if (d) d->byte = h.rd(kRegDat0);
            break;
        case SmbusOp::kWordData:
            if (d) d->word = static_cast<uint16_t>(h.rd(kRegDat0) | (static_cast<uint16_t>(h.rd(kRegDat1)) << 8));
            break;
        case SmbusOp::kBlockData: {
            if (!d) break;
            uint8_t len = h.rd(kRegDat0);
            if (len > 32u) len = 32u;
            d->block[0] = len;
            h.wr(kRegCnt, kCntBlockClr);
            for (uint8_t i = 0; i < len; ++i) d->block[i + 1u] = h.rd(kRegBlk);
            break;
        }
        default:
            break;
    }
    return 0;
}

const AdapterOps kAliOps = {nullptr, ali_xfer};

void set_ali_name(Adapter& ad, uint16_t base) {
    Line l;
    l.s("SMBus ALI15X3 adapter at ").hex(base, 4);
    for (size_t i = 0; i < l.n && i + 1 < sizeof(ad.name); ++i) ad.name[i] = l.b[i];
    ad.name[l.n < sizeof(ad.name) ? l.n : sizeof(ad.name) - 1] = '\0';
}

} // namespace

size_t ali15x3_probe(PciFn& fn, Vec<SmbusHost*>& out) {
    if (!port_io_available()) return 0;

    uint16_t raw_ba = 0;
    uint8_t cfg = 0, hst_cfg = 0, rev = 0;
    if (!pci_cfg_read16(*fn.ring, fn.bdf, kCfgSmbBa, &raw_ba)) return 0;
    (void)pci_cfg_read8(*fn.ring, fn.bdf, kCfgSmbCfg, &cfg);
    (void)pci_cfg_read8(*fn.ring, fn.bdf, kCfgSmbHstCfg, &hst_cfg);
    (void)pci_cfg_read8(*fn.ring, fn.bdf, kCfgSmbRev, &rev);

    const uint16_t base = static_cast<uint16_t>(raw_ba & 0xFFE0u);
    if (base == 0u) {
        Line().s("[i2c] ali15x3 ").bdf(fn.info).s(": SMBus base address unconfigured").log();
        return 0;
    }
    if ((cfg & 0x01u) == 0u) {
        (void)pci_cfg_write8(*fn.ring, fn.bdf, kCfgSmbCfg, static_cast<uint8_t>(cfg | 0x01u));
    }
    if ((hst_cfg & 0x01u) == 0u) {
        (void)pci_cfg_write8(*fn.ring, fn.bdf, kCfgSmbHstCfg, static_cast<uint8_t>(hst_cfg | 0x01u));
    }

    auto* h = static_cast<SmbusHost*>(usr::malloc(sizeof(SmbusHost)));
    if (!h) return 0;
    *h = SmbusHost{};
    h->io = base;
    h->ad.ops = &kAliOps;
    h->ad.priv = h;
    h->ad.driver = "ali15x3";
    h->ad.io_base = base;
    h->ad.pci_bdf = fn.bdf;
    h->ad.timeout_us = 150000u;
    h->ad.retries = 3;
    h->ad.hw_func = abi::kI2cFuncQuick | abi::kI2cFuncSmbusByte | abi::kI2cFuncSmbusByteData |
                    abi::kI2cFuncSmbusWordData | abi::kI2cFuncSmbusBlockData;
    set_ali_name(h->ad, base);

    if (!out.push(h)) {
        usr::free(h);
        return 0;
    }
    Line().s("[i2c] ").s(h->ad.name).s(" rev=0x").hex(rev, 2).log();
    return 1;
}

} // namespace i2c
