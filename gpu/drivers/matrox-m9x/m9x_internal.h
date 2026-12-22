// Matrox M9x (M9120/M9128/M9140/M9148/M9188, PCI 102b:0540): registers, encoders, requester
// Ported from René Rebe's Linux DRM & Mesa M9x drivers (git-m9x).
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

namespace fb::m9x {

// ---------------------------------------------------------------------------
// MMIO registers (from git-m9x/driver/gpu/drm/m9x/m9_reg.h)
// ---------------------------------------------------------------------------
constexpr uint32_t kRegFrontendKick     = 0x0314u;
constexpr uint32_t kRegHmcRequest       = 0x0318u;
constexpr uint32_t kRegFrontendState    = 0x031Cu;
constexpr uint32_t kRegHmcGrant         = 0x03B0u;
constexpr uint32_t kRegCommandBase      = 0x0400u;
constexpr uint32_t kRegCommandEnd       = 0x0404u;
constexpr uint32_t kRegRequesterState   = 0x0448u;
constexpr uint32_t kRegRequesterCtl0    = 0x044Cu;
constexpr uint32_t kRegRequesterCtl1    = 0x0450u;
constexpr uint32_t kRegRequesterCtl2    = 0x0454u;
constexpr uint32_t kReqCtl0Fallback     = 0x00280800u;
constexpr uint32_t kReqCtl1Fallback     = 0x1F3F2707u;
constexpr uint32_t kReqCtl2Fallback     = 0x00070703u;

constexpr uint32_t kRegEngineStatus     = 0x08F0u;
constexpr uint32_t kRegIrqLowRaw        = 0x08E0u;
constexpr uint32_t kRegIrqLowAck        = 0x08E4u;
constexpr uint32_t kRegIrqLowMask       = 0x08E8u;
constexpr uint32_t kRegIrqHighRaw       = 0x08F4u;
constexpr uint32_t kRegIrqHighAck       = 0x08F8u;
constexpr uint32_t kRegIrqHighMask      = 0x08FCu;
constexpr uint32_t kIrqLowVblank0       = 1u << 0;

constexpr uint32_t kRegFence0Addr       = 0x1068u;
constexpr uint32_t kRegFence1Addr       = 0x106Cu;
constexpr uint32_t kRegFence2Addr       = 0x1070u;
constexpr uint32_t kRegContextState     = 0x1088u;
constexpr uint32_t kRegRestoreBase      = 0x1094u;
constexpr uint32_t kRegRestoreLimit     = 0x1098u;
constexpr uint32_t kRegContextBase      = 0x109Cu;

// Pixel synthesisers & clock muxes
constexpr uint32_t kFsOsc               = 0x0E00u;
constexpr uint32_t kFsPixelFirst        = 2u;
constexpr uint32_t kFsRegBase           = 0x0E30u; // FS n at 0x0E30 + n * 4
constexpr uint32_t kFsLoad              = 1u << 31;
constexpr uint32_t kFsInit              = 1u << 21;
constexpr uint32_t kFsLock              = 1u << 24;
constexpr uint32_t kFsRefKhz            = 27000u;
constexpr uint32_t kVcoMinKhz           = 800000u;
constexpr uint32_t kVcoMaxKhz           = 1600000u;
constexpr uint32_t kFsTapMinKhz         = 54000u;
constexpr uint32_t kFsTapMaxKhz         = 108000u;

constexpr uint32_t kClkSel0             = 0x1C00u;
constexpr uint32_t kClkHold             = 1u << 5;
constexpr uint32_t kClkHandoff          = 1u << 0;
constexpr uint32_t kClkSelShift         = 6u;
constexpr uint32_t kClkSelMask          = 0xFu << 6;
constexpr uint32_t kRegSyncArm          = 0x1C08u;
constexpr uint32_t kSyncArmRun          = 1u << 0;
constexpr uint32_t kSyncArmHandoff      = 1u << 1;

// Display Controller 0 (0x1800) & Display Timing 0 (0x1900)
constexpr uint32_t kDc0                 = 0x1800u;
constexpr uint32_t kDcCtrl              = 0x000u;
constexpr uint32_t kDcMisc              = 0x004u;
constexpr uint32_t kDcXstart            = 0x008u;
constexpr uint32_t kDcXend              = 0x00Cu;
constexpr uint32_t kDcYstart            = 0x014u;
constexpr uint32_t kDcYend              = 0x018u;
constexpr uint32_t kDcLutIndex          = 0x038u;
constexpr uint32_t kDcLutRed            = 0x03Cu;
constexpr uint32_t kDcLutGreen          = 0x040u;
constexpr uint32_t kDcLutBlue           = 0x044u;
constexpr uint32_t kDcStart             = 0x048u;
constexpr uint32_t kDcPitch             = 0x058u;
constexpr uint32_t kDcHold              = 0x080u;
constexpr uint32_t kDcHold2             = 0x084u;
constexpr uint32_t kDcEnable            = 1u << 0;
constexpr uint32_t kDcLutLatch          = 1u << 31;
constexpr uint32_t kDcFormatXrgb8888    = 0xCCu;
constexpr uint32_t kDcFormatShift       = 22u;
constexpr uint32_t kDcPitchFmtShift     = 24u;
constexpr uint32_t kDcWatermark0        = 0x1C14u;
constexpr uint32_t kDcWatermarkVal      = 0x00000107u;

// Hardware cursor (route 0, 64x64 ARGB8888, 256-byte row)
constexpr uint32_t kCursor0             = 0x18C0u;
constexpr uint32_t kCursorCtrl          = 0x004u;
constexpr uint32_t kCursorPos           = 0x008u;
constexpr uint32_t kCursorAddr          = 0x00Cu;
constexpr uint32_t kCursorCfg           = 0x010u;
constexpr uint32_t kCursorOff           = 0x00u;
constexpr uint32_t kCursorColor         = 0x05u;
constexpr uint32_t kCursorCfgColor      = 0xCC000000u;
constexpr uint32_t kCursorSize          = 64u;
constexpr uint32_t kCursorBytes         = 256u * 64u; // 16 KiB

// Display Timing 0 (0x1900)
constexpr uint32_t kDct0                = 0x1900u;
constexpr uint32_t kDctCtrl             = 0x000u;
constexpr uint32_t kDctHblank           = 0x008u;
constexpr uint32_t kDctHtotal           = 0x010u;
constexpr uint32_t kDctHsync            = 0x014u;
constexpr uint32_t kDctVblank           = 0x020u;
constexpr uint32_t kDctLine             = 0x024u;
constexpr uint32_t kDctVtotal           = 0x02Cu;
constexpr uint32_t kDctVsync            = 0x030u;
constexpr uint32_t kDctVsyncEnd         = 0x05Cu;
constexpr uint32_t kDctReset            = 0x00030000u;

// VGA handoff, link control, DDC & HMC arbitration
constexpr uint32_t kRegVgaFlag          = 0x1C10u;
constexpr uint32_t kVgaFlagVga          = 1u << 0;
constexpr uint32_t kVgaFlagNative       = 1u << 1;
constexpr uint32_t kVidRstStrobe        = 1u << 24;
constexpr uint32_t kRegDdc              = 0x1C48u;
constexpr uint32_t kRegDvo0             = 0x1C9Cu;
constexpr uint32_t kRegVgaMiscWrite     = 0x1FC2u;
constexpr uint32_t kRegVgaMiscRead      = 0x1FCCu;
constexpr uint32_t kRegVgaMisc          = 0x1FDCu;
constexpr uint32_t kVgaMiscNative       = 0x68u;
constexpr uint32_t kHmcDdcRequest       = 1u << 29;
constexpr uint32_t kHmcDdcGrant         = 1u << 1;

// External DisplayPort transmitter I2C pages & registers (from m9_dp.h / m9_reg.h)
constexpr uint8_t  kDpI2cAddrPage0      = 0x39u; // Main page (0x72 >> 1)
constexpr uint8_t  kDpI2cAddrPage3      = 0x3Du; // Page 3    (0x7A >> 1)
constexpr uint8_t  kDpTxMain            = 0x00u;
constexpr uint8_t  kDpTxGate            = 0x0Au;
constexpr uint8_t  kDpTxGateOn          = 0x00u;
constexpr uint8_t  kDpTxFault           = 0x75u;
constexpr uint8_t  kDpTxStatus          = 0x76u;
constexpr uint8_t  kDpTxEvent           = 0x77u;
constexpr uint32_t kRegPadGate          = 0x1CACu;
constexpr uint32_t kDcXend2             = 0x0010u;
constexpr uint32_t kDcOpaque            = 0x0064u;
constexpr uint32_t kDcOpaqueVal         = 0x80010000u;

constexpr uint32_t kMaxHeads            = 4u;

struct M9xHeadBank {
    uint32_t dc;
    uint32_t dct;
    uint32_t clksel;
    uint32_t fs_reg;
    uint32_t clk_sel;
    uint32_t vblank_bit;
    uint8_t  ddc_scl;
    uint8_t  ddc_sda;
    bool     half_page;
};

constexpr M9xHeadBank kHeadBanks[kMaxHeads] = {
    {0x1800u, 0x1900u, 0x1C00u, kFsRegBase + 2u * 4u, 2u, 1u << 0, 0u, 1u, false},
    {0x1A00u, 0x1B00u, 0x1C04u, kFsRegBase + 3u * 4u, 3u, 1u << 1, 2u, 3u, false},
    {0x1880u, 0x1980u, 0x1C08u, kFsRegBase + 4u * 4u, 4u, 1u << 8, 4u, 5u, true},
    {0x1A80u, 0x1B80u, 0x1C0Cu, kFsRegBase + 1u * 4u, 1u, 1u << 9, 6u, 7u, true},
};
constexpr uint8_t  kDpCapMaxRate        = 0x51u;
constexpr uint8_t  kDpCapMaxLanes       = 0x52u;
constexpr uint8_t  kDpDongle            = 0x5Cu;
constexpr uint8_t  kDpLinkBw            = 0x5Du;
constexpr uint8_t  kDpLaneCount         = 0x5Eu;
constexpr uint8_t  kDpTrain             = 0x5Fu;
constexpr uint8_t  kDpPattern           = 0x60u;
constexpr uint8_t  kDpAuxAddr0          = 0x7Du;
constexpr uint8_t  kDpAuxAddr1          = 0x7Eu;
constexpr uint8_t  kDpAuxCmd            = 0x7Fu;
constexpr uint8_t  kDpAuxLen            = 0x80u;
constexpr uint8_t  kDpAuxWdata          = 0x81u;
constexpr uint8_t  kDpAuxRdata          = 0x82u;
constexpr uint8_t  kDpAuxGo             = 0x83u;
constexpr uint8_t  kDpAuxReply          = 0x84u;
constexpr uint8_t  kDpStatus            = 0x8Du;
constexpr uint8_t  kDpStatusSel         = 0x8Fu;
constexpr uint8_t  kDpArmA              = 0xAAu;
constexpr uint8_t  kDpArmB              = 0xACu;
constexpr uint8_t  kDpRateRbr           = 0x06u; // 1.62 Gbps
constexpr uint8_t  kDpRateHbr           = 0x0Au; // 2.7 Gbps

constexpr uint32_t kKindLinear          = 0x00u;
constexpr uint32_t kKindSmallTile       = 0x01u;
constexpr uint32_t kKindLargeTile       = 0x21u;

// M9x transition framing constants (from m9_hw_encode.h)
constexpr uint32_t kE6Step              = 0x00000003u;
constexpr uint32_t kE6RangeOpen         = 0x42000000u;
constexpr uint32_t kTransitionEnd       = 0x38000000u;
constexpr uint32_t kTransitionPublish   = 0x40004000u;
constexpr uint32_t kTransitionRecord    = 0x0C000000u;
constexpr uint32_t kTransitionOpen      = 0x60600060u;
constexpr uint32_t kTransitionResume    = 0x604FFF9Fu;
constexpr uint32_t kTransitionFirst     = 0x2C000002u;
constexpr uint32_t kTransitionNext      = 0x2C000000u;
constexpr uint32_t kTransitionLength    = 0x49D00000u;
constexpr uint32_t kTransitionStart     = 0x08000000u;
constexpr uint32_t kDrawNumericHdr      = 0x23000001u;
constexpr uint32_t kDrawIndexed16Hdr    = 0x25000001u;
constexpr uint32_t kStencilA9Off        = 0x00000000u;
constexpr uint32_t kStencilAaOff        = 0x00000000u;

// ---------------------------------------------------------------------------
// M9x command packet encoder (from m9_hw_encode.h)
// ---------------------------------------------------------------------------
constexpr uint32_t kHwIdxEnd = 0x45u;
constexpr uint32_t hw_hdr(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return (a & 0xFFu) | ((b & 0xFFu) << 8) | ((c & 0xFFu) << 16) | ((d & 0xFFu) << 24);
}
constexpr uint32_t hw_hdr1(uint32_t a) { return hw_hdr(a, kHwIdxEnd, kHwIdxEnd, kHwIdxEnd); }
constexpr uint32_t hw_hdr2(uint32_t a, uint32_t b) { return hw_hdr(a, b, kHwIdxEnd, kHwIdxEnd); }
constexpr uint32_t hw_hdr3(uint32_t a, uint32_t b, uint32_t c) { return hw_hdr(a, b, c, kHwIdxEnd); }

constexpr uint32_t kFmtA8R8G8B8 = 0x66u;
constexpr uint32_t kFmtRaw32    = 0x78u;
constexpr uint32_t kFmtD24S8    = 0x7Du;

constexpr uint32_t kTagLocal    = 1u;
constexpr uint32_t kTagBus      = 2u;

inline uint32_t hw_surface_desc0(uint32_t fmt, uint32_t res_layout, uint32_t addr_off,
                                 uint32_t layout, uint32_t row_span) {
    return (row_span & 0xFFFFu) | ((layout & 7u) << 16) | ((addr_off & 1u) << 21) |
           ((res_layout & 1u) << 23) | ((fmt & 0x7Fu) << 25);
}

inline uint32_t hw_surface_desc1(uint32_t height, uint32_t layers) {
    return (height & 0xFFFFu) | ((layers & 0xFFFu) << 16);
}

inline uint32_t hw_compare(abi::PipeCompare c) {
    switch (c) {
        case abi::PipeCompare::kNever:        return 0u;
        case abi::PipeCompare::kEqual:        return 1u;
        case abi::PipeCompare::kLess:         return 2u;
        case abi::PipeCompare::kLessEqual:    return 3u;
        case abi::PipeCompare::kGreater:      return 4u;
        case abi::PipeCompare::kGreaterEqual: return 5u;
        case abi::PipeCompare::kNotEqual:     return 6u;
        case abi::PipeCompare::kAlways:       return 7u;
        default:                              return 7u;
    }
}

inline uint32_t hw_depth_a8(bool enable, bool write, uint32_t cmp) {
    return 0x00380380u | (enable ? 1u : 0u) | (write ? 2u : 0u) | ((cmp & 7u) << 2);
}

inline uint32_t hw_depth_ef(bool enable, bool write) {
    return enable ? (write ? 0x0000F000u : 0x00007000u) : 0u;
}

inline uint32_t hw_color_mask(uint32_t mask) {
    const uint32_t nib = ((mask & 1u) ? 4u : 0u) | ((mask & 2u) ? 2u : 0u) |
                         ((mask & 4u) ? 1u : 0u) | ((mask & 8u) ? 8u : 0u);
    return 0xFFFF0000u | (nib * 0x1111u);
}

// ---------------------------------------------------------------------------
// MMIO accessors
// ---------------------------------------------------------------------------
inline void mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

#ifdef M9X_HOST_SIM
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
inline void udelay(uint32_t us) {
    for (uint32_t i = 0; i < us * 20u; ++i) asm volatile("" ::: "memory");
}

// Memory sizing
constexpr uint32_t kCmdRingBytes     = 64u * 1024u;
constexpr uint32_t kFencePageBytes   = 4096u;
constexpr uint32_t kRestoreBytes     = 0x181000u; // 1.5 MiB local restore pool
constexpr uint32_t kFillScratchBytes = 64u * 1024u;
constexpr uint32_t kTransientView    = 0x16800u;  // Per-stream transient view (m9_triangle.c)
constexpr uint32_t kTransientBytes   = 4u * kTransientView; // 4 transient streams
constexpr uint32_t kRecordBytes      = 0x40000u;  // 256 KiB inter-pass FS split record buffer
constexpr uint32_t kSysArenaBytes    = 0x4000u;   // System constants + linked 6c record + prog
constexpr size_t   kMaxCpuVramBytes  = 224ULL << 20; // BAR0 [0, 224M) identity view

struct M9xHead {
    bool         enabled = false;
    bool         dp_present = false;
    bool         dp_trained = false;
    bool         edid_valid = false;
    uint8_t      dp_rate = 0;
    uint8_t      dp_lanes = 0;
    uint32_t     width = 0;
    uint32_t     height = 0;
    uint32_t     pitch = 0;
    uint32_t     vram_off = 0;
    EdidModeInfo edid_info{};
    i2c::BitBang ddc{};
};

struct M9xDev {
    FbDev              base{};
    abi::IoRing*       ring = nullptr;
    uintptr_t          mmio = 0;
    bool               engine_ok = false;
    bool               hung = false;
    bool               state_2d_loaded = false;
    bool               ctx_3d_init = false;
    uint32_t           ddc_head = 0;

    // DMA command buffer & fence page
    uint32_t*          cmd_cpu = nullptr;
    uint32_t           cmd_bus = 0;
    uint32_t           cmd_len = 0;

    volatile uint32_t* fence_cpu = nullptr;
    uint32_t           fence_bus = 0;

    // Reserved VRAM regions (at end of usable VRAM)
    uint32_t           restore_vram = 0;
    uint32_t           cursor_vram = 0;
    uint32_t           fill_src_vram = 0;
    uint32_t           transient_vram = 0;
    uint32_t           record_vram = 0;
    uint32_t           sys_vram = 0;

    uint32_t           token_hw = 0x10u; // steps by 0x10
    uint64_t           token_seq = 0u;
    uint64_t           token_done = 0u;

    uint32_t           cursor_hot_x = 0;
    uint32_t           cursor_hot_y = 0;

    bool               dp_present = false;
    bool               dp_trained = false;
    uint8_t            dp_rate = 0;
    uint8_t            dp_lanes = 0;

    M9xHead            heads[kMaxHeads]{};
    EdidModeInfo       edid_info{};
    i2c::BitBang       ddc{};
};

extern M9xDev g_m9x;

// Command ring helpers (m9x_2d.cc)
bool cmd_begin(M9xDev& d);
bool cmd_put(M9xDev& d, uint32_t word);
bool cmd_submit(M9xDev& d, bool wait);
bool engine_init(M9xDev& d);
bool engine_wait_idle(M9xDev& d);

// Display / KMS / Cursor / Quad-Head / DisplayPort (m9x_display.cc)
void display_init(M9xDev& d);
bool dp_train_head(M9xDev& d, uint32_t head, uint32_t pixel_khz);
bool dp_train(M9xDev& d, uint32_t pixel_khz);
bool hw_set_mode_head(M9xDev& d, uint32_t head, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout_head(M9xDev& d, uint32_t head, uint32_t vram_off, bool vsync);
bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);

// 2D accel & tiled upload/readback (m9x_2d.cc)
bool hw_write_tiled(M9xDev& d, uint32_t dst_vram, uint32_t desc0, uint32_t desc1,
                    uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t src_vram, uint32_t src_bytes);
bool hw_read_tiled(M9xDev& d, uint32_t src_vram, uint32_t desc0, uint32_t desc1,
                   uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t dst_bus, uint32_t dst_bytes);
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

// 3D accel (m9x_3d.cc)
bool ensure_3d_context(M9xDev& d);
bool emit_m9x_raster_state(M9xDev& d, const gpu::pipe::State& st, uint32_t units);
void pipe_caps(FbDev* self, abi::PipeCaps& caps);
bool pipe_clear(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& clear);
bool draw_tris(FbDev* self, const gpu::pipe::State& st, const tnl::Batch& batch);

// Programmable VS & FS shaders (m9x_shader.cc)
gpu::pipe::Shader* pipe_shader_create(FbDev* self, const gpu::shader::Module& ir);
void pipe_shader_destroy(FbDev* self, gpu::pipe::Shader* sh);
bool pipe_draw_supported(FbDev* self, const gpu::pipe::State& st, const gpu::pipe::Draw& draw);
bool pipe_draw(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Draw& draw);

} // namespace fb::m9x
