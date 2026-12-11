#include "drivers/fb_drv.h"

// Native Matrox MGA (G200 / G400 / G450 / G550) KMS Modesetting & Hardware 2D Acceleration Driver.
// Register layout & sequences verified against Linux matroxfb_accel.c, mgag200_mode.c, and mga_drv.h.
// BAR0 = VRAM linear framebuffer aperture (up to 16 MiB mapped); BAR1 = 16 KiB MMIO control registers
// (0x0000..0x1BFF ILOAD/DMAWIN, 0x1C00..0x1DFF 2D/3D Drawing Engine, 0x1E00..0x1FFF Status/WARP,
//  0x1FC0..0x1FDF VGA/CRTC/CRTCEXT, 0x2CB4..0x2CB8 SRCORG/DSTORG, 0x3C00..0x3C0F MGA1064 RAMDAC).

namespace fb {
namespace {

// --- MMIO Register Offsets (BAR1) ---
constexpr uintptr_t kMgaIload       = 0x0000; // Pseudo-DMA / ILOAD aperture (also 3D DMAWIN)
constexpr uintptr_t kMgaDwgCtl      = 0x1C00; // Drawing Control
constexpr uintptr_t kMgaMAccess     = 0x1C04; // Memory Access (pixel depth)
constexpr uintptr_t kMgaPlnWt       = 0x1C1C; // Plane Write Mask
constexpr uintptr_t kMgaBCol        = 0x1C20; // Background Color
constexpr uintptr_t kMgaFCol        = 0x1C24; // Foreground Color
constexpr uintptr_t kMgaSgn         = 0x1C58; // Sign register (blit / trapezoid edge signs)
constexpr uintptr_t kMgaAr0         = 0x1C60; // Address Register 0 (trap dyL)
constexpr uintptr_t kMgaAr1         = 0x1C64; // Address Register 1 (trap errL)
constexpr uintptr_t kMgaAr2         = 0x1C68; // Address Register 2 (trap -|dxL|)
constexpr uintptr_t kMgaAr3         = 0x1C6C; // Address Register 3
constexpr uintptr_t kMgaAr4         = 0x1C70; // Address Register 4 (trap errR)
constexpr uintptr_t kMgaAr5         = 0x1C74; // Address Register 5 (source pitch / trap -|dxR|)
constexpr uintptr_t kMgaAr6         = 0x1C78; // Address Register 6 (trap dyR)
constexpr uintptr_t kMgaCxBndry     = 0x1C80; // Clipping X Boundary
constexpr uintptr_t kMgaFxBndry     = 0x1C84; // Fill X Boundary
constexpr uintptr_t kMgaYDstLen     = 0x1C88; // Y Destination & Length
constexpr uintptr_t kMgaPitch       = 0x1C8C; // Destination Pitch (in pixels)
constexpr uintptr_t kMgaYDstOrg     = 0x1C94; // Y Destination Origin (legacy)
constexpr uintptr_t kMgaYTop        = 0x1C98; // Clipping Y Top
constexpr uintptr_t kMgaYBot        = 0x1C9C; // Clipping Y Bottom
constexpr uintptr_t kMgaFxLeft      = 0x1CA8; // Trapezoid Left X (signed 16-bit)
constexpr uintptr_t kMgaFxRight     = 0x1CAC; // Trapezoid Right X (signed 16-bit)
constexpr uintptr_t kMgaDr4         = 0x1CD0; // Gouraud Red start (s8.15)
constexpr uintptr_t kMgaDr6         = 0x1CD8; // Gouraud Red dX (s8.15)
constexpr uintptr_t kMgaDr7         = 0x1CDC; // Gouraud Red dY (s8.15)
constexpr uintptr_t kMgaDr8         = 0x1CE0; // Gouraud Green start (s8.15)
constexpr uintptr_t kMgaDr10        = 0x1CE8; // Gouraud Green dX (s8.15)
constexpr uintptr_t kMgaDr11        = 0x1CEC; // Gouraud Green dY (s8.15)
constexpr uintptr_t kMgaDr12        = 0x1CF0; // Gouraud Blue start (s8.15)
constexpr uintptr_t kMgaFogCol      = 0x1CF4; // Fog color
constexpr uintptr_t kMgaDr14        = 0x1CF8; // Gouraud Blue dX (s8.15)
constexpr uintptr_t kMgaDr15        = 0x1CFC; // Gouraud Blue dY (s8.15)
constexpr uintptr_t kMgaWFlag       = 0x1DC4; // WARP / 3D flag register 0
constexpr uintptr_t kMgaWFlag1      = 0x1DE0; // WARP / 3D flag register 1 (G400)
constexpr uintptr_t kMgaExec        = 0x0100; // OR with drawing register to trigger execution

constexpr uintptr_t kMgaFifoStatus  = 0x1E10; // Low 8 bits = free FIFO slots
constexpr uintptr_t kMgaStatus      = 0x1E14; // Bit 16 (0x10000) = Drawing Engine Busy
constexpr uintptr_t kMgaOpMode      = 0x1E54; // Operating Mode / Endian Swapper

// VGA / CRTC / CRTCEXT / RAMDAC registers (MMIO mapped inside BAR1)
constexpr uintptr_t kMgaMiscOut     = 0x1FC2;
constexpr uintptr_t kMgaSeqIndex    = 0x1FC4;
constexpr uintptr_t kMgaSeqData     = 0x1FC5;
constexpr uintptr_t kMgaMiscIn      = 0x1FCC;
constexpr uintptr_t kMgaCrtcIndex   = 0x1FD4;
constexpr uintptr_t kMgaCrtcData    = 0x1FD5;
constexpr uintptr_t kMgaInsts1      = 0x1FDA;
constexpr uintptr_t kMgaExtVgaIdx   = 0x1FDE;
constexpr uintptr_t kMgaExtVgaData  = 0x1FDF;

// G200 / G400 / G550 linear VRAM origin & 3D alpha/stencil control registers
constexpr uintptr_t kMgaAlphaCtrl   = 0x2C7C;
constexpr uintptr_t kMgaSrcOrg      = 0x2CB4;
constexpr uintptr_t kMgaDstOrg      = 0x2CB8;
constexpr uintptr_t kMgaStencil     = 0x2CC8;
constexpr uintptr_t kMgaStencilCtl  = 0x2CCC;

// MGA1064 integrated RAMDAC (indexed via 0x3C00 / 0x3C0A)
constexpr uintptr_t kMgaDacIdx      = 0x3C00;
constexpr uintptr_t kMgaDacData     = 0x3C0A;
constexpr uint8_t   kDacXMulCtrl    = 0x19;
constexpr uint8_t   kDacXPixPllCM   = 0x4C;
constexpr uint8_t   kDacXPixPllCN   = 0x4D;
constexpr uint8_t   kDacXPixPllCP   = 0x4E;

// DWGCTL flags (matroxfb_base.h / mgaregs.h)
constexpr uint32_t kDwgTrap         = 0x00000004u;
constexpr uint32_t kDwgTexTrap      = 0x00000006u; // DC_opcod_texture_trap
constexpr uint32_t kDwgBitBlt       = 0x00000008u;

// Matrox G200/G400 Texture Mapping Unit (TMU) registers (mgaregs.h)
constexpr uintptr_t kMgaTmr0        = 0x2C00; // d(s/w)/dx (signed 12.20)
constexpr uintptr_t kMgaTmr1        = 0x2C04; // d(s/w)/dy
constexpr uintptr_t kMgaTmr2        = 0x2C08; // d(t/w)/dx
constexpr uintptr_t kMgaTmr3        = 0x2C0C; // d(t/w)/dy
constexpr uintptr_t kMgaTmr4        = 0x2C10; // d(1/w)/dx
constexpr uintptr_t kMgaTmr5        = 0x2C14; // d(1/w)/dy
constexpr uintptr_t kMgaTmr6        = 0x2C18; // s/w start
constexpr uintptr_t kMgaTmr7        = 0x2C1C; // t/w start
constexpr uintptr_t kMgaTmr8        = 0x2C20; // 1/w start
constexpr uintptr_t kMgaTexOrg      = 0x2C24;
constexpr uintptr_t kMgaTexWidth    = 0x2C28;
constexpr uintptr_t kMgaTexHeight   = 0x2C2C;
constexpr uintptr_t kMgaTexCtl      = 0x2C30;
constexpr uintptr_t kMgaTexTrans    = 0x2C34;
constexpr uintptr_t kMgaTexTransHi  = 0x2C38;
constexpr uintptr_t kMgaTexCtl2     = 0x2C3C;
constexpr uintptr_t kMgaTexFilter   = 0x2C58;
constexpr uintptr_t kMgaTexBorder   = 0x2C5C;
constexpr uintptr_t kMgaTexOrg1     = 0x2CA4;
constexpr uintptr_t kMgaTexOrg2     = 0x2CA8;
constexpr uintptr_t kMgaTexOrg3     = 0x2CAC;
constexpr uintptr_t kMgaTexOrg4     = 0x2CB0;
constexpr uintptr_t kMgaTDualStage0 = 0x2CF8;
constexpr uintptr_t kMgaTDualStage1 = 0x2CFC;
constexpr uint32_t kDwgILoad        = 0x00000009u;
constexpr uint32_t kDwgAtypeI       = 0x00000070u; // Gouraud-interpolated RGB, no Z-compare
constexpr uint32_t kDwgLinear       = 0x00000080u;
constexpr uint32_t kDwgSolid        = 0x00000800u;
constexpr uint32_t kDwgArZero       = 0x00001000u;
constexpr uint32_t kDwgSgnZero      = 0x00002000u;
constexpr uint32_t kDwgShiftZero    = 0x00004000u;
constexpr uint32_t kDwgReplace      = 0x000C0000u;
constexpr uint32_t kDwgBfCol        = 0x04000000u;
constexpr uint32_t kDwgBMonoWf      = 0x08000000u;

struct MgaDev {
    FbDev     base;
    uintptr_t mmio = 0;
    uint16_t  device_id = 0;
    uint32_t  scanout_vram_off = 0;
    uint32_t  cur_pitch_px = 0;
};

MgaDev g_mga{};

inline void mga_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint8_t r8(uintptr_t mmio, uintptr_t off) {
    return *reinterpret_cast<volatile uint8_t*>(mmio + off);
}
inline uint32_t r32(uintptr_t mmio, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(mmio + off));
}
inline void w8(uintptr_t mmio, uintptr_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(mmio + off) = v;
    mga_mb();
}
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
    mga_mb();
}
inline void w32_fast(uintptr_t mmio, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
}

inline uint8_t r_crtc(uintptr_t mmio, uint8_t idx) {
    w8(mmio, kMgaCrtcIndex, idx);
    return r8(mmio, kMgaCrtcData);
}
inline void w_crtc(uintptr_t mmio, uint8_t idx, uint8_t val) {
    w8(mmio, kMgaCrtcIndex, idx);
    w8(mmio, kMgaCrtcData, val);
}
inline uint8_t r_ecrt(uintptr_t mmio, uint8_t idx) {
    w8(mmio, kMgaExtVgaIdx, idx);
    return r8(mmio, kMgaExtVgaData);
}
inline void w_ecrt(uintptr_t mmio, uint8_t idx, uint8_t val) {
    w8(mmio, kMgaExtVgaIdx, idx);
    w8(mmio, kMgaExtVgaData, val);
}
inline void w_seq(uintptr_t mmio, uint8_t idx, uint8_t val) {
    w8(mmio, kMgaSeqIndex, idx);
    w8(mmio, kMgaSeqData, val);
}
inline void w_dac(uintptr_t mmio, uint8_t idx, uint8_t val) {
    w8(mmio, kMgaDacIdx, idx);
    w8(mmio, kMgaDacData, val);
}

inline void mga_fifo(uintptr_t mmio, uint32_t slots) {
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(mmio, kMgaFifoStatus) & 0xFFu) >= slots) return;
    }
}

void mga_wait_idle_mmio(uintptr_t mmio) {
    (void)r32(mmio, kMgaStatus);
    for (uint32_t spin = 0; spin < 1000000u; ++spin) {
        if ((r32(mmio, kMgaStatus) & 0x10000u) == 0u) return;
    }
}

void mga_wait_idle(FbDev* self) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    mga_wait_idle_mmio(m->mmio);
}

void mga_init_2d(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    const uint32_t max_x = (m->base.width > 0) ? (m->base.width - 1u) : 0x0FFFu;
    const uint32_t max_y = (m->base.height > 0 && m->cur_pitch_px > 0)
        ? ((m->base.height - 1u) * m->cur_pitch_px) : 0x01FFFFFFu;
    mga_wait_idle_mmio(mmio);
    mga_fifo(mmio, 16);
    w32(mmio, kMgaPitch, m->cur_pitch_px);
    w32(mmio, kMgaYDstOrg, 0u);
    w32(mmio, kMgaPlnWt, 0xFFFFFFFFu);
    w32(mmio, kMgaSrcOrg, 0u);
    w32(mmio, kMgaDstOrg, 0u);
    w32(mmio, kMgaOpMode, 0x00000004u); // Little-endian DMA_BLIT
    w32(mmio, kMgaCxBndry, (max_x << 16) | 0u);
    w32(mmio, kMgaYTop, 0u);
    w32(mmio, kMgaYBot, max_y);
    w32(mmio, kMgaMAccess, 0x00000002u); // 32-bpp (PW32)
    w32(mmio, kMgaFogCol, 0u);
    w32(mmio, kMgaWFlag, 0u);
    if (m->device_id != abi::kPciDevMatroxG200) {
        w32(mmio, kMgaWFlag1, 0u);
        w32(mmio, kMgaStencil, 0u);
        w32(mmio, kMgaStencilCtl, 0u);
    }
}

// --- Hardware KMS Modesetting (CRTC + CRTCEXT + MGA1064 Pixel PLL C) ---

struct VesaMode {
    uint32_t w, h, pixclk_khz;
    uint32_t hsync_start, hsync_end, htotal;
    uint32_t vsync_start, vsync_end, vtotal;
    bool nhsync, nvsync;
};

constexpr VesaMode kVesaModes[] = {
    {  640,  480,  25175,  656,  752,  800,  490,  492,  525, true,  true  },
    {  800,  600,  40000,  840,  968, 1056,  601,  605,  628, false, false },
    { 1024,  768,  65000, 1048, 1184, 1344,  771,  777,  806, true,  true  },
    { 1280, 1024, 108000, 1328, 1440, 1688, 1025, 1028, 1066, false, false },
};

void mga_program_pixpllc(MgaDev* m, uint32_t clock_khz) {
    // G400/G450/G550 reference clock = 27.0 MHz; G200 = 14.318 MHz (mgag200_g200.c).
    const uint32_t ref_clk = (m->device_id == abi::kPciDevMatroxG200) ? 14318u : 27000u;
    const uint32_t vco_min = 50000u;
    uint32_t testp = 0;
    while (testp < 8u && (clock_khz * (testp + 1u)) < vco_min) {
        testp = (testp << 1) | 1u;
    }
    const uint32_t p = testp + 1u;
    const uint32_t target_vco = clock_khz * p;
    uint32_t best_delta = 0xFFFFFFFFu;
    uint32_t best_m = 1u, best_n = 8u;
    for (uint32_t tm = 1u; tm <= 31u; ++tm) {
        for (uint32_t tn = 7u; tn <= 127u; ++tn) {
            const uint32_t fvco = (ref_clk * (tn + 1u)) / (tm + 1u);
            const uint32_t d = (fvco >= target_vco) ? (fvco - target_vco) : (target_vco - fvco);
            if (d < best_delta) {
                best_delta = d;
                best_m = tm + 1u;
                best_n = tn + 1u;
            }
        }
    }
    const uint32_t fvco = (ref_clk * best_n) / best_m;
    uint8_t s = 3u;
    if (fvco < 100000u) s = 0u;
    else if (fvco < 140000u) s = 1u;
    else if (fvco < 180000u) s = 2u;

    uint8_t misc = r8(m->mmio, kMgaMiscIn);
    misc = static_cast<uint8_t>((misc & ~0x0Cu) | 0x08u); // Select MGA Pixel PLL C
    w8(m->mmio, kMgaMiscOut, misc);

    w_dac(m->mmio, kDacXPixPllCM, static_cast<uint8_t>(best_m - 1u));
    w_dac(m->mmio, kDacXPixPllCN, static_cast<uint8_t>(best_n - 1u));
    w_dac(m->mmio, kDacXPixPllCP, static_cast<uint8_t>((s << 3) | (p - 1u)));
}

bool mga_hw_set_scanout(FbDev* self, uint32_t vram_off) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (vram_off >= m->base.vram_bytes) return false;
    mga_wait_idle_mmio(m->mmio);
    if (vram_off != m->scanout_vram_off) {
        // Wait briefly for vertical retrace (INSTS1 bit 3) for tear-free page flip.
        for (uint32_t spin = 0; spin < 100000u; ++spin) {
            if ((r8(m->mmio, kMgaInsts1) & 0x08u) != 0u) break;
        }
    }
    // mgag200_set_startadd(): startadd = byte_offset / 8; CRTCEXT0 written last to latch.
    const uint32_t startadd = vram_off / 8u;
    const uint8_t crtcc = static_cast<uint8_t>((startadd >> 8) & 0xFFu);
    const uint8_t crtcd = static_cast<uint8_t>(startadd & 0xFFu);
    uint8_t crtcext0 = r_ecrt(m->mmio, 0x00);
    crtcext0 &= 0xB0u;
    crtcext0 |= static_cast<uint8_t>(((startadd >> 14) & 0x40u) | ((startadd >> 16) & 0x0Fu));
    w_crtc(m->mmio, 0x0C, crtcc);
    w_crtc(m->mmio, 0x0D, crtcd);
    w_ecrt(m->mmio, 0x00, crtcext0);
    m->scanout_vram_off = vram_off;
    return true;
}

bool mga_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (bpp != 32u) return false;
    // If already in the requested mode, just ensure scanout origin & 2D engine are synced.
    if (m->base.width == width && m->base.height == height && m->base.bpp == bpp) {
        mga_init_2d(m);
        return true;
    }
    const VesaMode* mode = nullptr;
    for (const auto& vm : kVesaModes) {
        if (vm.w == width && vm.h == height) { mode = &vm; break; }
    }
    if (!mode) return false;

    const uintptr_t mmio = m->mmio;
    mga_wait_idle_mmio(mmio);

    // Unlock CRTC 0..7
    w_seq(mmio, 0x02, 0x0Fu);
    w_seq(mmio, 0x03, 0x00u);
    w_seq(mmio, 0x04, 0x0Eu);
    uint8_t crtc11 = r_crtc(mmio, 0x11);
    w_crtc(mmio, 0x11, static_cast<uint8_t>(crtc11 & ~0x80u));

    uint32_t hdispend = mode->w / 8u - 1u;
    uint32_t hsyncstr = mode->hsync_start / 8u - 1u;
    uint32_t hsyncend = mode->hsync_end / 8u - 1u;
    uint32_t htotal   = mode->htotal / 8u - 1u;
    if ((htotal & 0x07u) == 0x06u || (htotal & 0x07u) == 0x04u) ++htotal;
    uint32_t hblkstr  = hdispend;
    uint32_t hblkend  = htotal;

    uint32_t vdispend = mode->h - 1u;
    uint32_t vsyncstr = mode->vsync_start - 1u;
    uint32_t vsyncend = mode->vsync_end - 1u;
    uint32_t vtotal   = mode->vtotal - 2u;
    uint32_t vblkstr  = vdispend;
    uint32_t vblkend  = vtotal + 1u;
    uint32_t linecomp = vdispend;

    w_crtc(mmio, 0x00, static_cast<uint8_t>(htotal - 4u));
    w_crtc(mmio, 0x01, static_cast<uint8_t>(hdispend));
    w_crtc(mmio, 0x02, static_cast<uint8_t>(hblkstr));
    w_crtc(mmio, 0x03, static_cast<uint8_t>((hblkend & 0x1Fu) | 0x80u));
    w_crtc(mmio, 0x04, static_cast<uint8_t>(hsyncstr));
    w_crtc(mmio, 0x05, static_cast<uint8_t>(((hblkend & 0x20u) << 2) | (hsyncend & 0x1Fu)));
    w_crtc(mmio, 0x06, static_cast<uint8_t>(vtotal & 0xFFu));
    w_crtc(mmio, 0x07, static_cast<uint8_t>(
        ((vtotal & 0x100u) >> 8) | ((vdispend & 0x100u) >> 7) |
        ((vsyncstr & 0x100u) >> 6) | ((vblkstr & 0x100u) >> 5) |
        ((linecomp & 0x100u) >> 4) | ((vtotal & 0x200u) >> 4) |
        ((vdispend & 0x200u) >> 3) | ((vsyncstr & 0x200u) >> 2)));
    w_crtc(mmio, 0x09, static_cast<uint8_t>(((vblkstr & 0x200u) >> 4) | ((linecomp & 0x200u) >> 3)));
    w_crtc(mmio, 0x10, static_cast<uint8_t>(vsyncstr & 0xFFu));
    w_crtc(mmio, 0x11, static_cast<uint8_t>((vsyncend & 0x0Fu) | 0x20u));
    w_crtc(mmio, 0x12, static_cast<uint8_t>(vdispend & 0xFFu));
    w_crtc(mmio, 0x14, 0x00u);
    w_crtc(mmio, 0x15, static_cast<uint8_t>(vblkstr & 0xFFu));
    w_crtc(mmio, 0x16, static_cast<uint8_t>(vblkend & 0xFFu));
    w_crtc(mmio, 0x17, 0xC3u);
    w_crtc(mmio, 0x18, static_cast<uint8_t>(linecomp & 0xFFu));

    const uint8_t crtcext1 = static_cast<uint8_t>(
        (((htotal - 4u) & 0x100u) >> 8) | ((hblkstr & 0x100u) >> 7) |
        ((hsyncstr & 0x100u) >> 6) | (hblkend & 0x40u));
    const uint8_t crtcext2 = static_cast<uint8_t>(
        ((vtotal & 0xC00u) >> 10) | ((vdispend & 0x400u) >> 8) |
        ((vblkstr & 0xC00u) >> 7) | ((vsyncstr & 0xC00u) >> 5) |
        ((linecomp & 0x400u) >> 3));
    w_ecrt(mmio, 0x01, crtcext1);
    w_ecrt(mmio, 0x02, crtcext2);
    w_ecrt(mmio, 0x05, 0x00u);

    // 32-bpp format: CRTCEXT3 MGAMODE (0x80) | scale=3 (32-bpp), DAC XMULCTRL=0x07 (32-bpp).
    uint8_t crtcext3 = r_ecrt(mmio, 0x03);
    crtcext3 = static_cast<uint8_t>((crtcext3 & ~0x07u) | 0x83u);
    w_ecrt(mmio, 0x03, crtcext3);
    w_dac(mmio, kDacXMulCtrl, 0x07u);

    // Pitch in 16-byte units (CRTC 0x13 + CRTCEXT0 bits 5..4).
    const uint32_t pitch = width * 4u;
    const uint32_t offset = pitch / 16u;
    w_crtc(mmio, 0x13, static_cast<uint8_t>(offset & 0xFFu));
    uint8_t crtcext0 = r_ecrt(mmio, 0x00);
    crtcext0 = static_cast<uint8_t>((crtcext0 & ~0x30u) | ((offset >> 4) & 0x30u));
    w_ecrt(mmio, 0x00, crtcext0);

    // Sync polarity + Pixel PLL C.
    uint8_t misc = static_cast<uint8_t>(r8(mmio, kMgaMiscIn) | 0x01u);
    if (mode->nhsync) misc |= 0x40u; else misc &= ~0x40u;
    if (mode->nvsync) misc |= 0x80u; else misc &= ~0x80u;
    w8(mmio, kMgaMiscOut, misc);
    mga_program_pixpllc(m, mode->pixclk_khz);

    m->base.width    = width;
    m->base.height   = height;
    m->base.bpp      = 32u;
    m->base.pitch    = pitch;
    m->base.fb_bytes = static_cast<size_t>(pitch) * height;
    m->cur_pitch_px  = width;
    mga_hw_set_scanout(self, 0u);
    mga_init_2d(m);
    return true;
}

// --- Hardware 2D Acceleration Engine ---

bool mga_hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                      uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (w == 0 || h == 0) return true;
    const uintptr_t mmio = m->mmio;
    mga_fifo(mmio, 8);
    w32(mmio, kMgaMAccess, 0x00000002u);
    w32(mmio, kMgaPitch, pitch_px);
    w32(mmio, kMgaDstOrg, dst_vram_off);
    w32(mmio, kMgaDwgCtl, kDwgTrap | kDwgSolid | kDwgArZero | kDwgSgnZero | kDwgShiftZero | kDwgReplace);
    w32(mmio, kMgaFCol, rgb & 0x00FFFFFFu);
    w32(mmio, kMgaFxBndry, ((x + w) << 16) | (x & 0xFFFFu));
    w32(mmio, kMgaYDstLen | kMgaExec, (y << 16) | (h & 0xFFFFu));
    return true;
}

bool mga_hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                    uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (w == 0 || h == 0) return true;
    const uintptr_t mmio = m->mmio;
    const uint32_t wm1 = w - 1u;
    uint32_t start = 0, end = 0, y_dst = dy;

    mga_fifo(mmio, 10);
    w32(mmio, kMgaMAccess, 0x00000002u);
    w32(mmio, kMgaPitch, pitch_px);
    w32(mmio, kMgaSrcOrg, src_vram_off);
    w32(mmio, kMgaDstOrg, dst_vram_off);

    const bool forward = (dst_vram_off != src_vram_off) ||
                         (dy < sy) || (dy == sy && dx <= sx);
    if (forward) {
        w32(mmio, kMgaDwgCtl, kDwgBitBlt | kDwgShiftZero | kDwgSgnZero | kDwgBfCol | kDwgReplace);
        w32(mmio, kMgaAr5, pitch_px);
        start = sy * pitch_px + sx;
        end = start + wm1;
    } else {
        w32(mmio, kMgaDwgCtl, kDwgBitBlt | kDwgShiftZero | kDwgBfCol | kDwgReplace);
        w32(mmio, kMgaSgn, 5u);
        w32(mmio, kMgaAr5, static_cast<uint32_t>(-static_cast<int32_t>(pitch_px)));
        end = (sy + h - 1u) * pitch_px + sx;
        start = end + wm1;
        y_dst = dy + h - 1u;
    }
    w32(mmio, kMgaAr0, end);
    w32(mmio, kMgaAr3, start);
    w32(mmio, kMgaFxBndry, ((dx + wm1) << 16) | (dx & 0xFFFFu));
    w32(mmio, kMgaYDstLen | kMgaExec, (y_dst << 16) | (h & 0xFFFFu));
    mga_wait_idle_mmio(mmio);
    return true;
}

bool mga_hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                          uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t fg_rgb, uint32_t bg_rgb,
                          const uint8_t* bits, size_t bits_len) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!bits || w == 0 || h == 0 || (w & 7u) != 0u) return false;
    if (x + w > m->base.width || y + h > m->base.height) return false;
    const size_t row_bytes = w / 8u;
    const size_t need_bytes = row_bytes * h;
    if (bits_len < need_bytes) return false;

    const uintptr_t mmio = m->mmio;
    volatile uint32_t* iload = reinterpret_cast<volatile uint32_t*>(mmio + kMgaIload);
    const size_t full_words = need_bytes / 4u;
    const size_t rem_bytes = need_bytes & 3u;

    // Hardware 1-bpp monochrome expansion via ILOAD (32x less PCI bus traffic than 32-bpp writes).
    mga_fifo(mmio, 10);
    w32(mmio, kMgaMAccess, 0x00000002u);
    w32(mmio, kMgaPitch, pitch_px);
    w32(mmio, kMgaDstOrg, dst_vram_off);
    w32(mmio, kMgaDwgCtl, kDwgILoad | kDwgSgnZero | kDwgShiftZero |
                          kDwgBMonoWf | kDwgLinear | kDwgReplace);
    w32(mmio, kMgaFCol, fg_rgb & 0x00FFFFFFu);
    w32(mmio, kMgaBCol, bg_rgb & 0x00FFFFFFu);
    w32(mmio, kMgaFxBndry, ((x + w - 1u) << 16) | (x & 0xFFFFu));
    w32(mmio, kMgaAr0, h * w - 1u);
    w32(mmio, kMgaAr3, 0u);
    w32(mmio, kMgaYDstLen | kMgaExec, (y << 16) | (h & 0xFFFFu));

    uint32_t avail = 0;
    auto push_iload = [&](uint32_t word) {
        if (avail == 0) {
            for (uint32_t spin = 0; spin < 200000u; ++spin) {
                avail = r32(mmio, kMgaFifoStatus) & 0xFFu;
                if (avail > 0) break;
            }
        }
        iload[0] = word;
        if (avail > 0) --avail;
    };
    for (size_t i = 0; i < full_words; ++i) {
        push_iload(abi::cpu_to_le32(abi::rd_le32(bits + i * 4u)));
    }
    if (rem_bytes > 0) {
        uint8_t tail[4]{};
        for (size_t k = 0; k < rem_bytes; ++k) tail[k] = bits[full_words * 4u + k];
        push_iload(abi::cpu_to_le32(abi::rd_le32(tail)));
    }
    mga_mb();
    mga_wait_idle_mmio(mmio);
    return true;
}

// --- Hardware 3D Gouraud-Shaded Triangle Rasterizer (True Hardware Trapezoids: AR0..AR6 + DR4..DR15 + DWG_TRAP) ---

inline uint32_t clamp_c15(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return (255u << 15) | 0x7FFFu;
    return static_cast<uint32_t>(v * 32768.0f);
}

inline void mga_emit_trap_edges(uintptr_t mmio, int32_t xLt, int32_t dxL, int32_t dyL,
                                int32_t xRt, int32_t dxR, int32_t dyR, int32_t y_top, int32_t h) {
    uint32_t sgn = 0u;
    int32_t adxL = dxL, adxR = dxR;
    if (adxL < 0) { sgn |= 0x00000002u; adxL = -adxL; } // S_sdxl_neg
    if (adxR < 0) { sgn |= 0x00000020u; adxR = -adxR; } // S_sdxr_neg
    w32_fast(mmio, kMgaSgn,     sgn);
    w32_fast(mmio, kMgaAr0,     static_cast<uint32_t>(dyL) & 0x3FFFFu);
    w32_fast(mmio, kMgaAr1,     static_cast<uint32_t>(dyL >> 1) & 0xFFFFFFu);
    w32_fast(mmio, kMgaAr2,     static_cast<uint32_t>(-adxL) & 0x3FFFFu);
    w32_fast(mmio, kMgaAr4,     static_cast<uint32_t>(dyR >> 1) & 0xFFFFFFu);
    w32_fast(mmio, kMgaAr5,     static_cast<uint32_t>(-adxR) & 0x3FFFFu);
    w32_fast(mmio, kMgaAr6,     static_cast<uint32_t>(dyR) & 0x3FFFFu);
    w32_fast(mmio, kMgaFxLeft,  static_cast<uint32_t>(xLt) & 0xFFFFu);
    w32_fast(mmio, kMgaFxRight, static_cast<uint32_t>(xRt) & 0xFFFFu);
    w32_fast(mmio, kMgaYDstLen | kMgaExec, (static_cast<uint32_t>(y_top) << 16) | static_cast<uint32_t>(h));
}

bool mga_hw_draw_gouraud_tri(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                             int32_t x0, int32_t y0, uint32_t rgb0,
                             int32_t x1, int32_t y1, uint32_t rgb1,
                             int32_t x2, int32_t y2, uint32_t rgb2) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    auto swap_v = [](int32_t& ax, int32_t& ay, uint32_t& ac,
                     int32_t& bx, int32_t& by, uint32_t& bc) {
        int32_t tx = ax; ax = bx; bx = tx;
        int32_t ty = ay; ay = by; by = ty;
        uint32_t tc = ac; ac = bc; bc = tc;
    };
    if (y0 > y1) swap_v(x0, y0, rgb0, x1, y1, rgb1);
    if (y1 > y2) swap_v(x1, y1, rgb1, x2, y2, rgb2);
    if (y0 > y1) swap_v(x0, y0, rgb0, x1, y1, rgb1);
    const int32_t max_h = static_cast<int32_t>(m->base.height);
    if (y2 <= y0 || y2 <= 0 || y0 >= max_h) return true;

    const float dx1 = static_cast<float>(x1 - x0), dy1 = static_cast<float>(y1 - y0),
                dx2 = static_cast<float>(x2 - x0), dy2 = static_cast<float>(y2 - y0);
    const float area = dx1 * dy2 - dx2 * dy1;
    if (area > -0.5f && area < 0.5f) return true;
    const float inv_area = 1.0f / area;

    const float r0 = static_cast<float>((rgb0 >> 16) & 0xFFu), g0 = static_cast<float>((rgb0 >> 8) & 0xFFu), b0 = static_cast<float>(rgb0 & 0xFFu);
    const float r1 = static_cast<float>((rgb1 >> 16) & 0xFFu), g1 = static_cast<float>((rgb1 >> 8) & 0xFFu), b1 = static_cast<float>(rgb1 & 0xFFu);
    const float r2 = static_cast<float>((rgb2 >> 16) & 0xFFu), g2 = static_cast<float>((rgb2 >> 8) & 0xFFu), b2 = static_cast<float>(rgb2 & 0xFFu);
    constexpr float kScale15 = 32768.0f;
    auto grad_x = [&](float c0, float c1, float c2) -> float { return ((c1 - c0) * dy2 - (c2 - c0) * dy1) * inv_area; };
    auto grad_y = [&](float c0, float c1, float c2) -> float { return (dx1 * (c2 - c0) - dx2 * (c1 - c0)) * inv_area; };
    const float dr_dx = grad_x(r0, r1, r2), dg_dx = grad_x(g0, g1, g2), db_dx = grad_x(b0, b1, b2);
    const float dr_dy = grad_y(r0, r1, r2), dg_dy = grad_y(g0, g1, g2), db_dy = grad_y(b0, b1, b2);

    const uintptr_t mmio = m->mmio;
    mga_fifo(mmio, 16);
    w32_fast(mmio, kMgaMAccess,   0x00000002u);
    w32_fast(mmio, kMgaPitch,     pitch_px);
    w32_fast(mmio, kMgaDstOrg,    dst_vram_off);
    w32_fast(mmio, kMgaAlphaCtrl, 0x00000101u); // AC_src_one | AC_dst_zero | AC_amode_alpha_channel
    w32_fast(mmio, kMgaDwgCtl,    kDwgTrap | kDwgAtypeI | kDwgShiftZero | kDwgReplace);
    w32_fast(mmio, kMgaDr6,       static_cast<uint32_t>(static_cast<int32_t>(dr_dx * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr7,       static_cast<uint32_t>(static_cast<int32_t>(dr_dy * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr10,      static_cast<uint32_t>(static_cast<int32_t>(dg_dx * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr11,      static_cast<uint32_t>(static_cast<int32_t>(dg_dy * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr14,      static_cast<uint32_t>(static_cast<int32_t>(db_dx * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr15,      static_cast<uint32_t>(static_cast<int32_t>(db_dy * kScale15)) & 0xFFFFFFu);

    auto emit_gtrap = [&](int32_t y_top, int32_t y_bot,
                          int32_t xLt, int32_t dxL, int32_t dyL,
                          int32_t xRt, int32_t dxR, int32_t dyR) {
        if (y_bot <= y_top || y_bot <= 0 || y_top >= max_h) return;
        if (y_top < 0) {
            const int32_t skip = -y_top;
            xLt += (dxL * skip) / dyL;
            xRt += (dxR * skip) / dyR;
            y_top = 0;
        }
        if (y_bot > max_h) y_bot = max_h;
        const int32_t h = y_bot - y_top;
        if (h <= 0) return;
        const float fx = static_cast<float>(xLt - x0), fy = static_cast<float>(y_top - y0);
        mga_fifo(mmio, 16);
        w32_fast(mmio, kMgaDr4,  clamp_c15(r0 + fx * dr_dx + fy * dr_dy));
        w32_fast(mmio, kMgaDr8,  clamp_c15(g0 + fx * dg_dx + fy * dg_dy));
        w32_fast(mmio, kMgaDr12, clamp_c15(b0 + fx * db_dx + fy * db_dy));
        mga_emit_trap_edges(mmio, xLt, dxL, dyL, xRt, dxR, dyR, y_top, h);
    };

    const int32_t dy02 = y2 - y0, dx02 = x2 - x0;
    const int32_t x_mid = x0 + (dx02 * (y1 - y0)) / dy02;
    if (area > 0.0f) {
        // Long edge p0->p2 is on the LEFT, p1 is on the RIGHT.
        if (y1 > y0) emit_gtrap(y0, y1, x0, dx02, dy02, x0, x1 - x0, y1 - y0);
        if (y2 > y1) emit_gtrap(y1, y2, x_mid, dx02, dy02, x1, x2 - x1, y2 - y1);
    } else {
        // Long edge p0->p2 is on the RIGHT, p1 is on the LEFT.
        if (y1 > y0) emit_gtrap(y0, y1, x0, x1 - x0, y1 - y0, x0, dx02, dy02);
        if (y2 > y1) emit_gtrap(y1, y2, x1, x2 - x1, y2 - y1, x_mid, dx02, dy02);
    }
    mga_mb();
    return true;
}

// --- Hardware 3D Perspective-Correct Textured + Gouraud-Lit Triangle Rasterizer (TMU + True Hardware Trapezoids) ---

uint32_t log2_pow2(uint32_t v) {
    uint32_t lg = 0;
    while ((1u << lg) < v && lg < 11u) ++lg;
    return lg;
}

bool mga_hw_draw_tex_tri(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                         uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                         int32_t x0, int32_t y0, uint32_t rgb0, int32_t u0, int32_t v0, int32_t q0,
                         int32_t x1, int32_t y1, uint32_t rgb1, int32_t u1, int32_t v1, int32_t q1,
                         int32_t x2, int32_t y2, uint32_t rgb2, int32_t u2, int32_t v2, int32_t q2) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (tex_w < 8u || tex_h < 8u || (tex_w & (tex_w - 1u)) != 0u || (tex_h & (tex_h - 1u)) != 0u) {
        return false;
    }

    struct Vtx { int32_t x, y; float r, g, b, s, t, q; };
    auto make_v = [](int32_t x, int32_t y, uint32_t rgb, int32_t u16, int32_t v16, int32_t q16) -> Vtx {
        const float q = (q16 > 0) ? (static_cast<float>(q16) / 65536.0f) : 1.0f;
        return Vtx{
            x, y,
            static_cast<float>((rgb >> 16) & 0xFFu),
            static_cast<float>((rgb >> 8) & 0xFFu),
            static_cast<float>(rgb & 0xFFu),
            (static_cast<float>(u16) / 65536.0f) * q,
            (static_cast<float>(v16) / 65536.0f) * q,
            q,
        };
    };
    Vtx p0 = make_v(x0, y0, rgb0, u0, v0, q0),
        p1 = make_v(x1, y1, rgb1, u1, v1, q1),
        p2 = make_v(x2, y2, rgb2, u2, v2, q2);
    auto swap_v = [](Vtx& a, Vtx& b) { Vtx tmp = a; a = b; b = tmp; };
    if (p0.y > p1.y) swap_v(p0, p1);
    if (p1.y > p2.y) swap_v(p1, p2);
    if (p0.y > p1.y) swap_v(p0, p1);
    const int32_t max_h = static_cast<int32_t>(m->base.height);
    if (p2.y <= p0.y || p2.y <= 0 || p0.y >= max_h) return true;

    const float dx1 = static_cast<float>(p1.x - p0.x), dy1 = static_cast<float>(p1.y - p0.y),
                dx2 = static_cast<float>(p2.x - p0.x), dy2 = static_cast<float>(p2.y - p0.y);
    const float area = dx1 * dy2 - dx2 * dy1;
    if (area > -0.5f && area < 0.5f) return true;
    const float inv_area = 1.0f / area;

    auto grad_x = [&](float a0, float a1, float a2) -> float { return ((a1 - a0) * dy2 - (a2 - a0) * dy1) * inv_area; };
    auto grad_y = [&](float a0, float a1, float a2) -> float { return (dx1 * (a2 - a0) - dx2 * (a1 - a0)) * inv_area; };
    const float dr_dx = grad_x(p0.r, p1.r, p2.r), dg_dx = grad_x(p0.g, p1.g, p2.g), db_dx = grad_x(p0.b, p1.b, p2.b);
    const float dr_dy = grad_y(p0.r, p1.r, p2.r), dg_dy = grad_y(p0.g, p1.g, p2.g), db_dy = grad_y(p0.b, p1.b, p2.b);
    const float ds_dx = grad_x(p0.s, p1.s, p2.s), dt_dx = grad_x(p0.t, p1.t, p2.t), dq_dx = grad_x(p0.q, p1.q, p2.q);
    const float ds_dy = grad_y(p0.s, p1.s, p2.s), dt_dy = grad_y(p0.t, p1.t, p2.t), dq_dy = grad_y(p0.q, p1.q, p2.q);

    // Matrox MGA-G200/G400 direct-TMR (non-WARP) specification:
    //   TMR0,1,6 (S) and TMR2,3,7 (T) = signed 12.20 (s_frac = 20)
    //   TMR4,5,8 (Q)                  = signed 16.16 (q_frac = 16)
    //   tw  = log2(tex_w) + (4 - s_frac + q_frac) = log2(tex_w)
    //   rfw = 8 - log2(tex_w) - (q_frac - 16)     = 8 - log2(tex_w)
    constexpr float kScale15 = 32768.0f, kScale16 = 65536.0f, kScale20 = 1048576.0f;
    const bool is_g400 = (m->device_id != abi::kPciDevMatroxG200);
    const uint32_t log2_w = log2_pow2(tex_w), log2_h = log2_pow2(tex_h);
    const uint32_t texwidth  = ((tex_w - 1u) << 18) | (((8u - log2_w) & 63u) << 9) | (log2_w & 63u);
    const uint32_t texheight = ((tex_h - 1u) << 18) | (((8u - log2_h) & 63u) << 9) | (log2_h & 63u);
    const uint32_t texctl = 0x00000006u | 0x00000100u | ((tex_w & 0x7FFu) << 9) | (is_g400 ? 0u : 0x20000000u);

    const uintptr_t mmio = m->mmio;
    mga_fifo(mmio, 32);
    w32_fast(mmio, kMgaMAccess, 0x00000002u);
    w32_fast(mmio, kMgaPitch, pitch_px);
    w32_fast(mmio, kMgaSrcOrg, dst_vram_off);
    w32_fast(mmio, kMgaDstOrg, dst_vram_off);
    w32_fast(mmio, kMgaFCol, 0u);
    // TEXCTL2 MUST be written before TEXCTL/TEXORG/TEXWIDTH/TEXHEIGHT (bit 15 = MGA_G400_TC2_MAGIC).
    w32_fast(mmio, kMgaTexCtl2, is_g400 ? 0x00008010u : 0x00000010u);
    w32_fast(mmio, kMgaTexCtl, texctl);
    w32_fast(mmio, kMgaTexFilter, 0x02000022u); // TF_fthres(0x10) | TF_minfilter_bilin | TF_magfilter_bilin
    w32_fast(mmio, kMgaTexBorder, 0x00000000u);
    w32_fast(mmio, kMgaTexOrg, is_g400 ? (tex_vram_off | 0x4u) : tex_vram_off);
    w32_fast(mmio, kMgaTexOrg1, is_g400 ? (tex_w * tex_h * 4u) : tex_vram_off);
    w32_fast(mmio, kMgaTexOrg2, 0u);
    w32_fast(mmio, kMgaTexOrg3, 0u);
    w32_fast(mmio, kMgaTexOrg4, 0u);
    w32_fast(mmio, kMgaTexWidth, texwidth);
    w32_fast(mmio, kMgaTexHeight, texheight);
    w32_fast(mmio, kMgaTexTrans, 0x0000FFFFu);
    w32_fast(mmio, kMgaTexTransHi, 0x0000FFFFu);
    if (is_g400) {
        // G400 dual-stage combiner: color = tex * diffuse (Gouraud lit), alpha = diffuse
        w32_fast(mmio, kMgaTDualStage0, 0x40600000u);
        w32_fast(mmio, kMgaTDualStage1, 0x40600000u);
    }
    // AC_src_one | AC_dst_zero | AC_amode_alpha_channel | AC_alphasel_fromtex (matches Mesa mgastate.c)
    w32_fast(mmio, kMgaAlphaCtrl, 0x00000101u);
    w32_fast(mmio, kMgaDwgCtl, kDwgTexTrap | kDwgAtypeI | kDwgShiftZero | kDwgReplace);
    mga_fifo(mmio, 16);
    w32_fast(mmio, kMgaDr6,  static_cast<uint32_t>(static_cast<int32_t>(dr_dx * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr7,  static_cast<uint32_t>(static_cast<int32_t>(dr_dy * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr10, static_cast<uint32_t>(static_cast<int32_t>(dg_dx * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr11, static_cast<uint32_t>(static_cast<int32_t>(dg_dy * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr14, static_cast<uint32_t>(static_cast<int32_t>(db_dx * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaDr15, static_cast<uint32_t>(static_cast<int32_t>(db_dy * kScale15)) & 0xFFFFFFu);
    w32_fast(mmio, kMgaTmr0, static_cast<uint32_t>(static_cast<int32_t>(ds_dx * kScale20)));
    w32_fast(mmio, kMgaTmr1, static_cast<uint32_t>(static_cast<int32_t>(ds_dy * kScale20)));
    w32_fast(mmio, kMgaTmr2, static_cast<uint32_t>(static_cast<int32_t>(dt_dx * kScale20)));
    w32_fast(mmio, kMgaTmr3, static_cast<uint32_t>(static_cast<int32_t>(dt_dy * kScale20)));
    w32_fast(mmio, kMgaTmr4, static_cast<uint32_t>(static_cast<int32_t>(dq_dx * kScale16)));
    w32_fast(mmio, kMgaTmr5, static_cast<uint32_t>(static_cast<int32_t>(dq_dy * kScale16)));

    auto emit_ttrap = [&](int32_t y_top, int32_t y_bot,
                          int32_t xLt, int32_t dxL, int32_t dyL,
                          int32_t xRt, int32_t dxR, int32_t dyR) {
        if (y_bot <= y_top || y_bot <= 0 || y_top >= max_h) return;
        if (y_top < 0) {
            const int32_t skip = -y_top;
            xLt += (dxL * skip) / dyL;
            xRt += (dxR * skip) / dyR;
            y_top = 0;
        }
        if (y_bot > max_h) y_bot = max_h;
        const int32_t h = y_bot - y_top;
        if (h <= 0) return;
        const float fx = static_cast<float>(xLt - p0.x), fy = static_cast<float>(y_top - p0.y);
        mga_fifo(mmio, 18);
        w32_fast(mmio, kMgaDr4,  clamp_c15(p0.r + fx * dr_dx + fy * dr_dy));
        w32_fast(mmio, kMgaDr8,  clamp_c15(p0.g + fx * dg_dx + fy * dg_dy));
        w32_fast(mmio, kMgaDr12, clamp_c15(p0.b + fx * db_dx + fy * db_dy));
        w32_fast(mmio, kMgaTmr6, static_cast<uint32_t>(static_cast<int32_t>((p0.s + fx * ds_dx + fy * ds_dy) * kScale20)));
        w32_fast(mmio, kMgaTmr7, static_cast<uint32_t>(static_cast<int32_t>((p0.t + fx * dt_dx + fy * dt_dy) * kScale20)));
        w32_fast(mmio, kMgaTmr8, static_cast<uint32_t>(static_cast<int32_t>((p0.q + fx * dq_dx + fy * dq_dy) * kScale16)));
        mga_emit_trap_edges(mmio, xLt, dxL, dyL, xRt, dxR, dyR, y_top, h);
    };

    const int32_t dy02 = p2.y - p0.y, dx02 = p2.x - p0.x;
    const int32_t x_mid = p0.x + (dx02 * (p1.y - p0.y)) / dy02;
    if (area > 0.0f) {
        if (p1.y > p0.y) emit_ttrap(p0.y, p1.y, p0.x, dx02, dy02, p0.x, p1.x - p0.x, p1.y - p0.y);
        if (p2.y > p1.y) emit_ttrap(p1.y, p2.y, x_mid, dx02, dy02, p1.x, p2.x - p1.x, p2.y - p1.y);
    } else {
        if (p1.y > p0.y) emit_ttrap(p0.y, p1.y, p0.x, p1.x - p0.x, p1.y - p0.y, p0.x, dx02, dy02);
        if (p2.y > p1.y) emit_ttrap(p1.y, p2.y, p1.x, p2.x - p1.x, p2.y - p1.y, x_mid, dx02, dy02);
    }
    mga_mb();
    return true;
}

} // namespace

FbDev* probe_matrox_mga_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.mmio_va == 0 || pinfo.mmio2_va == 0) return nullptr;

    MgaDev& m = g_mga;
    m = MgaDev{};
    m.mmio      = static_cast<uintptr_t>(pinfo.mmio2_va);
    m.device_id = pinfo.device;

    const size_t mapped_vram = (pinfo.bar0_size != 0 && pinfo.bar0_size < 16u * 1024u * 1024u)
        ? static_cast<size_t>(pinfo.bar0_size) : (16u * 1024u * 1024u);

    m.base.name            = (pinfo.device == abi::kPciDevMatroxG400) ? "matrox-g400"
                           : (pinfo.device == abi::kPciDevMatroxG200) ? "matrox-g200"
                           : "matrox-mga";
    m.base.hw_present         = true;
    m.base.hw_2d_accel        = true;
    m.base.hw_3d_accel        = true;
    m.base.pixels             = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(pinfo.mmio_va));
    m.base.vram_bytes         = mapped_vram;
    m.base.hw_fill_rect       = mga_hw_fill_rect;
    m.base.hw_blit_2d         = mga_hw_blit_2d;
    m.base.hw_blit_mono1bpp   = mga_hw_blit_mono1bpp;
    m.base.hw_set_mode        = mga_hw_set_mode;
    m.base.hw_set_scanout     = mga_hw_set_scanout;
    m.base.hw_wait_idle       = mga_wait_idle;
    m.base.hw_draw_gouraud_tri = mga_hw_draw_gouraud_tri;
    m.base.hw_draw_tex_tri     = mga_hw_draw_tex_tri;

    // Check if the bootloader already initialized a 32-bpp VBE mode so we adopt it seamlessly.
    abi::FbBootInfo binfo{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&binfo),
                                           sizeof(binfo), 6, 111)) == 0 &&
        binfo.present && binfo.width > 0 && binfo.height > 0 && binfo.bpp == 32u) {
        m.base.width    = binfo.width;
        m.base.height   = binfo.height;
        m.base.pitch    = binfo.pitch;
        m.base.bpp      = binfo.bpp;
        m.base.fb_bytes = static_cast<size_t>(binfo.pitch) * binfo.height;
        m.cur_pitch_px  = binfo.pitch / 4u;
        mga_init_2d(&m);
        return &m.base;
    }

    // No VBE mode active: natively modeset 1024x768x32@60Hz via CRTC + CRTCEXT + MGA1064 PLL.
    if (!mga_hw_set_mode(&m.base, 1024u, 768u, 32u)) return nullptr;
    return &m.base;
}

} // namespace fb
