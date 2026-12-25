// PowerVR SGX535 / SGX540 3D Frame Builder (Parameter Heap, Rastgeom, USSE Slots, Draw Records, Register Streams)
// Ported 1:1 from xpsb_heap.c, xpsb_frame.c, and sgx_context.c of the open-source SGX driver.
// Completely bus-, display-, and OS-agnostic (freestanding C++20).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/pvr-sgx/hw.h"
#include "drivers/pvr-sgx/state.h"
#include "drivers/pvr-sgx/usse.h"
#include <stddef.h>
#include <stdint.h>

namespace pvr::sgx {

constexpr uint32_t kHeapBytes          = 512u * 1024u;        // 512 KiB at Layout::heap
constexpr uint32_t kUsseBytes          = 256u * 1024u;        // 256 KiB at Layout::usse
constexpr uint32_t kRastgeomBytes      = 16u * 1024u;         // 16 KiB at Layout::rastgeom
constexpr uint32_t kVtxBytes           = 4u * 1024u * 1024u;  // 4 MiB at Layout::vtx

constexpr uint32_t kVtxDataOff         = 0x45800u;
constexpr uint32_t kVtxIdxOff          = 0x300000u;
constexpr uint32_t kVtxMaxIdx          = (kVtxBytes - kVtxIdxOff) / sizeof(uint16_t);

constexpr uint32_t kHeapDrawBaseOff    = 0x48000u;            // Per-draw 1 KiB slots
constexpr uint32_t kHeapDrawSlotBytes  = 0x400u;
constexpr uint32_t kMaxFrameDraws      = 192u;                // 192 * 1 KiB = 192 KiB (< 512 KiB)

constexpr uint32_t kHeapCopyOff        = 0x10000u;            // A copy's pixel event and load-back programs
constexpr uint32_t kHeapCopyBytes      = 0x180u;
constexpr uint32_t kHeapSecKickOff     = 0x20000u;            // Secondary program that only starts a USE task
constexpr uint32_t kRastgeomCopyOff    = 0x800u;              // A copy's background object
constexpr uint32_t kRastgeomRecBytes   = 0x50u;
constexpr uint32_t kUsseNopOff         = 0x01C0u;             // nop.end started by secondary programs

constexpr uint32_t kUsseStateCopyOff   = 0x2060u;
constexpr uint32_t kUsseStateCopySlot  = 0x20u;
constexpr uint32_t kUsseStateCopyMax   = 24u;
constexpr uint32_t kUsseVtxCopyOff     = 0x2400u;
constexpr uint32_t kUsseVtxCopySlot    = 0x20u;
constexpr uint32_t kUsseVtxCopyMax     = 48u;
constexpr uint32_t kUsseFragPoolOff    = 0x3000u;
constexpr uint32_t kUsseFragPoolEnd    = 0x20000u;            // 116 KiB persistent fragment shader cache
constexpr uint32_t kUsseVtxPoolOff     = 0x20000u;            // 128 KiB per-pass HW T&L vertex shader pool

constexpr uint32_t kTaStreamDwords     = 14u;
constexpr uint32_t kRasterStreamDwords = 52u;
constexpr uint32_t kOomStreamDwords    = 6u;

struct DrawTexUnit {
    uint32_t gpu_va = 0u;
    uint32_t ctl = 0u;
    uint32_t fmt = 0u;
};

struct FrameDrawDesc {
    uint32_t     vtx_byte_off = 0u;   // Relative to Layout::vtx (at/after kVtxDataOff)
    uint32_t     vtx_floats = 11u;    // Floats per vertex (e.g. 11 for 1 tex, 14 for 2 tex)
    uint32_t     idx_byte_off = 0u;   // Relative to Layout::vtx (at/after kVtxIdxOff)
    uint32_t     idx_count = 0u;      // Number of 16-bit indices
    uint32_t     prim_type = 0u;      // 0 = TRIS, 1 = LINES, 2 = POINTS

    IspSet       isp_ff{};
    IspSet       isp_bf{};
    uint32_t     raster_word = 0u;    // MTE control word (cull / flatshade / pre-transformed)
    bool         blend_rmw = false;   // Set ISP blend bit (read-modify-write destination)
    bool         color_unpacked_f32 = false; // Iterate COLOUR0 as 4 unpacked F32 floats in pa[0..3]
    int8_t       vis_reg = -1;        // ISP visibility test counter 0..7 (-1 = disabled)

    uint32_t     ntex = 0u;           // 0, 1, or 2 sampled texture units
    DrawTexUnit  tex[kMaxFragTexUnits]{};

    // Compiled fragment shader + optional constants (uploaded to USSE + secondary PDS)
    uint32_t     frag_usse_off = 0u;  // Byte offset inside Layout::usse
    uint32_t     frag_usse_size = 0u; // Byte size of fragment program
    uint32_t     frag_ntemps = 4u;
    const uint32_t* sa_consts = nullptr;
    uint32_t     sa_dwords = 0u;

    // Optional HW T&L vertex shader + MTE viewport
    bool         hw_tcl = false;
    uint32_t     vtx_in_floats = 11u;
    uint32_t     vtx_usse_off = 0u;
    uint32_t     vtx_usse_size = 0u;
    uint32_t     vtx_ntemps = 8u;
    float        vp_trans[3]{};
    float        vp_scale[3]{};
};

struct FrameConfig {
    const CoreDesc* core = &kSgx535;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t stride_px = 0u;       // Target row stride in pixels (multiple of CoreDesc::tex_align)
    uint32_t target_fmt = kFmt8888;
    uint32_t target_va = 0u;
    uint32_t depth_va = 0u;
    uint32_t dummy_tex_va = 0u;

    bool     clear_color_en = true;
    uint32_t clear_color = 0xFF000000u; // ARGB8888
    bool     clear_depth_en = true;
    float    clear_depth = 1.0f;
    bool     clear_stencil_en = false;
    uint8_t  clear_stencil = 0u;
    bool     store_depth = false;
    bool     load_depth = false;
    uint32_t samples = 1u;         // 1 (1x1) or 4 (2x2 hardware MSAA)
    bool     vistest = false;      // Harvest ISP visibility counters when render completes

    // Optional tile scissor box (in pixels, inclusive [0..width], [0..height])
    bool     scissor_en = false;
    uint32_t sc_x = 0u, sc_y = 0u, sc_w = 0u, sc_h = 0u;

    // Dirty byte ranges for minimal CPU cache clean/invalidate (0 = fallback to full buffer)
    uint32_t vtx_dirty_bytes = 0u;      // Bytes written starting at kVtxDataOff
    uint32_t idx_dirty_bytes = 0u;      // Bytes written starting at kVtxIdxOff
    uint32_t usse_dirty_bytes = 0u;     // Bytes written starting at kUsseFragPoolOff
    uint32_t vtx_usse_dirty_bytes = 0u; // Bytes written starting at kUsseVtxPoolOff
    bool     inval_target_cpu = true;   // Invalidate target_buf_ for CPU readback (skip when presenting via 2D blit)
};

struct FrameStreams {
    uint32_t ta[kTaStreamDwords]{};
    uint32_t raster[kRasterStreamDwords]{};
    uint32_t oom[kOomStreamDwords]{};
};

// Initialize the static USSE image (16 system slots + state-copy 1..24 + vertex-copy 1..48).
void frame_init_usse(const CoreDesc& core, uint32_t* usse_buf, uint32_t clear_argb);

// Upload a compiled fragment shader into the USSE buffer at `cursor_off` (32-byte aligned).
// Advances `cursor_off` and returns the shader's byte offset (0 on overflow).
uint32_t frame_upload_frag(uint32_t* usse_buf, uint32_t& cursor_off,
                           const uint64_t* insns, uint32_t ninsns, uint32_t& out_size);

// Upload a compiled HW T&L vertex shader into the per-pass USSE vertex pool [kUsseVtxPoolOff..kUsseBytes).
uint32_t frame_upload_vert(uint32_t* usse_buf, uint32_t& cursor_off,
                           const uint64_t* insns, uint32_t ninsns, uint32_t& out_size);

// Build the complete frame (heap, rastgeom, VDM draw records, register streams, USE regs)
// for `ndraws` draws. All GPU virtual addresses are patched directly (relocation-free).
bool frame_build(const FrameConfig& cfg,
                 const FrameDrawDesc* draws, uint32_t ndraws,
                 uint32_t* heap_buf, uint32_t* rastgeom_buf,
                 uint32_t* usse_buf, uint32_t* vtx_buf,
                 UseRegs& use_regs, FrameStreams& out_streams);

// A rectangle copied from one linear 32-bit surface to another by a render of the background object alone
struct CopyConfig {
    const CoreDesc* core = nullptr;
    uint32_t dst_va = 0u, dst_stride_px = 0u;
    uint32_t src_va = 0u, src_stride_px = 0u, src_h = 0u;
    uint32_t dx = 0u, dy = 0u, sx = 0u, sy = 0u, w = 0u, h = 0u;
};

// Builds the copy at kHeapCopyOff and kRastgeomCopyOff, beside a frame's own state.
bool frame_build_copy(const CopyConfig& cfg, uint32_t* heap_buf, uint32_t* rastgeom_buf,
                      UseRegs& use_regs, uint32_t (&raster)[kRasterStreamDwords]);

} // namespace pvr::sgx
