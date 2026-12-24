// Intel i740 (Real3D StarFighter and others, AGP and PCI): registers and device state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// PCI configuration, the DRAM registers XR50-XR56 and the supported modes from the Intel740 datasheet 290618-002; the
// other register names and fields as xf86-video-i740 1.4.0 (i740_reg.h) and Linux i740fb give them, the datasheet
// leaves them out. BAR0 (LMADR): the local memory, BAR1 (MMADR): 512 KiB of registers with the VGA ports at their
// numbers. The blitter takes its registers through the low priority FIFO. The 3D instructions as Intel's Win9x HAL sends
// them: i740_3d_regs.h.

#pragma once

#include "abi/cursor.h"
#include "common/klog.h"
#include "core/vec.h"
#include "core/util/range_heap.h"
#include "drivers/common/agp.h"
#include "drivers/common/edid.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"
#include "drivers/intel-common/vga_ext.h"
#include "drivers/intel-i740/i740_3d_regs.h"
#include "drivers/intel-i740/mmio.h"

namespace fb::i740 {

namespace vx = fb::intel::vga_ext;
namespace pipe = gpu::pipe;
using abi::PipeFmt;

// --- Registers in BAR1 ---
constexpr uint32_t kMmioBytes = 0x80000, kRegVga = 0x3c0;
constexpr uint32_t kRegLpFifo = 0x1000, kRegLpCount = 0x3040, kRegFwBlc = 0x6000;
constexpr uint32_t kRegBr00 = 0x40000, kRegBr04 = 0x40010, kRegBltData = 0x50000;
constexpr uint16_t kXrIdx = 0x16, kMrIdx = 0x12; // 0x3d6 and 0x3d2 from 0x3c0

// Extension registers (XR)
constexpr uint8_t kXrIoCtl = 0x09, kXrAddrMap = 0x0a, kXrBltCntl = 0x20, kXrDisplayCntl = 0x40;
constexpr uint8_t kXrDramRowCntlLo = 0x51, kXrDramExtCntl = 0x53, kXrRowBndry1 = 0x56;
constexpr uint8_t kXrDpms = 0x61, kXrDdcDrive = 0x62, kXrDdcState = 0x63;
constexpr uint8_t kXrPixPipe0 = 0x80, kXrPixPipe1 = 0x81, kXrPixPipe2 = 0x82;
constexpr uint8_t kXrCurCntl = 0xa0, kXrCurBaseLo = 0xa2, kXrCurBaseHi = 0xa3, kXrCurXLo = 0xa4, kXrCurXHi = 0xa5, kXrCurYLo = 0xa6;
constexpr uint8_t kXrCurYHi = 0xa7, kXrVclkM = 0xc8, kXrVclkN = 0xc9, kXrVclkMsbs = 0xca, kXrVclkDiv = 0xcb, kXrPllCntl = 0xce;
// Multimedia registers (MR)
constexpr uint8_t kMrColKey1 = 0x3c, kBlankOverlay = 0x20;

// Fields
constexpr uint8_t kIoExtCrtc = 0x01, kIoExtAttr = 0x02, kMapLinear = 0x02, kMapPage = 0x01;
constexpr uint8_t kColexpMask = 0x30, kBltBusy = 0x01, kHiresMode = 0x01, kVgaWrap = 0x02;
constexpr uint8_t kRasTiming = 0x08, kRasPrecharge = 0x04;
constexpr uint8_t kRefreshMask = 0x03, kRefreshOff = 0x00, kRefresh60Hz = 0x01, kColorMode = 0x0f, kGammaDisplay = 0x08;
constexpr uint8_t kDdcScl = 0x08, kDdcSda = 0x04;
constexpr uint8_t kCurOriginDisplay = 0x10, kCurMode64x3 = 0x04, kCurNeg = 0x80;
constexpr uint8_t kVcoNMsbs = 0x30, kVcoMMsbs = 0x03, kRefDiv1 = 0x01;
constexpr uint32_t kFwLmiMask = 0x7f3f0000u;

// The blitter: one packet of 11 registers through the FIFO, BR08 (the size) last starts it
constexpr uint32_t kFifoDepth = 16, kCmdBltFull = 0x6000000au, kPacketDwords = 12;
constexpr uint32_t kBr04SolidPat = 1u << 19, kBr04PatMono = 1u << 18, kBr04BotToTop = 1u << 9, kBr04RightToLeft = 1u << 8;
constexpr uint32_t kRopSrc = 0xcc, kRopPat = 0xf0;
constexpr uint32_t kMaxBlt = 0x1fff; // bytes of a row, rows and pitches: 13 bits

// Memory: the 4 KiB cursor area (datasheet 4.4.3) aligned below 4 MiB (CURSOR_BASEADDR holds bits 21:12), up to 8 MiB
constexpr uint32_t kPage = 4096, kCursorReach = 4u << 20, kVramMin = 1u << 20, kVramMax = 8u << 20;

enum class Bus : uint8_t { kAgp, kPci };

// 3D: system pages behind the GART at pipe offsets from kSysOff, batches of kBatchBytes and the status page among them
constexpr uint64_t kSysOff = 16u << 20;
constexpr uint32_t kBatches = 4, kBatchBytes = 64u << 10, kCmdBytes = kBatches * kBatchBytes + kPage;
constexpr uint32_t kStatusSeq = kBatches * kBatchBytes; // offset of the sequence the batches store

struct SysMem {
    uint64_t off = 0, size = 0;
    uint8_t* cpu = nullptr;
    uint32_t handle = 0;
};

// Targets: rows of up to 4088 bytes (kOpColor), at most 2048 x 1024 pixels (its size fields, the SDM's vertex ranges)
constexpr uint32_t kTargetMaxW = 2048, kTargetMaxH = 1024;
// Depth in whole tiles of 128 bytes by 16 rows (UNVERIFIED geometry), ending on 2 KiB for a fence
inline uint32_t zs_pitch(uint32_t w) { return (w * 2u + kFencePitchGrain - 1u) & ~(kFencePitchGrain - 1u); }
inline uint64_t zs_bytes(uint32_t w, uint32_t h) {
    return (uint64_t{zs_pitch(w)} * ((h + 15u) & ~15u) + kFenceGrain - 1u) & ~uint64_t{kFenceGrain - 1u};
}
// Map format of a texture format, 0: none
inline uint32_t map_format(abi::PipeFmt f) {
    switch (f) {
    case abi::PipeFmt::kB5G6R5Unorm: return kMapRgb565;
    case abi::PipeFmt::kB5G5R5A1Unorm: return kMapArgb1555;
    case abi::PipeFmt::kB4G4R4A4Unorm: return kMapArgb4444;
    default: return 0;
    }
}
// Levels one after the other in the HAL's tiles, each on 64 bytes
inline uint64_t tex_level_off(const gpu::pipe::Texture& t, uint32_t level) {
    uint64_t o = 0;
    for (uint32_t l = 0; l < level; ++l) o += (tiled_bytes(fixed::mip_dim(t.width, l), fixed::mip_dim(t.height, l), 16) + 63u) & ~uint64_t{63};
    return o;
}

// A depth buffer the driver tiled through a fence
struct Fence {
    uint32_t start = 0, end = 0, pitch = 0;
};

struct Display {
    modes::ModeTiming mode;
    uint32_t pitch = 0, scanout = 0, khz = 0;
    uint32_t m = 0, n = 0, p = 0;
    uint32_t watermark = 0;
    bool valid = false;
};

struct I740Dev {
    FbDev base{};
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    uint16_t vendor = 0, device = 0;
    Bus bus = Bus::kAgp;
    uint32_t vram = 0; // bytes of local memory
    bool sgram = false;
    uint32_t cursor_off = 0;
    uint32_t ecpp = 1; // bytes per pixel of the blitter (BITBLT_CNTL colour expansion depth)
    uint32_t fifo_free = 0;
    bool dead = false;
    uint64_t fills = 0, copies = 0, packets = 0, lockups = 0;

    Display disp;
    uint32_t cursor_hot_x = 0, cursor_hot_y = 0;
    bool cursor_ready = false;
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;
    vga::Io vga;

    // 3D (i740_3d.cc)
    uint32_t bdf = 0;
    agp::AgpBridge agp{};
    uint64_t aper_bus = 0; // card address of the first GART page
    bool agp_on = false;
    gpu::Vec<SysMem> sys;
    Fence fence[kFences];
    uint8_t* cmd = nullptr; // the batches and the status page
    uint64_t cmd_off = 0;
    uint32_t batch = 0, pos = 0; // batch being filled, its dwords
    uint64_t seq = 0, done = 0, batch_seq[kBatches] = {};
    gpu::Vec<uint32_t> ctx; // state words the card holds
    bool ctx_valid = false, tex_dirty = false;
    uint64_t triangles = 0, batches = 0, tri_batches = 0;
};

extern I740Dev g_i740;

constexpr uint64_t kLockupUs = 1000000, kSettleUs = 5000000;
constexpr uint32_t kSpinPolls = 2000, kBlindPolls = 4000000;
inline uint64_t now_us(I740Dev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }
// Bounded by time with a ring, else by a count of polls (host tests)
template <typename F> bool poll(I740Dev* d, uint64_t timeout_us, F&& done) {
    if (done()) return true;
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; !done(); ++polls) {
        if (polls < kSpinPolls) continue;
        if (d->ring ? now_us(d) - start > timeout_us : polls > kBlindPolls) return false;
        if (d->ring) usr::sleep_ms(*d->ring, 1);
    }
    return true;
}
inline I740Dev* dev_of(FbDev* b) { return reinterpret_cast<I740Dev*>(b); }
inline uint8_t xr(const I740Dev* d, uint8_t i) { return d->vga.idx_rd(kXrIdx, i); }
inline void xr(const I740Dev* d, uint8_t i, uint8_t v) { d->vga.idx_wr(kXrIdx, i, v); }
inline void xr_rmw(const I740Dev* d, uint8_t i, uint8_t keep, uint8_t set) { d->vga.idx_rmw(kXrIdx, i, keep, set); }
inline uint8_t mr(const I740Dev* d, uint8_t i) { return d->vga.idx_rd(kMrIdx, i); }
inline void mr(const I740Dev* d, uint8_t i, uint8_t v) { d->vga.idx_wr(kMrIdx, i, v); }

// driver.cc
vga::Io vga_of(I740Dev* d);
bool size_memory(I740Dev* d);
bool fifo_room(I740Dev* d, uint32_t dwords);
bool engine_idle(I740Dev* d);
void lockup(I740Dev* d, const char* what);
void hw_wait_idle(FbDev* self);
void init_hooks(I740Dev* d);

// i740_display.cc
uint32_t max_khz(uint32_t depth);
bool calc_vclk(uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& p);
uint32_t vclk_khz(uint32_t m, uint32_t n, uint32_t p);
uint32_t watermark(uint32_t bpp, bool sgram, uint32_t khz);
uint32_t screen_pitch(uint32_t width, uint32_t bpp);
bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
bool read_edid(I740Dev* d);

// i740_3d.cc
bool init_3d(I740Dev* d);
void init_pipe(I740Dev* d);
void submit(I740Dev* d);
bool wait_seq(I740Dev* d, uint64_t seq);
uint64_t hw_fence(FbDev* self);
bool hw_fence_passed(FbDev* self, uint64_t token);
void hw_vram_free(FbDev* self, uint64_t off, uint64_t bytes);

// i740_2d.cc
bool fill(I740Dev* d, uint32_t off, uint32_t pitch, uint32_t bytes, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel);
bool copy(I740Dev* d, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
          uint32_t w, uint32_t h, uint32_t bytes);
void init_2d(I740Dev* d);

} // namespace fb::i740
