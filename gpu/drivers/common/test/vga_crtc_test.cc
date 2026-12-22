// Host test of the VGA CRTC values: DMT modes against what xf86 vgaHWInit computes before its KGA fix
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// g++ -O2 -std=c++20 -Wall -Wextra -Igpu -Iinclude -Iuser gpu/drivers/common/test/vga_crtc_test.cc gpu/drivers/common/mode.cc -o objs/vga_crtc_test
#include "drivers/common/vga_crtc.h"
#include <cstdio>
#include <cstdlib>

namespace usr { // the allocator of mode.cc
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace {

int g_fail;

void expect(const char* name, uint32_t w, uint32_t h, uint32_t hz, uint32_t clock, const uint8_t (&want)[25], uint8_t misc) {
    fb::modes::ModeTiming m;
    if (!fb::modes::mode_dmt(w, h, hz, false, m) || m.clock != clock) {
        printf("FAIL %s: no DMT mode of %u kHz\n", name, clock);
        ++g_fail;
        return;
    }
    fb::vga::Crtc c;
    const bool ok = fb::vga::crtc_from_mode(m, 0x50, c);
    for (int i = 0; i < 25; ++i)
        if (!ok || c.r[i] != want[i]) {
            printf("FAIL %s: CR%02X %02x, want %02x\n", name, i, ok ? c.r[i] : 0, want[i]);
            ++g_fail;
        }
    if (c.misc != misc) printf("FAIL %s: misc %02x, want %02x\n", name, c.misc, misc), ++g_fail;
}

} // namespace

int main() {
    // vgaHWInit: 800 656 752 800 / 480 490 492 525, -hsync -vsync
    static constexpr uint8_t k640[25] = {0x5f, 0x4f, 0x4f, 0x83, 0x52, 0x9e, 0x0b, 0x3e, 0, 0x40, 0, 0, 0, 0, 0, 0,
                                         0xea, 0x2c, 0xdf, 0x50, 0, 0xdf, 0x0c, 0xc3, 0xff};
    // 1024 1048 1184 1344 / 768 771 777 806, -hsync -vsync
    static constexpr uint8_t k1024[25] = {0xa3, 0x7f, 0x7f, 0x87, 0x83, 0x94, 0x24, 0xf5, 0, 0x60, 0, 0, 0, 0, 0, 0,
                                          0x03, 0x29, 0xff, 0x50, 0, 0xff, 0x25, 0xc3, 0xff};
    expect("640x480@60", 640, 480, 60, 25175, k640, 0xe3);
    expect("1024x768@60", 1024, 768, 60, 65000, k1024, 0xe3);
    fb::modes::ModeTiming wide;
    fb::vga::Crtc c;
    if (!fb::modes::mode_dmt(1920, 1200, 60, true, wide) || !fb::vga::crtc_from_mode(wide, 0, c) || c.htotal != (2080 >> 3) - 5u ||
        c.vtotal != 1235u - 2u || c.r[0x00] != ((c.htotal) & 0xff) || (c.r[0x07] & 0x21) != ((c.vtotal >> 8 & 1) | (c.vtotal >> 9 & 1) << 5)) {
        printf("FAIL 1920x1200@60 reduced blanking: wide fields\n");
        ++g_fail;
    }
    printf("VGA CRTC TEST %s\n", g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
