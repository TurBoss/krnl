// S3 Savage3D, Savage/MX/IX, Savage4, ProSavage, Twister, ProSavage DDR and SuperSavage: registers and device state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register names and fields as the Savage4 reference (RE046-B) gives them; the Savage3D 3D register set is that of the
// DRI1 Mesa driver and the X driver (savage_3d_reg.h, savage_regs.h).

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
#include "drivers/s3-savage/mmio.h"

namespace fb::savage {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

enum class Family : uint8_t { kSavage3D, kSavageMX, kSavage4, kProSavage, kTwister, kProSavageDDR, kSuperSavage };

// --- memory map ---
constexpr uintptr_t kMmioOffsetS3d = 0x1000000; // Savage3D/MX: MMIO 16 MiB into BAR 0, behind the video memory
constexpr uintptr_t kMmioSize = 0x80000;
constexpr uintptr_t kBci = 0x10000; // 64 KiB window, every address feeds the FIFO
constexpr uint32_t kBciWindow = 0x10000;
constexpr uint32_t kBciFifo = 32;              // entries of the on-chip FIFO
constexpr uint64_t k3dLimit = 32u << 20;       // the 3D engine addresses 32 MiB
constexpr uintptr_t kVga = 0x83c0;             // the VGA registers, where 0x3c0 sits

// --- MMIO registers ---
constexpr uintptr_t kPlaneWriteMask = 0x8128, kPlaneReadMask = 0x812c, kMm8134 = 0x8134, kMm8136 = 0x8136;
constexpr uintptr_t kGbdLow = 0x8168, kGbdHigh = 0x816c;
constexpr uintptr_t kPstreamFbAddr0 = 0x81c0, kPstreamFbAddr1 = 0x81c4, kPstreamStride = 0x81c8;
constexpr uintptr_t kPstream2FbAddr0 = 0x81b0, kPstream2Stride = 0x81b8; // Savage/MX second display
constexpr uintptr_t kFifoControl = 0x8200, kMiuControl = 0x8204, kStreamsTimeout = 0x8208, kMiscTimeout = 0x820c;
constexpr uintptr_t kAdvancedFuncCtrl = 0x850c; // bit 15: MS-1 128-bit tile mode, as the X driver sets it
constexpr uintptr_t kStatus0 = 0x48c00, kStatus1 = 0x48c04, kStatus2 = 0x48c08, kAltStatus0 = 0x48c60;
constexpr uintptr_t kShadowStatus = 0x48c0c, kBciThresholds = 0x48c10, kCobConfig = 0x48c14, kBciControl = 0x48c18;
constexpr uint32_t kBciCtlEnable = 0x08, kGbdBciEnable = 8; // GBD bit only up to the Savage4
constexpr uint32_t kFifoUsedS3d = 0x0001ffff, kFifoUsedS4 = 0x001fffff;
constexpr uint32_t kIdleMaskS3d = 0x0008ffff, kIdleS3d = 0x00080000, kIdleMaskS4 = 0x00e1ffff, kIdleS4 = 0x00e00000;
inline uint32_t retrace_count(uint32_t sw2) { return sw2 >> 11 & 0xffu; }

// --- BCI commands ---
constexpr uint32_t kCmdNop = 0x40000000, kCmdRect = 0x48000000, kRectXp = 0x01000000, kRectYp = 0x02000000;
constexpr uint32_t kSendColor = 0x8000, kClipLr = 0x4000, kDestPbd = 0x0800, kDestPbdNew = 0x0c00;
constexpr uint32_t kSrcSolid = 0, kSrcMono = 0x60, kSrcSbdColor = 0x100, kSrcTransparent = 0x200;
constexpr uint32_t kCmdSetReg = 0x96000000, kCmdWait = 0xc0000000, kWait3d = 0x10000, kWait2d = 0x20000;
constexpr uint32_t kCmdEventTag = 0x98000000, kCmdDrawPrim = 0x80000000, kDrawCont = 0x01000000;
constexpr uint32_t kPrimList = 0, kMaxDrawVerts = 255;
constexpr uint32_t k2dWriteNops = 64; // waits after the 2D engine, its writes land after it reports idle
constexpr uint32_t kRopCopy = 0xcc;
inline constexpr uint32_t set_regs(uint32_t first, uint32_t n) { return kCmdSetReg | (n & 0xffu) << 16 | (first & 0xffffu); }
inline constexpr uint32_t xy(uint32_t x, uint32_t y) { return (y << 16 | x) & 0x0fff0fffu; }
inline constexpr uint32_t tag_of(uint64_t seq) { return static_cast<uint32_t>(seq % 0xffffu) + 1u; } // 0 is the BIOS's

// Bitmap descriptors: BCI register indexes and the high dword
constexpr uint32_t kRegPbd = 0xe2, kRegSbd = 0xe4, kRegPlaneMask = 0xd7;
constexpr uint32_t kBdBwDisable = 1u << 28;
constexpr uint32_t kBdTileLinear = 0, kBdTile16 = 2, kBdTile32 = 3, kBdTileDest = 1; // Dest: Twister and later
constexpr uint32_t kTileBytes = 2048, kTilePitch = 128, kTileRows = 16;
constexpr uint32_t kMax2d = 4096, kMax3d = 2048;

// --- 3D registers, BCI indexes ---
// Savage4 family
constexpr uint32_t kS4DrawLocalCtrl = 0x1e, kS4TexPalAddr = 0x1f, kS4TexCtrl0 = 0x20, kS4TexCtrl1 = 0x21, kS4TexAddr0 = 0x22,
                   kS4TexAddr1 = 0x23, kS4TexBlend0 = 0x24, kS4TexBlend1 = 0x25, kS4TexXprClr = 0x26, kS4TexDescr = 0x27,
                   kS4FogTable = 0x28, kS4FogCtrl = 0x30, kS4StencilCtrl = 0x31, kS4ZBufCtrl = 0x32, kS4ZBufOffset = 0x33,
                   kS4DestCtrl = 0x34, kS4DrawCtrl0 = 0x35, kS4DrawCtrl1 = 0x36, kS4ZWatermarks = 0x37,
                   kS4DestTexWatermarks = 0x38, kS4TexBlendColor = 0x39;
// Savage3D and Savage/MX
constexpr uint32_t kS3dTexPalAddr = 0x18, kS3dTexXprClr = 0x19, kS3dTexAddr = 0x1a, kS3dTexDescr = 0x1b, kS3dTexCtrl = 0x1c,
                   kS3dFogTable = 0x20, kS3dFogCtrl = 0x30, kS3dDrawCtrl = 0x31, kS3dZBufCtrl = 0x32, kS3dZBufOffset = 0x33,
                   kS3dDestCtrl = 0x34, kS3dScissorsStart = 0x35, kS3dScissorsEnd = 0x36, kS3dZWatermarks = 0x37,
                   kS3dDestTexWatermarks = 0x38;
constexpr uint32_t kRegFirst = 0x18, kRegLast = 0x39, kRegCount = kRegLast - kRegFirst + 1u;
constexpr uint32_t kZWatermarkS4 = 0x00001818, kZWatermarkS3d = 0x18001808, kDestTexWatermark = 0x4f000000;
constexpr uint32_t kTexAddrVram = 2; // bit 1 must be set, bit 0 clear: video memory
constexpr uint32_t kDestCtrlReserved7 = 0x80, kDestCtrl8888 = 0x80000000u, kZBufOffDepth24 = 0x80000000u;

// Vertex fields the S4 engines leave out of a vertex
constexpr uint32_t kSkipZ = 0x01, kSkipW = 0x02, kSkipC0 = 0x04, kSkipC1 = 0x08, kSkipS0 = 0x10, kSkipT0 = 0x20, kSkipS1 = 0x40,
                   kSkipT1 = 0x80, kSkipAllS4 = 0xff;
// Engine pixel centres: the X and Mesa drivers subtract these from GL window coordinates
constexpr float kSubpixelX = -0.5f, kSubpixelY = -0.375f;

// Texture formats (TexDescr)
constexpr uint32_t kTftDxt1 = 0, kTftArgb8888 = 3, kTftArgb1555 = 4, kTftArgb4444 = 5, kTftRgb565 = 6, kTftDxt3 = 8, kTftDxt5 = 9;
constexpr uint32_t kMaxTexLog2 = 11;

// Colour layout of draw targets (ColorSurf::tiling): 2 KiB tiles of 128 bytes by 16 rows
constexpr uint32_t kTilingDest = 1;

enum class Engine : uint8_t { kNone, k2d, k3d };

struct SavageDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    vga::Io io;
    Family family = Family::kSavage4;
    uint16_t device = 0;
    uint32_t bci_limit = kBciFifo;
    // fences: event tags of 16 bits
    uint64_t seq_emitted = 0, seq_retired = 0;
    bool work_since_fence = false;
    Engine last = Engine::kNone;
    uint64_t resets = 0, flips = 0;
    // 3D registers as last sent; valid bit per register
    uint32_t hw[kRegCount] = {};
    uint64_t hw_valid = 0;
    uint32_t plane_mask = ~0u; // of the 2D engine
    // display
    uint32_t scan_off = 0, scan_stride = 0;
    bool scan_tiled = false;
    modes::ModeTiming mode{};
    modes::EdidInfo edid;
    gpu::Vec<uint8_t> edid_raw;
    uint8_t ddc_cr = 0;
    // CPU view of a tiled colour buffer
    gpu::Vec<uint8_t> view;
    gpu::Vec<uint32_t> cmd; // BCI words of a draw
    uint64_t draws = 0, triangles = 0, fills = 0, copies = 0;

    bool s3d() const { return family <= Family::kSavageMX; }
    bool mobile() const { return family == Family::kSavageMX || family == Family::kSuperSavage; }
    bool pro_tiles() const { return family > Family::kSavage4; } // TILE_DESTINATION and the ProSavage texture tiles
    uint32_t& reg(uint32_t r) { return hw[r - kRegFirst]; }
};

extern SavageDev g_savage;
inline SavageDev* dev_of(FbDev* d) { return reinterpret_cast<SavageDev*>(d); }
inline const SavageDev* dev_of(const FbDev* d) { return reinterpret_cast<const SavageDev*>(d); }

// driver.cc
void savage_bci(SavageDev* s, const uint32_t* v, uint32_t n);
inline void savage_bci1(SavageDev* s, uint32_t v) { savage_bci(s, &v, 1); }
void savage_engine(SavageDev* s, Engine e);
bool savage_idle(const SavageDev* s);
void savage_wait_idle(FbDev* self);
void savage_reset(SavageDev* s);
uint64_t savage_hw_fence(FbDev* self);
bool savage_hw_fence_passed(FbDev* self, uint64_t token);
void savage_bci_setup(SavageDev* s);

// savage_display.cc
bool savage_hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth);
bool savage_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
void savage_hw_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out);
bool savage_scanout(SavageDev* s, uint32_t off, uint32_t pitch, uint32_t cpp, bool tiled, bool vsync);
void savage_read_edid(SavageDev* s);

// savage_2d.cc
uint32_t savage_bd(const SavageDev* s, uint32_t pitch, uint32_t cpp, bool tiled);
bool savage_fill(SavageDev* s, uint32_t off, uint32_t pitch, uint32_t cpp, bool tiled, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 uint32_t pixel, uint32_t mask);
bool savage_copy(SavageDev* s, uint32_t dst, uint32_t dpitch, bool dtiled, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch,
                 bool stiled, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t cpp);
void savage_init_2d(SavageDev* s);

// savage_3d.cc
void savage_init_pipe(FbDev& b);

} // namespace fb::savage
