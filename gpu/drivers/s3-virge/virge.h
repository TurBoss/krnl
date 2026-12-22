// S3 ViRGE, ViRGE/VX, ViRGE/DX/GX, ViRGE/GX2, ViRGE/MX/MX+, Trio3D and Trio3D/2X: registers and device state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register names and fields as the ViRGE databook (DB019-B) and the ViRGE/VX databook give them; what they leave open
// as the X driver (xf86-video-s3virge) and the DRI driver of mesa-remeber measured it on a ViRGE/DX.

#pragma once

#include "abi/drm.h"
#include "common/klog.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"
#include "drivers/s3-common/s3_crtc.h"
#include "drivers/s3-common/s3_ddc.h"
#include "drivers/s3-common/s3_pll.h"
#include "drivers/s3-virge/mmio.h"

namespace fb::virge {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

enum class Chip : uint8_t { kVirge, kVx, kDxGx, kGx2, kMx, kMxMv, kTrio3d, kTrio3d2x };

// --- memory map: the new MMIO window, 16 MiB into BAR 0 behind the linear aperture ---
constexpr uintptr_t kMmioOffset = 0x1000000, kMmioSize = 0x10000;
constexpr uintptr_t kImagePort = 0x0000; // 32 KiB image transfer window (DB019-B table 15-1)
constexpr uint32_t kImagePortBytes = 0x8000;
constexpr uintptr_t kVga = 0x83c0;       // the VGA registers, where 0x3c0 sits
constexpr uint64_t kEngineLimit = 4u << 20; // base registers hold address bits 21-3
constexpr uint32_t kMaxCoord = 2048, kMaxStride = 4088, kScratchBytes = 4096;

// --- MMIO registers ---
constexpr uintptr_t kPstreamCtrl = 0x8180, kColorKeyCtrl = 0x8184, kSstreamCtrl = 0x8190, kChromaKeyUpper = 0x8194;
constexpr uintptr_t kSstreamStretch = 0x8198, kBlendCtrl = 0x81a0, kPstreamFbAddr0 = 0x81c0, kPstreamFbAddr1 = 0x81c4;
constexpr uintptr_t kPstreamStride = 0x81c8, kDoubleBuffer = 0x81cc, kSstreamFbAddr0 = 0x81d0, kSstreamFbAddr1 = 0x81d4;
constexpr uintptr_t kSstreamStride = 0x81d8, kOpaqueOverlay = 0x81dc, kK1VScale = 0x81e0, kK2VScale = 0x81e4, kDdaVert = 0x81e8;
constexpr uintptr_t kPstreamStart = 0x81f0, kPstreamSize = 0x81f4;
constexpr uintptr_t kSstreamStart = 0x81f8, kSstreamSize = 0x81fc;
constexpr uintptr_t kFifoControl = 0x8200, kMiuControl = 0x8204, kStreamsTimeout = 0x8208, kMiscTimeout = 0x820c;
constexpr uintptr_t kSubsysStat = 0x8504, kAdvFunc = 0x850c, kDmaEnable = 0x859c;
constexpr uint32_t kStatIdleMask = 0x3f00, kStatIdle = 0x3000;
constexpr uint32_t kAdvEnhanced = 1, kAdvDmaReset = 2;

// 2D BitBLT register set, SRC_BASE to RDEST_XY; the last starts it with autoexecute
constexpr uintptr_t kBltSrcBase = 0xa4d4, kBltDstBase = 0xa4d8, kBltClipLr = 0xa4dc, kBltClipTb = 0xa4e0, kBltStride = 0xa4e4;
constexpr uintptr_t kBltMonoPat0 = 0xa4e8, kBltMonoPat1 = 0xa4ec, kBltPatBg = 0xa4f0, kBltPatFg = 0xa4f4;
constexpr uintptr_t kBltSrcBg = 0xa4f8, kBltSrcFg = 0xa4fc, kBltCmd = 0xa500, kBltWh = 0xa504, kBltSrcXy = 0xa508, kBltDstXy = 0xa50c;
constexpr uint32_t kCmdAutoexec = 1, kCmdHwClip = 2, kCmdDraw = 0x20, kCmdMonoSrc = 0x40, kCmdImageSrc = 0x80;
constexpr uint32_t kCmdMonoPat = 0x100, kCmdTransparent = 0x200, kCmdItaByte = 0, kCmdItaDword = 0x800;
constexpr uint32_t kCmdXp = 0x02000000, kCmdYp = 0x04000000, kCmdBitblt = 0, kCmdNop = 0xfu << 27, kCmd3d = 0x80000000u;
constexpr uint32_t kRopSrc = 0xcc, kRopPat = 0xf0;
inline constexpr uint32_t rop(uint32_t r) { return r << 17; }
inline constexpr uint32_t dest_fmt(uint32_t cpp) { return cpp == 1 ? 0u : cpp == 2 ? 4u : 8u; } // bits 4-2

// 3D triangle register set: state Z_BASE to CMD_SET, then the vertex block TBV (or TdGdX_dBdX) to TY01_Y12
constexpr uintptr_t kTriZBase = 0xb4d4, kTriDstBase = 0xb4d8, kTriClipLr = 0xb4dc, kTriClipTb = 0xb4e0, kTriStride = 0xb4e4;
constexpr uintptr_t kTriZStride = 0xb4e8, kTriTexBase = 0xb4ec, kTriTexBorder = 0xb4f0, kTriFog = 0xb4f4;
constexpr uintptr_t kTriColor0 = 0xb4f8, kTriColor1 = 0xb4fc, kTriCmd = 0xb500;
constexpr uint32_t kTriStateRegs = 12;
constexpr uintptr_t kTriTex = 0xb504, kTriGouraud = 0xb53c, kTriLast = 0xb57c;
constexpr uint32_t kTriTexDwords = (kTriLast - kTriTex) / 4 + 1, kTriGouraudDwords = (kTriLast - kTriGouraud) / 4 + 1;
// CMD_SET fields of the triangle set
constexpr uint32_t kTexArgb8888 = 0u << 5, kTexArgb4444 = 1u << 5, kTexArgb1555 = 2u << 5;
constexpr uint32_t kFilterNearest = 4u << 12, kFilterLinear = 6u << 12;
constexpr uint32_t kBlendReflect = 0u << 15, kBlendModulate = 1u << 15, kBlendDecal = 2u << 15;
constexpr uint32_t kFogOn = 1u << 17, kAlphaTex = 2u << 18, kAlphaSrc = 3u << 18, kZUpdate = 1u << 23;
constexpr uint32_t kZOn = 0u << 24, kZOff = 3u << 24, kTexWrap = 1u << 26;
constexpr uint32_t kDoGouraud = 0, kDoLitAffine = 1, kDoUnlitAffine = 2, kDoLit = 5, kDoUnlit = 6;
inline constexpr uint32_t do_cmd(uint32_t d) { return d << 27; }
constexpr uint32_t kMinTexLog2 = 3, kMaxTexLog2 = 9; // levels below 8x8 are addressed as 8x8 (measured)

struct VirgeDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    vga::Io io;
    Chip chip = Chip::kDxGx;
    uint16_t device = 0;
    uint64_t vram_installed = 0;
    // fences: the engine has no tag register, a fence passes when the FIFO drained and the engine is idle
    uint64_t seq_emitted = 0, seq_retired = 0;
    uint64_t resets = 0, flips = 0;
    // 3D state block as last written, valid after the first draw
    uint32_t tri_state[kTriStateRegs] = {};
    bool tri_valid = false, dirty_3d = false;
    uint32_t scratch = 0; // 8 bytes of video memory for the fill after 3D work
    // display
    bool streams = false, ref_x2 = false; // primary stream on; ViRGE/MX with a 28.636 MHz reference clock
    uint32_t scan_off = 0;
    modes::ModeTiming mode{};
    modes::EdidInfo edid;
    gpu::Vec<uint8_t> edid_raw;
    uint64_t draws = 0, triangles = 0, fills = 0, copies = 0;

    bool vx() const { return chip == Chip::kVx; }
    bool gx2_series() const { return chip == Chip::kGx2 || chip == Chip::kTrio3d2x; }
    bool mx_series() const { return chip == Chip::kMx || chip == Chip::kMxMv; }
    bool trio3d() const { return chip == Chip::kTrio3d; } // the Trio3D/2X is of the GX2 series
    uint8_t reset_cr() const { return vx() ? 0x63 : 0x66; } // engine enable and reset bits
};

extern VirgeDev g_virge;
inline VirgeDev* dev_of(FbDev* d) { return reinterpret_cast<VirgeDev*>(d); }
inline const VirgeDev* dev_of(const FbDev* d) { return reinterpret_cast<const VirgeDev*>(d); }

// driver.cc
void virge_regs(VirgeDev* s, uintptr_t reg, const uint32_t* v, uint32_t n);
inline void virge_reg(VirgeDev* s, uintptr_t reg, uint32_t v) { virge_regs(s, reg, &v, 1); }
bool virge_idle(const VirgeDev* s);
void virge_wait_idle(FbDev* self);
void virge_reset(VirgeDev* s, bool lockup = true);
uint64_t virge_hw_fence(FbDev* self);
bool virge_hw_fence_passed(FbDev* self, uint64_t token);
void virge_flush_3d(VirgeDev* s);

// virge_display.cc
bool virge_hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth);
bool virge_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
void virge_hw_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out);
void virge_read_edid(VirgeDev* s);
void virge_linear_setup(VirgeDev* s, uint64_t bar0_phys);

// virge_2d.cc
void virge_blt(VirgeDev* s, const uint32_t (&b)[13], uint32_t src_xy, uint32_t dst_xy);
bool virge_fill(VirgeDev* s, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel);
bool virge_copy(VirgeDev* s, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx,
                uint32_t sy, uint32_t w, uint32_t h, uint32_t cpp);
void virge_init_2d(VirgeDev* s);

// virge_3d.cc
void virge_init_pipe(FbDev& b);

} // namespace fb::virge
