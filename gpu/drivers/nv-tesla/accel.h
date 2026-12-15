// NVIDIA Tesla 3D context shared by the fixed-function hooks (accel3d.cc) and the programmable pipe (pipe.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "nvt.h"
#include "cg/g80_cg.h"

#include "usr/usr.h"

namespace fb::nvt {

inline constexpr uint32_t k3d = 3, k2d = 4, kM2mf = 5; // Mesa SUBC_3D, SUBC_2D, SUBC_M2MF
inline constexpr uint32_t kTexEntries = 2048;           // NV50_TIC/TSC_MAX_ENTRIES
inline constexpr uint32_t kTexAccel = 1024;             // TIC/TSC [0, kTexAccel) for accel3d.cc, the rest for pipe.cc
inline constexpr uint64_t kCodeStage = 512 * 1024;      // per stage code window (VP, FP, GP)
inline constexpr uint32_t kCodeAlign = 0x40;
inline constexpr uint32_t kTlsThreadBytes = 256;        // l[] per thread; larger programs run in software
inline constexpr uint32_t kCbDriver = 0;                // c[0]: driver constants, IR binding b is c[b + 1]
inline constexpr uint32_t kCbSlots = 16;                // constant buffers per stage
inline constexpr uint32_t kCbBytes = 0x4000;            // per buffer in the constant segment (1024 vec4)
inline constexpr uint32_t kCbStages = 3;                // VP, GP, FP
inline constexpr uint32_t kFlushesInFlight = 2;      // gpu-srv command buffers queued on the GPU

constexpr uint32_t fu(float f) { return __builtin_bit_cast(uint32_t, f); }
constexpr uint32_t hi(uint64_t va) { return static_cast<uint32_t>(va >> 32) & 0xff; }
constexpr uint32_t lo(uint64_t va) { return static_cast<uint32_t>(va); }

// ABI comparison 0..7 (GL order) and stencil ops to the OpenGL method enums.
constexpr uint32_t nv_cmp(uint32_t f) { return 0x200 + (f > 7 ? 7 : f); }
constexpr uint32_t nv_stencil_op(uint32_t op) {
    constexpr uint32_t kOps[] = {0x1e00, 0x0000, 0x1e01, 0x1e02, 0x1e03, 0x150a, 0x8507, 0x8508};
    return op < 8 ? kOps[op] : kOps[0];
}

inline uint32_t next_seq(const Device& d) { return d.chan.seq + 1; }
inline void wait_seq(Device& d, uint32_t seq) {
    if (seq && !fence_done(d, seq)) (void)fence_wait(d, seq);
}

// Streaming ring in driver VRAM; a segment is reused once the fence after its last user has passed.
// alloc() may wait on fences, so call it before opening a Pb.
struct Ring {
    Mem mem;
    uint64_t put = 0;
    uint32_t seg_shift = 0, nseg = 0, cur = ~0u;
    gpu::Vec<uint32_t> seq;

    bool init(Device& d, nv::VramHeap& heap, uint32_t shift, uint32_t segs) {
        seg_shift = shift;
        nseg = segs < 2 ? 2 : segs;
        mem = d.alloc(heap, uint64_t{nseg} << seg_shift, 0x1000);
        if (!mem || !seq.resize(nseg)) return false;
        for (uint32_t i = 0; i < nseg; ++i) seq[i] = 0;
        return true;
    }
    [[nodiscard]] uint64_t seg_bytes() const { return uint64_t{1} << seg_shift; }
    bool alloc(Device& d, uint64_t bytes, uint64_t align, uint64_t& vram) {
        if (!bytes || bytes > seg_bytes() || !align || (align & (align - 1))) return false;
        uint64_t at = (put + align - 1) & ~(align - 1);
        if (at + bytes > mem.size) at = 0;
        const uint32_t s0 = static_cast<uint32_t>(at >> seg_shift), s1 = static_cast<uint32_t>((at + bytes - 1) >> seg_shift);
        for (uint32_t s = s0; s <= s1; ++s) {
            if (s != cur) wait_seq(d, seq[s]);
            seq[s] = next_seq(d);
        }
        cur = s1;
        vram = mem.vram + at;
        put = at + bytes;
        return true;
    }
    // After the commands reading [vram, vram + bytes) are in the push buffer: a fence emitted while they
    // were being written (push buffer wrap) does not cover them.
    void used(Device& d, uint64_t vram, uint64_t bytes) {
        const uint64_t at = vram - mem.vram;
        for (uint64_t s = at >> seg_shift; s <= (at + bytes - 1) >> seg_shift; ++s) seq[s] = next_seq(d);
    }
};

// A program resident in the code segment of its stage; START_ID = off.
struct Prog {
    G80Program p;
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    gpu::Vec<gpu::shader::Io> io; // module inputs (FP) or outputs (VP) for linkage
    uint32_t off = 0, bytes = 0;
    uint32_t last_use = 0; // fence sequence of the last draw using the code
};

// Zeta surface: a block-linear Z24S8 copy (storage type 0x20) of a pitch Z24S8 gpu-srv BO. The BO stays the
// CPU-visible layout; `active` means the copy is newer and resolve() writes it back with a 2D copy.
struct ZSurf {
    uint64_t key = ~0ull; // gpu-srv VRAM address of the depth BO
    uint64_t vram = 0;    // zeta storage
    Mem shadow;           // driver allocation backing `vram`
    uint32_t pitch_px = 0, height = 0, width_al = 0, height_al = 0;
    uint32_t last_use = 0;
    bool active = false;
};

// Block-linear colour copy of a pitch render target: G80 disables zeta while the colour target is pitch
// (measured on G86; Mesa nv50_validate_fb asserts no zeta with a linear target). Draws with depth render here;
// `active` means the copy is newer than the pitch surface, which resolve() brings up to date with a 2D blit.
struct CSurf {
    uint64_t key = ~0ull; // VRAM address of the pitch target
    uint32_t pitch_px = 0, w = 0, h = 0;
    Mem mem;
    uint32_t last_use = 0;
    bool active = false;
    bool clean = false; // the copy equals the pitch surface and is reused without a load
};

struct PipeCtx;

struct Accel {
    Mem code, txc, cb, tls, stack;
    Ring vtx;
    gpu::RangeHeap code_heap[2]; // VP, FP windows (absolute VRAM addresses)
    bool code_dirty = false;
    gpu::Vec<Prog*> ff;          // fixed-function programs, keyed by ff_key
    gpu::Vec<uint32_t> ff_key;
    gpu::Vec<uint32_t> tex_seq;
    uint32_t tex_next = 0;
    gpu::Vec<ZSurf> zs;          // depth surfaces in use, most recent last
    gpu::Vec<CSurf> cs;          // colour copies, most recent last
    uint32_t flush_seq[kFlushesInFlight]{}; // fences of the last command buffers
    uint32_t flush_next = 0;
    // 2D and flip hooks wrapped to resolve colour copies first
    decltype(FbDev::hw_fill_rect) fill_2d = nullptr;
    decltype(FbDev::hw_blit_2d) blit_2d = nullptr;
    decltype(FbDev::hw_blit_mono1bpp) mono_2d = nullptr;
    decltype(FbDev::hw_set_scanout) set_scanout = nullptr;
    uint32_t tps = 1, mps = 1;   // 0x1540: TP count, MPs per TP
    uint32_t fetch_mask = 0;     // vertex arrays enabled by the last draw

    // Fixed-function state from the hw_set_* hooks
    uint32_t flags = 0, sc_x = 0, sc_y = 0, sc_w = 0, sc_h = 0;
    uint32_t alpha_func = 4;
    uint8_t alpha_ref = 128;
    bool fog = false;
    uint32_t fog_rgb = 0;
    uint32_t st_func = 7, st_sfail = 0, st_zfail = 0, st_zpass = 0;
    uint8_t st_ref = 0, st_mask = 0xff, st_wmask = 0xff;
    bool z24s8 = false;
    uint8_t tex_fmt[2]{};

    // Batched Gouraud triangles: vertices of draws sharing target, depth and state
    struct GVtx {
        float x, y, z;
        uint32_t color;
    };
    gpu::Vec<GVtx> batch;
    uint32_t b_dst = 0, b_pitch = 0, b_z = 0, b_flags = 0;
    bool b_zw = false;

    PipeCtx* pipe = nullptr;
    bool pipe_state = false; // 3D state currently programmed by pipe.cc
};

// accel3d.cc
void emit_fixed_defaults(Pb& pb);
bool code_upload(Device& d, Prog& pr);
void code_free(Device& d, Prog& pr);
void batch_flush(Device& d);
// Brings every active colour and depth copy overlapping [vram, vram + bytes) back to its BO (all for bytes 0).
void resolve(Device& d, uint64_t vram = 0, uint64_t bytes = 0);
// Colour copies only, for command buffer ends and flips; depth copies stay current until resolve().
void resolve_colour(Device& d, uint64_t vram = 0, uint64_t bytes = 0);
// VP_RESULT_MAP, colour semantics and interpolant control for a VP/FP pair (Mesa nv50_fp_linkage_validate).
uint32_t emit_linkage(Pb& pb, const Prog& vp, const Prog& fp);
inline constexpr uint32_t kLinkageWords = 2 + 2 + 2 + 17 + 6 + 2 + 2 + 2 + 5 + 2;
void emit_program(Pb& pb, const Prog& pr);
inline constexpr uint32_t kProgramWords = 16;
void zeta_bind(Pb& pb, const ZSurf* z);
inline constexpr uint32_t kZetaWords = 12;

// pipe.cc
bool pipe_init(Device& d);
void pipe_hook(Device& d);
void pipe_leave(Device& d, Pb& pb); // restores the state accel3d.cc expects; Pb needs kPipeLeaveWords
inline constexpr uint32_t kPipeLeaveWords = 160;

} // namespace fb::nvt
