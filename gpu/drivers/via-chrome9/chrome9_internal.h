// VIA Chrome9 HD (VX900): shared register definitions, engine/display/3D/VS/PS state and prototypes
// Ported from René Rebe's Linux DRM & Mesa Chrome9 drivers (git-chrome9).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "abi/pci.h"
#include "abi/ring.h"
#include "common/ring_client.h"
#include "core/algo_bit.h"
#include "core/pipe.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/via-common/via_ddc.h"

namespace fb::chrome9 {

// ---------------------------------------------------------------------------
// MMIO registers (BAR1)
// ---------------------------------------------------------------------------
constexpr uint32_t kReg2dCommand      = 0x0000u;
constexpr uint32_t kReg2dMode         = 0x0004u;
constexpr uint32_t kReg2dPitch        = 0x0008u;
constexpr uint32_t kReg2dDimension    = 0x000Cu;
constexpr uint32_t kReg2dDstPos       = 0x0010u;
constexpr uint32_t kReg2dDstBase      = 0x0014u;
constexpr uint32_t kReg2dSrcPos       = 0x0018u;
constexpr uint32_t kReg2dSrcBase      = 0x001Cu;
constexpr uint32_t kReg2dFgColor      = 0x0058u;
constexpr uint32_t kReg2dSync         = 0x006Cu;

constexpr uint32_t kRegDisplayStatus  = 0x0200u;
constexpr uint32_t kRegBaseUpdStatus  = 0x0204u;
constexpr uint32_t kRegIga1Base       = 0x0214u;
constexpr uint32_t kRegIga2Base       = 0x0218u;
constexpr uint32_t kDisplayIga1Blank  = 1u << 1;
constexpr uint32_t kBaseUpdIga1Pend   = 1u << 1;
constexpr uint32_t kIga1BaseKeepMask  = 0xE0000000u;
constexpr uint32_t kIga1BaseAddrMask  = 0x1FFFFFFFu;
constexpr uint32_t kIrqGlobalGate     = 1u << 31;
constexpr uint32_t kIrqCrBit          = 1u << 5;
constexpr uint32_t kRegDpStatus       = 0x1280u;
constexpr uint32_t kDpStatusIrqAck    = 0x2A00u;

constexpr uint32_t kCursorSize        = 64u;
constexpr uint32_t kCursorBytes       = kCursorSize * kCursorSize * 4u;
constexpr uint32_t kRegCursorBg       = 0x02E4u;
constexpr uint32_t kRegCursorMode     = 0x02E8u;
constexpr uint32_t kRegCursorKey      = 0x02ECu;
constexpr uint32_t kRegCursorControl  = 0x02F0u;
constexpr uint32_t kRegCursorBase     = 0x02F4u;
constexpr uint32_t kRegCursorPos      = 0x02F8u;
constexpr uint32_t kRegCursorOrigin   = 0x02FCu;
constexpr uint32_t kRegCursorMask     = 0x120Cu;
constexpr uint32_t kCursorVisible     = 0x36000005u;

constexpr uint32_t kRegEngineStatus   = 0x0400u;
constexpr uint32_t kRegFifoEmpty      = 0x0404u;
constexpr uint32_t kRegFifoFull       = 0x0408u;
constexpr uint32_t kRegEngineError    = 0x040Cu;
constexpr uint32_t kRegFifoStatus     = 0x0410u;
constexpr uint32_t kRegCrTransset     = 0x041Cu;
constexpr uint32_t kRegCrTranspace    = 0x0420u;
constexpr uint32_t kRegFeTransset     = 0x043Cu;
constexpr uint32_t kRegFeTranspace    = 0x0440u;
constexpr uint32_t kRegCrStatus       = 0x0444u;
constexpr uint32_t kRegCurrentFence   = 0x0494u;

constexpr uint32_t kEngineWaitMask    = 0x00101FF3u;
constexpr uint32_t kEngineWorkMask    = 0x00101FE3u;

// MMIO VGA aliases (BAR1 + 0x8000 + legacy VGA port)
constexpr uint32_t kRegVgaAttIw       = 0x83C0u;
constexpr uint32_t kRegVgaAttR        = 0x83C1u;
constexpr uint32_t kRegVgaMisW        = 0x83C2u;
constexpr uint32_t kRegVgaSeqI        = 0x83C4u;
constexpr uint32_t kRegVgaSeqD        = 0x83C5u;
constexpr uint32_t kRegVgaPelMsk      = 0x83C6u;
constexpr uint32_t kRegVgaPelIr       = 0x83C7u;
constexpr uint32_t kRegVgaPelIw       = 0x83C8u;
constexpr uint32_t kRegVgaPelD        = 0x83C9u;
constexpr uint32_t kRegVgaMisR        = 0x83CCu;
constexpr uint32_t kRegVgaGfxI        = 0x83CEu;
constexpr uint32_t kRegVgaGfxD        = 0x83CFu;
constexpr uint32_t kRegVgaCrtI        = 0x83D4u;
constexpr uint32_t kRegVgaCrtD        = 0x83D5u;
constexpr uint32_t kRegVgaIs1Rc       = 0x83DAu;

// Integrated HDMI transmitter & hardware DDC master (BAR1)
constexpr uint32_t kRegDdcEnable      = 0xC000u;
constexpr uint32_t kRegDdcData        = 0xC0B4u;
constexpr uint32_t kRegDdcCmd         = 0xC0B8u;
constexpr uint32_t kRegDdcCfg         = 0xC0C4u;
constexpr uint32_t kRegHdmiControl    = 0xC280u;
constexpr uint32_t kRegHdmiPhyCfg     = 0xC618u;
constexpr uint32_t kRegHdmiPllAux     = 0xC640u;
constexpr uint32_t kRegHdmiClock      = 0xC740u;
constexpr uint32_t kRegHdmiPattern    = 0xC744u;
constexpr uint32_t kRegHdmiBias       = 0xC748u;
constexpr uint32_t kRegHdmiOutput     = 0xC74Cu;

// Command ring & PCIe GART constants
constexpr uint32_t kPageBytes         = 4096u;
constexpr uint32_t kGartSize          = 65536u;
constexpr uint32_t kGartEntries       = kGartSize / 4u;
constexpr uint32_t kRingPages         = 62u; // 248 KiB ring + 4 KiB scratch + 4 KiB fence = 256 KiB DMA
constexpr uint32_t kRingBytes         = kRingPages * kPageBytes;
constexpr uint32_t kDmaPoolBytes      = (kRingPages + 2u) * kPageBytes;
constexpr uint32_t kCrReadAhead       = 0x220u;
constexpr uint32_t kPrimePause        = 0x70u;
constexpr uint32_t kPrimeStop         = 0xF0u;
constexpr uint32_t kWrapAppend        = 0x380u;
constexpr uint32_t kFe33SystemWrite   = 0xFE330004u;
constexpr uint32_t kFe33Irq           = 0x00000022u;
constexpr uint32_t kFe33Wait3d        = 0x00200000u;
constexpr uint32_t kFe33SlotBytes     = 16u;
constexpr uint32_t kFe33Slots         = kPageBytes / kFe33SlotBytes;
constexpr uint32_t kStagingDwords     = 16384u; // 64 KiB CPU staging buffer

// ---------------------------------------------------------------------------
// Fragment shader (PS) ISA structures (ported from chrome9_fragment.h)
// ---------------------------------------------------------------------------
constexpr uint32_t kPsMaxAlu          = 96u;
constexpr uint32_t kPsMaxTau          = 32u;
constexpr uint32_t kPsMaxConsts       = 32u;
constexpr uint32_t kPsMaxVaryings     = 8u;
constexpr uint32_t kPsMaxTextures     = 4u;
constexpr uint32_t kPsMaxPhysTemps    = 12u;
constexpr uint32_t kMaxMrtTargets     = 4u;

enum class PsOp : uint8_t {
    kMov = 1, kMul, kAdd, kSub, kMad, kMin, kMax, kDp3, kDp4,
    kExp2, kLog2, kRcp, kRsq, kAbs, kFrc, kCmp, kTex, kKill,
};

enum class PsFile : uint8_t {
    kTemp = 0, kVarying = 1, kConstant = 2, kPosition = 3, kPrimary = 4,
};

enum class PsDstFile : uint8_t {
    kTemp = 0, kColor = 1, kDepth = 2,
};

struct PsSrc {
    PsFile  file = PsFile::kTemp;
    uint8_t index = 0;
    uint8_t swizzle[4] = {0, 1, 2, 3}; // 0..3=XYZW, 4=ONE, 5=ZERO
    bool    neg = false;
};

struct PsDst {
    PsDstFile file = PsDstFile::kTemp;
    uint8_t   index = 0;
    uint8_t   writemask = 0xFu;
    bool      sat = false;
};

struct PsInst {
    PsOp    op = PsOp::kMov;
    uint8_t sampler = 0;
    uint8_t flags = 0; // bit0 = TEXLDB (bias), bit1 = TEXLDP (project)
    PsDst   dst{};
    PsSrc   src[3]{};
};

struct PsProgram {
    uint32_t alu_count = 0;
    uint32_t tau_count = 0;
    uint32_t constant_count = 0;
    uint32_t texture_count = 0;
    uint32_t varying_count = 0;
    uint32_t active_texture_count = 0;
    uint8_t  tau_coordinate_mask = 0;
    uint8_t  color_outputs = 1;
    bool     primary_used = false;
    bool     position_used = false;
    uint8_t  position_id = 15;
    bool     depth_output = false;
    uint8_t  varying_logical[kPsMaxVaryings]{};
    uint8_t  varying_width[kPsMaxVaryings]{};
    uint8_t  varying_alu_width[kPsMaxVaryings]{};
    uint32_t controls[12]{};
    uint32_t alu[kPsMaxAlu][4]{};
    uint32_t tau[kPsMaxTau]{};
    uint32_t constants[kPsMaxConsts * 4u]{};
};

// ---------------------------------------------------------------------------
// Vertex shader (VS) ISA structures (ported from chrome9_vertex.h)
// ---------------------------------------------------------------------------
constexpr uint32_t kVsMaxInsns        = 224u;
constexpr uint32_t kVsMaxRecords      = 256u;
constexpr uint32_t kVsMaxConsts       = 128u;
constexpr uint32_t kVsMaxInputs       = 16u;
constexpr uint32_t kVsMaxPhysTemps    = 16u;
constexpr uint32_t kVsMaxClipPlanes   = 6u;

enum class VsOp : uint8_t {
    kMov = 1, kAdd, kSub, kMul, kMad, kDp3, kDp4, kDph,
    kMin, kMax, kAbs, kSge, kSlt, kSgn, kFrc, kFlr,
    kRcp, kRsq, kExp2, kLog2, kArl,
    kRep, kEndRep, kIf, kElse, kEndIf,
};

enum class VsFile : uint8_t {
    kTemp = 0, kInput = 1, kConstant = 2, kInt = 3, kBool = 4,
};

enum class VsDstFile : uint8_t {
    kTemp = 0, kPosition = 1, kPrimary = 2, kBackPrimary = 3,
    kVarying = 4, kClipDist = 5, kPointSize = 6, kAddress = 7,
};

struct VsSrc {
    VsFile  file = VsFile::kTemp;
    uint8_t index = 0;
    uint8_t swizzle[4] = {0, 1, 2, 3}; // 0..3=XYZW, 4=ONE, 5=ZERO
    bool    neg = false;
    uint8_t relative = 0; // 0=none, 1..4=a0.x..a0.w
};

struct VsDst {
    VsDstFile file = VsDstFile::kTemp;
    uint8_t   index = 0;
    uint8_t   writemask = 0xFu;
    bool      sat = false;
};

struct VsInst {
    VsOp  op = VsOp::kMov;
    VsDst dst{};
    VsSrc src[3]{};
};

struct VsProgram {
    uint32_t record_count = 0;
    uint32_t active_count = 0;
    uint32_t physical_temps = 0;
    uint32_t input_count = 0;
    uint32_t constant_count = 0;
    uint32_t clip_mask = 0;
    bool     writes_point_size = false;
    bool     writes_primary = false;
    bool     flow = false;
    uint32_t a60 = 0;
    uint32_t a61 = 0;
    uint32_t a62 = 0;
    uint32_t records[kVsMaxRecords][4]{};
    uint32_t constants[kVsMaxConsts * 4u]{};
};

// Compiled shader handle stored by pipe_shader_create (VS or FS)
struct Chrome9Shader {
    gpu::shader::Stage stage = gpu::shader::Stage::kFragment;
    bool      valid = false;
    PsProgram ps{};
    VsProgram vs{};
    uint32_t  const_cb0_map[kVsMaxConsts]{}; // const index -> cb[0] vec4 index (0xFF = literal)
    uint32_t  literal_count = 0;
    uint32_t  cb0_const_count = 0;
    uint32_t  tex_mask = 0;
    uint8_t   vs_in_loc[kVsMaxInputs]{}; // VS input register -> pipe vertex attrib location
    uint32_t  vs_in_count = 0;
};

// Hardware occlusion query object (PPC type 0x17 HZOcclusionCNT)
constexpr uint32_t kMaxQueries = 16u;
struct Chrome9Query {
    bool     in_use = false;
    bool     active = false;
    bool     ended = false;
    uint32_t slot = 0;
    uint64_t accum = 0;
    uint64_t fence = 0;
};

// ---------------------------------------------------------------------------
// Mode timing descriptor (shared by display & host tests)
// ---------------------------------------------------------------------------
struct ModeTiming {
    uint32_t clock_khz = 0;
    uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
    uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
    bool     phsync = false, nhsync = false, pvsync = false, nvsync = false;
};

// ---------------------------------------------------------------------------
// Device state
// ---------------------------------------------------------------------------
struct Chrome9Dev {
    FbDev         base{};
    abi::IoRing*  ring = nullptr;
    uintptr_t     mmio = 0;       // BAR1 MMIO
    uintptr_t     vram = 0;       // BAR2 local VRAM (SL)
    size_t        vram_size = 0;
    uint8_t       revision = 0;
    uint8_t       irq_line = 0;
    bool          irq_claimed = false;

    // Reserved top-of-VRAM (SL byte offsets)
    uint32_t      gart_vram = 0;
    uint32_t      cursor_vram[2]{};
    uint32_t      scratch_vram = 0;
    uint32_t      query_vram = 0;        // 4 KiB occlusion snapshot page (SL)
    uint32_t      depth_only_rt_vram = 0; // 64 KiB scratch RT for depth-only draws

    // Contiguous DMA pool (ring + scratch page + FE33 fence page)
    uint32_t*     ring_cpu = nullptr;
    uint32_t      ring_pa = 0;
    uint32_t      scratch_pa = 0;
    volatile uint32_t* fence_cpu = nullptr;
    uint32_t      fence_pa = 0;

    // Ring & fence state
    bool          ring_ready = false;
    uint32_t      active_pause = 0;
    uint32_t      active_stop = 0;
    uint32_t      append = 0;
    uint32_t      fence_seq = 0;
    uint32_t      fence_completed = 0;
    uint32_t      staging[kStagingDwords]{};

    // Display & cursor state
    bool          hdmi_present = false;
    bool          hdmi_enabled = false;
    bool          iga1_enabled = false;
    bool          cursor_visible = false;
    uint32_t      cursor_active = 0;
    int32_t       cursor_x = 0, cursor_y = 0;
    int32_t       cursor_hot_x = 0, cursor_hot_y = 0;
    uint32_t      cursor_w = 0, cursor_h = 0;
    uint32_t      scanout_off = 0;
    EdidModeInfo  edid{};
    via::DdcPort  ddc_port{};  // SR31 lines of ddc_i2c
    i2c::BitBang  ddc_i2c{};

    // Occlusion query & Fast-Z state
    Chrome9Query  queries[kMaxQueries]{};
    Chrome9Query* active_query = nullptr;
    bool          fast_z_armed = false;
    uint32_t      fast_z_index = 0;

    bool          sim_mode = false;
};

extern Chrome9Dev g_chrome9;

inline Chrome9Dev* dev_of(FbDev* self) {
    return reinterpret_cast<Chrome9Dev*>(reinterpret_cast<uint8_t*>(self) - __builtin_offsetof(Chrome9Dev, base));
}

// ---------------------------------------------------------------------------
// MMIO & VGA register helpers
// ---------------------------------------------------------------------------
inline uint32_t r32(uintptr_t base, uint32_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(base + off));
}
inline void w32(uintptr_t base, uint32_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_le32(v);
}
inline void rmw32(uintptr_t base, uint32_t off, uint32_t mask, uint32_t val) {
    w32(base, off, (r32(base, off) & ~mask) | (val & mask));
}
inline uint8_t r8(uintptr_t base, uint32_t off) {
    return *reinterpret_cast<const volatile uint8_t*>(base + off);
}
inline void w8(uintptr_t base, uint32_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(base + off) = v;
}

inline uint8_t seq_r(uintptr_t mmio, uint8_t idx) {
    w8(mmio, kRegVgaSeqI, idx);
    return r8(mmio, kRegVgaSeqD);
}
inline void seq_w(uintptr_t mmio, uint8_t idx, uint8_t val) {
    w8(mmio, kRegVgaSeqI, idx);
    w8(mmio, kRegVgaSeqD, val);
}
inline void seq_mask(uintptr_t mmio, uint8_t idx, uint8_t mask, uint8_t val) {
    seq_w(mmio, idx, static_cast<uint8_t>((seq_r(mmio, idx) & ~mask) | (val & mask)));
}

inline uint8_t crt_r(uintptr_t mmio, uint8_t idx) {
    w8(mmio, kRegVgaCrtI, idx);
    return r8(mmio, kRegVgaCrtD);
}
inline void crt_w(uintptr_t mmio, uint8_t idx, uint8_t val) {
    w8(mmio, kRegVgaCrtI, idx);
    w8(mmio, kRegVgaCrtD, val);
}
inline void crt_mask(uintptr_t mmio, uint8_t idx, uint8_t mask, uint8_t val) {
    crt_w(mmio, idx, static_cast<uint8_t>((crt_r(mmio, idx) & ~mask) | (val & mask)));
}

inline void gfx_w(uintptr_t mmio, uint8_t idx, uint8_t val) {
    w8(mmio, kRegVgaGfxI, idx);
    w8(mmio, kRegVgaGfxD, val);
}
inline void attr_w(uintptr_t mmio, uint8_t idx, uint8_t val) {
    (void)r8(mmio, kRegVgaIs1Rc);
    w8(mmio, kRegVgaAttIw, idx);
    w8(mmio, kRegVgaAttIw, val);
}
inline void attr_enable(uintptr_t mmio) {
    (void)r8(mmio, kRegVgaIs1Rc);
    w8(mmio, kRegVgaAttIw, 0x20u);
}

inline void io_barrier() {
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("sfence" ::: "memory");
#else
    __sync_synchronize();
#endif
}

// ---------------------------------------------------------------------------
// Submodule entry points
// ---------------------------------------------------------------------------

// chrome9_display.cc
void display_init(Chrome9Dev& d);
bool mode_valid(const ModeTiming& m, uint32_t pitch);
bool hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t bpp);
bool hw_set_scanout(FbDev* self, uint32_t off, bool wait_vsync);
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);

// chrome9_2d.cc
bool engine_init(Chrome9Dev& d);
void engine_reset_2d(Chrome9Dev& d);
void emit_h0(uint32_t*& p, const uint32_t* pairs, uint32_t count);
void emit_h2(uint32_t*& p, uint32_t transspace, uint32_t transset, uint32_t paratype,
             const uint32_t* payload, uint32_t count);
void emit_h3(uint32_t*& p, uint32_t paratype, const uint32_t* payload, uint32_t count);
bool emit_fe33(Chrome9Dev& d, uint32_t*& p, uint32_t& out_id);
void emit_occlusion_reset(uint32_t*& p);
void emit_occlusion_snapshot(uint32_t*& p, uint32_t sl_addr);
bool submit_segment(Chrome9Dev& d, uint32_t* end_ptr, bool wait);
bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                  uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes);
bool hw_vram_clear(FbDev* self, uint64_t off, uint64_t bytes);
void hw_flush(FbDev* self);
void hw_wait_idle(FbDev* self);
uint64_t hw_fence(FbDev* self);
bool hw_fence_passed(FbDev* self, uint64_t seq);

// chrome9_shader.cc
bool ps_compile(const PsInst* insns, uint32_t count, const uint32_t* consts, uint32_t const_count,
                uint32_t tex_count, uint32_t varying_count, PsProgram& out);
bool ps_build_fixed(uint32_t tex_units, const gpu::pipe::FixedUnit* u0, const gpu::pipe::FixedUnit* u1,
                    PsProgram& out);
bool vs_compile(const VsInst* insns, uint32_t count, const uint32_t* consts, uint32_t const_count,
                uint32_t input_count, uint32_t clip_mask, bool point_size, VsProgram& out);
gpu::pipe::Shader* pipe_shader_create(FbDev* self, const gpu::shader::Module& ir);
void pipe_shader_destroy(FbDev* self, gpu::pipe::Shader* sh);

// chrome9_3d.cc
void pipe_caps(FbDev* self, abi::PipeCaps& caps);
bool pipe_clear(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& clear);
bool pipe_draw_supported(FbDev* self, const gpu::pipe::State& st, const gpu::pipe::Draw& draw);
bool pipe_draw(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Draw& draw);
bool draw_tris(FbDev* self, const gpu::pipe::State& st, const tnl::Batch& batch);
gpu::pipe::Query* pipe_query_create(FbDev* self, abi::PipeQueryType type, uint32_t stream);
void pipe_query_destroy(FbDev* self, gpu::pipe::Query* q);
bool pipe_query_begin(FbDev* self, gpu::pipe::Query* q);
bool pipe_query_end(FbDev* self, gpu::pipe::Query* q);
QueryState pipe_query_result(FbDev* self, gpu::pipe::Query* q, bool wait, uint64_t& value);

} // namespace fb::chrome9
