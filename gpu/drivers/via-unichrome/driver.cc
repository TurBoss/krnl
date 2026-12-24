// via-unichrome: probe, engine control and the MMIO command path (mesa-remeber DRM via_drv.c and via_ring.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-unichrome/unichrome_internal.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "common/read_all.h"

namespace fb::unichrome {

UniDev g_uc{};

// PCI IDs and flags of the DRM driver; the PLL encoding of viafb per chip family
const ChipInfo* chip_info(uint16_t device) {
    using F = via::PllFamily;
    static constexpr ChipInfo kChips[] = {
        {0x3122, Chip::kCle266, F::kCle266, false, true, "via-unichrome-cle266"},
        {0x3022, Chip::kCle266, F::kCle266, false, true, "via-unichrome-cle266"},
        {0x7205, Chip::kKm400, F::kCle266, false, true, "via-unichrome-km400"},
        {0x3108, Chip::kK8m800, F::kK800, false, true, "via-unichrome-k8m800"},
        {0x3118, Chip::kPm800, F::kK800, false, true, "via-unichrome-pm800"},
        {0x3344, Chip::kCn700, F::kK800, false, true, "via-unichrome-cn700"},
        {0x3157, Chip::kCx700, F::kCx700, true, true, "via-unichrome-cx700"},
        {0x3343, Chip::kP4m890, F::kCx700, true, false, "via-unichrome-p4m890"},
    };
    for (const ChipInfo& c : kChips)
        if (c.id == device) return &c;
    return nullptr;
}

// Function 3 of the north bridge holds the size carved from system memory, bits 6:4 (via_probe_vram)
size_t vram_size_of(uint8_t reg, bool units_4m) {
    const uint32_t v = reg >> 4 & 7u;
    return v ? size_t{units_4m ? 4u << 20 : 1u << 20} << v : 0;
}

namespace {

bool read_vram_size(abi::IoRing& ring, const ChipInfo& info, size_t& out) {
    struct F3 {
        uint16_t device;
        uint8_t reg;
    };
    static constexpr F3 kF3[] = {{0x3123, 0xe1}, {0x3205, 0xe1}, {0x3259, 0xa1}, {0x3208, 0xa1}, {0x3324, 0xa1}, {0x3204, 0xa1}, {0x3327, 0xa1}};
    usr::Vec<char> list;
    if (!usr::read_all(ring, "/dev/pci", list) || !list.push('\0')) return false;
    bool found = false;
    usr::for_each_pci_row(list.data(), [&](const usr::PciRow& r) {
        if (r.vendor != 0x1106) return true;
        for (const F3& f : kF3) {
            uint8_t v = 0;
            if (f.device == r.device && usr::pci_cfg_read8(ring, r.bdf, f.reg, &v)) {
                out = vram_size_of(v, info.vram_4m), found = true;
                return false;
            }
        }
        return true;
    });
    return found;
}

// Revision as the X driver reads it: config 0xf6 of the host bridge 0:0.0
uint8_t read_rev(abi::IoRing& ring, uint8_t fallback) {
    uint8_t v = 0;
    return usr::pci_cfg_read8(ring, abi::pci_encode_bdf(0, 0, 0), 0xf6, &v) ? v : fallback;
}

} // namespace

// --- Engine ---

bool engine_idle(const UniDev* d) {
    const uint32_t s = r32(d->mmio, kRegStatus);
    if (s & (kStatCmdBusy | kStat2dBusy | kStat3dBusy)) return false;
    return !d->info->vq_status || (s & kStatVqEmpty);
}

// The engine has no documented reset (DRM via_engine_recover): a lockup is reported, the engine is lost unless it
// idles on its own
void engine_reset(UniDev* d) {
    if (d->ring) usr::KlogLine(*d->ring).s("[unichrome] engine lockup, STATUS ").x(r32(d->mmio, kRegStatus));
    const uint32_t hung = static_cast<uint32_t>(d->done) + 1u;
    ++d->resets;
    const bool ok = engine_idle(d);
    d->done = d->seq, d->last_2d = false, d->paratype = ~0u, d->ctx_valid = false;
    if (ok) engine_init(d);
    if (d->ring) usr::KlogLine(*d->ring).s(ok ? "[unichrome] the engine idles again" : "[unichrome] no more GPU work");
    if (d->base.gpu_reset) d->base.gpu_reset(&d->base, {ok, true, 0u, hung, static_cast<uint32_t>(d->seq)});
    if (!ok) d->base.hw_lost = true;
}

bool wait_idle(UniDev* d) {
    if (d->base.hw_lost) return false;
    for (uint32_t i = 0; i < 64u; ++i)
        if (engine_idle(d)) return d->done = d->seq, true;
    if (!d->ring) {
        for (uint32_t i = 0; i < kBlindPolls; ++i)
            if (engine_idle(d)) return d->done = d->seq, true;
        return engine_reset(d), false;
    }
    const uint64_t start = usr::clock_us(*d->ring);
    for (;;) {
        for (uint32_t i = 0; i < 256u; ++i)
            if (engine_idle(d)) return d->done = d->seq, true;
        const uint64_t t = usr::clock_us(*d->ring) - start;
        if (t > kStallUs) return engine_reset(d), false;
        if (t > kSpinUs) usr::sleep_ms(*d->ring, 1u);
    }
}

// The virtual queue off, 3D attributes and arbitration to their defaults (DRM via_disable_vq, via_engine_init)
void engine_init(UniDev* d) {
    const uintptr_t m = d->mmio;
    auto set = [m](uint32_t paratype) { w32(m, kRegTranset, paratype); };
    auto put = [m](uint32_t v) { w32(m, kRegTranspace, v); };
    set(0x00fe0000);
    static constexpr uint32_t kVqOff[] = {0x00000004u, 0x40008c0fu, 0x44000000u, 0x45080c04u, 0x46800408u};
    for (const uint32_t v : kVqOff) put(v);
    set(0x00010000);
    for (uint32_t i = 0; i <= 0x7d; ++i) put(i << 24);
    set(0x00020000);
    for (uint32_t i = 0; i <= 0x94; ++i) put(i << 24);
    put(0x82400000);
    set(0x01020000);
    for (uint32_t i = 0; i <= 0x94; ++i) put(i << 24);
    put(0x82400000);
    set(0xfe020000);
    for (uint32_t i = 0; i <= 0x03; ++i) put(i << 24);
    set(0x00030000);
    for (uint32_t i = 0; i <= 0xff; ++i) put(0);
    set(0x00100000);
    static constexpr uint32_t kSection10[] = {0x00333004u, 0x10000002u, 0x60000000u, 0x61000000u, 0x62000000u, 0x63000000u, 0x64000000u};
    for (const uint32_t v : kSection10) put(v);
    set(0x00fe0000);
    const bool cle266_c = d->info->chip == Chip::kCle266 && d->rev >= 3;
    put(cle266_c ? 0x40008c0fu : 0x4000800fu);
    static constexpr uint32_t kFeArb[] = {0x44000000u, 0x45080c04u, 0x46800408u, 0x50000000u, 0x51000000u, 0x52000000u, 0x53000000u};
    for (const uint32_t v : kFeArb) put(v);
    set(0x00fe0000);
    static constexpr uint32_t kFeRegs[] = {0x08000001u, 0x0a000183u, 0x0b00019fu, 0x0c00018bu, 0x0d00019bu, 0x0e000000u, 0x0f000000u, 0x10000000u, 0x11000000u,
                             0x20000000u};
    for (const uint32_t v : kFeRegs)
        put(v);
    d->paratype = ~0u, d->last_2d = false, d->ctx_valid = false;
}

// --- Commands ---

// A 2D operation: its registers once the engine and the queue are idle
void begin_2d(UniDev* d) {
    (void)wait_idle(d);
    d->paratype = ~0u;
}

void reg_2d(UniDev* d, uint32_t reg, uint32_t v) {
    w32(d->mmio, reg, v);
    d->last_2d = true;
}

void end_2d(UniDev* d) {
    ++d->seq, ++d->ops2d;
    uc_mb();
}

// A section of 3D attributes; 3D commands do not wait for a preceding 2D operation
void h2(UniDev* d, uint32_t paratype) {
    if (d->last_2d) (void)wait_idle(d);
    d->last_2d = false;
    w32(d->mmio, kRegTranset, paratype);
    d->paratype = paratype, d->burst = 0;
    ++d->sections;
    if (d->seq == d->done) ++d->seq;
}

// Bursts cycle through the 64 bytes of the transmission space
void data(UniDev* d, uint32_t v) {
    w32(d->mmio, kRegTranspace + (d->burst & 63u), v);
    d->burst += 4;
}

// --- Hooks of the engine ---

void hw_wait_idle(FbDev* self) { (void)wait_idle(dev_of(self)); }

void hw_flush(FbDev*) { uc_mb(); }

// Tokens count the work sent; MMIO commands retire when the engine idles
uint64_t hw_fence(FbDev* self) { return dev_of(self)->seq; }

bool hw_fence_passed(FbDev* self, uint64_t token) {
    UniDev* d = dev_of(self);
    if (token <= d->done) return true;
    if (d->base.hw_lost || !engine_idle(d)) return false;
    d->done = d->seq;
    return true;
}

void hw_stop(FbDev* self) {
    UniDev* d = dev_of(self);
    if (!d->base.hw_lost) (void)wait_idle(d);
    if (d->cursor_ready) (void)hw_cursor_move(self, 0, 0, false);
}

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const UniDev* d = dev_of(self);
    auto put = [&](const char* s) {
        while (*s) (void)out.push(*s++);
    };
    auto num = [&](uint64_t v) {
        char b[24];
        uint32_t n = 0;
        do b[n++] = static_cast<char>('0' + v % 10u), v /= 10u;
        while (v);
        while (n) (void)out.push(b[--n]);
    };
    put(" commands=mmio 2d="), num(d->ops2d);
    put(" sections="), num(d->sections);
    put(" lockups="), num(d->resets);
    put(" rev="), num(d->rev);
}

void init_hooks(UniDev& d) {
    FbDev& b = d.base;
    b.hw_present = b.hw_2d_accel = b.hw_3d_accel = b.hw_cursor = true;
    b.depths = kDepth8 | kDepth15 | kDepth16 | kDepth32;
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
    b.hw_set_mode = hw_set_mode, b.hw_set_scanout = hw_set_scanout;
    b.hw_wait_idle = hw_wait_idle, b.hw_flush = hw_flush, b.hw_stop = hw_stop;
    b.hw_fence = hw_fence, b.hw_fence_passed = hw_fence_passed, b.hw_status = hw_status;
    b.hw_cursor_set = hw_cursor_set, b.hw_cursor_move = hw_cursor_move;
    init_pipe(b);
}

} // namespace fb::unichrome

namespace fb {
using namespace unichrome;

FbDev* probe_via_unichrome_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const ChipInfo* info = chip_info(pinfo.device);
    const uintptr_t fb = abi::pci_bar_va(pinfo, 0), mmio = abi::pci_bar_va(pinfo, 1);
    if (!info || !fb || !mmio || pinfo.bar[1].map_size < kMmioMin) return nullptr;
    UniDev& d = g_uc;
    d = UniDev{};
    d.ring = &ring, d.mmio = mmio, d.device_id = pinfo.device, d.info = info, d.base.name = info->name;
    d.rev = read_rev(ring, pinfo.rev);
    size_t vram = 0;
    // a wrong size would let the engine write system memory past the carved part
    if (!read_vram_size(ring, *info, vram)) {
        usr::KlogLine(ring).s("[unichrome] ").s(info->name).s(": no memory size in the north bridge, no driver");
        return nullptr;
    }
    if (vram > pinfo.bar[0].map_size) vram = pinfo.bar[0].map_size;
    if (vram < (8u << 20)) return nullptr;
    // MMIO access to the VGA registers (openchrome viaMMIOEnable), then the extended registers unlocked
    const vga::Io port = vga::port_io();
    if (!port.ok() && !g_probe_scope.console) {
        usr::KlogLine(ring).s("[unichrome] ").s(info->name).s(": MMIO VGA registers need the legacy ports, not on another card than the console one");
        return nullptr;
    }
    if (port.ok()) port.sr_rmw(0x1a, info->chip == Chip::kCx700 ? 0xf7 : 0x97, info->chip == Chip::kCx700 ? 0x08 : 0x68);
    d.vga = vga::mmio_io(mmio + kVgaBase + vga::kLegacyBase);
    d.vga.sr_rmw(0x10, 0xfe, 0x01);
    d.mem_clk = d.vga.cr(0x3d) >> 4;
    d.reserved = static_cast<uint32_t>(vram - kReservedBytes);
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(fb);
    d.base.vram_bytes = d.reserved;
    usr::KlogLine(ring).s("[unichrome] ").s(info->name).s(" [1106:").x(pinfo.device).s("] rev ").x(d.rev).s(", video memory ")
        .u(static_cast<uint32_t>(vram >> 10)).s(" KiB, memory clock ").u(d.mem_clk);

    engine_init(&d);
    init_hooks(d);
    if (read_edid(&d)) d.base.edid_data = d.edid.data(), d.base.edid_len = d.edid.size();
    if (adopt_boot_mode(&d)) return &d.base;
    uint32_t w = 1024, h = 768;
    modes::ModeTiming t;
    if (d.edid_info.valid && modes::mode_preferred(d.edid_info, kMaxDotClockKhz, t)) w = t.hdisplay, h = t.vdisplay;
    for (;;) {
        static constexpr uint32_t kFirstDepths[2] = {32, 16};
        for (const uint32_t depth : kFirstDepths) {
            const uint64_t frame = uint64_t{(w + 7u) & ~7u} * h;
            if (frame * (2u * depth / 8u + 2u) <= d.base.vram_bytes && hw_set_mode(&d.base, w, h, depth)) return &d.base;
        }
        if (w <= 640u) break;
        w = w > 1024u ? 1024u : w > 800u ? 800u : 640u, h = w * 3u / 4u;
    }
    if (!hw_set_mode(&d.base, 640, 480, 16)) return nullptr;
    return &d.base;
}

} // namespace fb
