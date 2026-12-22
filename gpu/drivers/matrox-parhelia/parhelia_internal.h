// Matrox Parhelia (Parhelia-512, Parhelia8x, Parhelia-LX, P690): registers, chip table, DMA CS
// Ported from René Rebe's Linux DRM & Mesa Parhelia drivers (git-parhelia).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/pci.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"

namespace fb::parhelia {

enum class ClockFamily : uint8_t { kHslpar, kSun90 };
enum class OutputFamily : uint8_t { kOriginal, kLx, kP690 };

struct ChipInfo {
    uint16_t     device;
    const char*  name;
    uint8_t      tex_units;
    ClockFamily  clock_family;
    OutputFamily output_family;
    uint32_t     max_clock_khz;
};

constexpr ChipInfo kChips[] = {
    {abi::kPciDevMatroxParhelia512, "matrox-parhelia-512", 4, ClockFamily::kHslpar, OutputFamily::kOriginal, 400000u},
    {abi::kPciDevMatroxParhelia8x,  "matrox-parhelia-8x",  4, ClockFamily::kHslpar, OutputFamily::kOriginal, 400000u},
    {abi::kPciDevMatroxParheliaLx,  "matrox-parhelia-lx",  2, ClockFamily::kHslpar, OutputFamily::kLx,       400000u},
    {abi::kPciDevMatroxParheliaLx2, "matrox-parhelia-lx2", 2, ClockFamily::kSun90,  OutputFamily::kLx,       400000u},
    {abi::kPciDevMatroxP690,        "matrox-p690",         2, ClockFamily::kSun90,  OutputFamily::kP690,     400000u},
};

// ---------------------------------------------------------------------------
// MMIO registers
// ---------------------------------------------------------------------------
constexpr uint32_t kMmioWriteback    = 0x0400u;
constexpr uint32_t kMmioRingStart    = 0x0404u;
constexpr uint32_t kMmioRingEnd      = 0x0408u; // end | 3
constexpr uint32_t kMmioFenceDone    = 0x041Cu;
constexpr uint32_t kMmioBmStatus     = 0x08F0u;
constexpr uint32_t kMmioIrqStatus    = 0x08F4u;
constexpr uint32_t kMmioIrqAck       = 0x08F8u;
constexpr uint32_t kMmioIrqMask      = 0x08FCu;
constexpr uint32_t kIrqVblankHead0   = 1u << 1;
constexpr uint32_t kIrqEngine        = 1u << 16;

// Pixel synthesisers
constexpr uint32_t kRegFsHslparPix   = 0x0E18u;
constexpr uint32_t kRegFsSun90Fs2    = 0x0E38u; // Head 0
constexpr uint32_t kRegFsSun90Fs3    = 0x0E3Cu; // Head 1

// Display controllers (head 0 = 0x1800 / 0x1900, head 1 = 0x1A00 / 0x1B00)
constexpr uint32_t kDcBase           = 0x1800u;
constexpr uint32_t kDctBase          = 0x1900u;
constexpr uint32_t kDcStride         = 0x0200u;

constexpr uint32_t kDcCtrl           = 0x000u;
constexpr uint32_t kDcXpan           = 0x004u;
constexpr uint32_t kDcHdisp          = 0x008u;
constexpr uint32_t kDcStart          = 0x024u;
constexpr uint32_t kDcFormat         = 0x034u;
constexpr uint32_t kDcLutIndex       = 0x038u;
constexpr uint32_t kDcLutR           = 0x03Cu;
constexpr uint32_t kDcLutG           = 0x040u;
constexpr uint32_t kDcLutB           = 0x044u;
constexpr uint32_t kDcYpan           = 0x048u;
constexpr uint32_t kDcVdisp          = 0x04Cu;
constexpr uint32_t kDcParams         = 0x088u;
constexpr uint32_t kDcLutLatch       = 1u << 31;

constexpr uint32_t kDctMisc          = 0x000u;
constexpr uint32_t kDctHtiming       = 0x008u;
constexpr uint32_t kDctHtiming2      = 0x010u;
constexpr uint32_t kDctHsync         = 0x014u;
constexpr uint32_t kDctVtiming       = 0x020u;
constexpr uint32_t kDctVtiming2      = 0x02Cu;
constexpr uint32_t kDctVsync         = 0x030u;
constexpr uint32_t kDctVsyncEnd      = 0x05Cu;
constexpr uint32_t kDctReset         = 0x00030000u;

// DCM clock routing, priority, output gates, DAC/DVO, DDC, VGA MISC
constexpr uint32_t kDcmClkCtlA       = 0x1C00u;
constexpr uint32_t kDcmClkCtlB       = 0x1C04u;
constexpr uint32_t kDcmClkCtlHead    = 0x1C08u;
constexpr uint32_t kDcmPriorityA     = 0x1C14u;
constexpr uint32_t kDcmPriorityB     = 0x1C18u;
constexpr uint32_t kRegDac1          = 0x1C18u; // upper bits on original/LX/P690
constexpr uint32_t kRegDac2          = 0x1C1Cu;
constexpr uint32_t kRegDvoXbar       = 0x1C20u;
constexpr uint32_t kRegDvoPwr        = 0x1C24u;
constexpr uint32_t kRegDvoData       = 0x1C2Cu;
constexpr uint32_t kRegDvoFormat2    = 0x1C34u;
constexpr uint32_t kRegDvoSync2      = 0x1C3Cu;
constexpr uint32_t kRegOutputGate    = 0x1C44u;
constexpr uint32_t kRegDdc           = 0x1C48u;
constexpr uint32_t kRegDdcChannel    = 0x1C4Cu;
constexpr uint32_t kVgaMiscW         = 0x1FC2u;
constexpr uint32_t kVgaMiscR         = 0x1FCCu;

constexpr uint32_t kDcmClkMuxMask    = 0x00000003u;
constexpr uint32_t kDcmClkMuxPll     = 0x00000002u;
constexpr uint32_t kDcmClkHold       = 0x00000020u;
constexpr uint32_t kDcmClkRstRoute   = 0x00000010u;
constexpr uint32_t kDcmClkRstStrobe  = 1u << 24;
constexpr uint32_t kDcmClkBit10      = 1u << 10;
constexpr uint32_t kDcmClkSelShift   = 6u;
constexpr uint32_t kDcmClkSelMask    = 0xFu << 6;
constexpr uint32_t kDcmModeVga       = 1u << 0;
constexpr uint32_t kDcmModeHires     = 1u << 1;
constexpr uint32_t kDcmPriorityMask  = 0x00000707u;
constexpr uint32_t kDdcChannelOn     = 1u << 8;

// ---------------------------------------------------------------------------
// 3D / 2D indexed engine registers (reg = 0x1000 + index * 4)
// ---------------------------------------------------------------------------
constexpr uint32_t kP3dRegBase       = 0x1000u;
constexpr uint32_t kP3dBreak         = 0xFFFFFFFFu;
constexpr uint32_t kP3dCallHdr       = 0x20292820u;

constexpr uint32_t kRStream0         = 0x1000u;
constexpr uint32_t kRStride0         = 0x1040u;
constexpr uint32_t kRVtxCap          = 0x1060u;
constexpr uint32_t kRVtxCapHi        = 0x1064u;
constexpr uint32_t kRPrimWord        = 0x10B0u;
constexpr uint32_t kRDescIndex       = 0x10B4u;
constexpr uint32_t kRDesc            = 0x10B8u;
constexpr uint32_t kRStage0          = 0x10C0u;
constexpr uint32_t kRWarpMode        = 0x10F0u;
constexpr uint32_t kRWarpPage        = 0x10F8u;
constexpr uint32_t kRTexUnk10Fc      = 0x10FCu;
constexpr uint32_t kRWarpEntry       = 0x1100u;
constexpr uint32_t kRWarpEntry2      = 0x1104u;
constexpr uint32_t kRAttrPresent     = 0x1110u;
constexpr uint32_t kRAttrMap0        = 0x1114u;
constexpr uint32_t kRAttrMap1        = 0x1118u;
constexpr uint32_t kRPipeCtl         = 0x1130u;
constexpr uint32_t kRTexFilter       = 0x11C0u;
constexpr uint32_t kRTexWrap         = 0x11C4u;
constexpr uint32_t kRTexBorder       = 0x11C8u;
constexpr uint32_t kRTexSurfBase     = 0x11DCu;
constexpr uint32_t kRTexSurfW        = 0x11E0u;
constexpr uint32_t kRTexSurfH        = 0x11E4u;
constexpr uint32_t kRTexCache        = 0x11E8u;
constexpr uint32_t kRDepthState      = 0x11F4u;
constexpr uint32_t kRTexEnable       = 0x1200u;
constexpr uint32_t kRSurf0Base       = 0x1220u;
constexpr uint32_t kRSurf1Base       = 0x1228u;
constexpr uint32_t kRSurf2Base       = 0x1230u;
constexpr uint32_t kRCombAlpha       = 0x1260u;
constexpr uint32_t kRCombRgb         = 0x1264u;
constexpr uint32_t kRCombAlpha1      = 0x1268u;
constexpr uint32_t kRCombRgb1        = 0x126Cu;
constexpr uint32_t kRWatermark       = 0x12B0u;
constexpr uint32_t kRZInit           = 0x12B4u;
constexpr uint32_t kREobTag          = 0x12B8u;
constexpr uint32_t kRFence           = 0x12BCu;
constexpr uint32_t kRPlanemaskHi     = 0x12C0u;
constexpr uint32_t kRZFunc           = 0x12C8u;
constexpr uint32_t kRStencilRef      = 0x12CCu;
constexpr uint32_t kRZWrite          = 0x12D0u;
constexpr uint32_t kRFog             = 0x12D4u;
constexpr uint32_t kRFogStart        = 0x12D8u;
constexpr uint32_t kRFogEnd          = 0x12DCu;
constexpr uint32_t kRAlphaTest       = 0x12E4u;
constexpr uint32_t kRBlend           = 0x12E8u;
constexpr uint32_t kRGuardband       = 0x12F4u;
constexpr uint32_t kRRasterMode      = 0x12FCu;
constexpr uint32_t kRDwgCtl          = 0x1300u;
constexpr uint32_t kRSrcXy           = 0x1304u;
constexpr uint32_t kRDstXy           = 0x1308u;
constexpr uint32_t kRFcol            = 0x1314u;
constexpr uint32_t kRColMask         = 0x1324u;
constexpr uint32_t kRScissorMin      = 0x1328u;
constexpr uint32_t kRScissorMax      = 0x132Cu;
constexpr uint32_t kRTexUnk1330      = 0x1330u;
constexpr uint32_t kRTexUnk1334      = 0x1334u;
constexpr uint32_t kRStrobe          = 0x1374u;
constexpr uint32_t kRLen             = 0x138Cu;

// Surface format codes (Parhelia 3D & DC_FORMAT)
constexpr uint32_t kFmtRgb565        = 0x28u;
constexpr uint32_t kFmtD16           = 0x2Au;
constexpr uint32_t kFmtArgb8888      = 0x32u;
constexpr uint32_t kFmtArgb2101010   = 0x34u;
constexpr uint32_t kFmtS8Z24         = 0x36u;

// DWGCTL modes
constexpr uint32_t kDwgCtlIdle       = 0x00000000u;
constexpr uint32_t kDwgCtlSolid      = 0x000000C0u;
constexpr uint32_t kDwgCtlBitblt2To0 = 0x000002C2u;
constexpr uint32_t kDwgCtlBottomUp   = 1u << 13;
constexpr uint32_t kDwgCtlTri3d      = 0x000000C3u;

// WARP instruction store addresses (3 dwords / 96 bits per instruction)
constexpr uint32_t kWarpAddrConstLoader = 0x000u;
constexpr uint32_t kWarpAddrPassthrough = 0x020u;
constexpr uint32_t kWarpAddrTextured    = 0x030u;
constexpr uint32_t kWarpAddrMultitex    = 0x040u;
constexpr uint32_t kWarpModeTri         = 0x20000002u;

// ---------------------------------------------------------------------------
// MMIO accessors
// ---------------------------------------------------------------------------
inline void mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

#ifdef PARHELIA_HOST_SIM
uint32_t sim_r32(uintptr_t mmio, uint32_t reg);
void sim_w32(uintptr_t mmio, uint32_t reg, uint32_t val);
uint8_t sim_r8(uintptr_t mmio, uint32_t reg);
void sim_w8(uintptr_t mmio, uint32_t reg, uint8_t val);
inline uint32_t r32(uintptr_t mmio, uint32_t reg) { return sim_r32(mmio, reg); }
inline void w32(uintptr_t mmio, uint32_t reg, uint32_t val) { sim_w32(mmio, reg, val); }
inline uint8_t r8(uintptr_t mmio, uint32_t reg) { return sim_r8(mmio, reg); }
inline void w8(uintptr_t mmio, uint32_t reg, uint8_t val) { sim_w8(mmio, reg, val); }
#else
inline uint32_t r32(uintptr_t mmio, uint32_t reg) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(mmio + reg));
}
inline void w32(uintptr_t mmio, uint32_t reg, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(mmio + reg) = abi::cpu_to_le32(val);
}
inline uint8_t r8(uintptr_t mmio, uint32_t reg) {
    return *reinterpret_cast<const volatile uint8_t*>(mmio + reg);
}
inline void w8(uintptr_t mmio, uint32_t reg, uint8_t val) {
    *reinterpret_cast<volatile uint8_t*>(mmio + reg) = val;
}
#endif
inline void rmw32(uintptr_t mmio, uint32_t reg, uint32_t and_mask, uint32_t or_mask) {
    w32(mmio, reg, (r32(mmio, reg) & and_mask) | or_mask);
}
inline void udelay(uint32_t us) {
    for (uint32_t i = 0; i < us * 20u; ++i) asm volatile("" ::: "memory");
}

struct Rw { uint32_t reg, val; };

inline uint32_t surf_cfg(uint32_t pitch_px, uint32_t fmt_code, uint32_t type = 0u) {
    return (pitch_px & 0x3FFFu) | ((type & 7u) << 16) | ((fmt_code & 0x3Fu) << 24);
}

// DMA buffer sizes (32-bit DMA addresses required by Parhelia ring/writeback)
constexpr uint32_t kRingBytes   = 16u * 1024u;  // Primary ring (CALLs)
constexpr uint32_t kSecBytes    = 128u * 1024u; // Secondary packet buffer
constexpr uint32_t kVtxBytes    = 256u * 1024u; // DMA vertex buffer for 3D draws
constexpr uint32_t kWbBytes     = 4096u;        // Writeback fence page

struct ParheliaDev {
    FbDev            base{};
    abi::IoRing*     ring = nullptr;
    const ChipInfo*  chip = nullptr;
    uint8_t          pci_rev = 0;
    uintptr_t        mmio = 0;
    uint32_t         head = 0;
    bool             engine_ok = false;
    bool             warp_ok = false;
    bool             hung = false;
    bool             edid_digital = false;

    // DMA buffers (primary ring, secondary command buffer, vertex buffer, writeback page)
    uint32_t*        primary_cpu = nullptr;
    uint32_t         primary_bus = 0;
    uint32_t         primary_len = 0; // dwords queued in current submission

    uint32_t*        sec_cpu = nullptr;
    uint32_t         sec_bus = 0;
    uint32_t         sec_len = 0; // dwords used in current submission

    uint32_t*        vtx_cpu = nullptr;
    uint32_t         vtx_bus = 0;
    uint32_t         vtx_len = 0; // dwords used in current submission

    volatile uint32_t* wb_cpu = nullptr;
    uint32_t         wb_bus = 0;

    uint32_t         fence_seq = 0x10u; // steps by 8
    uint32_t         fence_done = 0u;
    uint64_t         token_seq = 0u;
    uint64_t         token_done = 0u;

    EdidModeInfo     edid_info{};
    i2c::BitBang     ddc{};
    uint8_t          ddc_scl = 0;
    uint8_t          ddc_sda = 1;
};

extern ParheliaDev g_parhelia;

// Command stream builders (parhelia_2d.cc)
bool cs_begin(ParheliaDev& d);
bool cs_reglist(ParheliaDev& d, const Rw* rw, size_t n);
bool cs_raw(ParheliaDev& d, const uint32_t* dw, size_t n);
bool cs_draw_vtx(ParheliaDev& d, uint32_t dw_per_vtx, uint32_t vtx_start_bus, uint32_t vtx_end_bus);
bool cs_submit(ParheliaDev& d, bool wait);
bool engine_init(ParheliaDev& d);
bool engine_wait_idle(ParheliaDev& d);

// Display / KMS (parhelia_display.cc)
void display_init(ParheliaDev& d);
bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);

// 2D accel (parhelia_2d.cc)
bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                  uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes);
void hw_flush(FbDev* self);
void hw_wait_idle(FbDev* self);
uint64_t hw_fence(FbDev* self);
bool hw_fence_passed(FbDev* self, uint64_t token);

// 3D accel & WARP (parhelia_3d.cc)
bool warp_init(ParheliaDev& d);
void pipe_caps(FbDev* self, abi::PipeCaps& caps);
bool pipe_clear(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& clear);
bool draw_tris(FbDev* self, const gpu::pipe::State& st, const tnl::Batch& batch);

} // namespace fb::parhelia
