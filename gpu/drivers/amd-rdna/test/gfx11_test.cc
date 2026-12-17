// Host test for the GFX11 post-autoload setup against the Navi 33 map.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "host_alloc.h"
#include "drivers/amd-rdna/rdna_device.h"
#include "drivers/amd-rdna/rdna_gfx11.h"
#include <assert.h>
#include <cstdio>

namespace fb::rdna {
namespace {
uint32_t mmio[0x10000];
alignas(4096) uint32_t vram[16384];
} // namespace

void Device::delay(uint32_t) const {}
bool Device::wait(uint32_t, uint32_t, uint32_t, uint32_t) const { return true; }
} // namespace fb::rdna

int main() {
    using namespace fb::rdna;
    Device d{};
    d.isa = Isa::kGfx11;
    d.mmio = reinterpret_cast<uintptr_t>(mmio);
    d.vram = reinterpret_cast<uintptr_t>(vram);
    d.bytes = sizeof(vram);
    d.floor = 4096;
    d.mc = 0x8000000000ull;
    d.physical = 0x40000000ull;
    d.regs = gc11_regs(0x1260, 0xa000, 0x14, 0xd20, 0x10400, 0x16000);
    const Regs& r = d.regs;
    d.write(r.fb_base, 0x8000);
    d.write(r.fb_top, 0x81ff);
    d.write(r.me_cntl, r.me_halt);
    d.write(r.mec_cntl, r.mec_halted);
    d.write(r.gc + 0x167f, 0x501);
    d.write(r.gc + 0x15bc, 0x80602);

    assert(gfx11_init(d, true) && "fresh load needs the RS64 start addresses");
    d.cp_starts = {{0x3000, 0x70000}, {0x3000, 0x70000}, {0x3000, 0x70000}};
    d.write(r.context0, 1);
    assert(gfx11_init(d, true));
    d.write(r.context0, 0);
    d.write(r.fb_base, 0x8001);
    assert(gfx11_init(d, true));
    d.write(r.fb_base, 0x8000);

    const uint32_t bytes = d.bytes;
    assert(!gfx11_init(d, true) && d.bytes == bytes - 4096);
    // Program counters in dwords: 0x70000'00003000 bytes.
    assert(d.read(r.gc + 0x1e44) == 0xc00 && d.read(r.gc + 0x1e59) == 0x1c000);
    assert(d.read(r.gc + 0x1e45) == 0xc00 && d.read(r.gc + 0x1e79) == 0x1c000);
    assert(d.read(r.gc1 + 0x2900) == 0xc00 && d.read(r.gc1 + 0x2938) == 0x1c000);
    assert(d.read(r.grbm_gfx_cntl) == 0);
    assert(d.read(r.me_cntl) == r.me_halt && d.read(r.mec_cntl) == r.mec_halted);
    // Same system aperture as the MMHUB on hardware, AGP disabled.
    assert(d.read(r.sys_low) == 0x200000 && d.read(r.sys_high) == 0x207fff);
    assert(d.read(r.gc + 0x167b) == 0xffffff && d.read(r.gc + 0x167a) == 0);
    const uint64_t page = (d.physical + d.bytes) >> 12;
    assert(d.read(r.gc + 0x15a8) == static_cast<uint32_t>(page) && d.read(r.gc + 0x15a9) == 0);
    assert(d.read(r.gc + 0x167f) == 0x1859);
    assert(d.read(r.gc + 0x15bc) == 0x80e01 && (d.read(r.gc + 0x15bd) & 3u) == 3u);
    assert(d.read(r.gc1 + 0x19a2) == 1u << 29 && d.read(r.gc + 0xda0) == 0xff && d.read(r.gc1 + 0x4c80) == 3);
    // The last indirect write is S2A_DOORBELL_ENTRY_3_CTRL in NBIO segment 3.
    assert(d.read(0x14) == (0x10400u + 0x4f7643u) * 4u && d.read(0x15) == 0x3000000d);

    // A restarted server keeps the running program counters.
    d.write(r.gc1 + 0x2900, 0x1234);
    assert(!gfx11_init(d, false) && d.read(r.gc1 + 0x2900) == 0x1234);
    std::puts("RDNA GFX11 init tests passed");
}
