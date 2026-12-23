// Sharp X68030 GVRAM 512x512 16-bpp GRBI5551 framebuffer driver with CRTC & Video Controller setup
// Ported from René Rebe's Linux x68kgfb.c and x68kfb.c drivers.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/acpi.h"
#include "abi/drm.h"
#include "abi/endian.h"
#include "abi/platform.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "drivers/fb_drv.h"

namespace fb {
namespace {

// Sharp X68030 GVRAM & display controller physical addresses (x68kgfb.c / x68kfb.c)
constexpr uint32_t kGfbSize          = 512u;
constexpr uint32_t kGfbPitch         = kGfbSize * 2u;
constexpr uint32_t kGfbBytes         = kGfbPitch * kGfbSize; // 512 KiB (0x80000)
constexpr uint32_t kGfbRefreshHz     = 55u;

constexpr uint32_t kCrtcPhys         = 0x00E80000u;
constexpr uint32_t kCrtcR20          = 20u;
constexpr uint32_t kCrtcR21          = 21u;
constexpr uint16_t kR20_512_64K      = 0x0315u; // 65536 colours, 31 kHz, 512x512

constexpr uint32_t kVcPhys           = 0x00E82000u;
constexpr uint32_t kVcGraphicPalOff  = 0x0000u; // 0x00E82000: 256 x 16-bit palette entries
constexpr uint32_t kVcModeOff        = 0x0400u; // 0x00E82400: graphics colour mode
constexpr uint32_t kVcLayersOff      = 0x0600u; // 0x00E82600: layers shown
constexpr uint16_t kVcMode64K        = 0x0003u;
constexpr uint16_t kVcLayersGfx      = 0x000Fu;

constexpr uint32_t kSysportPhys      = 0x00E8E000u;
constexpr uint32_t kSysportContrast  = 0x0001u;
constexpr uint32_t kContrastMax      = 15u;

// Horizontal timing of the 31 kHz 512 and 768 dot modes (vertical timing is shared)
constexpr uint16_t kTiming512[4] = {0x005Bu, 0x0009u, 0x0011u, 0x0051u};
constexpr uint16_t kTiming768[4] = {0x0089u, 0x000Eu, 0x001Cu, 0x007Cu};

struct X68kFbDev {
    FbDev base{};
    uintptr_t gvram = 0;
    uintptr_t crtc = 0;
    uintptr_t vc = 0;
    uintptr_t sysport = 0;
    uint16_t saved_r20 = 0;
    uint16_t saved_vc_mode = 0;
    uint16_t saved_vc_layers = 0;
    bool hw_inited = false;
    uint32_t last_hash = 0;
};

X68kFbDev g_x68k{};

inline X68kFbDev& x68k_of(FbDev* self) {
    return *reinterpret_cast<X68kFbDev*>(self);
}

bool key_eq(const char* key, size_t len, const char* literal) {
    const size_t n = __builtin_strlen(literal);
    return len == n && __builtin_memcmp(key, literal, n) == 0;
}

uintptr_t map_phys(abi::IoRing& ring, uint64_t phys, uint64_t size) {
    uint64_t va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&va), sizeof(va),
                               abi::kDevMapPhys, 112);
    q.aux[0] = phys;
    q.aux[1] = size;
    return (usr::ring_call(ring, q) == 0 && va != 0) ? static_cast<uintptr_t>(va) : 0;
}

uintptr_t alloc_shadow(abi::IoRing& ring, size_t bytes) {
    const size_t aligned = (bytes + 4095u) & ~size_t{4095u};
    uint64_t va = 0;
    abi::Sqe map = usr::make_sqe(abi::OpCode::kMap, 0, 0, static_cast<uint32_t>(aligned),
                                 abi::kProtRead | abi::kProtWrite | abi::kMapLazy, 110);
    map.aux[0] = reinterpret_cast<uintptr_t>(&va);
    return (usr::ring_call(ring, map) == 0 && va != 0) ? static_cast<uintptr_t>(va) : 0;
}

inline uint16_t rd_be16_mmio(uintptr_t addr) {
    return abi::be16_to_cpu(usr::mmio_r16(addr));
}

inline void wr_be16_mmio(uintptr_t addr, uint16_t val) {
    usr::mmio_w16(addr, abi::cpu_to_be16(val));
    usr::io_mb();
}

void write_crtc_timing(uintptr_t crtc, const uint16_t t[4]) {
    for (uint32_t i = 0; i < 4u; ++i) {
        wr_be16_mmio(crtc + 2u * i, t[i]);
    }
}

// In 65536-color mode the two bytes of a GVRAM pixel pass through halves of the palette:
// entry pair 2n, 2n+1 holding (2n << 8) | (2n + 1) passes both bytes unchanged.
void write_identity_palette(uintptr_t vc) {
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint16_t n = static_cast<uint16_t>(i & ~1u);
        wr_be16_mmio(vc + kVcGraphicPalOff + 2u * i, static_cast<uint16_t>((n << 8) | (n + 1u)));
    }
}

void x68k_hw_init(X68kFbDev& d) {
    if (!d.crtc || !d.vc) return;

    d.saved_r20 = rd_be16_mmio(d.crtc + 2u * kCrtcR20);
    d.saved_vc_mode = rd_be16_mmio(d.vc + kVcModeOff);
    d.saved_vc_layers = rd_be16_mmio(d.vc + kVcLayersOff);

    write_identity_palette(d.vc);
    write_crtc_timing(d.crtc, kTiming512);
    // Reset graphic page scroll registers (CRTC R12..R19) and plane access control (R21).
    for (uint32_t r = 12u; r <= 19u; ++r) {
        wr_be16_mmio(d.crtc + 2u * r, 0u);
    }
    wr_be16_mmio(d.crtc + 2u * kCrtcR21, 0u);
    wr_be16_mmio(d.crtc + 2u * kCrtcR20, kR20_512_64K);
    wr_be16_mmio(d.vc + kVcModeOff, kVcMode64K);
    wr_be16_mmio(d.vc + kVcLayersOff, static_cast<uint16_t>(d.saved_vc_layers | kVcLayersGfx));
    d.hw_inited = true;
}

uint32_t shadow_hash(const X68kFbDev& d) {
    const uint32_t* p = const_cast<const uint32_t*>(d.base.pixels);
    const size_t words = kGfbBytes / 4u;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < words; i += 4u) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

void x68k_flush(FbDev* self) {
    X68kFbDev& d = x68k_of(self);
    // Convert little-endian kXrgb1555 (0RRRRRGGGGGBBBBB) shadow pixels to
    // big-endian X68030 GRBI5551 (GGGGGRRRRRBBBBBI) GVRAM words.
    const auto* src = reinterpret_cast<const uint16_t*>(const_cast<const uint32_t*>(d.base.pixels));
    auto* dst = reinterpret_cast<volatile uint16_t*>(d.gvram);
    constexpr uint32_t kPixels = kGfbSize * kGfbSize;

    for (uint32_t i = 0; i < kPixels; ++i) {
        const uint16_t px = abi::le16_to_cpu(src[i]);
        const uint16_t grbi = static_cast<uint16_t>(
            ((px & 0x03E0u) << 6) | // G [9:5]   -> [15:11]
            ((px & 0x7C00u) >> 4) | // R [14:10] -> [10:6]
            ((px & 0x001Fu) << 1)); // B [4:0]   -> [5:1], I = 0
        dst[i] = abi::cpu_to_be16(grbi);
    }
    usr::io_mb();
    d.last_hash = shadow_hash(d);
}

void x68k_poll_display(FbDev* self, uint64_t /*now_us*/) {
    X68kFbDev& d = x68k_of(self);
    const uint32_t h = shadow_hash(d);
    if (h != d.last_hash) x68k_flush(self);
}

void x68k_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    abi::DrmModeInfo info{};
    info.width = self->width;
    info.height = self->height;
    info.refresh_hz = kGfbRefreshHz;
    info.flags = abi::kDrmModeFlagPreferred | abi::kDrmModeFlagCurrent;
    (void)out.push(info);
}

bool x68k_hw_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    X68kFbDev& d = x68k_of(self);
    if (d.sysport && key_eq(key, len, "contrast")) {
        const uint8_t c = static_cast<uint8_t>(value > kContrastMax ? kContrastMax : value);
        usr::mmio_w8(d.sysport + kSysportContrast, c);
        usr::io_mb();
        return true;
    }
    return false;
}

void x68k_stop(FbDev* self) {
    X68kFbDev& d = x68k_of(self);
    if (!d.hw_inited || !d.crtc || !d.vc) return;
    wr_be16_mmio(d.vc + kVcLayersOff, d.saved_vc_layers);
    wr_be16_mmio(d.vc + kVcModeOff, d.saved_vc_mode);
    wr_be16_mmio(d.crtc + 2u * kCrtcR20, d.saved_r20);
    write_crtc_timing(d.crtc, kTiming768);
    d.hw_inited = false;
}

} // namespace

FbDev* probe_x68k_fb(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformX68kFb || !dev.mmio_va || dev.mmio_size < kGfbBytes) return nullptr;

    const uintptr_t shadow = alloc_shadow(ring, kGfbBytes);
    if (!shadow) return nullptr;

    g_x68k = X68kFbDev{};
    g_x68k.gvram = static_cast<uintptr_t>(dev.mmio_va);
    g_x68k.crtc = map_phys(ring, kCrtcPhys, 0x1000u);
    g_x68k.vc = map_phys(ring, kVcPhys, 0x1000u);
    g_x68k.sysport = map_phys(ring, kSysportPhys, 0x1000u);

    x68k_hw_init(g_x68k);

    // Clear GVRAM before exposing the framebuffer.
    auto* gv = reinterpret_cast<volatile uint32_t*>(g_x68k.gvram);
    for (uint32_t i = 0; i < kGfbBytes / 4u; ++i) gv[i] = 0u;
    usr::io_mb();

    FbDev& b = g_x68k.base;
    b.name = "x68k-fb";
    b.hw_present = true;
    b.hw_info = "Sharp X68030 GVRAM 512x512 GRBI5551";
    b.width = kGfbSize;
    b.height = kGfbSize;
    b.pitch = kGfbPitch;
    (void)b.set_depth(15u);
    b.depths = kDepth15;
    b.pixels = reinterpret_cast<volatile uint32_t*>(shadow);
    b.fb_bytes = kGfbBytes;
    b.vram_bytes = kGfbBytes;
    b.hw_flush = x68k_flush;
    b.hw_poll_display = x68k_poll_display;
    b.hw_get_modes = x68k_get_modes;
    b.hw_set = x68k_hw_set;
    b.hw_stop = x68k_stop;
    g_x68k.last_hash = shadow_hash(g_x68k);

    usr::KlogLine(ring).s("x68k-fb: Sharp X68030 GVRAM 512x512x16 GRBI5551")
        .s(g_x68k.hw_inited ? " crtc=ok" : " crtc=unmapped");
    return &b;
}

} // namespace fb
