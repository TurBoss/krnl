// Silicon Motion Lynx3D (SM820), Lynx3DM and Lynx3DM+ (SM720): probe, engine status, 3D bring-up and lockups
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The register path of the vendor's D3D HAL as docs/lynx3d of mesa-remeber describes it (PIO, no FIFO count: the chip
// holds the bus while its FIFO is full) and the chip table of the mesa-remeber kernel driver. No chip is verified on
// hardware yet.

#include "drivers/smi-lynx3d/lynx3d.h"

#include "common/klog.h"
#include "common/pci_client.h"

namespace fb::lynx3d {

LxDev g_lx;

namespace {

constexpr Chip kChips[] = {
    {kDev3d, 0x00, 0xff, "Lynx3D", false, 0x680000, 0x40000, 0, 0x680000, {16, 2, 4, 6}, 512u << 10, 3, 0x1c, 0x10, 1, 0x18, 0x10, 1,
     {{0x3b, 0x0d}, {0x58, 0x15}, {0x60, 0x19}, {0x38, 0x10}}, {0x3b, 0x0d}, true, 0x00100000u, 0x000fffffu, 135000},
    {kDev3dm, 0xca, 0xca, "Lynx3DM+", true, 0, 0xc0000, 0x200000, 0x1e00000, {16, 2, 4, 8}, 0, 4, 0x0c, 0, 3, 0x08, 0, 2,
     {{0x0c, 0x02}, {0x0c, 0x02}, {0x0e, 0x02}, {0x0f, 0x02}}, {0x09, 0x02}, false, 0x80000000u, 0x003fffffu, 200000},
    {kDev3dm, 0x00, 0xff, "Lynx3DM", true, 0, 0xc0000, 0x200000, 0x1e00000, {16, 2, 4, 8}, 0, 4, 0x0c, 0, 3, 0x08, 0, 2,
     {{0x0c, 0x02}, {0x0c, 0x02}, {0x0e, 0x02}, {0x0f, 0x02}}, {0x09, 0x02}, false, 0x80000000u, 0x003fffffu, 200000},
};

constexpr uint64_t kLockupUs = 1000000;
constexpr uint32_t kSpinPolls = 2000;

template <typename F> bool poll(LxDev* d, F&& done) {
    if (done()) return true;
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; !done(); ++polls) {
        if (polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > kLockupUs) return false;
        sleep_ms(d, 1);
    }
    return true;
}

// The idle test of a chip: reads in a row that all match
bool idle_reads(LxDev* d, uint8_t mask, uint8_t val, uint8_t reads) {
    for (uint8_t i = 0; i < reads; ++i)
        if ((status(d) & mask) != val) return false;
    return true;
}

// The engine reset of the X driver (SR15 bits 5:4), then the drawing engine registers are lost
void lockup(LxDev* d, const char* what) {
    ++d->lockups;
    if (d->ring) usr::KlogLine(*d->ring).s("[lynx3d] engine lockup at ").s(what).s(": SR16 ").x(status(d), 2);
    const uint8_t sr15 = d->vga.sr(kSrReset);
    d->vga.sr(kSrReset, sr15 | kSr15Reset2d), d->vga.sr(kSrReset, sr15);
    d->state_ok = false, d->busy_2d = false;
    if (!poll(d, [&] { return idle_reads(d, d->chip->idle_mask, d->chip->idle_val, d->chip->idle_reads); })) {
        d->dead = d->base.hw_lost = true;
        if (d->ring) usr::KlogLine(*d->ring).s("[lynx3d] engine does not stop, drawing disabled");
    }
}

} // namespace

const Chip* chip_lookup(uint16_t device, uint8_t rev) {
    for (const Chip& c : kChips)
        if (c.device == device && rev >= c.rev_min && rev <= c.rev_max) return &c;
    return nullptr;
}

void sleep_ms(LxDev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}
uint64_t now_us(LxDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

uint8_t status(LxDev* d) { return d->vga.sr(kSrStatus); }

// Room in the drawing engine's FIFO: SR16 bit 4, before every register group as the X driver
bool wait_fifo(LxDev* d) {
    if (d->dead) return false;
    if (poll(d, [&] { return (status(d) & kSr16FifoEmpty) != 0; })) return true;
    lockup(d, "FIFO");
    return false;
}

bool wait_2d(LxDev* d) {
    if (d->dead) return false;
    if (poll(d, [&] { return idle_reads(d, d->chip->idle2d_mask, d->chip->idle2d_val, d->chip->idle2d_reads); })) return d->busy_2d = false, true;
    lockup(d, "2D");
    return false;
}

bool wait_3d(LxDev* d) {
    if (d->dead) return false;
    if (poll(d, [&] { return idle_reads(d, d->chip->idle_mask, d->chip->idle_val, d->chip->idle_reads); })) return d->busy_2d = false, true;
    lockup(d, "3D");
    return false;
}

// First 3D use (ContextCreate): engine idle, SR66 bit 0 clear, the 3D memory clock, two retraces, the 0820 burst off
bool engine_3d_on(LxDev* d) {
    if (d->engine3d) return !d->dead;
    if (!wait_3d(d)) return false;
    const Chip& c = *d->chip;
    const uint8_t sel = d->vga.sr(kSrMclkSel) & 3u;
    const uint8_t* mclk = !sel && d->rev <= 0xb0 ? c.mclk_b0 : c.mclk[sel];
    d->vga.sr_rmw(kSr3d, static_cast<uint8_t>(~kSr663dOff), 0);
    d->vga.sr(kSrMclkNum, mclk[0]), d->vga.sr(kSrMclkDen, mclk[1]);
    d->vga.wait_vretrace(d->ring ? 0x100000u : 64u), d->vga.wait_vretrace(d->ring ? 0x100000u : 64u);
    d->sr17 = d->vga.sr(kSrBurst);
    if (c.burst_3d_off) d->vga.sr(kSrBurst, static_cast<uint8_t>(d->sr17 & ~kSr17Burst));
    if (c.c0720) w32(d->regs, kCmd2, kC2ZInit); // the IZ pulse of context create
    d->engine3d = true, d->state_ok = false;
    return true;
}

// Before a state block: the engine idle (Caps3D bit 0), on the 0820 then the SR15 bit 6 pulse and DPR0E
bool state_begin(LxDev* d) {
    if (!wait_3d(d)) return false;
    if (!d->c0720()) {
        const uint8_t sr15 = d->vga.sr(kSrReset);
        d->vga.sr(kSrReset, sr15 | kSr15Abort), d->vga.sr(kSrReset, static_cast<uint8_t>(sr15 & ~kSr15Abort));
        w16(d->regs, kDpr0e, 0x000f);
    }
    return true;
}

void state_reg(LxDev* d, uintptr_t reg, uint32_t v) {
    w32(d->regs, reg, v);
    d->state[(reg - kZInit) / 4] = v;
}

void lx_wait_idle(FbDev* self) {
    LxDev* d = dev_of(self);
    if (!d->dead) wait_3d(d);
}

namespace {

void lx_flush(FbDev*) {} // registers take effect as they are written

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const LxDev* d = dev_of(self);
    auto num = [&](const char* key, uint64_t v) {
        char s[24];
        int n = 0;
        do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
        while (n) out.append(&s[--n], 1);
    };
    num("triangles", d->triangles), num("primitives", d->prims), num("fills", d->fills), num("copies", d->copies);
    num("flips", d->flips), num("lockups", d->lockups);
}

// Registers decoded: the index reads back and SR18 holds linear mode
bool regs_alive(const vga::Io& io) {
    io.wr(vga::kSrIdx, kSrLinear);
    return io.rd(vga::kSrIdx) == kSrLinear && (io.rd(vga::kSrIdx + 1) & kSr18Linear);
}

} // namespace

// The vendor's default Caps3D word (D3D-NOTES section 1)
uint32_t default_caps3d(const Chip& c, uint8_t rev, uint8_t sr71) {
    if (!c.c0720) return rev == 0xa2 ? 0x00088003u : sr71 & 0x80 && rev == 0xa3 ? 0x00080003u : 0x00000003u;
    return rev == 0xb0 ? 0x01800001u : 0x00000001u;
}

} // namespace fb::lynx3d

namespace fb {
using namespace lynx3d;

FbDev* probe_smi_lynx3d_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    const Chip* c = chip_lookup(p.device, p.rev);
    const uintptr_t bar = abi::pci_bar_va(p, 0);
    if (!c || !bar || p.bar[0].map_size < c->reg_off + c->vga_off + 0x400) return nullptr;
    LxDev& d = g_lx;
    d = LxDev{};
    d.ring = &ring, d.chip = c, d.rev = p.rev, d.regs = bar + c->reg_off, d.base.name = "smi-lynx3d";
    d.vga = vga::mmio_io(d.regs + c->vga_off + vga::kLegacyBase);
    // linear mode and the DPR / VPR decode (SMI_EnableMmio), through the VGA ports where the window is still closed
    if (!regs_alive(d.vga)) {
#if defined(__i386__) || defined(__x86_64__)
        const vga::Io io = vga::port_io();
        if (io.ok()) io.sr_rmw(kSrLinear, 0xff, 0x11), io.sr_rmw(kSrDisable, static_cast<uint8_t>(~kSr21Regs), 0);
#endif
        if (!regs_alive(d.vga)) {
            usr::KlogLine(ring).s("[lynx3d] ").s(c->name).s(": registers not decoded");
            return nullptr;
        }
    }
    d.vga.sr_rmw(kSrDisable, static_cast<uint8_t>(~kSr21Regs), 0);
    const uint8_t sr71 = d.vga.sr(kSrMemSize);
    uint64_t vram = uint64_t{c->vram_mb[sr71 >> 6]} * (1u << 20) + c->vram_extra;
    if (vram > c->fb_max) vram = c->fb_max;
    if (p.bar[0].map_size < c->fb_off + vram) vram = p.bar[0].map_size > c->fb_off ? p.bar[0].map_size - c->fb_off : 0;
    if (vram < (1u << 20)) return nullptr;
    d.vram = static_cast<uint32_t>(vram);
    d.caps3d = default_caps3d(*c, p.rev, sr71);
    usr::KlogLine(ring).s("[lynx3d] ").s(c->name).s(" revision ").x(p.rev, 2).s(", ").u(d.vram >> 10).s(" KiB, Caps3D ").x(d.caps3d, 8);

    d.base.pixels = reinterpret_cast<volatile uint32_t*>(bar + c->fb_off);
    d.base.vram_bytes = d.vram - 2048; // the top 2 KiB hold the cursor and pop-up icon (vendor)
    d.base.hw_present = d.base.hw_2d_accel = d.base.hw_3d_accel = true;
    d.base.hw_status = hw_status;
    d.base.hw_flush = lx_flush, d.base.hw_wait_idle = lx_wait_idle;
    d.base.hw_set_mode = lx_hw_set_mode, d.base.hw_set_scanout = lx_hw_set_scanout;
    d.base.depths = kDepth8 | kDepth16 | kDepth24 | kDepth32;
    init_2d(d.base);
    init_pipe(d.base);
    if (!lx_display_init(&d)) return nullptr;
    return &d.base;
}

} // namespace fb
