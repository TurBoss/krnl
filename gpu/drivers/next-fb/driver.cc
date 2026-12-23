// NeXT Computer / NeXTcube / NeXTstation (2-bpp mono, 16-bpp RGBX4444 color) and NeXTdimension (32-bpp) framebuffer driver
// Ported from René Rebe's Linux nextfb.c and nextdimfb.c drivers.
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

// Common NeXT MegaPixel display geometry
constexpr uint32_t kNextWidth  = 1120u;
constexpr uint32_t kNextHeight = 832u;
constexpr uint32_t kNextRefreshHz = 68u;
// Non-Turbo models keep 32 hidden pixels at the end of each scanline
constexpr uint32_t kNextNonTurboStridePx = kNextWidth + 32u;

// NeXT I/O & system register physical addresses (arch/m68k/include/asm/next.h)
constexpr uint32_t kNextIoPhys     = 0x02000000u;
constexpr uint32_t kNextBmapOffset = 0x00100000u;
constexpr uint32_t kNextRegScr1    = 0x0000C000u;
constexpr uint32_t kNextRegTmcScr1 = 0x00200000u;

// Display control / brightness / unblank registers (nextfb.c)
constexpr uint32_t kNextBrightness     = 0x00010000u;
constexpr uint8_t  kBrightnessUnblank  = 0x40u;
constexpr uint8_t  kBrightnessMask     = 0x3Fu;
constexpr uint8_t  kBrightnessDefault  = 0x3Du;

constexpr uint32_t kNextC16Cmd         = 0x00018180u;
constexpr uint8_t  kNextC16CmdUnblank  = 0x04u;

constexpr uint32_t kNextTmcVideo       = 0x00200080u;
constexpr uint8_t  kTmcVideoUnblank    = 0x04u;

// NeXT machine IDs from SCR1 >> 12 (bootinfo-next.h)
constexpr uint32_t kMachCube030    = 0u;
constexpr uint32_t kMachColor      = 3u;
constexpr uint32_t kMachTurbo      = 4u;
constexpr uint32_t kMachTurboColor = 5u;
constexpr uint32_t kMachCubeTurbo  = 8u;

// NeXTdimension board registers (nextdimfb.c)
constexpr uint32_t kNdVramSize       = 0x00400000u;
constexpr uint32_t kNdMcOff          = 0x0F800000u;
constexpr uint32_t kNdMcSize         = 0x00004000u;
constexpr uint32_t kNdMcCsr0         = 0x0000u;
constexpr uint32_t kNdMcVram         = 0x2000u;
constexpr uint32_t kNdMcVramEnable   = 0x00000001u;
constexpr uint32_t kNdCsr0Imask      = 0x00000004u;

constexpr uint32_t kNdDacOff         = 0x0F200000u;
constexpr uint32_t kNdDacSize        = 0x00001000u;
constexpr uint32_t kNdDacAddrLow     = 0x0u;
constexpr uint32_t kNdDacAddrHigh    = 0x4u;
constexpr uint32_t kNdDacReg         = 0x8u;
constexpr uint32_t kNdDacPalette     = 0xCu;
constexpr uint16_t kNdDacWtt         = 0x300u;
constexpr uint32_t kNdDacWttEntries  = 16u;
constexpr uint32_t kNdDacPalEntries  = 512u;
constexpr uint16_t kNdDacCursor      = 0x20Cu;
constexpr uint32_t kNdDacCurEntries  = 4u;

constexpr uint32_t kNdLineBytes      = kNextNonTurboStridePx * 4u;

struct NdDacInitReg {
    uint16_t reg;
    uint8_t  val;
};

constexpr NdDacInitReg kNdDacRegs[] = {
    {0x201u, 0x40u}, {0x202u, 0x00u}, {0x203u, 0x80u},
    {0x205u, 0xFFu}, {0x206u, 0xFFu}, {0x207u, 0xFFu}, {0x208u, 0xFFu},
    {0x209u, 0x00u}, {0x20Au, 0x00u}, {0x20Bu, 0x00u}, {0x20Cu, 0x00u},
    {0x20Du, 0x90u},
};

enum class NextKind : uint8_t {
    kMono2,      // 1120x832 2-bpp inverted grayscale VRAM (shadowed as 8-bpp kRgb332)
    kColor16,    // 1120x832 16-bpp RGBX4444 VRAM (shadowed as 15-bpp kXrgb1555)
    kDimension,  // 1120x832 32-bpp RGBX8888 VRAM (direct kXbgr8888, bytes R,G,B,X)
};

struct NextFbDev {
    FbDev base{};
    NextKind kind = NextKind::kMono2;
    bool turbo = false;
    bool blanked = false;
    uint8_t brightness = kBrightnessDefault;
    uint32_t hw_pitch = 0; // bytes per scanline in real hardware VRAM
    uintptr_t vram_va = 0; // mapped hardware VRAM
    uintptr_t ctrl_va = 0; // brightness / C16_CMD / TMC_VIDEO register
    uintptr_t nd_mc = 0;   // NeXTdimension memory controller
    uintptr_t nd_dac = 0;  // NeXTdimension Bt463 RAMDAC
    bool nd_dac_ready = false;
    uint32_t last_hash = 0;
    uint8_t mono_lut[256]{}; // kRgb332 -> 2-bit inverted grayscale (0=white, 3=black)
};

NextFbDev g_next{};

inline NextFbDev& next_of(FbDev* self) {
    return *reinterpret_cast<NextFbDev*>(self);
}

bool str_contains(const char* s, const char* needle) {
    if (!s || !needle || !*needle) return false;
    for (; *s; ++s) {
        const char* a = s;
        const char* b = needle;
        while (*a && *b && *a == *b) {
            ++a;
            ++b;
        }
        if (!*b) return true;
    }
    return false;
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

bool query_boot_fb(abi::IoRing& ring, abi::FbBootInfo& out) {
    out = abi::FbBootInfo{};
    auto request = [&](uint32_t len) {
        return usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                                  reinterpret_cast<uintptr_t>(&out), len, 6, 111));
    };
    int32_t rc = request(sizeof(out));
    if (rc == abi::kErrInval) rc = request(offsetof(abi::FbBootInfo, scanout_dma));
    if (rc == abi::kErrInval) rc = request(offsetof(abi::FbBootInfo, fb_dma));
    return rc == 0 && out.present != 0;
}

inline uint32_t rd_be32_mmio(uintptr_t addr) {
    return abi::be32_to_cpu(usr::mmio_r32(addr));
}

inline void wr_be32_mmio(uintptr_t addr, uint32_t val) {
    usr::mmio_w32(addr, abi::cpu_to_be32(val));
    usr::io_mb();
}

// =========================================================================
// NeXTdimension Bt463 RAMDAC & MC helpers (from nextdimfb.c)
// =========================================================================

void nd_dac_write(uintptr_t dac, uint32_t reg, uint8_t val) {
    wr_be32_mmio(dac + reg, static_cast<uint32_t>(val) << 24);
}

void nd_dac_addr(uintptr_t dac, uint16_t addr) {
    nd_dac_write(dac, kNdDacAddrLow, static_cast<uint8_t>(addr & 0xFFu));
    nd_dac_write(dac, kNdDacAddrHigh, static_cast<uint8_t>(addr >> 8));
}

bool nd_dac_init(NextFbDev& d) {
    if (!d.nd_mc || !d.nd_dac) return false;
    if ((rd_be32_mmio(d.nd_mc + kNdMcCsr0) & kNdCsr0Imask) == 0u) return false;

    for (const auto& r : kNdDacRegs) {
        nd_dac_addr(d.nd_dac, r.reg);
        nd_dac_write(d.nd_dac, kNdDacReg, r.val);
    }

    // Window type table: 24-bit truecolor planes through palette.
    nd_dac_addr(d.nd_dac, kNdDacWtt);
    for (uint32_t i = 0; i < kNdDacWttEntries; ++i) {
        nd_dac_write(d.nd_dac, kNdDacReg, 0x00u);
        nd_dac_write(d.nd_dac, kNdDacReg, 0x01u);
        nd_dac_write(d.nd_dac, kNdDacReg, 0x00u);
    }

    // Linear 512-entry palette ramp.
    nd_dac_addr(d.nd_dac, 0u);
    for (uint32_t i = 0; i < kNdDacPalEntries; ++i) {
        const uint8_t v = static_cast<uint8_t>(i & 0xFFu);
        nd_dac_write(d.nd_dac, kNdDacPalette, v);
        nd_dac_write(d.nd_dac, kNdDacPalette, v);
        nd_dac_write(d.nd_dac, kNdDacPalette, v);
    }

    // Cursor colors.
    nd_dac_addr(d.nd_dac, kNdDacCursor);
    for (uint32_t i = 0; i < kNdDacCurEntries * 3u; ++i) {
        nd_dac_write(d.nd_dac, kNdDacPalette, 0xFFu);
    }

    for (const auto& r : kNdDacRegs) {
        nd_dac_addr(d.nd_dac, r.reg);
        if (static_cast<uint8_t>(rd_be32_mmio(d.nd_dac + kNdDacReg) >> 24) != r.val) return false;
    }
    d.nd_dac_ready = true;
    return true;
}

void next_update_display(NextFbDev& d) {
    const bool on = !d.blanked;
    if (d.kind == NextKind::kDimension) {
        if (!d.nd_mc) return;
        uint32_t vram = rd_be32_mmio(d.nd_mc + kNdMcVram);
        if (on) vram |= kNdMcVramEnable;
        else vram &= ~kNdMcVramEnable;
        wr_be32_mmio(d.nd_mc + kNdMcVram, vram);
        return;
    }
    if (!d.ctrl_va) return;
    if (d.turbo) {
        usr::mmio_w8(d.ctrl_va, on ? kTmcVideoUnblank : 0u);
    } else if (d.kind == NextKind::kColor16) {
        usr::mmio_w8(d.ctrl_va, on ? kNextC16CmdUnblank : 0u);
    } else {
        usr::mmio_w8(d.ctrl_va, static_cast<uint8_t>((on ? kBrightnessUnblank : 0u) | (d.brightness & kBrightnessMask)));
    }
    usr::io_mb();
}

// =========================================================================
// Shadow-to-VRAM conversion (2-bpp Mono & 16-bpp RGBX4444 Color)
// =========================================================================

void init_mono_lut(NextFbDev& d) {
    // Precompute kRgb332 -> 2-bit inverted grayscale (0 = white, 3 = black).
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t rgb = rgb332_palette(i);
        const uint32_t r = (rgb >> 16) & 0xFFu;
        const uint32_t g = (rgb >> 8) & 0xFFu;
        const uint32_t b = rgb & 0xFFu;
        const uint32_t luma = (r * 77u + g * 150u + b * 29u) >> 8;
        d.mono_lut[i] = static_cast<uint8_t>(3u - (luma >> 6));
    }
}

uint32_t shadow_hash(const NextFbDev& d) {
    const uint32_t* p = const_cast<const uint32_t*>(d.base.pixels);
    const size_t words = d.base.fb_bytes / 4u;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < words; i += 4u) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

void next_flush_mono2(NextFbDev& d) {
    const auto* src = reinterpret_cast<const uint8_t*>(const_cast<const uint32_t*>(d.base.pixels));
    auto* dst = reinterpret_cast<volatile uint8_t*>(d.vram_va);
    const uint8_t* lut = d.mono_lut;
    const uint32_t spitch = d.base.pitch;
    const uint32_t dpitch = d.hw_pitch;

    for (uint32_t y = 0; y < kNextHeight; ++y) {
        const uint8_t* srow = src + static_cast<size_t>(y) * spitch;
        volatile uint8_t* drow = dst + static_cast<size_t>(y) * dpitch;
        for (uint32_t x = 0; x < kNextWidth; x += 4u) {
            drow[x >> 2] = static_cast<uint8_t>(
                (lut[srow[x + 0u]] << 6) |
                (lut[srow[x + 1u]] << 4) |
                (lut[srow[x + 2u]] << 2) |
                 lut[srow[x + 3u]]);
        }
    }
    usr::io_mb();
    d.last_hash = shadow_hash(d);
}

void next_flush_color16(NextFbDev& d) {
    // Convert little-endian kXrgb1555 shadow pixels to big-endian NeXT RGBX4444 VRAM words.
    const auto* src = reinterpret_cast<const uint16_t*>(const_cast<const uint32_t*>(d.base.pixels));
    auto* dst = reinterpret_cast<volatile uint16_t*>(d.vram_va);
    const uint32_t spitch = d.base.pitch / 2u;
    const uint32_t dpitch = d.hw_pitch / 2u;

    for (uint32_t y = 0; y < kNextHeight; ++y) {
        const uint16_t* srow = src + static_cast<size_t>(y) * spitch;
        volatile uint16_t* drow = dst + static_cast<size_t>(y) * dpitch;
        for (uint32_t x = 0; x < kNextWidth; ++x) {
            const uint16_t px = abi::le16_to_cpu(srow[x]);
            const uint16_t r4 = static_cast<uint16_t>((px >> 11) & 0x0Fu);
            const uint16_t g4 = static_cast<uint16_t>((px >> 6) & 0x0Fu);
            const uint16_t b4 = static_cast<uint16_t>((px >> 1) & 0x0Fu);
            const uint16_t rgbx = static_cast<uint16_t>((r4 << 12) | (g4 << 8) | (b4 << 4));
            drow[x] = abi::cpu_to_be16(rgbx);
        }
    }
    usr::io_mb();
    d.last_hash = shadow_hash(d);
}

void next_hw_flush(FbDev* self) {
    NextFbDev& d = next_of(self);
    if (d.kind == NextKind::kMono2) next_flush_mono2(d);
    else if (d.kind == NextKind::kColor16) next_flush_color16(d);
}

void next_poll_display(FbDev* self, uint64_t /*now_us*/) {
    NextFbDev& d = next_of(self);
    if (d.kind == NextKind::kDimension) {
        if (!d.nd_dac_ready) (void)nd_dac_init(d);
        return;
    }
    const uint32_t h = shadow_hash(d);
    if (h != d.last_hash) next_hw_flush(self);
}

void next_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    abi::DrmModeInfo info{};
    info.width = self->width;
    info.height = self->height;
    info.refresh_hz = kNextRefreshHz;
    info.flags = abi::kDrmModeFlagPreferred | abi::kDrmModeFlagCurrent;
    (void)out.push(info);
}

bool next_hw_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    NextFbDev& d = next_of(self);
    if (key_eq(key, len, "blank")) {
        d.blanked = value != 0u;
        next_update_display(d);
        return true;
    }
    if (d.kind == NextKind::kMono2 && !d.turbo && key_eq(key, len, "brightness")) {
        d.brightness = static_cast<uint8_t>(value > kBrightnessMask ? kBrightnessMask : value);
        next_update_display(d);
        return true;
    }
    return false;
}

uint32_t detect_next_machine(abi::IoRing& ring, bool& out_040) {
    out_040 = true;
    const uintptr_t scr1_va = map_phys(ring, kNextIoPhys + kNextRegScr1, 0x1000u);
    if (!scr1_va) return 2u; // default NeXTcube 68040
    uint32_t mach = (rd_be32_mmio(scr1_va) >> 12) & 0xFu;
    if (mach == kMachTurbo) {
        if (const uintptr_t tmc_va = map_phys(ring, kNextIoPhys + kNextRegTmcScr1, 0x1000u)) {
            mach = (rd_be32_mmio(tmc_va) >> 12) & 0xFu;
        }
    }
    out_040 = (mach != kMachCube030);
    return mach;
}

uint32_t parse_nd_slot(const abi::PlatformDevInfo& dev) {
    if (dev.clock_hz == 2u || dev.clock_hz == 4u || dev.clock_hz == 6u) return dev.clock_hz;
    if (str_contains(dev.compat, "4")) return 4u;
    if (str_contains(dev.compat, "6")) return 6u;
    return 2u;
}

} // namespace

FbDev* probe_next_fb(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformNextFb || !dev.mmio_va || dev.mmio_size < 0x38000u) return nullptr;

    g_next = NextFbDev{};
    g_next.vram_va = static_cast<uintptr_t>(dev.mmio_va);

    bool is_040 = true;
    if (str_contains(dev.compat, "dim") || dev.mmio_size >= kNdVramSize) {
        g_next.kind = NextKind::kDimension;
    } else if (str_contains(dev.compat, "color")) {
        g_next.kind = NextKind::kColor16;
        g_next.turbo = str_contains(dev.compat, "turbo");
    } else if (str_contains(dev.compat, "mono")) {
        g_next.kind = NextKind::kMono2;
        g_next.turbo = str_contains(dev.compat, "turbo");
    } else {
        // Detect machine type via SCR1 / TMC_SCR1 or boot framebuffer metadata.
        abi::FbBootInfo boot{};
        const bool has_boot = query_boot_fb(ring, boot);
        const uint32_t mach = detect_next_machine(ring, is_040);
        g_next.turbo = (mach == kMachTurbo || mach == kMachTurboColor || mach == kMachCubeTurbo);
        const bool is_color = (mach == kMachColor || mach == kMachTurboColor) || (has_boot && boot.bpp == 16u);
        g_next.kind = is_color ? NextKind::kColor16 : NextKind::kMono2;
    }

    FbDev& b = g_next.base;
    b.name = "next-fb";
    b.hw_present = true;
    b.width = kNextWidth;
    b.height = kNextHeight;
    b.hw_get_modes = next_get_modes;
    b.hw_set = next_hw_set;
    b.hw_poll_display = next_poll_display;

    if (g_next.kind == NextKind::kDimension) {
        const uint32_t slot = parse_nd_slot(dev);
        const uint32_t board = slot << 28;
        g_next.nd_mc = map_phys(ring, board + kNdMcOff, kNdMcSize);
        g_next.nd_dac = map_phys(ring, board + kNdDacOff, kNdDacSize);
        next_update_display(g_next);
        (void)nd_dac_init(g_next);

        b.hw_info = "NeXTdimension 32-bpp";
        b.pitch = kNdLineBytes;
        (void)b.set_depth(32u);
        // kXbgr8888 writes bytes [R, G, B, 0x00] == big-endian 0xRRGGBB00 (nextdimfb.c).
        (void)b.set_format(abi::Fmt2d::kXbgr8888);
        b.depths = kDepth32;
        b.pixels = reinterpret_cast<volatile uint32_t*>(g_next.vram_va);
        b.fb_bytes = static_cast<size_t>(kNdLineBytes) * kNextHeight;
        b.vram_bytes = dev.mmio_size;

        usr::KlogLine(ring).s("next-fb: NeXTdimension slot=").u(slot)
            .s(" 1120x832x32").s(g_next.nd_dac_ready ? " dac=ready" : " dac=pending");
        return &b;
    }

    // Map display unblank / brightness register.
    const uint32_t bmap = is_040 ? kNextBmapOffset : 0u;
    if (g_next.turbo) {
        g_next.ctrl_va = map_phys(ring, kNextIoPhys + kNextTmcVideo, 0x1000u);
    } else if (g_next.kind == NextKind::kColor16) {
        g_next.ctrl_va = map_phys(ring, kNextIoPhys + bmap + kNextC16Cmd, 0x1000u);
    } else {
        g_next.ctrl_va = map_phys(ring, kNextIoPhys + bmap + kNextBrightness, 0x1000u);
    }
    next_update_display(g_next);

    const uint32_t stride_px = g_next.turbo ? kNextWidth : kNextNonTurboStridePx;

    if (g_next.kind == NextKind::kColor16) {
        g_next.hw_pitch = stride_px * 2u;
        const size_t shadow_bytes = static_cast<size_t>(kNextWidth) * kNextHeight * 2u;
        const uintptr_t shadow = alloc_shadow(ring, shadow_bytes);
        if (!shadow) return nullptr;

        b.hw_info = g_next.turbo ? "NeXTstation Turbo Color 16-bpp RGBX4444" : "NeXTstation Color 16-bpp RGBX4444";
        b.pitch = kNextWidth * 2u;
        (void)b.set_depth(15u);
        b.depths = kDepth15;
        b.pixels = reinterpret_cast<volatile uint32_t*>(shadow);
        b.fb_bytes = shadow_bytes;
        b.vram_bytes = shadow_bytes;
        b.hw_flush = next_hw_flush;
        next_flush_color16(g_next);

        usr::KlogLine(ring).s("next-fb: ").s(b.hw_info).s(" 1120x832 hw_pitch=").u(g_next.hw_pitch);
        return &b;
    }

    // 2-bpp inverted grayscale monochrome VRAM, shadowed as 8-bpp kRgb332.
    init_mono_lut(g_next);
    g_next.hw_pitch = stride_px / 4u;
    const size_t shadow_bytes = static_cast<size_t>(kNextWidth) * kNextHeight;
    const uintptr_t shadow = alloc_shadow(ring, shadow_bytes);
    if (!shadow) return nullptr;

    b.hw_info = g_next.turbo ? "NeXT Turbo 2-bpp Mono" : "NeXT 2-bpp Mono";
    b.pitch = kNextWidth;
    (void)b.set_depth(8u);
    b.depths = kDepth8;
    b.pixels = reinterpret_cast<volatile uint32_t*>(shadow);
    b.fb_bytes = shadow_bytes;
    b.vram_bytes = shadow_bytes;
    b.hw_flush = next_hw_flush;
    next_flush_mono2(g_next);

    usr::KlogLine(ring).s("next-fb: ").s(b.hw_info).s(" 1120x832 hw_pitch=").u(g_next.hw_pitch);
    return &b;
}

} // namespace fb
