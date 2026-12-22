// Intel i810, i810-DC100, i810E and i815 integrated graphics: registers and device state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register names and fields as Linux i810fb, the legacy xf86-video-intel i810 driver, the i810 DRM and Mesa driver of
// mesa-remeber give them; no vendor manual is at hand. BAR0: the graphics aperture, BAR1: 512 KiB of registers. The
// chip has no video memory of its own: system pages behind its GTT, which the driver builds, hold everything.

#pragma once

#include "abi/cursor.h"
#include "abi/drm.h"
#include "common/klog.h"
#include "core/shader/fmath.h"
#include "core/util/range_heap.h"
#include "core/vec.h"
#include "drivers/common/edid.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"
#include "drivers/intel-i810/mmio.h"

namespace fb::i810 {

namespace pipe = gpu::pipe;
namespace fm = gpu::fmath;
using abi::PipeFmt;
using namespace fb::fixed;

// --- Registers ---
constexpr uint32_t kRegFence = 0x2000, kRegPgetblCtl = 0x2020;
constexpr uint32_t kRegLpTail = 0x2030, kRegLpHead = 0x2034, kRegLpStart = 0x2038, kRegLpCtl = 0x203c;
constexpr uint32_t kRegHwsPga = 0x2080, kRegIpeir = 0x2088, kRegIpehr = 0x208c, kRegInstDone = 0x2090, kRegNopId = 0x2094;
constexpr uint32_t kRegIer = 0x20a0, kRegIir = 0x20a4, kRegImr = 0x20a8, kRegEir = 0x20b0, kRegEsr = 0x20b8;
constexpr uint32_t kRegFwBlc = 0x20d8, kRegMemMode = 0x20dc, kRegDramCh = 0x3002, kRegGpioA = 0x5010;
constexpr uint32_t kRegVclk2M = 0x6008, kRegVclk2N = 0x600a, kRegVclk2Div = 0x6012, kRegOvrAct = 0x6001c;
constexpr uint32_t kRegPte = 0x10000, kRegDispSl = 0x70000;
constexpr uint32_t kRegDisplayCntl = 0x70008, kRegPixConf0 = 0x70009, kRegPixConf1 = 0x7000a, kRegPixConf2 = 0x7000b;
constexpr uint32_t kRegBltCntl = 0x7000c, kRegCurCntl = 0x70080, kRegCurBase = 0x70084, kRegCurPos = 0x70088;
constexpr uint32_t kRegVga = 0x3c0; // the VGA registers at their port numbers

// VGA extensions: CRTC, graphics controller
constexpr uint8_t kCrExtVTotal = 0x30, kCrExtVDisp = 0x31, kCrExtVSync = 0x32, kCrExtVBlank = 0x33, kCrExtHTotal = 0x35;
constexpr uint8_t kCrExtHBlank = 0x39, kCrExtStart = 0x40, kCrExtOffset = 0x41, kCrExtStartHi = 0x42, kCrInterlace = 0x70;
constexpr uint8_t kCrIoCtl = 0x80, kGrAddrMap = 0x10;
constexpr uint8_t kExtStartEnable = 0x80, kIoExtCrtc = 0x01, kIoExtAttr = 0x02, kMapLinear = 0x02, kMapGtt = 0x08;

// Display control and pixel pipe bytes, BITBLT_CNTL, DRAM_ROW_CNTL_HI, FWATER_BLC
constexpr uint8_t kHiresMode = 0x01, kVgaWrap = 0x02, kDac8Bit = 0x80, kHwCursorEnable = 0x10, kExtPalette = 0x01;
constexpr uint8_t kNoCrtBlankDelay = 0x10, kGammaEnable = 0x08, kColorMode = 0x0f;
constexpr uint8_t kColexpMask = 0x30, kRefreshMask = 0x18, kRefreshOff = 0x00, kRefresh60Hz = 0x08;
constexpr uint32_t kFwBlcMask = 0x00700000u | 0x0001f000u | 0x00000700u | 0x0000001fu;
// Cursor: CURSOR_CONTROL low byte, position sign bits
constexpr uint32_t kCurOriginDisplay = 0x01, kCurMode64x3 = 0x04, kCurModeMask = 0x27, kCurPosSign = 0x8000;
// GPIO pins of the DDC lines (i810fb i810-i2c.c)
constexpr uint32_t kSclDirMask = 0x1, kSclDir = 0x2, kSclValMask = 0x4, kSclIn = 0x10;
constexpr uint32_t kSdaDirMask = 0x100, kSdaDir = 0x200, kSdaValMask = 0x400, kSdaIn = 0x1000;

// GTT and memory
constexpr uint32_t kPage = 4096, kGttBytes = 64u << 10, kGttEntries = kGttBytes / 4u, kGttSpace = kGttEntries * kPage;
constexpr uint32_t kPteValid = 1, kPgetblEnable = 1;
constexpr uint32_t kRingBytes = 64u << 10, kScratchBytes = kPage, kCursorBytes = kPage;
constexpr uint32_t kPoolMin = 4u << 20, kPoolMax = 32u << 20;

// LP ring
constexpr uint32_t kTailMask = 0x000ffff8, kHeadMask = 0x001ffffc, kStartMask = 0x03fffff8, kRingValid = 1;
constexpr uint32_t kHwsSeq = 32; // dword of the sequence number in the status page
constexpr uint64_t kStallUs = 2000000, kSpinUs = 2000;
constexpr uint32_t kBlindPolls = 4000000;

// Instructions
constexpr uint32_t kMiNoop = 0, kMiFlush = (0x4u << 23) | 1u, kMiStoreDwordIdx = (0x21u << 23) | 1u;
constexpr uint32_t kMiWaitEvent = 0x3u << 23, kWaitPlaneAFlip = 1u << 2;
constexpr uint32_t kCmdFrontBuffer = 0x14u << 23, kCmdDestBuffer = 0x15u << 23, kCmdZBuffer = 0x16u << 23;
constexpr uint32_t kBlt = 0x2u << 29, kBltColor = 0x40u << 22, kBltSrcCopy = 0x43u << 22, kBltMonoImm = 0x61u << 22;
constexpr uint32_t kBr13Solid = 1u << 31, kBr13Rtl = 1u << 30, kBr13DynColor = 1u << 26;
constexpr uint32_t kMaxBltDim = 4096, kMaxBltPitch = 8192, kOverlapStrip = 8;
constexpr uint32_t kMaxDotKhz = 203000; // the largest pixel clock of the watermark tables

// Fences: 8 regions of 512 KiB to 32 MiB in the GTT space, X-major tiles of 128 bytes by 16 rows
constexpr uint32_t kFences = 8, kTileW = 128, kTileH = 16, kTileBytes = kTileW * kTileH;
constexpr uint32_t kFenceMin = 512u << 10, kFenceMax = 32u << 20, kFenceStartMask = 0x03f80000u, kFenceValid = 1;
constexpr uint32_t kTiling = 1; // ColorSurf::tiling of fenced X tiles

enum class Chip : uint8_t { kI810, kI810Dc100, kI810E, kI815 };

// What the display runs
struct Display {
    modes::ModeTiming mode;
    uint32_t pitch = 0, scanout = 0;
    uint32_t m = 0, n = 0, p = 0; // VCLK2 divisors as programmed
    uint32_t watermark = 0;
    bool valid = false;
};

// A fence register and the surface it serves
struct Fence {
    uint32_t start = 0, bytes = 0, pitch = 0; // 0 bytes: free
    uint64_t used = 0;                         // sequence number of the last work through it
    uint64_t stamp = 0;                        // least recently used
    bool pinned = false;                       // a CPU view needs it
};

// System memory the driver handed out behind the pool: GTT offset, pages and their CPU mapping
struct SysMem {
    uint64_t off = 0, size = 0;
    uint8_t* cpu = nullptr;
    uint32_t handle = 0;
};

struct I810Dev {
    FbDev base{};
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    uint16_t device_id = 0;
    Chip chip = Chip::kI810;
    uint32_t bdf = 0;
    uint64_t aperture = 0; // bytes of the GTT space the CPU reaches through FbDev::pixels

    // GTT: the table, a scratch page for unused entries, the pool behind the aperture start
    uintptr_t gtt_cpu = 0;
    uint64_t gtt_pa = 0, scratch_pa = 0, hws_pa = 0, cursor_pa = 0;
    uintptr_t hws_cpu = 0, cursor_cpu = 0;
    uint32_t pool_bytes = 0, pool_handle = 0;
    gpu::Vec<SysMem> sys;    // sorted by off

    // LP ring at ring_off in the pool
    uint32_t ring_off = 0, scratch_off = 0;
    uint32_t tail = 0;
    uint64_t seq = 0, done = 0; // sequence numbers emitted and known complete
    uint64_t batches = 0, resets = 0;
    bool ring_on = false;
    enum class Engine : uint8_t { kNone, k2d, k3d } engine = Engine::kNone;
    bool maps_reset = false; // the texture maps of the 3D engine point at the scratch page

    // Fences
    Fence fence[kFences];
    uint64_t fence_clock = 0;
    uint64_t fence_steals = 0;

    // Display
    Display disp;
    uint32_t cursor_hot_x = 0, cursor_hot_y = 0;
    bool cursor_ready = false;
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;
    vga::Io vga;

    // 3D: state words the card holds
    bool ctx_valid = false, tex_dirty = true;
    gpu::Vec<uint32_t> ctx;
    uint64_t triangles = 0, tri_batches = 0;
};

extern I810Dev g_i810;
inline uint32_t pow2_ceil(uint32_t v) { return v <= 1u ? 1u : 1u << (32u - static_cast<uint32_t>(__builtin_clz(v - 1u))); }
inline I810Dev* dev_of(FbDev* b) { return reinterpret_cast<I810Dev*>(b); }
inline const I810Dev* dev_of(const FbDev* b) { return reinterpret_cast<const I810Dev*>(b); }
inline bool is_i815(const I810Dev* d) { return d->chip == Chip::kI815; }

// driver.cc: GTT, ring, fences
bool ring_begin(I810Dev* d, uint32_t dwords);
void ring_put(I810Dev* d, uint32_t v);
void use_engine(I810Dev* d, I810Dev::Engine e);
uint64_t emit_seq(I810Dev* d);
bool poll(I810Dev* d);
bool wait_seq(I810Dev* d, uint64_t seq);
void engine_reset(I810Dev* d);
void ring_start(I810Dev* d);
void hw_wait_idle(FbDev* self);
void hw_flush(FbDev* self);
uint64_t hw_fence(FbDev* self);
bool hw_fence_passed(FbDev* self, uint64_t token);
void hw_stop(FbDev* self);
void hw_status(FbDev* self, gpu::Vec<char>& out);
void set_pte(I810Dev* d, uint32_t gtt, uint64_t pa);
void clear_pte(I810Dev* d, uint32_t gtt);
bool gtt_layout(I810Dev* d, const uint64_t* pool_pages, uint32_t pool_pages_n);
void sys_hooks(I810Dev* d);
const SysMem* sys_at(const I810Dev* d, uint64_t off);
bool mapped(const I810Dev* d, uint64_t start, uint64_t bytes);
void init_hooks(I810Dev* d);
// Fences: a fence for [start, start + bytes) at pitch, which work up to the next sequence number uses
bool fence_need(I810Dev* d, uint32_t start, uint32_t bytes, uint32_t pitch, bool pin = false);
void fence_unpin(I810Dev* d, uint32_t start);
void fence_drop(I810Dev* d, uint64_t start, uint64_t bytes);
uint32_t fence_pitch_code(uint32_t pitch);
uint32_t fence_size_code(uint32_t bytes);

// i810_display.cc
bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
bool read_edid(I810Dev* d);
bool calc_vclk(uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& p);
uint32_t vclk_khz(uint32_t m, uint32_t n, uint32_t p);
uint32_t watermark(uint32_t bpp, uint32_t khz);
uint32_t screen_pitch(uint32_t width, uint32_t bpp);
vga::Io vga_of(I810Dev* d);

// i810_2d.cc
bool fill(I810Dev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel);
bool copy(I810Dev* d, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
          uint32_t w, uint32_t h, uint32_t cpp);
bool mono(I810Dev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
          const uint8_t* bits, size_t len);
void init_2d(I810Dev* d);

// i810_tiles.cc
void init_tiles(I810Dev* d);
uint32_t tiled_bytes(uint32_t pitch, uint32_t height);
uint32_t tile_pitch(uint32_t width, uint32_t cpp);
bool surface_fence(I810Dev* d, uint64_t off, uint32_t tiling, uint32_t pitch, uint32_t height, bool pin = false);

// i810_3d.cc
void init_pipe(FbDev& b);

} // namespace fb::i810
