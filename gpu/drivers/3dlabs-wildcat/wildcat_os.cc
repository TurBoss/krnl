// 3Dlabs Wildcat II (Intergraph "Wildcat Pro" architecture): PCI probe, register access, delays, log and microcode file.
// 3d3d:07a1 Wildcat II 5000/5110, 3d3d:07a2 the "Bobcat" board of the Sun XVR-500, 1091:07a0 Wildcat II PCI Lite.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "wildcat.h"
#include "drivers/3dlabs-wildcat/mmio.h"
#include "common/pci_client.h"
#include "drivers/common/firmware.h"

namespace fb {

namespace wildcat {

namespace {

constexpr uint16_t kVend3dlabs = 0x3d3d, kVendIntergraph = 0x1091;
constexpr uint16_t kDevBobcat = 0x07a2, kDevII = 0x07a1, kDevPro = 0x07a0;
constexpr uint16_t kSubdev5110 = 0x1021, kSubdevPciLite = 0x0140;
constexpr const char* kUcode = "wildcat2/wcgga2.img";

Dev g_dev;

uint32_t hw_rd(Hw& hw, uint32_t off) { return r32(static_cast<Dev*>(hw.priv)->regs, off); }
void hw_wr(Hw& hw, uint32_t off, uint32_t v) { w32(static_cast<Dev*>(hw.priv)->regs, off, v); }
uint8_t hw_rd8(Hw& hw, uint32_t off) { return r8(static_cast<Dev*>(hw.priv)->regs, off); }
void hw_udelay(Hw& hw, uint32_t us) { udelay(*static_cast<Dev*>(hw.priv), us); }
void hw_cfg_wr(Hw& hw, uint32_t where, uint32_t v) {
    Dev& d = *static_cast<Dev*>(hw.priv);
    (void)usr::pci_cfg_write_masked(*d.ring, d.bdf, static_cast<uint16_t>(where), v, ~0u);
}
void hw_log(Hw& hw, const char* msg, uint32_t a, uint32_t b) {
    Dev& d = *static_cast<Dev*>(hw.priv);
    usr::KlogLine(*d.ring).s("[wildcat] ").s(msg).s(" (").x(a).s(" ").x(b).s(")");
}
constexpr HwOps kHwOps = {hw_rd, hw_wr, hw_rd8, hw_udelay, hw_cfg_wr, hw_log};

// Miniport 0x11c42: PCI config 0x5c bits 7:5 name the first BAR; frame buffer, registers and the burst BAR follow
bool find_bars(Dev& d, const abi::PciDevInfo& p, uint32_t& fb, uint32_t& regs) {
    uint32_t v = 0, n = 0, bars[2] = {};
    if (!usr::pci_cfg_read32(*d.ring, d.bdf, 0x5c, &v)) return false;
    for (uint32_t i = (v >> 5) & 7; i < abi::kPciNumBars && n < 2; ++i)
        if (abi::pci_bar_is_mem(p, i)) bars[n++] = i;
    if (n < 2) return false;
    fb = bars[0], regs = bars[1];
    return abi::pci_bar_va(p, fb) && abi::pci_bar_va(p, regs);
}

bool load_ucode(Dev& d) {
    uint8_t* img = nullptr;
    size_t len = 0;
    if (!fw::Reader(*d.ring).load(kUcode, &img, &len, 32, 1u << 20)) {
        usr::KlogLine(*d.ring).s("[wildcat] no ").s(kUcode).s(", 2D and 3D acceleration off");
        return false;
    }
    const bool ok = ucode_load(d, img, len);
    usr::free(img);
    if (!ok) usr::KlogLine(*d.ring).s("[wildcat] ").s(kUcode).s(" not loaded");
    return ok;
}

} // namespace

void hw_bind(Dev& d) {
    d.hw.ops = &kHwOps;
    d.hw.priv = &d;
}

void udelay(Dev& d, uint32_t us) {
    if (us >= 1000) return usr::sleep_ms(*d.ring, (us + 999) / 1000);
    for (const uint64_t end = usr::clock_us(*d.ring) + us; usr::clock_us(*d.ring) < end;) {}
}

void note(Dev& d, const char* msg, uint32_t v) {
    usr::KlogLine l(*d.ring);
    l.s("[wildcat] ").s(msg);
    if (v != ~0u) l.s(" ").u(v);
}

} // namespace wildcat

FbDev* probe_3dlabs_wildcat_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    using namespace wildcat;
    Dev& d = g_dev;
    d = Dev{};
    d.ring = &ring;
    d.bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    uint32_t sub = 0, fb = 0, regs = 0;
    if (!usr::pci_cfg_read32(ring, d.bdf, 0x2c, &sub)) return nullptr;
    const uint16_t subdev = static_cast<uint16_t>(sub >> 16);
    if (pinfo.vendor == kVend3dlabs && pinfo.device == kDevBobcat) {
        d.hw.cls = Class::kBobcat, d.base.name = "3dlabs-wildcat-xvr500";
    } else if (pinfo.vendor == kVend3dlabs && pinfo.device == kDevII) {
        d.hw.cls = Class::kII, d.hw.is_5110 = subdev == kSubdev5110, d.base.name = "3dlabs-wildcat2";
    } else if (pinfo.vendor == kVendIntergraph && pinfo.device == kDevPro && subdev == kSubdevPciLite) {
        d.hw.cls = Class::kPro, d.hw.pci_lite = true, d.base.name = "3dlabs-wildcat2-pci";
    } else {
        return nullptr;
    }
    if (!find_bars(d, pinfo, fb, regs)) {
        note(d, "no frame buffer and register BAR");
        return nullptr;
    }
    d.regs = abi::pci_bar_va(pinfo, regs);
    d.vram = reinterpret_cast<volatile uint8_t*>(abi::pci_bar_va(pinfo, fb));
    d.vram_size = pinfo.bar[fb].map_size < pinfo.bar[fb].size ? pinfo.bar[fb].map_size : pinfo.bar[fb].size;
    d.vram_bus = pinfo.bar[fb].addr;
    hw_bind(d);

    // display registers bus-error on reads until the board is initialized (Linux driver: read unless forced)
    d.fw_running = hw_running(d.hw);
    if (!d.fw_running) {
        note(d, "bringing up the board");
        if (!hw_init(d.hw)) return nullptr;
    } else if (!cfg_decode(d.hw)) {
        note(d, "unsupported configuration block, family", d.hw.cfg.blk[0x21] >> 3);
        return nullptr;
    }
    usr::KlogLine(ring).s("[wildcat] ").s(d.base.name).s(": ").u(d.hw.cfg.units).s(" unit(s), ").u(d.hw.cfg.memfill >> 20)
        .s(" MiB frame buffer, ").u(d.hw.cfg.memsize >> 20).s(" MiB texture memory, aperture ").u(static_cast<uint32_t>(d.vram_size >> 20))
        .s(" MiB").s(d.fw_running ? ", firmware mode running" : "");

    // without microcode the display works, without acceleration
    d.ucode = load_ucode(d) && engine_init(d);
    init_display(d);
    d.base.hw_info = d.ga ? "wildcat: 2D and 3D engine" : d.ucode ? "wildcat: 2D engine" : "wildcat: no microcode, display only";
    if (start_display(d)) return &d.base;
    note(d, "no mode");
    return nullptr;
}

} // namespace fb
