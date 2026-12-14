// Intel i801/ICH/PCH SMBus host controller (feature table generated from Linux i2c-i801)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "busses/busses.h"

namespace i2c {
namespace {

constexpr uint16_t kCfgHstCfg = 0x40;
constexpr uint8_t kHstCfgHstEn = 1u << 0, kHstCfgSmiEn = 1u << 1, kHstCfgI2cEn = 1u << 2, kHstCfgSpdWd = 1u << 4;
constexpr uint32_t kBarMmio = 0, kBarIo = 4;

// HSTSTS.INUSE is a read-to-set semaphore shared with firmware/ACPI. Wait for a holder to
// finish; a semaphore left set without bus activity is stale and used anyway, as Linux does.
int32_t i801_acquire(SmbusHost& h, SmbusOp, bool) {
    constexpr uint32_t kWaitMs = 20;
    for (uint32_t ms = 0; ms < kWaitMs; ++ms) {
        if (!(h.rd(kSmbHstSts) & kStsInuse)) return 0;
        udelay(1000);
    }
    if (h.rd(kSmbHstSts) & kStsHostBusy) return abi::kI2cErrBusy;
    if (!h.warned_inuse) {
        h.warned_inuse = true;
        Line().s("[i2c] ").s(h.ad.name).s(": INUSE_STS held without bus activity, treating as stale").log();
    }
    return 0;
}

struct I801Chip {
    abi::IoRing* ring;
    uint32_t     bdf;
    uint8_t      hstcfg;   // value programmed at probe (HST_EN set, I2C_EN clear)
};

bool i801_i2c_mode(SmbusHost& h, bool on) {
    const auto* c = static_cast<const I801Chip*>(h.chip);
    return pci_cfg_write8(*c->ring, c->bdf, kCfgHstCfg, static_cast<uint8_t>(on ? (c->hstcfg | kHstCfgI2cEn) : c->hstcfg));
}

const SmbusHostHooks kI801Hooks = {i801_acquire, nullptr, i801_i2c_mode};

} // namespace

size_t i801_probe(PciFn& fn, Vec<SmbusHost*>& out) {
    const abi::PciDevInfo& p = fn.info;
    const i801::Id* id = i801_lookup(p.vendor, p.device);
    if (!id) return 0;
    const uintptr_t mmio = abi::pci_bar_is_mem(p, kBarMmio) ? abi::pci_bar_va(p, kBarMmio) : 0;
    const uint16_t io = abi::pci_bar_port(p, kBarIo);
    if (!mmio && !(io && port_io_available())) {
        Line().s("[i2c] i801 ").bdf(p).s(": SMBus base address uninitialized").log();
        return 0;
    }
    uint8_t hstcfg = 0;
    if (!pci_cfg_read8(*fn.ring, fn.bdf, kCfgHstCfg, &hstcfg)) {
        Line().s("[i2c] i801 ").bdf(p).s(": SMBHSTCFG not readable").log();
        return 0;
    }
    // As Linux i801_setup_hstcfg: enable the host, SMBus (not I2C) timing.
    const uint8_t want = static_cast<uint8_t>((hstcfg | kHstCfgHstEn) & ~kHstCfgI2cEn);
    const bool cfg_wr = want == hstcfg || pci_cfg_write8(*fn.ring, fn.bdf, kCfgHstCfg, want);
    if (!(hstcfg & kHstCfgHstEn)) {
        if (!cfg_wr) {
            Line().s("[i2c] i801 ").bdf(p).s(": host controller disabled by firmware, cannot enable").log();
            return 0;
        }
        Line().s("[i2c] i801 ").bdf(p).s(": enabling SMBus host controller (SMBHSTCFG=").hex(hstcfg, 2).s(")").log();
    }
    auto* chip = static_cast<I801Chip*>(usr::malloc(sizeof(I801Chip)));
    if (!chip) return 0;
    *chip = I801Chip{fn.ring, fn.bdf, want};

    auto* h = static_cast<SmbusHost*>(usr::malloc(sizeof(SmbusHost)));
    if (!h) {
        usr::free(chip);
        return 0;
    }
    *h = SmbusHost{};
    h->chip = chip;
    h->mmio = reinterpret_cast<volatile uint8_t*>(mmio);
    h->io = mmio ? 0 : io;
    h->hooks = &kI801Hooks;
    h->feat = kHostByteByByte | kHostProcCall | kHostNeedIntr | kHostKill | kHostInuse;
    if (id->features & i801::kFeatSmbusPec) h->feat |= kHostPec;
    if (id->features & i801::kFeatBlockBuffer) {
        h->feat |= kHostBlockBuffer;
        if (id->features & i801::kFeatBlockProc) h->feat |= kHostBlockProc;
    }
    if (id->features & i801::kFeatI2cBlockRead) h->feat |= kHostI2cRead;
    if (cfg_wr) h->feat |= kHostI2cWrite;
    if (id->features & i801::kFeatHostNotify) h->feat |= kHostNotify;
    if (hstcfg & kHstCfgSpdWd) h->feat |= kHostSpdWd;
    if ((id->features & (i801::kFeatSmbusPec | i801::kFeatBlockBuffer)) != 0) {
        h->wr(kSmbAuxCtl, static_cast<uint8_t>(h->rd(kSmbAuxCtl) & ~0x03u));
    }
    h->ad.timeout_us = 200000;
    h->ad.retries = 3;
    h->ad.pci_bdf = fn.bdf;
    smbus_host_init(*h, "i801");
    set_name(h->ad, (id->features & i801::kFeatIdf) ? "SMBus I801 IDF " : "SMBus I801 ", id->name,
             mmio ? ~0u : io);
    if (!out.push(h)) {
        usr::free(chip);
        usr::free(h);
        return 0;
    }
    Line l;
    l.s("[i2c] ").bdf(p).s(" ").s(h->ad.name);
    if (mmio) l.s(" (MMIO BAR0)");
    if (hstcfg & kHstCfgSmiEn) l.s(", SMI# routed");
    if (hstcfg & kHstCfgSpdWd) l.s(", SPD write disable");
    l.log();
    return 1;
}

} // namespace i2c
