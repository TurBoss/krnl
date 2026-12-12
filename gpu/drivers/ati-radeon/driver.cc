#include "abi/drm.h"
#include "drivers/fb_drv.h"

// Native ATI Radeon RV100 (Radeon 7000 / VE, Mobility M6, RV200 7500)
// KMS Modesetting, 2D Hardware Acceleration & Hardware Mouse Cursor Driver.
// Register layout & sequences verified against Linux radeon_reg.h / radeonfb / xf86-video-ati.
// BAR0 = linear VRAM framebuffer aperture (up to 16 MiB mapped);
// BAR2 = 64 KiB MMIO register aperture (0x0000..0xFFFF).

namespace fb {
namespace {

// --- MMIO Register Offsets (BAR2) ---
constexpr uintptr_t kRegClockCntlIndex    = 0x0008;
constexpr uintptr_t kRegClockCntlData     = 0x000C;
constexpr uintptr_t kRegCrtcGenCntl       = 0x0050;
constexpr uintptr_t kRegCrtcExtCntl       = 0x0054;
constexpr uintptr_t kRegDacCntl           = 0x0058;
constexpr uintptr_t kRegCrtcStatus        = 0x005C;
constexpr uintptr_t kRegGpioVgaDdc        = 0x0060;
constexpr uintptr_t kRegPaletteIndex      = 0x00B0;
constexpr uintptr_t kRegPaletteData       = 0x00B4;
constexpr uintptr_t kRegConfigMemSize     = 0x00F8;
constexpr uintptr_t kRegMcFbLocation      = 0x0148;

constexpr uintptr_t kRegCrtcHTotalDisp    = 0x0200;
constexpr uintptr_t kRegCrtcHSyncStrtWid  = 0x0204;
constexpr uintptr_t kRegCrtcVTotalDisp    = 0x0208;
constexpr uintptr_t kRegCrtcVSyncStrtWid  = 0x020C;
constexpr uintptr_t kRegCrtcOffset        = 0x0224;
constexpr uintptr_t kRegCrtcOffsetCntl    = 0x0228;
constexpr uintptr_t kRegCrtcPitch         = 0x022C;
constexpr uintptr_t kRegOvrClr            = 0x0230;
constexpr uintptr_t kRegOvrWidLeftRight   = 0x0234;
constexpr uintptr_t kRegOvrWidTopBottom   = 0x0238;
constexpr uintptr_t kRegDisplayBaseAddr   = 0x023C;

// Hardware Cursor Registers (CRTC1)
constexpr uintptr_t kRegCurOffset         = 0x0260;
constexpr uintptr_t kRegCurHorzVertPosn   = 0x0264;
constexpr uintptr_t kRegCurHorzVertOff    = 0x0268;
constexpr uintptr_t kRegCurClr0           = 0x026C;
constexpr uintptr_t kRegCurClr1           = 0x0270;

constexpr uintptr_t kRegSurfaceCntl       = 0x0B00;
constexpr uintptr_t kRegRbbmStatus        = 0x0E40;

// Command Processor (CP) Bus-Mastering Ring Buffer Registers (R100/RV100)
constexpr uintptr_t kRegCpRbBase          = 0x0700;
constexpr uintptr_t kRegCpRbCntl          = 0x0704;
constexpr uintptr_t kRegCpRbRptrAddr      = 0x070C;
constexpr uintptr_t kRegCpRbRptr          = 0x0710;
constexpr uintptr_t kRegCpRbWptr          = 0x0714;
constexpr uintptr_t kRegCpCsqCntl         = 0x0740;
constexpr uint32_t  kCpRingDwords         = 2048u; // 8 KiB ring buffer (power of 2)

uintptr_t radeon_dma_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x00000010001E0000ULL;
#else
    return 0x101E0000U;
#endif
}

// 2D GUI Engine Registers (R100/RV100/RV200)
constexpr uintptr_t kRegSrcPitchOffset    = 0x1428;
constexpr uintptr_t kRegDstPitchOffset    = 0x142C;
constexpr uintptr_t kRegSrcYX             = 0x1434;
constexpr uintptr_t kRegDstYX             = 0x1438;
constexpr uintptr_t kRegDstHeightWidth    = 0x143C;
constexpr uintptr_t kRegDpGuiMasterCntl   = 0x146C;
constexpr uintptr_t kRegDpBrushFrgdClr    = 0x147C;
constexpr uintptr_t kRegDefaultScBottomR  = 0x16E8;
constexpr uintptr_t kRegScTopLeft         = 0x16EC;
constexpr uintptr_t kRegScBottomRight     = 0x16F0;
constexpr uintptr_t kRegDpCntl            = 0x16C0;
constexpr uintptr_t kRegDpWriteMask       = 0x16CC;
constexpr uintptr_t kRegRb2dDstCacheCtl   = 0x342C;

// 3D Setup Engine (SE), Pixel Pipeline (PP) & Render Backend (RB3D) Registers (RV100/R100)
constexpr uintptr_t kRegRb3dBlendCntl     = 0x1C20;
constexpr uintptr_t kRegRb3dDepthOffset   = 0x1C24;
constexpr uintptr_t kRegRb3dDepthPitch    = 0x1C28;
constexpr uintptr_t kRegRb3dZStencilCntl  = 0x1C2C;
constexpr uintptr_t kRegPpCntl            = 0x1C38;
constexpr uintptr_t kRegRb3dCntl          = 0x1C3C;
constexpr uintptr_t kRegRb3dColorOffset   = 0x1C40;
constexpr uintptr_t kRegReWidthHeight     = 0x1C44;
constexpr uintptr_t kRegRb3dColorPitch    = 0x1C48;
constexpr uintptr_t kRegSeCntl            = 0x1C4C;
constexpr uintptr_t kRegPpTxFilter0       = 0x1C54;
constexpr uintptr_t kRegPpTxFormat0       = 0x1C58;
constexpr uintptr_t kRegPpTxOffset0       = 0x1C5C;
constexpr uintptr_t kRegPpTxCBlend0       = 0x1C60;
constexpr uintptr_t kRegPpTxABlend0       = 0x1C64;
constexpr uintptr_t kRegRb3dPlaneMask     = 0x1C84;
constexpr uintptr_t kRegPpTexSize0        = 0x1D04;
constexpr uintptr_t kRegPpTexPitch0       = 0x1D08;
constexpr uintptr_t kRegRb3dRopCntl       = 0x1D80;
constexpr uintptr_t kRegSePortData0       = 0x2000;
constexpr uintptr_t kRegSeVtxFmt          = 0x2080;
constexpr uintptr_t kRegSeVfCntl          = 0x2084;
constexpr uintptr_t kRegReTopLeft         = 0x26C0;
constexpr uintptr_t kRegRb3dDstCacheCtl   = 0x325C;

// Indirect PLL Register Indices (via CLOCK_CNTL_INDEX / CLOCK_CNTL_DATA)
constexpr uint8_t kPllPpllCntl            = 0x02;
constexpr uint8_t kPllPpllRefDiv          = 0x03;
constexpr uint8_t kPllPpllDiv3            = 0x07;
constexpr uint8_t kPllVclkEcpCntl         = 0x08;
constexpr uint8_t kPllHTotalCntl          = 0x09;

// Bitfields
constexpr uint32_t kPllWrEn               = 1u << 7;
constexpr uint32_t kPllDivSel3            = 3u << 8;
constexpr uint32_t kPpllReset             = 1u << 0;
constexpr uint32_t kPpllSleep             = 1u << 1;
constexpr uint32_t kPpllAtomicUpdateEn    = 1u << 14;
constexpr uint32_t kPpllVgaAtomicUpdateEn = 1u << 15;

constexpr uint32_t kCrtcPixWidth32        = 6u << 8;
constexpr uint32_t kCrtcCurEn             = 1u << 16;
constexpr uint32_t kCrtcExtDispEn         = 1u << 24;
constexpr uint32_t kCrtcEn                = 1u << 25;

constexpr uint32_t kCrtcVgaAtiLinear      = 1u << 3;
constexpr uint32_t kCrtcXcrtCntEn         = 1u << 4;
constexpr uint32_t kCrtcCrtOn             = 1u << 15;

constexpr uint32_t kDac8BitEn             = 1u << 0;
constexpr uint32_t kDacVgaAdrEn           = 1u << 8;
constexpr uint32_t kDacMaskAll            = 0xFF000000u;

constexpr uint32_t kRbbmFifoMask          = 0x7Fu;
constexpr uint32_t kRbbmGuiActive         = 1u << 31;

// DP_GUI_MASTER_CNTL flags
constexpr uint32_t kGmcDstPitchOffCntl    = 1u << 1;
constexpr uint32_t kGmcSrcPitchOffCntl    = 1u << 0;
constexpr uint32_t kGmcDst16Bpp           = 4u << 8;
constexpr uint32_t kGmcDst32Bpp           = 6u << 8;
constexpr uint32_t kGmcBrushSolidColor    = 13u << 4;
constexpr uint32_t kGmcRop3PatCopy        = 0xF0u << 16;
constexpr uint32_t kGmcRop3SrcCopy        = 0xCCu << 16;
constexpr uint32_t kGmcSrcDatatypeColor   = 3u << 12;
constexpr uint32_t kGmcClrCmpCntlDis      = 1u << 28;
constexpr uint32_t kGmcAuxClipDis         = 1u << 29;

struct RadeonModeTiming {
    uint32_t width, height;
    uint32_t htotal, hsync_start, hsync_wid, hsync_pol;
    uint32_t vtotal, vsync_start, vsync_wid, vsync_pol;
    // RV100 27.00 MHz XTAL PLL parameters: pclk = (27000 * fb_div) / (ref_div * post_div)
    uint32_t ref_div, fb_div, post_code;
};

constexpr RadeonModeTiming kRadeonModes[] = {
    // 640x480@60Hz (25.175 MHz VESA -> 25.31 MHz)
    { 640,  480,  800,  656,  96, 1,  525,  490, 2, 1, 12,  90, 3},
    // 800x600@60Hz (40.000 MHz VESA -> 39.94 MHz)
    { 800,  600, 1056,  840, 128, 0,  628,  601, 4, 0, 12,  71, 2},
    // 1024x768@60Hz (65.000 MHz VESA -> 65.25 MHz)
    {1024,  768, 1344, 1048, 136, 1,  806,  771, 6, 1, 12, 116, 2},
    // 1280x1024@60Hz (108.00 MHz VESA -> 108.00 MHz)
    {1280, 1024, 1688, 1328, 112, 0, 1066, 1025, 3, 0, 12,  96, 1},
};

struct RadeonDev {
    FbDev     base{};
    uintptr_t mmio = 0;
    uint16_t  device_id = 0;
    uint32_t  mc_fb_base = 0;
    uint32_t  scanout_vram_off = 0;
    uint32_t  cursor_vram_off = 0;
    uint32_t  cursor_hot_x = 0, cursor_hot_y = 0;
    bool      cursor_ready = false;
    bool      cursor_visible = false;
    // 3D pipeline state (blend / scissor / depth func)
    uint32_t  state_flags = 0u;
    uint32_t  sc_x = 0u, sc_y = 0u, sc_w = 0u, sc_h = 0u;
    // Bus-mastering CP ring buffer (8 KiB ring + 4B RPTR writeback in 16 KiB DMA)
    bool      cp_enabled = false;
    uintptr_t cp_dma_va = 0;
    uint32_t  cp_dma_pa = 0;
    uint32_t  cp_wptr = 0;
    // EDID preferred mode (0 if no DDC monitor responded)
    uint32_t  edid_w = 0, edid_h = 0;
};

RadeonDev g_radeon{};

inline void rad_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint32_t r32(uintptr_t mmio, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(mmio + off));
}
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
    rad_mb();
}

// --- I2C Bit-Banged DDC2 / VESA EDID 1.3 Probing (GPIO_VGA_DDC = 0x0060) ---
void ddc_delay(uintptr_t mmio) {
    for (int i = 0; i < 64; ++i) (void)r32(mmio, kRegGpioVgaDdc);
}

void ddc_set(uintptr_t mmio, bool sda_hi, bool scl_hi) {
    // Active-low open-drain: EN=1 drives 0, EN=0 releases line high (pull-up).
    uint32_t v = (1u << 24) | (1u << 25); // GPIO_MASK_0 | GPIO_MASK_1
    if (!sda_hi) v |= (1u << 16);
    if (!scl_hi) v |= (1u << 17);
    w32(mmio, kRegGpioVgaDdc, v);
    ddc_delay(mmio);
}

bool ddc_get_sda(uintptr_t mmio) {
    return (r32(mmio, kRegGpioVgaDdc) & (1u << 8)) != 0u;
}

bool ddc_write_byte(uintptr_t mmio, uint8_t b) {
    for (int i = 7; i >= 0; --i) {
        const bool bit = ((b >> i) & 1u) != 0u;
        ddc_set(mmio, bit, false);
        ddc_set(mmio, bit, true);
        ddc_set(mmio, bit, false);
    }
    ddc_set(mmio, true, false);
    ddc_set(mmio, true, true);
    const bool ack = !ddc_get_sda(mmio);
    ddc_set(mmio, true, false);
    return ack;
}

uint8_t ddc_read_byte(uintptr_t mmio, bool ack) {
    uint8_t b = 0;
    ddc_set(mmio, true, false);
    for (int i = 7; i >= 0; --i) {
        ddc_set(mmio, true, true);
        if (ddc_get_sda(mmio)) b |= static_cast<uint8_t>(1u << i);
        ddc_set(mmio, true, false);
    }
    ddc_set(mmio, !ack, false);
    ddc_set(mmio, !ack, true);
    ddc_set(mmio, !ack, false);
    ddc_set(mmio, true, false);
    return b;
}

bool radeon_read_edid(uintptr_t mmio, uint32_t* out_w, uint32_t* out_h) {
    // I2C Start -> Write 0xA0 -> Offset 0x00 -> Repeated Start -> Read 0xA1 x 128B -> Stop
    ddc_set(mmio, true, true);
    ddc_set(mmio, false, true);
    ddc_set(mmio, false, false);
    if (!ddc_write_byte(mmio, 0xA0u) || !ddc_write_byte(mmio, 0x00u)) {
        ddc_set(mmio, false, true);
        ddc_set(mmio, true, true);
        return false;
    }
    ddc_set(mmio, true, true);
    ddc_set(mmio, false, true);
    ddc_set(mmio, false, false);
    if (!ddc_write_byte(mmio, 0xA1u)) {
        ddc_set(mmio, false, true);
        ddc_set(mmio, true, true);
        return false;
    }
    uint8_t edid[128]{};
    uint8_t csum = 0;
    for (size_t i = 0; i < 128u; ++i) {
        edid[i] = ddc_read_byte(mmio, i < 127u);
        csum = static_cast<uint8_t>(csum + edid[i]);
    }
    ddc_set(mmio, false, true);
    ddc_set(mmio, true, true);

    static constexpr uint8_t kEdidHdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    for (size_t i = 0; i < 8u; ++i) if (edid[i] != kEdidHdr[i]) return false;
    if (csum != 0u) return false;

    // Preferred Detailed Timing Descriptor at bytes 54..71
    const uint16_t pclk = static_cast<uint16_t>(edid[54] | (static_cast<uint16_t>(edid[55]) << 8));
    if (pclk == 0u) return false;
    const uint32_t hact = static_cast<uint32_t>(edid[56]) | (static_cast<uint32_t>(edid[58] & 0xF0u) << 4);
    const uint32_t vact = static_cast<uint32_t>(edid[59]) | (static_cast<uint32_t>(edid[61] & 0xF0u) << 4);
    if (hact < 640u || vact < 480u) return false;
    if (out_w) *out_w = hact;
    if (out_h) *out_h = vact;
    return true;
}

// --- Bus-Mastering Command Processor (CP) Type-0 Packet Emission ---
void radeon_cp_emit_reg(RadeonDev* r, uintptr_t reg, uint32_t val) {
    if (!r->cp_enabled) {
        w32(r->mmio, reg, val);
        return;
    }
    auto* ring = reinterpret_cast<volatile uint32_t*>(r->cp_dma_va);
    const uint32_t w0 = r->cp_wptr;
    const uint32_t w1 = (w0 + 1u) & (kCpRingDwords - 1u);
    ring[w0] = abi::cpu_to_le32(static_cast<uint32_t>((reg >> 2) & 0x3FFFu)); // Type-0, count=1
    ring[w1] = abi::cpu_to_le32(val);
    r->cp_wptr = (w1 + 1u) & (kCpRingDwords - 1u);
}

void radeon_cp_flush(RadeonDev* r) {
    if (!r->cp_enabled) return;
    rad_mb();
    w32(r->mmio, kRegCpRbWptr, r->cp_wptr);
    auto* rptr_wb = reinterpret_cast<volatile uint32_t*>(r->cp_dma_va + kCpRingDwords * 4u);
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        rad_mb();
        const uint32_t cur = abi::le32_to_cpu(*rptr_wb) & (kCpRingDwords - 1u);
        if (cur == r->cp_wptr || (r32(r->mmio, kRegCpRbRptr) & (kCpRingDwords - 1u)) == r->cp_wptr) break;
    }
}

inline uint32_t r_pll(uintptr_t mmio, uint8_t idx) {
    w32(mmio, kRegClockCntlIndex, (r32(mmio, kRegClockCntlIndex) & ~0xBFu) | static_cast<uint32_t>(idx & 0x3Fu));
    return r32(mmio, kRegClockCntlData);
}

inline void w_pll(uintptr_t mmio, uint8_t idx, uint32_t val) {
    w32(mmio, kRegClockCntlIndex, (r32(mmio, kRegClockCntlIndex) & ~0xBFu) |
        static_cast<uint32_t>(idx & 0x3Fu) | kPllWrEn);
    w32(mmio, kRegClockCntlData, val);
}

void radeon_wait_fifo(uintptr_t mmio, uint32_t entries) {
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(mmio, kRegRbbmStatus) & kRbbmFifoMask) >= entries) return;
    }
}

void radeon_wait_idle(FbDev* self) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    radeon_wait_fifo(r->mmio, 64u);
    for (uint32_t spin = 0; spin < 400000u; ++spin) {
        if ((r32(r->mmio, kRegRbbmStatus) & kRbbmGuiActive) == 0u) break;
    }
    // Flush 2D destination cache so CPU/scanout sees completed 2D blits
    w32(r->mmio, kRegRb2dDstCacheCtl, 0x0Au);
    for (uint32_t spin = 0; spin < 10000u; ++spin) {
        if ((r32(r->mmio, kRegRb2dDstCacheCtl) & 0x08u) == 0u) break;
    }
}

inline uint32_t radeon_pitch_offset(uint32_t mc_base, uint32_t vram_off, uint32_t pitch_px) {
    const uint32_t pitch_64b = ((pitch_px * 4u) + 63u) >> 6; // pitch in 64-byte units
    const uint32_t off_1k    = (mc_base + vram_off) >> 10;   // offset in 1 KiB units
    return (pitch_64b << 22) | (off_1k & 0x3FFFFFu);
}

void radeon_init_2d(RadeonDev* r) {
    radeon_wait_fifo(r->mmio, 4u);
    w32(r->mmio, kRegDefaultScBottomR, (0x1FFFu << 16) | 0x1FFFu);
    w32(r->mmio, kRegScTopLeft, 0u);
    w32(r->mmio, kRegScBottomRight, (0x1FFFu << 16) | 0x1FFFu);
    w32(r->mmio, kRegDpWriteMask, 0xFFFFFFFFu);
    radeon_wait_idle(&r->base);
}

bool radeon_hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                         uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    if (w == 0 || h == 0) return true;
    auto* r = reinterpret_cast<RadeonDev*>(self);
    radeon_wait_fifo(r->mmio, 6u);
    w32(r->mmio, kRegDpGuiMasterCntl,
        kGmcDstPitchOffCntl | kGmcDst32Bpp | kGmcBrushSolidColor |
        kGmcRop3PatCopy | kGmcClrCmpCntlDis | kGmcAuxClipDis);
    w32(r->mmio, kRegDstPitchOffset, radeon_pitch_offset(r->mc_fb_base, dst_vram_off, pitch_px));
    w32(r->mmio, kRegDpBrushFrgdClr, rgb & 0x00FFFFFFu);
    w32(r->mmio, kRegDpCntl, 3u); // DST_X_LEFT_TO_RIGHT | DST_Y_TOP_TO_BOTTOM
    w32(r->mmio, kRegDstYX, (y << 16) | (x & 0xFFFFu));
    w32(r->mmio, kRegDstHeightWidth, (h << 16) | (w & 0xFFFFu));
    radeon_wait_idle(self);
    return true;
}

bool radeon_hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                       uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return true;
    auto* r = reinterpret_cast<RadeonDev*>(self);
    uint32_t dir = 3u;
    uint32_t sx_eff = sx, sy_eff = sy, dx_eff = dx, dy_eff = dy;
    if (dst_vram_off == src_vram_off) {
        if (dy > sy) { dir &= ~2u; sy_eff += h - 1u; dy_eff += h - 1u; }
        if (dx > sx) { dir &= ~1u; sx_eff += w - 1u; dx_eff += w - 1u; }
    }
    radeon_wait_fifo(r->mmio, 7u);
    w32(r->mmio, kRegDpGuiMasterCntl,
        kGmcSrcPitchOffCntl | kGmcDstPitchOffCntl | kGmcDst32Bpp |
        kGmcSrcDatatypeColor | kGmcRop3SrcCopy | kGmcClrCmpCntlDis | kGmcAuxClipDis);
    w32(r->mmio, kRegSrcPitchOffset, radeon_pitch_offset(r->mc_fb_base, src_vram_off, pitch_px));
    w32(r->mmio, kRegDstPitchOffset, radeon_pitch_offset(r->mc_fb_base, dst_vram_off, pitch_px));
    w32(r->mmio, kRegDpCntl, dir);
    w32(r->mmio, kRegSrcYX, (sy_eff << 16) | (sx_eff & 0xFFFFu));
    w32(r->mmio, kRegDstYX, (dy_eff << 16) | (dx_eff & 0xFFFFu));
    w32(r->mmio, kRegDstHeightWidth, (h << 16) | (w & 0xFFFFu));
    radeon_wait_idle(self);
    return true;
}

bool radeon_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    if (vsync) {
        // Wait for start of CRTC1 vertical blanking interval
        for (uint32_t i = 0; i < 400000u && (r32(r->mmio, kRegCrtcStatus) & 1u) != 0u; ++i) {}
        for (uint32_t i = 0; i < 400000u && (r32(r->mmio, kRegCrtcStatus) & 1u) == 0u; ++i) {}
    }
    w32(r->mmio, kRegCrtcOffsetCntl, 0u);
    w32(r->mmio, kRegCrtcOffset, vram_off & ~0x3Fu);
    r->scanout_vram_off = vram_off;
    return true;
}

bool radeon_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp) {
    if (bpp != 32u) return false;
    auto* r = reinterpret_cast<RadeonDev*>(self);
    const RadeonModeTiming* m = nullptr;
    for (const auto& cand : kRadeonModes) {
        if (cand.width == width && cand.height == height) { m = &cand; break; }
    }
    if (!m) return false;

    const uint32_t pitch_px = (width + 15u) & ~15u; // 64-byte aligned scanline stride
    const size_t fb_bytes = static_cast<size_t>(pitch_px) * 4u * height;
    if (fb_bytes > r->base.vram_bytes) return false;

    // 1. Blank CRTC1 display output while reprogramming timing & pixel PLL.
    w32(r->mmio, kRegCrtcExtCntl, kCrtcVgaAtiLinear | kCrtcXcrtCntEn | (1u << 8));

    // 2. Program CRTC1 horizontal & vertical VESA timings.
    const uint32_t h_total_disp = (((m->width / 8u) - 1u) << 16) | ((m->htotal / 8u) - 1u);
    const uint32_t h_sync = (m->hsync_pol << 23) | (((m->hsync_wid / 8u) & 0x3Fu) << 16) |
                            ((m->hsync_start - 1u) & 0x1FFFu);
    const uint32_t v_total_disp = ((m->height - 1u) << 16) | (m->vtotal - 1u);
    const uint32_t v_sync = (m->vsync_pol << 23) | ((m->vsync_wid & 0x1Fu) << 16) |
                            ((m->vsync_start - 1u) & 0x0FFFu);

    w32(r->mmio, kRegCrtcHTotalDisp, h_total_disp);
    w32(r->mmio, kRegCrtcHSyncStrtWid, h_sync);
    w32(r->mmio, kRegCrtcVTotalDisp, v_total_disp);
    w32(r->mmio, kRegCrtcVSyncStrtWid, v_sync);
    w32(r->mmio, kRegOvrClr, 0u);
    w32(r->mmio, kRegOvrWidLeftRight, 0u);
    w32(r->mmio, kRegOvrWidTopBottom, 0u);
    w32(r->mmio, kRegDisplayBaseAddr, 0u);
    w32(r->mmio, kRegCrtcOffset, 0u);
    w32(r->mmio, kRegCrtcOffsetCntl, 0u);
    const uint32_t pitch_chars = pitch_px / 8u;
    w32(r->mmio, kRegCrtcPitch, (pitch_chars << 16) | pitch_chars);

    // 3. Configure linear aperture endianness (auto-swap 32bpp on big-endian hosts).
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    w32(r->mmio, kRegSurfaceCntl, 1u << 21); // NONSURF_AP0_SWP_32BPP
#else
    w32(r->mmio, kRegSurfaceCntl, 0u);
#endif

    // 4. Program Primary Pixel PLL (PPLL_DIV_3) for target VESA dot clock.
    w_pll(r->mmio, kPllVclkEcpCntl, (r_pll(r->mmio, kPllVclkEcpCntl) & ~3u) | 0u); // CPU clock during switch
    w_pll(r->mmio, kPllPpllCntl, r_pll(r->mmio, kPllPpllCntl) | kPpllReset | kPpllAtomicUpdateEn | kPpllVgaAtomicUpdateEn);
    w_pll(r->mmio, kPllPpllRefDiv, (r_pll(r->mmio, kPllPpllRefDiv) & ~0x3FFu) | (m->ref_div & 0x3FFu));
    w_pll(r->mmio, kPllPpllDiv3, (m->fb_div & 0x7FFu) | ((m->post_code & 0x7u) << 16));
    w_pll(r->mmio, kPllHTotalCntl, 0u);
    w32(r->mmio, kRegClockCntlIndex, (r32(r->mmio, kRegClockCntlIndex) & ~0x300u) | kPllDivSel3);
    w_pll(r->mmio, kPllPpllCntl, r_pll(r->mmio, kPllPpllCntl) & ~(kPpllReset | kPpllSleep));
    for (int i = 0; i < 20000; ++i) rad_mb();
    w_pll(r->mmio, kPllVclkEcpCntl, (r_pll(r->mmio, kPllVclkEcpCntl) & ~3u) | 3u); // VCLK_SRC_PPLL_CLK

    // 5. Program 8-bit linear RAMDAC gamma palette (256 entries) & enable primary CRT DAC.
    w32(r->mmio, kRegDacCntl, kDac8BitEn | kDacVgaAdrEn | kDacMaskAll);
    w32(r->mmio, kRegPaletteIndex, 0u);
    for (uint32_t i = 0; i < 256u; ++i) {
        w32(r->mmio, kRegPaletteData, (i << 16) | (i << 8) | i);
    }

    // 6. Enable CRTC1 32bpp xRGB8888 native mode and unblank CRT output.
    uint32_t gen = kCrtcPixWidth32 | kCrtcExtDispEn | kCrtcEn;
    if (r->cursor_visible) gen |= kCrtcCurEn;
    w32(r->mmio, kRegCrtcGenCntl, gen);
    w32(r->mmio, kRegCrtcExtCntl, kCrtcVgaAtiLinear | kCrtcXcrtCntEn | kCrtcCrtOn);

    r->base.width    = width;
    r->base.height   = height;
    r->base.pitch    = pitch_px * 4u;
    r->base.bpp      = 32u;
    r->base.fb_bytes = fb_bytes;
    r->scanout_vram_off = 0u;
    radeon_init_2d(r);
    return true;
}

// Built-in 16x16 arrow cursor (1=black outline, 2=white fill, .=transparent)
constexpr const char* kRadArrow16[16] = {
    "1...............",
    "11..............",
    "121.............",
    "1221............",
    "12221...........",
    "122221..........",
    "1222221.........",
    "12222221........",
    "122222221.......",
    "1222222221......",
    "12222211111.....",
    "1221221.........",
    "121.1221........",
    "11..1221........",
    "1....1221.......",
    ".....111........",
};

bool radeon_hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    if (!r->base.pixels || r->base.vram_bytes < 16384u) return false;
    const uint32_t cur_off = static_cast<uint32_t>((r->base.vram_bytes - 4096u) & ~0xFFFu);
    auto* dst = reinterpret_cast<volatile uint8_t*>(r->base.pixels) + cur_off;

    // RV100 CRTC1 2bpp mono cursor (64x64, 16 bytes/row: 8B AND mask + 8B XOR color, LSB-first).
    // AND=1,XOR=0 -> transparent; AND=0,XOR=0 -> CUR_CLR0 (black); AND=0,XOR=1 -> CUR_CLR1 (white).
    for (uint32_t y = 0; y < 64u; ++y) {
        uint8_t and_m[8];
        uint8_t xor_m[8]{};
        for (uint32_t b = 0; b < 8u; ++b) and_m[b] = 0xFFu;
        for (uint32_t x = 0; x < 64u; ++x) {
            int kind = 0; // 0=transparent, 1=black, 2=white
            if (argb64x64 != nullptr) {
                const uint32_t px = argb64x64[y * 64u + x];
                if ((px >> 24) >= 128u) {
                    const uint32_t lum = ((px >> 16) & 0xFFu) + ((px >> 8) & 0xFFu) + (px & 0xFFu);
                    kind = (lum >= 384u) ? 2 : 1;
                }
            } else if (y < 16u && x < 16u) {
                const char c = kRadArrow16[y][x];
                if (c == '1') kind = 1;
                else if (c == '2') kind = 2;
            }
            if (kind != 0) {
                const uint8_t bit = static_cast<uint8_t>(1u << (x & 7u));
                and_m[x >> 3] &= static_cast<uint8_t>(~bit);
                if (kind == 2) xor_m[x >> 3] |= bit;
            }
        }
        for (uint32_t b = 0; b < 8u; ++b) {
            dst[y * 16u + b]      = and_m[b];
            dst[y * 16u + 8u + b] = xor_m[b];
        }
    }
    rad_mb();

    w32(r->mmio, kRegCurClr0, 0x00000000u);
    w32(r->mmio, kRegCurClr1, 0x00FFFFFFu);
    w32(r->mmio, kRegCurOffset, cur_off);
    r->cursor_vram_off = cur_off;
    r->cursor_hot_x = hot_x < 64u ? hot_x : 0u;
    r->cursor_hot_y = hot_y < 64u ? hot_y : 0u;
    r->cursor_ready = true;
    return true;
}

bool radeon_hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    if (!r->cursor_ready) return false;
    int32_t px = x - static_cast<int32_t>(r->cursor_hot_x);
    int32_t py = y - static_cast<int32_t>(r->cursor_hot_y);
    uint32_t ox = 0, oy = 0;
    if (px < 0) { ox = static_cast<uint32_t>(-px < 64 ? -px : 63); px = 0; }
    if (py < 0) { oy = static_cast<uint32_t>(-py < 64 ? -py : 63); py = 0; }

    w32(r->mmio, kRegCurOffset, r->cursor_vram_off | (1u << 31)); // Lock cursor during pos update
    w32(r->mmio, kRegCurHorzVertOff, (ox << 16) | oy);
    w32(r->mmio, kRegCurHorzVertPosn, (static_cast<uint32_t>(px) << 16) | static_cast<uint32_t>(py));
    w32(r->mmio, kRegCurOffset, r->cursor_vram_off);

    uint32_t gen = r32(r->mmio, kRegCrtcGenCntl);
    if (visible) gen |= kCrtcCurEn;
    else gen &= ~kCrtcCurEn;
    w32(r->mmio, kRegCrtcGenCntl, gen);
    r->cursor_visible = visible;
    return true;
}

inline uint32_t f32_to_u32(float f) {
    union { float fv; uint32_t uv; } u;
    u.fv = f;
    return u.uv;
}

inline uint32_t rad_log2(uint32_t v) {
    uint32_t l = 0;
    while (v > 1u) { v >>= 1; ++l; }
    return l;
}

void radeon_hw_set_3d_state(FbDev* self, uint32_t state_flags,
                            uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    r->state_flags = state_flags;
    r->sc_x = sx; r->sc_y = sy; r->sc_w = sw; r->sc_h = sh;
}

bool radeon_hw_clear_z16(FbDev* self, uint32_t z_vram_off, uint32_t pitch_px,
                         uint32_t w, uint32_t h, uint16_t z16) {
    if (w == 0 || h == 0) return true;
    auto* r = reinterpret_cast<RadeonDev*>(self);
    radeon_wait_fifo(r->mmio, 6u);
    const uint32_t pitch_64b = ((pitch_px * 2u) + 63u) >> 6;
    const uint32_t off_1k    = (r->mc_fb_base + z_vram_off) >> 10;
    w32(r->mmio, kRegDpGuiMasterCntl,
        kGmcDstPitchOffCntl | kGmcDst16Bpp | kGmcBrushSolidColor |
        kGmcRop3PatCopy | kGmcClrCmpCntlDis | kGmcAuxClipDis);
    w32(r->mmio, kRegDstPitchOffset, (pitch_64b << 22) | (off_1k & 0x3FFFFFu));
    w32(r->mmio, kRegDpBrushFrgdClr, static_cast<uint32_t>(z16));
    w32(r->mmio, kRegDpCntl, 3u);
    w32(r->mmio, kRegDstYX, 0u);
    w32(r->mmio, kRegDstHeightWidth, (h << 16) | (w & 0xFFFFu));
    radeon_wait_idle(self);
    return true;
}

void radeon_setup_3d_target(RadeonDev* r, uint32_t dst_vram_off, uint32_t pitch_px,
                            uint32_t z_vram_off, bool z_write, bool textured) {
    const uint32_t st = r->state_flags;
    const bool blend_on = (st & (abi::k3dStateBlend | abi::k3dStateBlendAdd | abi::k3dStateBlendMul)) != 0u;
    const bool z_on = (z_vram_off != 0u);
    uint32_t rb_cntl = (6u << 10) | (1u << 18); // ARGB8888 | ROP_ENABLE
    if (z_on) rb_cntl |= (1u << 14);            // Z_ENABLE
    if (blend_on) rb_cntl |= (1u << 17);        // ALPHA_BLEND_ENABLE

    uint32_t zst = 0u; // Z16 format
    if (z_on) {
        const uint32_t zfunc = ((st & abi::k3dStateDepthLeq) != 0u) ? 3u : 1u; // LEQUAL : LESS
        zst |= (zfunc << 4);
        if (z_write) zst |= (1u << 30);
    }

    uint32_t bcntl = 0x00010000u; // SRC=ONE, DST=ZERO
    if (st & abi::k3dStateBlendAdd)      bcntl = (1u << 16) | (1u << 24); // ONE / ONE
    else if (st & abi::k3dStateBlendMul) bcntl = (8u << 16) | (0u << 24); // DST_COLOR / ZERO
    else if (st & abi::k3dStateBlend)    bcntl = (4u << 16) | (5u << 24); // SRC_ALPHA / INV_SRC_ALPHA

    const bool sc_on = ((st & abi::k3dStateScissor) != 0u) && r->sc_w > 0u && r->sc_h > 0u;
    const uint32_t sx = sc_on ? r->sc_x : 0u;
    const uint32_t sy = sc_on ? r->sc_y : 0u;
    const uint32_t sw = sc_on ? r->sc_w : (r->base.width ? r->base.width : 1024u);
    const uint32_t sh = sc_on ? r->sc_h : (r->base.height ? r->base.height : 768u);

    radeon_wait_fifo(r->mmio, 16u);
    w32(r->mmio, kRegRb3dCntl, rb_cntl);
    w32(r->mmio, kRegRb3dColorOffset, (r->mc_fb_base + dst_vram_off) & ~0xFFu);
    w32(r->mmio, kRegRb3dColorPitch, pitch_px);
    if (z_on) {
        w32(r->mmio, kRegRb3dDepthOffset, (r->mc_fb_base + z_vram_off) & ~0xFFu);
        w32(r->mmio, kRegRb3dDepthPitch, pitch_px);
    }
    w32(r->mmio, kRegRb3dZStencilCntl, zst);
    w32(r->mmio, kRegRb3dBlendCntl, bcntl);
    w32(r->mmio, kRegRb3dPlaneMask, 0xFFFFFFFFu);
    w32(r->mmio, kRegRb3dRopCntl, 0x00000C00u);
    w32(r->mmio, kRegReTopLeft, (sy << 16) | (sx & 0xFFFFu));
    w32(r->mmio, kRegReWidthHeight, (((sh - 1u) & 0xFFFFu) << 16) | ((sw - 1u) & 0xFFFFu));
    w32(r->mmio, kRegSeCntl, 0x0003C006u); // FFACE/BFACE SOLID | GOURAUD | OGL CENTER | PERSP
    w32(r->mmio, kRegPpCntl, textured ? ((1u << 4) | (1u << 12)) : 0u);
    if (!textured) {
        w32(r->mmio, kRegPpTxCBlend0, 0x00000008u); // Diffuse color pass-through
        w32(r->mmio, kRegPpTxABlend0, 0x00000004u); // Diffuse alpha pass-through
    }
}

void radeon_flush_3d(RadeonDev* r) {
    w32(r->mmio, kRegRb3dDstCacheCtl, 0x0Au);
    for (uint32_t spin = 0; spin < 10000u && (r32(r->mmio, kRegRb3dDstCacheCtl) & 0x08u) != 0u; ++spin) {}
    radeon_wait_idle(&r->base);
}

bool radeon_hw_draw_gouraud_tri(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                                uint32_t z_vram_off, bool z_write,
                                int32_t x0, int32_t y0, int32_t z0, uint32_t rgb0,
                                int32_t x1, int32_t y1, int32_t z1, uint32_t rgb1,
                                int32_t x2, int32_t y2, int32_t z2, uint32_t rgb2) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    radeon_setup_3d_target(r, dst_vram_off, pitch_px, z_vram_off, z_write, false);

    radeon_wait_fifo(r->mmio, 18u);
    w32(r->mmio, kRegSeVtxFmt, 0x00000017u); // XY | Z | W0 | FPK_DIFFUSE
    w32(r->mmio, kRegSeVfCntl, 0x00030034u); // TRI_LIST | WALK_RING | 3 verts

    auto emit_v = [&](int32_t vx, int32_t vy, int32_t vz, uint32_t argb) {
        const float zf = static_cast<float>(vz < 0 ? 0 : (vz > 65535 ? 65535 : vz)) * (1.0f / 65535.0f);
        w32(r->mmio, kRegSePortData0, f32_to_u32(static_cast<float>(vx)));
        w32(r->mmio, kRegSePortData0, f32_to_u32(static_cast<float>(vy)));
        w32(r->mmio, kRegSePortData0, f32_to_u32(zf));
        w32(r->mmio, kRegSePortData0, f32_to_u32(1.0f));
        w32(r->mmio, kRegSePortData0, (argb & 0xFF000000u) ? argb : (0xFF000000u | argb));
    };
    emit_v(x0, y0, z0, rgb0);
    emit_v(x1, y1, z1, rgb1);
    emit_v(x2, y2, z2, rgb2);
    radeon_flush_3d(r);
    return true;
}

bool radeon_hw_draw_tex_tri(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                            uint32_t z_vram_off, bool z_write,
                            uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                            int32_t x0, int32_t y0, int32_t z0, uint32_t rgb0, int32_t u0, int32_t v0, int32_t q0,
                            int32_t x1, int32_t y1, int32_t z1, uint32_t rgb1, int32_t u1, int32_t v1, int32_t q1,
                            int32_t x2, int32_t y2, int32_t z2, uint32_t rgb2, int32_t u2, int32_t v2, int32_t q2) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    if (tex_w == 0 || tex_h == 0) return false;
    radeon_setup_3d_target(r, dst_vram_off, pitch_px, z_vram_off, z_write, true);

    radeon_wait_fifo(r->mmio, 28u);
    w32(r->mmio, kRegPpTxFilter0, 0x00000000u);
    w32(r->mmio, kRegPpTxFormat0, 0x00000006u | (rad_log2(tex_w) << 16) | (rad_log2(tex_h) << 20));
    w32(r->mmio, kRegPpTxOffset0, (r->mc_fb_base + tex_vram_off) & ~0x1Fu);
    w32(r->mmio, kRegPpTexSize0, ((tex_h - 1u) << 16) | (tex_w - 1u));
    w32(r->mmio, kRegPpTexPitch0, (tex_w * 4u) >= 32u ? (tex_w * 4u - 32u) : 0u);
    w32(r->mmio, kRegPpTxCBlend0, 0x00000104u); // TEX0 * DIFFUSE
    w32(r->mmio, kRegPpTxABlend0, 0x00000044u); // TEX0_ALPHA * DIFFUSE_ALPHA

    w32(r->mmio, kRegSeVtxFmt, 0x00000117u); // XY | Z | W0 | FPK_DIFFUSE | ST0
    w32(r->mmio, kRegSeVfCntl, 0x00030034u); // TRI_LIST | WALK_RING | 3 verts

    const float inv_65536 = 1.0f / 65536.0f;
    auto emit_tv = [&](int32_t vx, int32_t vy, int32_t vz, uint32_t argb, int32_t u, int32_t v, int32_t q) {
        const float zf = static_cast<float>(vz < 0 ? 0 : (vz > 65535 ? 65535 : vz)) * (1.0f / 65535.0f);
        const float wf = (q > 0) ? (static_cast<float>(q) * inv_65536) : 1.0f;
        const float sf = static_cast<float>(u) * inv_65536;
        const float tf = static_cast<float>(v) * inv_65536;
        w32(r->mmio, kRegSePortData0, f32_to_u32(static_cast<float>(vx)));
        w32(r->mmio, kRegSePortData0, f32_to_u32(static_cast<float>(vy)));
        w32(r->mmio, kRegSePortData0, f32_to_u32(zf));
        w32(r->mmio, kRegSePortData0, f32_to_u32(wf));
        w32(r->mmio, kRegSePortData0, (argb & 0xFF000000u) ? argb : (0xFF000000u | argb));
        w32(r->mmio, kRegSePortData0, f32_to_u32(sf));
        w32(r->mmio, kRegSePortData0, f32_to_u32(tf));
    };
    emit_tv(x0, y0, z0, rgb0, u0, v0, q0);
    emit_tv(x1, y1, z1, rgb1, u1, v1, q1);
    emit_tv(x2, y2, z2, rgb2, u2, v2, q2);
    radeon_flush_3d(r);
    return true;
}

} // namespace

FbDev* probe_ati_radeon_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.mmio_va == 0 || pinfo.mmio2_va == 0) return nullptr;

    RadeonDev& r = g_radeon;
    r = RadeonDev{};
    r.mmio = static_cast<uintptr_t>(pinfo.mmio2_va);
    r.device_id = pinfo.device;

    // Read internal memory controller framebuffer base (MC_FB_LOCATION[15:0] << 16) & VRAM size.
    const uint32_t mc_loc = r32(r.mmio, kRegMcFbLocation);
    r.mc_fb_base = (mc_loc & 0xFFFFu) << 16;
    const uint32_t hw_mem = r32(r.mmio, kRegConfigMemSize);
    size_t vram = 16u * 1024u * 1024u;
    if (hw_mem >= 4u * 1024u * 1024u && hw_mem < vram) vram = hw_mem;
    if (pinfo.bar0_size != 0 && pinfo.bar0_size < vram) vram = pinfo.bar0_size;

    r.base.name           = (pinfo.device == abi::kPciDevAtiRv200) ? "ati-rv200"
                          : "ati-rv100";
    r.base.hw_present     = true;
    r.base.hw_2d_accel    = true;
    r.base.hw_3d_accel    = true;
    r.base.hw_cursor      = true;
    r.base.pixels         = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(pinfo.mmio_va));
    r.base.vram_bytes     = vram;
    r.base.hw_fill_rect   = radeon_hw_fill_rect;
    r.base.hw_blit_2d     = radeon_hw_blit_2d;
    r.base.hw_set_mode    = radeon_hw_set_mode;
    r.base.hw_set_scanout = radeon_hw_set_scanout;
    r.base.hw_wait_idle   = radeon_wait_idle;
    r.base.hw_clear_z16   = radeon_hw_clear_z16;
    r.base.hw_draw_gouraud_tri = radeon_hw_draw_gouraud_tri;
    r.base.hw_draw_tex_tri     = radeon_hw_draw_tex_tri;
    r.base.hw_set_3d_state     = radeon_hw_set_3d_state;
    r.base.hw_cursor_set  = radeon_hw_cursor_set;
    r.base.hw_cursor_move = radeon_hw_cursor_move;

    // Allocate 16 KiB contiguous <4 GiB DMA memory for the CP bus-mastering ring buffer.
    // Activates automatically if CP microcode is already running; otherwise uses MMIO FIFO.
    uint64_t dma_pa = 0;
    abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, radeon_dma_va_base(), 16384u, 0, 132);
    dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    if (usr::ring_call(ring, dma_sqe) == 0 && dma_pa != 0 && dma_pa + 16384u <= 0x100000000ULL) {
        r.cp_dma_va = radeon_dma_va_base();
        r.cp_dma_pa = static_cast<uint32_t>(dma_pa);
        auto* z = reinterpret_cast<uint8_t*>(r.cp_dma_va);
        for (size_t i = 0; i < 16384u; ++i) z[i] = 0;
        if ((r32(r.mmio, kRegCpCsqCntl) & 0xF0000000u) != 0u) {
            w32(r.mmio, kRegCpRbBase, r.cp_dma_pa);
            w32(r.mmio, kRegCpRbCntl, 10u); // log2(2048) - 1 = 10
            w32(r.mmio, kRegCpRbRptrAddr, r.cp_dma_pa + kCpRingDwords * 4u);
            w32(r.mmio, kRegCpRbWptr, 0u);
            r.cp_wptr = 0u;
            r.cp_enabled = true;
            radeon_cp_emit_reg(&r, kRegDpWriteMask, 0xFFFFFFFFu);
            radeon_cp_flush(&r);
        }
    }

    // Probe monitor native resolution via I2C DDC2 / VESA EDID 1.3 (GPIO_VGA_DDC).
    uint32_t pref_w = 1024u, pref_h = 768u;
    if (radeon_read_edid(r.mmio, &r.edid_w, &r.edid_h)) {
        for (const auto& cand : kRadeonModes) {
            if (cand.width == r.edid_w && cand.height == r.edid_h) {
                pref_w = cand.width;
                pref_h = cand.height;
                break;
            }
        }
    }

    // Adopt firmware/bootloader 32bpp mode if already active; otherwise natively modeset EDID/1024x768.
    abi::FbBootInfo binfo{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&binfo),
                                           sizeof(binfo), 6, 111)) == 0 &&
        binfo.present && binfo.width > 0 && binfo.height > 0 && binfo.bpp == 32u) {
        r.base.width    = binfo.width;
        r.base.height   = binfo.height;
        r.base.pitch    = binfo.pitch;
        r.base.bpp      = binfo.bpp;
        r.base.fb_bytes = static_cast<size_t>(binfo.pitch) * binfo.height;
        radeon_init_2d(&r);
        return &r.base;
    }

    if (!radeon_hw_set_mode(&r.base, pref_w, pref_h, 32u)) return nullptr;
    return &r.base;
}

} // namespace fb
