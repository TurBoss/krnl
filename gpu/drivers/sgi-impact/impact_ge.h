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

// Texture memory (TRAM): with 2 MiB and more per RSS (C = 2) 256 units of 16 KiB, each 64x64 RGBA8 texels [T]. A level's
// slot words of mgrTM_DoTexLoad: tex_load words 3..5, again in 0xec10 at the draw
constexpr uint32_t kTramUnitBytes = 16384, kTramMaxUnits = 256;
constexpr uint32_t kTexMaxLog2 = 9, kTexLevels = kTexMaxLog2 + 1; // GL_MAX_TEXTURE_SIZE 512 with TRAM [T]
struct TexLevel {
    uint32_t slot = 0, w4 = 0, w5 = 0;
};
// The levels base .. base + levels - 1 of a texture BO, placed in TRAM units [start, start + units) (hardware levels
// 0 .. levels - 1); loaded: TRAM holds the BO's texels
struct TexRes {
    uint64_t vram = 0;
    uint32_t serial = 0, base = 0, levels = 0, w = 0, h = 0;
    uint32_t start = 0, units = 0;
    bool mip = false, loaded = false;
    uint64_t last_use = 0;
    TexLevel level[kTexLevels];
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
    // Textures: TRAM units of the board (0: none), the textures placed in them, texturing as the GE has it
    uint32_t tram_units = 0;
    gpu::Vec<TexRes> tex;
    uint64_t tex_clock = 0;
    bool tex_on = false;
    // Pixel path tile geometry of the .u (__glMgrMakeTiles, 3D command reference §9.2): line capacity, I2F of RGBA
    uint32_t pp_word = 0, i2f_rgba = 0;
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

// Words of one GE command run, sent when full and at the end
struct GeStream {
    ImpactDev* d;
    uint32_t w[512];
    uint32_t n = 0;
    bool ok = true;
    explicit GeStream(ImpactDev* dev) : d(dev) {}
    void room(uint32_t k) {
        if (n + k > sizeof(w) / sizeof(w[0])) flush();
    }
    GeStream& op(uint32_t hdr) {
        room(1);
        w[n++] = hdr;
        return *this;
    }
    GeStream& op(uint32_t hdr, uint32_t a) {
        room(2);
        w[n++] = hdr, w[n++] = a;
        return *this;
    }
    GeStream& opv(uint32_t hdr, const uint32_t* v, uint32_t k) {
        room(k + 1);
        w[n++] = hdr;
        for (uint32_t i = 0; i < k; ++i) w[n++] = v[i];
        return *this;
    }
    bool flush() {
        ok = ok && ge_stream(d, w, n);
        n = 0;
        return ok;
    }
};

// Textures in TRAM (impact_tex.cc). What a draw samples: the GE words of its texture state, the vertex colour bits the
// environment replaces by one (Color4ub, r 31:24 .. a 7:0)
struct TexDraw {
    bool on = false;
    TexRes* res = nullptr;
    uint32_t r111 = 0, r180 = 0, r181 = 0, r183 = 0, r18c = 0, border[2] = {}, env_color[2] = {};
    uint32_t first = 0, last = 0;
    bool mip = false, blend_env = false;
    uint32_t white = 0;
};
void tex_init(ImpactDev* d);
bool tex_ready(const ImpactDev* d);
uint64_t tex_size(ImpactDev* d, const pipe::Texture& t);
bool tex_write(ImpactDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data);
bool tex_read(ImpactDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data);
void tex_forget(ImpactDev* d, uint64_t off, uint64_t bytes);
// The texture of unit 0 in TRAM and its draw words; false: declined (pipe_reason set). In the GL context, before the
// draw's other words.
bool tex_prepare(ImpactDev* d, const pipe::State& st, TexDraw& td);
void tex_state(ImpactDev* d, GeStream& s, const TexDraw& td);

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
