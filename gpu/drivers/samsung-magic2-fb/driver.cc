// Samsung MAGIC Station II frame buffer: 8 MB frame memory, 2048 x 1024 x 32 bpp with 1280 x 1024 shown
// Ported from René Rebe's Linux magicst2fb.c and the RAMDAC setup of arch/i860/kernel/setup.c.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/fb_drv.h"

namespace fb {
namespace {

constexpr uint32_t kWidth = 1280u;
constexpr uint32_t kHeight = 1024u;
constexpr uint32_t kStride = 8192u;

// TMS34020 I/O registers, two 16 bit registers in a 32 bit word. The firmware programs the timing
// and leaves the processor halted; only the display start is written here.
constexpr uint32_t kGspSize = 0x80u;
constexpr uint32_t kGspHstctl = 0x20u; // HSTCTLH in the low half, INTENB in the high one
constexpr uint32_t kGspDpyst = 0x40u;  // DPYSTL, DPYSTH: a bit address, one line is 0x10000
constexpr uint32_t kHstctlhHlt = 0x8000u;

// Bt459 type RAMDAC, one for each byte lane: a 32 bit write reaches all of them
constexpr uint32_t kDacSize = 0x40u;
constexpr uint32_t kDacAddrLo = 0x00u;
constexpr uint32_t kDacAddrHi = 0x10u;
constexpr uint32_t kDacPalette = 0x30u;

constexpr char kCompatFb[] = "samsung,magicst2-fb";
constexpr char kCompatDac[] = "brooktree,bt459";
constexpr char kCompatGsp[] = "ti,tms34020";

struct Magicst2Dev {
    FbDev base{};
    uintptr_t gsp = 0;
    uintptr_t dac = 0;
};

Magicst2Dev g_ms2{};

void write_identity_palette(uintptr_t dac) {
    usr::mmio_w32(dac + kDacAddrLo, 0u);
    usr::mmio_w32(dac + kDacAddrHi, 0u);
    for (uint32_t i = 0; i < 256u; ++i) {
        for (uint32_t c = 0; c < 3u; ++c) usr::mmio_w32(dac + kDacPalette, i * 0x01010101u);
    }
    usr::io_mb();
}

} // namespace

FbDev* probe_samsung_magic2_fb(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformMagicst2Fb || !usr::dt_compat_is(dev, kCompatFb) || !dev.mmio_va) return nullptr;
    if (dev.mmio_size < kStride * kHeight) return nullptr;

    g_ms2 = Magicst2Dev{};
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& part) {
        if (usr::dt_compat_is(part, kCompatDac) && part.mmio_size >= kDacSize) g_ms2.dac = static_cast<uintptr_t>(part.mmio_va);
        else if (usr::dt_compat_is(part, kCompatGsp) && part.mmio_size >= kGspSize) g_ms2.gsp = static_cast<uintptr_t>(part.mmio_va);
        return true;
    }, abi::kPlatformMagicst2Fb);
    if (!g_ms2.dac || !g_ms2.gsp) return nullptr;

    usr::mmio_w32(g_ms2.gsp + kGspHstctl, kHstctlhHlt);
    usr::mmio_w32(g_ms2.gsp + kGspDpyst, 0u);
    usr::io_mb();
    write_identity_palette(g_ms2.dac);

    FbDev& b = g_ms2.base;
    b.name = "samsung-magic2-fb";
    b.hw_present = true;
    b.hw_info = "Samsung MAGIC Station II 1280x1024 XBGR8888";
    b.width = kWidth;
    b.height = kHeight;
    b.pitch = kStride;
    // Byte 0 of a pixel is red, 1 green, 2 blue (x8b8g8r8 of magicst2fb.c)
    (void)b.set_format(abi::Fmt2d::kXbgr8888);
    b.depths = kDepth32;
    b.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(dev.mmio_va));
    b.fb_bytes = static_cast<size_t>(kStride) * kHeight;
    b.vram_bytes = dev.mmio_size;

    usr::KlogLine(ring).s("samsung-magic2-fb: 1280x1024x32 pitch=").u(kStride).s(" vram=").u(dev.mmio_size >> 10).s(" KiB");
    return &b;
}

} // namespace fb
