// ATI Mach64 (3D Rage Pro, Rage LT Pro, Rage XL/XC, Rage Mobility) display, 2D and fixed-function 3D driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// BAR0: linear aperture, video memory up to 8 MB - 4 KB with the register window at 0x7ff800 (big-endian hosts: the
// lower aperture swaps by MEM_CNTL); BAR2: the same 4 KB register window. Commands go to the engine as register
// streams by GUI bus mastering from system memory (Linux mach64_dma.c), or by MMIO writes without it.

#pragma once

#include "abi/cursor.h"
#include "abi/drm.h"
#include "abi/endian.h"
#include "core/vec.h"
#include "drivers/ati-mach64/mmio.h"
#include "drivers/ati-mach64/state.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/mode.h"
#include "drivers/fb_drv.h"

namespace fb::mach64 {

// Display, clock and bus registers (block 0)
constexpr uint32_t kRegCrtcHTotalDisp = 0x400, kRegCrtcHSyncStrtWid = 0x404, kRegCrtcVTotalDisp = 0x408, kRegCrtcVSyncStrtWid = 0x40c;
constexpr uint32_t kRegCrtcVlineCrntVline = 0x410, kRegCrtcOffPitch = 0x414, kRegCrtcIntCntl = 0x418, kRegCrtcGenCntl = 0x41c;
constexpr uint32_t kRegDspConfig = 0x420, kRegDspOnOff = 0x424, kRegI2cCntl0 = 0x43c;
constexpr uint32_t kRegCurClr0 = 0x460, kRegCurClr1 = 0x464, kRegCurOffset = 0x468, kRegCurHorzVertPosn = 0x46c, kRegCurHorzVertOff = 0x470;
constexpr uint32_t kRegScratch0 = 0x480, kRegClockCntl = 0x490, kRegBusCntl = 0x4a0, kRegLcdIndex = 0x4a4, kRegLcdData = 0x4a8;
constexpr uint32_t kRegMemCntl = 0x4b0, kRegI2cCntl1 = 0x4bc, kRegDacRegs = 0x4c0, kRegDacCntl = 0x4c4;
constexpr uint32_t kRegGenTestCntl = 0x4d0, kRegCnfgChipId = 0x4e0, kRegCnfgStat0 = 0x4e4, kRegCnfgStat1 = 0x4e8, kRegMemBufCntl = 0x42c;
constexpr uint32_t kRegContextMask = 0x720, kRegScLeft = 0x6a0, kRegScRight = 0x6a4, kRegScTop = 0x6ac, kRegScBottom = 0x6b0;

// CRTC_GEN_CNTL, CRTC_INT_CNTL
constexpr uint32_t kCrtcDblScan = 1u << 0, kCrtcInterlace = 1u << 1, kCrtcDisplayDis = 1u << 6, kCrtcPixShift = 8;
constexpr uint32_t kCrtcExtDisp = 1u << 24, kCrtcEn = 1u << 25, kCrtcVgaLinear = 1u << 27, kCrtcLockRegs = 1u << 22;
constexpr uint32_t kCrtcVsyncIntEn = 1u << 12;
constexpr uint32_t kCrtcVblank = 1u << 0;
// BUS_CNTL, GEN_TEST_CNTL, MEM_CNTL, MEM_BUF_CNTL, GUI_CNTL, DAC_CNTL
constexpr uint32_t kBusMasterDis = 1u << 6, kBusFifoErrAck = 1u << 21, kBusHostErrAck = 1u << 23, kBusExtRegEn = 1u << 27;
constexpr uint32_t kGuiEngineEnable = 1u << 8, kHwCursorEnable = 1u << 7;
constexpr uint32_t kMemSizeMask = 0xf, kAperEndianMask = 0xfu << 24, kUpperAperShift = 26;
constexpr uint32_t kInvalidateRbCache = 1u << 23;
constexpr uint32_t kCmdFifoMask = 3, kCmdFifo128 = 1;
constexpr uint32_t kDac8Bit = 1u << 8;
// Bus master descriptors: one per 4 KB, the table 16 KB aligned to its size
constexpr uint32_t kDescBytes = 16, kDescChunk = 4096, kTableBytes = 16384, kTableEntries = kTableBytes / kDescBytes;
constexpr uint32_t kDescHoldOffset = 1u << 30, kDescEol = 1u << 31, kApertureRegs = 0x7ff800;
constexpr uint32_t kVramLimit = 0x7ff000;
constexpr uint32_t kSlotBytes = 32768, kSlotDescs = kSlotBytes / kDescChunk;
// I2C_CNTL_0 byte 1: the lines of the Rage Pro's I2C port
constexpr uint32_t kI2cScl = 0x40, kI2cSda = 0x80;

constexpr uint32_t kStateRegs = 32; // registers of a draw's state (mach64_3d.cc)
constexpr uint64_t kStallUs = 2000000, kSpinUs = 2000;
constexpr uint32_t kBlindPolls = 4000000;

enum class Chip : uint8_t { kRagePro, kRageLtPro, kRageXl, kRageMobility };

// Clock limits of a chip family (atyfb aty_chips[]), MHz
struct ClockLimits {
    uint32_t pll, mclk, xclk;
};

struct Pll {
    uint32_t ref_khz = 14318;  // 14.31818 or 29.498928 MHz
    uint32_t ref_div = 0, pll_ref_div = 0;
    uint32_t mclk_fb_div = 0, mclk_post_div = 1, mclk_fb_mult = 2;
    uint32_t xclk_post_div = 0, xclk_ref_div = 1;
    uint32_t dsp_loop_latency = 0, dsp_precision = 0, fifo_size = 32;
    uint32_t page_size = 0, ras = 0, trp = 0;
};

// What the hardware runs: one CRTC, the cursor, the DAC
struct Display {
    modes::ModeTiming mode;
    uint32_t h_total_disp = 0, h_sync = 0, v_total_disp = 0, v_sync = 0;
    uint32_t gen_cntl = 0, off_pitch = 0, scanout = 0;
    uint32_t vclk_post = 0, vclk_fb = 0;
    uint32_t dsp_config = 0, dsp_on_off = 0;
    bool valid = false;
};

// A batch slot of bus master memory with its range of descriptors
struct Slot {
    uint32_t off = 0;   // from dma_va
    uint32_t first = 0; // descriptor
    uint64_t seq = 0;   // of the batch it holds
};

struct Mach64Dev {
    FbDev base{};
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    uint16_t device_id = 0;
    uint8_t rev = 0;
    uint32_t bdf = 0, irq = 0;
    Chip chip = Chip::kRagePro;
    ClockLimits limits{230, 100, 100};
    bool panel = false;      // an LCD controller drives the screen: the boot scanout stays
    uint32_t aper_swap = 0;  // bytes of a swap unit of the lower aperture, 0: none
    uint32_t mem_cntl = 0, ram_type = 0;
    Pll pll;
    Display disp;
    uint32_t cursor_off = 0, cursor_hot_x = 0, cursor_hot_y = 0;
    bool cursor_ready = false;
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;

    // Commands: register streams in the slot being built, sent by bus mastering or MMIO writes
    bool dma = false;
    uintptr_t dma_va = 0;
    uint32_t dma_pa = 0, dma_bytes = 0;
    uint32_t table_off = 0;       // of the descriptor table from dma_va
    gpu::Vec<Slot> slots;
    gpu::Vec<uint32_t> mmio_buf;  // the stream without bus mastering
    uint32_t* cmd = nullptr;
    uint32_t tail = 0, cap = 0;   // dwords
    uint32_t build = 0;           // slot being built
    uint64_t seq = 0, done = 0;   // batches sent and known to be complete
    uint64_t running = 0;         // the batch the engine fetches, 0: none
    uint32_t running_end = 0;     // BM_GUI_TABLE once it reached the end
    uint64_t batches = 0, resets = 0;
    bool setup_dirty = true;      // bus mastering set up again after a reset

    // 3D: registers the card has, from the last draw
    bool ctx_valid = false;
    uint32_t ctx[kStateRegs] = {};
};

extern Mach64Dev g_mach64;

// driver.cc: command stream and engine
uint32_t* emit_begin(Mach64Dev* m, uint32_t dwords);
inline void emit_end(Mach64Dev* m, uint32_t* p) { m->tail = static_cast<uint32_t>(p - m->cmd); }
void emit(Mach64Dev* m, uint32_t reg, uint32_t v);
uint32_t* emit_regs(Mach64Dev* m, uint32_t reg, uint32_t n);
void kick(Mach64Dev* m);
bool poll(Mach64Dev* m);
bool wait_seq(Mach64Dev* m, uint64_t seq);
void wait_fifo(uintptr_t mmio, uint32_t entries);
bool wait_engine_idle(uintptr_t mmio);
void engine_reset(Mach64Dev* m);
void engine_init(Mach64Dev* m);
void hw_wait_idle(FbDev* self);
void hw_flush(FbDev* self);
uint64_t hw_fence(FbDev* self);
bool hw_fence_passed(FbDev* self, uint64_t token);
void hw_stop(FbDev* self);
void hw_status(FbDev* self, gpu::Vec<char>& out);
void vram_bytes(Mach64Dev* m, uint32_t at, uint8_t* data, uint32_t n, bool write);
bool dma_layout(Mach64Dev& m);
bool mmio_stream_init(Mach64Dev& m);
void init_hooks(Mach64Dev& m);

// mach64_display.cc
void clocks_init(Mach64Dev* m);
bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
bool read_edid(Mach64Dev* m);
uint32_t aper_swap_for(uint32_t bpp);
void set_aper_swap(Mach64Dev* m, uint32_t bpp);
bool adopt_boot_mode(Mach64Dev* m);
bool pll_vclk(const Mach64Dev* m, uint32_t khz, uint32_t& post, uint32_t& fb);
bool dsp_regs(const Mach64Dev* m, uint32_t vclk_post, uint32_t vclk_fb, uint32_t bpp, uint32_t& config, uint32_t& on_off);
bool crtc_regs(const modes::ModeTiming& t, uint32_t bpp, uint32_t pitch_px, Display& d);

// mach64_2d.cc
void init_2d(Mach64Dev* m);
void fill(Mach64Dev* m, uint32_t off, uint32_t pitch, uint32_t pix, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color, uint32_t mask);
void copy(Mach64Dev* m, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
          uint32_t w, uint32_t h, uint32_t pix);
bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h);
bool hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg_rgb,
                      uint32_t bg_rgb, const uint8_t* bits, size_t bits_len);
bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes);
bool hw_clear_z16(FbDev* self, uint32_t z_vram_off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z16);
uint32_t screen_pix(const FbDev* b);

// mach64_3d.cc
void init_pipe(FbDev& b);
bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);
bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c);

} // namespace fb::mach64
