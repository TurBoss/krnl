// Allwinner Display Engine 2.0 (DE2) + TCON-TV0 + DW-HDMI display driver (sun20i-d1)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/drm.h"
#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "drivers/fb_drv.h"

namespace fb {
namespace {

// Sub-block offsets within the D1 6 MiB display MMIO window (0x05000000..0x055FFFFF).
constexpr uint32_t kDeTopOff    = 0x000000u; // DE2 top clock/reset/mux
constexpr uint32_t kMixer0Off   = 0x100000u; // DE2 Mixer 0
constexpr uint32_t kTconTopOff  = 0x460000u; // TCON_TOP (0x05460000)
constexpr uint32_t kTconTv0Off  = 0x470000u; // TCON_TV0 (0x05470000)
constexpr uint32_t kHdmiOff     = 0x500000u; // DW-HDMI TX (0x05500000)
constexpr uint32_t kHdmiPhyOff  = 0x510000u; // Allwinner sun8i HDMI PHY (0x05510000)
constexpr uint32_t kFullSpanMin = 0x520000u;

// DE2 Top registers (+0x000000)
constexpr uint32_t kDeSclkGate  = 0x00u;
constexpr uint32_t kDeHclkGate  = 0x04u;
constexpr uint32_t kDeAhbReset  = 0x08u;
constexpr uint32_t kDeSclkDiv   = 0x0Cu;
constexpr uint32_t kDeTconMux   = 0x10u;

// DE2 Mixer0 Global registers (+0x0000 relative to Mixer0)
constexpr uint32_t kGlbCtl      = 0x0000u;
constexpr uint32_t kGlbDbuffer  = 0x0008u;
constexpr uint32_t kGlbSize     = 0x000Cu;

// DE2 Mixer0 Blender registers (+0x1000 relative to Mixer0)
constexpr uint32_t kBldFillCtl  = 0x1000u;
constexpr uint32_t kBldChIsize0 = 0x1008u;
constexpr uint32_t kBldChOff0   = 0x100Cu;
constexpr uint32_t kBldRoute    = 0x1080u;
constexpr uint32_t kBldPremul   = 0x1084u;
constexpr uint32_t kBldBkColor  = 0x1088u;
constexpr uint32_t kBldOutSize  = 0x108Cu;
constexpr uint32_t kBldMode0    = 0x1090u;
constexpr uint32_t kBldOutCtl   = 0x10FCu;

// DE2 Mixer0 UI Channel 1 registers (+0x3000 relative to Mixer0)
constexpr uint32_t kUiBase      = 0x3000u;
constexpr uint32_t kUiAttrCtl   = kUiBase + 0x00u;
constexpr uint32_t kUiMbSize    = kUiBase + 0x04u;
constexpr uint32_t kUiCoor      = kUiBase + 0x08u;
constexpr uint32_t kUiPitch     = kUiBase + 0x0Cu;
constexpr uint32_t kUiTopLaddr  = kUiBase + 0x10u;
constexpr uint32_t kUiBotLaddr  = kUiBase + 0x14u;
constexpr uint32_t kUiFillColor = kUiBase + 0x18u;
constexpr uint32_t kUiTopHaddr  = kUiBase + 0x80u;
constexpr uint32_t kUiBotHaddr  = kUiBase + 0x84u;
constexpr uint32_t kUiOvlSize   = kUiBase + 0x88u;

constexpr uint32_t kDe2FmtXrgb8888 = 4u << 8;

// TCON-TOP registers (+0x460000)
constexpr uint32_t kTconTopPortSel = 0x1Cu;
constexpr uint32_t kTconTopGateSrc = 0x20u;

// TCON-TV0 (TCON1) registers (+0x470000)
constexpr uint32_t kTconGctl    = 0x000u;
constexpr uint32_t kTconGint0   = 0x004u;
constexpr uint32_t kTcon1Ctl    = 0x090u;
constexpr uint32_t kTcon1Basic0 = 0x094u;
constexpr uint32_t kTcon1Basic1 = 0x098u;
constexpr uint32_t kTcon1Basic2 = 0x09Cu;
constexpr uint32_t kTcon1Basic3 = 0x0A0u;
constexpr uint32_t kTcon1Basic4 = 0x0A4u;
constexpr uint32_t kTcon1Basic5 = 0x0A8u;
constexpr uint32_t kTcon1IoPol  = 0x0F0u;
constexpr uint32_t kTcon1IoTri  = 0x0F4u;

// DW-HDMI TX 8-bit registers (+0x500000, unscrambled)
constexpr uint32_t kHdmiTxInvid0        = 0x0200u;
constexpr uint32_t kHdmiFcInvidConf     = 0x1000u;
constexpr uint32_t kHdmiFcInhActv0      = 0x1001u;
constexpr uint32_t kHdmiFcInhActv1      = 0x1002u;
constexpr uint32_t kHdmiFcInhBlank0     = 0x1003u;
constexpr uint32_t kHdmiFcInhBlank1     = 0x1004u;
constexpr uint32_t kHdmiFcInvActv0      = 0x1005u;
constexpr uint32_t kHdmiFcInvActv1      = 0x1006u;
constexpr uint32_t kHdmiFcInvBlank      = 0x1007u;
constexpr uint32_t kHdmiFcHsyncInDelay0 = 0x1008u;
constexpr uint32_t kHdmiFcHsyncInDelay1 = 0x1009u;
constexpr uint32_t kHdmiFcHsyncInWidth0 = 0x100Au;
constexpr uint32_t kHdmiFcHsyncInWidth1 = 0x100Bu;
constexpr uint32_t kHdmiFcVsyncInDelay  = 0x100Cu;
constexpr uint32_t kHdmiFcVsyncInWidth  = 0x100Du;
constexpr uint32_t kHdmiMcClkdis        = 0x4001u;
constexpr uint32_t kHdmiMcSwrstz        = 0x4002u;
constexpr uint32_t kHdmiMcFlowctrl      = 0x4004u;

// Allwinner sun8i HDMI PHY 32-bit registers (+0x510000)
constexpr uint32_t kPhyDbgCtrl   = 0x00u;
constexpr uint32_t kPhyReadEn    = 0x10u;
constexpr uint32_t kPhyUnscram   = 0x14u;
constexpr uint32_t kPhyAnaCfg1   = 0x20u;
constexpr uint32_t kPhyReadMagic = 0x54524545u; // "TREE"
constexpr uint32_t kPhyUnscMagic = 0x42494E47u; // "BING"

struct DisplayMode {
    uint16_t width, height;
    uint16_t refresh_hz;
    uint32_t clock_khz;
    uint16_t hfp, hsync, hbp;
    uint16_t vfp, vsync, vbp;
    bool phsync, pvsync;
};

constexpr DisplayMode kModes[] = {
    // 640x480@60 (CEA-1 / VESA DMT)
    {640,  480,  60, 25175,  16,  96,  48, 10, 2, 33, false, false},
    // 800x600@60 (VESA DMT)
    {800,  600,  60, 40000,  40, 128,  88,  1, 4, 23, true,  true},
    // 1024x768@60 (VESA DMT)
    {1024, 768,  60, 65000,  24, 136, 160,  3, 6, 29, false, false},
    // 1280x720@60 (CEA-4 720p)
    {1280, 720,  60, 74250, 110,  40, 220,  5, 5, 20, true,  true},
    // 1920x1080@60 (CEA-16 1080p)
    {1920, 1080, 60, 148500, 88,  44, 148,  4, 5, 36, true,  true},
};

struct SunxiDe2 {
    FbDev fb{};
    abi::IoRing* ring = nullptr;
    volatile uint32_t* de_top = nullptr;
    volatile uint32_t* mixer0 = nullptr;
    volatile uint32_t* tcon_top = nullptr;
    volatile uint32_t* tcon_tv = nullptr;
    volatile uint8_t*  hdmi = nullptr;
    volatile uint32_t* hdmi_phy = nullptr;
    uint64_t fb_pa = 0;

    static uint32_t rd32(volatile uint32_t* base, uint32_t off) {
        return abi::le32_to_cpu(base[off / 4u]);
    }
    static void wr32(volatile uint32_t* base, uint32_t off, uint32_t val) {
        base[off / 4u] = abi::cpu_to_le32(val);
    }
    static void wr8(volatile uint8_t* base, uint32_t off, uint8_t val) {
        base[off] = val;
    }

    static void dma_fence() {
#if defined(__riscv)
        asm volatile("fence rw, ow" ::: "memory");
#elif defined(__aarch64__)
        asm volatile("dsb oshst" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    }

    bool wait_dbuffer_idle() const {
        if (!mixer0) return false;
        for (uint32_t ms = 0; ms < 50u; ++ms) {
            if (!(rd32(mixer0, kGlbDbuffer) & 1u)) return true;
            if (ring) usr::sleep_ms(*ring, 1);
        }
        return !(rd32(mixer0, kGlbDbuffer) & 1u);
    }

    void init_de_top() {
        if (!de_top) return;
        wr32(de_top, kDeSclkGate, rd32(de_top, kDeSclkGate) | 1u);
        wr32(de_top, kDeHclkGate, rd32(de_top, kDeHclkGate) | 1u);
        wr32(de_top, kDeAhbReset, rd32(de_top, kDeAhbReset) | 1u);
        wr32(de_top, kDeSclkDiv, rd32(de_top, kDeSclkDiv) & ~0xFu);
        wr32(de_top, kDeTconMux, rd32(de_top, kDeTconMux) & ~1u); // Mixer0 -> TCON0/TCON-TV0
    }

    void program_mixer(uint32_t w, uint32_t h, uint32_t pitch, uint64_t pa) {
        if (!mixer0 || !w || !h) return;
        const uint32_t size = ((h - 1u) << 16) | (w - 1u);

        // Global mixer enable & output dimensions.
        wr32(mixer0, kGlbCtl, 1u);
        wr32(mixer0, kGlbSize, size);

        // UI Channel 1 (layer 0 = XRGB8888 full-screen scanout, layers 1..3 disabled).
        wr32(mixer0, kUiAttrCtl, 1u | kDe2FmtXrgb8888 | (0xFFu << 24));
        wr32(mixer0, kUiMbSize, size);
        wr32(mixer0, kUiCoor, 0u);
        wr32(mixer0, kUiPitch, pitch);
        wr32(mixer0, kUiTopLaddr, static_cast<uint32_t>(pa));
        wr32(mixer0, kUiBotLaddr, 0u);
        wr32(mixer0, kUiFillColor, 0xFF000000u);
        for (uint32_t layer = 1; layer < 4u; ++layer) {
            wr32(mixer0, kUiAttrCtl + layer * 0x20u, 0u);
        }
        wr32(mixer0, kUiTopHaddr, static_cast<uint32_t>((pa >> 32) & 0xFFu));
        wr32(mixer0, kUiBotHaddr, 0u);
        wr32(mixer0, kUiOvlSize, size);

        // Blender: route UI channel 1 to pipe 0, progressive output.
        wr32(mixer0, kBldFillCtl, 0x00000101u);
        wr32(mixer0, kBldChIsize0, size);
        wr32(mixer0, kBldChOff0, 0u);
        wr32(mixer0, kBldRoute, 1u);
        wr32(mixer0, kBldPremul, 0u);
        wr32(mixer0, kBldBkColor, 0xFF000000u);
        wr32(mixer0, kBldOutSize, size);
        wr32(mixer0, kBldMode0, 0x03010301u);
        wr32(mixer0, kBldOutCtl, 0u);

        dma_fence();
        wr32(mixer0, kGlbDbuffer, 1u);
    }

    void program_tcon_tv(const DisplayMode& m) {
        if (tcon_top) {
            // Route DE0 -> TCON-TV0 -> HDMI and enable TCON-TV0 clock gate.
            wr32(tcon_top, kTconTopPortSel, 0x00000020u);
            wr32(tcon_top, kTconTopGateSrc, rd32(tcon_top, kTconTopGateSrc) | (1u << 20) | 1u);
        }
        if (!tcon_tv) return;

        // Disable TCON before reprogramming timings.
        wr32(tcon_tv, kTconGctl, 0u);
        wr32(tcon_tv, kTconGint0, 0u);
        wr32(tcon_tv, kTcon1Ctl, 0u);

        const uint32_t dim = (static_cast<uint32_t>(m.width - 1u) << 16) | (m.height - 1u);
        const uint32_t htotal = static_cast<uint32_t>(m.width) + m.hfp + m.hsync + m.hbp;
        const uint32_t hbp_sync = static_cast<uint32_t>(m.hbp) + m.hsync;
        const uint32_t vtotal = static_cast<uint32_t>(m.height) + m.vfp + m.vsync + m.vbp;
        const uint32_t vbp_sync = static_cast<uint32_t>(m.vbp) + m.vsync;

        uint32_t start_delay = vtotal > (m.height + 2u) ? (vtotal - m.height - 2u) : 1u;
        if (start_delay > 30u) start_delay = 30u;

        wr32(tcon_tv, kTcon1Basic0, dim);
        wr32(tcon_tv, kTcon1Basic1, dim);
        wr32(tcon_tv, kTcon1Basic2, dim);
        wr32(tcon_tv, kTcon1Basic3, ((htotal - 1u) << 16) | (hbp_sync - 1u));
        wr32(tcon_tv, kTcon1Basic4, ((vtotal * 2u) << 16) | (vbp_sync - 1u));
        wr32(tcon_tv, kTcon1Basic5, (static_cast<uint32_t>(m.hsync - 1u) << 16) | (m.vsync - 1u));

        const uint32_t pol = (m.phsync ? (1u << 25) : 0u) | (m.pvsync ? (1u << 24) : 0u);
        wr32(tcon_tv, kTcon1IoPol, pol);
        wr32(tcon_tv, kTcon1IoTri, 0x03FFFFFFu);

        wr32(tcon_tv, kTcon1Ctl, (1u << 31) | (start_delay << 4));
        wr32(tcon_tv, kTconGctl, 1u << 31);
    }

    void program_hdmi(const DisplayMode& m) {
        if (hdmi_phy) {
            // Unlock Allwinner HDMI PHY and disable DW-HDMI register address scrambling.
            wr32(hdmi_phy, kPhyReadEn, kPhyReadMagic);
            wr32(hdmi_phy, kPhyUnscram, kPhyUnscMagic);
            // Release PHY soft reset and enable TMDS output drivers.
            wr32(hdmi_phy, kPhyDbgCtrl, rd32(hdmi_phy, kPhyDbgCtrl) | (1u << 0) | (1u << 16));
            wr32(hdmi_phy, kPhyAnaCfg1, rd32(hdmi_phy, kPhyAnaCfg1) | (1u << 0) | (1u << 1) | (1u << 17));
        }
        if (!hdmi) return;

        const uint16_t hblank = static_cast<uint16_t>(m.hfp + m.hsync + m.hbp);
        const uint16_t vblank = static_cast<uint16_t>(m.vfp + m.vsync + m.vbp);

        // RGB 8-bit input video mapping, bypass CSC, enable pixel + TMDS clocks.
        wr8(hdmi, kHdmiTxInvid0, 0x01u);
        wr8(hdmi, kHdmiMcFlowctrl, 0x00u);

        // Frame Composer video timings & sync polarities (DVI/HDMI progressive).
        const uint8_t invid = static_cast<uint8_t>(
            0x18u | (m.phsync ? 0x20u : 0u) | (m.pvsync ? 0x40u : 0u));
        wr8(hdmi, kHdmiFcInvidConf, invid);
        wr8(hdmi, kHdmiFcInhActv0, static_cast<uint8_t>(m.width & 0xFFu));
        wr8(hdmi, kHdmiFcInhActv1, static_cast<uint8_t>((m.width >> 8) & 0x3Fu));
        wr8(hdmi, kHdmiFcInhBlank0, static_cast<uint8_t>(hblank & 0xFFu));
        wr8(hdmi, kHdmiFcInhBlank1, static_cast<uint8_t>((hblank >> 8) & 0x1Fu));
        wr8(hdmi, kHdmiFcInvActv0, static_cast<uint8_t>(m.height & 0xFFu));
        wr8(hdmi, kHdmiFcInvActv1, static_cast<uint8_t>((m.height >> 8) & 0x1Fu));
        wr8(hdmi, kHdmiFcInvBlank, static_cast<uint8_t>(vblank & 0xFFu));
        wr8(hdmi, kHdmiFcHsyncInDelay0, static_cast<uint8_t>(m.hfp & 0xFFu));
        wr8(hdmi, kHdmiFcHsyncInDelay1, static_cast<uint8_t>((m.hfp >> 8) & 0x1Fu));
        wr8(hdmi, kHdmiFcHsyncInWidth0, static_cast<uint8_t>(m.hsync & 0xFFu));
        wr8(hdmi, kHdmiFcHsyncInWidth1, static_cast<uint8_t>((m.hsync >> 8) & 0x03u));
        wr8(hdmi, kHdmiFcVsyncInDelay, static_cast<uint8_t>(m.vfp & 0xFFu));
        wr8(hdmi, kHdmiFcVsyncInWidth, static_cast<uint8_t>(m.vsync & 0x3Fu));

        // Release pixel + TMDS clock gates and software reset.
        wr8(hdmi, kHdmiMcClkdis, 0x7Cu); // enable pixel (bit 0) and TMDS (bit 1) clocks
        wr8(hdmi, kHdmiMcSwrstz, 0xFFu);
    }

    static const DisplayMode* find_mode(uint32_t w, uint32_t h) {
        for (const auto& m : kModes) {
            if (m.width == w && m.height == h) return &m;
        }
        return nullptr;
    }
};

SunxiDe2 g_de2{};

bool de2_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    if (!self || !g_de2.mixer0 || !g_de2.fb_pa) return false;
    if ((vram_off & 3u) != 0) return false;
    if (static_cast<uint64_t>(vram_off) + self->fb_bytes > self->vram_bytes) return false;

    const uint64_t pa = g_de2.fb_pa + vram_off;
    SunxiDe2::dma_fence();
    SunxiDe2::wr32(g_de2.mixer0, kUiTopLaddr, static_cast<uint32_t>(pa));
    SunxiDe2::wr32(g_de2.mixer0, kUiTopHaddr, static_cast<uint32_t>((pa >> 32) & 0xFFu));
    SunxiDe2::wr32(g_de2.mixer0, kGlbDbuffer, 1u);
    if (vsync) (void)g_de2.wait_dbuffer_idle();
    return true;
}

bool de2_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp) {
    if (!self || !g_de2.mixer0 || bpp != 32u || !width || !height) return false;
    const uint64_t bytes = static_cast<uint64_t>(width) * height * 4u;
    if (bytes > self->vram_bytes) return false;

    const DisplayMode* m = SunxiDe2::find_mode(width, height);
    if (!m && g_de2.tcon_tv) return false;

    const uint32_t pitch = width * 4u;
    g_de2.program_mixer(width, height, pitch, g_de2.fb_pa);
    if (m) {
        g_de2.program_tcon_tv(*m);
        g_de2.program_hdmi(*m);
    }

    self->width = width;
    self->height = height;
    self->pitch = pitch;
    self->bpp = 32u;
    self->fb_bytes = static_cast<size_t>((bytes + 4095u) & ~4095ULL);
    return true;
}

void de2_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    if (!self) return;
    for (const auto& m : kModes) {
        const uint64_t bytes = static_cast<uint64_t>(m.width) * m.height * 4u;
        if (bytes > self->vram_bytes) continue;
        abi::DrmModeInfo info{};
        info.width = m.width;
        info.height = m.height;
        info.refresh_hz = m.refresh_hz;
        info.clock_khz = m.clock_khz;
        info.hsync_start = static_cast<uint16_t>(m.width + m.hfp);
        info.hsync_end = static_cast<uint16_t>(info.hsync_start + m.hsync);
        info.htotal = static_cast<uint16_t>(info.hsync_end + m.hbp);
        info.vsync_start = static_cast<uint16_t>(m.height + m.vfp);
        info.vsync_end = static_cast<uint16_t>(info.vsync_start + m.vsync);
        info.vtotal = static_cast<uint16_t>(info.vsync_end + m.vbp);
        info.flags = (m.phsync ? abi::kDrmModeFlagPHSync : abi::kDrmModeFlagNHSync) |
                     (m.pvsync ? abi::kDrmModeFlagPVSync : abi::kDrmModeFlagNVSync);
        if (m.width == self->width && m.height == self->height) {
            info.flags |= abi::kDrmModeFlagCurrent | abi::kDrmModeFlagPreferred;
        }
        (void)out.push(info);
    }
}

bool dma_alloc_fb(abi::IoRing& ring, uint32_t bytes, uint64_t& pa, uintptr_t& va) {
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, 0, 140);
    uint64_t v = 0;
    pa = 0;
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&v);
    if (usr::ring_call(ring, sqe) != 0 || !pa || !v) return false;
    va = static_cast<uintptr_t>(v);
    return true;
}

} // namespace

FbDev* probe_sunxi_de2(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformSunxiDe2 || !dev.mmio_va) return nullptr;

    g_de2 = SunxiDe2{};
    g_de2.ring = &ring;
    const uintptr_t base = static_cast<uintptr_t>(dev.mmio_va);

    if (dev.mmio_size >= kFullSpanMin) {
        g_de2.de_top   = reinterpret_cast<volatile uint32_t*>(base + kDeTopOff);
        g_de2.mixer0   = reinterpret_cast<volatile uint32_t*>(base + kMixer0Off);
        g_de2.tcon_top = reinterpret_cast<volatile uint32_t*>(base + kTconTopOff);
        g_de2.tcon_tv  = reinterpret_cast<volatile uint32_t*>(base + kTconTv0Off);
        g_de2.hdmi     = reinterpret_cast<volatile uint8_t*>(base + kHdmiOff);
        g_de2.hdmi_phy = reinterpret_cast<volatile uint32_t*>(base + kHdmiPhyOff);
    } else if (dev.mmio_size >= kUiOvlSize + 4u) {
        g_de2.mixer0 = reinterpret_cast<volatile uint32_t*>(base);
    } else {
        return nullptr;
    }

    // Reuse firmware boot framebuffer if available, else allocate contiguous DMA memory.
    uint32_t width = 0, height = 0, pitch = 0;
    uintptr_t fb_va = 0;
    uint64_t fb_pa = 0;
    size_t vram_bytes = 0;

    abi::FbBootInfo boot{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&boot),
                                           sizeof(boot), 6, 141)) == 0 &&
        boot.present && boot.fb_va && boot.fb_dma && boot.width && boot.height && boot.bpp == 32u) {
        width = boot.width;
        height = boot.height;
        pitch = boot.pitch ? boot.pitch : (width * 4u);
        fb_va = static_cast<uintptr_t>(boot.fb_va);
        fb_pa = boot.fb_dma;
        vram_bytes = boot.mapped_bytes ? boot.mapped_bytes
                                       : static_cast<size_t>((static_cast<uint64_t>(pitch) * height + 4095u) & ~4095ULL);
    } else {
        constexpr uint32_t kMaxDma = abi::kDmaAllocMaxPages * 4096u;
        if (dma_alloc_fb(ring, 640u * 480u * 4u, fb_pa, fb_va)) {
            width = 640u;
            height = 480u;
            pitch = width * 4u;
            vram_bytes = 640u * 480u * 4u;
        } else if (dma_alloc_fb(ring, kMaxDma, fb_pa, fb_va)) {
            width = 320u;
            height = 200u;
            pitch = width * 4u;
            vram_bytes = kMaxDma;
        } else {
            return nullptr;
        }
    }

    g_de2.fb_pa = fb_pa;
    g_de2.init_de_top();
    g_de2.program_mixer(width, height, pitch, fb_pa);
    if (const DisplayMode* m = SunxiDe2::find_mode(width, height)) {
        g_de2.program_tcon_tv(*m);
        g_de2.program_hdmi(*m);
    }

    FbDev& fb = g_de2.fb;
    fb = FbDev{};
    fb.name = "sunxi-de2";
    fb.hw_present = true;
    fb.hw_info = "Allwinner DE2.0 + TCON-TV0 + DW-HDMI";
    fb.width = width;
    fb.height = height;
    fb.pitch = pitch;
    fb.bpp = 32u;
    fb.pixels = reinterpret_cast<volatile uint32_t*>(fb_va);
    fb.fb_bytes = static_cast<size_t>((static_cast<uint64_t>(pitch) * height + 4095u) & ~4095ULL);
    fb.fb_dma = fb_pa;
    fb.vram_bytes = vram_bytes;
    fb.hw_set_mode = de2_set_mode;
    fb.hw_set_scanout = de2_set_scanout;
    fb.hw_get_modes = de2_get_modes;

    usr::KlogLine(ring).s("[sunxi-de2] initialized ").u(width).s("x").u(height).s("x32 pa=0x").x(static_cast<uint32_t>(fb_pa));
    return &fb;
}

} // namespace fb
