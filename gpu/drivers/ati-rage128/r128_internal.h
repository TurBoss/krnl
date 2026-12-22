// ATI Rage 128 (GL/VR, 4X, Pro, Pro Ultra, Mobility M3/M4) display, 2D and fixed-function 3D driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// BAR0: linear aperture of the video memory (big-endian hosts: swapped per pixel size by CONFIG_CNTL); BAR2: 16 KB of
// registers. Commands are CCE packets in a ring of system memory behind the PCI GART (mesa-remeber DRM r128_cce.c),
// or PACKET0 streams written by MMIO without the microcode.

#pragma once

#include "abi/cursor.h"
#include "abi/drm.h"
#include "abi/endian.h"
#include "core/vec.h"
#include "drivers/amd-common/ddc_gpio.h"
#include "drivers/amd-common/legacy_pll.h"
#include "drivers/ati-rage128/mmio.h"
#include "drivers/ati-rage128/state.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/mode.h"
#include "drivers/fb_drv.h"

namespace fb::r128 {

// Clock, bus and display registers
constexpr uint32_t kRegClockCntlIndex = 0x08, kRegClockCntlData = 0x0c, kRegBusCntl = 0x30, kRegGenIntCntl = 0x40;
constexpr uint32_t kRegCrtcGenCntl = 0x50, kRegCrtcExtCntl = 0x54, kRegDacCntl = 0x58, kRegCrtcStatus = 0x5c, kRegGpioMonid = 0x68;
constexpr uint32_t kRegPaletteIndex = 0xb0, kRegPaletteData = 0xb4, kRegConfigCntl = 0xe0, kRegGenResetCntl = 0xf0;
constexpr uint32_t kRegConfigMemsize = 0xf8, kRegMemCntl = 0x140, kRegAgpCntl = 0x174, kRegPciGartPage = 0x17c;
constexpr uint32_t kRegPcNguiCtlstat = 0x184, kRegCrtcHTotalDisp = 0x200, kRegCrtcHSyncStrtWid = 0x204, kRegCrtcVTotalDisp = 0x208;
constexpr uint32_t kRegCrtcVSyncStrtWid = 0x20c, kRegCrtcOffset = 0x224, kRegCrtcOffsetCntl = 0x228, kRegCrtcPitch = 0x22c;
constexpr uint32_t kRegOvrClr = 0x230, kRegOvrWidLeftRight = 0x234, kRegOvrWidTopBottom = 0x238;
constexpr uint32_t kRegCurOffset = 0x260, kRegCurHorzVertPosn = 0x264, kRegCurHorzVertOff = 0x268, kRegCurClr0 = 0x26c, kRegCurClr1 = 0x270;
constexpr uint32_t kRegFpGenCntl = 0x284, kRegLvdsGenCntl = 0x2d0, kRegDdaConfig = 0x2e0, kRegDdaOnOff = 0x2e4;
constexpr uint32_t kRegBmChunk0Val = 0xa18;
// CCE
constexpr uint32_t kRegPm4BufferOffset = 0x700, kRegPm4BufferCntl = 0x704, kRegPm4BufferWmCntl = 0x708;
constexpr uint32_t kRegPm4DlRptr = 0x710, kRegPm4DlWptr = 0x714, kRegPm4Stat = 0x7b8, kRegPm4MicrocodeAddr = 0x7d4;
constexpr uint32_t kRegPm4MicrocodeDataH = 0x7dc, kRegPm4MicrocodeDataL = 0x7e0, kRegPm4BufferAddr = 0x7f0, kRegPm4MicroCntl = 0x7fc;
constexpr uint32_t kPm4Mode64 = 8u << 28, kPm4NoUpdate = 1u << 27, kPm4MicroFreerun = 1u << 30, kAgpOffset = 0x02000000;

// PLL registers (CLOCK_CNTL_INDEX)
constexpr uint32_t kPllPpllCntl = 2, kPllPpllRefDiv = 3, kPllPpllDiv3 = 7, kPllVclkEcpCntl = 8, kPllHtotalCntl = 9;
constexpr uint32_t kPllXMpllRefFbDiv = 0xa, kPllXclkCntl = 0xd, kPllMclkCntl = 0xf;
constexpr uint32_t kPllWrEn = 0x80, kPpllReset = 1, kPpllAtomicUpdateEn = 1u << 16, kPpllVgaAtomicUpdateEn = 1u << 17;
constexpr uint32_t kPpllAtomicUpdateR = 1u << 15, kPpllAtomicUpdateW = 1u << 15, kPpllRefDivMask = 0x3ff;
constexpr uint32_t kPpllFbMask = 0x7ff, kPpllPostMask = 7u << 16, kVclkSrcMask = 3, kVclkSrcPpll = 3;
constexpr uint32_t kForceGcp = 1u << 16, kForcePipe3dCp = 1u << 17, kPllDivSelShift = 8;

// CRTC_GEN_CNTL, CRTC_EXT_CNTL, DAC_CNTL, CRTC_STATUS, BUS_CNTL, PC_NGUI_CTLSTAT, GEN_RESET_CNTL
constexpr uint32_t kCrtcDblScan = 1, kCrtcInterlace = 1u << 1, kCrtcCsync = 1u << 4, kCrtcPixShift = 8, kCrtcCurEn = 1u << 16;
constexpr uint32_t kCrtcExtDisp = 1u << 24, kCrtcEn = 1u << 25, kCrtcDispReqDis = 1u << 26;
constexpr uint32_t kVgaAtiLinear = 1u << 3, kXcrtCntEn = 1u << 6, kCrtcDisplayDis = 1u << 10, kCrtcCrtOn = 1u << 15;
constexpr uint32_t kFpActive = 1u << 23, kDac8Bit = 1u << 8, kDacMaskAll = 0xffu << 24, kCrtcVblankSave = 1u << 1;
constexpr uint32_t kBusMasterDis = 1u << 6, kPcFlushAll = 0xff, kPcBusy = 1u << 31, kSoftResetGui = 1;
constexpr uint32_t kFpFpon = 1, kLvdsOn = 1;
// BM_CHUNK_0_VAL: bus mastering through the PCI GART on AGP cards
constexpr uint32_t kBmForceToPci = 7u << 21;

constexpr uint32_t kGartEntries = 8192, kGartTableBytes = kGartEntries * 4, kRingBytes = 128u << 10, kRingShadow = 32;
constexpr uint32_t kCtxMax = 96, kBatchDwords = 16384, kVtxChunk = 64u << 10, kUcodeWords = 256;
constexpr uint32_t kCursorBytes = 1024, kStagingRows = 256u << 10; // staging of tiled surfaces, bytes per pass
constexpr uint64_t kStallUs = 2000000, kSpinUs = 2000;
constexpr uint32_t kBlindPolls = 4000000;

enum class Chip : uint8_t { kPlain, kPro, kMobility };

// What the hardware runs: CRTC 1, the PPLL, the display FIFO
struct Display {
    modes::ModeTiming mode;
    uint32_t gen_cntl = 0, h_total_disp = 0, h_sync = 0, v_total_disp = 0, v_sync = 0, pitch = 0;
    uint32_t ppll_fb = 0, ppll_code = 0, dda_config = 0, dda_on_off = 0;
    bool valid = false;
};

struct Clocks {
    uint32_t ref_khz = 29500, ref_div = 0, xclk_khz = 0;
    uint32_t vco_min = 125000, vco_max = 250000;
};

// A chunk of the vertex area and the batch that used it last
struct VtxChunk {
    uint32_t off = 0; // from dma_va, also its GART address
    uint64_t seq = 0;
};

struct R128Dev {
    FbDev base{};
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    uint16_t device_id = 0;
    uint32_t bdf = 0;
    Chip chip = Chip::kPlain;
    bool agp_card = false, crtc2 = false, panel = false;
    uint32_t mem_cntl = 0;
    Clocks clk;
    Display disp;
    uint32_t cursor_off = 0, cursor_hot_x = 0, cursor_hot_y = 0;
    bool cursor_ready = false;
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;

    // Commands: the batch in its own buffer goes to the ring by the CCE, or as MMIO writes
    gpu::Vec<uint32_t> batch;
    uint32_t tail = 0;
    bool cce = false;              // microcode loaded and the ring runs
    gpu::Vec<uint32_t> ucode;      // high, low per word
    uintptr_t dma_va = 0;
    uint32_t dma_pa = 0, dma_bytes = 0;
    uint32_t table_off = 0, dummy_off = 0, ring_off = 0;
    uint32_t ring_dw = kRingBytes / 4, ring_tail = 0;
    gpu::Vec<VtxChunk> vtx;
    uint32_t vtx_cur = 0, vtx_used = 0;
    uint64_t seq = 0, done = 0;    // batches sent and known to be complete
    uint64_t batches = 0, resets = 0;

    // Tiles: depth buffers in tiles as DRI1 ran them, colour buffers only with tile_color
    bool tile_depth = true, tile_color = false;

    // 3D: the context the card has from the last draw
    bool ctx_valid = false;
    uint32_t ctx[kCtxMax] = {};
    uint64_t scratch_off = 0, scratch_bytes = 0; // colour buffer of depth-only draws
};

extern R128Dev g_r128;

// driver.cc: command stream and engine
uint32_t* emit_begin(R128Dev* m, uint32_t dwords);
inline void emit_end(R128Dev* m, uint32_t* p) { m->tail = static_cast<uint32_t>(p - m->batch.data()); }
void emit(R128Dev* m, uint32_t reg, uint32_t v);
uint32_t* emit_regs(R128Dev* m, uint32_t reg, uint32_t n);
void kick(R128Dev* m);
bool poll(R128Dev* m);
bool wait_seq(R128Dev* m, uint64_t seq);
bool vtx_alloc(R128Dev* m, uint32_t bytes, uint32_t& gart, uint32_t*& cpu);
bool wait_engine_idle(uintptr_t mmio);
void engine_reset(R128Dev* m);
void hw_wait_idle(FbDev* self);
void hw_flush(FbDev* self);
uint64_t hw_fence(FbDev* self);
bool hw_fence_passed(FbDev* self, uint64_t token);
void hw_stop(FbDev* self);
void hw_status(FbDev* self, gpu::Vec<char>& out);
void vram_bytes(R128Dev* m, uint32_t at, uint8_t* data, uint32_t n, bool write);
uint32_t pll_r(uintptr_t mmio, uint32_t idx);
void pll_w(uintptr_t mmio, uint32_t idx, uint32_t v);
bool dma_layout(R128Dev& m);
bool cce_start(R128Dev& m);
bool batch_init(R128Dev& m);
void init_hooks(R128Dev& m);
const char* identify(R128Dev& m, uint16_t dev);

// r128_display.cc
void clocks_init(R128Dev* m);
bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
bool read_edid(R128Dev* m);
bool adopt_boot_mode(R128Dev* m);
uint32_t crtc_format(uint32_t depth);
bool crtc_regs(const modes::ModeTiming& t, uint32_t depth, uint32_t pitch_px, bool fp, Display& d);
bool dda_regs(const R128Dev* m, uint32_t vclk_khz, uint32_t bpp, uint32_t& config, uint32_t& on_off);

// r128_2d.cc
void engine_init(R128Dev* m);
void init_2d(R128Dev* m);
uint32_t screen_dt(const FbDev* b);
struct Surf2d {
    uint32_t off = 0, pitch = 0; // bytes
    bool tiled = false;
};
void fill(R128Dev* m, const Surf2d& d, uint32_t dt, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color, uint32_t mask);
void copy(R128Dev* m, const Surf2d& d, uint32_t dx, uint32_t dy, const Surf2d& s, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dt);
bool staged_rows(R128Dev* m, const Surf2d& tiled, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, uint32_t pitch,
                 bool write);
bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h);
bool hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg_rgb,
                      uint32_t bg_rgb, const uint8_t* bits, size_t bits_len);
bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes);
bool surf_place(const R128Dev* m, Surf2d& s, uint32_t cpp, uint32_t& x, uint32_t& y, uint32_t w, uint32_t h);
uint32_t dt_of_bytes(uint32_t bytes);
void init_color_tiles(FbDev& b);

// r128_3d.cc
void init_pipe(FbDev& b);
bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);
bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c);

} // namespace fb::r128
