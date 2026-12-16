// Matrox Millennium/Mystique/G200/G400 KMS, 2D/3D WARP, and HW cursor driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/cursor.h"
#include "abi/drm.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/fb_drv.h"
#include "drivers/matrox-mga/mmio.h"
#include "drivers/matrox-mga/state.h"

// Native Matrox MGA (G200 / G400 / G450 / G550) KMS Modesetting & Hardware 2D Acceleration Driver.
// Register layout & sequences verified against Linux matroxfb_accel.c, mgag200_mode.c, and mga_drv.h.
// BAR0 = VRAM linear framebuffer aperture (up to 16 MiB mapped); BAR1 = 16 KiB MMIO control registers
// (0x0000..0x1BFF ILOAD/DMAWIN, 0x1C00..0x1DFF 2D/3D Drawing Engine, 0x1E00..0x1FFF Status/WARP,
//  0x1FC0..0x1FDF VGA/CRTC/CRTCEXT, 0x2CB4..0x2CB8 SRCORG/DSTORG, 0x3C00..0x3C0F MGA1064 RAMDAC).

namespace fb {
using namespace mga;
namespace {

// --- MMIO Register Offsets (BAR1) ---
constexpr uintptr_t kMgaIload       = 0x0000; // Pseudo-DMA / ILOAD aperture (also 3D DMAWIN)
constexpr uintptr_t kMgaDwgCtl      = 0x1C00; // Drawing Control
constexpr uintptr_t kMgaMAccess     = 0x1C04; // Memory Access (pixel depth)
constexpr uintptr_t kMgaZOrg        = 0x1C0C; // 16/32-bit Depth (Z) buffer VRAM origin
constexpr uintptr_t kMgaPlnWt       = 0x1C1C; // Plane Write Mask
constexpr uintptr_t kMgaBCol        = 0x1C20; // Background Color
constexpr uintptr_t kMgaFCol        = 0x1C24; // Foreground Color
constexpr uintptr_t kMgaSgn         = 0x1C58; // Sign register (blit / trapezoid edge signs)
constexpr uintptr_t kMgaLen         = 0x1C5C; // Trapezoid line count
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
constexpr uintptr_t kMgaYDst        = 0x1C90; // Y Destination start (trapezoid)
constexpr uintptr_t kMgaYDstOrg     = 0x1C94; // Y Destination Origin (legacy)
constexpr uintptr_t kMgaYTop        = 0x1C98; // Clipping Y Top
constexpr uintptr_t kMgaYBot        = 0x1C9C; // Clipping Y Bottom
constexpr uintptr_t kMgaFxLeft      = 0x1CA8; // Trapezoid Left X
constexpr uintptr_t kMgaFxRight     = 0x1CAC; // Trapezoid Right X
constexpr uintptr_t kMgaDr0         = 0x1CC0; // Depth Z start (u16.15)
constexpr uintptr_t kMgaDr2         = 0x1CC8; // Depth dZ/dX (s16.15)
constexpr uintptr_t kMgaDr3         = 0x1CCC; // Depth dZ/dY (s16.15)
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
constexpr uintptr_t kMgaWiAddr      = 0x1DC0; // WARP instruction address (G200)
constexpr uintptr_t kMgaWFlag       = 0x1DC4; // WARP / 3D flag register 0
constexpr uintptr_t kMgaWGetMsb     = 0x1DC8; // WARP MSB control
constexpr uintptr_t kMgaWVtxSz      = 0x1DCC; // WARP vertex size
constexpr uintptr_t kMgaWAcceptSeq  = 0x1DD4; // WARP vertex accept sequence
constexpr uintptr_t kMgaWiAddr2     = 0x1DD8; // WARP instruction address 2 (G400/G550)
constexpr uintptr_t kMgaWFlag1      = 0x1DE0; // WARP / 3D flag register 1 (G400/G550)
constexpr uintptr_t kMgaWMisc       = 0x1E70; // WARP misc control (ucode cache / master)
constexpr uintptr_t kMgaSecAddress  = 0x2C40; // Secondary DMA start (WARP vertices)
constexpr uintptr_t kMgaSecEnd      = 0x2C44; // Secondary DMA end (triggers WARP fetch)
constexpr uintptr_t kMgaSoftTrap    = 0x2C48; // Software trap (raises SOFTRAP IRQ when reached in DMA)
constexpr uintptr_t kMgaDwgSync     = 0x2C4C; // Drawing engine / WARP sync tag
constexpr uintptr_t kMgaWr24        = 0x2D60; // G200 WARP tex0 width
constexpr uintptr_t kMgaWr25        = 0x2D64; // G200 WARP magic
constexpr uintptr_t kMgaWr34        = 0x2D88; // G200 WARP tex0 height
constexpr uintptr_t kMgaWr42        = 0x2DA8; // G200 WARP magic
constexpr uintptr_t kMgaWr49        = 0x2DC4;
constexpr uintptr_t kMgaWr52        = 0x2DD0;
constexpr uintptr_t kMgaWr53        = 0x2DD4;
constexpr uintptr_t kMgaWr54        = 0x2DD8;
constexpr uintptr_t kMgaWr56        = 0x2DE0;
constexpr uintptr_t kMgaWr57        = 0x2DE4;
constexpr uintptr_t kMgaWr60        = 0x2DF0;
constexpr uintptr_t kMgaWr61        = 0x2DF4;
constexpr uintptr_t kMgaWr62        = 0x2DF8;
constexpr uintptr_t kMgaExec        = 0x0100; // OR with drawing register to trigger execution

constexpr uintptr_t kMgaFifoStatus  = 0x1E10; // Low 8 bits = free FIFO slots
constexpr uintptr_t kMgaStatus      = 0x1E14; // Bit 0 = SOFTRAPEN, Bit 16 = DWGENGSTS, Bit 17 = ENDPRDMASTS
constexpr uintptr_t kMgaIClear      = 0x1E18; // Interrupt clear register
constexpr uintptr_t kMgaIEn         = 0x1E1C; // Interrupt enable register
constexpr uintptr_t kMgaRst         = 0x1E40; // Soft reset register
constexpr uintptr_t kMgaOpMode      = 0x1E54; // Operating Mode / Endian Swapper
constexpr uintptr_t kMgaPrimAddress = 0x1E58; // Primary DMA start physical address
constexpr uintptr_t kMgaPrimEnd     = 0x1E5C; // Primary DMA end physical address (triggers fetch)
constexpr uintptr_t kMgaDmaPad      = 0x1C54; // No-op register for DMA_BLOCK padding

constexpr uint32_t  kMgaSoftTrapBit     = 1u << 0;
constexpr uint32_t  kMgaSoftReset       = 1u << 0;
constexpr uint32_t  kMgaStatusDwgBusy   = 1u << 16;
constexpr uint32_t  kMgaStatusEndPrDma  = 1u << 17;
constexpr uint32_t  kMgaMaZWidth24      = 3u << 3;
constexpr uint32_t  kMgaMaFogEn         = 1u << 26;
constexpr uint32_t  kMgaWarpPipeT1      = 2u;     // MGA_WARP_TGZA  (1 TMU, Gouraud, Z, Alpha)
constexpr uint32_t  kMgaWarpPipeT1F     = 3u;     // MGA_WARP_TGZAF (1 TMU, Gouraud, Z, Alpha, Fog)
constexpr uint32_t  kMgaWarpPipeT1SF    = 7u;     // MGA_WARP_TGZSAF (with specular and fog)
constexpr uint32_t  kMgaWarpPipeT2SF    = 15u;    // MGA_WARP_T2GZSAF
constexpr uint32_t  kMgaWarpPipeT2      = 10u;    // MGA_WARP_T2GZA (2 TMUs, Gouraud, Z, Alpha)
constexpr uint32_t  kMgaWarpPipeT2F     = 11u;    // MGA_WARP_T2GZAF (2 TMUs, Gouraud, Z, Alpha, Fog)
constexpr uint32_t  kMgaDwgCtlFlush     = 0x0F0C3076u; // MGA_DWGCTL_FLUSH (T2 -> T1 pipe flush)

enum class MgaChipset : uint8_t {
    kStorm1064 = 0, // Mystique 1064SG (no WARP, no TMU dual-stage)
    kStorm2164 = 1, // Millennium II 2164W (no WARP)
    kG200      = 2, // Millennium G200 (1 TMU, G200 WARP)
    kG400      = 3, // Millennium G400 / G450 (2 TMUs, G400 WARP)
    kG550      = 4, // Millennium G550 (2 TMUs, G400 WARP)
};

struct MgaTexMeta {
    uint8_t  fmt = 0;        // 0=ARGB8888, 1=RGB565, 2=ARGB4444, 3=ARGB1555
    uint8_t  mip_levels = 1; // 1..5
    uint32_t mip_off[4]{};   // VRAM offsets for mip levels 1..4
};

inline uint8_t mga_dmareg(uintptr_t reg) {
    if (reg >= 0x1C00u && reg <= 0x1DFFu) return static_cast<uint8_t>((reg - 0x1C00u) >> 2);
    if (reg >= 0x2C00u && reg <= 0x2DFFu) return static_cast<uint8_t>(((reg - 0x2C00u) >> 2) | 0x80u);
    return static_cast<uint8_t>((kMgaDmaPad - 0x1C00u) >> 2);
}

uintptr_t mga_dma_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return driver_fixed_va(0x00000010001C0000ULL);
#elif defined(__i386__)
    return driver_fixed_va(0x20000000U);
#else
    return driver_fixed_va(0x101C0000U);
#endif
}

// VGA / CRTC / CRTCEXT / RAMDAC registers (MMIO mapped inside BAR1)
constexpr uintptr_t kMgaMiscOut     = 0x1FC2;
constexpr uintptr_t kMgaSeqIndex    = 0x1FC4;
constexpr uintptr_t kMgaSeqData     = 0x1FC5;
constexpr uintptr_t kMgaMiscIn      = 0x1FCC;
constexpr uintptr_t kMgaCrtcIndex   = 0x1FD4;
constexpr uintptr_t kMgaCrtcData    = 0x1FD5;
constexpr uintptr_t kMgaExtVgaIdx   = 0x1FDE;
constexpr uintptr_t kMgaExtVgaData  = 0x1FDF;

// G200 / G400 / G550 linear VRAM origin & 3D alpha/stencil control registers (mgaregs.h)
constexpr uintptr_t kMgaAlphaStart  = 0x2C70;
constexpr uintptr_t kMgaAlphaXInc   = 0x2C74;
constexpr uintptr_t kMgaAlphaYInc   = 0x2C78;
constexpr uintptr_t kMgaAlphaCtrl   = 0x2C7C;
constexpr uintptr_t kMgaSrcOrg      = 0x2CB4;
constexpr uintptr_t kMgaDstOrg      = 0x2CB8;
constexpr uintptr_t kMgaStencil     = 0x2CC8;
constexpr uintptr_t kMgaStencilCtl  = 0x2CCC;

// MGAREG_ALPHACTRL bitfields (mesa-remeber mgaregs.h / mgastate.c)
constexpr uint32_t kAcSrcOne           = 0x00000001u;
constexpr uint32_t kAcSrcDstColor      = 0x00000002u;
constexpr uint32_t kAcSrcOmDstColor    = 0x00000003u;
constexpr uint32_t kAcSrcSrcAlpha      = 0x00000004u;
constexpr uint32_t kAcSrcDstAlpha      = 0x00000006u;
constexpr uint32_t kAcDstZero          = 0x00000000u;
constexpr uint32_t kAcDstOne           = 0x00000010u;
constexpr uint32_t kAcDstSrcColor      = 0x00000020u;
constexpr uint32_t kAcDstOmSrcColor    = 0x00000030u;
constexpr uint32_t kAcDstOmSrcAlpha    = 0x00000050u;
constexpr uint32_t kAcDstOmDstAlpha    = 0x00000070u;
constexpr uint32_t kAcAmodeAlphaChan   = 0x00000100u;
constexpr uint32_t kAcAtEn             = 0x00001000u;
constexpr uint32_t kAcAtModeAgte       = 0x0000E000u;
constexpr uint32_t kAcAlphaSelFromTex  = 0x00000000u;
constexpr uint32_t kAcAlphaSelDiffused = 0x01000000u;

// MGA1064 integrated RAMDAC (indexed via 0x3C00 / 0x3C0A) + HW Cursor registers
constexpr uintptr_t kMgaDacIdx      = 0x3C00;
constexpr uintptr_t kMgaDacData     = 0x3C0A;
constexpr uintptr_t kMgaCurPosXL    = 0x3C0C;
constexpr uintptr_t kMgaCurPosXH    = 0x3C0D;
constexpr uintptr_t kMgaCurPosYL    = 0x3C0E;
constexpr uintptr_t kMgaCurPosYH    = 0x3C0F;
constexpr uint8_t   kDacXCurAddL    = 0x04;
constexpr uint8_t   kDacXCurAddH    = 0x05;
constexpr uint8_t   kDacXCurCtrl    = 0x06;
constexpr uint8_t   kDacXCurCol0R   = 0x08;
constexpr uint8_t   kDacXCurCol0G   = 0x09;
constexpr uint8_t   kDacXCurCol0B   = 0x0A;
constexpr uint8_t   kDacXCurCol1R   = 0x0C;
constexpr uint8_t   kDacXCurCol1G   = 0x0D;
constexpr uint8_t   kDacXCurCol1B   = 0x0E;
constexpr uint8_t   kDacXCurCol2R   = 0x10;
constexpr uint8_t   kDacXCurCol2G   = 0x11;
constexpr uint8_t   kDacXCurCol2B   = 0x12;
constexpr uint8_t   kDacXMulCtrl    = 0x19;
constexpr uint8_t   kDacXPixClkCtrl = 0x1A;
constexpr uint8_t   kDacXGenIoCtrl  = 0x2A; // GPIO direction control (1=output, 0=input/high-Z)
constexpr uint8_t   kDacXGenIoData  = 0x2B; // GPIO data register (bit 1=DDC1 SCL, bit 3=DDC1 SDA)
constexpr uint8_t   kMgaDdcSclBit   = 1u << 1;
constexpr uint8_t   kMgaDdcSdaBit   = 1u << 3;
constexpr uint8_t   kMgaDdcMask     = kMgaDdcSclBit | kMgaDdcSdaBit;
constexpr uint8_t   kDacXPixPllCM   = 0x4C;
constexpr uint8_t   kDacXPixPllCN   = 0x4D;
constexpr uint8_t   kDacXPixPllCP   = 0x4E;
constexpr uint8_t   kDacXPixPllStat = 0x4F;
constexpr uint8_t   kDacXPwrCtrl    = 0xA0;
constexpr uint8_t   kDacXPanMode    = 0xA2;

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
constexpr uint32_t kDwgAtypeZI      = 0x00000030u; // Gouraud-interpolated RGB + Z-test & Z-write
constexpr uint32_t kDwgAtypeI       = 0x00000070u; // Gouraud-interpolated RGB, no Z-write
constexpr uint32_t kDwgZModeNoZcmp  = 0x00000000u; // GL_ALWAYS
constexpr uint32_t kDwgZModeZe      = 0x00000200u; // GL_EQUAL
constexpr uint32_t kDwgZModeZne     = 0x00000300u; // GL_NOTEQUAL
constexpr uint32_t kDwgZModeZlt     = 0x00000400u; // Z < Zbuf passes depth test (DC_zmode_zlt)
constexpr uint32_t kDwgZModeZlte    = 0x00000500u; // Z <= Zbuf passes depth test (DC_zmode_zlte)
constexpr uint32_t kDwgZModeZgt     = 0x00000600u; // GL_GREATER
constexpr uint32_t kDwgZModeZgte    = 0x00000700u; // GL_GEQUAL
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
    abi::IoRing* ring = nullptr;
    uint16_t   device_id = 0;
    uint8_t    pci_rev = 0;
    uint32_t   irq = 0;
    bool       irq_claimed = false;
    bool       is_g450_dac = false;
    MgaChipset chipset = MgaChipset::kG400;
    uint32_t   dma_reset_count = 0;
    uint32_t   scanout_vram_off = 0;
    uint32_t  cur_pitch_px = 0;
    uint32_t  cursor_vram_off = 0;
    uint32_t  cursor_hot_x = 0, cursor_hot_y = 0;
    bool      cursor_ready = false;

    // Primary PCI bus-mastering DMA ping-pong ring (up to 256 KiB on G400/G550, 128 KiB on G200)
    bool      dma_enabled = false;
    bool      dma_in_flight = false;
    uintptr_t dma_va = 0;
    uint32_t  dma_pa = 0;
    uint32_t  dma_end_pa = 0;
    uint32_t  dma_slot_bytes = 8192u;
    uint32_t  warp_ucode_off = 16384u;
    uint32_t  warp_vtx_off = 24576u;
    uint32_t  warp_vtx_slot_bytes = 20480u;
    uint32_t  dma_slot = 0u, dma_tail = 0u;
    uintptr_t pend_reg[4]{};
    uint32_t  pend_val[4]{};
    uint32_t  pend_cnt = 0u;

    // G200 / G400 / G450 / G550 WARP hardware triangle setup & Dual-TMU state
    bool      warp_enabled = false;
    uint32_t  warp_pipe_pa[6]{}; // TGZA, T2GZA, TGZAF, T2GZAF, TGZSAF, T2GZSAF
    uint32_t  warp_active_pipe = 0xFFu;
    uint32_t  warp_vtx_tail = 0u; // Byte offset inside current dma_slot's secondary vertex buffer
    uint32_t  last_tex1_off = 0xFFFFFFFFu, last_tex1_w = 0u, last_tex1_h = 0u, last_tex1_fl = 0xFFFFFFFFu;
    uint32_t  last_tdual0 = 0xFFFFFFFFu, last_tdual1 = 0xFFFFFFFFu;
    bool      last_tex_was_warp = false;
    bool      last_tex_dualtex = false;
    MgaTexMeta tex_meta[2]{};
    TexRegs  tex_set[2]{}; // of draw_tris in the first tex_stages units, for the WARP or not
    uint32_t tex_stages = 0u;
    bool     tex_warp = false;

    // Dynamic alpha test, hardware fog, and 24-bit Z + 8-bit stencil state
    uint32_t  alpha_func = 6u; // Default GL_GREATER (AC_atmode_agt)
    uint8_t   alpha_ref = 16u; // Default ~0.06
    bool      fog_enabled = false;
    uint32_t  fog_rgb = 0u;
    uint32_t  last_fogcol = 0xFFFFFFFFu;
    bool      z_is_24s8 = false;
    uint32_t  stencil_reg = 0u;
    uint32_t  stencil_ctl = 0u;
    uint32_t  last_stencil = 0xFFFFFFFFu;
    uint32_t  last_stencilctl = 0xFFFFFFFFu;

    // 3D state & dirty-register cache (avoids redundant MMIO/DMA writes per triangle)
    uint32_t  state_flags = 0u;
    uint32_t  sc_x = 0u, sc_y = 0u, sc_w = 0u, sc_h = 0u;
    uint32_t  last_tex_off = 0xFFFFFFFFu, last_tex_w = 0u, last_tex_h = 0u;
    uint32_t  last_maccess = 0xFFFFFFFFu, last_pitch = 0xFFFFFFFFu;
    uint32_t  last_dst_off = 0xFFFFFFFFu, last_src_off = 0xFFFFFFFFu, last_z_off = 0xFFFFFFFFu;
    uint32_t  last_fcol = 0xFFFFFFFFu, last_alpha_start = 0xFFFFFFFFu;
    uint32_t  last_alphactrl = 0xFFFFFFFFu, last_dwgctl = 0xFFFFFFFFu;
    uint32_t  last_cxbndry = 0xFFFFFFFFu, last_ytop = 0xFFFFFFFFu, last_ybot = 0xFFFFFFFFu;
    uint32_t  fifo_avail = 0u;
    bool      alpha_inc_zeroed = false;
};

MgaDev g_mga{};

inline bool mga_is_storm(const MgaDev* m) {
    return m->chipset == MgaChipset::kStorm1064 || m->chipset == MgaChipset::kStorm2164;
}
inline bool mga_is_g200(const MgaDev* m) { return m->chipset == MgaChipset::kG200; }
inline bool mga_is_g400(const MgaDev* m) {
    return m->chipset == MgaChipset::kG400 || m->chipset == MgaChipset::kG550;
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
inline uint8_t r_dac(uintptr_t mmio, uint8_t idx) {
    w8(mmio, kMgaDacIdx, idx);
    return r8(mmio, kMgaDacData);
}
inline void w_dac(uintptr_t mmio, uint8_t idx, uint8_t val) {
    w8(mmio, kMgaDacIdx, idx);
    w8(mmio, kMgaDacData, val);
}

inline void mga_fifo(uintptr_t mmio, uint32_t slots) {
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        const uint32_t fs = r32(mmio, kMgaFifoStatus);
        if ((fs & 0x200u) != 0u || (fs & 0x7Fu) >= slots) return;
    }
}

void mga_invalidate_cache(MgaDev* m) {
    m->last_tex_off     = 0xFFFFFFFFu;
    m->last_tex_w       = 0u;
    m->last_tex_h       = 0u;
    m->last_tex1_off    = 0xFFFFFFFFu;
    m->last_tex1_w      = 0u;
    m->last_tex1_h      = 0u;
    m->last_tex1_fl     = 0xFFFFFFFFu;
    m->last_tdual0      = 0xFFFFFFFFu;
    m->last_tdual1      = 0xFFFFFFFFu;
    m->last_fogcol      = 0xFFFFFFFFu;
    m->last_stencil     = 0xFFFFFFFFu;
    m->last_stencilctl  = 0xFFFFFFFFu;
    m->last_tex_was_warp = false;
    m->last_tex_dualtex  = false;
    m->tex_stages       = 0u;
    m->warp_active_pipe = 0xFFu;
    m->last_maccess     = 0xFFFFFFFFu;
    m->last_pitch       = 0xFFFFFFFFu;
    m->last_dst_off     = 0xFFFFFFFFu;
    m->last_src_off     = 0xFFFFFFFFu;
    m->last_z_off       = 0xFFFFFFFFu;
    m->last_fcol        = 0xFFFFFFFFu;
    m->last_alpha_start = 0xFFFFFFFFu;
    m->last_alphactrl   = 0xFFFFFFFFu;
    m->last_dwgctl      = 0xFFFFFFFFu;
    m->last_cxbndry     = 0xFFFFFFFFu;
    m->last_ytop        = 0xFFFFFFFFu;
    m->last_ybot        = 0xFFFFFFFFu;
    m->alpha_inc_zeroed = false;
}

void mga_init_2d(MgaDev* m);
bool mga_warp_hw_init(MgaDev* m);

void mga_engine_reset(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    w32(mmio, kMgaIEn, 0u);
    w32(mmio, kMgaRst, kMgaSoftReset);
    for (uint32_t i = 0; i < 200u; ++i) (void)r32(mmio, kMgaStatus);
    w32(mmio, kMgaRst, 0u);
    for (uint32_t i = 0; i < 200u; ++i) (void)r32(mmio, kMgaStatus);
    w32(mmio, kMgaIClear, 0xFFFFFFFFu);

    m->dma_in_flight    = false;
    m->pend_cnt         = 0u;
    m->dma_tail         = 0u;
    m->warp_vtx_tail    = 0u;
    m->warp_active_pipe = 0xFFu;
    ++m->dma_reset_count;
    if (m->dma_reset_count > 3u) {
        m->dma_enabled  = false;
        m->warp_enabled = false;
    }
    if (m->irq_claimed && m->dma_enabled) {
        w32(mmio, kMgaIEn, kMgaSoftTrapBit);
    }
    mga_init_2d(m);
    if (m->warp_enabled && !mga_warp_hw_init(m)) {
        m->warp_enabled = false;
    }
}

bool mga_dma_wait(MgaDev* m) {
    if (!m->dma_in_flight) return true;
    const uintptr_t mmio = m->mmio;
    // Fast-path micro-poll: most small 2D/3D batches complete in a few microseconds.
    const uint32_t fast_spins = (m->irq_claimed && m->ring) ? 64u : 2000000u;
    for (uint32_t spin = 0; spin < fast_spins; ++spin) {
        const uint32_t cur = r32(mmio, kMgaPrimAddress) & ~3u;
        const uint32_t st  = r32(mmio, kMgaStatus);
        if (cur == m->dma_end_pa && (st & kMgaStatusEndPrDma) != 0u) {
            if (m->irq_claimed && (st & kMgaSoftTrapBit) != 0u) {
                w32(mmio, kMgaIClear, kMgaSoftTrapBit);
            }
            m->dma_in_flight = false;
            return true;
        }
    }
    if (m->irq_claimed && m->ring) {
        for (uint32_t tries = 0; tries < 20u; ++tries) {
            (void)usr::ring_call(*m->ring, usr::make_sqe(abi::OpCode::kIrqWait, m->irq, 0, 0, 50u, 134));
            const uint32_t st = r32(mmio, kMgaStatus);
            if ((st & kMgaSoftTrapBit) != 0u) {
                w32(mmio, kMgaIClear, kMgaSoftTrapBit);
            }
            const uint32_t cur = r32(mmio, kMgaPrimAddress) & ~3u;
            if (cur == m->dma_end_pa && (st & kMgaStatusEndPrDma) != 0u) {
                m->dma_in_flight = false;
                return true;
            }
        }
    }
    // Primary DMA timed out: soft-reset engine and restore 2D/WARP state instead of wedging.
    mga_engine_reset(m);
    return false;
}

void mga_dma_pack_block(MgaDev* m) {
    auto* dst = reinterpret_cast<uint32_t*>(m->dma_va + m->dma_slot * m->dma_slot_bytes + m->dma_tail);
    const uint32_t hdr =
        static_cast<uint32_t>(mga_dmareg(m->pend_reg[0])) |
        (static_cast<uint32_t>(mga_dmareg(m->pend_reg[1])) << 8) |
        (static_cast<uint32_t>(mga_dmareg(m->pend_reg[2])) << 16) |
        (static_cast<uint32_t>(mga_dmareg(m->pend_reg[3])) << 24);
    dst[0] = abi::cpu_to_le32(hdr);
    dst[1] = abi::cpu_to_le32(m->pend_val[0]);
    dst[2] = abi::cpu_to_le32(m->pend_val[1]);
    dst[3] = abi::cpu_to_le32(m->pend_val[2]);
    dst[4] = abi::cpu_to_le32(m->pend_val[3]);
    m->dma_tail += 20u;
    m->pend_cnt = 0u;
}

void mga_dma_flush(MgaDev* m) {
    if (!m->dma_enabled) return;
    if (m->pend_cnt > 0u) {
        while (m->pend_cnt < 4u) {
            m->pend_reg[m->pend_cnt] = kMgaDmaPad;
            m->pend_val[m->pend_cnt] = 0u;
            ++m->pend_cnt;
        }
        mga_dma_pack_block(m);
    }
    if (m->dma_tail == 0u) return;

    // If this primary DMA slot references secondary WARP vertex DMA or IRQ fences are active,
    // append DWGSYNC (+ SOFTRAP when IRQ-driven) so completion only fires after all work finishes.
    if (m->warp_vtx_tail > 0u || m->irq_claimed) {
        m->pend_reg[0] = kMgaDmaPad;  m->pend_val[0] = 0u;
        m->pend_reg[1] = kMgaDmaPad;  m->pend_val[1] = 0u;
        m->pend_reg[2] = kMgaDwgSync; m->pend_val[2] = 0x00000001u;
        if (m->irq_claimed) {
            m->pend_reg[3] = kMgaSoftTrap; m->pend_val[3] = 0u;
        } else {
            m->pend_reg[3] = kMgaDwgSync;  m->pend_val[3] = 0x00000001u;
        }
        mga_dma_pack_block(m);
    }

    // Pad 32 bytes past PRIMEND with DMAPAD headers so hardware prefetcher read-ahead never executes zeros.
    const uint32_t pad4 = abi::cpu_to_le32(static_cast<uint32_t>(mga_dmareg(kMgaDmaPad)) * 0x01010101u);
    auto* tail_p = reinterpret_cast<uint32_t*>(m->dma_va + m->dma_slot * m->dma_slot_bytes + m->dma_tail);
    for (uint32_t i = 0; i < 8u; ++i) tail_p[i] = pad4;

    // Wait for previous ping-pong slot to finish before kicking the current slot.
    if (!mga_dma_wait(m)) return;
    mga_mb();

    const uint32_t slot_pa = m->dma_pa + m->dma_slot * m->dma_slot_bytes;
    const uintptr_t mmio = m->mmio;
    if (m->irq_claimed) {
        w32(mmio, kMgaIClear, kMgaSoftTrapBit);
    }
    m->dma_end_pa = slot_pa + m->dma_tail;
    w32(mmio, kMgaPrimAddress, slot_pa); // MGA_DMA_GENERAL = 0
    w32(mmio, kMgaPrimEnd,     m->dma_end_pa);
    m->dma_in_flight = true;
    m->dma_slot ^= 1u;
    m->dma_tail = 0u;
    m->warp_vtx_tail = 0u;
}

inline void mga_emit(MgaDev* m, uintptr_t reg, uint32_t val) {
    if (!m->dma_enabled) {
        if (m->fifo_avail == 0u) {
            for (uint32_t spin = 0; spin < 200000u; ++spin) {
                const uint32_t fs = r32(m->mmio, kMgaFifoStatus);
                if ((fs & 0x200u) != 0u) { m->fifo_avail = 64u; break; }
                const uint32_t slots = fs & 0x7Fu;
                if (slots > 0u) { m->fifo_avail = slots; break; }
            }
        }
        w32_fast(m->mmio, reg, val);
        if (m->fifo_avail > 0u) --m->fifo_avail;
        return;
    }
    m->pend_reg[m->pend_cnt] = reg;
    m->pend_val[m->pend_cnt] = val;
    if (++m->pend_cnt == 4u) {
        mga_dma_pack_block(m);
        if (m->dma_tail + 72u > m->dma_slot_bytes) {
            mga_dma_flush(m);
        }
    }
}

inline void mga_set_reg(MgaDev* m, uint32_t& cached, uintptr_t reg, uint32_t val) {
    if (cached == val) return;
    cached = val;
    mga_emit(m, reg, val);
}

void mga_wait_idle_mmio(uintptr_t mmio) {
    (void)r32(mmio, kMgaStatus);
    for (uint32_t spin = 0; spin < 1000000u; ++spin) {
        const uint32_t st = r32(mmio, kMgaStatus);
        const uint32_t fs = r32(mmio, kMgaFifoStatus);
        if ((st & kMgaStatusDwgBusy) == 0u && (fs & 0x200u) != 0u) return;
    }
}

void mga_wait_idle(FbDev* self) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (m->dma_enabled && (m->dma_in_flight || m->dma_tail > 0u || m->pend_cnt > 0u || m->warp_active_pipe != 0xFFu)) {
        // Emit DWGSYNC into primary DMA so ENDPRDMASTS only asserts after WARP + Secondary DMA + DWG complete.
        while (m->pend_cnt != 0u) mga_emit(m, kMgaDmaPad, 0u);
        mga_emit(m, kMgaDmaPad,  0u);
        mga_emit(m, kMgaDmaPad,  0u);
        mga_emit(m, kMgaDwgSync, 0x00000001u);
        mga_emit(m, kMgaDwgSync, 0x00000001u);
    }
    mga_dma_flush(m);
    mga_dma_wait(m);
    mga_wait_idle_mmio(m->mmio);
    w8(m->mmio, 0x1FFFu, 0u); // MGAREG_CACHEFLUSH: flush G400 3D pixel write cache to VRAM
    mga_wait_idle_mmio(m->mmio);
    // Flush MGA host-read cache (MGA-1064SG 5.1.6) so CPU VRAM reads never return stale pixels.
    w8(m->mmio, kMgaCrtcIndex, r8(m->mmio, kMgaCrtcIndex));
}

void mga_init_2d(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    const uint32_t max_x = (m->base.width > 0) ? (m->base.width - 1u) : 0x0FFFu;
    const uint32_t max_y = (m->base.height > 0 && m->cur_pitch_px > 0)
        ? ((m->base.height - 1u) * m->cur_pitch_px) : 0x01FFFFFFu;
    mga_wait_idle(&m->base);
    mga_fifo(mmio, 16);
    w32(mmio, kMgaPitch, m->cur_pitch_px);
    w32(mmio, kMgaYDstOrg, 0u);
    w32(mmio, kMgaZOrg, 0u);
    w32(mmio, kMgaPlnWt, 0xFFFFFFFFu);
    w32(mmio, kMgaSrcOrg, 0u);
    w32(mmio, kMgaDstOrg, 0u);
    w32(mmio, kMgaOpMode, m->dma_enabled ? 0x00000000u : 0x00000004u); // DMAMOD=GENERAL when primary DMA active
    w32(mmio, kMgaCxBndry, (max_x << 16) | 0u);
    w32(mmio, kMgaYTop, 0u);
    w32(mmio, kMgaYBot, max_y);
    w32(mmio, kMgaMAccess, 0x00000002u); // 32-bpp (PW32)
    w32(mmio, kMgaFogCol, 0u);
    w32(mmio, kMgaWFlag, 0u);
    if (mga_is_g400(m)) {
        // Suspend WARP engine first (MGA_WIADDR2 = MGA_WMODE_SUSPEND) so no stale WARP
        // microcode can fetch over PCI/AGP on cold boot, zero TMU state, and toggle
        // TEXCTL2 with LEN|EXEC=0 (no 1-pixel trap draw) to reset the G400 TMU pipe.
        w32(mmio, kMgaWiAddr2, 0u);
        w32(mmio, kMgaWFlag1, 0u);
        w32(mmio, kMgaStencil, 0u);
        w32(mmio, kMgaStencilCtl, 0u);
        mga_fifo(mmio, 16);
        w32(mmio, kMgaTexOrg, 0u);
        w32(mmio, kMgaTexOrg1, 0u);
        w32(mmio, kMgaTexOrg2, 0u);
        w32(mmio, kMgaTexOrg3, 0u);
        w32(mmio, kMgaTexOrg4, 0u);
        w32(mmio, kMgaTexCtl, 0x00000006u);
        w32(mmio, kMgaTexCtl2, 0x00008000u);
        w32(mmio, kMgaTexWidth, 0u);
        w32(mmio, kMgaTexHeight, 0u);
        w32(mmio, kMgaTexFilter, 0x01E00000u);
        w32(mmio, kMgaTDualStage0, 0u);
        w32(mmio, kMgaTDualStage1, 0u);
        w32(mmio, kMgaAlphaCtrl, 0x00000001u);
        mga_fifo(mmio, 12);
        w32(mmio, kMgaTmr0, 0u);
        w32(mmio, kMgaTmr1, 0u);
        w32(mmio, kMgaTmr2, 0u);
        w32(mmio, kMgaTmr3, 0u);
        w32(mmio, kMgaTmr4, 0u);
        w32(mmio, kMgaTmr5, 0u);
        w32(mmio, kMgaTmr6, 0u);
        w32(mmio, kMgaTmr7, 0u);
        w32(mmio, kMgaTmr8, 0x01000000u);
        mga_fifo(mmio, 8);
        w32(mmio, kMgaTexCtl2, 0x00008000u);
        w32(mmio, kMgaLen | kMgaExec, 0u);
        w32(mmio, kMgaTexCtl2, 0x00008080u);
        w32(mmio, kMgaLen | kMgaExec, 0u);
        w32(mmio, kMgaTexCtl2, 0x00008000u);
        mga_wait_idle_mmio(mmio);
    }
    mga_invalidate_cache(m);
}

// --- I2C Bit-Banged DDC2B / VESA EDID Probing (MGA1064 XGENIOCTRL/XGENIODATA) ---
void mga_ddc_set(void* ctx, bool sda_hi, bool scl_hi) {
    const uintptr_t mmio = reinterpret_cast<uintptr_t>(ctx);
    // Open-drain I2C: keep XGENIODATA DDC bits 0; XGENIOCTRL=1 drives low, 0 releases high.
    const uint8_t data = static_cast<uint8_t>(r_dac(mmio, kDacXGenIoData) & ~kMgaDdcMask);
    w_dac(mmio, kDacXGenIoData, data);
    uint8_t ctrl = static_cast<uint8_t>(r_dac(mmio, kDacXGenIoCtrl) & ~kMgaDdcMask);
    if (!sda_hi) ctrl |= kMgaDdcSdaBit;
    if (!scl_hi) ctrl |= kMgaDdcSclBit;
    w_dac(mmio, kDacXGenIoCtrl, ctrl);
}

bool mga_ddc_get_sda(void* ctx) {
    const uintptr_t mmio = reinterpret_cast<uintptr_t>(ctx);
    return (r_dac(mmio, kDacXGenIoData) & kMgaDdcSdaBit) != 0u;
}

bool mga_ddc_get_scl(void* ctx) {
    const uintptr_t mmio = reinterpret_cast<uintptr_t>(ctx);
    return (r_dac(mmio, kDacXGenIoData) & kMgaDdcSclBit) != 0u;
}

const i2c::BitBangOps kMgaDdcOps = {mga_ddc_set, mga_ddc_get_sda, mga_ddc_get_scl};

// --- Hardware KMS Modesetting (CRTC + CRTCEXT + MGA1064 Pixel PLL C) ---

// G450 / G550 native dual-head DAC Pixel PLL C programming (matroxfb g450_pll.c).
void mga_g450_program_pixpllc(MgaDev* m, uint32_t clock_khz) {
    const uintptr_t mmio = m->mmio;
    constexpr uint32_t ref_freq = 27000u;
    constexpr uint32_t vco_min  = 256000u;
    constexpr uint32_t vco_max  = 1100000u;
    constexpr uint32_t kNoMore  = 0x01FFFFFFu;

    auto vco2f = [](uint32_t p, uint32_t fvco) -> uint32_t {
        return (p & 0x40u) ? fvco : (fvco >> ((p & 3u) + 1u));
    };
    auto mnp2vco = [&](uint32_t mnp) -> uint32_t {
        const uint32_t dm = ((mnp >> 16) & 0xFFu) + 1u;
        const uint32_t dn = ((mnp >> 7) & 0x1FEu) + 4u;
        return (ref_freq * dn + (dm >> 1)) / dm;
    };
    auto next_pll = [&](uint32_t& fvco, uint32_t mnp) -> uint32_t {
        uint32_t dm = (mnp >> 16) & 0xFFu;
        uint32_t dp = mnp & 0xFFu;
        uint32_t dn = 0u;
        uint32_t tvco = fvco;
        do {
            if (dm == 0u || dm == 0xFFu) {
                if (dm == 0u) {
                    if (dp & 0x40u) return kNoMore;
                    if (dp & 3u) --dp; else dp = 0x40u;
                    tvco >>= 1;
                    if (tvco < vco_min) return kNoMore;
                    fvco = tvco;
                }
                dp &= 0x43u;
                if      (tvco < 550000u)  { /* dp |= 0x00u; */ }
                else if (tvco < 700000u)  dp |= 0x08u;
                else if (tvco < 1000000u) dp |= 0x10u;
                else if (tvco < 1150000u) dp |= 0x18u;
                else                      dp |= 0x20u;
                dm = 9u;
            } else {
                --dm;
            }
            dn = ((tvco * (dm + 1u) + ref_freq) / (ref_freq * 2u)) - 2u;
        } while (dn < 0x03u || dn > 0x7Au);
        return (dm << 16) | (dn << 8) | dp;
    };

    // Disable pixel clock & power up PLL C
    const uint8_t xpwr = r_dac(mmio, kDacXPwrCtrl);
    w_dac(mmio, kDacXPwrCtrl, static_cast<uint8_t>(xpwr & ~0x04u));
    uint8_t pixclk = r_dac(mmio, kDacXPixClkCtrl);
    pixclk |= 0x0Cu; // DIS (0x04) | PLL_UP (0x08)
    w_dac(mmio, kDacXPixClkCtrl, pixclk);
    w_dac(mmio, kDacXPwrCtrl, xpwr);

    uint8_t misc = static_cast<uint8_t>((r8(mmio, kMgaMiscIn) & ~0x0Cu) | 0x0Cu); // Select PLL C
    w8(mmio, kMgaMiscOut, misc);

    // Enumerate and sort all valid (M, N, P) candidates by frequency error
    uint32_t cands[64]{};
    uint32_t deltas[64]{};
    uint32_t count = 0u;
    uint32_t xvco = 0u;
    uint32_t p0 = 0x40u;
    if (clock_khz > (vco_max / 2u)) {
        xvco = (clock_khz > vco_max) ? vco_max : clock_khz;
    } else {
        p0 = 3u;
        uint32_t tvco = clock_khz << (p0 + 1u);
        while (p0 > 0u && tvco > vco_max) { --p0; tvco >>= 1; }
        if (tvco < vco_min) tvco = vco_min;
        xvco = tvco;
    }
    for (uint32_t mnp = next_pll(xvco, 0xFF0000u | p0); mnp != kNoMore && count < 64u; mnp = next_pll(xvco, mnp)) {
        const uint32_t vco = mnp2vco(mnp);
        const uint32_t fout = vco2f(mnp, vco);
        const uint32_t delta = (fout >= clock_khz) ? (fout - clock_khz) : (clock_khz - fout);
        uint32_t idx = count;
        while (idx > 0u && delta <= deltas[idx - 1u]) {
            if (delta == deltas[idx - 1u] && vco != mnp2vco(cands[idx - 1u]) && vco < (vco_min * 17u / 16u)) {
                break;
            }
            cands[idx] = cands[idx - 1u];
            deltas[idx] = deltas[idx - 1u];
            --idx;
        }
        cands[idx] = mnp;
        deltas[idx] = delta;
        ++count;
    }
    if (count == 0u) return;

    auto set_and_test = [&](uint32_t mnp) -> bool {
        w_dac(mmio, kDacXPixPllCM, static_cast<uint8_t>((mnp >> 16) & 0xFFu));
        w_dac(mmio, kDacXPixPllCN, static_cast<uint8_t>((mnp >> 8) & 0xFFu));
        w_dac(mmio, kDacXPixPllCP, static_cast<uint8_t>(mnp & 0xFFu));
        for (uint32_t j = 0; j < 1000u; ++j) {
            if ((r_dac(mmio, kDacXPixPllStat) & 0x40u) != 0u) {
                uint32_t ok = 0u;
                for (uint32_t k = 0; k < 100u; ++k) {
                    if ((r_dac(mmio, kDacXPixPllStat) & 0x40u) != 0u) ++ok;
                }
                return ok >= 90u;
            }
        }
        return false;
    };

    uint32_t chosen = cands[0];
    bool locked = false;
    for (uint32_t i = 0; i < count && !locked; ++i) {
        uint32_t tries[3]{};
        uint32_t ntry = 0u;
        const uint32_t base = cands[i];
        tries[ntry++] = base;
        if ((base & 0x38u) != 0x38u) tries[ntry++] = base + 8u;
        if ((base & 0x38u) != 0u)    tries[ntry++] = base - 8u;
        for (uint32_t t = 0; t < ntry; ++t) {
            if (set_and_test(tries[t])) {
                chosen = tries[t];
                locked = true;
                break;
            }
        }
    }
    if (!locked) {
        w_dac(mmio, kDacXPixPllCM, static_cast<uint8_t>((chosen >> 16) & 0xFFu));
        w_dac(mmio, kDacXPixPllCN, static_cast<uint8_t>((chosen >> 8) & 0xFFu));
        w_dac(mmio, kDacXPixPllCP, static_cast<uint8_t>(chosen & 0xFFu));
    }

    // Program G450/G550 panel mode filter (matroxfb_DAC1064.c g450_set_plls)
    uint8_t pan = 0x38u;
    if (m->chipset == MgaChipset::kG550) {
        if      (clock_khz <  45000u) pan = 0x00u;
        else if (clock_khz <  55000u) pan = 0x08u;
        else if (clock_khz <  70000u) pan = 0x10u;
        else if (clock_khz <  85000u) pan = 0x18u;
        else if (clock_khz < 100000u) pan = 0x20u;
        else if (clock_khz < 115000u) pan = 0x28u;
        else if (clock_khz < 125000u) pan = 0x30u;
    } else {
        if      (clock_khz <  45000u) pan = 0x00u;
        else if (clock_khz <  65000u) pan = 0x08u;
        else if (clock_khz <  85000u) pan = 0x10u;
        else if (clock_khz < 105000u) pan = 0x18u;
        else if (clock_khz < 135000u) pan = 0x20u;
        else if (clock_khz < 160000u) pan = 0x28u;
        else if (clock_khz < 175000u) pan = 0x30u;
    }
    w_dac(mmio, kDacXPanMode, pan);

    // Select PLL source and re-enable pixel clock
    pixclk = static_cast<uint8_t>((r_dac(mmio, kDacXPixClkCtrl) & ~0x07u) | 0x01u); // SRC_PLL, EN
    w_dac(mmio, kDacXPixClkCtrl, pixclk);
}

void mga_program_pixpllc(MgaDev* m, uint32_t clock_khz) {
    if (m->is_g450_dac) {
        mga_g450_program_pixpllc(m, clock_khz);
        return;
    }
    // G400/G450/G550 reference clock = 27.0 MHz; G200/Storm = 14.318 MHz (mgag200_g200.c).
    const uint32_t ref_clk = mga_is_g400(m) ? 27000u : 14318u;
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

bool mga_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (vram_off >= m->base.vram_bytes) return false;
    const uintptr_t mmio = m->mmio;
    // Async double-buffered flip when vsync==false: kick pending DMA without stalling the CPU.
    if (vsync) {
        mga_wait_idle(self);
    } else if (m->dma_enabled) {
        mga_dma_flush(m);
    } else {
        mga_wait_idle_mmio(mmio);
    }
    // mgag200_set_startadd(): startadd = byte_offset / 8; CRTCEXT0 written last (hardware latches at VBLANK).
    const uint32_t startadd = vram_off / 8u;
    const uint8_t crtcc = static_cast<uint8_t>((startadd >> 8) & 0xFFu);
    const uint8_t crtcd = static_cast<uint8_t>(startadd & 0xFFu);
    uint8_t crtcext0 = r_ecrt(mmio, 0x00);
    crtcext0 &= 0xB0u;
    crtcext0 |= static_cast<uint8_t>(((startadd >> 14) & 0x40u) | ((startadd >> 16) & 0x0Fu));
    w_crtc(mmio, 0x0C, crtcc);
    w_crtc(mmio, 0x0D, crtcd);
    w_ecrt(mmio, 0x00, crtcext0);
    if (vsync && vram_off != m->scanout_vram_off) {
        // Wait for the VBLANK edge (MGAREG_STATUS bit 3 = STAT_vsyncsts) so CRTC latches the new
        // frontbuffer before the client clears the old frontbuffer (tear/flicker-free 60 Hz double buffering).
        for (uint32_t spin = 0; spin < 200000u; ++spin) {
            if ((r32(mmio, kMgaStatus) & 0x08u) == 0u) break;
        }
        for (uint32_t spin = 0; spin < 200000u; ++spin) {
            if ((r32(mmio, kMgaStatus) & 0x08u) != 0u) break;
        }
    }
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
    const VesaModeTiming* mode = find_vesa_mode(width, height);
    if (!mode) return false;

    const uintptr_t mmio = m->mmio;
    mga_wait_idle(self);

    // Unlock CRTC 0..7
    w_seq(mmio, 0x02, 0x0Fu);
    w_seq(mmio, 0x03, 0x00u);
    w_seq(mmio, 0x04, 0x0Eu);
    uint8_t crtc11 = r_crtc(mmio, 0x11);
    w_crtc(mmio, 0x11, static_cast<uint8_t>(crtc11 & ~0x80u));

    uint32_t hdispend = mode->w / 8u - 1u;
    uint32_t hsyncstr = mode->h_sync_start / 8u - 1u;
    uint32_t hsyncend = mode->h_sync_end / 8u - 1u;
    uint32_t htotal   = mode->h_total / 8u - 1u;
    if ((htotal & 0x07u) == 0x06u || (htotal & 0x07u) == 0x04u) ++htotal;
    uint32_t hblkstr  = hdispend;
    uint32_t hblkend  = htotal;

    uint32_t vdispend = mode->h - 1u;
    uint32_t vsyncstr = mode->v_sync_start - 1u;
    uint32_t vsyncend = mode->v_sync_end - 1u;
    uint32_t vtotal   = mode->v_total - 2u;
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
    if (!mode->hsync_pos) misc |= 0x40u; else misc &= ~0x40u;
    if (!mode->vsync_pos) misc |= 0x80u; else misc &= ~0x80u;
    w8(mmio, kMgaMiscOut, misc);
    mga_program_pixpllc(m, mode->dotclk_khz);

    m->base.width    = width;
    m->base.height   = height;
    m->base.bpp      = 32u;
    m->base.pitch    = pitch;
    m->base.fb_bytes = static_cast<size_t>(pitch) * height;
    m->cur_pitch_px  = width;
    mga_hw_set_scanout(self, 0u, false);
    mga_init_2d(m);
    return true;
}

// --- Hardware 2D Acceleration Engine ---

inline void mga_align_block(MgaDev* m) {
    while (m->dma_enabled && m->pend_cnt != 0u) {
        mga_emit(m, kMgaDmaPad, 0u);
    }
}

// Draws only touch pixels x0 <= x < x1, y0 <= y < y1; dst_add: the origin in pixels where it is part of the addresses
void mga_set_clip(MgaDev* m, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t pitch_px, uint32_t dst_add) {
    const uint32_t cx = (x0 & 0xFFFu) | (((x1 - 1u) & 0xFFFu) << 16);
    const uint32_t yt = y0 * pitch_px + dst_add;
    const uint32_t yb = (y1 - 1u) * pitch_px + dst_add;
    if (cx == m->last_cxbndry && yt == m->last_ytop && yb == m->last_ybot) return;
    // Force reset of internal CLIPDIS latch on G400/G550 (mga_submit.c:119-124)
    if (mga_is_g400(m) && m->last_dwgctl != 0xFFFFFFFFu) {
        mga_align_block(m);
        mga_emit(m, kMgaDwgCtl,         m->last_dwgctl);
        mga_emit(m, kMgaLen | kMgaExec, 0x80000000u);
        mga_emit(m, kMgaDwgCtl,         m->last_dwgctl);
        mga_emit(m, kMgaLen | kMgaExec, 0x80000000u);
    }
    m->last_cxbndry = cx;
    m->last_ytop    = yt;
    m->last_ybot    = yb;
    mga_emit(m, kMgaCxBndry, cx);
    mga_emit(m, kMgaYTop,    yt);
    mga_emit(m, kMgaYBot,    yb);
}

void mga_apply_clip(MgaDev* m, uint32_t pitch_px, bool allow_scissor, uint32_t storm_dst_off = 0u) {
    const bool want_sc = allow_scissor && ((m->state_flags & 16u) != 0u) && m->sc_w > 0u && m->sc_h > 0u;
    uint32_t x0 = 0u, y0 = 0u, x1 = m->base.width, y1 = m->base.height;
    if (want_sc) {
        x0 = (m->sc_x < m->base.width) ? m->sc_x : (m->base.width > 0u ? m->base.width - 1u : 0u);
        y0 = (m->sc_y < m->base.height) ? m->sc_y : (m->base.height > 0u ? m->base.height - 1u : 0u);
        x1 = (m->sc_x + m->sc_w <= m->base.width) ? (m->sc_x + m->sc_w) : m->base.width;
        y1 = (m->sc_y + m->sc_h <= m->base.height) ? (m->sc_y + m->sc_h) : m->base.height;
        if (x1 <= x0) x1 = x0 + 1u;
        if (y1 <= y0) y1 = y0 + 1u;
    }
    if (x1 == 0u) x1 = 1u;
    if (y1 == 0u) y1 = 1u;
    mga_set_clip(m, x0, y0, x1, y1, pitch_px, mga_is_storm(m) ? (storm_dst_off >> 2) : 0u);
}

inline void mga_warp_suspend(MgaDev* m) {
    if (!m->warp_enabled || m->warp_active_pipe == 0xFFu) return;
    mga_align_block(m);
    mga_emit(m, mga_is_g200(m) ? kMgaWiAddr : kMgaWiAddr2, 0u); // MGA_WMODE_SUSPEND
    mga_emit(m, kMgaDmaPad, 0u);
    mga_emit(m, kMgaDmaPad, 0u);
    mga_emit(m, kMgaDmaPad, 0u);
    m->warp_active_pipe = 0xFFu;
    m->last_tex_off = 0xFFFFFFFFu;
    m->last_tex1_off = 0xFFFFFFFFu;
    m->tex_stages = 0u;
}

bool mga_hw_clear_z16(FbDev* self, uint32_t z_vram_off, uint32_t pitch_px,
                      uint32_t w, uint32_t h, uint16_t z16) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (w == 0 || h == 0) return true;
    if (pitch_px == 0 || pitch_px > 4096u || w > pitch_px || h > 4095u) return false;
    if (static_cast<uint64_t>(z_vram_off) + static_cast<uint64_t>(h) * pitch_px * 2u > m->base.vram_bytes) {
        return false;
    }
    mga_warp_suspend(m);
    mga_apply_clip(m, pitch_px, false);
    const uint32_t zrep = (static_cast<uint32_t>(z16) << 16) | static_cast<uint32_t>(z16);
    const uint32_t dwg = kDwgTrap | kDwgSolid | kDwgArZero | kDwgSgnZero | kDwgShiftZero | kDwgReplace;
    mga_set_reg(m, m->last_maccess, kMgaMAccess, 0x00000001u); // 16-bpp (PW16)
    mga_set_reg(m, m->last_pitch,   kMgaPitch,   pitch_px);
    mga_set_reg(m, m->last_dst_off, kMgaDstOrg,  z_vram_off);
    mga_set_reg(m, m->last_dwgctl,  kMgaDwgCtl,  dwg);
    mga_set_reg(m, m->last_fcol,    kMgaFCol,    zrep);
    mga_emit(m, kMgaFxBndry, (w << 16) | 0u);
    mga_emit(m, kMgaYDstLen | kMgaExec, (0u << 16) | (h & 0xFFFFu));
    if (!m->dma_enabled) mga_mb();
    return true;
}

bool mga_hw_clear_z24s8(FbDev* self, uint32_t z_vram_off, uint32_t pitch_px,
                        uint32_t w, uint32_t h, uint32_t z24_s8, uint32_t clear_mask) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!mga_is_g400(m) || w == 0 || h == 0 || pitch_px == 0 || pitch_px > 4096u || w > pitch_px || h > 4095u) {
        return false;
    }
    if (static_cast<uint64_t>(z_vram_off) + static_cast<uint64_t>(h) * pitch_px * 4u > m->base.vram_bytes) {
        return false;
    }
    const uint32_t plnwt = ((clear_mask & 1u) ? 0x00FFFFFFu : 0u) |
                           ((clear_mask & 2u) ? 0xFF000000u : 0u);
    if (plnwt == 0u) return true;
    mga_warp_suspend(m);
    mga_apply_clip(m, pitch_px, false);
    const uint32_t dwg = kDwgTrap | kDwgSolid | kDwgArZero | kDwgSgnZero | kDwgShiftZero | kDwgReplace;
    mga_set_reg(m, m->last_maccess, kMgaMAccess, 0x00000002u); // 32-bpp (PW32)
    mga_set_reg(m, m->last_pitch,   kMgaPitch,   pitch_px);
    mga_set_reg(m, m->last_dst_off, kMgaDstOrg,  z_vram_off);
    mga_set_reg(m, m->last_dwgctl,  kMgaDwgCtl,  dwg);
    mga_set_reg(m, m->last_fcol,    kMgaFCol,    z24_s8);
    mga_emit(m, kMgaPlnWt, plnwt);
    mga_emit(m, kMgaFxBndry, (w << 16) | 0u);
    mga_emit(m, kMgaYDstLen | kMgaExec, (0u << 16) | (h & 0xFFFFu));
    mga_emit(m, kMgaPlnWt, 0xFFFFFFFFu);
    if (!m->dma_enabled) mga_mb();
    return true;
}

inline uint32_t mga_3d_maccess(const MgaDev* m, bool use_z, bool use_fog) {
    uint32_t ma = 0x00000002u; // PW32
    if (use_z && m->z_is_24s8 && mga_is_g400(m)) ma |= kMgaMaZWidth24;
    if (use_fog && m->fog_enabled) ma |= kMgaMaFogEn;
    return ma;
}

inline void mga_apply_stencil(MgaDev* m) {
    if (!mga_is_g400(m)) return;
    const bool en = (m->state_flags & abi::k3dStateStencilTest) != 0u && m->z_is_24s8;
    const uint32_t sreg = en ? m->stencil_reg : 0u;
    const uint32_t sctl = en ? m->stencil_ctl : 0u;
    mga_set_reg(m, m->last_stencil,    kMgaStencil,    sreg);
    mga_set_reg(m, m->last_stencilctl, kMgaStencilCtl, sctl);
}

uint32_t mga_zmode_bits(uint32_t sf) {
    if ((sf & abi::k3dStateDepthAlways) != 0u) return kDwgZModeNoZcmp;
    if ((sf & abi::k3dStateDepthGeq) != 0u)    return kDwgZModeZgte;
    if ((sf & abi::k3dStateDepthGt) != 0u)     return kDwgZModeZgt;
    if ((sf & abi::k3dStateDepthEq) != 0u)     return kDwgZModeZe;
    if ((sf & abi::k3dStateDepthNeq) != 0u)    return kDwgZModeZne;
    if ((sf & abi::k3dStateDepthLeq) != 0u)    return kDwgZModeZlte;
    return kDwgZModeZlt;
}

uint32_t mga_build_alphactrl(const MgaDev* m, bool textured, uint32_t vtx_alpha) {
    uint32_t ac = kAcAmodeAlphaChan;
    if ((m->state_flags & abi::k3dStateBlend) != 0u) {
        if ((m->state_flags & abi::k3dStateBlendMul2x) != 0u) {
            ac |= kAcSrcDstColor | kAcDstSrcColor; // 2 * src * dst overbright lightmap blend
        } else if ((m->state_flags & abi::k3dStateBlendMul) != 0u) {
            ac |= kAcSrcDstColor | kAcDstZero;
        } else if ((m->state_flags & abi::k3dStateBlendSrcCol) != 0u) {
            ac |= kAcSrcOmDstColor | kAcDstOmSrcColor;
        } else if ((m->state_flags & abi::k3dStateBlendDstA) != 0u) {
            ac |= kAcSrcDstAlpha | kAcDstOmDstAlpha;
        } else if ((m->state_flags & abi::k3dStateBlendAdd) != 0u) {
            ac |= kAcSrcOne | kAcDstOne;
        } else {
            ac |= kAcSrcSrcAlpha | kAcDstOmSrcAlpha;
        }
    } else {
        ac |= kAcSrcOne | kAcDstZero;
    }
    if ((m->state_flags & abi::k3dStateAlphaTest) != 0u) {
        // Exact OpenGL alpha compare mode (mgaregs.h AC_atmode_*) + 8-bit reference
        uint32_t atmode = 0x0000C000u; // default AC_atmode_agt (GL_GREATER)
        switch (m->alpha_func) {
            case 1u: atmode = 0x00008000u; break; // GL_LESS     -> AC_atmode_alt
            case 2u: atmode = 0x00004000u; break; // GL_EQUAL    -> AC_atmode_ae
            case 3u: atmode = 0x0000A000u; break; // GL_LEQUAL   -> AC_atmode_alte
            case 4u: atmode = 0x0000C000u; break; // GL_GREATER  -> AC_atmode_agt
            case 5u: atmode = 0x00006000u; break; // GL_NOTEQUAL -> AC_atmode_ane
            case 6u: atmode = kAcAtModeAgte; break; // GL_GEQUAL   -> AC_atmode_agte
            default: atmode = 0x00000000u; break; // GL_ALWAYS   -> AC_atmode_noacmp
        }
        ac |= kAcAtEn | atmode | (static_cast<uint32_t>(m->alpha_ref) << 16);
    }
    ac |= (textured && (mga_is_g400(m) || vtx_alpha == 255u)) ? kAcAlphaSelFromTex : kAcAlphaSelDiffused;
    return ac;
}

void mga_hw_set_3d_state(FbDev* self, uint32_t state_flags,
                         uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    constexpr uint32_t kTexStateMask = abi::k3dStateTexFilterLin | abi::k3dStateTexClampU |
                                       abi::k3dStateTexClampV | abi::k3dStateTexMod2x |
                                       abi::k3dStateTexAdd | abi::k3dStateTexMipmap;
    if ((m->state_flags & kTexStateMask) != (state_flags & kTexStateMask)) {
        m->last_tex_off = 0xFFFFFFFFu; // Force TMU register reprogram on wrap/filter/env/mip change
    }
    m->state_flags = state_flags;
    m->sc_x = sx; m->sc_y = sy; m->sc_w = sw; m->sc_h = sh;
}

void mga_hw_set_alpha_func(FbDev* self, uint32_t func, uint8_t ref8) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    m->alpha_func = func;
    m->alpha_ref  = ref8;
    m->last_alphactrl = 0xFFFFFFFFu;
}

void mga_hw_set_fog(FbDev* self, bool enabled, uint32_t rgb) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    m->fog_enabled = enabled;
    m->fog_rgb     = rgb & 0x00FFFFFFu;
}

void mga_hw_set_stencil(FbDev* self, uint32_t func, uint8_t ref, uint8_t mask, uint8_t writemask,
                        uint32_t sfail, uint32_t zfail, uint32_t zpass) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    // Encode MGAREG_STENCIL (0x2CC8): sref[7:0], smsk[15:8], swtmsk[23:16]
    m->stencil_reg = static_cast<uint32_t>(ref) |
                     (static_cast<uint32_t>(mask) << 8) |
                     (static_cast<uint32_t>(writemask) << 16);
    // Encode MGAREG_STENCILCTL (0x2CCC): smode[2:0], sfailop[5:3], szfailop[8:6], szpassop[11:9]
    // func: 0=NEVER, 1=LESS, 2=EQUAL, 3=LEQUAL, 4=GREATER, 5=NOTEQUAL, 6=GEQUAL, 7=ALWAYS
    static constexpr uint32_t kSmodeMap[8] = { 1u, 4u, 2u, 5u, 6u, 3u, 7u, 0u };
    const uint32_t smode = kSmodeMap[func & 7u];
    const uint32_t sf = (sfail <= 5u) ? sfail : 0u;
    const uint32_t zf = (zfail <= 5u) ? zfail : 0u;
    const uint32_t zp = (zpass <= 5u) ? zpass : 0u;
    m->stencil_ctl = smode | (sf << 3) | (zf << 6) | (zp << 9);
}

void mga_hw_set_z_format(FbDev* self, bool z24s8) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (m->z_is_24s8 != z24s8) {
        m->z_is_24s8 = z24s8;
        m->last_maccess = 0xFFFFFFFFu;
        m->last_stencil = 0xFFFFFFFFu;
        m->last_stencilctl = 0xFFFFFFFFu;
    }
}

// Hardware ILOAD 32-bit texture upload (avoids slow uncached PCI MMIO VRAM writes for large textures).
bool mga_hw_upload_tex(FbDev* self, uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                       const uint32_t* pixels) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!pixels || w == 0 || h == 0 || tex_w < 32u || (tex_w & 31u) != 0u || tex_w > 2048u || tex_h == 0u) return false;
    if ((tex_vram_off & 31u) != 0u || static_cast<uint64_t>(w) * h < 16u) return false;
    if (x > tex_w || w > tex_w - x || y > tex_h || h > tex_h - y) return false;
    if (static_cast<uint64_t>(tex_vram_off) + static_cast<uint64_t>(tex_h) * tex_w * 4u > m->base.vram_bytes) {
        return false;
    }

    mga_warp_suspend(m);
    mga_wait_idle(self);
    const uintptr_t mmio = m->mmio;
    if (m->dma_enabled) w32(mmio, kMgaOpMode, 0x00000004u);

    mga_fifo(mmio, 13);
    w32(mmio, kMgaCxBndry, ((tex_w - 1u) << 16) | 0u);
    w32(mmio, kMgaYTop, 0u);
    w32(mmio, kMgaYBot, (tex_h - 1u) * tex_w);
    w32(mmio, kMgaMAccess, 0x00000002u); // PW32
    w32(mmio, kMgaPitch, tex_w);
    w32(mmio, kMgaDstOrg, tex_vram_off);
    w32(mmio, kMgaPlnWt, 0xFFFFFFFFu);
    w32(mmio, kMgaDwgCtl, kDwgILoad | kDwgSgnZero | kDwgShiftZero |
                          kDwgBfCol | kDwgLinear | kDwgReplace);
    w32(mmio, kMgaFxBndry, ((x + w - 1u) << 16) | (x & 0xFFFFu));
    w32(mmio, kMgaAr0, w * h - 1u);
    w32(mmio, kMgaAr3, 0u);
    w32(mmio, kMgaYDstLen | kMgaExec, (y << 16) | (h & 0xFFFFu));

    const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
    uint32_t avail = 0u;
    for (size_t i = 0; i < total; ++i) {
        if (avail == 0u) {
            for (uint32_t spin = 0; spin < 200000u; ++spin) {
                avail = r32(mmio, kMgaFifoStatus) & 0xFFu;
                if (avail > 0u) break;
            }
        }
        w32_fast(mmio, kMgaIload, pixels[i]);
        if (avail > 0u) --avail;
    }
    mga_wait_idle_mmio(mmio);
    if (m->dma_enabled) w32(mmio, kMgaOpMode, 0x00000000u);
    mga_invalidate_cache(m);
    return true;
}

void mga_hw_set_tex_meta(FbDev* self, uint32_t unit, uint8_t fmt,
                         uint8_t mip_levels, const uint32_t* mip_off) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (unit >= 2u) return;
    MgaTexMeta& tm = m->tex_meta[unit];
    // TEXORG0..4: five levels
    const uint8_t levels = !mip_off || !mip_levels ? 1u : mip_levels < 5u ? mip_levels : 5u;
    bool changed = (tm.fmt != fmt || tm.mip_levels != levels);
    tm.fmt = fmt;
    tm.mip_levels = levels;
    for (uint32_t i = 0; i < 4u; ++i) {
        const uint32_t o = i + 1u < levels ? mip_off[i] : 0u;
        if (tm.mip_off[i] != o) changed = true;
        tm.mip_off[i] = o;
    }
    if (changed) {
        if (unit == 0u) m->last_tex_off  = 0xFFFFFFFFu;
        else            m->last_tex1_off = 0xFFFFFFFFu;
    }
}

bool mga_hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                      uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (w == 0 || h == 0) return true;
    if (pitch_px == 0 || pitch_px > 4096u || x > pitch_px || w > pitch_px - x || y > 4095u || h > 4095u - y) {
        return false;
    }
    if (static_cast<uint64_t>(dst_vram_off) + static_cast<uint64_t>(y + h) * pitch_px * 4u > m->base.vram_bytes) {
        return false;
    }
    mga_warp_suspend(m);
    mga_apply_clip(m, pitch_px, false);
    const uint32_t dwg = kDwgTrap | kDwgSolid | kDwgArZero | kDwgSgnZero | kDwgShiftZero | kDwgReplace;
    mga_set_reg(m, m->last_maccess, kMgaMAccess, 0x00000002u);
    mga_set_reg(m, m->last_pitch,   kMgaPitch,   pitch_px);
    mga_set_reg(m, m->last_dst_off, kMgaDstOrg,  dst_vram_off);
    mga_set_reg(m, m->last_dwgctl,  kMgaDwgCtl,  dwg);
    mga_set_reg(m, m->last_fcol,    kMgaFCol,    rgb & 0x00FFFFFFu);
    mga_emit(m, kMgaFxBndry, ((x + w) << 16) | (x & 0xFFFFu));
    mga_emit(m, kMgaYDstLen | kMgaExec, (y << 16) | (h & 0xFFFFu));
    if (m->dma_enabled) mga_dma_flush(m);
    else mga_mb();
    return true;
}

bool mga_hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                    uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (w == 0 || h == 0) return true;
    if (pitch_px == 0 || pitch_px > 4096u ||
        dx > pitch_px || w > pitch_px - dx || sx > pitch_px || w > pitch_px - sx ||
        dy > 4095u || h > 4095u - dy || sy > 4095u || h > 4095u - sy) {
        return false;
    }
    if (static_cast<uint64_t>(dst_vram_off) + static_cast<uint64_t>(dy + h) * pitch_px * 4u > m->base.vram_bytes ||
        static_cast<uint64_t>(src_vram_off) + static_cast<uint64_t>(sy + h) * pitch_px * 4u > m->base.vram_bytes) {
        return false;
    }
    mga_warp_suspend(m);
    mga_apply_clip(m, pitch_px, false);
    const uint32_t wm1 = w - 1u;
    uint32_t start = 0, end = 0, y_dst = dy;

    mga_set_reg(m, m->last_maccess, kMgaMAccess, 0x00000002u);
    mga_set_reg(m, m->last_pitch,   kMgaPitch,   pitch_px);
    mga_set_reg(m, m->last_src_off, kMgaSrcOrg,  src_vram_off);
    mga_set_reg(m, m->last_dst_off, kMgaDstOrg,  dst_vram_off);

    const bool forward = (dst_vram_off != src_vram_off) ||
                         (dy < sy) || (dy == sy && dx <= sx);
    if (forward) {
        mga_set_reg(m, m->last_dwgctl, kMgaDwgCtl, kDwgBitBlt | kDwgShiftZero | kDwgSgnZero | kDwgBfCol | kDwgReplace);
        mga_emit(m, kMgaAr5, pitch_px);
        start = sy * pitch_px + sx;
        end = start + wm1;
    } else {
        mga_set_reg(m, m->last_dwgctl, kMgaDwgCtl, kDwgBitBlt | kDwgShiftZero | kDwgBfCol | kDwgReplace);
        mga_emit(m, kMgaSgn, 5u);
        mga_emit(m, kMgaAr5, static_cast<uint32_t>(-static_cast<int32_t>(pitch_px)));
        end = (sy + h - 1u) * pitch_px + sx;
        start = end + wm1;
        y_dst = dy + h - 1u;
    }
    mga_emit(m, kMgaAr0, end);
    mga_emit(m, kMgaAr3, start);
    mga_emit(m, kMgaFxBndry, ((dx + wm1) << 16) | (dx & 0xFFFFu));
    mga_emit(m, kMgaYDstLen | kMgaExec, (y_dst << 16) | (h & 0xFFFFu));
    if (m->dma_enabled) mga_dma_flush(m);
    else mga_mb();
    return true;
}

bool mga_hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                          uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t fg_rgb, uint32_t bg_rgb,
                          const uint8_t* bits, size_t bits_len) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!bits || w == 0 || h == 0 || (w & 7u) != 0u || pitch_px == 0 || pitch_px > 4096u) return false;
    if (x > m->base.width || w > m->base.width - x || y > m->base.height || h > m->base.height - y) return false;
    if (static_cast<uint64_t>(dst_vram_off) + static_cast<uint64_t>(y + h) * pitch_px * 4u > m->base.vram_bytes) {
        return false;
    }
    const size_t row_bytes = w / 8u;
    const size_t need_bytes = row_bytes * h;
    if (bits_len < need_bytes) return false;

    // Ensure full-screen clip and drain any in-flight primary DMA before switching OPMODE to ILOAD.
    mga_warp_suspend(m);
    mga_apply_clip(m, pitch_px, false);
    mga_wait_idle(self);
    const uintptr_t mmio = m->mmio;
    if (m->dma_enabled) w32(mmio, kMgaOpMode, 0x00000004u);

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
    if (m->dma_enabled) w32(mmio, kMgaOpMode, 0x00000000u);
    mga_invalidate_cache(m);
    return true;
}

// --- Hardware 3D Gouraud-Shaded Triangle Rasterizer (Hardware Trapezoids per MGA 4.5.5 / Mesa myst_tris.c) ---

struct MgaEdge {
    int32_t  x, dy;
    uint32_t err, nadx;
    bool     neg;
};

inline MgaEdge make_edge(int32_t xa, int32_t ya, int32_t xb, int32_t yb) {
    const int32_t dx = xb - xa, dy = yb - ya;
    const bool neg = dx < 0;
    const int32_t adx = neg ? -dx : dx;
    return MgaEdge{
        xa, dy,
        static_cast<uint32_t>(neg ? (dx + dy - 1) : -dx),
        static_cast<uint32_t>(-adx),
        neg,
    };
}

inline void emit_left_edge(MgaDev* m, const MgaEdge& e) {
    mga_emit(m, kMgaFxLeft, static_cast<uint32_t>(e.x));
    mga_emit(m, kMgaAr0,    static_cast<uint32_t>(e.dy));
    mga_emit(m, kMgaAr1,    e.err);
    mga_emit(m, kMgaAr2,    e.nadx);
}

inline void emit_right_edge(MgaDev* m, const MgaEdge& e) {
    mga_emit(m, kMgaFxRight, static_cast<uint32_t>(e.x));
    mga_emit(m, kMgaAr6,     static_cast<uint32_t>(e.dy));
    mga_emit(m, kMgaAr4,     e.err);
    mga_emit(m, kMgaAr5,     e.nadx);
}

inline void emit_trap_run(MgaDev* m, const MgaEdge& l, const MgaEdge& r, int32_t lines) {
    const uint32_t sgn = (l.neg ? 0x00000002u : 0u) | (r.neg ? 0x00000020u : 0u);
    mga_emit(m, kMgaSgn, sgn);
    mga_emit(m, kMgaLen | kMgaExec, static_cast<uint32_t>(lines));
}

inline uint32_t clamp_c15(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return (255u << 15) | 0x7FFFu;
    return static_cast<uint32_t>(v * 32768.0f);
}

inline uint32_t clamp_cslope(float v) {
    if (v > 8388607.0f) return 8388607u;
    if (v < -8388607.0f) return static_cast<uint32_t>(-8388607);
    return static_cast<uint32_t>(static_cast<int32_t>(v));
}

inline uint32_t clamp_z15(double v) {
    if (v <= 0.0) return 0u;
    if (v >= 2147483647.0) return 0x7FFFFFFFu;
    return static_cast<uint32_t>(v);
}

inline uint32_t clamp_zslope(double v) {
    if (v >= 2147483647.0) return 0x7FFFFFFFu;
    if (v <= -2147483648.0) return 0x80000000u;
    return static_cast<uint32_t>(static_cast<int32_t>(v));
}

bool mga_hw_draw_gouraud_tri(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                             uint32_t z_vram_off, bool z_write,
                             int32_t x0, int32_t y0, int32_t z0, uint32_t rgb0,
                             int32_t x1, int32_t y1, int32_t z1, uint32_t rgb1,
                             int32_t x2, int32_t y2, int32_t z2, uint32_t rgb2) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (pitch_px == 0 || pitch_px > 4096u || dst_vram_off >= m->base.vram_bytes) return false;
    const bool use_z = (z_vram_off != 0xFFFFFFFFu);
    if (use_z && z_vram_off >= m->base.vram_bytes) return false;
    auto swap_v = [](int32_t& ax, int32_t& ay, int32_t& az, uint32_t& ac,
                     int32_t& bx, int32_t& by, int32_t& bz, uint32_t& bc) {
        int32_t tx = ax; ax = bx; bx = tx;
        int32_t ty = ay; ay = by; by = ty;
        int32_t tz = az; az = bz; bz = tz;
        uint32_t tc = ac; ac = bc; bc = tc;
    };
    if (y0 > y1) swap_v(x0, y0, z0, rgb0, x1, y1, z1, rgb1);
    if (y1 > y2) swap_v(x1, y1, z1, rgb1, x2, y2, z2, rgb2);
    if (y0 > y1) swap_v(x0, y0, z0, rgb0, x1, y1, z1, rgb1);
    if (y2 <= y0) return true;
    if (y2 <= 0 || y0 >= static_cast<int32_t>(m->base.height)) return true;
    const int32_t min_x = (x0 < x1) ? ((x0 < x2) ? x0 : x2) : ((x1 < x2) ? x1 : x2);
    const int32_t max_x = (x0 > x1) ? ((x0 > x2) ? x0 : x2) : ((x1 > x2) ? x1 : x2);
    if (max_x < 0 || min_x >= static_cast<int32_t>(m->base.width)) return true;
    if (min_x < -2048 || max_x > 4095 || y0 < -2048 || y2 > 4095) return false;

    const int64_t cross = static_cast<int64_t>(x1 - x0) * (y2 - y0) -
                          static_cast<int64_t>(x2 - x0) * (y1 - y0);
    if (cross == 0) return true;

    const float dx1 = static_cast<float>(x1 - x0), dy1 = static_cast<float>(y1 - y0),
                dx2 = static_cast<float>(x2 - x0), dy2 = static_cast<float>(y2 - y0);
    const float inv_area = 1.0f / static_cast<float>(static_cast<int32_t>(cross));
    const float cx = static_cast<float>((cross < 0 && y1 == y0) ? x1 : x0);
    const float cy = static_cast<float>(y0);

    const float r0 = static_cast<float>((rgb0 >> 16) & 0xFFu), g0 = static_cast<float>((rgb0 >> 8) & 0xFFu), b0 = static_cast<float>(rgb0 & 0xFFu);
    const float r1 = static_cast<float>((rgb1 >> 16) & 0xFFu), g1 = static_cast<float>((rgb1 >> 8) & 0xFFu), b1 = static_cast<float>(rgb1 & 0xFFu);
    const float r2 = static_cast<float>((rgb2 >> 16) & 0xFFu), g2 = static_cast<float>((rgb2 >> 8) & 0xFFu), b2 = static_cast<float>(rgb2 & 0xFFu);
    constexpr float kScale15 = 32768.0f;
    auto grad_x = [&](float c0, float c1, float c2) -> float { return ((c1 - c0) * dy2 - (c2 - c0) * dy1) * inv_area; };
    auto grad_y = [&](float c0, float c1, float c2) -> float { return (dx1 * (c2 - c0) - dx2 * (c1 - c0)) * inv_area; };
    const float dr_dx = grad_x(r0, r1, r2), dg_dx = grad_x(g0, g1, g2), db_dx = grad_x(b0, b1, b2);
    const float dr_dy = grad_y(r0, r1, r2), dg_dy = grad_y(g0, g1, g2), db_dy = grad_y(b0, b1, b2);
    const float fdx = cx - static_cast<float>(x0), fdy = cy - static_cast<float>(y0);

    const uint32_t z_cmp = mga_zmode_bits(m->state_flags);
    const uint32_t z_bits = use_z ? ((z_write ? kDwgAtypeZI : kDwgAtypeI) | z_cmp) : kDwgAtypeI;
    auto vtx_a = [](uint32_t c) -> uint32_t { const uint32_t a = (c >> 24) & 0xFFu; return a ? a : 255u; };
    const uint32_t avg_a = (vtx_a(rgb0) + vtx_a(rgb1) + vtx_a(rgb2)) / 3u;
    mga_warp_suspend(m);
    mga_apply_clip(m, pitch_px, true);

    if (use_z) {
        // MGA G400 DR0 is signed s15.16 (bit 31 = sign, bits 30:16 = 15-bit Z, bits 15:0 = fraction).
        constexpr double kScaleZ16 = 65536.0;
        const double fz0 = static_cast<double>(z0 >> 1) * kScaleZ16,
                     fz1 = static_cast<double>(z1 >> 1) * kScaleZ16,
                     fz2 = static_cast<double>(z2 >> 1) * kScaleZ16;
        const double ddx1 = static_cast<double>(static_cast<int32_t>(dx1)),
                     ddy1 = static_cast<double>(static_cast<int32_t>(dy1)),
                     ddx2 = static_cast<double>(static_cast<int32_t>(dx2)),
                     ddy2 = static_cast<double>(static_cast<int32_t>(dy2));
        const double inv_a = 1.0 / (ddx1 * ddy2 - ddx2 * ddy1);
        const double dz_dx = ((fz1 - fz0) * ddy2 - (fz2 - fz0) * ddy1) * inv_a;
        const double dz_dy = (ddx1 * (fz2 - fz0) - ddx2 * (fz1 - fz0)) * inv_a;
        mga_set_reg(m, m->last_z_off, kMgaZOrg, z_vram_off);
        mga_emit(m, kMgaDr0, clamp_z15(fz0 + static_cast<double>(static_cast<int32_t>(fdx)) * dz_dx +
                                             static_cast<double>(static_cast<int32_t>(fdy)) * dz_dy));
        mga_emit(m, kMgaDr2, clamp_zslope(dz_dx));
        mga_emit(m, kMgaDr3, clamp_zslope(dz_dy));
    }

    mga_set_reg(m, m->last_maccess,     kMgaMAccess,    mga_3d_maccess(m, use_z, false));
    mga_apply_stencil(m);
    mga_set_reg(m, m->last_pitch,       kMgaPitch,      pitch_px);
    mga_set_reg(m, m->last_dst_off,     kMgaDstOrg,     dst_vram_off);
    mga_set_reg(m, m->last_alpha_start, kMgaAlphaStart, avg_a << 15);
    if (!m->alpha_inc_zeroed) {
        mga_emit(m, kMgaAlphaXInc, 0u);
        mga_emit(m, kMgaAlphaYInc, 0u);
        m->alpha_inc_zeroed = true;
    }
    mga_set_reg(m, m->last_alphactrl,   kMgaAlphaCtrl,  mga_build_alphactrl(m, false, avg_a));
    mga_set_reg(m, m->last_dwgctl,      kMgaDwgCtl,     kDwgTrap | z_bits | kDwgShiftZero | kDwgReplace);
    mga_emit(m, kMgaDr4,  clamp_c15(r0 + fdx * dr_dx + fdy * dr_dy));
    mga_emit(m, kMgaDr6,  clamp_cslope(dr_dx * kScale15));
    mga_emit(m, kMgaDr7,  clamp_cslope(dr_dy * kScale15));
    mga_emit(m, kMgaDr8,  clamp_c15(g0 + fdx * dg_dx + fdy * dg_dy));
    mga_emit(m, kMgaDr10, clamp_cslope(dg_dx * kScale15));
    mga_emit(m, kMgaDr11, clamp_cslope(dg_dy * kScale15));
    mga_emit(m, kMgaDr12, clamp_c15(b0 + fdx * db_dx + fdy * db_dy));
    mga_emit(m, kMgaDr14, clamp_cslope(db_dx * kScale15));
    mga_emit(m, kMgaDr15, clamp_cslope(db_dy * kScale15));

    const MgaEdge e02 = make_edge(x0, y0, x2, y2);
    const MgaEdge e01 = make_edge(x0, y0, x1, y1);
    const MgaEdge e12 = make_edge(x1, y1, x2, y2);
    mga_emit(m, kMgaYDst, static_cast<uint32_t>(y0));
    if (cross > 0) {
        emit_left_edge(m, e02);
        if (y1 > y0) { emit_right_edge(m, e01); emit_trap_run(m, e02, e01, y1 - y0); }
        if (y2 > y1) { emit_right_edge(m, e12); emit_trap_run(m, e02, e12, y2 - y1); }
    } else {
        emit_right_edge(m, e02);
        if (y1 > y0) { emit_left_edge(m, e01); emit_trap_run(m, e01, e02, y1 - y0); }
        if (y2 > y1) { emit_left_edge(m, e12); emit_trap_run(m, e12, e02, y2 - y1); }
    }
    if (!m->dma_enabled) mga_mb();
    return true;
}

// --- Hardware 3D Perspective-Correct Textured + Gouraud-Lit Triangle Rasterizer (TMU + Hardware Trapezoids + Z) ---

uint32_t log2_pow2(uint32_t v) {
    uint32_t lg = 0;
    while ((1u << lg) < v && lg < 11u) ++lg;
    return lg;
}

bool mga_hw_draw_tex_tri(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                         uint32_t z_vram_off, bool z_write,
                         uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                         int32_t x0, int32_t y0, int32_t z0, uint32_t rgb0, int32_t u0, int32_t v0, int32_t q0,
                         int32_t x1, int32_t y1, int32_t z1, uint32_t rgb1, int32_t u1, int32_t v1, int32_t q1,
                         int32_t x2, int32_t y2, int32_t z2, uint32_t rgb2, int32_t u2, int32_t v2, int32_t q2) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (pitch_px == 0 || pitch_px > 4096u || dst_vram_off >= m->base.vram_bytes) return false;
    if (tex_w < 8u || tex_h < 8u || tex_w > 2048u || tex_h > 2048u ||
        (tex_w & (tex_w - 1u)) != 0u || (tex_h & (tex_h - 1u)) != 0u) {
        return false;
    }
    if (static_cast<uint64_t>(tex_vram_off) + static_cast<uint64_t>(tex_w) * tex_h * 4u > m->base.vram_bytes) {
        return false;
    }
    const bool use_z = (z_vram_off != 0xFFFFFFFFu);
    if (use_z && z_vram_off >= m->base.vram_bytes) return false;

    struct Vtx { int32_t x, y, z; float r, g, b, u, v, q; };
    auto make_v = [](int32_t x, int32_t y, int32_t z, uint32_t rgb, int32_t u16, int32_t v16, int32_t q16) -> Vtx {
        const float q = (q16 > 0) ? (static_cast<float>(q16) / 65536.0f) : 1.0f;
        return Vtx{
            x, y, z,
            static_cast<float>((rgb >> 16) & 0xFFu),
            static_cast<float>((rgb >> 8) & 0xFFu),
            static_cast<float>(rgb & 0xFFu),
            static_cast<float>(u16) / 65536.0f,
            static_cast<float>(v16) / 65536.0f,
            q,
        };
    };
    Vtx p0 = make_v(x0, y0, z0, rgb0, u0, v0, q0),
        p1 = make_v(x1, y1, z1, rgb1, u1, v1, q1),
        p2 = make_v(x2, y2, z2, rgb2, u2, v2, q2);
    auto swap_v = [](Vtx& a, Vtx& b) { Vtx tmp = a; a = b; b = tmp; };
    if (p0.y > p1.y) swap_v(p0, p1);
    if (p1.y > p2.y) swap_v(p1, p2);
    if (p0.y > p1.y) swap_v(p0, p1);
    if (p2.y <= p0.y) return true;
    if (p2.y <= 0 || p0.y >= static_cast<int32_t>(m->base.height)) return true;
    const int32_t min_x = (p0.x < p1.x) ? ((p0.x < p2.x) ? p0.x : p2.x) : ((p1.x < p2.x) ? p1.x : p2.x);
    const int32_t max_x = (p0.x > p1.x) ? ((p0.x > p2.x) ? p0.x : p2.x) : ((p1.x > p2.x) ? p1.x : p2.x);
    if (max_x < 0 || min_x >= static_cast<int32_t>(m->base.width)) return true;
    if (min_x < -2048 || max_x > 4095 || p0.y < -2048 || p2.y > 4095) return false;

    const int64_t cross = static_cast<int64_t>(p1.x - p0.x) * (p2.y - p0.y) -
                          static_cast<int64_t>(p2.x - p0.x) * (p1.y - p0.y);
    if (cross == 0) return true;

    // GL 1.4 GL_MIRRORED_REPEAT UV folding before perspective setup.
    auto mirror_coord = [](float c) -> float {
        int32_t fl = static_cast<int32_t>(c);
        if (c < static_cast<float>(fl)) --fl;
        float f = c - static_cast<float>(fl);
        return ((fl & 1) != 0) ? (1.0f - f) : f;
    };
    if ((m->state_flags & abi::k3dStateTexMirrorU) != 0u) {
        p0.u = mirror_coord(p0.u); p1.u = mirror_coord(p1.u); p2.u = mirror_coord(p2.u);
    } else if ((m->state_flags & abi::k3dStateTexClampU) == 0u) {
        // Wrap repeated U into small positive range so 8.24 TMR6/TMR0 never overflows on large brushes.
        float umin = p0.u;
        if (p1.u < umin) umin = p1.u;
        if (p2.u < umin) umin = p2.u;
        int32_t fl = static_cast<int32_t>(umin);
        if (umin < static_cast<float>(fl)) --fl;
        const float shift = static_cast<float>(fl);
        p0.u -= shift; p1.u -= shift; p2.u -= shift;
    }
    if ((m->state_flags & abi::k3dStateTexMirrorV) != 0u) {
        p0.v = mirror_coord(p0.v); p1.v = mirror_coord(p1.v); p2.v = mirror_coord(p2.v);
    } else if ((m->state_flags & abi::k3dStateTexClampV) == 0u) {
        float vmin = p0.v;
        if (p1.v < vmin) vmin = p1.v;
        if (p2.v < vmin) vmin = p2.v;
        int32_t fl = static_cast<int32_t>(vmin);
        if (vmin < static_cast<float>(fl)) --fl;
        const float shift = static_cast<float>(fl);
        p0.v -= shift; p1.v -= shift; p2.v -= shift;
    }

    // Normalize Q by max(q0, q1, q2) and encode s*q, t*q, q in signed 8.24 (per Mesa myst_tris.c).
    float qmax = p0.q;
    if (p1.q > qmax) qmax = p1.q;
    if (p2.q > qmax) qmax = p2.q;
    const float inv_qmax = (qmax > 0.0f) ? (1.0f / qmax) : 1.0f;
    const float qn0 = p0.q * inv_qmax, qn1 = p1.q * inv_qmax, qn2 = p2.q * inv_qmax;
    const float s0 = p0.u * qn0, s1 = p1.u * qn1, s2 = p2.u * qn2;
    const float t0 = p0.v * qn0, t1 = p1.v * qn1, t2 = p2.v * qn2;

    const float dx1 = static_cast<float>(p1.x - p0.x), dy1 = static_cast<float>(p1.y - p0.y),
                dx2 = static_cast<float>(p2.x - p0.x), dy2 = static_cast<float>(p2.y - p0.y);
    const float inv_area = 1.0f / static_cast<float>(static_cast<int32_t>(cross));
    const float cx = static_cast<float>((cross < 0 && p1.y == p0.y) ? p1.x : p0.x);
    const float cy = static_cast<float>(p0.y);
    const float fdx = cx - static_cast<float>(p0.x), fdy = cy - static_cast<float>(p0.y);

    auto grad_x = [&](float a0, float a1, float a2) -> float { return ((a1 - a0) * dy2 - (a2 - a0) * dy1) * inv_area; };
    auto grad_y = [&](float a0, float a1, float a2) -> float { return (dx1 * (a2 - a0) - dx2 * (a1 - a0)) * inv_area; };
    const float dr_dx = grad_x(p0.r, p1.r, p2.r), dg_dx = grad_x(p0.g, p1.g, p2.g), db_dx = grad_x(p0.b, p1.b, p2.b);
    const float dr_dy = grad_y(p0.r, p1.r, p2.r), dg_dy = grad_y(p0.g, p1.g, p2.g), db_dy = grad_y(p0.b, p1.b, p2.b);
    const float ds_dx = grad_x(s0, s1, s2), dt_dx = grad_x(t0, t1, t2), dq_dx = grad_x(qn0, qn1, qn2);
    const float ds_dy = grad_y(s0, s1, s2), dt_dy = grad_y(t0, t1, t2), dq_dy = grad_y(qn0, qn1, qn2);

    // s*q, t*q, q all in 8.24 (s_frac = q_frac = 24) => tw = log2(tex_w) + 4, rfw = (10 - log2(tex_w) - 8) & 63.
    constexpr float kScale15 = 32768.0f, kScale24 = 16777216.0f;
    const bool is_g400 = mga_is_g400(m);
    const uint32_t log2_w = log2_pow2(tex_w), log2_h = log2_pow2(tex_h);
    const uint32_t texwidth  = ((tex_w - 1u) << 18) | (((10u - log2_w - 8u) & 63u) << 9) | ((log2_w + 4u) & 63u);
    const uint32_t texheight = ((tex_h - 1u) << 18) | (((10u - log2_h - 8u) & 63u) << 9) | ((log2_h + 4u) & 63u);
    // Exact G400 TEXCTL clamp bits from Mesa mgaregs.h: TMC_clampu_enable (bit 28), TMC_clampv_enable (bit 27).
    const uint32_t clamp_bits =
        (((m->state_flags & abi::k3dStateTexClampU) != 0u) ? 0x10000000u : 0u) |
        (((m->state_flags & abi::k3dStateTexClampV) != 0u) ? 0x08000000u : 0u);
    const uint32_t texctl = 0x02000006u | 0x00000100u | clamp_bits | ((tex_w & 0x7FFu) << 9) | (is_g400 ? 0u : 0x20000000u);
    const uint32_t texfilter = ((m->state_flags & abi::k3dStateTexFilterLin) != 0u) ? 0x02100022u : 0x02100000u;
    // Exact G400 TDUALSTAGE0 bits from Mesa mgaregs.h:
    //   TD0_alpha_sel_mul (0xC0000000) = tex_alpha * diffuse_alpha
    //   TD0_color_sel_mul (0x00600000), TD0_color_modbright_2x (0x00008000)
    //   TD0_color_sel_add (0x00400000) | TD0_color_add_add (0x00020000)
    const uint32_t tdual = ((m->state_flags & abi::k3dStateTexAdd) != 0u)
        ? 0xC0420000u // G400 TDualStage GL_ADD (tex + diffuse, alpha = tex * diff)
        : (((m->state_flags & abi::k3dStateTexMod2x) != 0u)
            ? 0xC0608000u // G400 TDualStage GL_MODULATE * 2.0 (GL_RGB_SCALE=2)
            : 0xC0600000u); // G400 TDualStage GL_MODULATE (tex * diffuse, alpha = tex * diff)

    const uint32_t z_cmp = mga_zmode_bits(m->state_flags);
    const uint32_t z_bits = use_z ? ((z_write ? kDwgAtypeZI : kDwgAtypeI) | z_cmp) : kDwgAtypeI;
    auto vtx_a = [](uint32_t c) -> uint32_t { const uint32_t a = (c >> 24) & 0xFFu; return a ? a : 255u; };
    const uint32_t avg_a = (vtx_a(rgb0) + vtx_a(rgb1) + vtx_a(rgb2)) / 3u;
    mga_warp_suspend(m);
    mga_apply_clip(m, pitch_px, true);

    if (m->last_tex_was_warp || m->last_tex_off != tex_vram_off || m->last_tex_w != tex_w || m->last_tex_h != tex_h) {
        m->last_tex_was_warp = false;
        m->tex_stages = 0u;
        mga_emit(m, kMgaTexCtl2, is_g400 ? 0x00008010u : 0x00000010u);
        mga_emit(m, kMgaTexCtl, texctl);
        mga_emit(m, kMgaTexFilter, texfilter);
        mga_emit(m, kMgaTexBorder, 0x00000000u);
        mga_emit(m, kMgaTexOrg, is_g400 ? (tex_vram_off | 0x4u) : tex_vram_off);
        mga_emit(m, kMgaTexOrg1, is_g400 ? (tex_w * tex_h * 4u) : tex_vram_off);
        mga_emit(m, kMgaTexOrg2, 0u);
        mga_emit(m, kMgaTexOrg3, 0u);
        mga_emit(m, kMgaTexOrg4, 0u);
        mga_emit(m, kMgaTexWidth, texwidth);
        mga_emit(m, kMgaTexHeight, texheight);
        mga_emit(m, kMgaTexTrans, 0x0000FFFFu);
        mga_emit(m, kMgaTexTransHi, 0x0000FFFFu);
        if (is_g400) {
            mga_emit(m, kMgaTDualStage0, tdual);
            mga_emit(m, kMgaTDualStage1, tdual);
        }
        m->last_tex_off = tex_vram_off;
        m->last_tex_w   = tex_w;
        m->last_tex_h   = tex_h;
    }

    if (use_z) {
        // MGA G400 DR0 is signed s15.16 (bit 31 = sign, bits 30:16 = 15-bit Z, bits 15:0 = fraction).
        constexpr double kScaleZ16 = 65536.0;
        const double fz0 = static_cast<double>(p0.z >> 1) * kScaleZ16,
                     fz1 = static_cast<double>(p1.z >> 1) * kScaleZ16,
                     fz2 = static_cast<double>(p2.z >> 1) * kScaleZ16;
        const double ddx1 = static_cast<double>(static_cast<int32_t>(dx1)),
                     ddy1 = static_cast<double>(static_cast<int32_t>(dy1)),
                     ddx2 = static_cast<double>(static_cast<int32_t>(dx2)),
                     ddy2 = static_cast<double>(static_cast<int32_t>(dy2));
        const double inv_a = 1.0 / (ddx1 * ddy2 - ddx2 * ddy1);
        const double dz_dx = ((fz1 - fz0) * ddy2 - (fz2 - fz0) * ddy1) * inv_a;
        const double dz_dy = (ddx1 * (fz2 - fz0) - ddx2 * (fz1 - fz0)) * inv_a;
        mga_set_reg(m, m->last_z_off, kMgaZOrg, z_vram_off);
        mga_emit(m, kMgaDr0, clamp_z15(fz0 + static_cast<double>(static_cast<int32_t>(fdx)) * dz_dx +
                                             static_cast<double>(static_cast<int32_t>(fdy)) * dz_dy));
        mga_emit(m, kMgaDr2, clamp_zslope(dz_dx));
        mga_emit(m, kMgaDr3, clamp_zslope(dz_dy));
    }

    mga_set_reg(m, m->last_maccess,     kMgaMAccess,    mga_3d_maccess(m, use_z, false));
    mga_apply_stencil(m);
    mga_set_reg(m, m->last_pitch,       kMgaPitch,      pitch_px);
    mga_set_reg(m, m->last_src_off,     kMgaSrcOrg,     dst_vram_off);
    mga_set_reg(m, m->last_dst_off,     kMgaDstOrg,     dst_vram_off);
    mga_set_reg(m, m->last_fcol,        kMgaFCol,       0u);
    mga_set_reg(m, m->last_alpha_start, kMgaAlphaStart, avg_a << 15);
    if (!m->alpha_inc_zeroed) {
        mga_emit(m, kMgaAlphaXInc, 0u);
        mga_emit(m, kMgaAlphaYInc, 0u);
        m->alpha_inc_zeroed = true;
    }
    mga_set_reg(m, m->last_alphactrl,   kMgaAlphaCtrl,  mga_build_alphactrl(m, true, avg_a));
    mga_set_reg(m, m->last_dwgctl,      kMgaDwgCtl,     kDwgTexTrap | z_bits | kDwgShiftZero | kDwgReplace);
    mga_emit(m, kMgaDr4,  clamp_c15(p0.r + fdx * dr_dx + fdy * dr_dy));
    mga_emit(m, kMgaDr6,  clamp_cslope(dr_dx * kScale15));
    mga_emit(m, kMgaDr7,  clamp_cslope(dr_dy * kScale15));
    mga_emit(m, kMgaDr8,  clamp_c15(p0.g + fdx * dg_dx + fdy * dg_dy));
    mga_emit(m, kMgaDr10, clamp_cslope(dg_dx * kScale15));
    mga_emit(m, kMgaDr11, clamp_cslope(dg_dy * kScale15));
    mga_emit(m, kMgaDr12, clamp_c15(p0.b + fdx * db_dx + fdy * db_dy));
    mga_emit(m, kMgaDr14, clamp_cslope(db_dx * kScale15));
    mga_emit(m, kMgaDr15, clamp_cslope(db_dy * kScale15));

    mga_emit(m, kMgaTmr0, clamp_zslope(ds_dx * kScale24));
    mga_emit(m, kMgaTmr1, clamp_zslope(ds_dy * kScale24));
    mga_emit(m, kMgaTmr2, clamp_zslope(dt_dx * kScale24));
    mga_emit(m, kMgaTmr3, clamp_zslope(dt_dy * kScale24));
    mga_emit(m, kMgaTmr4, clamp_zslope(dq_dx * kScale24));
    mga_emit(m, kMgaTmr5, clamp_zslope(dq_dy * kScale24));
    mga_emit(m, kMgaTmr6, clamp_zslope((s0 + fdx * ds_dx + fdy * ds_dy) * kScale24));
    mga_emit(m, kMgaTmr7, clamp_zslope((t0 + fdx * dt_dx + fdy * dt_dy) * kScale24));
    mga_emit(m, kMgaTmr8, clamp_zslope((qn0 + fdx * dq_dx + fdy * dq_dy) * kScale24));

    const MgaEdge e02 = make_edge(p0.x, p0.y, p2.x, p2.y);
    const MgaEdge e01 = make_edge(p0.x, p0.y, p1.x, p1.y);
    const MgaEdge e12 = make_edge(p1.x, p1.y, p2.x, p2.y);
    mga_emit(m, kMgaYDst, static_cast<uint32_t>(p0.y));
    if (cross > 0) {
        emit_left_edge(m, e02);
        if (p1.y > p0.y) { emit_right_edge(m, e01); emit_trap_run(m, e02, e01, p1.y - p0.y); }
        if (p2.y > p1.y) { emit_right_edge(m, e12); emit_trap_run(m, e02, e12, p2.y - p1.y); }
    } else {
        emit_right_edge(m, e02);
        if (p1.y > p0.y) { emit_left_edge(m, e01); emit_trap_run(m, e01, e02, p1.y - p0.y); }
        if (p2.y > p1.y) { emit_left_edge(m, e12); emit_trap_run(m, e12, e02, p2.y - p1.y); }
    }
    if (!m->dma_enabled) mga_mb();
    return true;
}

// --- Matrox G400/G450/G550 WARP Hardware Triangle Setup & Single-Pass Dual-TMU Multitexture ---
// Verified against mesa-remeber linux/drivers/gpu/drm/mga/{mga_warp.c,mga_submit.c,mga_drv.h}
// and mesa/src/mesa/drivers/dri/mga/{mgavb.c,mga_texstate.c,mgastate.c}.
// Non-WARP trapezoid path above remains intact for older MGA GPUs (G200 / Mystique / Millennium II).

struct MgaWarpVtx1 {
    float    x, y, z, rhw;
    uint32_t color;    // 0xAARRGGBB (BGRA in little-endian memory)
    uint32_t specular; // 0xFF000000 (fog=255, specular=0)
    float    u0, v0;
};
static_assert(sizeof(MgaWarpVtx1) == 32, "MgaWarpVtx1 must be 32 bytes");

struct MgaWarpVtx2 {
    float    x, y, z, rhw;
    uint32_t color;    // 0xAARRGGBB
    uint32_t specular; // 0xFF000000
    float    u0, v0;
    float    u1, v1;
};
static_assert(sizeof(MgaWarpVtx2) == 40, "MgaWarpVtx2 must be 40 bytes");

inline uint32_t mga_texctl_fmt_bits(uint8_t fmt) {
    // mgaregs.h TMC_tformat_*: 2=ARGB1555, 3=RGB565(+owalpha), 4=ARGB4444, 6=ARGB8888
    switch (fmt) {
        case 1u: return 0x00400003u; // RGB565 (tw16 | TMC_owalpha_enable -> alpha=1.0)
        case 2u: return 0x00000004u; // ARGB4444 (tw12)
        case 3u: return 0x00000002u; // ARGB1555 (tw15)
        default: return 0x00000006u; // ARGB8888 (tw32)
    }
}

inline uint32_t mga_texfilter_word(bool linear, bool want_mip, uint8_t mip_levels) {
    uint32_t tf = 0x02100000u; // Base filter bias (alpha_ext + filter_alpha)
    if (want_mip && mip_levels > 1u) {
        const uint32_t n = static_cast<uint32_t>(mip_levels - 1u);
        tf |= ((n & 7u) << 29) | (((n >> 3) & 1u) << 18); // TF_mapnb | TF_mapnbhigh
        tf |= linear ? 0x0000002Au : 0x00000008u; // mag=bilin/nrst + min=mm4s/mm1s
    } else if (linear) {
        tf |= 0x00000022u; // mag=bilin, min=bilin
    }
    return tf;
}

inline uint32_t mga_warp_pipe_pa_for(const MgaDev* m, uint32_t pipe) {
    switch (pipe) {
        case kMgaWarpPipeT1:  return m->warp_pipe_pa[0];
        case kMgaWarpPipeT2:  return m->warp_pipe_pa[1];
        case kMgaWarpPipeT1F: return m->warp_pipe_pa[2] ? m->warp_pipe_pa[2] : m->warp_pipe_pa[0];
        case kMgaWarpPipeT2F: return m->warp_pipe_pa[3] ? m->warp_pipe_pa[3] : m->warp_pipe_pa[1];
        case kMgaWarpPipeT1SF: return m->warp_pipe_pa[4];
        case kMgaWarpPipeT2SF: return m->warp_pipe_pa[5];
        default:              return m->warp_pipe_pa[0];
    }
}

void mga_emit_warp_pipe(MgaDev* m, uint32_t pipe) {
    if (m->warp_active_pipe == pipe) return;
    const uint32_t ucode_pa = mga_warp_pipe_pa_for(m, pipe);
    if (mga_is_g200(m)) {
        // G200 WARP pipe switch requires idle engine (mga_submit.c:285-305, 382-397)
        mga_dma_flush(m);
        mga_dma_wait(m);
        mga_wait_idle_mmio(m->mmio);
        mga_align_block(m);
        mga_emit(m, kMgaWiAddr, 0u);          // MGA_WMODE_SUSPEND
        mga_emit(m, kMgaWVtxSz, 0x00000007u); // 8 dwords/vertex
        mga_emit(m, kMgaWFlag,  0u);
        mga_emit(m, kMgaWr24,   0u);

        mga_emit(m, kMgaWr25,   0x00000100u);
        mga_emit(m, kMgaWr34,   0u);
        mga_emit(m, kMgaWr42,   0x0000FFFFu);
        mga_emit(m, kMgaWr60,   0x0000FFFFu);

        mga_emit(m, kMgaDmaPad, 0xFFFFFFFFu);
        mga_emit(m, kMgaDmaPad, 0xFFFFFFFFu);
        mga_emit(m, kMgaDmaPad, 0xFFFFFFFFu);
        mga_emit(m, kMgaWiAddr, ucode_pa | 3u); // MGA_WMODE_START
        m->warp_active_pipe = pipe;
        m->last_tex_off  = 0xFFFFFFFFu;
        m->last_tex1_off = 0xFFFFFFFFu;
        m->tex_stages    = 0u;
        return;
    }

    const bool is_t2 = (pipe == kMgaWarpPipeT2 || pipe == kMgaWarpPipeT2F || pipe == kMgaWarpPipeT2SF);
    mga_align_block(m);
    // Exact G400/G450/G550 WARP pipe-switch DMA_BLOCK sequence (mga_submit.c:312-376)
    mga_emit(m, kMgaWiAddr2, 0u); // MGA_WMODE_SUSPEND
    mga_emit(m, kMgaDmaPad,  0u);
    mga_emit(m, kMgaDmaPad,  0u);
    mga_emit(m, kMgaDmaPad,  0u);

    if (is_t2) {
        mga_emit(m, kMgaWVtxSz,     0x00001E09u);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaDmaPad,     0u);

        mga_emit(m, kMgaWAcceptSeq, 0u);
        mga_emit(m, kMgaWAcceptSeq, 0u);
        mga_emit(m, kMgaWAcceptSeq, 0u);
        mga_emit(m, kMgaWAcceptSeq, 0x1E000000u);
    } else {
        const bool prev_t2 = (m->warp_active_pipe == kMgaWarpPipeT2 ||
                              m->warp_active_pipe == kMgaWarpPipeT2F ||
                              m->warp_active_pipe == kMgaWarpPipeT2SF ||
                              m->warp_active_pipe == 0xFFu);
        if (prev_t2) {
            mga_emit(m, kMgaYDst,    0u);
            mga_emit(m, kMgaFxLeft,  0u);
            mga_emit(m, kMgaFxRight, 1u);
            mga_emit(m, kMgaDwgCtl,  kMgaDwgCtlFlush);

            mga_emit(m, kMgaLen | kMgaExec, 1u);
            mga_emit(m, kMgaDmaPad,         0u);
            mga_emit(m, kMgaTexCtl2,        0x00008000u); // MGA_G400_TC2_MAGIC
            mga_emit(m, kMgaLen | kMgaExec, 0u);

            mga_emit(m, kMgaTexCtl2,        0x00008080u); // MGA_DUALTEX | MGA_G400_TC2_MAGIC
            mga_emit(m, kMgaLen | kMgaExec, 0u);
            mga_emit(m, kMgaTexCtl2,        0x00008000u); // MGA_G400_TC2_MAGIC
            mga_emit(m, kMgaDmaPad,         0u);
            m->last_dwgctl = 0xFFFFFFFFu;
        }
        mga_emit(m, kMgaWVtxSz,     0x00001807u);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaDmaPad,     0u);

        mga_emit(m, kMgaWAcceptSeq, 0u);
        mga_emit(m, kMgaWAcceptSeq, 0u);
        mga_emit(m, kMgaWAcceptSeq, 0u);
        mga_emit(m, kMgaWAcceptSeq, 0x18000000u);
    }
    mga_emit(m, kMgaWFlag,  0u);
    mga_emit(m, kMgaWFlag1, 0u);
    mga_emit(m, kMgaWr56,   0x46480000u); // MGA_G400_WR56_MAGIC (12800.0f)
    mga_emit(m, kMgaDmaPad, 0u);

    mga_emit(m, kMgaWr49,   0u);
    mga_emit(m, kMgaWr57,   0u);
    mga_emit(m, kMgaWr53,   0u);
    mga_emit(m, kMgaWr61,   0u);

    mga_emit(m, kMgaWr54,   0x00000040u); // MGA_G400_WR_MAGIC
    mga_emit(m, kMgaWr62,   0x00000040u);
    mga_emit(m, kMgaWr52,   0x00000040u);
    mga_emit(m, kMgaWr60,   0x00000040u);

    // Hardware bug padding before WIADDR2 start (mga_submit.c:371-376):
    // WIADDR2 MUST land in slot 3 of a DMA_BLOCK preceded by 3x DMAPAD in slots 0..2.
    mga_emit(m, kMgaDmaPad, 0xFFFFFFFFu);
    mga_emit(m, kMgaDmaPad, 0xFFFFFFFFu);
    mga_emit(m, kMgaDmaPad, 0xFFFFFFFFu);
    mga_emit(m, kMgaWiAddr2, ucode_pa | 3u); // MGA_WMODE_START
    m->warp_active_pipe = pipe;
    m->last_tex_off  = 0xFFFFFFFFu;
    m->last_tex1_off = 0xFFFFFFFFu;
    m->tex_stages    = 0u;
}

void mga_emit_warp_tex0(MgaDev* m, uint32_t tex_off, uint32_t tex_w, uint32_t tex_h, bool dualtex) {
    if (m->last_tex_was_warp && m->last_tex_dualtex == dualtex &&
        m->last_tex_off == tex_off && m->last_tex_w == tex_w && m->last_tex_h == tex_h) {
        return;
    }
    const MgaTexMeta& tm = m->tex_meta[0];
    m->tex_stages = 0u;
    const uint32_t log2_w = log2_pow2(tex_w), log2_h = log2_pow2(tex_h);
    const uint32_t ofs = mga_is_g200(m) ? 28u : 11u; // mga_texstate.c:195
    const uint32_t tw = ((tex_w - 1u) << 18) | (((10u - log2_w - 8u) & 63u) << 9) | ((log2_w + ofs) | 0x40u);
    const uint32_t th = ((tex_h - 1u) << 18) | (((10u - log2_h - 8u) & 63u) << 9) | ((log2_h + ofs) | 0x40u);
    const uint32_t clamp_bits =
        (((m->state_flags & abi::k3dStateTexClampU) != 0u) ? 0x10000000u : 0u) |
        (((m->state_flags & abi::k3dStateTexClampV) != 0u) ? 0x08000000u : 0u);
    const uint32_t texctl = 0x02000000u | mga_texctl_fmt_bits(tm.fmt) | 0x00000100u | clamp_bits | ((tex_w & 0x7FFu) << 9);
    const bool lin = (m->state_flags & abi::k3dStateTexFilterLin) != 0u;
    const bool mip = (m->state_flags & abi::k3dStateTexMipmap) != 0u;
    const uint32_t texfilter = mga_texfilter_word(lin, mip, tm.mip_levels);
    const uint32_t bpp_bytes = tex_bpp_bytes(tm.fmt);
    const uint32_t org1 = (mip && tm.mip_levels > 1u && tm.mip_off[0] != 0u) ? (tm.mip_off[0] | 0x4u) : (tex_w * tex_h * bpp_bytes);
    const uint32_t org2 = (mip && tm.mip_levels > 2u && tm.mip_off[1] != 0u) ? (tm.mip_off[1] | 0x4u) : 0u;
    const uint32_t org3 = (mip && tm.mip_levels > 3u && tm.mip_off[2] != 0u) ? (tm.mip_off[2] | 0x4u) : 0u;
    const uint32_t org4 = (mip && tm.mip_levels > 4u && tm.mip_off[3] != 0u) ? (tm.mip_off[3] | 0x4u) : 0u;

    if (mga_is_g200(m)) {
        mga_emit(m, kMgaTexCtl2,   0x00000010u); // TC2_ckstransdis (no G400 TC2_MAGIC on G200)
        mga_emit(m, kMgaTexCtl,    texctl);
        mga_emit(m, kMgaTexFilter, texfilter);
        mga_emit(m, kMgaTexBorder, 0u);
        mga_emit(m, kMgaTexOrg,    tex_off | 0x4u);
        mga_emit(m, kMgaTexOrg1,   org1);
        mga_emit(m, kMgaTexOrg2,   org2);
        mga_emit(m, kMgaTexOrg3,   org3);
        mga_emit(m, kMgaTexOrg4,   org4);
        mga_emit(m, kMgaTexWidth,  tw);
        mga_emit(m, kMgaTexHeight, th);
        mga_emit(m, kMgaWr24,      tw);
        mga_emit(m, kMgaWr34,      th);
        mga_emit(m, kMgaTexTrans,  0x0000FFFFu);
        mga_emit(m, kMgaTexTransHi, 0x0000FFFFu);
    } else {
        const uint32_t tc2 = dualtex ? 0x00008090u : 0x00008010u; // MGA_DUALTEX (0x80) | TC2_MAGIC | ckstransdis
        mga_emit(m, kMgaTexCtl2,   tc2);
        mga_emit(m, kMgaTexCtl,    texctl);
        mga_emit(m, kMgaTexFilter, texfilter);
        mga_emit(m, kMgaTexBorder, 0u);
        mga_emit(m, kMgaTexOrg,    tex_off | 0x4u);
        mga_emit(m, kMgaTexOrg1,   org1);
        mga_emit(m, kMgaTexOrg2,   org2);
        mga_emit(m, kMgaTexOrg3,   org3);
        mga_emit(m, kMgaTexOrg4,   org4);
        mga_emit(m, kMgaTexWidth,  tw);
        mga_emit(m, kMgaTexHeight, th);
        mga_emit(m, kMgaWr49,      0u);
        mga_emit(m, kMgaWr57,      0u);
        mga_emit(m, kMgaWr53,      0u);
        mga_emit(m, kMgaWr61,      0u);
        mga_emit(m, kMgaWr52,      0x00000040u);
        mga_emit(m, kMgaWr60,      0x00000040u);
        mga_emit(m, kMgaWr54,      tw | 0x40u);
        mga_emit(m, kMgaWr62,      th | 0x40u);
        mga_emit(m, kMgaTexTrans,  0x0000FFFFu);
        mga_emit(m, kMgaTexTransHi, 0x0000FFFFu);
    }

    m->last_tex_was_warp = true;
    m->last_tex_dualtex  = dualtex;
    m->last_tex_off = tex_off;
    m->last_tex_w   = tex_w;
    m->last_tex_h   = tex_h;
}

void mga_emit_warp_tex1(MgaDev* m, uint32_t tex_off, uint32_t tex_w, uint32_t tex_h, uint32_t tex1_flags) {
    if (m->last_tex1_off == tex_off && m->last_tex1_w == tex_w &&
        m->last_tex1_h == tex_h && m->last_tex1_fl == tex1_flags) {
        return;
    }
    const MgaTexMeta& tm = m->tex_meta[1];
    m->tex_stages = 0u;
    const uint32_t log2_w = log2_pow2(tex_w), log2_h = log2_pow2(tex_h);
    const uint32_t tw = ((tex_w - 1u) << 18) | (((10u - log2_w - 8u) & 63u) << 9) | ((log2_w + 11u) | 0x40u);
    const uint32_t th = ((tex_h - 1u) << 18) | (((10u - log2_h - 8u) & 63u) << 9) | ((log2_h + 11u) | 0x40u);
    const uint32_t clamp_bits =
        (((tex1_flags & abi::kDualTex1ClampU) != 0u) ? 0x10000000u : 0u) |
        (((tex1_flags & abi::kDualTex1ClampV) != 0u) ? 0x08000000u : 0u);
    const uint32_t texctl = 0x02000000u | mga_texctl_fmt_bits(tm.fmt) | 0x00000100u | clamp_bits | ((tex_w & 0x7FFu) << 9);
    const bool lin = (tex1_flags & abi::kDualTex1FilterLin) != 0u;
    const bool mip = (tex1_flags & abi::kDualTex1Mipmap) != 0u;
    const uint32_t texfilter = mga_texfilter_word(lin, mip, tm.mip_levels);
    const uint32_t bpp_bytes = tex_bpp_bytes(tm.fmt);
    const uint32_t org1 = (mip && tm.mip_levels > 1u && tm.mip_off[0] != 0u) ? (tm.mip_off[0] | 0x4u) : (tex_w * tex_h * bpp_bytes);
    const uint32_t org2 = (mip && tm.mip_levels > 2u && tm.mip_off[1] != 0u) ? (tm.mip_off[1] | 0x4u) : 0u;
    const uint32_t org3 = (mip && tm.mip_levels > 3u && tm.mip_off[2] != 0u) ? (tm.mip_off[2] | 0x4u) : 0u;
    const uint32_t org4 = (mip && tm.mip_levels > 4u && tm.mip_off[3] != 0u) ? (tm.mip_off[3] | 0x4u) : 0u;

    mga_emit(m, kMgaTexCtl2,   0x80008090u); // MGA_MAP1_ENABLE | MGA_DUALTEX | TC2_MAGIC | ckstransdis
    mga_emit(m, kMgaTexCtl,    texctl);
    mga_emit(m, kMgaTexFilter, texfilter);
    mga_emit(m, kMgaTexBorder, 0u);
    mga_emit(m, kMgaTexOrg,    tex_off | 0x4u);
    mga_emit(m, kMgaTexOrg1,   org1);
    mga_emit(m, kMgaTexOrg2,   org2);
    mga_emit(m, kMgaTexOrg3,   org3);
    mga_emit(m, kMgaTexOrg4,   org4);
    mga_emit(m, kMgaTexWidth,  tw);
    mga_emit(m, kMgaTexHeight, th);
    mga_emit(m, kMgaWr49,      0u);
    mga_emit(m, kMgaWr57,      0u);
    mga_emit(m, kMgaWr53,      0u);
    mga_emit(m, kMgaWr61,      0u);
    mga_emit(m, kMgaWr52,      tw | 0x40u);
    mga_emit(m, kMgaWr60,      th | 0x40u);
    mga_emit(m, kMgaTexTrans,  0x0000FFFFu);
    mga_emit(m, kMgaTexTransHi, 0x0000FFFFu);
    mga_emit(m, kMgaTexCtl2,   0x00008090u); // Restore Stage 0 selection with MGA_DUALTEX

    m->last_tex1_off = tex_off;
    m->last_tex1_w   = tex_w;
    m->last_tex1_h   = tex_h;
    m->last_tex1_fl  = tex1_flags;
}

bool mga_hw_draw_tex_tris(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                          uint32_t z_vram_off, bool z_write,
                          uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                          const abi::GpuTexVertex3dZ* verts, uint32_t tri_count) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!m->warp_enabled || !m->dma_enabled || !verts || tri_count == 0u) return false;
    if (pitch_px == 0 || pitch_px > 4096u || dst_vram_off >= m->base.vram_bytes) return false;
    if ((m->state_flags & (abi::k3dStateTexMirrorU | abi::k3dStateTexMirrorV)) != 0u) return false;
    if (tex_w < 8u || tex_h < 8u || tex_w > 2048u || tex_h > 2048u ||
        (tex_w & (tex_w - 1u)) != 0u || (tex_h & (tex_h - 1u)) != 0u) return false;
    const bool use_z = (z_vram_off != 0xFFFFFFFFu);
    if (use_z && z_vram_off >= m->base.vram_bytes) return false;

    const uint32_t z_cmp = mga_zmode_bits(m->state_flags);
    const uint32_t z_bits = use_z ? ((z_write ? kDwgAtypeZI : kDwgAtypeI) | z_cmp) : kDwgAtypeI;
    const uint32_t tdual0 = ((m->state_flags & abi::k3dStateTexAdd) != 0u)
        ? 0xC0420000u
        : (((m->state_flags & abi::k3dStateTexMod2x) != 0u)
            ? 0xC0608000u : 0xC0600000u);

    const uint32_t max_tris_per_kick = m->warp_vtx_slot_bytes / (static_cast<uint32_t>(sizeof(MgaWarpVtx1)) * 3u);
    const uint32_t pipe = (m->fog_enabled && m->warp_pipe_pa[2] != 0u) ? kMgaWarpPipeT1F : kMgaWarpPipeT1;
    uint32_t done = 0u;
    while (done < tri_count) {
        const uint32_t batch = (tri_count - done > max_tris_per_kick) ? max_tris_per_kick : (tri_count - done);
        const uint32_t vtx_bytes = batch * 3u * static_cast<uint32_t>(sizeof(MgaWarpVtx1));
        if (m->warp_vtx_tail + vtx_bytes > m->warp_vtx_slot_bytes || m->dma_tail + 768u > m->dma_slot_bytes) {
            mga_dma_flush(m);
            if (!m->dma_enabled) return false;
        }
        const uint32_t vtx_off = m->warp_vtx_off + m->dma_slot * m->warp_vtx_slot_bytes + m->warp_vtx_tail;
        auto* out = reinterpret_cast<MgaWarpVtx1*>(m->dma_va + vtx_off);

        constexpr float kInv65536 = 1.0f / 65536.0f;
        for (uint32_t i = 0; i < batch * 3u; ++i) {
            const auto& sv = verts[done * 3u + i];
            uint32_t c = sv.rgb;
            if ((c & 0xFF000000u) == 0u) c |= 0xFF000000u;
            out[i].x        = static_cast<float>(sv.x);
            out[i].y        = static_cast<float>(sv.y);
            out[i].z        = static_cast<float>(sv.z) * kInv65536;
            out[i].rhw      = (sv.q > 0) ? (static_cast<float>(sv.q) * kInv65536) : 1.0f;
            out[i].color    = c;
            out[i].specular = 0xFF000000u;
            out[i].u0       = static_cast<float>(sv.u) * kInv65536;
            out[i].v0       = static_cast<float>(sv.v) * kInv65536;
        }
        m->warp_vtx_tail += vtx_bytes;

        mga_apply_clip(m, pitch_px, true, dst_vram_off);
        mga_emit_warp_pipe(m, pipe);
        mga_emit_warp_tex0(m, tex_vram_off, tex_w, tex_h, false);
        if (mga_is_g400(m)) {
            mga_set_reg(m, m->last_tdual0, kMgaTDualStage0, tdual0);
            mga_set_reg(m, m->last_tdual1, kMgaTDualStage1, tdual0);
        }
        if (m->fog_enabled) mga_set_reg(m, m->last_fogcol, kMgaFogCol, m->fog_rgb);
        if (use_z) mga_set_reg(m, m->last_z_off, kMgaZOrg, z_vram_off);
        const bool use_fog = (pipe == kMgaWarpPipeT1F || pipe == kMgaWarpPipeT2F);
        mga_set_reg(m, m->last_maccess,   kMgaMAccess,   mga_3d_maccess(m, use_z, use_fog));
        mga_apply_stencil(m);
        mga_set_reg(m, m->last_pitch,     kMgaPitch,     pitch_px);
        mga_set_reg(m, m->last_src_off,   kMgaSrcOrg,    dst_vram_off);
        mga_set_reg(m, m->last_dst_off,   kMgaDstOrg,    dst_vram_off);
        mga_set_reg(m, m->last_fcol,      kMgaFCol,      0u);
        mga_set_reg(m, m->last_alphactrl, kMgaAlphaCtrl, mga_build_alphactrl(m, true, 255u));
        mga_set_reg(m, m->last_dwgctl,    kMgaDwgCtl,    kDwgTexTrap | z_bits | kDwgShiftZero | kDwgReplace);

        const uint32_t vtx_pa = m->dma_pa + vtx_off;
        mga_align_block(m);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaSecAddress, vtx_pa | 3u); // MGA_DMA_VERTEX
        mga_emit(m, kMgaSecEnd,     vtx_pa + vtx_bytes);
        done += batch;
    }
    return true;
}

bool mga_hw_draw_tex_tris_f(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                            uint32_t z_vram_off, bool z_write,
                            uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                            const abi::GpuWarpVtx1F* verts, uint32_t tri_count) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!m->warp_enabled || !m->dma_enabled || !verts || tri_count == 0u) return false;
    if (pitch_px == 0 || pitch_px > 4096u || dst_vram_off >= m->base.vram_bytes) return false;
    if ((m->state_flags & (abi::k3dStateTexMirrorU | abi::k3dStateTexMirrorV)) != 0u) return false;
    if (tex_w < 8u || tex_h < 8u || tex_w > 2048u || tex_h > 2048u ||
        (tex_w & (tex_w - 1u)) != 0u || (tex_h & (tex_h - 1u)) != 0u) return false;
    const bool use_z = (z_vram_off != 0xFFFFFFFFu);
    if (use_z && z_vram_off >= m->base.vram_bytes) return false;

    const uint32_t z_cmp = mga_zmode_bits(m->state_flags);
    const uint32_t z_bits = use_z ? ((z_write ? kDwgAtypeZI : kDwgAtypeI) | z_cmp) : kDwgAtypeI;
    const uint32_t tdual0 = ((m->state_flags & abi::k3dStateTexAdd) != 0u)
        ? 0xC0420000u
        : (((m->state_flags & abi::k3dStateTexMod2x) != 0u)
            ? 0xC0608000u : 0xC0600000u);

    const uint32_t max_tris_per_kick = m->warp_vtx_slot_bytes / (static_cast<uint32_t>(sizeof(MgaWarpVtx1)) * 3u);
    const uint32_t pipe = (m->fog_enabled && m->warp_pipe_pa[2] != 0u) ? kMgaWarpPipeT1F : kMgaWarpPipeT1;
    uint32_t done = 0u;
    while (done < tri_count) {
        const uint32_t batch = (tri_count - done > max_tris_per_kick) ? max_tris_per_kick : (tri_count - done);
        const uint32_t vtx_bytes = batch * 3u * static_cast<uint32_t>(sizeof(MgaWarpVtx1));
        if (m->warp_vtx_tail + vtx_bytes > m->warp_vtx_slot_bytes || m->dma_tail + 768u > m->dma_slot_bytes) {
            mga_dma_flush(m);
            if (!m->dma_enabled) return false;
        }
        const uint32_t vtx_off = m->warp_vtx_off + m->dma_slot * m->warp_vtx_slot_bytes + m->warp_vtx_tail;
        auto* dst_u32 = reinterpret_cast<uint32_t*>(m->dma_va + vtx_off);
        const auto* src_u32 = reinterpret_cast<const uint32_t*>(verts + done * 3u);
        const uint32_t words = vtx_bytes >> 2;
        for (uint32_t i = 0; i < words; ++i) dst_u32[i] = src_u32[i];
        m->warp_vtx_tail += vtx_bytes;

        mga_apply_clip(m, pitch_px, true, dst_vram_off);
        mga_emit_warp_pipe(m, pipe);
        mga_emit_warp_tex0(m, tex_vram_off, tex_w, tex_h, false);
        if (mga_is_g400(m)) {
            mga_set_reg(m, m->last_tdual0, kMgaTDualStage0, tdual0);
            mga_set_reg(m, m->last_tdual1, kMgaTDualStage1, tdual0);
        }
        if (m->fog_enabled) mga_set_reg(m, m->last_fogcol, kMgaFogCol, m->fog_rgb);
        if (use_z) mga_set_reg(m, m->last_z_off, kMgaZOrg, z_vram_off);
        const bool use_fog = (pipe == kMgaWarpPipeT1F || pipe == kMgaWarpPipeT2F);
        mga_set_reg(m, m->last_maccess,   kMgaMAccess,   mga_3d_maccess(m, use_z, use_fog));
        mga_apply_stencil(m);
        mga_set_reg(m, m->last_pitch,     kMgaPitch,     pitch_px);
        mga_set_reg(m, m->last_src_off,   kMgaSrcOrg,    dst_vram_off);
        mga_set_reg(m, m->last_dst_off,   kMgaDstOrg,    dst_vram_off);
        mga_set_reg(m, m->last_fcol,      kMgaFCol,      0u);
        mga_set_reg(m, m->last_alphactrl, kMgaAlphaCtrl, mga_build_alphactrl(m, true, 255u));
        mga_set_reg(m, m->last_dwgctl,    kMgaDwgCtl,    kDwgTexTrap | z_bits | kDwgShiftZero | kDwgReplace);

        const uint32_t vtx_pa = m->dma_pa + vtx_off;
        mga_align_block(m);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaSecAddress, vtx_pa | 3u);
        mga_emit(m, kMgaSecEnd,     vtx_pa + vtx_bytes);
        done += batch;
    }
    return true;
}

bool mga_hw_draw_dual_tex_tris(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                               uint32_t z_vram_off, bool z_write,
                               uint32_t tex0_vram_off, uint32_t tex0_w, uint32_t tex0_h,
                               uint32_t tex1_vram_off, uint32_t tex1_w, uint32_t tex1_h,
                               uint32_t tex1_flags,
                               const abi::GpuDualTexVertex3dZ* verts, uint32_t tri_count) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!m->warp_enabled || !m->dma_enabled || !verts || tri_count == 0u) return false;
    if (pitch_px == 0 || pitch_px > 4096u || dst_vram_off >= m->base.vram_bytes) return false;
    if ((m->state_flags & (abi::k3dStateTexMirrorU | abi::k3dStateTexMirrorV)) != 0u) return false;
    if (tex0_w < 8u || tex0_h < 8u || tex0_w > 2048u || tex0_h > 2048u ||
        (tex0_w & (tex0_w - 1u)) != 0u || (tex0_h & (tex0_h - 1u)) != 0u) return false;
    if (tex1_w < 8u || tex1_h < 8u || tex1_w > 2048u || tex1_h > 2048u ||
        (tex1_w & (tex1_w - 1u)) != 0u || (tex1_h & (tex1_h - 1u)) != 0u) return false;
    const bool use_z = (z_vram_off != 0xFFFFFFFFu);
    if (use_z && z_vram_off >= m->base.vram_bytes) return false;

    const uint32_t z_cmp = mga_zmode_bits(m->state_flags);
    const uint32_t z_bits = use_z ? ((z_write ? kDwgAtypeZI : kDwgAtypeI) | z_cmp) : kDwgAtypeI;
    const uint32_t tdual0 = ((m->state_flags & abi::k3dStateTexAdd) != 0u)
        ? 0xC0420000u
        : (((m->state_flags & abi::k3dStateTexMod2x) != 0u) ? 0xC0608000u : 0xC0600000u); // Stage 0: tex0 * diffuse (*2x)
    const uint32_t tdual1 = ((tex1_flags & abi::kDualTex1Decal) != 0u)
        ? 0x43526A0Bu // Stage 1 GL_DECAL: prev*(1-tex1_a) + tex1*tex1_a, alpha=prev
        : (((tex1_flags & abi::kDualTex1Add) != 0u)
            ? 0xC3420003u // Stage 1 GL_ADD: prev + tex1
            : (((tex1_flags & abi::kDualTex1Mod2x) != 0u)
                ? 0xC3608003u // Stage 1 GL_MODULATE * 2.0 (Quake overbright lightmap!)
                : 0xC3600003u)); // Stage 1 GL_MODULATE * 1.0

    const uint32_t max_tris_per_kick = m->warp_vtx_slot_bytes / (static_cast<uint32_t>(sizeof(MgaWarpVtx2)) * 3u);
    const uint32_t pipe = (m->fog_enabled && m->warp_pipe_pa[3] != 0u) ? kMgaWarpPipeT2F : kMgaWarpPipeT2;
    uint32_t done = 0u;
    while (done < tri_count) {
        const uint32_t batch = (tri_count - done > max_tris_per_kick) ? max_tris_per_kick : (tri_count - done);
        const uint32_t vtx_bytes = batch * 3u * static_cast<uint32_t>(sizeof(MgaWarpVtx2));
        if (m->warp_vtx_tail + vtx_bytes > m->warp_vtx_slot_bytes || m->dma_tail + 768u > m->dma_slot_bytes) {
            mga_dma_flush(m);
            if (!m->dma_enabled) return false;
        }
        const uint32_t vtx_off = m->warp_vtx_off + m->dma_slot * m->warp_vtx_slot_bytes + m->warp_vtx_tail;
        auto* out = reinterpret_cast<MgaWarpVtx2*>(m->dma_va + vtx_off);

        constexpr float kInv65536 = 1.0f / 65536.0f;
        for (uint32_t i = 0; i < batch * 3u; ++i) {
            const auto& sv = verts[done * 3u + i];
            uint32_t c = sv.rgb;
            if ((c & 0xFF000000u) == 0u) c |= 0xFF000000u;
            out[i].x        = static_cast<float>(sv.x);
            out[i].y        = static_cast<float>(sv.y);
            out[i].z        = static_cast<float>(sv.z) * kInv65536;
            out[i].rhw      = (sv.q > 0) ? (static_cast<float>(sv.q) * kInv65536) : 1.0f;
            out[i].color    = c;
            out[i].specular = 0xFF000000u;
            out[i].u0       = static_cast<float>(sv.u0) * kInv65536;
            out[i].v0       = static_cast<float>(sv.v0) * kInv65536;
            out[i].u1       = static_cast<float>(sv.u1) * kInv65536;
            out[i].v1       = static_cast<float>(sv.v1) * kInv65536;
        }
        m->warp_vtx_tail += vtx_bytes;

        mga_apply_clip(m, pitch_px, true, dst_vram_off);
        mga_emit_warp_pipe(m, pipe);
        mga_emit_warp_tex0(m, tex0_vram_off, tex0_w, tex0_h, true);
        mga_emit_warp_tex1(m, tex1_vram_off, tex1_w, tex1_h, tex1_flags);
        mga_set_reg(m, m->last_tdual0,    kMgaTDualStage0, tdual0);
        mga_set_reg(m, m->last_tdual1,    kMgaTDualStage1, tdual1);
        if (m->fog_enabled) mga_set_reg(m, m->last_fogcol, kMgaFogCol, m->fog_rgb);
        if (use_z) mga_set_reg(m, m->last_z_off, kMgaZOrg, z_vram_off);
        const bool use_fog = (pipe == kMgaWarpPipeT1F || pipe == kMgaWarpPipeT2F);
        mga_set_reg(m, m->last_maccess,   kMgaMAccess,   mga_3d_maccess(m, use_z, use_fog));
        mga_apply_stencil(m);
        mga_set_reg(m, m->last_pitch,     kMgaPitch,     pitch_px);
        mga_set_reg(m, m->last_src_off,   kMgaSrcOrg,    dst_vram_off);
        mga_set_reg(m, m->last_dst_off,   kMgaDstOrg,    dst_vram_off);
        mga_set_reg(m, m->last_fcol,      kMgaFCol,      0u);
        mga_set_reg(m, m->last_alphactrl, kMgaAlphaCtrl, mga_build_alphactrl(m, true, 255u));
        mga_set_reg(m, m->last_dwgctl,    kMgaDwgCtl,    kDwgTexTrap | z_bits | kDwgShiftZero | kDwgReplace);

        const uint32_t vtx_pa = m->dma_pa + vtx_off;
        mga_align_block(m);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaSecAddress, vtx_pa | 3u); // MGA_DMA_VERTEX
        mga_emit(m, kMgaSecEnd,     vtx_pa + vtx_bytes);
        done += batch;
    }
    return true;
}

bool mga_hw_draw_dual_tex_tris_f(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                                 uint32_t z_vram_off, bool z_write,
                                 uint32_t tex0_vram_off, uint32_t tex0_w, uint32_t tex0_h,
                                 uint32_t tex1_vram_off, uint32_t tex1_w, uint32_t tex1_h,
                                 uint32_t tex1_flags,
                                 const abi::GpuWarpVtx2F* verts, uint32_t tri_count) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!m->warp_enabled || !m->dma_enabled || !verts || tri_count == 0u) return false;
    if (pitch_px == 0 || pitch_px > 4096u || dst_vram_off >= m->base.vram_bytes) return false;
    if ((m->state_flags & (abi::k3dStateTexMirrorU | abi::k3dStateTexMirrorV)) != 0u) return false;
    if (tex0_w < 8u || tex0_h < 8u || tex0_w > 2048u || tex0_h > 2048u ||
        (tex0_w & (tex0_w - 1u)) != 0u || (tex0_h & (tex0_h - 1u)) != 0u) return false;
    if (tex1_w < 8u || tex1_h < 8u || tex1_w > 2048u || tex1_h > 2048u ||
        (tex1_w & (tex1_w - 1u)) != 0u || (tex1_h & (tex1_h - 1u)) != 0u) return false;
    const bool use_z = (z_vram_off != 0xFFFFFFFFu);
    if (use_z && z_vram_off >= m->base.vram_bytes) return false;

    const uint32_t z_cmp = mga_zmode_bits(m->state_flags);
    const uint32_t z_bits = use_z ? ((z_write ? kDwgAtypeZI : kDwgAtypeI) | z_cmp) : kDwgAtypeI;
    const uint32_t tdual0 = ((m->state_flags & abi::k3dStateTexAdd) != 0u)
        ? 0xC0420000u
        : (((m->state_flags & abi::k3dStateTexMod2x) != 0u) ? 0xC0608000u : 0xC0600000u);
    const uint32_t tdual1 = ((tex1_flags & abi::kDualTex1Decal) != 0u)
        ? 0x43526A0Bu
        : (((tex1_flags & abi::kDualTex1Add) != 0u)
            ? 0xC3420003u
            : (((tex1_flags & abi::kDualTex1Mod2x) != 0u)
                ? 0xC3608003u
                : 0xC3600003u));

    const uint32_t max_tris_per_kick = m->warp_vtx_slot_bytes / (static_cast<uint32_t>(sizeof(MgaWarpVtx2)) * 3u);
    const uint32_t pipe = (m->fog_enabled && m->warp_pipe_pa[3] != 0u) ? kMgaWarpPipeT2F : kMgaWarpPipeT2;
    uint32_t done = 0u;
    while (done < tri_count) {
        const uint32_t batch = (tri_count - done > max_tris_per_kick) ? max_tris_per_kick : (tri_count - done);
        const uint32_t vtx_bytes = batch * 3u * static_cast<uint32_t>(sizeof(MgaWarpVtx2));
        if (m->warp_vtx_tail + vtx_bytes > m->warp_vtx_slot_bytes || m->dma_tail + 768u > m->dma_slot_bytes) {
            mga_dma_flush(m);
            if (!m->dma_enabled) return false;
        }
        const uint32_t vtx_off = m->warp_vtx_off + m->dma_slot * m->warp_vtx_slot_bytes + m->warp_vtx_tail;
        auto* dst_u32 = reinterpret_cast<uint32_t*>(m->dma_va + vtx_off);
        const auto* src_u32 = reinterpret_cast<const uint32_t*>(verts + done * 3u);
        const uint32_t words = vtx_bytes >> 2;
        for (uint32_t i = 0; i < words; ++i) dst_u32[i] = src_u32[i];
        m->warp_vtx_tail += vtx_bytes;

        mga_apply_clip(m, pitch_px, true, dst_vram_off);
        mga_emit_warp_pipe(m, pipe);
        mga_emit_warp_tex0(m, tex0_vram_off, tex0_w, tex0_h, true);
        mga_emit_warp_tex1(m, tex1_vram_off, tex1_w, tex1_h, tex1_flags);
        mga_set_reg(m, m->last_tdual0,    kMgaTDualStage0, tdual0);
        mga_set_reg(m, m->last_tdual1,    kMgaTDualStage1, tdual1);
        if (m->fog_enabled) mga_set_reg(m, m->last_fogcol, kMgaFogCol, m->fog_rgb);
        if (use_z) mga_set_reg(m, m->last_z_off, kMgaZOrg, z_vram_off);
        const bool use_fog = (pipe == kMgaWarpPipeT1F || pipe == kMgaWarpPipeT2F);
        mga_set_reg(m, m->last_maccess,   kMgaMAccess,   mga_3d_maccess(m, use_z, use_fog));
        mga_apply_stencil(m);
        mga_set_reg(m, m->last_pitch,     kMgaPitch,     pitch_px);
        mga_set_reg(m, m->last_src_off,   kMgaSrcOrg,    dst_vram_off);
        mga_set_reg(m, m->last_dst_off,   kMgaDstOrg,    dst_vram_off);
        mga_set_reg(m, m->last_fcol,      kMgaFCol,      0u);
        mga_set_reg(m, m->last_alphactrl, kMgaAlphaCtrl, mga_build_alphactrl(m, true, 255u));
        mga_set_reg(m, m->last_dwgctl,    kMgaDwgCtl,    kDwgTexTrap | z_bits | kDwgShiftZero | kDwgReplace);

        const uint32_t vtx_pa = m->dma_pa + vtx_off;
        mga_align_block(m);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaDmaPad,     0u);
        mga_emit(m, kMgaSecAddress, vtx_pa | 3u);
        mga_emit(m, kMgaSecEnd,     vtx_pa + vtx_bytes);
        done += batch;
    }
    return true;
}

// Places the microcode of the pipes in use into the DMA memory, at multiples of 256 bytes. The file has Linux ihex_binrec
// records of be32 address, be16 length and data, padded to 4 bytes, one per pipe.
bool mga_install_warp(MgaDev* m, const uint8_t* fw, size_t len) {
    constexpr uint32_t kPipes[6] = {kMgaWarpPipeT1, kMgaWarpPipeT2, kMgaWarpPipeT1F, kMgaWarpPipeT2F, kMgaWarpPipeT1SF, kMgaWarpPipeT2SF};
    const uint32_t count = mga_is_g200(m) ? 8u : 16u;
    auto* dst = reinterpret_cast<uint8_t*>(m->dma_va + m->warp_ucode_off);
    uint32_t used = 0;
    size_t off = 0;
    for (uint32_t i = 0; i < count && off + 6u <= len; ++i) {
        const uint32_t n = static_cast<uint32_t>(fw[off + 4]) << 8 | fw[off + 5];
        if (n == 0u || off + 6u + n > len) break;
        for (uint32_t k = 0; k < 6u; ++k) {
            if (kPipes[k] != i || used + n > m->warp_vtx_off - m->warp_ucode_off) continue;
            for (uint32_t b = 0; b < n; ++b) dst[used + b] = fw[off + 6u + b];
            m->warp_pipe_pa[k] = m->dma_pa + m->warp_ucode_off + used;
            used = (used + n + 255u) & ~255u;
        }
        off = (off + 6u + n + 3u) & ~size_t(3u);
    }
    return m->warp_pipe_pa[0] && (mga_is_g200(m) || m->warp_pipe_pa[1]);
}

bool mga_load_warp_fw(abi::IoRing& ring, MgaDev* m) {
    const bool g200 = mga_is_g200(m);
    const char* const kPaths[2] = {
        g200 ? "/nfs/firmware/matrox/g200_warp.fw" : "/nfs/firmware/matrox/g400_warp.fw",
        g200 ? "/fs/lib/firmware/matrox/g200_warp.fw" : "/fs/lib/firmware/matrox/g400_warp.fw",
    };
    int32_t fd = -1;
    for (const char* p : kPaths) {
        int32_t r = abi::kErrAgain;
        for (uint32_t tries = 0; tries < 256u && r == abi::kErrAgain; ++tries) {
            r = usr::p9_open(ring, p, abi::kOpenRead);
            if (r == abi::kErrAgain) {
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 138));
            }
        }
        if (r >= 0) { fd = r; break; }
    }
    if (fd < 0) { m->base.hw_warp_info = 2u; return false; }

    const int32_t shmid = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 4096u, 0, 132));
    if (shmid <= 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 133));
        m->base.hw_warp_info = 3u;
        return false;
    }
    const uintptr_t shm_va = usr::shm_map(ring, static_cast<uint32_t>(shmid), 4096u);
    if (shm_va == 0) {
        usr::shm_unmap(ring, static_cast<uint32_t>(shmid));
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 133));
        m->base.hw_warp_info = 4u;
        return false;
    }
    static uint8_t fw_buf[20480];
    size_t fw_len = 0;
    const auto* sbuf = reinterpret_cast<const uint8_t*>(shm_va);
    while (fw_len < sizeof(fw_buf)) {
        size_t ch = sizeof(fw_buf) - fw_len;
        if (ch > 1024u) ch = 1024u;
        abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(ch), 0, 135);
        rd.flags = abi::kSqeFlagShm;
        rd.aux[0] = static_cast<uint32_t>(shmid);
        rd.offset = 0;
        rd.aux[1] = fw_len;
        int32_t rr = abi::kErrAgain;
        for (uint32_t tries = 0; tries < 256u && rr == abi::kErrAgain; ++tries) {
            rr = usr::ring_call(ring, rd);
            if (rr == abi::kErrAgain) {
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 139));
            }
        }
        if (rr <= 0) break;
        const size_t got = (static_cast<size_t>(rr) < ch) ? static_cast<size_t>(rr) : ch;
        for (size_t i = 0; i < got; ++i) fw_buf[fw_len + i] = sbuf[i];
        fw_len += got;
        if (got < ch) break;
    }
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 136));
    usr::shm_unmap(ring, static_cast<uint32_t>(shmid));

    if (!mga_install_warp(m, fw_buf, fw_len)) { m->base.hw_warp_info = 500000u + static_cast<uint32_t>(fw_len); return false; }
    mga_mb();
    if (!mga_warp_hw_init(m)) return false;
    m->warp_enabled = true;
    return true;
}

bool mga_warp_hw_init(MgaDev* m) {
    // Initialize WARP engine (mga_warp.c:127-160); also called after mga_engine_reset().
    const uintptr_t mmio = m->mmio;
    const bool g200 = mga_is_g200(m);
    mga_wait_idle_mmio(mmio);
    if (g200) {
        w32(mmio, kMgaWiAddr,  0u);          // MGA_WMODE_SUSPEND
        w32(mmio, kMgaWGetMsb, 0x00001606u);
        w32(mmio, kMgaWVtxSz,  7u);
    } else {
        w32(mmio, kMgaWiAddr2,    0u);       // MGA_WMODE_SUSPEND
        w32(mmio, kMgaWGetMsb,    0x00000E00u);
        w32(mmio, kMgaWVtxSz,     0x00001807u);
        w32(mmio, kMgaWAcceptSeq, 0x18000000u);
    }
    w32(mmio, kMgaWMisc, 0x0000000Bu); // WUCODECACHE (1<<0) | WMASTER (1<<1) | WCACHEFLUSH (1<<3)
    const uint32_t wmisc = r32(mmio, kMgaWMisc);
    if (wmisc != 0x00000003u) { m->base.hw_warp_info = 600000u + (wmisc & 0xFFFFu); return false; }
    m->warp_active_pipe = 0xFFu;
    return true;
}

// --- PipeLevel::kFixed: triangles of the shared T&L layer, clears, textures and blits of the pipe commands ---

// Pixel (0, 0) of a surface and its pitch in pixels
bool mga_surface(const pipe::Surface& s, uint32_t& off, uint32_t& pitch) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    if (s.pitch) {
        off = static_cast<uint32_t>(s.mem.vram), pitch = s.pitch / cpp;
    } else {
        pipe::Texture t;
        t.fmt = s.fmt, t.width = s.tex_width, t.height = s.tex_height, t.levels = s.levels;
        off = static_cast<uint32_t>(s.mem.vram) + level_offset(t, s.level), pitch = level_pitch(t, s.level);
    }
    return pitch && !(pitch & 31u) && pitch < 4096u && s.height < 4096u;
}

// Destination in pixels where the chip has no DSTORG and SRCORG: YDSTORG, part of the clip and source addresses
uint32_t mga_storm_org(const MgaDev* m, uint32_t off, uint32_t cpp) { return mga_is_storm(m) ? off / cpp : 0u; }

// The old hooks write all planes and have no YDSTORG: it is only set between these two
void mga_begin(MgaDev* m, uint32_t planes, uint32_t org) {
    if (planes != ~0u) mga_emit(m, kMgaPlnWt, planes);
    if (org) mga_emit(m, kMgaYDstOrg, org);
}
void mga_end(MgaDev* m, uint32_t planes, uint32_t org) {
    if (planes != ~0u) mga_emit(m, kMgaPlnWt, ~0u);
    if (org) mga_emit(m, kMgaYDstOrg, 0u);
}

void mga_fill(MgaDev* m, uint32_t off, uint32_t pitch, uint32_t cpp, const pipe::Rect& r, uint32_t pixel, uint32_t planes) {
    if (!planes) return;
    mga_warp_suspend(m);
    const uint32_t org = mga_storm_org(m, off, cpp);
    mga_set_clip(m, 0, 0, r.x + r.w, r.y + r.h, pitch, org);
    mga_set_reg(m, m->last_maccess, kMgaMAccess, cpp == 2 ? 1u : 2u);
    mga_set_reg(m, m->last_pitch, kMgaPitch, pitch);
    mga_set_reg(m, m->last_dst_off, kMgaDstOrg, off);
    mga_set_reg(m, m->last_dwgctl, kMgaDwgCtl, kDwgTrap | kDwgSolid | kDwgArZero | kDwgSgnZero | kDwgShiftZero | kDwgReplace);
    mga_set_reg(m, m->last_fcol, kMgaFCol, pixel);
    mga_begin(m, planes, org);
    mga_emit(m, kMgaFxBndry, (r.x + r.w) << 16 | r.x);
    mga_emit(m, kMgaYDstLen | kMgaExec, r.y << 16 | r.h);
    mga_end(m, planes, org);
    if (!m->dma_enabled) mga_mb();
}

// Part of a w x h target inside the scissor, false: none
bool mga_clip_rect(const pipe::State& st, uint32_t w, uint32_t h, pipe::Rect& r) {
    r = {0, 0, w, h};
    if (!st.scissor_en) return w && h;
    const pipe::Rect& s = st.scissor;
    if (s.x >= w || s.y >= h || !s.w || !s.h) return false;
    r = {s.x, s.y, s.w < w - s.x ? s.w : w - s.x, s.h < h - s.y ? s.h : h - s.y};
    return true;
}

bool mga_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    uint32_t off, pitch;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        if (!mga_surface(s, off, pitch)) return pipe_decline(*self, "clear: colour pitch", s.width);
        const uint32_t cpp = pipe::fmt_info(s.fmt).bytes, v = pack_constant(c.color);
        uint32_t px = v;
        if (cpp == 2) {
            auto field = [&c](uint32_t i, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c.color[i], 0.0f, 1.0f) * static_cast<float>(max))); };
            px = field(0, 31) << 11 | field(1, 63) << 5 | field(2, 31), px |= px << 16;
        }
        if (mga_clip_rect(st, s.width, s.height, r)) mga_fill(m, off, pitch, cpp, r, px, plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask));
    }
    if (const pipe::Surface& s = st.zs; (c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) && s.valid()) {
        if (!mga_surface(s, off, pitch)) return pipe_decline(*self, "clear: depth pitch", s.width);
        const bool z = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write), z16 = s.fmt == PipeFmt::kZ16Unorm;
        const double d = static_cast<double>(fm::clamp(c.depth, 0.0f, 1.0f));
        const uint32_t sten = !z16 && (c.mask & abi::kPipeClearStencil) ? (all ? 255u : st.ds.front.writemask) : 0u;
        uint32_t px = static_cast<uint32_t>(static_cast<int32_t>(d * (z16 ? 65535.0 : 16777215.0) + 0.5));
        px = z16 ? px | px << 16 : px | uint32_t{c.stencil} << 24;
        if (mga_clip_rect(st, s.width, s.height, r)) mga_fill(m, off, pitch, z16 ? 2 : 4, r, px, (z ? z16 ? ~0u : 0xffffffu : 0u) | sten << 24);
    }
    return true;
}

// State of one batch
struct MgaDraw {
    uint32_t dst = 0, pitch = 0, z = 0;
    pipe::Rect clip;
    uint32_t maccess = 0, dwgctl = 0, alphactrl = 0, stencil = 0, stencilctl = 0, planes = ~0u, fog_color = 0;
    float zscale = 1.0f;
    bool use_z = false, fog = false, sum = false; // sum: the vertices carry the secondary colour apart
    Combine c;
    TexRegs tex[2];
    bool repeat[2][2] = {}; // by stage and coordinate
};

// False: nothing to draw, or with `failed` set nothing the hardware can do
bool mga_prepare(MgaDev* m, const pipe::State& st, const tnl::Batch& b, bool warp, MgaDraw& d, bool& failed) {
    const FbDev* dev = &m->base;
    const bool g400 = mga_is_g400(m);
    const pipe::Surface &color = st.color[0], &zs = st.zs;
    const bool has_color = st.ncolor && color.valid();
    uint32_t zpitch = 0;
    failed = true;
    if (has_color && !mga_surface(color, d.dst, d.pitch)) return pipe_decline(*dev, "draw: colour pitch", color.width);
    if (zs.valid() && !mga_surface(zs, d.z, zpitch)) return pipe_decline(*dev, "draw: depth pitch", zs.width);
    if (has_color && zs.valid() && zpitch != d.pitch) return pipe_decline(*dev, "draw: depth pitch differs from colour", zpitch);
    if (!has_color && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    failed = false;
    if (!has_color) d.dst = d.z, d.pitch = zpitch, d.planes = 0; // depth only
    uint32_t w = has_color ? color.width : zs.width, h = has_color ? color.height : zs.height;
    if (has_color && zs.valid()) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    if (!mga_clip_rect(st, w, h, d.clip)) return false;

    const bool z24 = zs.fmt == PipeFmt::kZ24UnormS8Uint, stencil = st.ds.stencil && z24;
    const uint32_t stipple = b.fill && (st.rs.flags & abi::kPipeRsPolyStipple) ? stipple_index(dev, st, h) : 0u;
    if (!dwgctl(dev, st, stencil, stipple, d.dwgctl)) return false;
    if (stencil) stencil_regs(dev, st, d.stencil, d.stencilctl);
    if (has_color) d.planes = plane_mask(color.fmt, st.blend[0].color_mask);
    d.use_z = zs.valid(), d.zscale = z24 ? 16777215.0f / 16777216.0f : 65535.0f / 65536.0f;
    d.maccess = (pipe::fmt_info(has_color ? color.fmt : zs.fmt).bytes == 2 ? 1u : 2u) | (z24 ? kMgaMaZWidth24 : 0u);

    uint32_t units = tnl::tex_units(st);
    for (uint32_t n = units; n; n &= n - 1) {
        const auto u = static_cast<uint32_t>(__builtin_ctz(n));
        const pipe::Texture& t = st.tex[1][u].tex;
        if (sampled_fmt(t.fmt) && t.driver_layout && !(t.width & (t.width - 1u)) && !(t.height & (t.height - 1u))) continue;
        note(dev, "texture of this size or format"), units &= ~(1u << u);
    }
    d.c = g400 ? combine_g400(dev, st, units, warp) : combine_g200(dev, st, units);
    d.sum = pipe::color_sum(*st.ff) && warp && d.c.stages;
    if (d.sum) d.c.ctl2 |= kTc2Specular;
    else if (pipe::color_sum(*st.ff) && d.c.stages) note(dev, "colour sum without WARP microcode");
    for (uint32_t i = 0; i < d.c.stages; ++i) {
        const pipe::TexBinding& tb = st.tex[1][d.c.unit[i]];
        d.tex[i] = texture_regs(dev, tb, d.c, g400, warp);
        if (d.c.stages == 2) d.tex[i].ctl2 |= kTc2Dual | (i ? kTc2Map1 : 0u);
        for (uint32_t k = 0; k < 2; ++k) d.repeat[i][k] = tb.samp.wrap[k] == abi::PipeWrap::kRepeat || tb.samp.wrap[k] == abi::PipeWrap::kMirroredRepeat;
    }
    d.alphactrl = alphactrl(dev, st, d.c.alpha_sel);
    d.dwgctl |= d.c.stages ? kDwgTexTrap : kDwgTrap;
    if (st.ff->fog != abi::PipeFog::kOff) {
        if (warp) d.fog = true, d.maccess |= kMgaMaFogEn, d.fog_color = pack_constant(st.ff->fog_color) & 0xffffffu;
        else note(dev, "fog without WARP microcode");
    }
    return true;
}

// Registers both ways of drawing share, except DWGCTL
void mga_draw_state(MgaDev* m, const MgaDraw& d) {
    if (mga_is_g400(m) && d.c.stages) {
        mga_set_reg(m, m->last_tdual0, kMgaTDualStage0, d.c.td[0]);
        mga_set_reg(m, m->last_tdual1, kMgaTDualStage1, d.c.td[1]);
    }
    if (d.fog) mga_set_reg(m, m->last_fogcol, kMgaFogCol, d.fog_color);
    if (d.use_z) mga_set_reg(m, m->last_z_off, kMgaZOrg, d.z);
    mga_set_reg(m, m->last_maccess, kMgaMAccess, d.maccess);
    if (mga_is_g400(m)) {
        mga_set_reg(m, m->last_stencil, kMgaStencil, d.stencil);
        mga_set_reg(m, m->last_stencilctl, kMgaStencilCtl, d.stencilctl);
    }
    mga_set_reg(m, m->last_pitch, kMgaPitch, d.pitch);
    mga_set_reg(m, m->last_src_off, kMgaSrcOrg, d.dst);
    mga_set_reg(m, m->last_dst_off, kMgaDstOrg, d.dst);
    mga_set_reg(m, m->last_fcol, kMgaFCol, d.c.fcol);
    mga_set_reg(m, m->last_alphactrl, kMgaAlphaCtrl, d.alphactrl);
}

void mga_tex_regs(MgaDev* m, uint32_t stage, const TexRegs& t, uint32_t ctl2_after, bool warp) {
    mga_emit(m, kMgaTexCtl2, t.ctl2);
    mga_emit(m, kMgaTexCtl, t.ctl);
    mga_emit(m, kMgaTexFilter, t.filter);
    mga_emit(m, kMgaTexBorder, t.border);
    constexpr uintptr_t kOrg[5] = {kMgaTexOrg, kMgaTexOrg1, kMgaTexOrg2, kMgaTexOrg3, kMgaTexOrg4};
    for (uint32_t i = 0; i < 5; ++i) mga_emit(m, kOrg[i], t.org[i]);
    mga_emit(m, kMgaTexWidth, t.width);
    mga_emit(m, kMgaTexHeight, t.height);
    if (warp && mga_is_g200(m)) {
        mga_emit(m, kMgaWr24, t.width);
        mga_emit(m, kMgaWr34, t.height);
    } else if (warp) {
        mga_emit(m, kMgaWr49, 0u);
        mga_emit(m, kMgaWr57, 0u);
        mga_emit(m, kMgaWr53, 0u);
        mga_emit(m, kMgaWr61, 0u);
        if (!stage) mga_emit(m, kMgaWr52, 0x40u), mga_emit(m, kMgaWr60, 0x40u);
        mga_emit(m, stage ? kMgaWr52 : kMgaWr54, t.width);
        mga_emit(m, stage ? kMgaWr60 : kMgaWr62, t.height);
    }
    mga_emit(m, kMgaTexTrans, 0xffffu);
    mga_emit(m, kMgaTexTransHi, 0xffffu);
    if (ctl2_after != t.ctl2) mga_emit(m, kMgaTexCtl2, ctl2_after);
}

void mga_textures(MgaDev* m, const MgaDraw& d, bool warp) {
    if (!d.c.stages || (m->tex_stages == d.c.stages && m->tex_warp == warp && m->tex_set[0] == d.tex[0] &&
                        (d.c.stages == 1 || m->tex_set[1] == d.tex[1])))
        return;
    for (uint32_t i = 0; i < d.c.stages; ++i) mga_tex_regs(m, i, d.tex[i], d.tex[0].ctl2, warp), m->tex_set[i] = d.tex[i];
    m->last_tex_off = m->last_tex1_off = 0xffffffffu; // of the old hooks
    m->tex_stages = d.c.stages, m->tex_warp = warp;
}

uint32_t mga_twice(uint32_t argb) {
    uint32_t r = argb & 0xff000000u;
    for (uint32_t k = 0; k < 24; k += 8) {
        const uint32_t c = (argb >> k & 255u) * 2u;
        r |= (c < 255u ? c : 255u) << k;
    }
    return r;
}

// Coordinates of the stages for one triangle: s and t over q, and q. Repeated ones move close to 0, where the hardware
// has its precision.
struct MgaCoords {
    float u[2][3][2], q[3];
};
void mga_coords(const FbDev* dev, const MgaDraw& d, const tnl::Batch& b, uint32_t first, MgaCoords& o) {
    for (uint32_t i = 0; i < d.c.stages; ++i) {
        for (uint32_t k = 0; k < 3; ++k) {
            const float* t = b.tex(first + k, d.c.unit[i]);
            const float q = t[3] > 1e-6f ? t[3] : 1e-6f;
            if (!i) o.q[k] = q;
            else if (fm::fabs(q - o.q[k]) > 1e-4f * q) note(dev, "projective texture on one of two units");
            o.u[i][k][0] = t[0] / q, o.u[i][k][1] = t[1] / q;
        }
        for (uint32_t c = 0; c < 2; ++c) {
            if (!d.repeat[i][c]) continue;
            const float lo = fm::min(fm::min(o.u[i][0][c], o.u[i][1][c]), o.u[i][2][c]);
            if (!(fm::fabs(lo) < 1e6f) || (lo >= 0.0f && lo < 1.0f)) continue;
            const float by = fm::floor(lo);
            for (uint32_t k = 0; k < 3; ++k) o.u[i][k][c] -= by;
        }
    }
}

bool mga_draw_warp(MgaDev* m, const MgaDraw& d, const tnl::Batch& b) {
    const bool two = d.c.stages == 2;
    const uint32_t words = two ? 10u : 8u, tri_bytes = words * 12u, pipe = two ? kMgaWarpPipeT2SF : kMgaWarpPipeT1SF;
    const uint32_t most = m->warp_vtx_slot_bytes / tri_bytes;
    for (uint32_t done = 0, tris = b.verts / 3u; done < tris;) {
        const uint32_t n = tris - done < most ? tris - done : most, bytes = n * tri_bytes;
        // Before the vertices, as the G200 changes the slot here. The switch flushes the units with a pixel at the origin.
        if (m->warp_active_pipe != pipe) {
            mga_set_clip(m, 1, 1, 2, 2, d.pitch, 0);
            mga_emit_warp_pipe(m, pipe);
        }
        // space for the vertices and for all registers: a flush in between would change the slot
        if (m->warp_vtx_tail + bytes > m->warp_vtx_slot_bytes || m->dma_tail + 1024u > m->dma_slot_bytes) {
            mga_dma_flush(m);
            if (!m->dma_enabled) return false;
        }
        const uint32_t off = m->warp_vtx_off + m->dma_slot * m->warp_vtx_slot_bytes + m->warp_vtx_tail;
        auto* out = reinterpret_cast<uint32_t*>(m->dma_va + off);
        for (uint32_t t = 0; t < n; ++t) {
            MgaCoords tc;
            mga_coords(&m->base, d, b, (done + t) * 3u, tc);
            for (uint32_t k = 0; k < 3; ++k, out += words) {
                const tnl::Vertex& v = b.vertex((done + t) * 3u + k);
                const uint32_t argb = d.sum ? v.argb : tnl::color_with_spec(v);
                // the WARP samples at integer coordinates, rows 1/8 pixel lower
                const uint32_t head[6] = {fm::bits(v.x - 0.5f), fm::bits(v.y - 0.375f), fm::bits(v.z * d.zscale),
                                          fm::bits(d.c.stages ? v.rhw * tc.q[k] : v.rhw), d.c.double_color ? mga_twice(argb) : argb,
                                          (d.fog ? v.spec & 0xff000000u : 0xff000000u) | (d.sum ? v.spec & 0xffffffu : 0u)};
                for (uint32_t i = 0; i < 6; ++i) out[i] = abi::cpu_to_le32(head[i]);
                for (uint32_t i = 6; i < words; ++i) {
                    const uint32_t unit = (i - 6u) / 2u;
                    out[i] = unit < d.c.stages ? abi::cpu_to_le32(fm::bits(tc.u[unit][k][i & 1u])) : 0u;
                }
            }
        }
        m->warp_vtx_tail += bytes;
        mga_set_clip(m, d.clip.x, d.clip.y, d.clip.x + d.clip.w, d.clip.y + d.clip.h, d.pitch, 0);
        mga_textures(m, d, true);
        mga_draw_state(m, d);
        mga_set_reg(m, m->last_dwgctl, kMgaDwgCtl, d.dwgctl);
        mga_begin(m, d.planes, 0);
        const uint32_t pa = m->dma_pa + off;
        mga_align_block(m);
        mga_emit(m, kMgaDmaPad, 0u);
        mga_emit(m, kMgaDmaPad, 0u);
        mga_emit(m, kMgaSecAddress, pa | 3u); // MGA_DMA_VERTEX
        mga_emit(m, kMgaSecEnd, pa + bytes);
        mga_end(m, d.planes, 0);
        done += n;
    }
    return true;
}

// One triangle through the trapezoid registers, for cards without WARP microcode: edges at whole pixels
void mga_trapezoids(MgaDev* m, const MgaDraw& d, const tnl::Batch& b, uint32_t first) {
    MgaCoords tc;
    mga_coords(&m->base, d, b, first, tc);
    float qmax = 0.0f, q[3];
    for (uint32_t k = 0; k < 3; ++k) q[k] = b.vertex(first + k).rhw * (d.c.stages ? tc.q[k] : 1.0f), qmax = fm::max(qmax, q[k]);
    enum { kZ, kR, kG, kB, kA, kS, kT, kQ, kAttrs };
    struct Corner {
        int32_t x, y;
        double a[kAttrs];
    } c[3];
    for (uint32_t k = 0; k < 3; ++k) {
        const tnl::Vertex& v = b.vertex(first + k);
        uint32_t argb = tnl::color_with_spec(v);
        if (d.c.double_color) argb = mga_twice(argb);
        c[k].x = -fm::ifloor(0.5f - v.x), c[k].y = -fm::ifloor(0.5f - v.y); // first pixel with its centre inside
        // Z in 15 bits above 16 of fraction, colours above 15, coordinates above 24
        c[k].a[kZ] = static_cast<double>(v.z) * 32767.5 * 65536.0;
        for (uint32_t i = 0; i < 4; ++i) c[k].a[kR + i] = static_cast<double>(argb >> (i == 3 ? 24u : 16u - 8u * i) & 255u) * 32768.0;
        const float qn = qmax > 0.0f ? q[k] / qmax : 1.0f;
        for (uint32_t i = 0; i < 2; ++i) c[k].a[kS + i] = d.c.stages ? static_cast<double>(tc.u[0][k][i] * qn) * 16777216.0 : 0.0;
        c[k].a[kQ] = static_cast<double>(qn) * 16777216.0;
    }
    auto order = [&c](uint32_t i, uint32_t j) {
        if (c[i].y <= c[j].y) return;
        const Corner t = c[i];
        c[i] = c[j], c[j] = t;
    };
    order(0, 1), order(1, 2), order(0, 1);
    const int32_t dx1 = c[1].x - c[0].x, dy1 = c[1].y - c[0].y, dx2 = c[2].x - c[0].x, dy2 = c[2].y - c[0].y;
    const int32_t cross = dx1 * dy2 - dx2 * dy1; // corners are within -2049 and 4097 pixels (tnl::kPointReach)
    if (!cross) return;
    const uint32_t from = cross < 0 && !dy1 ? 1 : 0; // the corner the left edge starts at
    const double area = 1.0 / static_cast<double>(cross);
    auto setup = [&](uint32_t i, uintptr_t start, uintptr_t inc_x, uintptr_t inc_y, double max) {
        const double a1 = c[1].a[i] - c[0].a[i], a2 = c[2].a[i] - c[0].a[i], v = c[from].a[i];
        mga_emit(m, start, i >= kS ? clamp_zslope(v) : clamp_z15(v < max ? v : max));
        mga_emit(m, inc_x, clamp_zslope((a1 * dy2 - a2 * dy1) * area));
        mga_emit(m, inc_y, clamp_zslope((dx1 * a2 - dx2 * a1) * area));
    };
    constexpr double kColorMax = 255.0 * 32768.0 + 32767.0;
    if (d.use_z) setup(kZ, kMgaDr0, kMgaDr2, kMgaDr3, 2147483647.0);
    setup(kR, kMgaDr4, kMgaDr6, kMgaDr7, kColorMax);
    setup(kG, kMgaDr8, kMgaDr10, kMgaDr11, kColorMax);
    setup(kB, kMgaDr12, kMgaDr14, kMgaDr15, kColorMax);
    setup(kA, kMgaAlphaStart, kMgaAlphaXInc, kMgaAlphaYInc, kColorMax);
    if (d.c.stages) {
        setup(kS, kMgaTmr6, kMgaTmr0, kMgaTmr1, 0.0);
        setup(kT, kMgaTmr7, kMgaTmr2, kMgaTmr3, 0.0);
        setup(kQ, kMgaTmr8, kMgaTmr4, kMgaTmr5, 0.0);
    }
    const MgaEdge e02 = make_edge(c[0].x, c[0].y, c[2].x, c[2].y), e01 = make_edge(c[0].x, c[0].y, c[1].x, c[1].y),
                  e12 = make_edge(c[1].x, c[1].y, c[2].x, c[2].y);
    mga_emit(m, kMgaYDst, static_cast<uint32_t>(c[0].y));
    if (cross > 0) {
        emit_left_edge(m, e02);
        if (dy1) emit_right_edge(m, e01), emit_trap_run(m, e02, e01, dy1);
        if (c[2].y > c[1].y) emit_right_edge(m, e12), emit_trap_run(m, e02, e12, c[2].y - c[1].y);
    } else {
        emit_right_edge(m, e02);
        if (dy1) emit_left_edge(m, e01), emit_trap_run(m, e01, e02, dy1);
        if (c[2].y > c[1].y) emit_left_edge(m, e12), emit_trap_run(m, e12, e02, c[2].y - c[1].y);
    }
}

bool mga_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    const bool warp = m->warp_enabled && m->dma_enabled && m->warp_pipe_pa[4] && (mga_is_g200(m) || m->warp_pipe_pa[5]);
    MgaDraw d;
    bool failed;
    if (!mga_prepare(m, st, b, warp, d, failed)) return !failed;
    if (warp) return mga_draw_warp(m, d, b) || pipe_decline(*self, "draw: engine reset");
    const uint32_t org = mga_storm_org(m, d.dst, d.maccess & 2u ? 4u : 2u);
    mga_warp_suspend(m);
    mga_set_clip(m, d.clip.x, d.clip.y, d.clip.x + d.clip.w, d.clip.y + d.clip.h, d.pitch, org);
    mga_textures(m, d, false);
    mga_draw_state(m, d);
    mga_set_reg(m, m->last_dwgctl, kMgaDwgCtl, d.dwgctl);
    mga_begin(m, d.planes, org);
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) mga_trapezoids(m, d, b, i);
    mga_end(m, d.planes, org);
    m->last_alpha_start = 0xffffffffu, m->alpha_inc_zeroed = false;
    if (!m->dma_enabled) mga_mb();
    return true;
}

// Two texture units, stencil and 24 bits of depth: the trapezoid path has neither
bool mga_dual(const MgaDev* m) { return mga_is_g400(m) && m->warp_pipe_pa[5]; }

bool mga_depth_fmt(const MgaDev* m, PipeFmt f) {
    return f == PipeFmt::kZ16Unorm || (f == PipeFmt::kZ24UnormS8Uint && mga_dual(m));
}

uint64_t mga_pipe_tex_size(FbDev* self, const pipe::Texture& t) {
    const auto* m = reinterpret_cast<const MgaDev*>(self);
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::k1D || t.target == abi::PipeTexTarget::kRect;
    if (!flat || t.depth != 1 || t.samples > 1 || t.width > 2048 || t.height > 2048 || !(sampled_fmt(t.fmt) || mga_depth_fmt(m, t.fmt))) return 0;
    const bool pow2 = !(t.width & (t.width - 1u)) && !(t.height & (t.height - 1u));
    return pow2 || t.levels == 1 ? level_offset(t, t.levels) : 0; // other sizes are render targets only
}

// Rows of a level through the aperture, in memory order
bool mga_tex_rows(MgaDev* m, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes, pitch = level_pitch(t, level) * cpp, row = w * cpp;
    const uint64_t at = t.mem.vram + level_offset(t, level);
    if (at + uint64_t{y + h - 1u} * pitch + x * cpp + row > m->base.vram_bytes) return false;
    auto* base = reinterpret_cast<volatile uint8_t*>(m->base.pixels) + at + size_t{y} * pitch + x * cpp;
    for (uint32_t r = 0; r < h; ++r, base += pitch, data += row) {
        uint32_t i = 0;
        auto unit = [&](auto v) {
            auto* p = reinterpret_cast<volatile decltype(v)*>(base + i);
            if (write) {
                __builtin_memcpy(&v, data + i, sizeof(v));
                *p = v;
            } else {
                v = *p;
                __builtin_memcpy(data + i, &v, sizeof(v));
            }
            i += sizeof(v);
        };
        if ((reinterpret_cast<uintptr_t>(base) & 2u) && row) unit(uint16_t{});
        while (i + 4u <= row) unit(uint32_t{});
        if (i < row) unit(uint16_t{});
    }
    return true;
}

bool mga_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const void* data) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    auto* src = static_cast<const uint8_t*>(data);
    mga_wait_idle(self);
    m->tex_stages = 0; // the next draw loads the texture again
    const uint32_t pitch = level_pitch(t, level);
    // the engine writes faster than the CPU; its upload needs DSTORG
    if (pipe::fmt_info(t.fmt).bytes == 4 && pitch >= 32u && size_t{w} * h >= 16u && !mga_is_storm(m)) {
        gpu::Vec<uint32_t> px;
        if (!px.resize(size_t{w} * h)) return false;
        for (size_t i = 0; i < px.size(); ++i) px[i] = abi::rd_le32(src + i * 4u);
        if (mga_hw_upload_tex(self, static_cast<uint32_t>(t.mem.vram) + level_offset(t, level), pitch, level_dim(t.height, level), x, y, w, h,
                              px.data()))
            return true;
    }
    return mga_tex_rows(m, t, level, x, y, w, h, const_cast<uint8_t*>(src), true);
}

bool mga_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                       void* data) {
    mga_wait_idle(self);
    return mga_tex_rows(reinterpret_cast<MgaDev*>(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size; gpu-srv does the others on the CPU
bool mga_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr,
                   abi::PipeFilter, bool mirror_x, bool mirror_y) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    uint32_t dst, dpitch, src, spitch;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!mga_surface(ds, dst, dpitch) || !mga_surface(ss, src, spitch)) return pipe_decline(*self, "blit: pitch");
    const bool back = dst == src && (dr.y > sr.y || (dr.y == sr.y && dr.x > sr.x)); // an overlap needs the other direction
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes, org = mga_storm_org(m, dst, cpp);
    mga_warp_suspend(m);
    mga_set_clip(m, 0, 0, dr.x + dr.w, dr.y + dr.h, dpitch, org);
    mga_set_reg(m, m->last_maccess, kMgaMAccess, cpp == 2 ? 1u : 2u);
    mga_set_reg(m, m->last_pitch, kMgaPitch, dpitch);
    mga_set_reg(m, m->last_src_off, kMgaSrcOrg, src);
    mga_set_reg(m, m->last_dst_off, kMgaDstOrg, dst);
    mga_set_reg(m, m->last_dwgctl, kMgaDwgCtl, kDwgBitBlt | kDwgShiftZero | (back ? 0u : kDwgSgnZero) | kDwgBfCol | kDwgReplace);
    const uint32_t row = sr.y + (back ? sr.h - 1u : 0u), left = mga_storm_org(m, src, cpp) + row * spitch + sr.x, right = left + sr.w - 1u;
    mga_begin(m, ~0u, org);
    if (back) mga_emit(m, kMgaSgn, 5u);
    mga_emit(m, kMgaAr5, back ? 0u - spitch : spitch);
    mga_emit(m, kMgaAr0, back ? left : right);
    mga_emit(m, kMgaAr3, back ? right : left);
    mga_emit(m, kMgaFxBndry, (dr.x + dr.w - 1u) << 16 | dr.x);
    mga_emit(m, kMgaYDstLen | kMgaExec, (dr.y + (back ? dr.h - 1u : 0u)) << 16 | dr.h);
    mga_end(m, ~0u, org);
    m->tex_stages = 0;
    if (!m->dma_enabled) mga_mb();
    return true;
}

void mga_pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const auto* m = reinterpret_cast<const MgaDev*>(self);
    const bool g400 = mga_is_g400(m);
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = 2048, c.max_fs_units = mga_dual(m) ? 2 : 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate);
    if (g400) c.env_ops |= bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kAddSigned) | bit(PipeEnvOp::kSubtract);
    c.blend_src = 0x43f3, c.blend_dst = 0x3cf; // the factors alphactrl() has
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd), c.stencil_ops = mga_dual(m) ? 0xffu : 0u;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask;
    c.target_align = 32; // PITCH
}

uint32_t mga_pipe_fmt_caps(FbDev* self, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (sampled_fmt(f)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kB5G6R5Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return mga_depth_fmt(reinterpret_cast<const MgaDev*>(self), f) ? c | abi::kFmtCapRender : c;
}

void mga_init_pipe(FbDev& b) {
    b.pipe_caps = mga_pipe_caps, b.pipe_fmt_caps = mga_pipe_fmt_caps;
    b.pipe_tex_size = mga_pipe_tex_size, b.pipe_tex_write = mga_pipe_tex_write, b.pipe_tex_read = mga_pipe_tex_read;
    b.pipe_clear = mga_pipe_clear, b.pipe_blit = mga_pipe_blit, b.draw_tris = mga_draw_tris;
}

bool mga_hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!argb64x64 || !m->base.pixels || m->base.vram_bytes < 8192u) return false;
    const uint32_t cur_off = static_cast<uint32_t>((m->base.vram_bytes - 4096u) & ~0xFFFu);
    uint8_t enc[1024];
    abi::cursor::encode_2bpp_planes_msb(argb64x64, enc);
    auto* dst = reinterpret_cast<volatile uint8_t*>(m->base.pixels) + cur_off;
    for (size_t i = 0; i < sizeof(enc); ++i) dst[i] = enc[i];
    mga_mb();

    // Program MGA1064 cursor VRAM address & 3-color palette
    w_dac(m->mmio, kDacXCurCtrl, 0x00u);
    w_dac(m->mmio, kDacXCurAddL, static_cast<uint8_t>((cur_off >> 10) & 0xFFu));
    w_dac(m->mmio, kDacXCurAddH, static_cast<uint8_t>((cur_off >> 18) & 0x3Fu));
    w_dac(m->mmio, kDacXCurCol0R, 0x00u); w_dac(m->mmio, kDacXCurCol0G, 0x00u); w_dac(m->mmio, kDacXCurCol0B, 0x00u);
    w_dac(m->mmio, kDacXCurCol1R, 0xFFu); w_dac(m->mmio, kDacXCurCol1G, 0xFFu); w_dac(m->mmio, kDacXCurCol1B, 0xFFu);
    w_dac(m->mmio, kDacXCurCol2R, 0x38u); w_dac(m->mmio, kDacXCurCol2G, 0xB2u); w_dac(m->mmio, kDacXCurCol2B, 0xACu);
    m->cursor_vram_off = cur_off;
    m->cursor_hot_x = hot_x < 64u ? hot_x : 0u;
    m->cursor_hot_y = hot_y < 64u ? hot_y : 0u;
    m->cursor_ready = true;
    return true;
}

bool mga_hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* m = reinterpret_cast<MgaDev*>(self);
    if (!m->cursor_ready) return false;
    int32_t px = x + 64 - static_cast<int32_t>(m->cursor_hot_x);
    int32_t py = y + 64 - static_cast<int32_t>(m->cursor_hot_y);
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    w8(m->mmio, kMgaCurPosXL, static_cast<uint8_t>(px & 0xFF));
    w8(m->mmio, kMgaCurPosXH, static_cast<uint8_t>((px >> 8) & 0x0F));
    w8(m->mmio, kMgaCurPosYL, static_cast<uint8_t>(py & 0xFF));
    w8(m->mmio, kMgaCurPosYH, static_cast<uint8_t>((py >> 8) & 0x0F));
    w_dac(m->mmio, kDacXCurCtrl, visible ? 0x03u : 0x00u);
    return true;
}

size_t mga_probe_vram_bytes(volatile uint32_t* fb, size_t max_bytes) {
    if (!fb || max_bytes <= 2u * 1024u * 1024u) return max_bytes;
    constexpr uint32_t kPat0 = 0xA55A5678u;
    constexpr uint32_t kPatP = 0x55AA1234u;
    size_t detected = 2u * 1024u * 1024u;
    for (size_t probe = 2u * 1024u * 1024u; probe < max_bytes; probe <<= 1) {
        const size_t idx = probe >> 2;
        const uint32_t orig0 = fb[0];
        const uint32_t origP = fb[idx];
        fb[0] = kPat0;
        fb[idx] = kPatP;
        mga_mb();
        const uint32_t v0 = fb[0];
        const uint32_t vP = fb[idx];
        fb[idx] = origP;
        fb[0] = orig0;
        mga_mb();
        if (vP != kPatP || v0 != kPat0) {
            return probe;
        }
        detected = probe << 1;
    }
    return (detected < max_bytes) ? detected : max_bytes;
}

} // namespace

FbDev* probe_matrox_mga_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // BAR0 = framebuffer aperture, BAR1 = 16 KiB control registers (1064SG/2164W/G-series).
    if (abi::pci_bar_va(pinfo, 0) == 0 || abi::pci_bar_va(pinfo, 1) == 0) return nullptr;

    MgaDev& m = g_mga;
    m = MgaDev{};
    m.mmio      = abi::pci_bar_va(pinfo, 1);
    m.ring      = &ring;
    m.device_id = pinfo.device;
    m.pci_rev   = pinfo.rev;
    m.irq       = pinfo.irq;
    switch (pinfo.device) {
        case abi::kPciDevMatrox1064SG:
        case abi::kPciDevMatrox1064SG_2:
            m.chipset = MgaChipset::kStorm1064; m.base.name = "matrox-1064sg"; break;
        case abi::kPciDevMatrox2164W:
        case abi::kPciDevMatrox2164W_AGP:
            m.chipset = MgaChipset::kStorm2164; m.base.name = "matrox-2164w"; break;
        case abi::kPciDevMatroxG200_PCI:
        case abi::kPciDevMatroxG200:
            m.chipset = MgaChipset::kG200; m.base.name = "matrox-g200"; break;
        case abi::kPciDevMatroxG550:
            m.chipset = MgaChipset::kG550; m.base.name = "matrox-g550"; break;
        default:
            m.chipset = MgaChipset::kG400;
            m.base.name = (pinfo.rev >= 0x80u) ? "matrox-g450" : "matrox-g400";
            break;
    }
    m.is_g450_dac = (m.chipset == MgaChipset::kG550) ||
                    (m.device_id == abi::kPciDevMatroxG400 && m.pci_rev >= 0x80u);

    // Claim PCI IRQ for MGA_SOFTRAP DMA fence completion (falls back gracefully to MMIO polling).
    if (pinfo.irq != 0u) {
        w32(m.mmio, kMgaIEn, 0u);
        w32(m.mmio, kMgaIClear, 0xFFFFFFFFu);
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 133)) == 0) {
            m.irq_claimed = true;
            w32(m.mmio, kMgaIEn, kMgaSoftTrapBit);
        }
    }

    const size_t chip_max_vram = mga_is_storm(&m) ? (8u * 1024u * 1024u)
                               : (m.chipset == MgaChipset::kG200) ? (16u * 1024u * 1024u)
                               : (32u * 1024u * 1024u);
    const size_t bar_vram = (pinfo.bar[0].map_size < chip_max_vram)
        ? static_cast<size_t>(pinfo.bar[0].map_size) : chip_max_vram;
    auto* fb_ptr = reinterpret_cast<volatile uint32_t*>(abi::pci_bar_va(pinfo, 0));
    const size_t mapped_vram = mga_probe_vram_bytes(fb_ptr, bar_vram);

    m.base.hw_present         = true;
    m.base.hw_2d_accel        = true;
    m.base.hw_3d_accel        = true;
    m.base.hw_tex16           = !mga_is_storm(&m);
    m.base.hw_stencil         = mga_is_g400(&m);
    m.base.hw_cursor          = true;
    m.base.pixels             = fb_ptr;
    m.base.vram_bytes         = mapped_vram;
    m.base.hw_fill_rect       = mga_hw_fill_rect;
    m.base.hw_blit_2d         = mga_hw_blit_2d;
    m.base.hw_blit_mono1bpp   = mga_hw_blit_mono1bpp;
    m.base.hw_set_mode        = mga_hw_set_mode;
    m.base.hw_set_scanout     = mga_hw_set_scanout;
    m.base.hw_wait_idle       = mga_wait_idle;
    m.base.hw_clear_z16       = mga_hw_clear_z16;
    m.base.hw_clear_z24s8     = mga_is_g400(&m) ? mga_hw_clear_z24s8 : nullptr;
    m.base.hw_draw_gouraud_tri = mga_hw_draw_gouraud_tri;
    m.base.hw_draw_tex_tri     = mga_hw_draw_tex_tri;
    m.base.hw_upload_tex       = mga_hw_upload_tex;
    m.base.hw_set_3d_state     = mga_hw_set_3d_state;
    m.base.hw_set_alpha_func   = mga_hw_set_alpha_func;
    m.base.hw_set_fog          = mga_hw_set_fog;
    m.base.hw_set_stencil      = mga_is_g400(&m) ? mga_hw_set_stencil : nullptr;
    m.base.hw_set_z_format     = mga_is_g400(&m) ? mga_hw_set_z_format : nullptr;
    m.base.hw_set_tex_meta     = mga_hw_set_tex_meta;
    m.base.hw_cursor_set       = mga_hw_cursor_set;
    m.base.hw_cursor_move      = mga_hw_cursor_move;

    // Allocate contiguous <4 GiB DMA memory:
    // - G200/G400/G450/G550: try 256 KiB (2x32 KiB primary + 8 KiB ucode + 2x92 KiB vertex slots),
    //   falling back to 64 KiB (2x8 KiB primary + 8 KiB ucode + 2x20 KiB vertex slots).
    // - Storm (1064SG / 2164W): 16 KiB (2x8 KiB primary DMA, non-WARP trapezoid path).
    const bool want_warp = !mga_is_storm(&m);
    auto try_dma = [&](uint32_t total, uint32_t pslot, uint32_t uoff, uint32_t voff, uint32_t vslot) -> bool {
        uint64_t dma_pa = 0;
        abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, mga_dma_va_base(), total, 0, 131);
        dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
        if (usr::ring_call(ring, dma_sqe) == 0 && dma_pa != 0 &&
            dma_pa + total <= 0xFFFFFFFFULL && (dma_pa & 0x3Fu) == 0u) {
            m.dma_va              = mga_dma_va_base();
            m.dma_pa              = static_cast<uint32_t>(dma_pa);
            m.dma_slot_bytes      = pslot;
            m.warp_ucode_off      = uoff;
            m.warp_vtx_off        = voff;
            m.warp_vtx_slot_bytes = vslot;
            m.dma_enabled         = true;
            return true;
        }
        return false;
    };
    bool dma_ok = false;
    if (want_warp) {
        dma_ok = try_dma(262144u, 32768u, 65536u, 73728u, 94208u) ||
                 try_dma(65536u,   8192u, 16384u, 24576u, 20480u);
    } else {
        dma_ok = try_dma(16384u, 8192u, 0u, 0u, 0u);
    }
    if (dma_ok) {
        if (want_warp && mga_load_warp_fw(ring, &m)) {
            m.base.hw_warp1          = true;
            m.base.hw_draw_tex_tris  = mga_hw_draw_tex_tris;
            m.base.hw_draw_tex_tris_f = mga_hw_draw_tex_tris_f;
            if (mga_is_g400(&m)) {
                m.base.hw_dual_tex             = true;
                m.base.hw_draw_dual_tex_tris   = mga_hw_draw_dual_tex_tris;
                m.base.hw_draw_dual_tex_tris_f = mga_hw_draw_dual_tex_tris_f;
            }
        }
    } else {
        m.base.hw_warp_info = 1u;
    }

    mga_init_pipe(m.base);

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

    // No VBE/GOP mode active: probe monitor EDID over DDC2B (G200/G400/G450/G550) and natively modeset.
    uint32_t pref_w = 1024u, pref_h = 768u;
    if (!mga_is_storm(&m)) {
        i2c::BitBang ddc;
        edid_ddc_init(ddc, &kMgaDdcOps, reinterpret_cast<void*>(m.mmio), "mga DDC");
        static EdidModeInfo s_mga_edid{};
        s_mga_edid = EdidModeInfo{};
        if (edid_read(ddc.ad, &s_mga_edid)) {
            m.base.edid_data = s_mga_edid.raw;
            m.base.edid_len  = sizeof(s_mga_edid.raw);
            edid_pick_supported_mode(s_mga_edid, &pref_w, &pref_h);
        }
    }
    if (!mga_hw_set_mode(&m.base, pref_w, pref_h, 32u)) return nullptr;
    return &m.base;
}

} // namespace fb
