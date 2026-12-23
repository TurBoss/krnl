// Intel Gen4 / Gen4.5 (G965/GM965/G35 GMA X3000 & G45/GM45/G41 GMA X4500) GPU driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/drm.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/fb_drv.h"

// Native Intel Gen4 (946GZ/G35/Q965/G965/GM965/GME965 - GMA X3000/X3100/X3500)
// and Gen4.5 (GM45/Q45/G45/G41/B43 - GMA X4500/X4500HD/4500MHD) driver:
// - KMS Modesetting (Pipe A / DPLL A / ADPA CRT / Plane A)
// - Primary Ring Buffer (PRB0), Hardware Status Page (HWS), and IRQ Fence
// - 2D Blitter (XY_COLOR_BLT, XY_SRC_COPY_BLT, XY_MONO_SRC_COPY_IMMEDIATE_BLT)
// - 64x64 ARGB8888 Hardware Cursor
//
// BAR0 = 512 KiB MMIO register aperture (0x00000..0x7FFFF).
// BAR2 = linear GMADR graphics aperture (mapped write-combining, driver uses up to 32 MiB).


#pragma once

namespace fb::i965 {


// --- Chipset Family ---
enum class I965Gen : uint8_t {
    kGen4  = 0, // Broadwater / Crestline (946GZ, G35, Q965, G965, GM965, GME965)
    kGen45 = 1, // Cantiga / Eaglelake (GM45, Q45, G45, G41, B43)
};

// --- MMIO Register Offsets (BAR0) ---
constexpr uintptr_t kRegPgetblCtl  = 0x02020;
constexpr uintptr_t kRegPrb0Tail   = 0x02030;
constexpr uintptr_t kRegPrb0Head   = 0x02034;
constexpr uintptr_t kRegPrb0Start  = 0x02038;
constexpr uintptr_t kRegPrb0Ctl    = 0x0203C;
constexpr uintptr_t kRegHwsPga     = 0x02080;
constexpr uintptr_t kRegHwstam     = 0x02098;
constexpr uintptr_t kRegMiMode     = 0x0209C;
constexpr uintptr_t kRegIer        = 0x020A0;
constexpr uintptr_t kRegIir        = 0x020A4;
constexpr uintptr_t kRegImr        = 0x020A8;

// GPIO DDC I2C Bit-Bang Registers
constexpr uintptr_t kRegGpioA      = 0x05010; // CRT / VGA DDC
constexpr uintptr_t kRegGpioB      = 0x05014; // LVDS / DVI DDC

// Display PLL & Pipe A / CRT / LVDS / SDVO / Plane A / Cursor A
constexpr uintptr_t kRegDpllA      = 0x06014;
constexpr uintptr_t kRegDpllAMd    = 0x0601C;
constexpr uintptr_t kRegFpa0       = 0x06040;
constexpr uintptr_t kRegFpa1       = 0x06044;
constexpr uintptr_t kRegPaletteA   = 0x0A000;

constexpr uintptr_t kRegHTotalA    = 0x60000;
constexpr uintptr_t kRegHBlankA    = 0x60004;
constexpr uintptr_t kRegHSyncA     = 0x60008;
constexpr uintptr_t kRegVTotalA    = 0x6000C;
constexpr uintptr_t kRegVBlankA    = 0x60010;
constexpr uintptr_t kRegVSyncA     = 0x60014;
constexpr uintptr_t kRegPipeASrc   = 0x6001C;
constexpr uintptr_t kRegAdpa       = 0x61100;
constexpr uintptr_t kRegSdvob      = 0x61140;
constexpr uintptr_t kRegSdvoc      = 0x61160;
constexpr uintptr_t kRegLvds       = 0x61180;
constexpr uintptr_t kRegPpStatus   = 0x61200;
constexpr uintptr_t kRegPpControl  = 0x61204;

constexpr uintptr_t kRegPipeAConf  = 0x70008;
constexpr uintptr_t kRegPipeAStat  = 0x70024;
constexpr uintptr_t kRegCurACntr   = 0x70080;
constexpr uintptr_t kRegCurABase   = 0x70084;
constexpr uintptr_t kRegCurAPos    = 0x70088;
constexpr uintptr_t kRegDspACntr   = 0x70180;
constexpr uintptr_t kRegDspALinOff = 0x70184;
constexpr uintptr_t kRegDspAStride = 0x70188;
constexpr uintptr_t kRegDspASurf   = 0x7019C;
constexpr uintptr_t kRegDspATileOf = 0x701A4;
constexpr uintptr_t kRegVgaCntrl   = 0x71400;

// --- Bitfields ---
constexpr uint32_t kPgetblEnabled      = 1u << 0;
constexpr uint32_t kGttPteValid        = 1u << 0;
constexpr uintptr_t kGttMmioOffGen4    = 0x80000u;  // Gen4 GTTMMADR GTT offset (512 KiB)
constexpr uintptr_t kGttMmioOffGen45   = 0x200000u; // Gen4.5 GTTMMADR GTT offset (2 MiB)

constexpr uint32_t kGpioClkDirMask     = 1u << 0;
constexpr uint32_t kGpioClkDirOut      = 1u << 1;
constexpr uint32_t kGpioClkValMask     = 1u << 2;
constexpr uint32_t kGpioDataDirMask    = 1u << 8;
constexpr uint32_t kGpioDataDirOut     = 1u << 9;
constexpr uint32_t kGpioDataValMask    = 1u << 10;
constexpr uint32_t kGpioClkValIn       = 1u << 4;
constexpr uint32_t kGpioDataValIn      = 1u << 12;

constexpr uint32_t kPrb0CtlValid       = 1u << 0;
constexpr uint32_t kMiModeStopRing     = 1u << 8;
constexpr uint32_t kMiModeIdle         = 1u << 9;
constexpr uint32_t kMiModeMaskStopRing = 1u << 24;
constexpr uint32_t kIrqUserInterrupt   = 1u << 1;

constexpr uint32_t kVgaDispDisable     = 1u << 31;
constexpr uint32_t kDpllVcoEnable      = 1u << 31;
constexpr uint32_t kDpllVgaModeDis     = 1u << 28;
constexpr uint32_t kDpllModeDacSerial  = 1u << 26;
constexpr uint32_t kDpllModeLvds       = 2u << 26;
constexpr uint32_t kAdpaDacEnable      = 1u << 31;
constexpr uint32_t kAdpaVsyncHigh      = 1u << 4;
constexpr uint32_t kAdpaHsyncHigh      = 1u << 3;
constexpr uint32_t kSdvoEnable         = 1u << 31;
constexpr uint32_t kSdvoPipeSelMask    = 1u << 30;
constexpr uint32_t kSdvoVsyncHigh      = 1u << 4;
constexpr uint32_t kSdvoHsyncHigh      = 1u << 3;
constexpr uint32_t kSdvoDetected       = 1u << 2;
constexpr uint32_t kLvdsPortEn         = 1u << 31;
constexpr uint32_t kLvdsPipeSelMask    = 1u << 30;
constexpr uint32_t kPpStatusOn         = 1u << 31;
constexpr uint32_t kPpControlPowerOn   = 1u << 0;
constexpr uint32_t kPpControlUnlock    = 0xABCD0000u;
constexpr uint32_t kPipeConfEnable     = 1u << 31;
constexpr uint32_t kPipeStatVblank     = 1u << 1;
constexpr uint32_t kDspPlaneEnable     = 1u << 31;
constexpr uint32_t kDspPlaneBgrx888    = 6u << 26;
constexpr uint32_t kCurModeArgb64x64   = 0x27u;

// --- DMA Allocation Layout (64 KiB contiguous <4 GiB) ---
constexpr uint32_t kDmaTotalBytes = 65536u;
constexpr uint32_t kRingBytes     = 32768u; // 8192 dwords in GTT aperture
constexpr uint32_t kRingDwords    = kRingBytes >> 2;
constexpr uint32_t kRingMask      = kRingBytes - 1u;
constexpr uint32_t kHwsOffset     = 32768u; // [0x8000..0x8FFF] 4 KiB Hardware Status Page
constexpr uint32_t kHwsFenceIdx   = 0x20u;  // Dword index in HWS for MI_STORE_DATA_INDEX
constexpr uint32_t kCursorDmaOff  = 40960u; // [0xA000..0xDFFF] 16 KiB 64x64 ARGB8888 cursor

// --- GMADR Reserved Tail Layout (top 512 KiB of 32 MiB aperture) ---
// [31.5 MiB + 0x00000 .. +0x40000): 256 KiB unused
// [32.0 MiB - 0x0C000 .. -0x04000): 32 KiB PRB0 Primary Ring Buffer (GTT)
// [32.0 MiB - 0x04000 .. -0x00000): 16 KiB HW Cursor (GTT, used on Gen4.5 / G4X)
constexpr uint32_t kTailReserveBytes = 512u * 1024u;
constexpr uint32_t kRingOffRel       = kTailReserveBytes - kRingBytes - 16384u;
constexpr uint32_t kCursorOffRel     = kTailReserveBytes - 16384u;

// --- MI Command Opcodes ---
constexpr uint32_t kMiNoop           = 0x00000000u;
constexpr uint32_t kMiUserInterrupt  = 0x02u << 23;
constexpr uint32_t kMiFlush          = (0x04u << 23) | (1u << 1);
constexpr uint32_t kMiStoreDataIndex = (0x21u << 23) | 1u;

// --- 2D Blitter Command Opcodes ---
constexpr uint32_t kXyColorBlt       = (0x2u << 29) | (0x50u << 22);
constexpr uint32_t kXySrcCopyBlt     = (0x2u << 29) | (0x53u << 22);
constexpr uint32_t kXyMonoSrcCopyImm = (0x2u << 29) | (0x71u << 22);
constexpr uint32_t kBltWriteRgb      = 1u << 20;
constexpr uint32_t kBltWriteAlpha    = 1u << 21;
constexpr uint32_t kBltDepth32       = 0x3u << 24;

constexpr uint32_t kCmdPipeControl = 0x7A000002u; // 4 dwords

struct I965Dev {
    FbDev base;
    uintptr_t mmio = 0;
    abi::IoRing* ring = nullptr;
    I965Gen gen = I965Gen::kGen4;
    uint16_t device_id = 0;
    uint32_t irq = 0;
    bool irq_claimed = false;

    // DMA allocation (HWS + physical cursor for Gen4)
    uintptr_t dma_va = 0;
    uint32_t dma_pa = 0;

    // GMADR reserved regions
    uintptr_t ring_va = 0;
    uint32_t ring_gtt_off = 0;
    uint32_t cursor_gtt_off = 0;

    // Ring state
    uint32_t ring_tail = 0;
    uint32_t fence_seq = 0;
    uint32_t ring_reset_count = 0;
    bool ring_ready = false;

    // Cursor & detected output state
    int32_t cur_x = 0;
    int32_t cur_y = 0;
    uint32_t cur_hot_x = 0;
    uint32_t cur_hot_y = 0;
    bool cur_visible = false;
    bool lvds_active = false;
    bool sdvob_active = false;
    bool sdvoc_active = false;

    // GTT inspection & mapping state
    bool gtt_enabled = false;
    uintptr_t gtt_va = 0;
    uint32_t gtt_max_entries = 0;
    uint32_t gtt_valid_pages = 0;
};

// --- Intel GPIO I2C DDC Bit-Bang Adapter (GPIOA / GPIOB) ---
struct I965GpioI2cCtx {
    const I965Dev* dev;
    uintptr_t reg;
};

extern I965Dev g_i965;
extern const i2c::BitBangOps kI965GpioI2cOps;

void i965_gpio_set_lines(void* ctx, bool sda_hi, bool scl_hi);
bool i965_gpio_get_sda(void* ctx);
bool i965_gpio_get_scl(void* ctx);
bool i965_probe_edid_gpio(const I965Dev* d, uintptr_t gpio_reg, EdidModeInfo* out);
[[maybe_unused]] bool i965_gtt_map_page(I965Dev* d, uint32_t page_idx, uint64_t phys_addr, bool valid);
uint32_t i965_gtt_count_valid_pages(const I965Dev* d, uint32_t max_pages);
bool i965_ring_init(I965Dev* d);
void i965_ring_reset(I965Dev* d);
bool i965_ring_wait_space(I965Dev* d, uint32_t dwords);
void i965_wait_idle(FbDev* self);
bool i965_calc_dpll(I965Gen gen, uint32_t target_khz, bool lvds, uint32_t* out_fp, uint32_t* out_dpll);
bool i965_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp);
bool i965_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool i965_hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool i965_hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
bool i965_hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool i965_hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                     uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
bool i965_hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           uint32_t fg_rgb, uint32_t bg_rgb,
                           const uint8_t* bits, size_t bits_len);
const char* i965_chip_name(uint16_t dev_id, I965Gen* out_gen);


// --- MMIO Helpers ---
inline uint32_t r32(const I965Dev* d, uintptr_t reg) {
    return mmio_r32(d->mmio, reg);
}

inline void w32(const I965Dev* d, uintptr_t reg, uint32_t val) {
    mmio_w32(d->mmio, reg, val);
}

inline void mmio_flush(const I965Dev* d) {
    (void)r32(d, kRegPrb0Head);
}

inline void i965_ring_emit(I965Dev* d, uint32_t dw) {
    auto* ring_mem = reinterpret_cast<volatile uint32_t*>(d->ring_va);
    ring_mem[(d->ring_tail >> 2) & (kRingDwords - 1u)] = dw;
    d->ring_tail = (d->ring_tail + 4u) & kRingMask;
}

inline void i965_ring_commit(I965Dev* d) {
    if ((d->ring_tail & 4u) != 0u) i965_ring_emit(d, kMiNoop);
    asm volatile("" ::: "memory");
    w32(d, kRegPrb0Tail, d->ring_tail);
}

} // namespace fb::i965
