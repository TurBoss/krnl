// NuBus Power Macintosh PDM (6100/7100/8100 Ariel II / HPV / AV) and Performa (5200/6200 Valkyrie) framebuffer drivers
// Ported from René Rebe's Linux pdmfb.c and valkyriefb.c drivers.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/acpi.h"
#include "abi/drm.h"
#include "abi/platform.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "drivers/fb_drv.h"

namespace fb {
namespace {

// =========================================================================
// Shared helpers
// =========================================================================

uintptr_t map_phys(abi::IoRing& ring, uint64_t phys, uint64_t size) {
    uint64_t va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&va), sizeof(va),
                               abi::kDevMapPhys, 112);
    q.aux[0] = phys;
    q.aux[1] = size;
    return (usr::ring_call(ring, q) == 0 && va != 0) ? static_cast<uintptr_t>(va) : 0;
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
    return rc == 0 && out.present != 0 && out.fb_va != 0 && out.width != 0 && out.height != 0;
}

void spin_delay(uint32_t iters) {
    for (uint32_t i = 0; i < iters; ++i) {
        asm volatile("" ::: "memory");
    }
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

// =========================================================================
// NuBus Power Macintosh PDM (6100/7100/8100): Ariel II on-board, HPV, AV
// =========================================================================

// On-board PDM physical addresses (nubus-pdm.dts)
constexpr uint32_t kPdmClutPhys = 0x50F24000u;
constexpr uint32_t kPdmVcPhys   = 0x50F28000u;

// On-board Ariel II CLUT DAC registers
constexpr uint32_t kPdmDacAddr = 0x0u;
constexpr uint32_t kPdmDacData = 0x1u;
constexpr uint32_t kPdmDacCtrl = 0x2u;

// On-board PDM video control registers
constexpr uint32_t kPdmVcMode       = 0x0u;
constexpr uint32_t kPdmVcDepth      = 0x1u;
constexpr uint32_t kPdmVcSense      = 0x2u;
constexpr uint8_t  kPdmVcModeBlank  = 0x80u;

constexpr uint8_t kPdmSenseReset  = 0x07u;
constexpr uint8_t kPdmSenseDriveA = 0x03u;
constexpr uint8_t kPdmSenseDriveB = 0x05u;
constexpr uint8_t kPdmSenseDriveC = 0x06u;

// HPV card registers (bootx_init.c / pdmfb.c)
constexpr uint32_t kHpvRegsPhys   = 0xFEC00000u;
constexpr uint32_t kHpvOverflow   = 0x0F0u;
constexpr uint32_t kHpvIntMask    = 0x108u;
constexpr uint32_t kHpvIntStatus  = 0x110u;
constexpr uint32_t kHpvVblClear   = 0x128u;
constexpr uint32_t kHpvClutAddr   = 0x207u;
constexpr uint32_t kHpvClutData   = 0x237u;
constexpr uint16_t kHpvIntVbl     = 0x0001u;

// AV card registers (bootx_init.c / pdmfb.c)
constexpr uint32_t kAvRegsPhys    = 0xE0036000u;
constexpr uint32_t kAvClutPhys    = 0xE0F30000u;
constexpr uint32_t kAvVblStatus   = 0x000u;
constexpr uint32_t kAvVblClear    = 0x120u;
constexpr uint32_t kAvClutAddr    = 0x00u;
constexpr uint32_t kAvClutData    = 0x10u;

enum class PdmVariant : uint8_t { kOnboard, kHpv, kAv };

enum PdmDisplayType : uint8_t {
    kDispNone = 0,
    kDisp12Inch,
    kDispStandard,
    kDispPortrait,
    kDispPortraitMono,
    kDisp16Inch,
    kDisp19Inch,
    kDisp21Inch,
    kDisp21InchMono,
    kDispVga,
    kDispNtsc,
    kDispPal,
    kDispMsb1,
    kDispMsb2,
    kDispMsb3,
};

enum PdmScreenId : uint8_t {
    kScreen512x384_60 = 0,
    kScreen640x480_60Vga,
    kScreen640x480_67,
    kScreen640x870_75,
    kScreen832x624_75,
    kScreenCount,
};

struct PdmScreen {
    uint8_t  mode_val;
    uint8_t  maxdepth; // 8 or 16 (krnl depth 15 = XRGB1555)
    uint16_t width;
    uint16_t height;
    uint16_t refresh_hz;
    uint32_t clock_khz;
    uint16_t hfp, hsync, hbp;
    uint16_t vfp, vsync, vbp;
};

constexpr PdmScreen kPdmScreens[kScreenCount] = {
    // 512x384-60 (pixclock 63826 ps -> 15668 kHz)
    {0x02u, 16u, 512u, 384u, 60u, 15668u, 16u, 32u,  80u,  1u, 3u, 19u},
    // 640x480-60 VGA (pixclock 39722 ps -> 25175 kHz)
    {0x0Bu,  8u, 640u, 480u, 60u, 25175u, 16u, 96u,  48u, 10u, 2u, 33u},
    // 640x480-67 (pixclock 31913 ps -> 31335 kHz)
    {0x06u, 16u, 640u, 480u, 67u, 31335u, 80u, 64u, 112u,  3u, 3u, 39u},
    // 640x870-75 (pixclock 17457 ps -> 57284 kHz)
    {0x01u,  8u, 640u, 870u, 75u, 57284u, 32u, 80u,  80u,  3u, 3u, 42u},
    // 832x624-75 (pixclock 17457 ps -> 57284 kHz)
    {0x09u,  8u, 832u, 624u, 75u, 57284u, 32u, 64u, 224u,  1u, 3u, 39u},
};

// Pixel depth register value is index; DAC_CTRL is control (from pdmfb.c)
struct PdmDepthEntry {
    uint8_t bpp;
    uint8_t dac_ctrl;
};
constexpr PdmDepthEntry kPdmDepths[5] = {
    { 1u, 0x08u},
    { 2u, 0x09u},
    { 4u, 0x0Au},
    { 8u, 0x0Bu},
    {16u, 0x0Cu},
};

struct PdmDisplay {
    const char* name;
    uint8_t nscreens;
    uint8_t screens[3];
};

constexpr PdmDisplay kPdmDisplays[] = {
    {"no display",        0, {}},
    {"12\" RGB",          1, {kScreen512x384_60}},
    {"12\"/13\"/14\" RGB",1, {kScreen640x480_67}},
    {"15\" Portrait RGB", 1, {kScreen640x870_75}},
    {"15\" Portrait Mono",1, {kScreen640x870_75}},
    {"16\" RGB",          1, {kScreen832x624_75}},
    {"19\" RGB",          0, {}},
    {"21\" RGB",          0, {}},
    {"21\" Mono",         0, {}},
    {"VGA",               1, {kScreen640x480_60Vga}},
    {"NTSC",              0, {}},
    {"PAL",               0, {}},
    {"MultiScan Band-1",  3, {kScreen640x480_67, kScreen512x384_60, kScreen832x624_75}},
    {"MultiScan Band-2",  2, {kScreen832x624_75, kScreen640x480_67}},
    {"MultiScan Band-3",  2, {kScreen832x624_75, kScreen640x480_67}},
};

struct PdmMonitorSense {
    uint8_t base;
    uint8_t ext;
    uint8_t display;
};

constexpr PdmMonitorSense kPdmMonitors[] = {
    {0, 0x00, kDisp21Inch},
    {1, 0x14, kDispPortraitMono},
    {2, 0x21, kDisp12Inch},
    {3, 0x31, kDisp21Inch},
    {3, 0x34, kDisp21InchMono},
    {3, 0x35, kDisp21InchMono},
    {4, 0x0A, kDispNtsc},
    {5, 0x1E, kDispPortrait},
    {6, 0x03, kDispMsb1},
    {6, 0x0B, kDispMsb2},
    {6, 0x23, kDispMsb3},
    {6, 0x2B, kDispStandard},
    {7, 0x00, kDispPal},
    {7, 0x14, kDispNtsc},
    {7, 0x17, kDispVga},
    {7, 0x2D, kDisp16Inch},
    {7, 0x30, kDispPal},
    {7, 0x3A, kDisp19Inch},
    {7, 0x3F, kDispNone},
};

struct PdmFbDev {
    FbDev base{};
    PdmVariant variant = PdmVariant::kOnboard;
    uintptr_t regs = 0; // Onboard VC, HPV regs, or AV regs
    uintptr_t clut = 0; // Onboard Ariel II DAC or AV CLUT
    const PdmDisplay* display = nullptr;
    uint8_t mode_val = 0xFFu;
    uint8_t depth_idx = 0xFFu;
    bool blanked = false;
};

PdmFbDev g_pdm{};

inline PdmFbDev& pdm_of(FbDev* self) {
    return *reinterpret_cast<PdmFbDev*>(self);
}

uint8_t pdm_sense_line(uintptr_t vc, uint8_t drive) {
    usr::mmio_w8(vc + kPdmVcSense, drive);
    usr::io_mb();
    spin_delay(256u);
    return static_cast<uint8_t>((usr::mmio_r8(vc + kPdmVcSense) >> 4) & 7u);
}

const PdmDisplay* pdm_sense_monitor(uintptr_t vc) {
    const uint8_t sense = pdm_sense_line(vc, kPdmSenseReset);
    const uint8_t a = pdm_sense_line(vc, kPdmSenseDriveA);
    const uint8_t b = pdm_sense_line(vc, kPdmSenseDriveB);
    const uint8_t c = pdm_sense_line(vc, kPdmSenseDriveC);
    (void)pdm_sense_line(vc, kPdmSenseReset);

    const uint8_t ext = static_cast<uint8_t>(
        ((a << 4) & 0x30u) | ((b >> 2) << 3) | ((b & 1u) << 2) | ((c >> 1) & 3u));
    for (const auto& m : kPdmMonitors) {
        if (m.base == sense && m.ext == ext) {
            const PdmDisplay* d = &kPdmDisplays[m.display];
            return d->nscreens ? d : nullptr;
        }
    }
    return nullptr;
}

void pdm_load_clut(uintptr_t clut, uint32_t depth) {
    if (!clut) return;
    usr::mmio_w8(clut + kPdmDacAddr, 0u);
    usr::io_mb();
    spin_delay(32u);
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t rgb = dac_ramp(depth, i);
        usr::mmio_w8(clut + kPdmDacData, static_cast<uint8_t>((rgb >> 16) & 0xFFu));
        usr::mmio_w8(clut + kPdmDacData, static_cast<uint8_t>((rgb >> 8) & 0xFFu));
        usr::mmio_w8(clut + kPdmDacData, static_cast<uint8_t>(rgb & 0xFFu));
        usr::io_mb();
        spin_delay(32u);
    }
}

void hpv_writereg(uintptr_t regs, uint32_t reg, uint16_t val) {
    usr::mmio_w8(regs + kHpvOverflow, static_cast<uint8_t>((val >> 6) & 0x3Fu));
    usr::mmio_w8(regs + reg, static_cast<uint8_t>(val & 0x3Fu));
    usr::io_mb();
}

uint16_t hpv_readreg(uintptr_t regs, uint32_t reg) {
    const uint16_t lo = usr::mmio_r8(regs + reg);
    const uint16_t hi = usr::mmio_r8(regs + kHpvOverflow);
    return static_cast<uint16_t>(lo | (hi << 6));
}

void hpv_load_clut(uintptr_t regs, uint32_t depth) {
    if (!regs) return;
    hpv_writereg(regs, kHpvIntMask, kHpvIntVbl);
    (void)usr::mmio_r8(regs + kHpvVblClear);
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if (hpv_readreg(regs, kHpvIntStatus) & kHpvIntVbl) break;
    }
    hpv_writereg(regs, kHpvIntMask, 0u);
    usr::mmio_w8(regs + kHpvClutAddr, 0u);
    usr::io_mb();
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t rgb = dac_ramp(depth, i);
        usr::mmio_w8(regs + kHpvClutData, static_cast<uint8_t>((rgb >> 16) & 0xFFu));
        usr::mmio_w8(regs + kHpvClutData, static_cast<uint8_t>((rgb >> 8) & 0xFFu));
        usr::mmio_w8(regs + kHpvClutData, static_cast<uint8_t>(rgb & 0xFFu));
    }
    usr::io_mb();
}

void av_load_clut(uintptr_t regs, uintptr_t clut, uint32_t depth) {
    if (!regs || !clut) return;
    usr::mmio_w8(regs + kAvVblClear, 0u);
    usr::mmio_w8(regs + kAvVblClear, 1u);
    usr::io_mb();
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if (usr::mmio_r8(regs + kAvVblStatus) & 1u) break;
    }
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t rgb = dac_ramp(depth, i);
        spin_delay(32u);
        usr::mmio_w8(clut + kAvClutAddr, static_cast<uint8_t>(i));
        usr::mmio_w8(clut + kAvClutData, static_cast<uint8_t>((rgb >> 16) & 0xFFu));
        usr::mmio_w8(clut + kAvClutData, static_cast<uint8_t>((rgb >> 8) & 0xFFu));
        usr::mmio_w8(clut + kAvClutData, static_cast<uint8_t>(rgb & 0xFFu));
        usr::mmio_w8(clut + kAvClutData, 0u);
    }
    usr::io_mb();
}

const PdmScreen* pdm_find_screen(const PdmFbDev& d, uint32_t width, uint32_t height, uint32_t depth) {
    const uint32_t req_bpp = depth_bpp(depth);
    if (d.display) {
        for (uint8_t i = 0; i < d.display->nscreens; ++i) {
            const PdmScreen& s = kPdmScreens[d.display->screens[i]];
            if (s.width == width && s.height == height && req_bpp <= s.maxdepth) return &s;
        }
    }
    for (const auto& s : kPdmScreens) {
        if (s.width == width && s.height == height && req_bpp <= s.maxdepth) return &s;
    }
    return nullptr;
}

bool pdm_hw_mode_valid(const PdmFbDev& d, const PdmScreen*& out_screen, uint32_t& out_depth) {
    if (!d.regs || !d.clut) return false;
    const uint8_t mode_val = usr::mmio_r8(d.regs + kPdmVcMode) & ~kPdmVcModeBlank;
    const uint8_t ctrl = usr::mmio_r8(d.clut + kPdmDacCtrl) & 0x7Fu;
    const PdmScreen* s = nullptr;
    for (const auto& sc : kPdmScreens) {
        if (sc.mode_val == mode_val) {
            s = &sc;
            break;
        }
    }
    int idx = -1;
    for (int i = 0; i < 5; ++i) {
        if (kPdmDepths[i].dac_ctrl == ctrl) {
            idx = i;
            break;
        }
    }
    if (!s || idx < 0) return false;
    out_screen = s;
    out_depth = (kPdmDepths[idx].bpp == 16u && s->maxdepth >= 16u) ? 15u : 8u;
    return true;
}

bool pdm_program_mode(PdmFbDev& d, const PdmScreen& s, uint32_t depth) {
    if (depth != 8u && depth != 15u) return false;
    const uint32_t bpp_bytes = depth_bpp(depth) / 8u;
    const size_t bytes = static_cast<size_t>(s.width) * s.height * bpp_bytes;
    if (bytes > d.base.vram_bytes || depth_bpp(depth) > s.maxdepth) return false;

    const uint8_t depth_idx = (depth == 15u) ? 4u : 3u;
    d.mode_val = s.mode_val;
    d.depth_idx = depth_idx;

    if (d.regs && d.clut) {
        usr::mmio_w8(d.regs + kPdmVcMode, static_cast<uint8_t>(d.mode_val | (d.blanked ? kPdmVcModeBlank : 0u)));
        usr::mmio_w8(d.regs + kPdmVcDepth, depth_idx);
        usr::io_mb();
        spin_delay(128u);
        usr::mmio_w8(d.clut + kPdmDacCtrl, kPdmDepths[depth_idx].dac_ctrl);
        usr::io_mb();
        pdm_load_clut(d.clut, depth);
    }

    d.base.width = s.width;
    d.base.height = s.height;
    d.base.pitch = s.width * bpp_bytes;
    (void)d.base.set_depth(depth);
    d.base.fb_bytes = bytes;
    return true;
}

bool pdm_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    PdmFbDev& d = pdm_of(self);
    if (d.variant != PdmVariant::kOnboard) return false;
    if (depth != 8u && depth != 15u) return false;
    const PdmScreen* s = pdm_find_screen(d, width, height, depth);
    if (!s) return false;
    return pdm_program_mode(d, *s, depth);
}

void pdm_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    const PdmFbDev& d = pdm_of(self);
    auto push_screen = [&](const PdmScreen& s, bool preferred) {
        if (static_cast<size_t>(s.width) * s.height > self->vram_bytes) return;
        abi::DrmModeInfo info{};
        info.width = s.width;
        info.height = s.height;
        info.refresh_hz = s.refresh_hz;
        info.clock_khz = s.clock_khz;
        info.hsync_start = static_cast<uint16_t>(s.width + s.hfp);
        info.hsync_end = static_cast<uint16_t>(info.hsync_start + s.hsync);
        info.htotal = static_cast<uint16_t>(info.hsync_end + s.hbp);
        info.vsync_start = static_cast<uint16_t>(s.height + s.vfp);
        info.vsync_end = static_cast<uint16_t>(info.vsync_start + s.vsync);
        info.vtotal = static_cast<uint16_t>(info.vsync_end + s.vbp);
        info.flags = abi::kDrmModeFlagNHSync | abi::kDrmModeFlagNVSync;
        if (preferred) info.flags |= abi::kDrmModeFlagPreferred;
        if (s.width == self->width && s.height == self->height) info.flags |= abi::kDrmModeFlagCurrent;
        (void)out.push(info);
    };

    if (d.variant == PdmVariant::kOnboard) {
        if (d.display && d.display->nscreens) {
            for (uint8_t i = 0; i < d.display->nscreens; ++i) {
                push_screen(kPdmScreens[d.display->screens[i]], i == 0);
            }
            if (!out.empty()) return;
        }
        for (uint32_t i = 0; i < kScreenCount; ++i) {
            push_screen(kPdmScreens[i], i == kScreen640x480_67);
        }
        return;
    }

    abi::DrmModeInfo cur{};
    cur.width = self->width;
    cur.height = self->height;
    cur.refresh_hz = 67u;
    cur.flags = abi::kDrmModeFlagPreferred | abi::kDrmModeFlagCurrent;
    (void)out.push(cur);
}

bool pdm_hw_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    PdmFbDev& d = pdm_of(self);
    if (d.variant == PdmVariant::kOnboard && d.regs && key_eq(key, len, "blank")) {
        d.blanked = value != 0u;
        if (d.mode_val != 0xFFu) {
            usr::mmio_w8(d.regs + kPdmVcMode, static_cast<uint8_t>(d.mode_val | (d.blanked ? kPdmVcModeBlank : 0u)));
            usr::io_mb();
        }
        return true;
    }
    return false;
}

// =========================================================================
// NuBus Power Macintosh Performa 5200/6200: Valkyrie framebuffer
// =========================================================================

constexpr uint32_t kValkCmapPhys   = 0x50F24000u;
constexpr uint32_t kValkCtrlPhys   = 0x50F2A000u;
constexpr uint32_t kValkFbOffset   = 0x1000u; // Valkyrie scans starting 4 KiB into 0xF9000000
constexpr uint32_t kValkRegShift   = 2u;      // 4-byte register stride on Performa 5200/6200

constexpr uint32_t kValkCmapAddr   = 0u;
constexpr uint32_t kValkCmapLut    = 1u;

constexpr uint32_t kValkRegMode    = 0u;
constexpr uint32_t kValkRegDepth   = 1u;
constexpr uint32_t kValkRegStatus  = 2u;
constexpr uint32_t kValkRegMsense  = 7u;

struct ValkMode {
    uint8_t  vmode;
    uint8_t  reg_mode;
    uint8_t  clk[3];
    uint16_t width;
    uint16_t height;
    uint16_t refresh_hz;
    uint32_t clock_khz;
    uint16_t pitch8;
    uint16_t pitch16; // 0 if 16-bpp RGB555 unsupported
};

// From valkyriefb.h
constexpr ValkMode kValkModes[] = {
    { 5u, 11u, {23u, 37u, 2u},  640u, 480u, 60u, 25140u,  640u, 1280u},
    { 6u,  6u, {14u, 27u, 2u},  640u, 480u, 67u, 30130u,  640u, 1280u},
    {10u, 12u, {25u, 32u, 3u},  800u, 600u, 60u, 40002u,  800u, 1600u},
    {11u, 13u, {17u, 27u, 3u},  800u, 600u, 72u, 49630u,  800u,    0u},
    {13u,  9u, {23u, 42u, 3u},  832u, 624u, 75u, 57070u,  832u,    0u},
    {14u, 14u, {15u, 31u, 3u}, 1024u, 768u, 60u, 64580u, 1024u,    0u},
    {15u, 15u, {12u, 29u, 3u}, 1024u, 768u, 72u, 75520u, 1024u,    0u},
    {17u, 15u, {11u, 28u, 3u}, 1024u, 768u, 75u, 79550u, 1024u,    0u},
};

struct MacMonitorMap {
    int32_t sense;
    uint8_t vmode;
};

// From macmodes.c (mac_monitors[])
constexpr MacMonitorMap kMacMonitors[] = {
    {0x603, 13u}, // 12"-16" multiscan -> 832x624@75
    {0x60B, 15u}, // 13"-19" multiscan -> 1024x768@72
    {0x62B,  6u}, // 13"/14" RGB       -> 640x480@67
    {0x717, 10u}, // VGA               -> 800x600@60
    {0x72D, 13u}, // 16" RGB           -> 832x624@75
    {0x73F,  6u}, // no sense lines    -> 640x480@67
};

struct ValkFbDev {
    FbDev base{};
    uintptr_t ctrl = 0;
    uintptr_t cmap = 0;
    const ValkMode* active = nullptr;
    int32_t sense = 0;
};

ValkFbDev g_valk{};

inline ValkFbDev& valk_of(FbDev* self) {
    return *reinterpret_cast<ValkFbDev*>(self);
}

inline void valk_w(uintptr_t ctrl, uint32_t reg, uint8_t val) {
    usr::mmio_w8(ctrl + (reg << kValkRegShift), val);
    usr::io_mb();
}

inline uint8_t valk_r(uintptr_t ctrl, uint32_t reg) {
    return usr::mmio_r8(ctrl + (reg << kValkRegShift));
}

inline void valk_cmap_w(uintptr_t cmap, uint32_t reg, uint8_t val) {
    usr::mmio_w8(cmap + (reg << kValkRegShift), val);
    usr::io_mb();
}

int32_t read_valkyrie_sense(uintptr_t ctrl) {
    if (!ctrl) return 0x73F;
    valk_w(ctrl, kValkRegMsense, 0u);
    spin_delay(20000u);
    int32_t sense = (static_cast<int32_t>(valk_r(ctrl, kValkRegMsense)) & 0x70) << 4;

    valk_w(ctrl, kValkRegMsense, 4u); // drive A low
    spin_delay(20000u);
    sense |= (static_cast<int32_t>(valk_r(ctrl, kValkRegMsense)) & 0x30);

    valk_w(ctrl, kValkRegMsense, 2u); // drive B low
    spin_delay(20000u);
    const int32_t in_b = static_cast<int32_t>(valk_r(ctrl, kValkRegMsense));
    sense |= (in_b & 0x40) >> 3;
    sense |= (in_b & 0x10) >> 2;

    valk_w(ctrl, kValkRegMsense, 1u); // drive C low
    spin_delay(20000u);
    sense |= (static_cast<int32_t>(valk_r(ctrl, kValkRegMsense)) & 0x60) >> 5;

    valk_w(ctrl, kValkRegMsense, 7u);
    return sense;
}

const ValkMode* valk_find_vmode(uint8_t vmode) {
    for (const auto& m : kValkModes) {
        if (m.vmode == vmode) return &m;
    }
    return nullptr;
}

const ValkMode* valk_find_by_reg(uint8_t reg_mode) {
    for (const auto& m : kValkModes) {
        if (m.reg_mode == reg_mode) return &m;
    }
    return nullptr;
}

const ValkMode* valk_find_size(uint32_t w, uint32_t h, uint32_t depth) {
    for (const auto& m : kValkModes) {
        if (m.width != w || m.height != h) continue;
        if (depth == 15u && m.pitch16 == 0u) continue;
        return &m;
    }
    return nullptr;
}

void valk_load_clut(uintptr_t cmap, uint32_t depth) {
    if (!cmap) return;
    for (uint32_t i = 0; i < 256u; ++i) {
        uint8_t r = 0, g = 0, b = 0;
        if (depth == 8u) {
            const uint32_t rgb = rgb332_palette(i);
            r = static_cast<uint8_t>((rgb >> 16) & 0xFFu);
            g = static_cast<uint8_t>((rgb >> 8) & 0xFFu);
            b = static_cast<uint8_t>(rgb & 0xFFu);
        } else {
            // Valkyrie 16-bpp RGB555 DirectColor indexes CLUT entries 0..31 directly per 5-bit channel.
            const uint8_t v = (i < 32u) ? static_cast<uint8_t>((i << 3) | (i >> 2)) : static_cast<uint8_t>(i);
            r = g = b = v;
        }
        valk_cmap_w(cmap, kValkCmapAddr, static_cast<uint8_t>(i));
        spin_delay(32u);
        valk_cmap_w(cmap, kValkCmapLut, r);
        valk_cmap_w(cmap, kValkCmapLut, g);
        valk_cmap_w(cmap, kValkCmapLut, b);
    }
}

bool valk_program_mode(ValkFbDev& d, const ValkMode& m, uint32_t depth) {
    if (depth != 8u && depth != 15u) return false;
    const uint32_t pitch = (depth == 15u) ? m.pitch16 : m.pitch8;
    if (!pitch) return false;
    const size_t bytes = static_cast<size_t>(pitch) * m.height;
    if (bytes > d.base.vram_bytes) return false;

    const uint8_t cmode = (depth == 15u) ? 1u : 0u;
    if (d.ctrl) {
        // Reset, blank during timing/depth update, then enable (valkyriefb_set_par).
        valk_w(d.ctrl, kValkRegStatus, 0u);
        spin_delay(2000u);
        valk_w(d.ctrl, kValkRegMode, static_cast<uint8_t>(m.reg_mode | 0x80u));
        valk_w(d.ctrl, kValkRegDepth, static_cast<uint8_t>(cmode + 3u));
        spin_delay(2000u);
        valk_w(d.ctrl, kValkRegMode, m.reg_mode);
    }
    valk_load_clut(d.cmap, depth);

    d.active = &m;
    d.base.width = m.width;
    d.base.height = m.height;
    d.base.pitch = pitch;
    (void)d.base.set_depth(depth);
    d.base.fb_bytes = bytes;
    return true;
}

bool valk_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    ValkFbDev& d = valk_of(self);
    if (depth != 8u && depth != 15u) return false;
    const ValkMode* m = valk_find_size(width, height, depth);
    if (!m) return false;
    return valk_program_mode(d, *m, depth);
}

void valk_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    for (const auto& m : kValkModes) {
        if (static_cast<size_t>(m.pitch8) * m.height > self->vram_bytes) continue;
        abi::DrmModeInfo info{};
        info.width = m.width;
        info.height = m.height;
        info.refresh_hz = m.refresh_hz;
        info.clock_khz = m.clock_khz;
        info.flags = abi::kDrmModeFlagNHSync | abi::kDrmModeFlagNVSync;
        if (m.vmode == 6u) info.flags |= abi::kDrmModeFlagPreferred;
        if (m.width == self->width && m.height == self->height) info.flags |= abi::kDrmModeFlagCurrent;
        (void)out.push(info);
    }
}

bool valk_hw_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    ValkFbDev& d = valk_of(self);
    if (d.ctrl && d.active && key_eq(key, len, "blank")) {
        if (value == 0u) valk_w(d.ctrl, kValkRegMode, d.active->reg_mode);
        else if (value == 1u) valk_w(d.ctrl, kValkRegMode, static_cast<uint8_t>(d.active->reg_mode | 0x40u));
        else valk_w(d.ctrl, kValkRegMode, 0x66u);
        return true;
    }
    return false;
}

} // namespace

FbDev* probe_pdm_fb(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformPdmFb || !dev.mmio_va || dev.mmio_size < 0x10000u) return nullptr;

    g_pdm = PdmFbDev{};
    if (str_contains(dev.compat, "hpv")) g_pdm.variant = PdmVariant::kHpv;
    else if (str_contains(dev.compat, "av")) g_pdm.variant = PdmVariant::kAv;
    else g_pdm.variant = PdmVariant::kOnboard;

    abi::FbBootInfo boot{};
    const bool has_boot = query_boot_fb(ring, boot);

    FbDev& b = g_pdm.base;
    b.name = "pdm-fb";
    b.hw_present = true;
    b.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(dev.mmio_va));
    b.vram_bytes = dev.mmio_size;
    b.hw_get_modes = pdm_get_modes;
    b.hw_set = pdm_hw_set;

    if (g_pdm.variant == PdmVariant::kOnboard) {
        b.hw_info = "NuBus PowerMac PDM Ariel II";
        b.depths = kDepth8 | kDepth15;
        b.hw_set_mode = pdm_set_mode;

        g_pdm.clut = map_phys(ring, kPdmClutPhys, 0x1000u);
        g_pdm.regs = map_phys(ring, kPdmVcPhys, 0x1000u);
        if (g_pdm.regs) g_pdm.display = pdm_sense_monitor(g_pdm.regs);

        const PdmScreen* chosen = nullptr;
        uint32_t depth = 8u;

        // 1. Honor BootX mode if it matches a known PDM screen.
        if (has_boot) {
            const uint32_t bd = (boot.bpp == 15u || boot.bpp == 16u) ? 15u : 8u;
            if (const PdmScreen* s = pdm_find_screen(g_pdm, boot.width, boot.height, bd)) {
                chosen = s;
                depth = bd;
            }
        }
        // 2. Otherwise read the active hardware mode from VC_MODE / DAC_CTRL.
        if (!chosen) {
            const PdmScreen* hw_s = nullptr;
            uint32_t hw_d = 8u;
            if (pdm_hw_mode_valid(g_pdm, hw_s, hw_d)) {
                chosen = hw_s;
                depth = hw_d;
            }
        }
        // 3. Otherwise use the sensed monitor's preferred mode, falling back to 640x480@67.
        if (!chosen) {
            if (g_pdm.display && g_pdm.display->nscreens) {
                chosen = &kPdmScreens[g_pdm.display->screens[0]];
            } else {
                chosen = &kPdmScreens[kScreen640x480_67];
            }
            depth = 8u;
        }
        if (!pdm_program_mode(g_pdm, *chosen, depth)) {
            if (!pdm_program_mode(g_pdm, kPdmScreens[kScreen640x480_67], 8u)) return nullptr;
        }

        usr::KlogLine(ring).s("pdm-fb: ").s(b.hw_info).s(" ").u(b.width).s("x").u(b.height)
            .s("x").u(b.bpp).s(g_pdm.display ? " mon=" : "").s(g_pdm.display ? g_pdm.display->name : "");
        return &b;
    }

    // HPV / AV card: keep BootX mode and program CLUT.
    const uint32_t w = has_boot ? boot.width : 640u;
    const uint32_t h = has_boot ? boot.height : 480u;
    const uint32_t depth = has_boot ? ((boot.bpp == 32u) ? 32u : (boot.bpp == 15u || boot.bpp == 16u) ? 15u : 8u) : 8u;
    const uint32_t bpp_bytes = depth_bpp(depth) / 8u;
    const uint32_t pitch = (has_boot && boot.pitch >= w * bpp_bytes) ? boot.pitch : (w * bpp_bytes);
    if (static_cast<size_t>(pitch) * h > b.vram_bytes) return nullptr;

    b.width = w;
    b.height = h;
    b.pitch = pitch;
    (void)b.set_depth(depth);
    b.depths = depth_bit(depth);
    b.fb_bytes = static_cast<size_t>(pitch) * h;

    if (g_pdm.variant == PdmVariant::kHpv) {
        b.hw_info = "NuBus PowerMac PDM HPV";
        g_pdm.regs = map_phys(ring, kHpvRegsPhys, 0x1000u);
        if (depth == 8u) hpv_load_clut(g_pdm.regs, depth);
    } else {
        b.hw_info = "NuBus PowerMac PDM AV";
        g_pdm.regs = map_phys(ring, kAvRegsPhys, 0x1000u);
        g_pdm.clut = map_phys(ring, kAvClutPhys, 0x1000u);
        if (depth == 8u) av_load_clut(g_pdm.regs, g_pdm.clut, depth);
    }

    usr::KlogLine(ring).s("pdm-fb: ").s(b.hw_info).s(" ").u(b.width).s("x").u(b.height).s("x").u(b.bpp);
    return &b;
}

FbDev* probe_valkyrie_fb(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformValkyrieFb || !dev.mmio_va || dev.mmio_size <= kValkFbOffset) return nullptr;

    g_valk = ValkFbDev{};
    g_valk.cmap = map_phys(ring, kValkCmapPhys, 0x1000u);
    g_valk.ctrl = map_phys(ring, kValkCtrlPhys, 0x1000u);

    abi::FbBootInfo boot{};
    const bool has_boot = query_boot_fb(ring, boot);

    FbDev& b = g_valk.base;
    b.name = "valkyrie-fb";
    b.hw_present = true;
    b.hw_info = "Apple Valkyrie (Performa 5200/6200)";
    b.depths = kDepth8 | kDepth15;
    b.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(dev.mmio_va) + kValkFbOffset);
    b.vram_bytes = dev.mmio_size - kValkFbOffset;
    b.hw_set_mode = valk_set_mode;
    b.hw_get_modes = valk_get_modes;
    b.hw_set = valk_hw_set;

    g_valk.sense = read_valkyrie_sense(g_valk.ctrl);

    const ValkMode* chosen = nullptr;
    uint32_t depth = 8u;

    // 1. Check BootX geometry first.
    if (has_boot) {
        const uint32_t bd = (boot.bpp == 15u || boot.bpp == 16u) ? 15u : 8u;
        if (const ValkMode* m = valk_find_size(boot.width, boot.height, bd)) {
            chosen = m;
            depth = bd;
        } else if (const ValkMode* m8 = valk_find_size(boot.width, boot.height, 8u)) {
            chosen = m8;
            depth = 8u;
        }
    }

    // 2. Check current hardware mode registers if BootX did not pick one.
    if (!chosen && g_valk.ctrl) {
        const uint8_t hw_mode = valk_r(g_valk.ctrl, kValkRegMode) & 0x3Fu;
        const uint8_t hw_depth = valk_r(g_valk.ctrl, kValkRegDepth) & 0x0Fu;
        if (const ValkMode* m = valk_find_by_reg(hw_mode)) {
            chosen = m;
            depth = (hw_depth == 4u && m->pitch16 != 0u &&
                     static_cast<size_t>(m->pitch16) * m->height <= b.vram_bytes)
                        ? 15u
                        : 8u;
        }
    }

    // 3. Fall back to monitor sense mapping, then 640x480@67 (vmode 6).
    if (!chosen) {
        uint8_t vmode = 6u;
        for (const auto& mm : kMacMonitors) {
            if (mm.sense == g_valk.sense) {
                vmode = mm.vmode;
                break;
            }
        }
        chosen = valk_find_vmode(vmode);
        if (!chosen) chosen = valk_find_vmode(6u);
        depth = 8u;
    }

    if (!valk_program_mode(g_valk, *chosen, depth)) {
        const ValkMode* fallback = valk_find_vmode(6u);
        if (!fallback || !valk_program_mode(g_valk, *fallback, 8u)) return nullptr;
    }

    usr::KlogLine(ring).s("valkyrie-fb: ").u(b.width).s("x").u(b.height).s("x").u(b.bpp)
        .s(" sense=0x").x(static_cast<uint32_t>(g_valk.sense), 3);
    return &b;
}

} // namespace fb
