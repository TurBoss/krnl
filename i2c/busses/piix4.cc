// PIIX4-compatible SMBus hosts: Intel PIIX4/440MX, ServerWorks, ATI SB, AMD/Hygon FCH (after Linux i2c-piix4)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "busses/busses.h"

namespace i2c {
namespace {

constexpr uint16_t kCfgSmbBa = 0x90, kCfgHstCfg = 0xD2, kCfgRev = 0xD6, kCfgSb700Aux = 0x58;
constexpr uint16_t kPmIdx = 0xCD6, kPmData = 0xCD7;   // SB800/FCH power-management index/data
constexpr uint16_t kImcIdx = 0x3E, kImcData = 0x3F;   // KERNCZ IMC mailbox
constexpr uint8_t kPmPortSel = 0x2c, kPmPortSelAlt = 0x2e, kPmPortSelSel = 0x2f;
constexpr uint8_t kPmPortSelKerncz = 0x02, kPortMaskKerncz = 0x18, kPortShiftKerncz = 3;
constexpr uint8_t kSlvCntSemReq = 0x10, kSlvCntSemRel = 0x20;
constexpr uint8_t kI2cCfgOff = 0x10;

enum class Imc : uint8_t { kAbsent, kActive, kUnknown };

// Per-controller multiplexing state shared by the main-bus port adapters.
struct Sb800 {
    uint8_t sel_reg = 0;
    uint8_t sel_mask = 0;
    uint8_t sel_shift = 0;
    Imc     imc = Imc::kAbsent;
};

struct Sb800Port {
    Sb800*  ctl = nullptr;
    uint8_t port = 0;  // already shifted into sel_mask
    uint8_t prev = 0;
    uint8_t slvcnt = 0;
    bool    imc_slept = false;
};

uint8_t pm_read(uint8_t reg) {
    port_out8(kPmIdx, reg);
    return port_in8(kPmData);
}

void pm_write(uint8_t reg, uint8_t v) {
    port_out8(kPmIdx, reg);
    port_out8(kPmData, v);
}

void imc_write(uint8_t idx, uint8_t v) {
    port_out8(kImcIdx, idx);
    port_out8(kImcData, v);
}

// IMC mailbox command 0x96: request (0xB4) or release (0xB5) SMBus ownership, Linux piix4_imc_sleep.
bool imc_mailbox(uint8_t flag) {
    imc_write(0x82, 0x00);
    imc_write(0x83, flag);
    imc_write(0x80, 0x96);
    for (uint32_t ms = 0; ms < 500; ++ms) {
        port_out8(kImcIdx, 0x82);
        if (port_in8(kImcData) == 0xFA) return true;
        udelay(1000);
    }
    return false;
}

int32_t sb800_acquire(SmbusHost& h, SmbusOp op, bool) {
    auto& p = *static_cast<Sb800Port*>(h.chip);
    // Host semaphore in SMBSLVCNT arbitrates with the IMC/ASF firmware (port 0 users).
    uint8_t s = h.rd(kSmbSlvCnt);
    bool owned = false;
    for (uint32_t ms = 0; ms < 100 && !owned; ++ms) {
        h.wr(kSmbSlvCnt, static_cast<uint8_t>(s | kSlvCntSemReq));
        s = h.rd(kSmbSlvCnt);
        owned = (s & kSlvCntSemReq) != 0;
        if (!owned) udelay(1000);
    }
    if (!owned) return abi::kI2cErrBusy;
    p.slvcnt = s;
    p.imc_slept = false;
    if (op == SmbusOp::kBlockData && p.ctl->imc == Imc::kActive) {
        p.imc_slept = imc_mailbox(0xB4);
        if (!p.imc_slept) {
            Line().s("[i2c] ").s(h.ad.name).s(": IMC mailbox timeout, continuing without IMC notification").log();
            p.ctl->imc = Imc::kAbsent;
        }
    }
    const uint8_t cur = pm_read(p.ctl->sel_reg);
    p.prev = cur & p.ctl->sel_mask;
    const uint8_t val = static_cast<uint8_t>((cur & ~p.ctl->sel_mask) | p.port);
    if (val != cur) pm_write(p.ctl->sel_reg, val);
    return 0;
}

void sb800_release(SmbusHost& h, SmbusOp, bool) {
    auto& p = *static_cast<Sb800Port*>(h.chip);
    // Restore the previous port selection; some systems rely on it (Linux piix4_access_sb800).
    const uint8_t cur = pm_read(p.ctl->sel_reg);
    const uint8_t val = static_cast<uint8_t>((cur & ~p.ctl->sel_mask) | p.prev);
    if (val != cur) pm_write(p.ctl->sel_reg, val);
    h.wr(kSmbSlvCnt, static_cast<uint8_t>(p.slvcnt | kSlvCntSemRel));
    if (p.imc_slept) (void)imc_mailbox(0xB5);
}

const SmbusHostHooks kSb800Hooks = {sb800_acquire, sb800_release, nullptr};

SmbusHost* new_host(PciFn& fn, uint16_t base, const char* suffix) {
    auto* h = static_cast<SmbusHost*>(usr::malloc(sizeof(SmbusHost)));
    if (!h) return nullptr;
    *h = SmbusHost{};
    h->io = base;
    h->feat = kHostBlockFifo;
    h->ad.timeout_us = 190000;  // MAX_TIMEOUT polls of 250-500 us
    h->ad.retries = 3;
    h->ad.pci_bdf = fn.bdf;
    smbus_host_init(*h, "piix4");
    set_name(h->ad, "SMBus PIIX4 adapter", suffix, base);
    return h;
}

bool add(Vec<SmbusHost*>& out, SmbusHost* h) {
    if (h && out.push(h)) return true;
    usr::free(h);
    return false;
}

size_t setup_piix4(PciFn& fn, Vec<SmbusHost*>& out) {
    const abi::PciDevInfo& p = fn.info;
    uint16_t base = 0;
    uint8_t hstcfg = 0, rev = 0;
    if (!pci_cfg_read16(*fn.ring, fn.bdf, kCfgSmbBa, &base) || !pci_cfg_read8(*fn.ring, fn.bdf, kCfgHstCfg, &hstcfg)) {
        Line().s("[i2c] piix4 ").bdf(p).s(": config space not readable").log();
        return 0;
    }
    base &= 0xFFF0u;
    if (!base) {
        Line().s("[i2c] piix4 ").bdf(p).s(": SMBus base address uninitialized").log();
        return 0;
    }
    if (!(hstcfg & 1u)) {
        Line().s("[i2c] piix4 ").bdf(p).s(": SMBus host controller not enabled").log();
        return 0;
    }
    (void)pci_cfg_read8(*fn.ring, fn.bdf, kCfgRev, &rev);
    SmbusHost* h = new_host(fn, base, "");
    if (!h) return 0;
    if (p.vendor == piix4::kVendorIdServerworks && p.device == piix4::kDeviceIdServerworksCsb5) h->settle_us = 2000;
    if (!add(out, h)) return 0;
    Line l;
    l.s("[i2c] ").bdf(p).s(" ").s(h->ad.name).s(" revision ").u(rev);
    const uint8_t irq = hstcfg & 0x0Eu;
    l.s(irq == 8 || irq == 2 ? ", IRQ" : irq == 0 ? ", SMI#" : ", unknown interrupt routing");
    l.log();
    return 1;
}

// SB800 and later: base and enable live in PM registers (Linux piix4_setup_sb800_smba).
bool sb800_base(const abi::PciDevInfo& p, bool aux, uint16_t* base) {
    const bool new_layout =
        (p.vendor == piix4::kVendorIdAmd && p.device == piix4::kDeviceIdAmdHudson2Smbus && p.rev >= 0x41) ||
        (p.vendor == piix4::kVendorIdAmd && p.device == piix4::kDeviceIdAmdKernczSmbus && p.rev >= 0x49) ||
        (p.vendor == piix4::kVendorIdHygon && p.device == piix4::kDeviceIdAmdKernczSmbus);
    const uint8_t smb_en = new_layout ? 0x00 : (aux ? 0x28 : 0x2c);
    const uint8_t lo = pm_read(smb_en), hi = pm_read(static_cast<uint8_t>(smb_en + 1));
    if (lo == 0xFF && hi == 0xFF) {
        // KERNCZ rev >= 0x51 may disable CD6h/CD7h decode; its ACPIMMIO PM block (0xFED80300)
        // has no user-space mapping path yet.
        Line().s("[i2c] piix4 ").bdf(p).s(": PM index/data ports not decoded (ACPIMMIO-only FCH unsupported)").log();
        return false;
    }
    bool enabled;
    if (!smb_en) {
        enabled = (lo & 0x10u) != 0;
        *base = static_cast<uint16_t>((hi << 8) | (aux ? 0x20u : 0u));
    } else {
        enabled = (lo & 0x01u) != 0;
        *base = static_cast<uint16_t>(((hi << 8) | lo) & 0xFFE0u);
    }
    if (!enabled || !*base) {
        Line().s("[i2c] piix4 ").bdf(p).s(aux ? ": auxiliary" : ":").s(" SMBus host controller not enabled").log();
        return false;
    }
    return true;
}

size_t setup_sb800(PciFn& fn, Vec<SmbusHost*>& out) {
    const abi::PciDevInfo& p = fn.info;
    if (!port_io_available()) return 0;
    const bool amd = p.vendor == piix4::kVendorIdAmd || p.vendor == piix4::kVendorIdHygon;
    const bool kerncz_like = p.device == piix4::kDeviceIdAmdKernczSmbus ||
                             (p.device == piix4::kDeviceIdAmdHudson2Smbus && p.rev >= 0x1F);
    uint16_t base = 0;
    if (!sb800_base(p, false, &base)) return 0;

    auto* ctl = static_cast<Sb800*>(usr::malloc(sizeof(Sb800)));
    if (!ctl) return 0;
    *ctl = Sb800{};
    if (amd && kerncz_like) {
        ctl->sel_reg = kPmPortSelKerncz;
        ctl->sel_mask = kPortMaskKerncz;
        ctl->sel_shift = kPortShiftKerncz;
    } else if (amd) {
        ctl->sel_reg = kPmPortSelAlt;
        ctl->sel_mask = 0x06;
        ctl->sel_shift = 1;
    } else {
        ctl->sel_reg = (pm_read(kPmPortSelSel) & 0x01u) ? kPmPortSelAlt : kPmPortSel;
        ctl->sel_mask = 0x06;
        ctl->sel_shift = 1;
    }
    // IMC presence is bit 7 of config 0x40 on device 00:14.3 (coreboot AMD IMC notes).
    if (amd && p.device == piix4::kDeviceIdAmdKernczSmbus) {
        uint8_t imc = 0;
        if (pci_cfg_read8(*fn.ring, abi::pci_encode_bdf(p.bus, 0x14, 3), 0x40, &imc)) {
            ctl->imc = (imc & 0x80u) ? Imc::kActive : Imc::kAbsent;
        } else {
            ctl->imc = Imc::kUnknown;
        }
    }
    const uint8_t i2ccfg = port_in8(static_cast<uint16_t>(base + kI2cCfgOff));
    const uint32_t ports = (amd && kerncz_like) ? 2 : 4;
    static constexpr const char* kPortNames[] = {" port 0", " port 2", " port 3", " port 4"};
    size_t added = 0;
    for (uint32_t i = 0; i < ports; ++i) {
        auto* sp = static_cast<Sb800Port*>(usr::malloc(sizeof(Sb800Port)));
        SmbusHost* h = sp ? new_host(fn, base, kPortNames[i]) : nullptr;
        if (!h) {
            usr::free(sp);
            break;
        }
        *sp = Sb800Port{};
        sp->ctl = ctl;
        sp->port = static_cast<uint8_t>(i << ctl->sel_shift);
        h->chip = sp;
        h->hooks = &kSb800Hooks;
        h->ad.port = static_cast<uint8_t>(i == 0 ? 0 : i + 1);
        // Unknown IMC state: no IMC handshake, so refuse the long block transfers it collides with.
        if (ctl->imc == Imc::kUnknown) {
            h->feat &= ~kHostBlockFifo;
            smbus_host_init(*h, "piix4");
        }
        if (!add(out, h)) {
            usr::free(sp);
            break;
        }
        ++added;
    }
    Line l;
    l.s("[i2c] ").bdf(p).s(" SB800/FCH SMBus at ").hex(base, 4).s(" revision ").u(i2ccfg >> 4).s(", ").u(added);
    l.s(" ports via PM ").hex(ctl->sel_reg, 2).s((i2ccfg & 1u) ? ", IRQ" : ", SMI#");
    l.s(ctl->imc == Imc::kActive ? ", IMC active" : ctl->imc == Imc::kUnknown ? ", IMC state unknown (block data disabled)" : "");
    l.log();
    if (!added) usr::free(ctl);
    return added;
}

size_t setup_aux(PciFn& fn, Vec<SmbusHost*>& out, bool sb800) {
    const abi::PciDevInfo& p = fn.info;
    uint16_t base = 0;
    if (p.vendor == piix4::kVendorIdAti && p.device == piix4::kDeviceIdAtiSbx00Smbus) {
        if (p.rev < 0x40) {
            if (!pci_cfg_read16(*fn.ring, fn.bdf, kCfgSb700Aux, &base) || !(base & 1u)) return 0;
            base &= 0xFFF0u;
        } else if (!sb800_base(p, true, &base)) {
            return 0;
        }
    } else if (p.vendor == piix4::kVendorIdAmd &&
               (p.device == piix4::kDeviceIdAmdHudson2Smbus || p.device == piix4::kDeviceIdAmdKernczSmbus)) {
        // Linux skips the aux port when ACPI describes ASF (\_SB.ASFC); without ACPI we cannot tell.
        Line().s("[i2c] piix4 ").bdf(p).s(": auxiliary port skipped (ASF ownership unknown)").log();
        return 0;
    } else {
        return 0;
    }
    if (!base) return 0;
    SmbusHost* h = new_host(fn, base, sb800 ? " port 1" : "");
    if (!h) return 0;
    h->ad.port = 1;
    if (!add(out, h)) return 0;
    Line().s("[i2c] ").bdf(p).s(" auxiliary ").s(h->ad.name).log();
    return 1;
}

} // namespace

size_t piix4_probe(PciFn& fn, Vec<SmbusHost*>& out) {
    const abi::PciDevInfo& p = fn.info;
    if (!piix4_lookup(p.vendor, p.device)) return 0;
    if (!port_io_available()) {
        Line().s("[i2c] piix4 ").bdf(p).s(": needs x86 port I/O").log();
        return 0;
    }
    const bool sb800 = (p.vendor == piix4::kVendorIdAti && p.device == piix4::kDeviceIdAtiSbx00Smbus && p.rev >= 0x40) ||
                       p.vendor == piix4::kVendorIdAmd || p.vendor == piix4::kVendorIdHygon;
    size_t n = sb800 ? setup_sb800(fn, out) : setup_piix4(fn, out);
    if (n) n += setup_aux(fn, out, sb800);
    return n;
}

} // namespace i2c
