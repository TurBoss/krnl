// sis-300: SiS 6326, 300/305 and 540/630/730 display, 2D and fixed-function 3D
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Ported from the mesa-remeber sis DRM driver (sis_submit.c, sis6326.c, sis_engine.c), its Mesa driver (dri/sis)
// and xf86-video-sis 0.12.1. BAR 0 video memory, BAR 1 registers, BAR 2 relocated VGA ports. docs/SIS.md.

#pragma once

#include "abi/drm.h"
#include "common/klog.h"
#include "drivers/common/edid.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/sis-300/mmio.h"
#include "drivers/sis-common/sis.h"

namespace fb::sis300 {

namespace pipe = gpu::pipe;
namespace fm = gpu::fmath;
using abi::PipeFmt;
using namespace fb::fixed;
using sis::Gen;

// --- 300 engine (sis_drv.h, Mesa sis_reg.h) ---
constexpr uint32_t kQueue = 0x8240, kQueueLenMask = 0xffff, kEngIdle = 0xe0000000;
constexpr int32_t kQueueMargin = 20; // entries kept free like the DRI1 driver

constexpr uint32_t kVtx = 0x8800, kVtxStride = 0x30;
constexpr uint32_t kVFs = 0x00, kVZ = 0x04, kVX = 0x08, kVY = 0x0c, kVArgb = 0x10, kVW = 0x14, kVUa = 0x18, kVVa = 0x1c,
                   kVUb = 0x20, kVVb = 0x24;
constexpr uint32_t kPrimitiveSet = 0x89f8;
constexpr uint32_t kPsTriangles = 2, kPsFireC = 0x1100, kPsTex1FromB = 0x40000, kPsBumpFromC = 0x20000,
                   kPsGouraud = 0x4000000;
constexpr uint32_t kTEnable = 0x8a00, kTEnable2 = 0x8a04, kZSet = 0x8a08, kZBias = 0x8a0c, kZStWriteMask = 0x8a10,
                   kZAddress = 0x8a14, kAlphaSet = 0x8a18, kDstSet = 0x8a20, kDstAlphaWriteMask = 0x8a24,
                   kDstAddress = 0x8a28, kFogSet = 0x8a30, kFogFar = 0x8a34, kFogInverse = 0x8a38, kFogDensity = 0x8a3c,
                   kStencilSet = 0x8a44, kStencilSet2 = 0x8a48, kBlendMode = 0x8a50, kClipTopBottom = 0x8a54,
                   kClipLeftRight = 0x8a58, kTexSet = 0x8a7c, kTexMip = 0x8a80, kTexBorder = 0x8a8c, kTexAddr0 = 0x8a90,
                   kTexPitch0 = 0x8ac0, kTex1 = 0x60, kTexBlendFactor = 0x8b3c, kTexColor0 = 0x8b40,
                   kTexColor1 = 0x8b44, kTexAlpha0 = 0x8b48, kTexAlpha1 = 0x8b4c, kEndPrimitiveList = 0x8b50,
                   kStipple0 = 0x8b60;
// TEnable
constexpr uint32_t kTeBlend = 0x2, kTeFog = 0x8, kTeSpecular = 0x10, kTeFogPerspective = 0x20, kTeTexCacheClear = 0x40,
                   kTeTexCache = 0x80, kTeTexPerspective = 0x200, kTeTexture = 0x400, kTeAlphaTest = 0x20000,
                   kTeZTest = 0x80000, kTeZWrite = 0x100000, kTeStencilBuffer = 0x200000, kTeStencilTest = 0x400000,
                   kTeStencilWrite = 0x800000;
constexpr uint32_t kTe2MipBias = 0x40, kTe2ZMask = 0x1000, kTe2AlphaMask = 0x4000, kTe2ColorMask = 0x8000;
constexpr uint32_t kZ16 = 0, kZS8Z24 = 0xf00000;
constexpr uint32_t kStencil8 = 0x30000000;
constexpr uint32_t kFogVertex = 0x04000000; // FOGMODE_CHEAP without the Z lookup: factor per vertex, unverified
constexpr uint32_t kTexLevels = 12, kTexMaxLog2 = 10;
constexpr uint32_t kMaxDim = 4096, kMaxPitch = 0xfff * 4;
constexpr float kMaxPointSize = 64.0f; // also the widest line
// The 300 has no limit of its own for the engines; the 6326 reaches the first 4 MB
constexpr uint32_t k6326EngineVram = 4u << 20;

// --- 6326 engine (sis_drv.h SIS6326_*, Mesa sis6326_reg.h, datasheet docs/sis6326.pdf) ---
constexpr uint32_t k6Src = 0x8280, k6Dst = 0x8284, k6Pitch = 0x8288, k6HeightWidth = 0x828c, k6Fg = 0x8290,
                   k6Bg = 0x8294, k6Status = 0x82a8, k6Cmd = 0x82aa;
constexpr uint32_t k6Busy = 0x40000000, k6CmdSrcBg = 0, k6CmdSrcVideo = 2, k6CmdXInc = 0x10, k6CmdYInc = 0x20;
constexpr uint32_t k6RopSrc = 0xcc, k6RopPat = 0xf0, k6RopAnd = 0x88, k6RopOr = 0xee, k62dMaxPitch = 4095, k62dMaxDim = 4096;
constexpr uint32_t k6VtxStride = 0x20, k6VFs = 0x00, k6VZ = 0x04, k6VX = 0x08, k6VY = 0x0c, k6VArgb = 0x10,
                   k6VU = 0x14, k6VV = 0x18, k6VW = 0x1c;
constexpr uint32_t k6PrimitiveSet = 0x89f8, k6Status3d = 0x89fc, k6Idle3d = 0x2;
constexpr uint32_t k6PsGouraud = 4u << 18, k6PsMidB = 1u << 14, k6PsBotC = 2u << 12, k6PsDir = 1u << 7;
constexpr uint32_t k6PsTriangle = k6PsGouraud | k6PsMidB | k6PsBotC | (5u << 8) | 2u; // fires on the colour of c
constexpr uint32_t k6TEnable = 0x8a00, k6ZSet = 0x8a04, k6ZAddress = 0x8a08, k6AlphaSet = 0x8a0c,
                   k6AlphaAddress = 0x8a10, k6DstSet = 0x8a14, k6DstAddress = 0x8a18, k6FogSet = 0x8a20,
                   k6TransLow = 0x8a24, k6Blend = 0x8a28, k6ClipTopBottom = 0x8a30, k6ClipLeftRight = 0x8a34,
                   k6TexSet = 0x8a38, k6TexBlend = 0x8a3c, k6TransHigh = 0x8a40, k6TexAddr0 = 0x8a44,
                   k6TexPitch01 = 0x8a6c, k6TexSize = 0x8a80, k6TexColor0 = 0x8a84, k6TexColor1 = 0x8a88,
                   k6TexLum = 0x8a8c, k6TexBorder = 0x8a90, k6EndPrimitiveList = 0x8aff;
constexpr uint32_t k6TeBlend = 0x4, k6TeFog = 0x8, k6TeSpecular = 0x10, k6TeLargeCache = 0x20, k6TeTexCache = 0x80,
                   k6TeTexPersp = 0x200, k6TeTexture = 0x400, k6TeSetup = 0x800, k6TeAlphaWrite = 0x40000,
                   k6TeAlphaTest = 0x20000, k6TeZTest = 0x100000, k6TeZWrite = 0x200000;
constexpr uint32_t k6Z16 = 0x100000, k6FogVertex = 0x01000000, k6TexClearCache = 0x10;
constexpr uint32_t k6TexLevels = 10, k6TexMaxLog2 = 9, k6TexPitchShift = 7, k6MaxPitch = 0x3fff;
constexpr float k6ZScale = 65535.0f / 32768.0f; // stored Z16 is Z * 32768

constexpr float kSubpixel = -0.5f; // both sample at integer coordinates (Mesa SUBPIXEL_X/Y; measured on the 6326)

// Turbo queue and cursor at the top of video memory
constexpr uint32_t kTopReserve300 = 1u << 20, kTopReserve6326 = 64u << 10;

// --- state of a draw: register values in the order they are sent (sis_emit_context, sis6326_emit_state) ---
enum Ctx300Reg : uint32_t {
    kCTEnable, kCTEnable2, kCZSet, kCZBias, kCZMask, kCZAddr, kCAlphaSet, kCDstSet, kCDstMask, kCDstAddr, kCFogSet,
    kCFogInv, kCFogFar, kCFogDensity, kCStencilSet, kCStencilSet2, kCBlend, kCTexFactor, kCTexColor0, kCTexColor1,
    kCTexAlpha0, kCTexAlpha1, kCtx300Regs,
};
constexpr uint16_t kCtx300Addr[kCtx300Regs] = {kTEnable,     kTEnable2,     kZSet,        kZBias,        kZStWriteMask,
                                               kZAddress,    kAlphaSet,     kDstSet,      kDstAlphaWriteMask, kDstAddress,
                                               kFogSet,      kFogInverse,   kFogFar,      kFogDensity,   kStencilSet,
                                               kStencilSet2, kBlendMode,    kTexBlendFactor, kTexColor0, kTexColor1,
                                               kTexAlpha0,   kTexAlpha1};
struct Tex300 {
    uint32_t set = 0, mip = 0, border = 0, levels = 1;
    uint32_t addr[kTexLevels] = {}, pitch[kTexLevels] = {}; // pitch: mantissa | shift << 9
    bool operator==(const Tex300&) const = default;
};
struct Draw300 {
    uint32_t r[kCtx300Regs] = {};
    Tex300 tex[2];
    uint32_t stages = 0, unit[2] = {}; // GL unit of each texture stage
    uint32_t clip_tb = 0, clip_lr = 0;
    bool w = false, fs = false, alpha_one = false; // alpha_one: vertex alpha 1 for the texture environment
};

enum Ctx6326Reg : uint32_t {
    k6CTEnable, k6CZSet, k6CZAddr, k6CAlphaSet, k6CAlphaAddr, k6CDstSet, k6CDstAddr, k6CFogSet, k6CTransLow, k6CBlend,
    kCtx6326Regs,
};
constexpr uint16_t kCtx6326Addr[kCtx6326Regs] = {k6TEnable, k6ZSet, k6ZAddress, k6AlphaSet, k6AlphaAddress,
                                                 k6DstSet,  k6DstAddress, k6FogSet, k6TransLow, k6Blend};
struct Tex6326 {
    uint32_t set = 0, blend = 0, size = 0, lum = 0xffffff, border = 0, levels = 1;
    uint32_t addr[k6TexLevels] = {}, pitch[k6TexLevels] = {}; // pitch: exponent << k6TexPitchShift
    bool operator==(const Tex6326&) const = default;
};
struct Draw6326 {
    uint32_t r[kCtx6326Regs] = {};
    Tex6326 tex;
    bool textured = false, w = false, fs = false, alpha_one = false;
    uint32_t unit = 0, clip_tb = 0, clip_lr = 0;
};

struct SisDev {
    FbDev base;
    Gen gen = Gen::k300;
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    vga::Io io;
    uint32_t device = 0, rev = 0, bdf = 0;
    uint32_t vram_real = 0;  // bytes on the card
    uint32_t mclk = 0, bus = 64; // memory clock kHz, bus width bits
    uint32_t engine_end = 0; // what the engines reach, below the turbo queue
    int32_t queue_free = 0;
    bool hung = false;
    bool work = false;          // registers written since the last fence or idle
    bool pending = false;
    uint64_t seq = 0, done = 0; // fences: work sent, work seen complete
    bool fog_table = false;     // 300: table fog of the DRI1 driver instead of vertex fog
    uint32_t depth = 32;        // of the screen
    uint32_t mode_clock = 0;    // kHz, 0: boot mode
    bool own_mode = false;      // the CRTC is ours (else the boot scanout is kept)
    // what the card has of the 3D state
    bool ctx_valid = false, tex_valid[2] = {}, clip_valid = false;
    Draw300 has300;
    Draw6326 has6326;
    uint32_t primset = 0;
    uint64_t triangles = 0, fills = 0, blits = 0, lockups = 0;
    // EDID and modes
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;
    uint32_t scan_off = 0;
};

extern SisDev g_sis;
inline SisDev* sis(FbDev* d) { return reinterpret_cast<SisDev*>(d); }
inline bool is6326(const SisDev* d) { return d->gen == Gen::k6326; }

// driver.cc
void sis_out(SisDev* d, uint32_t reg, uint32_t v);
void sis_out16(SisDev* d, uint32_t reg, uint16_t v);
void sis_out8(SisDev* d, uint32_t reg, uint8_t v);
bool sis_queue_wait(SisDev* d, int32_t entries);
bool sis_idle(SisDev* d);
bool sis_wait_engine(SisDev* d);
void sis_wait_idle(FbDev* self);
void sis_invalidate(SisDev* d);
void sis_init_hooks(SisDev* d);
void sis_enable_3d_6326(SisDev* d);

// sis300_display.cc
bool sis_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth);
bool sis_set_scanout(FbDev* self, uint32_t off, bool vsync);
bool sis_display_init(SisDev* d);
bool sis_mode_6326(SisDev* d, const modes::ModeTiming& m, uint32_t depth, uint32_t pitch);
uint32_t sis_max_clock(const SisDev* d, uint32_t depth);

// sis300_2d.cc
void sis_init_2d(SisDev* d);
// rop: a raster operation of the colour as source and the destination
bool sis_fill(SisDev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
              uint32_t pixel, uint8_t rop = 0xcc);
bool sis_fill_masked(SisDev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                     uint32_t pixel, uint32_t planes);
bool sis_copy(SisDev* d, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch,
              uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t cpp);
uint32_t sis_2d_cpp_6326(SisDev* d);

// sis300_3d.cc, sis6326_3d.cc
void sis_init_pipe(SisDev* d);
bool sis300_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);
bool sis6326_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);
bool sis300_clear_rect(SisDev* d, const pipe::Surface* color, const pipe::Surface* zs, const pipe::Rect& r,
                       uint32_t argb, float z, uint32_t planes, bool zwrite, uint32_t stencil, uint32_t smask);
bool sis6326_clear_rect(SisDev* d, const pipe::Surface* color, const pipe::Surface* zs, const pipe::Rect& r,
                        uint32_t argb, float z, bool zwrite, uint32_t rop = sis::kRopCopy);

} // namespace fb::sis300
