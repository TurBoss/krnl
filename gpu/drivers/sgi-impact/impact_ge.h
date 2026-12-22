// SGI IMPACT geometry engine: IRIX microcode, GE contexts and the fixed-function 3D pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From the mesa-remeber drm/impact driver (impact_ge.c, impact_submit.c, impact_did.c), its Mesa DRI driver
// (impact_cmd.h, impact_state.c, impact_render.c) and the 3D command reference of ~/src/sgi/docs; grades as in regs.h.

#pragma once

#include "drivers/sgi-impact/impact.h"

namespace fb::impact {

// Microcode set files: sgi/mgras/hq3<set>.bin, ge11<set>.bin and the symbol file hq3<set>.u
constexpr uint32_t kHq3Bytes = 20480, kGe11Bytes = 712704, kUcodeUMin = 0x82c;
constexpr uint32_t kSymOff = 0x2c, kSyms = 512; // the .u words libGLcore copies (SYMBOL_LOCATION)
constexpr uint32_t sym_index(uint32_t u_off) { return (u_off - kSymOff) / 4; }
struct GeFiles {
    gpu::Vec<uint8_t> hq, ge, u;
};

// Platform side (impact_ge_fw.cc; the host test supplies its own)
bool ge_files_load(ImpactDev* d, const char* set, GeFiles& f);
void ge_log(ImpactDev* d, const char* what, uint32_t v);

// What the Octane bring-up needs beside the widget: the Xbow link reset of the board's port, HEART interrupt vectors
// for the HQ (masked or handled by the platform) and HEART flow control of the user port (IRIX gfx_flow). Without them
// MgrasStart's context save locks the XIO fabric [T hw]: no GE then.
struct GeHost {
    void* ctx = nullptr;
    bool (*link_reset)(void* ctx) = nullptr;
    void (*flow_setup)(void* ctx) = nullptr; // GFX_INITIALIZE: FC address of the user port, mode, credit 0x80
    void (*flow_attach)(void* ctx, uint32_t credit) = nullptr;
    uint32_t (*flow_detach)(void* ctx) = nullptr; // the credit count left
    uint32_t heart_widget = 8, cpu = 0;
    uint32_t intr_addr = 0x80;                      // HEART interrupt address of the widget's interrupt packets
    uint8_t vec[4] = {};                            // low water, general, retrace, error
};

// One GE context: its ERAM slot, the record words 2..62 of its next switch-in and the HQ values of its last save
constexpr uint32_t kCtxWords = 63, kCtxRec = kCtxWords - 2;
constexpr uint32_t kRecWindow = 0x20000000u, kRecBanks = 0x04000000u, kRecXRegs = 0x08000000u, kRecFirst = 0xc0000000u;
struct GeCtx {
    uint32_t slot = 0, flag = 0;
    uint32_t rec[kCtxRec] = {};
    uint32_t cfg0 = 0, en = 0, r30 = 0, r50 = 0;
    bool started = false, saved = false;
};

struct Ge {
    bool up = false, texmode = false, x_role = true;
    uint32_t set = 0;
    uint32_t cfg[12] = {}; // count, base, size, 0xa2, then the .u words of ge_cfg_off
    uint32_t ctx_base = 0, ctx_size = 0, ctx_count = 0, eram_free = 0;
    gpu::Vec<uint32_t> sym;
    GeCtx idle, x, gl;
    GeCtx* cur = nullptr;
    uint32_t x_regs[kRssRegs] = {}; // RSS values the X role left, for the GL context's record
    uint32_t fc_credit = 0x80;
    // GL context: the window loaded last, the board Z buffer's owner
    uint32_t win_w = 0, win_h = 0, bank = ~0u;
    uint64_t z_off = ~0ull;
    uint32_t z_w = 0, z_h = 0;
};
Ge* ge_of(ImpactDev* d);

// Bring-up (impact_ge.cc)
enum class GeStart : uint8_t { kNone, kUp, kFailed }; // kNone: the PROM-booted board as it is, 2D only
GeStart ge_bringup(ImpactDev* d);
bool ge_x_ctx(ImpactDev* d);    // the X role (2D, transfers, modes) in the board
bool ge_gl_ctx(ImpactDev* d);   // the 3D context in the board
bool ge_screenres(ImpactDev* d); // the GE's screen height after a mode set
bool ge_stream(ImpactDev* d, const uint32_t* w, uint32_t n); // GE words to the user port
void ge_flush(ImpactDev* d);    // glFlush: the HQ flags register
void ge_x_reg(ImpactDev* d, uint32_t reg, uint32_t v);

// The 3D pipe (impact_3d.cc): hooks when the GE is up, the 2D hooks switch back to the X role
void init_3d(FbDev& b);

// GE header words (3D command reference §4)
constexpr uint32_t ge_cmd(uint32_t op, uint32_t bytes) { return op << 8 | bytes; }
constexpr uint32_t kGeWindow = 0x0000e43cu, kGeBanks = 0x00009808u, kGeTexBase = 0x0000eb04u;
constexpr uint32_t kGeNumGe = 0x0000ff04u, kGeNumRss = 0x00008c04u, kGeDmaRun = 0x000a0704u;
constexpr uint32_t kGeFlushBit = 0x00100000u; // HQ flags write of glFlush
constexpr uint32_t kGeRegList = 0x00007c08u;
constexpr uint32_t kGlFront = 0x0404, kGlBack = 0x0405;
constexpr uint32_t kGlMatModelview = 0x1700, kGlMatProjection = 0x1701;
constexpr uint32_t kGlFlat = 0x1d00, kGlSmooth = 0x1d01;
constexpr uint32_t kGlFill = 0x1b02, kGlFrontAndBack = 0x0408, kGlCcw = 0x0901;

} // namespace fb::impact
