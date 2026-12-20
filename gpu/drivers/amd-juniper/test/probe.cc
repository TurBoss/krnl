// Host test for the firmware scanout probe.
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/fb_drv.h"
#include "drivers/amd-rdna/test/host_alloc.h"
#include <assert.h>
#include <string.h>

int main() {
    static abi::IoRing ring{};
    uint32_t pixels[16]{};
    abi::PciDevInfo p{};
    p.vendor = abi::kPciVendAti;
    p.device = 0x68ba;
    p.cls = abi::kPciClassDisplay;
    p.bar[0].size = 4096;
    p.bar[0].map_size = sizeof(pixels);
    p.bar[0].va = reinterpret_cast<uintptr_t>(pixels);
    p.bar[0].flags = abi::kPciBarMapped;
    p.fb_boot_off = 16;
    p.fb_boot_width = 5;
    p.fb_boot_height = 2;
    p.fb_boot_pitch = 24;
    p.fb_boot_bpp = 32;

    auto probe = [](const abi::PciDevInfo& info) { return fb::probe_amd_juniper_pci(ring, info); };
    auto* d = probe(p);
    assert(d && !strcmp(d->name, abi::pci_device_name(p.vendor, p.device, p.cls, p.sub)));
    assert(d->pixels == pixels + 4 && d->fb_bytes == 48 && d->width == 5 && d->height == 2 && d->pitch == 24);
    assert(!d->hw_set_mode && !d->hw_fill_rect && !d->hw_set_scanout);

    // i5-2500K VGA boot: VBE starts at BAR0, with a 4 KiB stride.
    auto vga = p;
    vga.bar[0].addr = 0xe0000000u;
    vga.bar[0].size = 256u << 20;
    vga.bar[0].map_size = 3u << 20;
    vga.fb_boot_off = 0;
    vga.fb_boot_width = 1024;
    vga.fb_boot_height = 768;
    vga.fb_boot_pitch = 4096;
    d = probe(vga);
    assert(d && d->pixels == pixels && d->fb_bytes == (3u << 20));
    assert(d->width == 1024 && d->height == 768 && d->pitch == 4096);

    assert(!d->hw_status);
    static uint32_t regs[0x20000 / 4]{};
    vga.bar[2].size = sizeof(regs);
    vga.bar[2].map_size = 0x763;
    vga.bar[2].va = reinterpret_cast<uintptr_t>(regs);
    vga.bar[2].flags = abi::kPciBarMapped;
    assert(!probe(vga)->hw_status);
    vga.bar[2].map_size = sizeof(regs);
    regs[0x72c / 4] = abi::cpu_to_le32(0x1f6u << 5); // -10 degrees
    regs[0x760 / 4] = abi::cpu_to_le32(101);
    regs[0x63c / 4] = abi::cpu_to_le32(1);
    regs[0x644 / 4] = abi::cpu_to_le32(128);
    regs[0x648 / 4] = abi::cpu_to_le32(32);
    regs[0x600 / 4] = abi::cpu_to_le32(2u << 20);
    regs[0x604 / 4] = abi::cpu_to_le32(2);
    regs[0x608 / 4] = abi::cpu_to_le32(60u << 14);
    regs[0x6058 / 4] = abi::cpu_to_le32(2);
    regs[0x6060 / 4] = abi::cpu_to_le32(1u << 28);
    d = probe(vga);
    gpu::Vec<char> status;
    d->hw_status(d, status);
    assert(status.push(0));
    assert(strstr(status.data(), " gpu_temp=40 dpm=1 sclk_pm=1 mclk_pm=0 gfx_gate_en=1 sclk_mul_x1000=30000"));
    assert(strstr(status.data(), " hpd_en=32 hpd_sense=32"));

    // The active CRTC can be beyond the gap between DCE heads 1 and 2.
    constexpr unsigned head = 0x9800;
    regs[0x2024 / 4] = abi::cpu_to_le32(0x100);
    auto reg = [](unsigned off, uint32_t value) { regs[(head + off) / 4] = abi::cpu_to_le32(value); };
    reg(0x6e70, 1);
    reg(0x6e98, 123);
    reg(0x6800, 1);
    reg(0x6804, 2);
    reg(0x681c, 1);
    reg(0x6810, 0x34d000);
    reg(0x6818, 1024);
    vga.fb_boot_off = 0x34d000;
    vga.bar[0].map_size += vga.fb_boot_off;
    vga.bar[2].map_size = head + 0x6e9b;
    auto check = [&](const char* expected) {
        auto* dev = probe(vga);
        gpu::Vec<char> line;
        dev->hw_status(dev, line);
        assert(line.push(0));
        if (expected) assert(strstr(line.data(), expected));
        else assert(!strstr(line.data(), " scanout="));
    };
    check(nullptr);
    vga.bar[2].map_size = sizeof(regs);
    check(" crtc=2 frames=123 scanout=0:4096 ");
    reg(0x6810, 0x34e000);
    check(" scanout=4096:4096 ");
    reg(0x6804, 2 | (2 << 20));
    check(" scanout=unknown ");
    reg(0x6e74, 0x100);
    check(nullptr);

    auto bad = p;
    bad.bar[0].map_size--;
    assert(!probe(bad));
    bad = p;
    bad.fb_boot_off = ~0ull;
    assert(!probe(bad));
    bad = p;
    bad.fb_boot_bar = 2;
    assert(!probe(bad));
    bad = p;
    bad.fb_boot_pitch = 16;
    assert(!probe(bad));
    bad = p;
    bad.fb_boot_height = 0x40000001u;
    assert(!probe(bad));
    bad = p;
    bad.fb_boot_bpp = 16;
    assert(!probe(bad));
    bad = p;
    bad.device = 0x68b8;
    assert(!probe(bad));
    bad = p;
    bad.bar[0].va = UINTPTR_MAX - 31;
    assert(!probe(bad));
}
