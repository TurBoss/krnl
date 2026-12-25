// amd-gcn pipe hooks host test: refusals name the reason gpu-srv reports for its software stand-in; clears and
// blits draw rectangles on the 3D engine (emitted PM4 state, vertices, descriptors and shader options checked)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-gcn/gcn_pipe.cc"
#include "drivers/amd-gcn/gcn_pipe_state.cc"
#include "drivers/amd-gcn/gcn_pipe_draw.cc"
#include "drivers/amd-gcn/gcn_pipe_blit.cc"
#include "drivers/amd-gcn/gcn_gart.cc"
#include "drivers/amd-gcn/gcn_tiling.cc"
#include "drivers/amd-gcn/gcn_ring.cc"
#include "gcn_cg_check.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <algorithm>
#include <string>
#include <vector>
#include <array>

// Ring and DMA entry points of driver.cc: packets are captured, the vertex pool lives in the fake VRAM
namespace fb::gcn {
static std::vector<uint32_t> g_ring;
static size_t g_ring_ran; // packets before it ran already (dispatches are not run twice)
struct DmaOp { uint64_t dst, src; uint32_t val, bytes; bool fill; };
static std::vector<DmaOp> g_dma;
static void (*g_on_hdp)() = nullptr; // the GPU progressing while the CPU polls
void gcn_hdp_flush(const GcnDev*) {
    if (g_on_hdp) g_on_hdp();
}
static uint32_t g_reserved = ~0u, g_since, g_over_max; // dwords emitted past the last gcn_ring_wait_space + its slack
void gcn_ring_emit(GcnDev* d, uint32_t dw) {
    g_ring.push_back(dw), ++d->ring_work;
    if (++g_since > g_reserved + 16u && g_since - g_reserved - 16u > g_over_max) g_over_max = g_since - g_reserved - 16u;
}
void gcn_ring_commit(GcnDev*) {}
bool gcn_ring_wait_space(GcnDev* d, uint32_t n) { return g_reserved = n, g_since = 0, d->ring_ready; }
static void (*g_on_idle)() = nullptr; // stands in for the GPU finishing the submitted draws
void gcn_wait_idle(FbDev* self) { // as driver.cc: every draw passed, nothing tracked
    if (g_on_idle) g_on_idle();
    auto* d = reinterpret_cast<GcnDev*>(self);
    if (d->wb_va) reinterpret_cast<volatile uint32_t*>(d->wb_va)[kWbDrawIdx] = d->draw_fence;
    d->busy.clear(), d->untracked = false, d->tracked_work = d->ring_work, ++d->idles;
}
void gcn_invalidate_cache(GcnDev*) {}
void gcn_log_cons(abi::IoRing&, const char*, size_t) {}
static uint64_t g_clock_us, g_clock_step = 10000u; // each read of the clock moves it on
static uint32_t g_working;                         // still_working calls of blocking waits
uint64_t fb::gcn::gcn_clock_us(const GcnDev*) { return g_clock_us += g_clock_step; }
void fb::gcn::gcn_still_working(const GcnDev*) { ++g_working; }
static std::vector<std::pair<size_t, uint32_t>> g_syncs; // ring position and CP_COHER_CNTL of the cache syncs
void gcn_emit_cache_sync(GcnDev* d, uint32_t coher, uint32_t, uint64_t) { ++d->ring_work, g_syncs.push_back({g_ring.size(), coher}); }
void gcn_emit_prim_type(GcnDev*, uint32_t prim) { g_ring.push_back(0xDEAD0000u | prim); }
bool gcn_emit_dma_fill(GcnDev* d, uint64_t dst, uint32_t val, uint32_t bytes) { // ring work as the packets
    ++d->ring_work;
    g_dma.push_back({dst, 0, val, bytes, true});
    return true;
}
bool gcn_emit_dma_copy(GcnDev*, uint64_t dst, uint64_t src, uint32_t bytes);
void gcn_reserve_vb(GcnDev* d, uint32_t bytes) { // the pool restarts once the GPU is idle, as driver.cc
    if (d->vb_write_off + ((bytes + 255u) & ~255u) > d->vb_pool_bytes) {
        if (g_on_idle) g_on_idle();
        d->vb_write_off = 0u;
    }
}
uint64_t gcn_alloc_vb(GcnDev* d, uint32_t bytes, volatile uint32_t** out_cpu) {
    const uint32_t aligned = (bytes + 63u) & ~63u;
    if (d->vb_write_off + aligned > d->vb_pool_bytes) {
        if (g_on_idle) g_on_idle();
        d->vb_write_off = 0u;
    }
    const uint32_t off = d->vb_write_off;
    d->vb_write_off += aligned;
    *out_cpu = reinterpret_cast<volatile uint32_t*>(d->vb_va + off);
    return d->vram_mc_base + d->vb_vram_off + off;
}
void gcn_emit_static_init(GcnDev* d) { d->pipeline_inited = true; }
// System pages: host memory with scattered, descending bus addresses per allocation
static std::map<uint32_t, std::vector<uint8_t>> g_dma_mem;
static uint32_t g_dma_next = 1;
static bool g_dma_fail;
static uint64_t dma_bus(uint32_t h, uint32_t pages, uint32_t i) { return (0x100000ull + h * 0x1000u + (pages - 1u - i) * 3u) << 12; }
uint8_t* gcn_dma_alloc(GcnDev*, uint32_t pages, uint64_t* bus, uint32_t* handle) {
    if (g_dma_fail) return nullptr;
    const uint32_t h = g_dma_next++;
    std::vector<uint8_t>& m = g_dma_mem[h];
    m.assign(size_t{pages} * 4096u, 0);
    for (uint32_t i = 0; i < pages; ++i) bus[i] = dma_bus(h, pages, i);
    *handle = h;
    return m.data();
}
void gcn_dma_free(GcnDev*, uint32_t h) { g_dma_mem.erase(h); }
} // namespace fb::gcn

using namespace fb;
using namespace fb::gcn;
using fb::FbDev;
static int g_fail = 0, g_pass = 0;
#define CHECK(c)                                                                                                   \
    do {                                                                                                           \
        if (c) ++g_pass;                                                                                           \
        else ++g_fail, std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                   \
    } while (0)

static bool why(const GcnDev& d, const char* r, uint32_t v = FbDev::kPipeNoReasonVal) {
    return d.base.pipe_reason && !std::strcmp(d.base.pipe_reason, r) && d.base.pipe_reason_val == v;
}

// Register state at each draw of the captured ring
struct DrawRec {
    std::map<uint32_t, uint32_t> reg;
    uint32_t prim = 0, count = 0;
};
static std::vector<DrawRec> parse() {
    std::vector<DrawRec> out;
    std::map<uint32_t, uint32_t> reg;
    uint32_t prim = 0;
    for (size_t i = 0; i < g_ring.size();) {
        const uint32_t h = g_ring[i];
        if ((h & 0xFFFF0000u) == 0xDEAD0000u) { prim = h & 0xFFFFu, ++i; continue; }
        const uint32_t op = (h >> 8) & 0xFFu, n = ((h >> 16) & 0x3FFFu) + 1u;
        const uint32_t* p = &g_ring[i + 1];
        if (op == kPm4SetContextReg || op == kPm4SetShReg || op == kPm4SetUconfigReg || op == kPm4SetConfigReg) {
            const uint32_t base = op == kPm4SetContextReg ? kPm4ContextRegBase
                                  : op == kPm4SetShReg    ? kPm4ShRegBase
                                  : op == kPm4SetConfigReg ? kPm4ConfigRegBase
                                                          : kPm4UconfigRegBase;
            for (uint32_t k = 1; k < n; ++k) reg[base + ((p[0] & 0xFFFFu) + k - 1) * 4u] = p[k]; // without INDEX
        } else if (op == kPm4DrawIndexAuto) {
            out.push_back({reg, prim, p[0]});
        }
        i += 1u + n;
    }
    return out;
}

static GcnDev* g_d;
static std::vector<uint8_t> g_vram;
// WRITE_DATA packets to memory of the captured ring run (VRAM and system pages): their count and the ring position
// of each packet
static std::vector<size_t> run_ring_writes() {
    std::vector<size_t> at;
    for (size_t i = 0; i < g_ring.size();) {
        const uint32_t h = g_ring[i];
        if ((h & 0xFFFF0000u) == 0xDEAD0000u) { ++i; continue; }
        const uint32_t op = (h >> 8) & 0xFFu, n = ((h >> 16) & 0x3FFFu) + 1u;
        if (op == kPm4WriteData && (g_ring[i + 1] >> 8 & 0xFu) == 5u && n > 3u) {
            const uint64_t mc = g_ring[i + 2] | uint64_t{g_ring[i + 3]} << 32;
            volatile uint8_t* p = gcn_mem_cpu(g_d, mc - g_d->vram_mc_base, (n - 3u) * 4u);
            for (uint32_t k = 0; p && k < n - 3u; ++k) {
                const uint32_t v = g_ring[i + 4 + k];
                for (uint32_t b = 0; b < 4u; ++b) p[k * 4u + b] = static_cast<uint8_t>(v >> (8u * b));
            }
            at.push_back(i);
        }
        i += 1u + n;
    }
    return at;
}
// CP DMA copies run as they are emitted (VRAM to VRAM), and are recorded
bool fb::gcn::gcn_emit_dma_copy(GcnDev* d, uint64_t dst, uint64_t src, uint32_t bytes) {
    ++d->ring_work;
    g_dma.push_back({dst, src, 0, bytes, false});
    if (g_d && dst >= g_d->vram_mc_base && src >= g_d->vram_mc_base && dst - g_d->vram_mc_base + bytes <= g_vram.size() &&
        src - g_d->vram_mc_base + bytes <= g_vram.size())
        std::memmove(&g_vram[dst - g_d->vram_mc_base], &g_vram[src - g_d->vram_mc_base], bytes);
    return true;
}
// The GPU's query writes for the packets from g_qpos on: 4 RBs, RB r counts (r + 1) samples per vertex of the
// draws DB_COUNT_CONTROL counts (PERFECT_ZPASS_COUNTS and, from CIK, ZPASS_ENABLE); EOP writes its data
static size_t g_qpos;
static uint64_t g_rb[4];
static uint32_t g_count_ctl;
// Stream 0 statistics of triangle draws with STREAMOUT_0_EN: all needed, written while buffers are enabled
static uint64_t g_so_needed, g_so_written;
static uint32_t g_so_cfg, g_so_bufs;
// Statistics counters after PIPELINESTAT_START: counter k (hardware order) adds (k + 1) per vertex of a draw
static uint64_t g_stat[11];
static bool g_stat_on;
static void query_gpu() {
    auto wr = [](uint64_t mc, uint32_t v) { std::memcpy(&g_vram[mc - g_d->vram_mc_base], &v, 4); };
    while (g_qpos < g_ring.size()) {
        const uint32_t h = g_ring[g_qpos];
        if ((h & 0xFFFF0000u) == 0xDEAD0000u) { ++g_qpos; continue; }
        const uint32_t op = (h >> 8) & 0xFFu, n = ((h >> 16) & 0x3FFFu) + 1u;
        const uint32_t* p = &g_ring[g_qpos + 1];
        const bool counting = g_d->gen == GcnGen::kSi ? g_count_ctl == 2u : (g_count_ctl & 2u) && (g_count_ctl >> 8 & 15u);
        if (op == kPm4SetContextReg)
            for (uint32_t k = 1; k < n; ++k) {
                const uint32_t reg = kPm4ContextRegBase + (p[0] + k - 1) * 4u;
                if (reg == kCtxDbCountControl) g_count_ctl = p[k];
                if (reg == kCtxVgtStrmoutConfig) g_so_cfg = p[k];
                if (reg == kCtxVgtStrmoutConfig + 4u) g_so_bufs = p[k];
            }
        else if (op == kPm4DrawIndexAuto && (counting || (g_so_cfg & 1u) || g_stat_on)) {
            for (uint32_t k = 0; g_stat_on && k < 11u; ++k) g_stat[k] += uint64_t{p[0]} * (k + 1u);
            for (uint32_t r = 0; counting && r < 4; ++r) g_rb[r] += uint64_t{p[0]} * (r + 1);
            if (g_so_cfg & 1u) g_so_needed += p[0] / 3u, g_so_written += g_so_bufs ? p[0] / 3u : 0u;
        } else if (op == kPm4EventWrite && n == 3u && p[0] == (kEventSampleStreamoutStats | 3u << 8)) {
            const uint64_t mc = p[1] | uint64_t{p[2]} << 32, nv = g_so_needed | 1ull << 63, wv = g_so_written | 1ull << 63;
            wr(mc, static_cast<uint32_t>(nv)), wr(mc + 4, static_cast<uint32_t>(nv >> 32));
            wr(mc + 8, static_cast<uint32_t>(wv)), wr(mc + 12, static_cast<uint32_t>(wv >> 32));
        }
        else if (op == kPm4EventWrite && n == 1u && p[0] == kEventPipelineStatStart)
            g_stat_on = true;
        else if (op == kPm4EventWrite && n == 3u && p[0] == (kEventSamplePipelineStat | 2u << 8))
            for (uint32_t k = 0; k < 11u; ++k) {
                const uint64_t mc = (p[1] | uint64_t{p[2]} << 32) + k * 8u;
                wr(mc, static_cast<uint32_t>(g_stat[k])), wr(mc + 4, static_cast<uint32_t>(g_stat[k] >> 32));
            }
        else if (op == kPm4EventWrite && n == 3u && p[0] == (kEventZpassDone | 1u << 8))
            for (uint32_t r = 0; r < 4; ++r) {
                const uint64_t mc = (p[1] | uint64_t{p[2]} << 32) + r * 16u, v = g_rb[r] | 1ull << 63;
                wr(mc, static_cast<uint32_t>(v)), wr(mc + 4, static_cast<uint32_t>(v >> 32));
            }
        else if (op == kPm4EventWriteEop)
            wr(p[1] | uint64_t{p[2] & 0xFFFFu} << 32, p[3]);
        g_qpos += 1u + n;
    }
}
static GcnPipeShader *g_ubo_vs, *g_ubo_fs; // dumped with GCN_DUMP for llvm-mc
static float rdf(uint64_t mc) {
    float f;
    std::memcpy(&f, &g_vram[mc - g_d->vram_mc_base], 4);
    return f;
}
static uint32_t rdu(uint64_t mc) {
    uint32_t v;
    std::memcpy(&v, &g_vram[mc - g_d->vram_mc_base], 4);
    return v;
}
// Base of a V# or the 256-byte base of a T#
static uint64_t vsharp_base(uint64_t mc) { return rdu(mc) | uint64_t{rdu(mc + 4) & 0xFFFFu} << 32; }
static uint64_t ud64(const DrawRec& r, uint32_t reg) { return r.reg.at(reg) | uint64_t{r.reg.at(reg + 4)} << 32; }
// Vertex v, component c of the draw's attribute location loc
static float vtx(const DrawRec& r, uint32_t loc, uint32_t v, uint32_t c) {
    const uint64_t vs = vsharp_base(ud64(r, kShSpiUserDataVs0) + loc * 16u);
    return rdf(vs + v * 32u + c * 4u);
}

// Pixels of a meta rectangle draw (rect_draw) into a linear 4-byte colour target from a linear 4-byte 2D T#: pixel
// centres inside the rectangle and the scissors take the nearest texel of the interpolated coordinates
static bool eval_rect(const DrawRec& r, bool scaled) {
    auto reg = [&](uint32_t a) { return r.reg.count(a) ? r.reg.at(a) : 0u; };
    auto f = [](uint32_t v) { float x; std::memcpy(&x, &v, 4); return x; };
    const float xs = f(reg(kCtxPaClVportXscale0)), xo = f(reg(kCtxPaClVportXoffset0));
    const float ys = f(reg(kCtxPaClVportYscale0)), yo = f(reg(kCtxPaClVportYoffset0));
    const float px0 = vtx(r, 0, 0, 0) * xs + xo, py0 = vtx(r, 0, 0, 1) * ys + yo;
    const float px1 = vtx(r, 0, 3, 0) * xs + xo, py1 = vtx(r, 0, 3, 1) * ys + yo;
    const float u0 = vtx(r, 1, 0, 0), v0 = vtx(r, 1, 0, 1), u1 = vtx(r, 1, 3, 0), v1 = vtx(r, 1, 3, 1);
    int32_t sx0 = 0, sy0 = 0, sx1 = 16384, sy1 = 16384;
    for (uint32_t tl : {kCtxPaScScreenScissorTl, kCtxPaScWindowScissorTl, kCtxPaScGenericScissorTl, kCtxPaScVportScissor0Tl}) {
        if (!r.reg.count(tl)) continue;
        const uint32_t a = reg(tl), b = reg(tl + 4);
        sx0 = std::max<int32_t>(sx0, a & 0x7FFF), sy0 = std::max<int32_t>(sy0, a >> 16 & 0x7FFF);
        sx1 = std::min<int32_t>(sx1, b & 0x7FFF), sy1 = std::min<int32_t>(sy1, b >> 16 & 0x7FFF);
    }
    const uint64_t tx = ud64(r, kShSpiUserDataPs0);
    const uint64_t tb = (rdu(tx) | uint64_t{rdu(tx + 4) & 0xFFu} << 32) << 8;
    const int32_t tw = static_cast<int32_t>((rdu(tx + 8) & 0x3FFFu) + 1u), th = static_cast<int32_t>((rdu(tx + 8) >> 14 & 0x3FFFu) + 1u);
    const uint32_t tp = (rdu(tx + 16) >> 13 & 0x3FFFu) + 1u;
    const uint64_t cb = uint64_t{reg(kCtxCbColor0Base)} << 8;
    const uint32_t cp = ((reg(kCtxCbColor0Pitch) & 0x7FFu) + 1u) * 8u;
    if (!r.reg.count(kCtxCbColor0Base) || px0 == px1 || py0 == py1) return false;
    const float lx = std::min(px0, px1), hx = std::max(px0, px1), ly = std::min(py0, py1), hy = std::max(py0, py1);
    for (int32_t y = std::max<int32_t>(sy0, static_cast<int32_t>(ly)); y < std::min<int32_t>(sy1, static_cast<int32_t>(std::ceil(hy))); ++y)
        for (int32_t x = std::max<int32_t>(sx0, static_cast<int32_t>(lx)); x < std::min<int32_t>(sx1, static_cast<int32_t>(std::ceil(hx))); ++x) {
            const float cx = x + 0.5f, cy = y + 0.5f;
            if (cx < lx || cx >= hx || cy < ly || cy >= hy) continue;
            const float u = u0 + (cx - px0) / (px1 - px0) * (u1 - u0), v = v0 + (cy - py0) / (py1 - py0) * (v1 - v0);
            int32_t ix = static_cast<int32_t>(std::floor(scaled ? u * tw : u)), iy = static_cast<int32_t>(std::floor(scaled ? v * th : v));
            ix = std::clamp(ix, 0, tw - 1), iy = std::clamp(iy, 0, th - 1);
            std::memcpy(&g_vram[cb - g_d->vram_mc_base + (uint64_t{static_cast<uint32_t>(y)} * cp + static_cast<uint32_t>(x)) * 4u],
                        &g_vram[tb - g_d->vram_mc_base + (uint64_t{static_cast<uint32_t>(iy)} * tp + static_cast<uint32_t>(ix)) * 4u], 4);
        }
    return true;
}

static P::Surface surf(P::PipeFmt f, uint32_t w, uint32_t h, uint64_t vram, uint32_t bpp) {
    P::Surface s;
    s.fmt = f, s.width = w, s.height = h, s.pitch = ((w * bpp + 255u) & ~255u), s.mem = {vram, uint64_t{s.pitch} * h};
    return s;
}
// Depth surface in the driver's layout as gpu-srv hands it over (whole BO sized by pipe_zs_size, driver_zs)
static P::Surface zsurf(P::PipeFmt f, uint32_t w, uint32_t h, uint64_t vram, uint32_t bpp) {
    P::Surface s = surf(f, w, h, vram, bpp);
    s.pitch = w * bpp, s.driver_zs = true;
    s.mem.size = pipe_zs_size_hook(&g_d->base, f, w, h, s.pitch);
    return s;
}
// Texel of the emulated depth source at x, y (any bits: the copies pass words through)
static uint32_t zval(uint32_t x, uint32_t y) { return x | y << 12 | 0xA5u << 24; }
// The GPU's work for a detile draw: its NUMBER_UINT target gets the source texels of the rectangle's texture
// coordinates, so readback checks see positions and bands
static void detile_gpu() {
    const std::vector<DrawRec> r = parse();
    if (r.empty()) return;
    const DrawRec& a = r.back();
    if (!a.reg.count(kCtxCbColor0Base) || ((a.reg.at(kCtxCbColor0Base + 0x10) >> 8) & 7u) != kGcnImgNumUint) return;
    const uint64_t cb = uint64_t{a.reg.at(kCtxCbColor0Base)} << 8;
    const uint32_t pitch = (a.reg.at(kCtxCbColor0Base + 4) + 1u) * 8u;
    const uint32_t x0 = static_cast<uint32_t>(vtx(a, 1, 0, 0)), y0 = static_cast<uint32_t>(vtx(a, 1, 0, 1));
    const uint32_t x1 = static_cast<uint32_t>(vtx(a, 1, 3, 0)), y1 = static_cast<uint32_t>(vtx(a, 1, 3, 1));
    for (uint32_t i = 0; i < y1 - y0; ++i)
        for (uint32_t j = 0; j < x1 - x0; ++j) {
            const uint32_t v = zval(x0 + j, y0 + i);
            std::memcpy(&g_vram[cb + (uint64_t{i} * pitch + j) * 4u], &v, 4);
        }
    (g_ring.clear(), g_ring_ran = 0); // the next band's draw is the last one again
}
// Both planes of a Z32FS8 detile: the stencil plane's draw (texture unit 0 past the depth plane) marks its words
static uint32_t g_plane_tex[3];
static void detile_planes() {
    const std::vector<DrawRec> r = parse();
    for (const DrawRec& a : r) {
        if (!a.reg.count(kCtxCbColor0Base) || ((a.reg.at(kCtxCbColor0Base + 0x10) >> 8) & 7u) != kGcnImgNumUint) continue;
        const bool sten = ((rdu(ud64(a, kShSpiUserDataPs0) + 4) >> 20) & 0x3Fu) == kGcnImgFmt8;
        const uint64_t cb = uint64_t{a.reg.at(kCtxCbColor0Base)} << 8;
        const uint32_t pitch = (a.reg.at(kCtxCbColor0Base + 4) + 1u) * 8u;
        const uint32_t x0 = static_cast<uint32_t>(vtx(a, 1, 0, 0)), y0 = static_cast<uint32_t>(vtx(a, 1, 0, 1));
        const uint32_t x1 = static_cast<uint32_t>(vtx(a, 1, 3, 0)), y1 = static_cast<uint32_t>(vtx(a, 1, 3, 1));
        for (uint32_t i = 0; i < y1 - y0; ++i)
            for (uint32_t j = 0; j < x1 - x0; ++j) {
                const uint32_t v = zval(x0 + j, y0 + i) ^ (sten ? 1u << 31 : 0u);
                std::memcpy(&g_vram[cb + (uint64_t{i} * pitch + j) * 4u], &v, 4);
            }
    }
    (g_ring.clear(), g_ring_ran = 0);
}
static void reset() {
    (g_ring.clear(), g_ring_ran = 0), g_dma.clear();
    g_d->base.pipe_reason = nullptr, g_d->base.pipe_reason_val = FbDev::kPipeNoReasonVal;
    g_d->base.pipe_reason_sw = false;
}

// llvm-mc listing of GFX8 code (llvm-mc cannot disassemble GFX6/7); empty when it does not run
static std::string gfx8_disasm(const uint32_t* code, uint32_t n) {
    FILE* f = std::fopen("objs/host/bin/gcn_dis.txt", "w");
    if (!f) return {};
    for (uint32_t i = 0; i < n; ++i)
        std::fprintf(f, "0x%02x 0x%02x 0x%02x 0x%02x\n", code[i] & 0xFFu, code[i] >> 8 & 0xFFu, code[i] >> 16 & 0xFFu,
                     code[i] >> 24);
    std::fclose(f);
    FILE* pp = popen("llvm-mc -disassemble -arch=amdgcn -mcpu=gfx803 objs/host/bin/gcn_dis.txt 2>&1", "r");
    if (!pp) return {};
    std::string out;
    char buf[512];
    while (std::fgets(buf, sizeof buf, pp)) out += buf;
    pclose(pp);
    std::remove("objs/host/bin/gcn_dis.txt");
    return out;
}
// Every word decodes as an instruction: no invalid encodings, ends with s_endpgm
static bool disasm_clean(const std::string& s) {
    return s.find("s_endpgm") != std::string::npos && s.find("invalid") == std::string::npos &&
           s.find("warning") == std::string::npos && s.find("error") == std::string::npos;
}
static bool has(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }
// Destination register of the n-th instruction with mnemonic mn ("" when there is none)
static std::string dst_of(const std::string& a, const char* mn, unsigned n) {
    size_t p = 0;
    const std::string key = std::string("\t") + mn + " ";
    for (unsigned i = 0;; ++i) {
        p = a.find(key, p);
        if (p == std::string::npos) return {};
        p += key.size();
        if (i == n) return a.substr(p, a.find(',', p) - p);
    }
}
// Value in register k of the last MIMG address (llvm-mc lists the address base only): the source of the last move
// into it, or the register itself when another instruction wrote it last; empty when nothing wrote it
static std::string addr_src(const std::string& a, unsigned k) {
    const size_t im = a.rfind("\timage_");
    if (im == std::string::npos) return {};
    size_t p = a.find(", ", im) + 2;
    if (a[p] == 'v' && a[p + 1] == '[') ++p;
    const std::string reg = "v" + std::to_string(std::strtoul(a.c_str() + p + 1, nullptr, 10) + k);
    for (size_t e = im; e > 0;) { // lines backwards: "\t<mnemonic> <dst>, ..."
        const size_t l = a.rfind('\n', e - 1);
        const size_t ls = l == std::string::npos ? 0 : l + 1;
        const size_t sp = a.find(' ', ls);
        if (sp != std::string::npos && sp < e && a.compare(sp + 1, reg.size() + 1, reg + ",") == 0) {
            if (a.compare(ls, 15, "\tv_mov_b32_e32 ") != 0) return reg;
            const size_t q = sp + 1 + reg.size() + 2;
            return a.substr(q, a.find('\n', q) - q);
        }
        if (l == std::string::npos) break;
        e = l;
    }
    return {};
}

// FS (or VS) module that samples unit 0 of target t with op: s0 from varying 0, s1 an immediate
static S::Module tex_module(S::Stage stage, S::Op op, S::TexTarget t) {
    S::Module m;
    m.stage = stage;
    const uint32_t in = m.input(S::Sem::kGeneric, 0);
    const uint32_t o = m.output(stage == S::Stage::kVertex ? S::Sem::kPosition : S::Sem::kColor, 0), r = m.temp();
    m.sampler(0, t, op == S::Op::kTxf ? S::TexRet::kInt : S::TexRet::kFloat);
    const uint32_t imm = op == S::Op::kTxs || op == S::Op::kTxf ? m.imm_u(1, 0, 0, 0) : m.imm_f(0.5f, 0.25f, 0, 0);
    S::Src s0 = S::isrc(in);
    if (op == S::Op::kTxs) s0 = S::msrc(imm);
    if (op == S::Op::kTxf) {
        m.emit(S::Op::kF2I, S::rdst(r), S::isrc(in));
        s0 = S::rsrc(r);
    }
    const bool s1 = op == S::Op::kTxl || op == S::Op::kTxb || op == S::Op::kTxf;
    S::Inst& i = m.emit(op, S::rdst(r), s0, s1 ? S::msrc(imm) : S::Src{});
    i.unit = 0, i.target = t;
    m.emit(S::Op::kMov, S::odst(o), S::rsrc(r));
    return m;
}

// TG4 (component 1, the shadow cube array reference in s1.y), LODQ or TXD (ddx, ddy from inputs 1 and 2) on target t
static S::Module tex3_module(S::Stage stage, S::Op op, S::TexTarget t) {
    S::Module m;
    m.stage = stage;
    const uint32_t in = m.input(S::Sem::kGeneric, 0), dx = m.input(S::Sem::kGeneric, 1), dy = m.input(S::Sem::kGeneric, 2);
    const uint32_t o = m.output(stage == S::Stage::kVertex ? S::Sem::kPosition : S::Sem::kColor, 0), r = m.temp();
    m.sampler(0, t, S::TexRet::kFloat);
    S::Src s1, s2;
    if (op == S::Op::kTg4)
        s1 = S::msrc(t == S::TexTarget::kShadowCubeArray ? m.imm_f(0.0f, 0.375f, 0, 0) : m.imm_u(1, 0, 0, 0));
    if (op == S::Op::kTxd) s1 = S::isrc(dx), s2 = S::isrc(dy);
    S::Inst& i = m.emit(op, S::rdst(r), S::isrc(in), s1, s2);
    i.unit = 0, i.target = t;
    m.emit(S::Op::kMov, S::odst(o), S::rsrc(r));
    return m;
}

// Runs seeds 1..n of generated programs (GCN_CG_DUMP=seed lists one, GCN_CG_REDUCE=1 shrinks a mismatch first)
static bool cg_suite(const char* name, uint32_t seeds, void (*cfg)(uint32_t, cgcheck::Opts&), cgcheck::Stats& st) {
    st = cgcheck::Stats{};
    uint32_t ok = 0, n = 0;
    const char* one = std::getenv("GCN_CG_DUMP");
    const char* only = std::getenv("GCN_CG_SUITE");
    if (only && std::strcmp(only, name) != 0) return true;
    for (uint32_t seed = one ? static_cast<uint32_t>(std::atoi(one)) : 1u; seed <= seeds; ++seed) {
        cgcheck::Opts o;
        cfg(seed, o);
        cgcheck::Gen g(seed, o);
        if (!g.build()) continue;
        ++n;
        cgcheck::Result r = cgcheck::run(g.m, seed);
        if (one && std::getenv("GCN_CG_REDUCE") && !r.match) {
            for (bool again = true; again;) { // drop instructions and structures while the mismatch stays
                again = false;
                for (uint32_t i = 0; i < g.m.code.size(); ++i) {
                    const S::Op op = g.m.code[i].op;
                    if (op == S::Op::kElse || op == S::Op::kEndIf || op == S::Op::kEndLoop) continue;
                    S::Module t = cgcheck::clone(g.m, i, cgcheck::struct_end(g.m, i));
                    if (!S::validate(t, nullptr)) continue;
                    const cgcheck::Result r2 = cgcheck::run(t, seed);
                    if (r2.compiled && r2.ran && !r2.match) g.m = cgcheck::clone(t, ~0u), again = true, --i;
                }
            }
            r = cgcheck::run(g.m, seed);
        }
        if (one) {
            std::vector<char> t(1u << 20);
            S::dump(g.m, t.data(), t.size());
            GcnShaderProg pg;
            GcnPipeShader mt;
            GcnCgOpts co;
            co.exp_f32 = true;
            gcn_compile_pipe_shader(GcnGen::kVi, g.m, pg, mt, co);
            std::printf("%s\n%s\n%s\n", t.data(), gfx8_disasm(pg.code.data(), pg.count).c_str(), r.why.c_str());
            return false;
        }
        st.add(r);
        if (r.match) ++ok;
        else if (n - ok <= 5) std::printf("%s seed %u: %s\n", name, seed, r.why.c_str());
    }
    std::printf("%s: %u/%u (scratch %u, max %u VGPRs %u SGPRs %u dwords %u B/lane%s; sum %llu VGPRs %llu dwords, "
                "%llu of %llu executed are moves)\n", name, ok, n, st.scratch, st.max_v, st.max_s, st.max_dw,
                st.max_scratch, st.long_jumps ? ", long jumps" : "", static_cast<unsigned long long>(st.sum_v),
                static_cast<unsigned long long>(st.sum_dw), static_cast<unsigned long long>(st.movs),
                static_cast<unsigned long long>(st.steps));
    return n == seeds && ok == n;
}

#include "gcn_cs_check.h"
#include "gcn_tess_check.h"
#include "gcn_fp64_check.h"
#include "gcn_ird_geo.h"
#include "gcn_ird_fs.h"
// The GPU runs the dispatches queued so far (uploads through image_store), then the ring starts empty
static bool gpu_run() {
    std::string e;
    const bool ok = cs_run_ring(e);
    if (!ok) std::printf("gpu_run: %s\n", e.c_str());
    (g_ring.clear(), g_ring_ran = 0);
    return ok;
}

// PA_SC_MODE_CNTL_1 as radeonsi on GFX7 (Kabini: 2 pipes): no OUT_OF_ORDER_PRIMITIVE_ENABLE, FORCE_EOV_CNTDWN and
// _REZ, WALK_SIZE for linear targets, WALK_FENCE for tiled; POS_W_FLOAT only with a perspective barycentric pair
static void msaa_regs_cg() {
    CHECK(gcn_sc_mode_cntl1(2u, true, false) == 0x760201A5u && gcn_sc_mode_cntl1(2u, false, false) == 0x760201ACu &&
          gcn_sc_mode_cntl1(8u, false, true) == 0x760301BCu && !(gcn_sc_mode_cntl1(4u, true, true) & 1u << 27));
    S::Module fm;
    fm.stage = S::Stage::kFragment;
    const uint32_t g0 = fm.input(S::Sem::kGeneric, 0, S::Interp::kNoPerspective), fc = fm.input(S::Sem::kFragCoord);
    const uint32_t c0 = fm.output(S::Sem::kColor, 0);
    fm.emit(S::Op::kMov, S::odst(c0, 3), S::isrc(g0));
    fm.emit(S::Op::kMov, S::odst(c0, 0xC), S::isrc(fc, S::swz(0, 0, 3, 3)));
    GcnCgOpts o;
    o.col_fmt = kGcnSpi32Abgr;
    GcnShaderProg pg;
    GcnPipeShader mt;
    CHECK(gcn_compile_pipe_shader(GcnGen::kCik, fm, pg, mt, o) && mt.ps_input_ena == (2u | 1u << 5 | 0xFu << 8));
}

// Sample shading code on the emulator: v_interp from plane equations at the barycentrics of the input VGPRs that
// SPI_PS_INPUT_ENA lays out (affine in the pixel position, so quad differences are exact); InterpO / InterpS /
// InterpC, inputs at the sample, kSampleId, kSamplePos (FragCoord.y upward), kSampleMask in and out
static void sample_shading_cg() {
    S::Module fm;
    fm.stage = S::Stage::kFragment;
    const uint32_t g0 = fm.input(S::Sem::kGeneric, 0), g1 = fm.input(S::Sem::kGeneric, 1, S::Interp::kNoPerspective);
    const uint32_t g2 = fm.input(S::Sem::kGeneric, 2), sid = fm.input(S::Sem::kSampleId), spos = fm.input(S::Sem::kSamplePos);
    const uint32_t smi = fm.input(S::Sem::kSampleMask);
    fm.inputs[g2].centroid = true;
    const uint32_t c0 = fm.output(S::Sem::kColor, 0), c1 = fm.output(S::Sem::kColor, 1), mo = fm.output(S::Sem::kSampleMask);
    const uint32_t off = fm.imm_f(0.25f, -0.375f, 0, 0), s3 = fm.imm_u(3, 0, 0, 0), keep = fm.imm_u(5, 0, 0, 0);
    const uint32_t t = fm.temp();
    fm.emit(S::Op::kInterpO, S::rdst(t, 1), S::isrc(g0), S::msrc(off));
    fm.emit(S::Op::kInterpS, S::rdst(t, 2), S::isrc(g0), S::msrc(s3));
    fm.emit(S::Op::kInterpC, S::rdst(t, 4), S::isrc(g1));
    fm.emit(S::Op::kMov, S::rdst(t, 8), S::isrc(g2));
    fm.emit(S::Op::kMov, S::odst(c0), S::rsrc(t));
    fm.emit(S::Op::kMov, S::odst(c1, 1), S::isrc(sid));
    fm.emit(S::Op::kMov, S::odst(c1, 6), S::isrc(spos, S::swz(0, 0, 1, 1)));
    fm.emit(S::Op::kMov, S::odst(c1, 8), S::isrc(smi, S::swz(0, 0, 0, 0)));
    fm.emit(S::Op::kAnd, S::odst(mo, 1), S::isrc(smi), S::msrc(keep));
    CHECK(S::per_sample(fm));
    GcnCgOpts o;
    o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr | kGcnSpi32Abgr << 4, o.raster = kGcnFsPerSample, o.samples = 4;
    GcnShaderProg pg;
    GcnPipeShader mt;
    const bool built = gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o);
    // persp and linear sample (the inputs), persp center (InterpO / InterpS), linear centroid (InterpC), POS,
    // ANCILLARY, SAMPLE_COVERAGE
    CHECK(built && mt.ps_input_ena == (1u | 2u | 1u << 4 | 1u << 6 | 0xFu << 8 | 1u << 13 | 1u << 14) && mt.writes_mask &&
          mt.interp_sample && mt.per_sample && mt.samples == 4u);
    GcnShaderProg p2;
    GcnPipeShader m2;
    CHECK(gcn_compile_pipe_shader(GcnGen::kCik, fm, p2, m2, o) && gcn_compile_pipe_shader(GcnGen::kSi, fm, p2, m2, o));
    if (!built) return;
    static constexpr uint8_t kInVgprs[16] = {2, 2, 2, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    auto at = [&](uint32_t bit) {
        uint32_t n = 0;
        for (uint32_t k = 0; k < bit; ++k) n += (mt.ps_input_ena >> k & 1u) ? kInVgprs[k] : 0u;
        return n;
    };
    // barycentrics: kind 0 perspective, 1 linear, affine in the position
    auto bary = [](int kind, int k, float x, float y) {
        static const float c[2][2][3] = {{{0.1f, 0.03f, 0.02f}, {0.2f, -0.01f, 0.04f}}, {{0.3f, 0.05f, -0.02f}, {0.15f, 0.01f, 0.03f}}};
        return c[kind][k][0] + c[kind][k][1] * x + c[kind][k][2] * y;
    };
    const float (*sp)[2] = P::sample_positions(4);
    GcnEmu e;
    e.code.assign(pg.code.data(), pg.code.data() + pg.count);
    e.mem.assign(0x1000, 0);
    e.planes = true;
    // partly covered quads: the exports carry the starting pixels without the helper lanes s_wqm adds
    constexpr uint64_t kLive = 0xF0F1F2F4F8F9FAFCull;
    e.exec = kLive;
    for (int a = 0; a < 3; ++a)
        for (int c = 0; c < 4; ++c) e.plane[a][c][0] = 1.0f + a + c * 0.5f, e.plane[a][c][1] = 2.0f + c, e.plane[a][c][2] = -1.5f + a;
    e.s[4] = GcnEmu::u(16.0f), e.s[5] = GcnEmu::u(-1.0f); // FragCoord.y = 16 - row
    auto px = [](int l) { return float((l >> 2 & 7) * 2 + (l & 1)); };
    auto py = [](int l) { return float((l >> 5) * 2 + (l >> 1 & 1)); };
    auto sample = [](int l) { return (l >> 2) & 3; };
    for (int l = 0; l < 64; ++l) {
        const float x = px(l), y = py(l), sx = x + sp[sample(l)][0] - 0.5f, sy = y + sp[sample(l)][1] - 0.5f;
        for (int k = 0; k < 2; ++k) {
            e.V(at(0) + k, l) = GcnEmu::u(bary(0, k, sx, sy));
            e.V(at(1) + k, l) = GcnEmu::u(bary(0, k, x, y));
            e.V(at(4) + k, l) = GcnEmu::u(bary(1, k, sx, sy));
            e.V(at(6) + k, l) = GcnEmu::u(bary(1, k, x + 0.125f, y - 0.0625f)); // a centroid
        }
        e.V(at(8), l) = GcnEmu::u(x + sp[sample(l)][0]), e.V(at(9), l) = GcnEmu::u(y + sp[sample(l)][1]);
        e.V(at(10), l) = GcnEmu::u(0.5f), e.V(at(11), l) = GcnEmu::u(1.0f);
        e.V(at(13), l) = static_cast<uint32_t>(sample(l)) << 8 | 0x7u;
        e.V(at(14), l) = l & 1 ? 0xBu : 0xFu;
    }
    bool v = e.run() && e.exports.size() == 3u;
    const GcnEmu::Export *x0 = nullptr, *x1 = nullptr, *xz = nullptr;
    for (const auto& x : e.exports) (x.target == 0 ? x0 : x.target == 1 ? x1 : x.target == 8 ? xz : x0) = &x;
    v = v && x0 && x1 && xz && xz->en == 0xCu && xz->compr;
    for (const auto& x : e.exports) v = v && x.exec == kLive;
    auto pl = [&](int a, int c, int kind, float x, float y) {
        return e.plane[a][c][0] + e.plane[a][c][1] * bary(kind, 0, x, y) + e.plane[a][c][2] * bary(kind, 1, x, y);
    };
    auto near = [](uint32_t got, float want) { return std::fabs(GcnEmu::f(got) - want) < 1e-4f; };
    for (int l = 0; v && l < 64; ++l) {
        if (!(kLive >> l & 1u)) continue;
        const float x = px(l), y = py(l);
        const int s = sample(l);
        const uint32_t mask = (l & 1 ? 0xBu : 0xFu) & (1u << s);
        v = near(x0->val[0][l], pl(0, 0, 0, x + 0.25f, y + 0.375f)) &&
            near(x0->val[1][l], pl(0, 1, 0, x + sp[3][0] - 0.5f, y + sp[3][1] - 0.5f)) &&
            near(x0->val[2][l], pl(1, 2, 1, x + 0.125f, y - 0.0625f)) &&
            near(x0->val[3][l], pl(2, 3, 0, x + sp[s][0] - 0.5f, y + sp[s][1] - 0.5f)) &&
            x1->val[0][l] == static_cast<uint32_t>(s) && near(x1->val[1][l], sp[s][0]) && near(x1->val[2][l], 1.0f - sp[s][1]) &&
            x1->val[3][l] == mask && (xz->val[1][l] & 0xFFFFu) == (mask & 5u);
        if (!v) std::printf("sample shading lane %d: %g %g %g %g / %u %g %g %u / %u\n", l, GcnEmu::f(x0->val[0][l]),
                            GcnEmu::f(x0->val[1][l]), GcnEmu::f(x0->val[2][l]), GcnEmu::f(x0->val[3][l]), x1->val[0][l],
                            GcnEmu::f(x1->val[1][l]), GcnEmu::f(x1->val[2][l]), x1->val[3][l], xz->val[1][l]);
    }
    if (!v) std::printf("sample shading: %s\n", e.err.c_str());
    CHECK(v);
    // single-sampled: InterpS keeps the input, the inputs at the center or the centroid (g2)
    o.raster = 0, o.samples = 0;
    CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) &&
          mt.ps_input_ena == (2u | 4u | 1u << 5 | 1u << 6 | 0xFu << 8 | 1u << 13 | 1u << 14));
}

// GCN_IRD=<file.ird>: compiles one stage recorded by tmp/piglit-host/ir_dump.cc and prints its IR (debugging)
static int ird_compile(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return 2;
    std::vector<uint8_t> r(1u << 20);
    r.resize(std::fread(r.data(), 1, r.size(), f));
    std::fclose(f);
    uint32_t stage, n;
    std::memcpy(&stage, &r[4], 4), std::memcpy(&n, &r[8], 4);
    S::Module m;
    if (!S::deserialize(&r[12], n, m)) return std::printf("deserialize failed\n"), 1;
    std::vector<char> txt(1u << 20);
    txt.resize(S::dump(m, txt.data(), txt.size()));
    std::printf("%.*s\n", static_cast<int>(txt.size()), txt.data());
    GcnShaderProg pg;
    GcnPipeShader mt;
    const bool ok = gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt);
    std::printf("stage %u compile %s\n", stage, ok ? "ok" : "FAILED");
    if (ok && std::getenv("GCN_IRD_LIST")) std::printf("%s", gfx8_disasm(pg.code.data(), pg.count).c_str());
    return ok ? 0 : 1;
}

// GCN_IRD_DIFF=<dir>: every fragment stage recorded by tmp/piglit-host/ir_dump.cc (PH_IR_DUMP) with up to two
// interpolated inputs and colour 0 only on the GFX8 emulator against the interpreter with the recorded constants
// (cgcheck; textures, storage buffers and constant buffers besides the default through fsres), then the recorded
// pipelines with tessellation or a geometry shader (irdgeo); one line per record
static int ird_diff(const char* dir) {
    FILE* ix = std::fopen((std::string(dir) + "/index.txt").c_str(), "r");
    if (!ix) return std::printf("no %s/index.txt\n", dir), 2;
    uint32_t n = 0, ok = 0, bad = 0, skipped = 0;
    char line[8192];
    while (std::fgets(line, sizeof line, ix)) {
        char hash[32], test[8000] = "";
        unsigned stage = 0;
        if (std::sscanf(line, "%31s %u %7999s", hash, &stage, test) < 2 || stage != 1u) continue;
        FILE* f = std::fopen((std::string(dir) + "/" + hash + ".ird").c_str(), "rb");
        if (!f) continue;
        std::vector<uint8_t> r;
        uint8_t buf[65536];
        for (size_t k; (k = std::fread(buf, 1, sizeof buf, f)) > 0;) r.insert(r.end(), buf, buf + k);
        std::fclose(f);
        ++n;
        auto rd = [&](size_t at) { uint32_t v = 0; if (at + 4 <= r.size()) std::memcpy(&v, &r[at], 4); return v; };
        const uint32_t wn = rd(8);
        S::Module m;
        const char* why = nullptr;
        if (r.size() < 12u + wn || !S::deserialize(&r[12], wn, m)) why = "deserialize";
        std::vector<uint8_t> cb;
        size_t at = 12u + wn;
        const uint32_t ncb = rd(at);
        at += 4;
        for (uint32_t i = 0; i < ncb && !why; ++i) {
            const uint32_t binding = rd(at), bytes = rd(at + 4);
            at += 8;
            if (at + bytes > r.size()) why = "record";
            else if (binding == 0) cb.assign(r.begin() + static_cast<long>(at), r.begin() + static_cast<long>(at + bytes));
            at += bytes;
        }
        uint32_t interp_in = 0;
        if (!why)
            for (const S::Io& io : m.inputs) {
                if (io.sem != S::Sem::kGeneric && io.sem != S::Sem::kColor) why = "input kind";
                ++interp_in;
            }
        if (!why && interp_in > 2) why = "inputs";
        if (!why && (m.outputs.size() != 1 || m.outputs[0].sem != S::Sem::kColor || m.outputs[0].index != 0)) why = "outputs";
        // textures, storage buffers, constant buffers: gpu::sw's sampling and storage against the emulator's
        bool ubos = false;
        for (const S::ConstBuf& c : m.cbufs) ubos |= c.binding != 0;
        if (!why && (!m.samplers.empty() || !m.sbufs.empty() || ubos) && m.images.empty() && !m.shared_bytes) {
            irdgeo::Rec rec;
            bool skip = false;
            uint32_t vals = 0;
            std::string w;
            const bool good = irdgeo::load(std::string(dir) + "/" + hash + ".ird", rec) && fsres::run(rec, n, w, skip, vals);
            if (skip) {
                ++skipped;
                std::printf("skip %s %s %s\n", w.c_str(), hash, test);
                continue;
            }
            good ? ++ok : ++bad;
            std::printf("%s resources %s %s (%u values)%s%s\n", good ? "match" : "MISMATCH", hash, test, vals, good ? "" : ": ",
                        good ? "" : w.c_str());
            continue;
        }
        if (!why && (!m.samplers.empty() || !m.images.empty() || !m.sbufs.empty() || m.shared_bytes)) why = "resources";
        if (!why)
            for (const S::ConstBuf& c : m.cbufs) why = c.binding ? "constant buffers" : why;
        if (why) {
            ++skipped;
            std::printf("skip %s %s %s\n", why, hash, test);
            continue;
        }
        const cgcheck::Result res = cgcheck::run(m, n, &cb);
        const bool good = res.compiled && res.ran && res.match;
        good ? ++ok : ++bad;
        std::printf("%s %s %s%s%s\n", good ? "match" : "MISMATCH", hash, test, good ? "" : ": ", good ? "" : res.why.c_str());
    }
    std::fclose(ix);
    std::printf("ird diff: %u fragment records, %u match, %u mismatch, %u not fed\n", n, ok, bad, skipped);
    uint32_t pn = 0, pok = 0, pbad = 0, pskip = 0;
    irdgeo::diff_pipelines(dir, pn, pok, pbad, pskip);
    std::printf("ird diff: %u pipelines with tessellation or a geometry shader, %u match, %u mismatch, %u not run\n", pn,
                pok, pbad, pskip);
    return bad != 0 || pbad != 0;
}

// kVoteAny over the lanes of exec in either half of the wave; kHelper true in the lanes s_wqm adds (seen through
// a horizontal derivative in the live pixel of a quad)
// hw_fence / hw_fence_passed: a token that passes once the queued work finished with its caches flushed, without a wait
static void fence_tests() {
    GcnDev* d = g_d;
    FbDev* fb = &d->base;
    // textures and targets in gpu-srv's memory cannot be drawn with (bo_mem): creating one fails instead
    CHECK(fb->pipe_tex_vram);
    CHECK(fb->hw_fence && fb->hw_fence_passed);
    if (!fb->hw_fence || !fb->hw_fence_passed) return;
    auto* wb = reinterpret_cast<volatile uint32_t*>(d->wb_va);
    const GcnGen gen0 = d->gen;
    for (GcnGen gen : {GcnGen::kSi, GcnGen::kCik, GcnGen::kVi}) {
        d->gen = gen;
        const uint32_t idles = d->idles;
        const size_t syncs = g_syncs.size();
        gcn_ring_emit(d, pm4_type2()); // queued work
        const size_t at = g_ring.size();
        const uint64_t t = fb->hw_fence(fb);
        CHECK(t && t == d->fence_seq && d->idles == idles && d->fence_wptr == d->ring_wptr);
        // amdgpu's gfx fences: SURFACE_SYNC with the TC actions on GFX6, the EOP's TC actions (and TC_WB on GFX8) from
        // GFX7 on after a first EOP with seq - 1
        uint32_t eops = 0, last = 0, cntl = 0;
        for (size_t i = at; i < g_ring.size(); ++i)
            if (g_ring[i] == pm4_type3(kPm4EventWriteEop, 5u) && i + 5 < g_ring.size() &&
                g_ring[i + 2] == static_cast<uint32_t>(d->wb_mc + kWbFenceIdx * 4u))
                ++eops, cntl = g_ring[i + 1], last = g_ring[i + 4], i += 5;
        const uint32_t tc = gen == GcnGen::kSi ? 0u : (1u << 16 | 1u << 17 | (gen == GcnGen::kVi ? 1u << 15 : 0u));
        CHECK(eops == (gen == GcnGen::kSi ? 1u : 2u) && last == static_cast<uint32_t>(t) &&
              cntl == (kEventCacheFlushAndInvTs | kEventIdxEop << 8 | tc));
        CHECK((gen == GcnGen::kSi) == (g_syncs.size() == syncs + 1u) &&
              (gen != GcnGen::kSi || (g_syncs.back().second & kCoherAll) == kCoherAll));
        // nothing queued since: the same token, no packets
        const size_t n = g_ring.size();
        CHECK(fb->hw_fence(fb) == t && g_ring.size() == n);
        wb[kWbFenceIdx] = static_cast<uint32_t>(t - 1u);
        CHECK(!fb->hw_fence_passed(fb, t) && fb->hw_fence_passed(fb, t - 1u));
        wb[kWbFenceIdx] = static_cast<uint32_t>(t);
        CHECK(fb->hw_fence_passed(fb, t));
    }
    // "set fences 0": the hooks go after an idle wait, so no token is pending; 1 brings them back
    const uint32_t idles = d->idles;
    CHECK(hw_set_hook(fb, "fences", 6, 0u) && !fb->hw_fence && !fb->hw_fence_passed && d->idles == idles + 1u);
    CHECK(hw_set_hook(fb, "fences", 6, 1u) && fb->hw_fence == gcn_fence && fb->hw_fence_passed == gcn_fence_passed);
    // a ring that is down has no fence: gpu-srv waits for idle (hw_lost holds the rest)
    d->ring_ready = false;
    CHECK(fb->hw_fence(fb) == 0u);
    d->ring_ready = true, d->gen = gen0;
}

static void vote_helper_tests() {
    S::Module vm;
    vm.stage = S::Stage::kVertex;
    const uint32_t vid = vm.input(S::Sem::kVertexId, 0, S::Interp::kSmooth, 1);
    const uint32_t opos = vm.output(S::Sem::kPosition), og = vm.output(S::Sem::kGeneric, 0);
    const uint32_t t = vm.temp();
    vm.emit(S::Op::kIEq, S::rdst(t, 1), S::isrc(vid), S::msrc(vm.imm_u(37, 37, 37, 37)));
    vm.emit(S::Op::kVoteAny, S::rdst(t, 2), S::rsrc(t, S::swz(0, 0, 0, 0)));
    vm.emit(S::Op::kMov, S::odst(og), S::rsrc(t, S::swz(1, 1, 1, 1)));
    vm.emit(S::Op::kMov, S::odst(opos), S::msrc(vm.imm_f(0, 0, 0, 1)));
    GcnShaderProg pg;
    GcnPipeShader mt;
    bool ok = gcn_compile_pipe_shader(GcnGen::kVi, vm, pg, mt) && gcn_compile_pipe_shader(GcnGen::kCik, vm, pg, mt) &&
              gcn_compile_pipe_shader(GcnGen::kSi, vm, pg, mt);
    CHECK(ok);
    ok = ok && gcn_compile_pipe_shader(GcnGen::kVi, vm, pg, mt);
    // lane l has vertex 37 + l - base: lane (37 - base) votes
    auto vote = [&](uint64_t exec, uint32_t base, bool want) {
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        e.exec = exec;
        for (int l = 0; l < 64; ++l) e.V(0, l) = 37u + uint32_t(l) - base;
        if (!e.run()) return false;
        for (const auto& x : e.exports)
            if (x.target == 32u)
                for (int l = 0; l < 64; ++l)
                    if ((exec >> l & 1u) && x.val[0][l] != (want ? ~0u : 0u)) return false;
        return true;
    };
    CHECK(ok && vote(~0ull, 5, true) && vote(~0ull, 50, true) && vote(~0ull & ~(1ull << 50), 50, false) &&
          vote(0xFFFFFFFFull, 50, false) && vote(~0ull << 32, 50, true) && vote(~0ull << 32, 5, false) &&
          vote(~0ull, 100, false));
    S::Module fm;
    fm.stage = S::Stage::kFragment;
    const uint32_t hi = fm.input(S::Sem::kHelper, 0, S::Interp::kFlat, 1), fo = fm.output(S::Sem::kColor);
    const uint32_t h = fm.temp();
    fm.emit(S::Op::kSel, S::rdst(h), S::isrc(hi, S::swz(0, 0, 0, 0)), S::msrc(fm.imm_f(1, 1, 1, 1)), S::msrc(fm.imm_f(0, 0, 0, 0)));
    fm.emit(S::Op::kDdx, S::odst(fo), S::rsrc(h));
    ok = gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt);
    CHECK(ok && !mt.num_params);
    if (ok) {
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        constexpr uint64_t kLive = 0x1111111111111111ull | 0xF0ull; // the top left pixel of each quad, quad 1 whole
        e.exec = kLive;
        ok = e.run();
        const GcnEmu::Export* x0 = nullptr;
        for (const auto& x : e.exports) x0 = x.target == 0u ? &x : x0;
        ok = ok && x0;
        for (int l = 0; ok && l < 64; ++l)
            if (kLive >> l & 1u) { // FP16 pairs (SPI_SHADER_FP16_ABGR): red in the low half
                const uint32_t want = (l >> 2) == 1 ? 0u : 0x3C00u;
                ok = x0->compr ? (x0->val[0][l] & 0xFFFFu) == want : GcnEmu::f(x0->val[0][l]) == (want ? 1.0f : 0.0f);
            }
        if (!ok) std::printf("helper: %s %zu exports, lane 0 %g lane 4 %g\n", e.err.c_str(), e.exports.size(),
                             x0 ? GcnEmu::f(x0->val[0][0]) : -1.0f, x0 ? GcnEmu::f(x0->val[0][4]) : -1.0f);
        CHECK(ok);
    }
    // fine derivatives (kPipeFeat2FineDerivatives): ddx within the pixel's own row of its quad, ddy within its column
    {
        S::Module dm;
        dm.stage = S::Stage::kFragment;
        const uint32_t di = dm.input(S::Sem::kGeneric, 0), dout = dm.output(S::Sem::kColor), dt = dm.temp();
        dm.emit(S::Op::kDdx, S::rdst(dt, 1), S::isrc(di, S::swz(0, 0, 0, 0)));
        dm.emit(S::Op::kDdy, S::rdst(dt, 2), S::isrc(di, S::swz(0, 0, 0, 0)));
        dm.emit(S::Op::kMov, S::rdst(dt, 12), S::msrc(dm.imm_f(0, 0, 0, 1)));
        dm.emit(S::Op::kMov, S::odst(dout), S::rsrc(dt));
        bool dok = gcn_compile_pipe_shader(GcnGen::kVi, dm, pg, mt);
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        auto v = [](int l) { return static_cast<float>((l * l) % 13 + l); }; // no two rows or columns alike
        for (int l = 0; l < 64; ++l) e.interp[0][0][l] = v(l), e.interp[1][0][l] = e.interp[2][0][l] = 0.0f;
        dok = dok && e.run();
        const GcnEmu::Export* x0 = nullptr;
        for (const auto& x : e.exports) x0 = x.target == 0u ? &x : x0;
        dok = dok && x0;
        auto half = [](uint32_t h) {
            const int ex = static_cast<int>(h >> 10 & 31u);
            const float m = ex ? 1.0f + static_cast<float>(h & 1023u) / 1024.0f : static_cast<float>(h & 1023u) / 1024.0f;
            return (h & 0x8000u ? -1.0f : 1.0f) * std::ldexp(m, ex ? ex - 15 : -14);
        };
        for (int l = 0; dok && l < 64; ++l) {
            const int q = l & ~3, i = l & 3;
            const float dx = v(q + (i | 1)) - v(q + (i & ~1)), dy = v(q + (i | 2)) - v(q + (i & ~2));
            const float gx = x0->compr ? half(x0->val[0][l] & 0xFFFFu) : GcnEmu::f(x0->val[0][l]);
            const float gy = x0->compr ? half(x0->val[0][l] >> 16) : GcnEmu::f(x0->val[1][l]);
            if (gx != dx || gy != dy) std::printf("fine derivatives: lane %d %g %g, want %g %g\n", l, gx, gy, dx, dy), dok = false;
        }
        CHECK(dok);
    }
    abi::PipeCaps pc{};
    pipe_caps_hook(&g_d->base, pc);
    constexpr uint32_t kNew = abi::kPipeFeat2GroupVote | abi::kPipeFeat2HelperInput | abi::kPipeFeat2FloatExchange;
    CHECK((pc.features2 & kNew) == kNew);
}

int main() {
    g_cs_tex_fmt = fsres::tex_fmt;
    if (const char* ird = std::getenv("GCN_IRD")) return ird_compile(ird);
    auto* d = new GcnDev{};
    g_d = d;
    FbDev* fb = &d->base;
    // HTILE is the default; the depth tests up to its own block cover the layout without it (the hiz switch off)
    CHECK(d->hiz);
    d->hiz = false;
    P::State st;
    P::Draw dr;
    dr.count = 3;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "no command ring"));
    d->ring_ready = true;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "program pair"));
    GcnPipeShader vs{}, fs{};
    st.vs = reinterpret_cast<P::Shader*>(&vs), st.fs = reinterpret_cast<P::Shader*>(&fs);
    dr.prim = abi::PipePrim::kTriangles;
    dr.indexed = true, st.ib.index_bytes = 3;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "index size", 3));
    dr.indexed = false;
    fs.tex_mask = 1;
    st.tex[1][0].tex.fmt = abi::PipeFmt::kB8G8R8A8Unorm, st.tex[1][0].tex.mem = {0x1000, 4096};
    st.tex[1][0].tex.width = st.tex[1][0].tex.height = 32;
    st.tex[1][0].tex.target = abi::PipeTexTarget::k2DMS, st.tex[1][0].tex.samples = 4;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "multisampled texture layout", 0));
    st.tex[1][0].tex.samples = 1;
    // Texel buffers: typed buffer formats, a component-aligned base, at most kGcnMaxTexelBuffer elements
    st.tex[1][0].tex.target = abi::PipeTexTarget::kBuffer;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) &&
          why(*d, "texel buffer format", pipe_ev(abi::PipeFmt::kB8G8R8A8Unorm)));
    st.tex[1][0].tex.fmt = abi::PipeFmt::kR32G32Float, st.tex[1][0].tex.mem.vram = 0x1002;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "texel buffer alignment", 0));
    st.tex[1][0].tex.mem.vram = 0x1004, st.tex[1][0].tex.width = kGcnMaxTexelBuffer + 1u;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "texel buffer size", kGcnMaxTexelBuffer + 1u));
    st.tex[1][0].tex.width = 32;
    for (abi::PipeFmt f : {abi::PipeFmt::kR32G32Float, abi::PipeFmt::kR32G32B32Float, abi::PipeFmt::kR8Snorm,
                           abi::PipeFmt::kR16G16B16A16Sint, abi::PipeFmt::kR10G10B10A2Unorm}) {
        st.tex[1][0].tex.fmt = f;
        CHECK(pipe_draw_supported_hook(fb, st, dr));
    }
    st.tex[1][0].tex.fmt = abi::PipeFmt::kB8G8R8A8Unorm, st.tex[1][0].tex.mem.vram = 0x1000;
    for (abi::PipeTexTarget t : {abi::PipeTexTarget::kRect, abi::PipeTexTarget::k1DArray, abi::PipeTexTarget::k2DArray, abi::PipeTexTarget::kCube,
                                 abi::PipeTexTarget::kCubeArray, abi::PipeTexTarget::k3D}) {
        st.tex[1][0].tex.target = t;
        CHECK(pipe_draw_supported_hook(fb, st, dr));
    }
    st.tex[1][0].tex.target = abi::PipeTexTarget::k2D;
    CHECK(pipe_draw_supported_hook(fb, st, dr));
    // 32 units per stage: 16 sampled images and storage image reads, texel buffers or input attachments beyond them;
    // units 16..31 sit after the fixed descriptors of the table (SGPR-offset loads on SI / CIK)
    fs.tex_mask = 1u << 31, st.tex[1][31] = st.tex[1][0];
    CHECK(kPipeMaxUnits == 32u && pipe_draw_supported_hook(fb, st, dr));
    CHECK(gcn_tex_dw(15) == 180u && gcn_tex_dw(16) == kGcnTexHighDw && gcn_tex_dw(31) + 12u == kGcnTexTableDw &&
          kGcnScratchDescDw == 192u);
    fs.tex_mask = 1u, st.tex[1][31] = P::TexBinding{};
    // a unit past 16: its T# and S# load from the high part of the table, an SGPR offset (s_mov literal) on SI / CIK,
    // the SMEM 20-bit offset on VI
    {
        S::Module hm = tex_module(S::Stage::kFragment, S::Op::kTex, S::TexTarget::k2D);
        hm.samplers.clear();
        hm.sampler(20, S::TexTarget::k2D);
        for (S::Inst& i : hm.code)
            if (i.op == S::Op::kTex) i.unit = 20;
        const uint32_t tb = gcn_tex_dw(20) * 4u;
        for (GcnGen gen : {GcnGen::kSi, GcnGen::kCik, GcnGen::kVi}) {
            GcnShaderProg hp;
            GcnPipeShader hmeta;
            const bool ok = gcn_compile_pipe_shader(gen, hm, hp, hmeta);
            bool t_off = false, s_off = false;
            for (uint32_t k = 0; ok && k + 1 < hp.count; ++k) {
                const uint32_t w = hp.code[k], nx = hp.code[k + 1];
                const bool hit = gen == GcnGen::kVi ? (w >> 26) == 0x30u && (w >> 17 & 1u) : (w >> 23) == 0x17Du && (w & 0xFFu) == 0xFFu;
                t_off |= hit && nx == tb, s_off |= hit && nx == tb + 32u;
            }
            CHECK(ok && (hmeta.tex_mask >> 20 & 1u) && t_off && s_off);
        }
    }
    // Linear textures sample level 0 only: mip filtering over more levels and other base levels decline
    st.tex[1][0].tex.levels = 3;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "mipmapped linear texture", 0));
    st.tex[1][0].samp.mip = abi::PipeMipFilter::kNone;
    CHECK(pipe_draw_supported_hook(fb, st, dr));
    st.tex[1][0].tex.base_level = 1;
    CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "mipmapped linear texture", 0));
    st.tex[1][0].tex.base_level = 0, st.tex[1][0].tex.levels = 1, st.tex[1][0].samp.mip = abi::PipeMipFilter::kLinear;
    // Depth and integer textures sample (shadow or not); formats without an IMG_DATA_FORMAT here refuse
    st.tex[1][0].tex.fmt = abi::PipeFmt::kZ16Unorm;
    CHECK(pipe_draw_supported_hook(fb, st, dr));
    for (abi::PipeFmt f : {abi::PipeFmt::kR8Uint, abi::PipeFmt::kR16G16Sint, abi::PipeFmt::kR32G32B32A32Uint,
                           abi::PipeFmt::kR10G10B10A2Uint, abi::PipeFmt::kR8G8B8A8Snorm, abi::PipeFmt::kR16Unorm,
                           abi::PipeFmt::kB8G8R8A8Srgb, abi::PipeFmt::kBc1Unorm, abi::PipeFmt::kBc5Snorm,
                           abi::PipeFmt::kR16G16Float, abi::PipeFmt::kR9G9B9E5Float, abi::PipeFmt::kZ32FloatS8X24Uint}) {
        st.tex[1][0].tex.fmt = f;
        if (P::fmt_info(f).compressed) { // in the driver's tiled layout only
            CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "linear compressed texture", 0));
            P::Texture& t = st.tex[1][0].tex;
            const P::Texture keep = t;
            t.driver_layout = true, t.pitch = 0, t.mem.size = pipe_tex_size_hook(fb, t);
            CHECK(t.mem.size && pipe_draw_supported_hook(fb, st, dr));
            t = keep;
            continue;
        }
        CHECK(pipe_draw_supported_hook(fb, st, dr));
    }
    for (abi::PipeFmt f : {abi::PipeFmt::kR32G32B32Uint, abi::PipeFmt::kR32G32B32Float, abi::PipeFmt::kR8G8B8A8Uscaled}) {
        st.tex[1][0].tex.fmt = f;
        CHECK(!pipe_draw_supported_hook(fb, st, dr) && why(*d, "texture format", pipe_ev(f)));
    }
    st.tex[1][0].tex.fmt = abi::PipeFmt::kB8G8R8A8Unorm;
    P::Surface s;
    s.fmt = abi::PipeFmt::kB8G8R8A8Unorm, s.width = s.height = 8, s.pitch = 32, s.mem = {0x10000, 256};
    CHECK(!pipe_blit_hook(fb, s, {0, 0, 8, 8}, s, {0, 0, 8, 8}, abi::PipeFilter::kNearest, false, false) &&
          why(*d, "no CPU view of VRAM"));
    // R10G10B10A2 renders as COLOR_2_10_10_10 (Mesa ac_translate_colorformat, value 9 in gfx6.json)
    CHECK(map_cb_fmt(P::PipeFmt::kR10G10B10A2Unorm).data_fmt == 9u);

    // A device with VRAM, a shader pool and a vertex pool in the fake VRAM
    g_vram.assign(96u << 20, 0); // 16 MiB but for the large texture tests
    d->base.pixels = reinterpret_cast<volatile uint32_t*>(g_vram.data());
    d->base.vram_bytes = 12u << 20;
    d->vram_mc_base = 0;
    d->vb_vram_off = 12u << 20, d->vb_pool_bytes = 1u << 20, d->vb_va = reinterpret_cast<uintptr_t>(&g_vram[12u << 20]);
    d->shader_vram_off = 14u << 20, d->shader_va = reinterpret_cast<uintptr_t>(&g_vram[14u << 20]);
    d->wb_mc = g_vram.size() - 4096u, d->wb_va = reinterpret_cast<uintptr_t>(&g_vram[d->wb_mc]); // write-back page
    if (std::getenv("GCN_VI")) d->gen = GcnGen::kVi; // GFX8 encodings, which llvm-mc disassembles
    for (uint32_t i = 0; i < kGcnMetaShaders; ++i)
        CHECK(meta_shader(d, static_cast<MetaSh>(i)) != nullptr);
    // GCN_DUMP=1: code bytes per shader for llvm-mc -disassemble -arch=amdgcn -mcpu=bonaire
    for (uint32_t i = 0; std::getenv("GCN_DUMP") && i < kGcnMetaShaders; ++i) {
        std::printf("# meta %u\n", i);
        const uint8_t* c = &g_vram[d->meta_sh[i]->code_off];
        for (uint32_t k = 0; k < d->meta_sh[i]->code_bytes; k += 4) {
            uint32_t w;
            std::memcpy(&w, c + k, 4);
            std::printf("0x%02x 0x%02x 0x%02x 0x%02x\n", c[k], c[k + 1], c[k + 2], c[k + 3]);
            if (w == 0xBF810000u) break; // s_endpgm
        }
    }
    CHECK(d->meta_sh[kMetaClear]->col_fmt == kGcnSpiFp16Abgr && d->meta_sh[kMetaClear]->variants &&
          d->meta_sh[kMetaFetchZ]->col_fmt == 0u);
    CHECK(d->meta_sh[kMetaFetchZ]->writes_depth && d->meta_sh[kMetaFetch]->tex_mask == 1u);
    CHECK(d->meta_sh[kMetaClear]->cbuf_mask == 1u && d->meta_sh[kMetaVs]->attrib_mask == 3u);

    const P::Surface c8 = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x100000, 4);
    P::State cs;
    cs.color[0] = c8, cs.ncolor = 1;
    P::Clear clr;
    clr.mask = abi::kPipeClearColor, clr.color[0] = 0.25f, clr.color[1] = 0.5f, clr.color[2] = 0.75f, clr.color[3] = 1.0f;

    // Unmasked whole RGBA8 clear: a rectangle by default, a CP DMA fill with dma_clear (on for the tests after)
    reset();
    CHECK(pipe_clear_hook(fb, cs, clr) && parse().size() == 1u && g_dma.empty() && !d->base.pipe_reason);
    {
        P::State zs1;
        zs1.zs = zsurf(P::PipeFmt::kZ16Unorm, 64, 32, 0x300000, 2), zs1.ds.depth_write = true;
        P::Clear zc1;
        zc1.mask = abi::kPipeClearDepth;
        reset();
        CHECK(pipe_clear_hook(fb, zs1, zc1) && parse().size() == 1u && g_dma.empty());
    }
    {
        P::State op = cs; // a linear pitch the CB does not take (65 pixels): CP DMA rows
        op.color[0].width = 65, op.color[0].pitch = 260, op.color[0].mem = {0x100000, 260u * 32u};
        reset();
        CHECK(pipe_clear_hook(fb, op, clr) && parse().empty() && g_dma.size() == 1u && g_dma[0].bytes == 260u * 32u);
    }
    CHECK(hw_set_hook(fb, "dma_clear", 9, 1u) && d->dma_clear);
    reset();
    CHECK(pipe_clear_hook(fb, cs, clr) && parse().empty() && g_dma.size() == 1 && g_dma[0].fill &&
          g_dma[0].bytes == 256u * 32u && !d->base.pipe_reason);

    // Partial colour mask: a rectangle with the clear colour through CB_TARGET_MASK
    reset();
    cs.blend[0].color_mask = 0x5;
    bool ok = pipe_clear_hook(fb, cs, clr);
    std::vector<DrawRec> r = parse();
    CHECK(ok && r.size() == 1 && g_dma.empty() && !d->base.pipe_reason);
    if (r.size() == 1) {
        const DrawRec& a = r[0];
        CHECK(a.count == 4 && a.prim == kVgtPrimTriStrip);
        CHECK(a.reg.at(kCtxCbTargetMask) == 0x5u && a.reg.at(kCtxSpiShaderColFormat) == 4u);
        CHECK(a.reg.at(kCtxCbColor0Base) == 0x1000u && ((a.reg.at(kCtxCbColor0Base + 0x10) >> 2) & 0x1Fu) == kGcnCbFmt8_8_8_8);
        CHECK(a.reg.at(kCtxDbDepthControl) == 0u);
        CHECK(vtx(a, 0, 0, 0) == -1.0f && vtx(a, 0, 0, 1) == -1.0f && vtx(a, 0, 3, 0) == 1.0f && vtx(a, 0, 3, 1) == 1.0f);
        const uint64_t cb = vsharp_base(ud64(a, kShSpiUserDataPs0 + 8));
        CHECK(rdf(cb) == 0.25f && rdf(cb + 4) == 0.5f && rdf(cb + 8) == 0.75f && rdf(cb + 12) == 1.0f);
    }
    // Scissored clear of a 16x8 rectangle at (8, 4): the rectangle's corners in NDC
    reset();
    cs.blend[0].color_mask = 0xF;
    cs.scissor_en = true, cs.scissor = {8, 4, 16, 8};
    clr.mask |= abi::kPipeClearNoMasks;
    cs.color[0] = surf(P::PipeFmt::kB5G6R5Unorm, 64, 32, 0x100000, 2);
    ok = pipe_clear_hook(fb, cs, clr);
    r = parse();
    CHECK(ok && r.size() == 1 && !d->base.pipe_reason);
    if (r.size() == 1) {
        CHECK(vtx(r[0], 0, 0, 0) == -0.75f && vtx(r[0], 0, 0, 1) == -0.75f);
        CHECK(vtx(r[0], 0, 3, 0) == -0.25f && vtx(r[0], 0, 3, 1) == -0.25f);
        CHECK(r[0].reg.at(kCtxCbTargetMask) == 0xFu);
    }
    // 32-bit float target: a variant of the clear shader exports 32_ABGR, compiled once
    for (int pass = 0; pass < 2; ++pass) {
        reset();
        cs.scissor_en = false;
        cs.color[0] = surf(P::PipeFmt::kR32G32B32A32Float, 16, 16, 0x200000, 16);
        ok = pipe_clear_hook(fb, cs, clr);
        r = parse();
        const GcnPsVariants* pv = d->meta_sh[kMetaClear]->variants;
        CHECK(ok && r.size() == 1 && r[0].reg.at(kCtxSpiShaderColFormat) == kGcnSpi32Abgr && pv->list.size() == 1u &&
              pv->list[0]->col_fmt == kGcnSpi32Abgr && r[0].reg.at(kCtxCbShaderMask) == 0xFu &&
              r[0].reg.at(kShSpiPgmLoPs) == static_cast<uint32_t>((pv->list[0]->code_off) >> 8));
    }
    // sRGB targets: NUMBER_SRGB, FP16 export, BLEND_CLAMP
    reset();
    cs.color[0] = surf(P::PipeFmt::kR8G8B8A8Srgb, 16, 16, 0x200000, 4);
    ok = pipe_clear_hook(fb, cs, clr);
    r = parse();
    CHECK(ok && r.size() == 1 && r[0].reg.at(kCtxSpiShaderColFormat) == kGcnSpiFp16Abgr &&
          ((r[0].reg.at(kCtxCbColor0Base + 0x10) >> 8) & 7u) == 6u && (r[0].reg.at(kCtxCbColor0Base + 0x10) >> 15 & 1u));
    // Integer targets clear to the words as sent (the clear shader's constant), SINT16 export, BLEND_BYPASS
    reset();
    cs.color[0] = surf(P::PipeFmt::kR16G16Sint, 16, 16, 0x200000, 4);
    {
        P::Clear ic = clr;
        ic.color_bits[0] = static_cast<uint32_t>(-5), ic.color_bits[1] = 70000u, ic.color[0] = 0.5f;
        ok = pipe_clear_hook(fb, cs, ic);
        r = parse();
        CHECK(ok && r.size() == 1 && r[0].reg.at(kCtxSpiShaderColFormat) == kGcnSpiSint16Abgr &&
              (r[0].reg.at(kCtxCbColor0Base + 0x10) >> 16 & 1u));
        if (r.size() == 1) {
            const uint64_t fc = vsharp_base(ud64(r[0], kShSpiUserDataPs0 + 8));
            CHECK(rdu(fc) == static_cast<uint32_t>(-5) && rdu(fc + 4) == 70000u);
        }
    }
    // Colour formats the CB lacks stay on the CPU, named
    reset();
    cs.color[0] = surf(P::PipeFmt::kR32G32B32Float, 16, 16, 0x200000, 12);
    CHECK(pipe_clear_hook(fb, cs, clr) && why(*d, "colour clear format", pipe_ev(P::PipeFmt::kR32G32B32Float)) &&
          d->base.pipe_reason_sw && parse().empty());

    // pipe_zs_size: Mesa's Z_24 plane of 32-bit words in 8x8 tiles, then the STENCIL_8 plane; 0 for other formats
    // 40 texels: the depth pitch grows to 64 so that the stencil slice (pitch x 24 bytes) is 256-byte aligned too
    CHECK(pipe_zs_size_hook(fb, P::PipeFmt::kZ24UnormS8Uint, 40, 20, 160) == 64u * 24u * 4u + 64u * 24u);
    CHECK(pipe_zs_size_hook(fb, P::PipeFmt::kZ24UnormS8Uint, 40, 20, 256) == 64u * 24u * 4u + 64u * 24u);
    CHECK(pipe_zs_size_hook(fb, P::PipeFmt::kZ16Unorm, 30, 9, 60) == 32u * 16u * 2u);
    CHECK(pipe_zs_size_hook(fb, P::PipeFmt::kZ32Float, 30, 9, 120) == 32u * 16u * 4u);
    // Z32FS8: the Z_32_FLOAT plane, then STENCIL_8
    CHECK(pipe_zs_size_hook(fb, P::PipeFmt::kZ32FloatS8X24Uint, 30, 9, 240) == 32u * 16u * 4u + 32u * 16u);
    CHECK(pipe_zs_size_hook(fb, P::PipeFmt::kR32G32Float, 30, 9, 240) == 0u);

    // Scissored Z24S8 depth and stencil with stencil write mask 0x0f: ALWAYS + write, REPLACE through the mask,
    // depth as position z with z scale 1 and offset 0
    P::State zs;
    zs.zs = zsurf(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 0x300000, 4);
    zs.ds.depth_write = true, zs.ds.front.writemask = 0x0F;
    zs.scissor_en = true, zs.scissor = {0, 0, 32, 32};
    P::Clear zc;
    zc.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, zc.depth = 0.25f, zc.stencil = 0x5A;
    reset();
    ok = pipe_clear_hook(fb, zs, zc);
    r = parse();
    CHECK(ok && r.size() == 1 && g_dma.empty() && !d->base.pipe_reason);
    if (r.size() == 1) {
        const DrawRec& a = r[0];
        const uint32_t always = kGcnCmpAlways;
        CHECK(a.reg.at(kCtxDbDepthControl) ==
              (1u | 2u | 4u | (always << 4) | (1u << 7) | (always << 8) | (always << 20)));
        CHECK(a.reg.at(kCtxDbStencilControl) == 0x333333u);
        CHECK(a.reg.at(kCtxDbStencilRefMask) == (0x5Au | 0xFFu << 8 | 0x0Fu << 16 | 1u << 24));
        CHECK(a.reg.at(kCtxDbStencilRefMaskBf) == (0x5Au | 0xFFu << 8 | 0x0Fu << 16 | 1u << 24)); // OPVAL 1
        CHECK(a.reg.at(kCtxCbTargetMask) == 0u && a.reg.at(kCtxDbShaderControl) == (1u << 4));
        CHECK(a.reg.at(kCtxPaClVportXscale0 + 16) == f32_bits(1.0f) && a.reg.at(kCtxPaClVportXscale0 + 20) == 0u);
        CHECK((a.reg.at(kCtxPaClClipCntl) >> 19) & 1u);
        CHECK(vtx(a, 0, 0, 2) == 0.25f && vtx(a, 0, 3, 0) == 0.0f);
        // Z_24 with the stencil plane after the 64x32x4-byte Z plane, both GB_TILE_MODE0, 8x8 tiles
        CHECK(a.reg.at(kCtxDbZInfo) == (kGcnDepthFmt24 | kGcnDbTileModeIndex << 20) &&
              a.reg.at(kCtxDbStencilInfo) == (1u | kGcnDbTileModeIndex << 20));
        // CIK / VI: DB_DEPTH_INFO ARRAY_1D_TILED_THIN1 with the chip's PIPE_CONFIG; SI: TILE_MODE_INDEX 0
        CHECK(a.reg.at(0x2803Cu) == (d->gen == GcnGen::kSi ? 0u : 2u << 4 | gcn_pipe_config(d) << 8));
        CHECK(a.reg.at(kCtxDbZReadBase) == 0x3000u && a.reg.at(kCtxDbZWriteBase) == 0x3000u);
        CHECK(a.reg.at(kCtxDbStencilReadBase) == 0x3000u + 64u * 32u * 4u / 256u &&
              a.reg.at(kCtxDbStencilWriteBase) == a.reg.at(kCtxDbStencilReadBase));
        CHECK(a.reg.at(kCtxDbDepthSize) == (7u | 3u << 11) && a.reg.at(kCtxDbDepthSlice) == 8u * 4u - 1u);
    }
    // Polygon offset per depth format as Mesa programs it: NEG_NUM_DB_BITS -16/-24/-23 (float), units x4/x2/x1
    {
        P::State* ms = meta_state(d);
        const P::Surface pz[4] = {zsurf(P::PipeFmt::kZ16Unorm, 16, 16, 0x300000, 2),
                                  zsurf(P::PipeFmt::kZ24UnormS8Uint, 16, 16, 0x300000, 4),
                                  zsurf(P::PipeFmt::kZ32Float, 16, 16, 0x300000, 4),
                                  zsurf(P::PipeFmt::kZ32FloatS8X24Uint, 16, 16, 0x300000, 8)};
        const uint32_t cntl[4] = {0xF0u, 0xE8u, 0x1E9u, 0x1E9u};
        const float units[4] = {12.0f, 6.0f, 3.0f, 3.0f};
        for (uint32_t k = 0; k < 4; ++k) {
            reset();
            ms->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
            ms->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaEmpty));
            ms->zs = pz[k], ms->ds.depth_test = true, ms->ds.depth_func = abi::PipeCompare::kAlways;
            ms->rs.flags |= abi::kPipeRsOffsetFill, ms->rs.offset_units = 3.0f, ms->rs.offset_factor = 0.5f;
            const float tc[4] = {};
            rect_draw(d, *ms, {0, 0, 16, 16}, 16, 16, 0.5f, tc);
            const std::vector<DrawRec> pr = parse();
            auto rg = [&](uint32_t k2) { return pr.size() == 1 && pr[0].reg.count(k2) ? pr[0].reg.at(k2) : 0xDEADBEEFu; };
            CHECK(rg(kCtxPaSuPolyOffsetDbFmtCntl) == cntl[k] && rg(kCtxPaSuPolyOffsetFrontScale + 4) == f32_bits(units[k]) &&
                  rg(kCtxPaSuPolyOffsetFrontScale) == f32_bits(8.0f));
        }
    }
    // Whole Z24S8 with full stencil mask: CP DMA fills of the Z_24 plane (depth in bits 0-23) and the S8 plane
    reset();
    zs.scissor_en = false, zs.ds.front.writemask = 0xFF;
    CHECK(pipe_clear_hook(fb, zs, zc) && parse().empty() && g_dma.size() == 2);
    if (g_dma.size() == 2) {
        CHECK(g_dma[0].fill && g_dma[0].dst == 0x300000u && g_dma[0].bytes == 64u * 32u * 4u && g_dma[0].val == 4194304u);
        CHECK(g_dma[1].fill && g_dma[1].dst == 0x300000u + 64u * 32u * 4u && g_dma[1].bytes == 64u * 32u &&
              g_dma[1].val == 0x5A5A5A5Au);
    }
    // Depth only: the stencil plane stays
    reset();
    zc.mask = abi::kPipeClearDepth;
    CHECK(pipe_clear_hook(fb, zs, zc) && g_dma.size() == 1 && g_dma[0].bytes == 64u * 32u * 4u);
    zc.mask = abi::kPipeClearDepth | abi::kPipeClearStencil;
    // Linear depth (no driver layout) is the CPU's: the DB never renders it
    reset();
    zs.zs.driver_zs = false;
    CHECK(pipe_clear_hook(fb, zs, zc) && why(*d, "depth target layout") && d->base.pipe_reason_sw && parse().empty() &&
          g_dma.empty());
    {
        P::Draw zd;
        zd.count = 3, zd.prim = abi::PipePrim::kTriangles;
        P::State ls = st;
        ls.zs = zs.zs, ls.ds.depth_test = true;
        CHECK(!pipe_draw_supported_hook(fb, ls, zd) && why(*d, "depth target layout"));
        ls.zs.driver_zs = true;
        CHECK(pipe_draw_supported_hook(fb, ls, zd));
        ls.zs.mem.size -= 1u;
        CHECK(!pipe_draw_supported_hook(fb, ls, zd) && why(*d, "depth target size"));
        ls.zs.mem.size += 1u;
        // depth bounds alone enable the DB: DEPTH_BOUNDS_ENABLE with DB_DEPTH_BOUNDS_MIN / MAX
        abi::PipeCaps zcaps{};
        pipe_caps_hook(fb, zcaps);
        ls.ds.depth_test = false, ls.ds.bounds = true, ls.ds.zmin = 0.25f, ls.ds.zmax = 0.75f;
        reset();
        const bool zb_ok = pipe_draw_supported_hook(fb, ls, zd) && pipe_draw_hook(fb, ls, zd);
        const std::vector<DrawRec> zr = parse();
        CHECK(zb_ok && (zcaps.features2 & abi::kPipeFeat2DepthBounds) && zr.size() == 1u &&
              zr[0].reg.count(kCtxDbDepthControl) && zr[0].reg.at(kCtxDbDepthControl) == 1u << 3 &&
              zr[0].reg.count(0x28020u) && zr[0].reg.at(0x28020u) == f32_bits(0.25f) && zr[0].reg.at(0x28024u) == f32_bits(0.75f));
        // without a target the test passes
        ls.zs = P::Surface{};
        reset();
        CHECK(pipe_draw_supported_hook(fb, ls, zd) && pipe_draw_hook(fb, ls, zd) && parse().size() == 1u);
    }
    // The DB layout without a GPU path declines: a misaligned driver_zs target is not handed to the CPU
    reset();
    zs.zs.driver_zs = true, zs.zs.mem.vram += 64u;
    CHECK(!pipe_clear_hook(fb, zs, zc) && why(*d, "depth target alignment") && !d->base.pipe_reason_sw);
    // Z16 clear of a column range: a draw (was a CPU loop)
    reset();
    zs.zs = zsurf(P::PipeFmt::kZ16Unorm, 64, 32, 0x300000, 2);
    zs.scissor_en = true, zs.scissor = {4, 0, 8, 32};
    zc.mask = abi::kPipeClearDepth;
    ok = pipe_clear_hook(fb, zs, zc);
    r = parse();
    CHECK(ok && r.size() == 1 && !d->base.pipe_reason && (r[0].reg.at(kCtxDbDepthControl) & 7u) == 6u);
    if (r.size() == 1) CHECK(r[0].reg.at(kCtxDbZInfo) == (kGcnDepthFmt16 | kGcnDbTileModeIndex << 20) && r[0].reg.at(kCtxDbStencilInfo) == 0u);
    // Whole Z16: one fill of the Z plane
    reset();
    zs.scissor_en = false;
    CHECK(pipe_clear_hook(fb, zs, zc) && g_dma.size() == 1 && g_dma[0].bytes == 64u * 32u * 2u &&
          g_dma[0].val == (16384u | 16384u << 16));
    // Z32FS8 in the DB layout: the Z_32_FLOAT plane fills with the float bits, the STENCIL_8 plane after it; a
    // stencil draw programs Z_32_FLOAT with STENCIL_8
    reset();
    zs.zs = zsurf(P::PipeFmt::kZ32FloatS8X24Uint, 64, 32, 0x300000, 8);
    zs.ds.front.writemask = 0xFF, zc.mask = abi::kPipeClearDepth | abi::kPipeClearStencil;
    CHECK(pipe_clear_hook(fb, zs, zc) && parse().empty() && g_dma.size() == 2 && !d->base.pipe_reason);
    if (g_dma.size() == 2)
        CHECK(g_dma[0].dst == 0x300000u && g_dma[0].bytes == 64u * 32u * 4u && g_dma[0].val == f32_bits(0.25f) &&
              g_dma[1].dst == 0x300000u + 64u * 32u * 4u && g_dma[1].bytes == 64u * 32u && g_dma[1].val == 0x5A5A5A5Au);
    {
        P::State* ms = meta_state(d);
        reset();
        ms->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        ms->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaEmpty));
        ms->zs = zs.zs, ms->ds.depth_test = ms->ds.stencil = true;
        const float tc[4] = {};
        CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc));
        const std::vector<DrawRec> zr2 = parse();
        CHECK(zr2.size() == 1u);
        // Ring-ordered pipe_write between two draws: after the first draw's packets, the shaders drained, before the
        // second; inline up to 1 KiB, else staged in the vertex pool and copied by CP DMA
        {
            const size_t d1 = g_ring.size();
            std::vector<uint8_t> w(4096);
            for (size_t i = 0; i < w.size(); ++i) w[i] = static_cast<uint8_t>(i * 7u + 3u);
            CHECK(pipe_write_hook(fb, 0x500000u, w.data(), 1024u));
            const size_t d2 = g_ring.size();
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && parse().size() == 2u);
            std::vector<size_t> wa = run_ring_writes();
            CHECK(wa.size() == 1u && wa[0] > d1 && wa[0] < d2 && !std::memcmp(&g_vram[0x500000u], w.data(), 1024u));
            bool drained = d2 - d1 >= 6u;
            for (uint32_t k = 0, ev[3] = {0x0Fu, 0x10u, 0x07u}; drained && k < 3u; ++k)
                drained = g_ring[d1 + k * 2u] == pm4_type3(kPm4EventWrite, 1u) && g_ring[d1 + k * 2u + 1u] == ((4u << 8) | ev[k]);
            CHECK(drained);
            // 4 KiB: the vertex pool, then a CP DMA copy in ring order
            reset();
            const uint32_t pool0 = d->vb_write_off;
            CHECK(pipe_write_hook(fb, 0x501000u, w.data(), 4096u) && g_dma.size() == 1u && run_ring_writes().empty());
            if (g_dma.size() == 1u)
                CHECK(g_dma[0].dst == d->vram_mc_base + 0x501000u && g_dma[0].bytes == 4096u &&
                      g_dma[0].src == d->vram_mc_base + d->vb_vram_off + pool0 && !std::memcmp(&g_vram[0x501000u], w.data(), 4096u));
            // the pool wraps after the GPU is idle
            static int idles;
            idles = 0;
            g_on_idle = [] { ++idles; };
            d->vb_write_off = d->vb_pool_bytes - 1024u;
            reset();
            CHECK(pipe_write_hook(fb, 0x503000u, w.data(), 4096u) && idles == 1 && d->vb_write_off == 4096u && g_dma.size() == 1u &&
                  g_dma[0].src == d->vram_mc_base + d->vb_vram_off && !std::memcmp(&g_vram[0x503000u], w.data(), 4096u));
            // rows at a pitch: inline per row, and staged
            reset();
            CHECK(pipe_write_rows_hook(fb, 0x510000u, 256u, w.data(), 64u, 4u) && run_ring_writes().size() == 4u);
            bool rows_ok = true;
            for (uint32_t r = 0; r < 4u; ++r) rows_ok &= !std::memcmp(&g_vram[0x510000u + r * 256u], &w[r * 64u], 64u);
            reset();
            CHECK(pipe_write_rows_hook(fb, 0x520000u, 1024u, w.data(), 512u, 8u) && g_dma.size() == 8u);
            for (uint32_t r = 0; r < 8u; ++r) rows_ok &= !std::memcmp(&g_vram[0x520000u + r * 1024u], &w[r * 512u], 512u);
            CHECK(rows_ok);
            // unaligned writes and ring_write 0: CPU copies once the GPU is idle
            idles = 0;
            reset();
            CHECK(pipe_write_hook(fb, 0x530001u, w.data(), 7u) && g_ring.empty() && idles == 1 && !std::memcmp(&g_vram[0x530001u], w.data(), 7u));
            CHECK(hw_set_hook(fb, "ring_write", 10, 0u));
            idles = 0;
            reset();
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && pipe_copy_hook(fb, 0x560000u, 0x550000u, 256u));
            CHECK(pipe_write_hook(fb, 0x540000u, w.data(), 64u) && idles == 1 && !std::memcmp(&g_vram[0x540000u], w.data(), 64u));
            // ring_write 0 after draws only: no wait outside the ranges they use, the draw fence for what they read,
            // idle for their targets
            CHECK(pipe_write_hook(fb, 0x540000u, w.data(), 64u) && idles == 1);
            ms->tex[1][0].tex.fmt = P::PipeFmt::kR8G8B8A8Unorm, ms->tex[1][0].tex.mem = {0x400000u, 4096u};
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && !d->untracked && !d->busy.empty());
            auto* wbd = reinterpret_cast<volatile uint32_t*>(d->wb_va) + kWbDrawIdx;
            bool eop = false; // BOTTOM_OF_PIPE_TS of the draw's fence into kWbDrawIdx
            for (size_t k = 0; k + 5u < g_ring.size(); ++k)
                eop |= g_ring[k] == pm4_type3(kPm4EventWriteEop, 5u) && g_ring[k + 1u] == (kEventBottomOfPipeTs | kEventIdxEop << 8) &&
                       g_ring[k + 2u] == d->wb_mc + kWbDrawIdx * 4u && g_ring[k + 4u] == d->draw_fence;
            CHECK(eop);
            CHECK(pipe_write_hook(fb, 0x540000u, w.data(), 64u) && idles == 1);
            *wbd = d->draw_fence;
            CHECK(pipe_write_hook(fb, 0x400100u, w.data(), 64u) && idles == 1 && !std::memcmp(&g_vram[0x400100u], w.data(), 64u));
            // a draw sampling the range still runs: the write waits until its fence passes, without an idle
            static volatile uint32_t* s_wbd;
            static uint32_t s_polls, s_target;
            s_wbd = wbd, s_polls = 0u, s_target = d->draw_fence;
            *wbd = d->draw_fence - 1u;
            g_on_hdp = [] { if (++s_polls == 4u) *s_wbd = s_target; };
            CHECK(pipe_write_hook(fb, 0x400100u, w.data(), 64u) && idles == 1 && s_polls >= 4u && s_polls < 8u);
            g_on_hdp = nullptr;
            *wbd = d->draw_fence - 1u; // never passes: the timeout takes the idle path
            const uint32_t working = g_working;
            CHECK(pipe_write_hook(fb, 0x400100u, w.data(), 64u) && idles == 2);
            // 5000000 polls, the clock read every 4096 of them, 10 ms on per read: a still_working call per second
            CHECK(g_working - working == 12u);
            // a non-draw op after the draw: idle
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && pipe_copy_hook(fb, 0x560000u, 0x550000u, 256u));
            CHECK(pipe_write_hook(fb, 0x540000u, w.data(), 64u) && idles == 3);
            // fence sequence wrap: draws across 0xFFFFFFFF keep their order
            d->draw_fence = 0xFFFFFFFEu, *wbd = 0xFFFFFFFEu;
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && d->draw_fence == 0xFFFFFFFFu);
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && d->draw_fence == 0u && !d->untracked);
            CHECK(d->busy.size() >= 2u && d->busy.back().seq == 0u);
            *wbd = 0xFFFFFFFFu; // the first passed, the second not: waits, until the timeout
            CHECK(pipe_write_hook(fb, 0x400100u, w.data(), 64u) && idles == 4);
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && d->draw_fence == 1u);
            *wbd = 1u;
            CHECK(pipe_write_hook(fb, 0x400100u, w.data(), 64u) && idles == 4);
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && d->busy.size() <= 6u); // passed draws pruned
            {
                // vertex ranges a draw reads of a buffer bound up to its end: not the rest of a stream buffer
                P::State vs1;
                P::Draw vd;
                vs1.vb[0].mem = {0x600000u, 1u << 20}, vs1.vb[0].stride = 32u;
                vs1.attrib[0] = {0, 0, P::PipeFmt::kR32G32B32A32Float, 0}, vs1.attrib[1] = {1, 0, P::PipeFmt::kR32G32Float, 16};
                vs1.nattrib = 2;
                uint64_t lo = 0, hi = 0;
                vd.first = 10, vd.count = 4;
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 320u && hi == 13u * 32u + 24u);
                vd.indexed = true, vd.min_index = 2, vd.max_index = 5, vd.base_vertex = 1;
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 96u && hi == 6u * 32u + 24u);
                vd.max_index = 0xffffffffu; // unknown: all of it
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 0u && hi == 1u << 20);
                vs1.vb[0].divisor = 2, vd.instances = 5, vd.base_instance = 1;
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 32u && hi == 3u * 32u + 24u);
                vs1.vb[0].divisor = 0, vd.indexed = false, vd.first = 0, vd.count = 1u << 20; // clamped to the binding
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 0u && hi == 1u << 20);
                vd.indexed = true, vd.min_index = 0, vd.max_index = 3, vd.base_vertex = -2; // below the binding: all
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 0u && hi == 1u << 20);
                vd.indexed = false, vd.first = 4, vd.count = 2;
                vs1.attrib[1].offset = 100; // beyond the stride
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 128u && hi == 5u * 32u + 108u);
                vs1.vb[0].stride = 0; // every vertex reads the same element
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 0u && hi == 108u);
                vs1.vb[0].stride = 32u, vs1.vb[0].divisor = 1, vd.instances = 0; // no instances: all
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 0u && hi == 1u << 20);
                vs1.vb[0].divisor = 0, vs1.nattrib = 0; // no attribute of the slot: all
                vb_read_range(vs1, vd, 0, lo, hi);
                CHECK(lo == 0u && hi == 1u << 20);
            }
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && pipe_write_hook(fb, 0x300040u, w.data(), 64u) && idles == 5);
            // a target stays busy after its draw passed (dirty CB/DB lines) until an idle; the flush of the
            // render caches keeps the tracking, reads of passed draws leave
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && d->pipe_cb_dirty);
            gcn_pipe_flush_rt(d);
            *wbd = d->draw_fence;
            CHECK(!d->pipe_cb_dirty && gcn_track_clean(d) && pipe_write_hook(fb, 0x540000u, w.data(), 64u) && idles == 5);
            CHECK(pipe_write_hook(fb, 0x300040u, w.data(), 64u) && idles == 6);
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc) && rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc));
            size_t nw = 0, nr = 0; // repeated ranges are one entry each
            for (size_t k = 0; k < d->busy.size(); ++k) (d->busy[k].write ? nw : nr) += 1;
            CHECK(nw == 1u && nr >= 1u);
            *wbd = d->draw_fence;
            CHECK(rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.5f, tc));
            gcn_pipe_flush_rt(d);
            CHECK(pipe_write_hook(fb, 0x540000u, w.data(), 64u) && idles == 6);
            ms->tex[1][0] = {};
            CHECK(hw_set_hook(fb, "ring_write", 10, 1u));
            g_on_idle = nullptr;
            reset();
        }
        if (zr2.size() == 1u)
            CHECK((zr2[0].reg.at(kCtxDbZInfo) & 3u) == kGcnDepthFmt32F && (zr2[0].reg.at(kCtxDbStencilInfo) & 1u) &&
                  zr2[0].reg.at(kCtxDbStencilReadBase) == (0x300000u + 64u * 32u * 4u) >> 8 &&
                  (zr2[0].reg.at(kCtxDbDepthControl) & 1u));
    }
    // Linear Z32FS8 is the CPU's, as other linear depth
    reset();
    zs.zs = surf(P::PipeFmt::kZ32FloatS8X24Uint, 16, 16, 0x300000, 8);
    CHECK(pipe_clear_hook(fb, zs, zc) && why(*d, "depth target layout") && d->base.pipe_reason_sw && parse().empty());

    // Scaled linear blit 64x32 -> 32x16: normalized coordinates, linear sampler, sample shader
    const P::Surface src = surf(P::PipeFmt::kB8G8R8A8Unorm, 64, 32, 0x400000, 4);
    const P::Surface dst = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x500000, 4);
    reset();
    ok = pipe_blit_hook(fb, dst, {0, 0, 32, 16}, src, {0, 0, 64, 32}, abi::PipeFilter::kLinear, false, false);
    r = parse();
    CHECK(ok && r.size() == 1 && !d->base.pipe_reason && g_dma.empty());
    if (r.size() == 1) {
        const DrawRec& a = r[0];
        CHECK(vtx(a, 1, 0, 0) == 0.0f && vtx(a, 1, 0, 1) == 0.0f && vtx(a, 1, 3, 0) == 1.0f && vtx(a, 1, 3, 1) == 1.0f);
        CHECK(vtx(a, 0, 3, 0) == 0.0f && vtx(a, 0, 3, 1) == 0.0f); // 32x16 of 64x32
        const uint64_t t = ud64(a, kShSpiUserDataPs0);
        CHECK(rdu(t) == 0x4000u && ((rdu(t + 4) >> 20) & 0x3Fu) == kGcnImgFmt8_8_8_8);
        CHECK((rdu(t + 8) & 0x3FFFu) == 63u && ((rdu(t + 8) >> 14) & 0x3FFFu) == 31u);
        CHECK(((rdu(t + 32 + 8) >> 20) & 3u) == 1u && ((rdu(t + 32 + 8) >> 22) & 3u) == 1u);
        CHECK(a.reg.at(kShSpiPgmLoPs) ==
              static_cast<uint32_t>((d->meta_sh[kMetaSample]->code_off) >> 8));
    }
    { // 2D copies (present): large ones between distinct aligned surfaces draw, the copy exact; others CP DMA
        d->pipeline_inited = true;
        for (uint32_t i = 0; i < 256u * 160u; ++i) std::memcpy(&g_vram[0x600000u + i * 4u], &(const uint32_t&)(i * 2654435761u), 4);
        reset();
        CHECK(gcn_blit_2d_draw(d, 0x700000u, 0x600000u, 256u, 8u, 4u, 16u, 2u, 200u, 100u) && g_dma.empty());
        r = parse();
        CHECK(r.size() == 1u && eval_rect(r[0], false));
        bool same = true;
        for (uint32_t y = 0; y < 100u; ++y)
            same &= !std::memcmp(&g_vram[0x700000u + ((4u + y) * 256u + 8u) * 4u], &g_vram[0x600000u + ((2u + y) * 256u + 16u) * 4u], 800u);
        CHECK(same);
        reset();
        CHECK(!gcn_blit_2d_draw(d, 0x700000u, 0x600000u, 256u, 0u, 0u, 0u, 0u, 64u, 64u));       // small
        CHECK(!gcn_blit_2d_draw(d, 0x600000u, 0x600000u, 256u, 0u, 50u, 0u, 0u, 256u, 100u));    // overlapping rows
        CHECK(!gcn_blit_2d_draw(d, 0x700000u, 0x600000u, 260u, 0u, 0u, 0u, 0u, 256u, 100u));     // CB pitch
        CHECK(!gcn_blit_2d_draw(d, 0x700040u, 0x600000u, 256u, 0u, 0u, 0u, 0u, 256u, 100u));     // alignment
        CHECK(parse().empty());
    }
    // Blits of integer, sRGB and block-compressed sources draw: integer words pass raw into integer targets
    // (export variants), sRGB decodes in the T# and encodes in the CB, one-format unscaled sRGB copies take UNORM
    // views of both (mirrored here: unmirrored ones copy by DMA); integer into non-integer formats is refused
    {
        struct B {
            P::PipeFmt sf, df;
            bool scaled;
            uint32_t t_num, cb_num, spi;
        };
        const B bl[] = {{P::PipeFmt::kR8G8B8A8Srgb, P::PipeFmt::kR8G8B8A8Unorm, true, kGcnImgNumSrgb, 0u, kGcnSpiFp16Abgr},
                        {P::PipeFmt::kR8G8B8A8Unorm, P::PipeFmt::kB8G8R8A8Srgb, false, kGcnImgNumUnorm, 6u, kGcnSpiFp16Abgr},
                        {P::PipeFmt::kB8G8R8A8Srgb, P::PipeFmt::kB8G8R8A8Srgb, false, kGcnImgNumUnorm, 0u, kGcnSpiFp16Abgr},
                        {P::PipeFmt::kB8G8R8A8Srgb, P::PipeFmt::kB8G8R8A8Srgb, true, kGcnImgNumSrgb, 6u, kGcnSpiFp16Abgr},
                        {P::PipeFmt::kR32Uint, P::PipeFmt::kR32Uint, true, kGcnImgNumUint, 4u, kGcnSpi32Ar},
                        {P::PipeFmt::kR16G16Sint, P::PipeFmt::kR16G16Sint, true, kGcnImgNumSint, 5u, kGcnSpiSint16Abgr},
                        {P::PipeFmt::kR8G8B8A8Uint, P::PipeFmt::kR16G16B16A16Uint, false, kGcnImgNumUint, 4u, kGcnSpiUint16Abgr},
                        {P::PipeFmt::kBc1Unorm, P::PipeFmt::kR8G8B8A8Unorm, false, kGcnImgNumUnorm, 0u, kGcnSpiFp16Abgr}};
        int good = 0;
        for (const B& b : bl) {
            reset();
            P::Surface bs = src, bd = dst;
            bs.fmt = b.sf, bd.fmt = b.df;
            bs.pitch = P::fmt_info(b.sf).compressed ? 16u * 8u : 64u * P::fmt_info(b.sf).bytes;
            bd.pitch = (64u * P::fmt_info(b.df).bytes + 255u) & ~255u;
            bs.mem.size = uint64_t{bs.pitch} * 32u, bd.mem.size = uint64_t{bd.pitch} * 32u;
            ok = pipe_blit_hook(fb, bd, {0, 0, 32, 16}, bs, {0, 0, b.scaled ? 64u : 32u, b.scaled ? 32u : 16u},
                                abi::PipeFilter::kNearest, b.sf == b.df, false); // mirrored: no DMA copy
            r = parse();
            if (!ok || r.size() != 1u || d->base.pipe_reason) {
                std::printf("FAIL blit %u -> %u: %s\n", pipe_ev(b.sf), pipe_ev(b.df), d->base.pipe_reason ? d->base.pipe_reason : "");
                continue;
            }
            const uint64_t t = ud64(r[0], kShSpiUserDataPs0);
            const uint32_t info = r[0].reg.at(kCtxCbColor0Base + 0x10);
            const bool e = ((rdu(t + 4) >> 26) & 0xFu) == b.t_num && ((info >> 8) & 7u) == b.cb_num &&
                           (r[0].reg.at(kCtxSpiShaderColFormat) & 0xFu) == b.spi;
            if (!e) std::printf("FAIL blit %u -> %u formats\n", pipe_ev(b.sf), pipe_ev(b.df));
            good += e;
        }
        CHECK(good == 8);
        for (P::PipeFmt f : {P::PipeFmt::kR32Uint, P::PipeFmt::kR8G8B8A8Sint}) {
            reset();
            P::Surface bs = src;
            bs.fmt = f;
            ok = pipe_blit_hook(fb, dst, {0, 0, 32, 16}, bs, {0, 0, 64, 32}, abi::PipeFilter::kNearest, false, false);
            CHECK(why(*d, "blit between integer and other formats", pipe_ev(f)) && d->base.pipe_reason_sw && parse().empty());
        }
    }
    // Unscaled format conversion BGRA8 -> RGBA16F: texel fetch at unnormalized coordinates
    reset();
    const P::Surface h16 = surf(P::PipeFmt::kR16G16B16A16Float, 64, 32, 0x600000, 8);
    ok = pipe_blit_hook(fb, h16, {4, 2, 16, 8}, src, {10, 6, 16, 8}, abi::PipeFilter::kLinear, false, false);
    r = parse();
    CHECK(ok && r.size() == 1 && !d->base.pipe_reason);
    if (r.size() == 1) {
        const DrawRec& a = r[0];
        CHECK(vtx(a, 1, 0, 0) == 10.0f && vtx(a, 1, 0, 1) == 6.0f && vtx(a, 1, 3, 0) == 26.0f && vtx(a, 1, 3, 1) == 14.0f);
        CHECK(((a.reg.at(kCtxCbColor0Base + 0x10) >> 2) & 0x1Fu) == kGcnCbFmt16_16_16_16);
        const uint64_t t = ud64(a, kShSpiUserDataPs0);
        CHECK(((rdu(t + 32 + 8) >> 20) & 0xFu) == 0u); // nearest: unscaled blits sample one texel
        CHECK(a.reg.at(kShSpiPgmLoPs) ==
              static_cast<uint32_t>((d->meta_sh[kMetaFetch]->code_off) >> 8));
    }
    // Mirrored unscaled blit: corners swap texture coordinates
    reset();
    ok = pipe_blit_hook(fb, dst, {0, 0, 8, 4}, dst, {16, 8, 8, 4}, abi::PipeFilter::kNearest, true, true);
    r = parse();
    CHECK(ok && r.size() == 1 && g_dma.empty() && vtx(r[0], 1, 0, 0) == 24.0f && vtx(r[0], 1, 0, 1) == 12.0f &&
          vtx(r[0], 1, 3, 0) == 16.0f && vtx(r[0], 1, 3, 1) == 8.0f);
    // Unaligned unscaled copy of 2-byte texels at an odd x: a draw instead of CPU rows
    reset();
    const P::Surface s16 = surf(P::PipeFmt::kB5G6R5Unorm, 64, 32, 0x700000, 2);
    ok = pipe_blit_hook(fb, s16, {1, 0, 7, 4}, s16, {9, 8, 7, 4}, abi::PipeFilter::kNearest, false, false);
    CHECK(ok && parse().size() == 1 && g_dma.empty() && !d->base.pipe_reason);
    // Linear destination off the 256-byte base alignment (a layer of a 1D array): staged draw, rows by CP DMA
    {
        reset();
        P::Surface off = surf(P::PipeFmt::kR16G16B16A16Float, 16, 4, 0x600080, 8);
        off.pitch = 128u, off.mem.size = 128u * 4u;
        ok = pipe_blit_hook(fb, off, {2, 1, 8, 3}, src, {0, 0, 8, 3}, abi::PipeFilter::kNearest, false, false);
        r = parse();
        CHECK(ok && !d->base.pipe_reason && r.size() == 1 && g_dma.size() == 3u && g_dma[0].dst == d->vram_mc_base + 0x600080u + 128u + 16u &&
              g_dma[0].bytes == 64u && g_dma[1].dst - g_dma[0].dst == 128u);
        off.mem.vram = 0x600082, reset();
        ok = pipe_blit_hook(fb, off, {2, 1, 8, 3}, src, {0, 0, 8, 3}, abi::PipeFilter::kNearest, false, false);
        CHECK(why(*d, "blit destination alignment") && parse().empty());
    }
    // Aligned same-format copy stays CP DMA
    reset();
    CHECK(pipe_blit_hook(fb, dst, {0, 0, 64, 32}, dst, {0, 0, 64, 32}, abi::PipeFilter::kNearest, false, false) &&
          parse().empty() && g_dma.size() == 1 && !g_dma[0].fill);
    // Scaled Z32F blit: depth through the Z export, ALWAYS + write, no colour target
    reset();
    const P::Surface z32 = zsurf(P::PipeFmt::kZ32Float, 64, 32, 0x800000, 4), z32b = zsurf(P::PipeFmt::kZ32Float, 32, 16, 0x900000, 4);
    ok = pipe_blit_hook(fb, z32b, {0, 0, 32, 16}, z32, {0, 0, 64, 32}, abi::PipeFilter::kNearest, false, false);
    r = parse();
    CHECK(ok && r.size() == 1 && !d->base.pipe_reason);
    if (r.size() == 1) {
        const DrawRec& a = r[0];
        CHECK(a.reg.at(kCtxCbTargetMask) == 0u && a.reg.at(kCtxSpiShaderZFormat) == 1u);
        CHECK((a.reg.at(kCtxDbShaderControl) & 1u) && (a.reg.at(kCtxDbDepthControl) & 0x76u) == (6u | kGcnCmpAlways << 4));
        const uint64_t t = ud64(a, kShSpiUserDataPs0);
        CHECK(((rdu(t + 4) >> 20) & 0x3Fu) == kGcnImgFmt32 && ((rdu(t + 4) >> 26) & 0xFu) == kGcnImgNumFloat);
        // The DB writes the 1D depth layout: the T# reads its tiling index with the 8-aligned pitch
        CHECK(((rdu(t + 12) >> 20) & 0x1Fu) == kGcnDbTileModeIndex && ((rdu(t + 16) >> 13) & 0x3FFFu) == 64u - 1u);
    }
    // Colour sources stay LINEAR_GENERAL
    reset();
    pipe_blit_hook(fb, dst, {0, 0, 32, 16}, src, {0, 0, 64, 32}, abi::PipeFilter::kLinear, false, false);
    r = parse();
    CHECK(r.size() == 1 && ((rdu(ud64(r[0], kShSpiUserDataPs0) + 12) >> 20) & 0x1Fu) == 9u);
    // 1:1 Z32F sub-rectangle: tiled rows are no linear rows, so a fetch draw instead of DMA rows
    reset();
    const P::Surface z32c = zsurf(P::PipeFmt::kZ32Float, 64, 32, 0xB00000, 4);
    ok = pipe_blit_hook(fb, z32c, {8, 8, 16, 8}, z32, {0, 0, 16, 8}, abi::PipeFilter::kNearest, false, false);
    r = parse();
    CHECK(ok && r.size() == 1 && g_dma.empty() && !d->base.pipe_reason &&
          r[0].reg.at(kShSpiPgmLoPs) == static_cast<uint32_t>((d->meta_sh[kMetaFetchZ]->code_off) >> 8));
    // Whole Z32F of one layout: one DMA copy of the BO
    reset();
    ok = pipe_blit_hook(fb, z32c, {0, 0, 64, 32}, z32, {0, 0, 64, 32}, abi::PipeFilter::kNearest, false, false);
    CHECK(ok && parse().empty() && g_dma.size() == 1 && !g_dma[0].fill && g_dma[0].bytes == z32.mem.size &&
          g_dma[0].dst == 0xB00000u && g_dma[0].src == 0x800000u);
    // Linear Z32F source into the DB layout: LINEAR_GENERAL T#, depth export
    reset();
    const P::Surface z32l = surf(P::PipeFmt::kZ32Float, 64, 32, 0xC00000, 4);
    ok = pipe_blit_hook(fb, z32c, {0, 0, 16, 8}, z32l, {0, 0, 16, 8}, abi::PipeFilter::kNearest, false, false);
    r = parse();
    CHECK(ok && r.size() == 1 && ((rdu(ud64(r[0], kShSpiUserDataPs0) + 12) >> 20) & 0x1Fu) == 9u &&
          (r[0].reg.at(kCtxDbShaderControl) & 1u));
    // Linear to linear depth stays a CPU (or row DMA) copy
    reset();
    CHECK(pipe_blit_hook(fb, z32l, {0, 0, 64, 32}, z32l, {0, 0, 64, 32}, abi::PipeFilter::kNearest, false, false) &&
          parse().empty() && g_dma.size() == 1);
    // DB layout Z24S8 blits draw: depth through the Z_24 plane's 8_24 view with the depth export, a stencil clear,
    // then one REPLACE pass per stencil bit that discards where the STENCIL_8 plane's bit is clear
    reset();
    const P::Surface z24 = zsurf(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 0xA00000, 4);
    ok = pipe_blit_hook(fb, z24, {0, 0, 32, 16}, z24, {0, 0, 64, 32}, abi::PipeFilter::kNearest, false, false);
    r = parse();
    CHECK(ok && !d->base.pipe_reason && r.size() == 10u && g_dma.empty());
    auto zs_passes = [&](const std::vector<DrawRec>& rr, uint64_t zbase, uint64_t sbase, uint32_t tile, uint32_t shift,
                         P::PipeFmt sfmt) {
        if (rr.size() != 10u) return;
        const uint64_t t0 = ud64(rr[0], kShSpiUserDataPs0);
        CHECK((rr[0].reg.at(kCtxDbShaderControl) & 1u) && (rr[0].reg.at(kCtxDbDepthControl) & 6u) == 6u);
        CHECK(uint64_t{rdu(t0)} << 8 == zbase && ((rdu(t0 + 4) >> 20) & 0x3Fu) == kGcnImgFmt8_24 &&
              ((rdu(t0 + 12) >> 20) & 0x1Fu) == tile);
        CHECK((rr[1].reg.at(kCtxDbStencilRefMask) & 0xFF00FFu) == 0xFF0000u); // stencil clear to 0
        for (uint32_t b = 0; b < 8u; ++b) {
            const DrawRec& a = rr[2u + b];
            const uint64_t t = ud64(a, kShSpiUserDataPs0), cb = vsharp_base(ud64(a, kShSpiUserDataPs0 + 8));
            CHECK((a.reg.at(kCtxDbStencilRefMask) & 0xFF00FFu) == (0xFFu | (1u << b) << 16) &&
                  !(a.reg.at(kCtxDbDepthControl) & 2u) && rdu(cb) == shift && rdu(cb + 4) == 1u << b);
            CHECK(uint64_t{rdu(t)} << 8 == sbase && ((rdu(t + 12) >> 20) & 0x1Fu) == tile &&
                  ((rdu(t + 4) >> 20) & 0x3Fu) == map_tex_fmt(sfmt).data_fmt &&
                  ((rdu(t + 4) >> 26) & 0xFu) == kGcnImgNumUint);
        }
    };
    zs_passes(r, 0xA00000u, 0xA00000u + 64u * 32u * 4u, kGcnDbTileModeIndex, 0u, P::PipeFmt::kR8Uint);
    // Z32FS8 written from packed linear texels (tex_write staging): the depth word through 32_32, the stencil word as
    // 32_32 UINT with Y in X (shift 0); DB layout sources take the Z_32_FLOAT plane as 32 float
    {
        const P::Surface z32s = zsurf(P::PipeFmt::kZ32FloatS8X24Uint, 64, 32, 0xA00000, 8);
        std::vector<uint32_t> up(16u * 8u * 2u, 0x3F000000u);
        reset();
        ok = zs_write(d, z32s, 0, 0, 16, 8, reinterpret_cast<const uint8_t*>(up.data()), 16u * 8u);
        r = parse();
        CHECK(ok && r.size() == 10u && !d->base.pipe_reason);
        if (r.size() == 10u) {
            const uint64_t t0 = ud64(r[0], kShSpiUserDataPs0), t1 = ud64(r[2], kShSpiUserDataPs0);
            const uint64_t cb = vsharp_base(ud64(r[2], kShSpiUserDataPs0 + 8));
            CHECK(((rdu(t0 + 4) >> 20) & 0x3Fu) == kGcnImgFmt32_32 && ((rdu(t0 + 4) >> 26) & 0xFu) == kGcnImgNumFloat &&
                  (rdu(t0 + 12) & 7u) == 4u && ((rdu(t0 + 16) >> 13) & 0x3FFFu) == 64u - 1u); // LINEAR_GENERAL rows of 64 texels
            CHECK(((rdu(t1 + 4) >> 20) & 0x3Fu) == kGcnImgFmt32_32 && ((rdu(t1 + 4) >> 26) & 0xFu) == kGcnImgNumUint &&
                  (rdu(t1 + 12) & 7u) == 5u && rdu(cb) == 0u);
            CHECK(r[0].reg.at(kCtxDbZInfo) == (kGcnDepthFmt32F | kGcnDbTileModeIndex << 20));
        }
        reset();
        ok = pipe_blit_hook(fb, z32s, {0, 0, 32, 16}, z32s, {0, 0, 64, 32}, abi::PipeFilter::kNearest, false, false);
        r = parse();
        CHECK(ok && r.size() == 10u && !d->base.pipe_reason);
        if (r.size() == 10u) {
            const uint64_t t0 = ud64(r[0], kShSpiUserDataPs0), t1 = ud64(r[2], kShSpiUserDataPs0);
            CHECK(uint64_t{rdu(t0)} << 8 == 0xA00000u && ((rdu(t0 + 4) >> 20) & 0x3Fu) == kGcnImgFmt32 &&
                  ((rdu(t0 + 4) >> 26) & 0xFu) == kGcnImgNumFloat && ((rdu(t0 + 12) >> 20) & 0x1Fu) == kGcnDbTileModeIndex);
            CHECK(uint64_t{rdu(t1)} << 8 == 0xA00000u + 64u * 32u * 4u && ((rdu(t1 + 4) >> 20) & 0x3Fu) == kGcnImgFmt8);
        }
    }
    // Integer targets render; formats without a CB format are refused
    {
        P::State us = st;
        us.color[0] = surf(P::PipeFmt::kR32Uint, 16, 16, 0x100000, 4), us.ncolor = 1;
        P::Draw ud;
        ud.count = 3, ud.prim = abi::PipePrim::kTriangles;
        CHECK(pipe_draw_supported_hook(fb, us, ud));
        us.color[0].fmt = P::PipeFmt::kR32G32B32Uint;
        CHECK(!pipe_draw_supported_hook(fb, us, ud) && why(*d, "colour target format", pipe_ev(P::PipeFmt::kR32G32B32Uint)));
    }

    // Readback of the DB layout (hw_read_rect): detile draws into NUMBER_UINT staging rows, in bands of rows
    reset();
    const P::Surface zr = zsurf(P::PipeFmt::kZ24UnormS8Uint, 1024, 100, 0x400000, 4);
    std::vector<uint32_t> out(1000u * 100u);
    CHECK(!hw_read_rect_hook(fb, 0x400000u, 0u, 4096u, 0, 0, 16, 16, out.data())); // never held by the DB
    {
        P::State cs;
        cs.zs = zr;
        P::Clear cc;
        cc.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, cc.depth = 1.0f;
        cs.ds.depth_write = true, cs.ds.front.writemask = 0xFF;
        CHECK(pipe_clear_hook(fb, cs, cc) && g_dma.size() == 2u);
    }
    reset();
    (g_ring.clear(), g_ring_ran = 0);
    g_on_idle = detile_gpu;
    std::vector<DrawRec> seen;
    CHECK(hw_read_rect_hook(fb, 0x400000u, 0u, 4096u, 20, 0, 1000, 100, out.data()));
    g_on_idle = nullptr;
    bool same = true;
    for (uint32_t i = 0; i < 100u; ++i)
        for (uint32_t j = 0; j < 1000u; ++j) same = same && out[i * 1000u + j] == zval(20 + j, i);
    CHECK(same);
    CHECK(!hw_read_rect_hook(fb, 0x400000u, 4096u, 4096u, 0, 0, 16, 16, out.data())); // levels are not in the DB
    // Z32FS8 reads back as packed 8-byte texels: the Z_32_FLOAT plane's word, then the STENCIL_8 plane's
    {
        reset();
        (g_ring.clear(), g_ring_ran = 0);
        const P::Surface z32r = zsurf(P::PipeFmt::kZ32FloatS8X24Uint, 128, 40, 0x400000, 8);
        std::vector<uint32_t> pk(100u * 40u * 2u);
        std::vector<DrawRec> planes;
        g_on_idle = [] {
            const std::vector<DrawRec> rr = parse();
            if (rr.size() >= 2u) g_plane_tex[0] = rdu(ud64(rr[rr.size() - 2u], kShSpiUserDataPs0)),
                                 g_plane_tex[1] = rdu(ud64(rr.back(), kShSpiUserDataPs0)),
                                 g_plane_tex[2] = rdu(ud64(rr[rr.size() - 2u], kShSpiUserDataPs0) + 48u) |
                                                  rdu(ud64(rr.back(), kShSpiUserDataPs0) + 48u);
            detile_planes();
        };
        CHECK(zs_read(d, z32r, 10, 0, 100, 40, reinterpret_cast<uint8_t*>(pk.data()), 100u * 8u));
        g_on_idle = nullptr;
        bool same = true;
        for (uint32_t i = 0; i < 40u; ++i)
            for (uint32_t j = 0; j < 100u; ++j)
                same = same && pk[(i * 100u + j) * 2u] == zval(10 + j, i) &&
                       pk[(i * 100u + j) * 2u + 1u] == (zval(10 + j, i) ^ 1u << 31);
        CHECK(same && uint64_t{g_plane_tex[0]} << 8 == 0x400000u &&
              uint64_t{g_plane_tex[1]} << 8 == 0x400000u + 128u * 40u * 4u && g_plane_tex[2] == 0u); // one plane each
    }
    // The detile draw: COLOR_32 UINT with BLEND_BYPASS, 32_ABGR export; Z_24 plane as 32 UINT, STENCIL_8 as 8 UINT
    reset();
    ok = hw_read_rect_hook(fb, 0x400000u, 0u, 4096u, 0, 0, 64, 8, out.data());
    r = parse();
    CHECK(ok && r.size() == 1u);
    if (r.size() == 1u) {
        const DrawRec& a = r[0];
        const uint32_t info = a.reg.at(kCtxCbColor0Base + 0x10);
        CHECK(((info >> 2) & 0x1Fu) == kGcnCbFmt32 && ((info >> 8) & 7u) == kGcnImgNumUint && (info & (1u << 16)) &&
              !(info & (1u << 15)) && (info & (1u << 18)) && (a.reg.at(kCtxSpiShaderColFormat) & 0xFu) == kGcnSpi32Ar &&
              (a.reg.at(kCtxCbShaderMask) & 0xFu) == 0x9u);
        const uint64_t t = ud64(a, kShSpiUserDataPs0);
        CHECK(uint64_t{rdu(t)} << 8 == 0x400000u && ((rdu(t + 4) >> 20) & 0x3Fu) == kGcnImgFmt32 &&
              ((rdu(t + 12) >> 20) & 0x1Fu) == kGcnDbTileModeIndex);
        CHECK(uint64_t{rdu(t + 48)} << 8 == 0x400000u + 1024u * 104u * 4u && ((rdu(t + 52) >> 20) & 0x3Fu) == kGcnImgFmt8);
        const GcnPsVariants* pv = d->meta_sh[kMetaDetileZS]->variants;
        CHECK(pv && pv->list.size() == 1u && a.reg.at(kShSpiPgmLoPs) == static_cast<uint32_t>((pv->list[0]->code_off) >> 8));
    }
    hw_vram_free_hook(fb, 0x400000u, 1u << 20);
    CHECK(!hw_read_rect_hook(fb, 0x400000u, 0u, 4096u, 0, 0, 16, 16, out.data()));

    // DB layout into linear depth (GL's flipped copy into a depth texture): detiled, rows mirrored to the target
    reset();
    g_on_idle = detile_gpu;
    const P::Surface z32t = surf(P::PipeFmt::kZ32Float, 64, 32, 0xB80000, 4);
    ok = pipe_blit_hook(fb, z32t, {0, 0, 16, 8}, z32c, {0, 0, 16, 8}, abi::PipeFilter::kNearest, false, true);
    g_on_idle = nullptr;
    same = ok && !d->base.pipe_reason;
    for (uint32_t i = 0; i < 8u; ++i)
        for (uint32_t j = 0; j < 16u; ++j) {
            uint32_t v;
            std::memcpy(&v, &g_vram[0xB80000u + i * 256u + j * 4u], 4);
            same = same && v == zval(j, 7u - i);
        }
    CHECK(same);

    // Exports read their VGPRs after issue (Kabini fbo-drawbuffers-arbfp: target 0 got colour 1): the second colour
    // reuses the first one's registers, so s_waitcnt expcnt(0) comes between the first export and those writes
    {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t a = fm.input(S::Sem::kTexCoord, 0), b = fm.input(S::Sem::kTexCoord, 1);
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 0)), S::isrc(a));
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 1)), S::isrc(b));
        for (GcnGen gg : {GcnGen::kSi, GcnGen::kCik, GcnGen::kVi}) {
            GcnCgOpts o;
            o.col_fmt = kGcnSpiFp16Abgr | kGcnSpiFp16Abgr << 4;
            GcnShaderProg pg;
            GcnPipeShader mt;
            bool v = gcn_compile_pipe_shader(gg, fm, pg, mt, o);
            const uint32_t pre = gg == GcnGen::kVi ? 0xC4000000u : 0xF8000000u;
            // exports by their prefix (the VGPR dword after each), the wait between the first and the second
            int32_t e0 = -1, e1 = -1, wt = -1;
            for (uint32_t i = 0; v && i < pg.count; ++i) {
                if ((pg.code[i] & 0xFC000000u) == pre) (e0 < 0 ? e0 : e1) = static_cast<int32_t>(i), ++i;
                else if (pg.code[i] == (0xBF8C0000u | 0x0F0Fu) && e0 >= 0 && e1 < 0) wt = static_cast<int32_t>(i);
            }
            const uint32_t v0 = e0 >= 0 ? pg.code[e0 + 1] : 0u, v1 = e1 >= 0 ? pg.code[e1 + 1] : ~0u;
            const bool reuse = (v0 & 0xFFFFu) == (v1 & 0xFFFFu);
            CHECK(v && e0 >= 0 && e1 > e0 && (!reuse || (wt > e0 && wt < e1)));
        }
    }
    // Cull distances (kPipeFeat2CullDistance): 3 clip distances in slots 0-2, 2 cull distances packed behind them in
    // slots 3-4 of POS1/POS2, CULL_DIST_ENA of those slots; both also as parameters the fragment shader reads
    {
        abi::PipeCaps cc{};
        pipe_caps_hook(fb, cc);
        CHECK(cc.features2 & abi::kPipeFeat2CullDistance);
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vo = vm.output(S::Sem::kPosition), vc = vm.output(S::Sem::kClipDist, 0, 0x7);
        const uint32_t vu = vm.output(S::Sem::kCullDist, 0, 0x3);
        vm.emit(S::Op::kMov, S::odst(vo), S::msrc(vm.imm_f(0.25f, 0.5f, 0.0f, 1.0f)));
        vm.emit(S::Op::kMov, S::odst(vc), S::msrc(vm.imm_f(1.0f, 2.0f, 3.0f, 0.0f)));
        vm.emit(S::Op::kMov, S::odst(vu), S::msrc(vm.imm_f(-4.0f, 5.0f, 0.0f, 0.0f)));
        GcnShaderProg pg;
        GcnPipeShader mt;
        bool cok = gcn_compile_pipe_shader(GcnGen::kVi, vm, pg, mt); // the emulator decodes GFX8
        CHECK(cok && mt.clip_dist_mask == 0x07u && mt.cull_dist_mask == 0x18u && mt.pos_exports == 3u && mt.num_params == 2u);
        if (cok) {
            GcnEmu e;
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x1000, 0);
            e.exec = ~0ull;
            cok = e.run();
            const GcnEmu::Export *p1 = nullptr, *p2 = nullptr, *q1 = nullptr;
            for (const auto& x : e.exports) {
                if (x.target == 13) p1 = &x;
                if (x.target == 14) p2 = &x;
                if (x.target == 33) q1 = &x;
            }
            cok = cok && p1 && p2 && q1 && p1->en == 0xFu && p2->en == 0x1u;
            if (cok) {
                const float want1[4] = {1.0f, 2.0f, 3.0f, -4.0f};
                for (int c = 0; c < 4; ++c) cok = cok && GcnEmu::f(p1->val[c][0]) == want1[c];
                cok = cok && GcnEmu::f(p2->val[0][0]) == 5.0f && GcnEmu::f(q1->val[0][0]) == -4.0f;
            }
            CHECK(cok);
        }
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t fi = fm.input(S::Sem::kCullDist, 0), fo = fm.output(S::Sem::kColor);
        fm.emit(S::Op::kMov, S::odst(fo), S::isrc(fi));
        auto* cvs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        auto* cfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fm));
        CHECK(cvs && cfs);
        if (cvs && cfs) {
            P::State cs;
            cs.vs = reinterpret_cast<P::Shader*>(cvs), cs.fs = reinterpret_cast<P::Shader*>(cfs);
            cs.color[0] = c8, cs.ncolor = 1, cs.rs.clip_mask = 0x5u;
            P::Draw cd;
            cd.count = 3, cd.prim = abi::PipePrim::kTriangles;
            reset();
            CHECK(pipe_draw_supported_hook(fb, cs, cd));
            const bool dok = pipe_draw_hook(fb, cs, cd);
            const std::vector<DrawRec> cr = parse();
            CHECK(dok && cr.size() == 1u);
            if (cr.size() == 1u)
                CHECK(cr[0].reg.at(kCtxPaClVsOutCntl) == (0x5u | 0x18u << 8 | 1u << 22 | 1u << 23) &&
                      cr[0].reg.at(kCtxSpiShaderPosFormat) == 0x444u && cr[0].reg.at(kCtxSpiPsInputCntl0) == 1u);
        }
        if (cvs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(cvs));
        if (cfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(cfs));
    }

    // Depth range 0.25-0.75 on Z32F (glsuite clamped_depth): without depth clamping the DB clamps to [0, 1] only, also
    // shader depth on float targets (GL 4.6 section 15.2.3; no DISABLE_VIEWPORT_CLAMP): 0.875 stays; clamping cuts to the range
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vo = vm.output(S::Sem::kPosition);
        vm.emit(S::Op::kMov, S::odst(vo), S::msrc(vm.imm_f(0.25f, 0.5f, 0.0f, 1.0f)));
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t fo = fm.output(S::Sem::kColor), fz = fm.output(S::Sem::kDepth);
        fm.emit(S::Op::kMov, S::odst(fo), S::msrc(fm.imm_f(1.0f, 0.0f, 0.0f, 1.0f)));
        fm.emit(S::Op::kMov, S::odst(fz), S::msrc(fm.imm_f(0.875f, 0.875f, 0.875f, 0.875f)));
        auto* zvs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        auto* zfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fm));
        CHECK(zvs && zfs);
        for (int clamp = 0; zvs && zfs && clamp < 2; ++clamp) {
            P::State zst;
            zst.vs = reinterpret_cast<P::Shader*>(zvs), zst.fs = reinterpret_cast<P::Shader*>(zfs);
            zst.color[0] = c8, zst.ncolor = 1;
            zst.zs = zsurf(P::PipeFmt::kZ32Float, 64, 32, 0x300000, 4);
            zst.ds.depth_test = true, zst.ds.depth_write = true, zst.ds.depth_func = abi::PipeCompare::kAlways;
            zst.vp = {0, 0, 64, 32, 0.25f, 0.75f};
            if (clamp) zst.rs.flags |= abi::kPipeRsDepthClamp;
            P::Draw zd;
            zd.count = 3, zd.prim = abi::PipePrim::kTriangles;
            reset();
            const bool dok = pipe_draw_hook(fb, zst, zd);
            const std::vector<DrawRec> zr = parse();
            CHECK(dok && zr.size() == 1u);
            if (zr.size() == 1u) {
                const auto& rg = zr[0].reg;
                CHECK(rg.at(kCtxPaScVportZmin0) == f32_bits(clamp ? 0.25f : 0.0f) &&
                      rg.at(kCtxPaScVportZmax0) == f32_bits(clamp ? 0.75f : 1.0f) &&
                      !(rg.at(kCtxDbRenderOverride) >> 16 & 1u) &&
                      (rg.at(kCtxPaClClipCntl) >> 26 & 3u) == (clamp ? 3u : 0u));
            }
        }
        if (zvs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(zvs));
        if (zfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(zfs));
    }

    // Border colours (Kabini texwrap bordercolor: transparent black instead): the simple ones by BORDER_COLOR_TYPE,
    // others in the table at TA_BC_BASE_ADDR by BORDER_COLOR_PTR, one entry per colour; it grows past 64 entries with
    // the old ones copied; nearest filtering with GL_CLAMP does not use the border
    {
        static uint64_t bbump = 40u << 20;
        fb->vram_take = [](FbDev*, uint64_t bytes, uint64_t, uint64_t& off) { return off = bbump, bbump += bytes, true; };
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vo = vm.output(S::Sem::kPosition), vg = vm.output(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vo), S::msrc(vm.imm_f(0.25f, 0.5f, 0.0f, 1.0f)));
        vm.emit(S::Op::kMov, S::odst(vg), S::msrc(vm.imm_f(0.25f, 0.5f, 0.0f, 1.0f)));
        auto* bvs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        auto* bfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, tex_module(S::Stage::kFragment, S::Op::kTex, S::TexTarget::k2D)));
        CHECK(bvs && bfs);
        P::State bs;
        bs.vs = reinterpret_cast<P::Shader*>(bvs), bs.fs = reinterpret_cast<P::Shader*>(bfs);
        bs.color[0] = c8, bs.ncolor = 1;
        P::TexBinding& tb = bs.tex[1][0];
        tb.tex.fmt = P::PipeFmt::kR8G8B8A8Unorm, tb.tex.target = abi::PipeTexTarget::k2D, tb.tex.width = tb.tex.height = 8;
        tb.tex.depth = 1, tb.tex.levels = 1, tb.tex.pitch = 32, tb.tex.mem = {0x40000, 256};
        tb.samp.wrap[0] = tb.samp.wrap[1] = abi::PipeWrap::kClampToBorder, tb.samp.min = tb.samp.mag = abi::PipeFilter::kLinear;
        P::Draw bd;
        bd.count = 3, bd.prim = abi::PipePrim::kTriangles;
        auto word3 = [&](const float (&c)[4], uint32_t& ta) {
            std::memcpy(tb.samp.border, c, sizeof c);
            reset();
            const bool dok = bvs && bfs && pipe_draw_hook(fb, bs, bd);
            const std::vector<DrawRec> br = parse();
            if (!dok || br.size() != 1u) return ~0u;
            ta = br[0].reg.count(kCtxTaBcBaseAddr) ? br[0].reg.at(kCtxTaBcBaseAddr) : ~0u;
            return rdu(ud64(br[0], kShSpiUserDataPs0) + gcn_tex_dw(0) * 4u + 44u);
        };
        uint32_t ta = 0;
        const float black0[4] = {0, 0, 0, 0}, black1[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
        const float c0[4] = {0.25f, 0.5f, 0.75f, 0.8f}, c1[4] = {0.5f, 0.0f, 0.0f, 0.4f};
        CHECK(word3(black0, ta) == 0u && word3(black1, ta) == 1u << 30 && word3(white, ta) == 2u << 30);
        CHECK(word3(c0, ta) == 3u << 30 && ta == d->bc_off >> 8 && rdf(d->bc_off + 8u) == 0.75f);
        CHECK(word3(c1, ta) == (3u << 30 | 1u) && word3(c0, ta) == 3u << 30 && d->bc.size() == 2u);
        for (uint32_t i = 2u; i < 70u; ++i) {
            const float ci[4] = {float(i) / 128.0f, 0.0f, 1.0f, 0.5f};
            CHECK(word3(ci, ta) == (3u << 30 | i));
        }
        CHECK(d->bc_cap == 128u && ta == d->bc_off >> 8 && rdf(d->bc_off + 16u + 12u) == 0.4f && rdf(d->bc_off + 69u * 16u) == 69.0f / 128.0f);
        // integer textures: borders are bits; only all zero is the same in either reading, so every other one takes
        // the table (a preset's 1 would be 1.0 or integer 1 depending on the format)
        {
            tb.tex.fmt = P::PipeFmt::kR8G8B8A8Uint;
            auto bits = [](uint32_t a) { float c[4] = {0, 0, 0, 0}; std::memcpy(&c[3], &a, 4); return std::array<float, 4>{c[0], c[1], c[2], c[3]}; };
            auto word_bits = [&](uint32_t a) { const auto c = bits(a); const float cc[4] = {c[0], c[1], c[2], c[3]}; return word3(cc, ta); };
            const uint32_t n = static_cast<uint32_t>(d->bc.size());
            CHECK(word_bits(0u) == 0u);
            CHECK(word_bits(0x80000000u) == (3u << 30 | n) && rdu(d->bc_off + n * 16u + 12u) == 0x80000000u);
            CHECK(word_bits(0x3f800000u) == (3u << 30 | (n + 1u)) && rdu(d->bc_off + (n + 1u) * 16u + 12u) == 0x3f800000u);
            CHECK(word_bits(1u) == (3u << 30 | (n + 2u)));
            tb.tex.fmt = P::PipeFmt::kR8G8B8A8Unorm;
            CHECK(word3(black1, ta) == 1u << 30); // float textures keep the presets
        }
        tb.samp.wrap[0] = tb.samp.wrap[1] = abi::PipeWrap::kClamp, tb.samp.min = tb.samp.mag = abi::PipeFilter::kNearest;
        CHECK(word3(c1, ta) == 0u);
        // GL_ARB_texture_mirror_clamp_to_edge: S# CLAMP_X/Y/Z SQ_TEX_MIRROR_ONCE_LAST_TEXEL (3)
        tb.samp.wrap[0] = tb.samp.wrap[1] = tb.samp.wrap[2] = abi::PipeWrap::kMirrorClampToEdge;
        CHECK(word3(c1, ta) == 0u);
        {
            const std::vector<DrawRec> br = parse();
            abi::PipeCaps mc{};
            pipe_caps_hook(fb, mc);
            CHECK(br.size() == 1u && (rdu(ud64(br[0], kShSpiUserDataPs0) + gcn_tex_dw(0) * 4u + 32u) & 0x1FFu) == (3u | 3u << 3 | 3u << 6) &&
                  (mc.features2 & abi::kPipeFeat2MirrorClamp));
        }
        // the last draw for lost= (describe_draw)
        bs.zs = zsurf(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 0x300000, 0), bs.ds.depth_test = true;
        bs.tex[1][3] = bs.tex[1][0], bs.tex[1][3].tex.mem = {0x123400, 77777}, bfs->tex_mask |= 1u << 3;
        bd.instances = 2, bd.count = 6;
        reset();
        CHECK(pipe_draw_hook(fb, bs, bd));
        char note[256];
        gcn_draw_note_text(d->dbg_last, note, sizeof note);
        CHECK(std::strcmp(note, "p4,n6,x0,i2,c2:64x32,z14:64x32:1,v8/16/0/1,f8/24/0/1,t0:2:8x8:1:1:0:32@256k+256,"
                                "t3:2:8x8:1:1:0:32@1165k+77777") == 0);
        bfs->tex_mask = 1u;
        if (bvs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(bvs));
        if (bfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(bfs));
        fb->vram_take = nullptr;
    }

    // Target reads (kPipeFeat2TargetReads): a draw sampling texels that earlier draws wrote into its own targets
    // flushes the CB first (VS / PS partial flush, CB and DB metadata, SURFACE_SYNC CB_ACTION), its TC invalidate
    // follows; colour target 1 and a layer view inside a layered target count, an unrelated texture does not
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::msrc(vm.imm_f(0.25f, 0.5f, 0.0f, 1.0f)));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 0)), S::msrc(vm.imm_f(0.25f, 0.5f, 0.0f, 1.0f)));
        auto* tvs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        auto* tfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, tex_module(S::Stage::kFragment, S::Op::kTex, S::TexTarget::k2D)));
        abi::PipeCaps tc{};
        pipe_caps_hook(fb, tc);
        CHECK(tvs && tfs && (tc.features2 & abi::kPipeFeat2TargetReads));
        P::State ts;
        ts.vs = reinterpret_cast<P::Shader*>(tvs), ts.fs = reinterpret_cast<P::Shader*>(tfs);
        ts.color[0] = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x500000, 4);
        ts.color[0].target = abi::PipeTexTarget::k2DArray, ts.color[0].layers = 4, ts.color[0].mem.size *= 4u;
        ts.color[1] = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x580000, 4), ts.ncolor = 2;
        ts.blend[0].color_mask = ts.blend[1].color_mask = 0xF;
        P::TexBinding& tb = ts.tex[1][0];
        tb.tex.fmt = P::PipeFmt::kR8G8B8A8Unorm, tb.tex.target = abi::PipeTexTarget::k2D, tb.tex.width = 64, tb.tex.height = 32;
        tb.tex.depth = 1, tb.tex.levels = 1, tb.tex.pitch = 256, tb.tex.mem = {0x5C0000, 8192};
        P::Draw td;
        td.count = 3, td.prim = abi::PipePrim::kTriangles;
        // 1 when a CB flush (with its CB_ACTION sync) comes before the draw, then a TC invalidate before it; 0 without
        auto flushed = [&]() -> int {
            reset();
            g_syncs.clear();
            if (!tvs || !tfs || !pipe_draw_hook(fb, ts, td)) return -1;
            size_t fl = ~size_t{0}, cb = ~size_t{0}, inv = ~size_t{0}, dr = ~size_t{0};
            for (size_t i = 0; i + 1 < g_ring.size(); ++i) {
                if (fl == ~size_t{0} && g_ring[i] == pm4_type3(kPm4EventWrite, 1u) && g_ring[i + 1] == kEventFlushAndInvCbMeta) fl = i;
                if (dr == ~size_t{0} && (g_ring[i] >> 30) == 3u && (g_ring[i] >> 8 & 0xFFu) == kPm4DrawIndexAuto) dr = i;
            }
            const uint32_t tcs = kCoherTcActionEna | kCoherTcl1ActionEna;
            for (const auto& [at, coher] : g_syncs) {
                if (fl != ~size_t{0} && at > fl && cb == ~size_t{0} && (coher & kCoherCbActionEna)) cb = at;
                if (cb != ~size_t{0} && at >= cb && inv == ~size_t{0} && (coher & tcs) == tcs) inv = at;
            }
            if (fl == ~size_t{0}) return 0;
            return fl < cb && cb <= inv && inv < dr ? 1 : -2;
        };
        const int first = flushed(); // targets bound anew
        const int unrelated = flushed();
        tb.tex.mem = {0x580000, 8192}; // target 1
        const int t1 = flushed();
        tb.tex.mem = {0x500000 + 2u * 8192u, 8192}; // layer 2 of target 0
        const int layer = flushed();
        tb.tex.mem = {0x5C0000, 8192};
        const int after = flushed();
        CHECK(first == 1 && unrelated == 0 && t1 == 1 && layer == 1 && after == 0);
        if (tvs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(tvs));
        if (tfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(tfs));
    }

    // Logic ops (Kabini gl-1.1-xor: drawing twice did not restore the image): ROP3 func | func << 4 in
    // CB_COLOR_CONTROL for UNORM and integer targets, their blending off; float targets ignore it (ROP3 COPY with
    // blending), targets of both kinds are refused
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::msrc(vm.imm_f(0.25f, 0.5f, 0.0f, 1.0f)));
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor)), S::msrc(fm.imm_f(1.0f, 0.0f, 0.0f, 1.0f)));
        auto* lvs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        auto* lfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fm));
        CHECK(lvs && lfs);
        P::State ls;
        ls.vs = reinterpret_cast<P::Shader*>(lvs), ls.fs = reinterpret_cast<P::Shader*>(lfs);
        ls.color[0] = c8, ls.ncolor = 1;
        ls.blend[0].enable = true, ls.blend[0].src_rgb = ls.blend[0].src_a = abi::PipeBlendFactor::kSrcAlpha;
        ls.blend[0].logic = true;
        P::Draw ld;
        ld.count = 3, ld.prim = abi::PipePrim::kTriangles;
        auto run = [&](uint32_t& ctl, uint32_t& blend) {
            reset();
            const bool dok = lvs && lfs && pipe_draw_supported_hook(fb, ls, ld) && pipe_draw_hook(fb, ls, ld);
            const std::vector<DrawRec> lr = parse();
            if (!dok || lr.size() != 1u) return false;
            ctl = lr[0].reg.at(kCtxCbColorControl) >> 16 & 0xFFu, blend = lr[0].reg.at(kCtxCbBlend0Control);
            return true;
        };
        uint32_t ctl = 0, blend = 0;
        const struct { abi::PipeLogicOp op; uint32_t rop; } kOps[] = {
            {abi::PipeLogicOp::kXor, 0x66u}, {abi::PipeLogicOp::kClear, 0x00u}, {abi::PipeLogicOp::kSet, 0xFFu},
            {abi::PipeLogicOp::kInvert, 0x55u}, {abi::PipeLogicOp::kNoop, 0xAAu}, {abi::PipeLogicOp::kAndReverse, 0x44u},
            {abi::PipeLogicOp::kCopyInverted, 0x33u}, {abi::PipeLogicOp::kCopy, 0xCCu}};
        for (const auto& k : kOps) {
            ls.blend[0].logic_op = k.op;
            CHECK(run(ctl, blend) && ctl == k.rop && (blend >> 30 & 1u) == (k.rop == 0xCCu ? 1u : 0u));
        }
        ls.blend[0].logic_op = abi::PipeLogicOp::kXor;
        ls.color[0] = surf(P::PipeFmt::kR16G16B16A16Float, 64, 32, 0x100000, 8);
        CHECK(run(ctl, blend) && ctl == 0xCCu && (blend >> 30 & 1u));
        ls.color[1] = c8, ls.ncolor = 2;
        reset();
        CHECK(!pipe_draw_supported_hook(fb, ls, ld));
        if (lvs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(lvs));
        if (lfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(lfs));
    }

    // Edge flags (Kabini gl-1.0-edgeflag: all edges drawn): polygons drawn as lines take a VS variant that reads the
    // vertex's byte (R8 UINT V# at kGcnVtxEdgeOff, stride from the state) and exports 0 / 1 in the misc vector's y,
    // with USE_VTX_EDGE_FLAG and VS_OUT_MISC_VEC_ENA; filled polygons and lines keep the plain VS
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::msrc(vm.imm_f(0.25f, 0.5f, 0.0f, 1.0f)));
        GcnCgOpts eo;
        eo.edge_flag = true;
        GcnShaderProg pg;
        GcnPipeShader mt;
        bool v = gcn_compile_pipe_shader(GcnGen::kVi, vm, pg, mt, eo) && mt.edge_flag && mt.pos_exports == 2u;
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        e.fmt_io = cs_fmt;
        const uint8_t swz[4] = {4, 0, 0, 0};
        write_vsharp(reinterpret_cast<volatile uint32_t*>(&e.mem[0x100 + kGcnVtxEdgeOff]), 0x800, 3u, 192u, kGcnBufFmt8, // the emulator bounds bytes
                     kGcnBufNumUint, swz);
        for (uint32_t l = 0; l < 64u; ++l) e.mem[0x800 + l * 3u] = static_cast<uint8_t>(l % 3u == 0u ? 0u : l);
        e.s[0] = 0x100, e.s[1] = 0;
        for (int l = 0; l < 64; ++l) e.V(0, l) = static_cast<uint32_t>(l);
        e.exec = ~0ull;
        v = v && e.run();
        const GcnEmu::Export* p1 = nullptr;
        for (const auto& x : e.exports)
            if (x.target == 13) p1 = &x;
        v = v && p1 && (p1->en & 2u);
        for (uint32_t l = 0; v && l < 64u; ++l) v = p1->val[1][l] == (l % 3u == 0u ? 0u : 1u);
        if (!v) std::printf("edge flag VS: %s\n", e.err.c_str());
        CHECK(v);
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor)), S::msrc(fm.imm_f(1.0f, 0.0f, 0.0f, 1.0f)));
        auto* evs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        auto* efs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fm));
        CHECK(evs && efs);
        P::State es;
        es.vs = reinterpret_cast<P::Shader*>(evs), es.fs = reinterpret_cast<P::Shader*>(efs);
        es.color[0] = c8, es.ncolor = 1;
        es.edge.on = true, es.edge.mem = {0x48000, 64}, es.edge.stride = 4;
        es.rs.poly_front = es.rs.poly_back = abi::PipePolyMode::kLine;
        P::Draw ed;
        ed.count = 3, ed.prim = abi::PipePrim::kTriangles;
        auto draw = [&](uint32_t& cntl, uint32_t& vtab) {
            reset();
            const bool dok = evs && efs && pipe_draw_hook(fb, es, ed);
            const std::vector<DrawRec> er = parse();
            if (!dok || er.size() != 1u) return false;
            cntl = er[0].reg.at(kCtxPaClVsOutCntl), vtab = static_cast<uint32_t>(ud64(er[0], kShSpiUserDataVs0));
            return true;
        };
        uint32_t cntl = 0, vt = 0;
        CHECK(draw(cntl, vt) && (cntl & (1u << 17 | 1u << 21)) == (1u << 17 | 1u << 21) &&
              vsharp_base(vt + kGcnVtxEdgeOff) == 0x48000u && (rdu(vt + kGcnVtxEdgeOff + 4u) >> 16 & 0x3FFFu) == 4u &&
              rdu(vt + kGcnVtxEdgeOff + 8u) == 16u);
        es.rs.poly_front = es.rs.poly_back = abi::PipePolyMode::kFill;
        CHECK(draw(cntl, vt) && !(cntl & 1u << 17));
        es.rs.poly_front = abi::PipePolyMode::kPoint, ed.prim = abi::PipePrim::kLines;
        CHECK(draw(cntl, vt) && !(cntl & 1u << 17));
        if (evs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(evs));
        if (efs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(efs));
    }

    // Linear textures: LINEAR_GENERAL rows at least 64 texels apart (Kabini read 8-byte texels' rows 32 apart as 64)
    for (P::PipeFmt pf : {P::PipeFmt::kR8Unorm, P::PipeFmt::kR16Unorm, P::PipeFmt::kR8G8B8A8Unorm,
                          P::PipeFmt::kR16G16B16A16Unorm, P::PipeFmt::kR32G32B32A32Float}) {
        P::State ts;
        P::TexBinding& tb = ts.tex[1][0];
        const uint32_t bpp = P::fmt_info(pf).bytes;
        tb.tex.fmt = pf, tb.tex.target = abi::PipeTexTarget::k2D, tb.tex.width = tb.tex.height = 31, tb.tex.depth = 1;
        tb.tex.levels = 1, tb.tex.pitch = 31u * bpp, tb.tex.mem = {0x40000, 31u * 31u * bpp};
        reset();
        const uint64_t tab = build_tex_table(d, ts, 1u, 1u, false);
        const uint32_t pitch = ((rdu(tab + 16) >> 13) & 0x3FFFu) + 1u, want = bpp >= 4u ? 64u : 256u / bpp;
        CHECK(pitch == want && (bpp < 4u || (g_dma.size() == 31u && g_dma[1].dst - g_dma[0].dst == uint64_t{want} * bpp &&
                                             g_dma[1].src - g_dma[0].src == 31u * bpp)));
    }
    // Uniform blocks: buffer handles in cbufs 1..12 of both stages, V#s in the stage's table as si_set_constant_buffer
    // binds them; offsets past the 4 KiB MUBUF immediate load through a VGPR offset (64 KiB blocks)
    {
        abi::PipeCaps pc{};
        pipe_caps_hook(fb, pc);
        CHECK(pc.max_cbuf_vec4s == 4096u);
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vp = vm.input(S::Sem::kGeneric, 0), vo = vm.output(S::Sem::kPosition);
        const uint32_t vg = vm.output(S::Sem::kGeneric, 0), vt = vm.temp();
        vm.cbuf(12, 4096);
        vm.cbuf(1, 16);
        vm.emit(S::Op::kAdd, S::rdst(vt), S::isrc(vp), S::csrc(12, 4095));
        vm.emit(S::Op::kMov, S::odst(vo), S::rsrc(vt));
        vm.emit(S::Op::kMov, S::odst(vg), S::csrc(1, 2));
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t fi = fm.input(S::Sem::kGeneric, 0), fo = fm.output(S::Sem::kColor), ft = fm.temp();
        fm.cbuf(5, 4);
        fm.cbuf(12, 4096);
        fm.emit(S::Op::kMul, S::rdst(ft), S::isrc(fi), S::csrc(5, 3));
        fm.emit(S::Op::kAdd, S::odst(fo), S::rsrc(ft), S::csrc(12, 3000));
        auto* ubvs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        auto* ubfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fm));
        CHECK(ubvs && ubfs && ubvs->cbuf_mask == (1u << 12 | 1u << 1) && ubfs->cbuf_mask == (1u << 12 | 1u << 5));
        g_ubo_vs = ubvs, g_ubo_fs = ubfs;
        if (ubvs && ubfs) {
            P::State us;
            us.vs = reinterpret_cast<P::Shader*>(ubvs), us.fs = reinterpret_cast<P::Shader*>(ubfs);
            us.color[0] = c8, us.ncolor = 1;
            us.vb[0].mem = {0x20000, 4096}, us.vb[0].stride = 16;
            us.attrib[0] = {0u, 0u, P::PipeFmt::kR32G32B32A32Float, 0u}, us.nattrib = 1;
            us.cb[0][12].mem = {0x500000, 65536}, us.cb[0][12].bytes = 65536;
            us.cb[0][1].mem = {0x510000, 256}, us.cb[0][1].bytes = 48;
            us.cb[1][5].mem = {0x510100, 256}, us.cb[1][5].bytes = 64;
            us.cb[1][12].mem = {0x520000, 65536}, us.cb[1][12].bytes = 65536;
            P::Draw ud;
            ud.count = 3, ud.prim = abi::PipePrim::kTriangles;
            reset();
            CHECK(pipe_draw_supported_hook(fb, us, ud));
            ok = pipe_draw_hook(fb, us, ud);
            r = parse();
            CHECK(ok && r.size() == 1u);
            if (r.size() == 1u) {
                const uint64_t vc = ud64(r[0], kShSpiUserDataVs0 + 8), fc = ud64(r[0], kShSpiUserDataPs0 + 8);
                CHECK(vsharp_base(vc + 12u * 16u) == 0x500000u && rdu(vc + 12u * 16u + 8u) == 65536u);
                CHECK(vsharp_base(vc + 16u) == 0x510000u && rdu(vc + 16u + 8u) == 48u);
                CHECK(vsharp_base(fc + 5u * 16u) == 0x510100u && rdu(fc + 5u * 16u + 8u) == 64u);
                CHECK(vsharp_base(fc + 12u * 16u) == 0x520000u && rdu(fc + 12u * 16u + 8u) == 65536u);
                // RSRC1: VGPRS and SGPRS in allocation granules minus one (si_shader_encode_vgprs/sgprs), DX10_CLAMP
                auto rsrc1 = [](const GcnPipeShader* sh) {
                    return (sh->num_vgprs / 4u - 1u) | (sh->num_sgprs / 8u - 1u) << 6 | 0xC0u << 12 | 1u << 21;
                };
                const uint32_t sg = d->gen == GcnGen::kVi ? 16u : 8u;
                CHECK(ubvs->num_vgprs % 4u == 0 && ubvs->num_sgprs % sg == 0 && ubfs->num_vgprs % 4u == 0 &&
                      ubfs->num_sgprs % sg == 0);
                CHECK((r[0].reg.at(kShSpiPgmLoVs + 8) >> 24 & 3u) == (ubvs->uses_instance_id ? 3u : 0u)); // VGPR_COMP_CNT
                CHECK((r[0].reg.at(kShSpiPgmLoVs + 8) & ~(3u << 24)) == rsrc1(ubvs) &&
                      r[0].reg.at(kShSpiPgmLoPs + 8) == rsrc1(ubfs));
            }
            // 8-bit indices: INDEX_TYPE 8 from GFX8 on, else widened to 16 bits in the vertex pool, restart 0xFF -> 0xFFFF
            for (const GcnGen gen : {GcnGen::kCik, GcnGen::kVi}) {
                const GcnGen g0 = d->gen;
                d->gen = gen;
                const uint8_t idx8[8] = {7, 6, 5, 0xFF, 4, 3, 2, 1};
                std::memcpy(&g_vram[0x530000], idx8, 8);
                us.ib.mem = {0x530000, 8}, us.ib.index_bytes = 1, us.ib.restart = true, us.ib.restart_index = 0xFFu;
                P::Draw id;
                id.count = 6, id.first = 2, id.prim = abi::PipePrim::kTriangles, id.indexed = true;
                reset();
                CHECK(pipe_draw_supported_hook(fb, us, id) && pipe_draw_hook(fb, us, id));
                uint32_t type = ~0u, base_lo = 0u, cnt = 0u, maxi = 0u, reset_idx = 0u;
                for (size_t i = 0; i < g_ring.size();) {
                    const uint32_t h = g_ring[i];
                    if ((h & 0xFFFF0000u) == 0xDEAD0000u) { ++i; continue; }
                    const uint32_t op = (h >> 8) & 0xFFu, n = ((h >> 16) & 0x3FFFu) + 1u;
                    if (op == kPm4IndexType) type = g_ring[i + 1];
                    if (op == kPm4DrawIndex2) maxi = g_ring[i + 1], base_lo = g_ring[i + 2], cnt = g_ring[i + 4];
                    if (op == kPm4SetContextReg && kPm4ContextRegBase + g_ring[i + 1] * 4u == kCtxVgtMultiPrimIbResetIndx) reset_idx = g_ring[i + 2];
                    i += 1u + n;
                }
                const uint64_t src = base_lo - static_cast<uint32_t>(d->vram_mc_base);
                if (gen == GcnGen::kVi) {
                    CHECK(type == 2u && src == 0x530002u && maxi == 8u && cnt == 6u && reset_idx == 0xFFu);
                } else {
                    uint16_t w[6] = {};
                    if (src + 12u <= g_vram.size()) std::memcpy(w, &g_vram[src], 12);
                    CHECK(type == 0u && maxi == 6u && cnt == 6u && reset_idx == 0xFFFFu && w[0] == 5u && w[1] == 0xFFFFu &&
                          w[2] == 4u && w[5] == 1u);
                }
                d->gen = g0;
            }
            // A restart index the index type cannot hold never restarts (GL 4.6 section 10.3.6): RESET_EN off
            for (const uint32_t bytes : {1u, 2u})
                for (const uint32_t ri : {0xFFFFFFFFu, bytes == 1 ? 0xFFu : 0xFFFFu}) {
                    const GcnGen g0 = d->gen;
                    d->gen = GcnGen::kCik;
                    const uint16_t idx16[8] = {7, 6, 5, 0xFFFF, 4, 3, 2, 1};
                    const uint8_t idx8[8] = {7, 6, 5, 0xFF, 4, 3, 2, 1};
                    std::memcpy(&g_vram[0x530000], bytes == 1 ? static_cast<const void*>(idx8) : idx16, 8 * bytes);
                    us.ib.mem = {0x530000, 8 * bytes}, us.ib.index_bytes = bytes, us.ib.restart = true, us.ib.restart_index = ri;
                    P::Draw id;
                    id.count = 6, id.first = 2, id.prim = abi::PipePrim::kTriangles, id.indexed = true;
                    reset();
                    CHECK(pipe_draw_supported_hook(fb, us, id) && pipe_draw_hook(fb, us, id));
                    uint32_t reset_en = ~0u, reset_idx = ~0u, base_lo = 0u;
                    for (size_t i = 0; i < g_ring.size();) {
                        const uint32_t h = g_ring[i];
                        if ((h & 0xFFFF0000u) == 0xDEAD0000u) { ++i; continue; }
                        const uint32_t op = (h >> 8) & 0xFFu, n = ((h >> 16) & 0x3FFFu) + 1u;
                        const uint32_t reg = kPm4ContextRegBase + g_ring[i + 1] * 4u;
                        if (op == kPm4SetContextReg && reg == kCtxVgtMultiPrimIbResetEn) reset_en = g_ring[i + 2];
                        if (op == kPm4SetContextReg && reg == kCtxVgtMultiPrimIbResetIndx) reset_idx = g_ring[i + 2];
                        if (op == kPm4DrawIndex2) base_lo = g_ring[i + 2];
                        i += 1u + n;
                    }
                    const bool fits = ri != 0xFFFFFFFFu;
                    CHECK(reset_en == (fits ? 1u : 0u));
                    if (fits) CHECK(reset_idx == 0xFFFFu);
                    if (bytes == 1) { // widened copy: 0xFF stays a vertex unless it is the restart index
                        const uint64_t src = base_lo - static_cast<uint32_t>(d->vram_mc_base);
                        uint16_t w[6] = {};
                        if (src + 12u <= g_vram.size()) std::memcpy(w, &g_vram[src], 12);
                        CHECK(w[0] == 5u && w[1] == (fits ? 0xFFFFu : 0xFFu) && w[2] == 4u);
                    }
                    d->gen = g0;
                }
            us.ib = {};
            // gl_FragColor into RGBA8 and R32UI: a variant exporting FP16 and 32_AR, the integer target unblended
            fm.color0_all = true;
            auto* bfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fm));
            CHECK(bfs && bfs->col_fmt == kGcnSpiFp16Abgr && bfs->variants);
            if (bfs) {
                us.fs = reinterpret_cast<P::Shader*>(bfs);
                us.color[1] = surf(P::PipeFmt::kR32Uint, 64, 32, 0x600000, 4), us.ncolor = 2;
                us.blend[1].enable = true;
                for (int pass = 0; pass < 2; ++pass) {
                    reset();
                    ok = pipe_draw_hook(fb, us, ud);
                    r = parse();
                    CHECK(ok && r.size() == 1u && bfs->variants->list.size() == 1u);
                    if (r.size() != 1u || bfs->variants->list.size() != 1u) break;
                    const GcnPipeShader* v = bfs->variants->list[0];
                    CHECK(v->rt_count == 2u && v->col_fmt == (kGcnSpiFp16Abgr | kGcnSpi32Ar << 4) &&
                          r[0].reg.at(kCtxSpiShaderColFormat) == v->col_fmt &&
                          r[0].reg.at(kCtxCbShaderMask) == (0xFu | 0x9u << 4) &&
                          r[0].reg.at(kShSpiPgmLoPs) == static_cast<uint32_t>(v->code_off >> 8));
                    const uint32_t info1 = r[0].reg.at(kCtxCbColor0Base + kCtxCbColorStride + 0x10);
                    CHECK((info1 >> 16 & 1u) && r[0].reg.at(kCtxCbBlend0Control + 4) == 0u);
                }
                // eight targets (CB_COLOR0..7): gl_FragColor exports to each, every CB_COLORi and blend set
                for (uint32_t i = 2u; i < 8u; ++i) us.color[i] = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x600000 + i * 0x10000, 4);
                us.ncolor = 8;
                us.blend[7].enable = true;
                CHECK(kPipeMaxTargets == 8u);
                reset();
                ok = pipe_draw_hook(fb, us, ud);
                r = parse();
                CHECK(ok && r.size() == 1u && bfs->variants->list.size() == 2u);
                if (r.size() == 1u && bfs->variants->list.size() == 2u) {
                    const GcnPipeShader* v = bfs->variants->list[1];
                    uint32_t want = kGcnSpiFp16Abgr | kGcnSpi32Ar << 4;
                    for (uint32_t i = 2u; i < 8u; ++i) want |= kGcnSpiFp16Abgr << (i * 4u);
                    CHECK(v->rt_count == 8u && v->col_fmt == want && r[0].reg.at(kCtxSpiShaderColFormat) == want &&
                          r[0].reg.at(kCtxCbShaderMask) == 0xFFFFFF9Fu);
                    CHECK(r[0].reg.at(kCtxCbColor0Base + 7u * kCtxCbColorStride) == (0x670000u >> 8) &&
                          r[0].reg.at(kCtxCbColor0Base + 7u * kCtxCbColorStride + 0x10) != 0u &&
                          (r[0].reg.at(kCtxCbBlend0Control + 7u * 4u) >> 30 & 1u));
                }
                for (uint32_t i = 2u; i < 8u; ++i) us.color[i] = {};
                us.ncolor = 2, us.blend[7].enable = false;
                // a shader writing colour 0 only: target 1 gets no export (ZERO), the default code serves
                fm.color0_all = false;
                auto* ofs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fm));
                CHECK(ofs != nullptr);
                if (ofs) {
                    us.fs = reinterpret_cast<P::Shader*>(ofs);
                    us.color[1].fmt = P::PipeFmt::kR8G8B8A8Unorm;
                    reset();
                    ok = pipe_draw_hook(fb, us, ud);
                    r = parse();
                    CHECK(ok && r.size() == 1u && ofs->variants->list.size() == 0u &&
                          r[0].reg.at(kCtxSpiShaderColFormat) == kGcnSpiFp16Abgr && r[0].reg.at(kCtxCbShaderMask) == 0xFu &&
                          r[0].reg.at(kCtxCbTargetMask) == (us.blend[0].color_mask & 0xFu));
                    pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(ofs));
                }
                us.color[1] = {}, us.ncolor = 1, us.blend[1].enable = false;
                pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(bfs));
            }
        }
    }

    // Mip chains of depth textures in the DB layout (addrlib's 1D tiled levels, pow2-padded from the level 0 pitch;
    // offsets worked out by hand from ac_surface gfx6_compute_level)
    {
        GcnZsLayout l;
        CHECK(gcn_zs_level(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 7, 2, l) && l.z_off == 10240u && l.pitch_px == 16u &&
              l.height_px == 8u && l.z_bytes == 512u && l.s_off == 14336u && l.s_bytes == 256u && l.total == 15616u &&
              l.base_pitch_px == 64u);
        CHECK(gcn_zs_level(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 7, 6, l) && l.z_off == 11520u && l.pitch_px == 8u &&
              l.s_off == 15360u);
        CHECK(gcn_zs_level(P::PipeFmt::kZ16Unorm, 100, 50, 3, 2, l) && l.z_off == 20480u && l.pitch_px == 32u &&
              l.height_px == 16u && l.total == 21504u);
        P::Texture tt;
        tt.fmt = P::PipeFmt::kZ24UnormS8Uint, tt.target = abi::PipeTexTarget::k2D, tt.width = 64, tt.height = 32;
        tt.levels = 7;
        CHECK(pipe_tex_size_hook(fb, tt) == 15616u);
        tt.target = abi::PipeTexTarget::k3D, tt.depth = 4;
        CHECK(pipe_tex_size_hook(fb, tt) == 0u);
        tt.target = abi::PipeTexTarget::k2D, tt.depth = 1, tt.fmt = P::PipeFmt::kR8G8B8A8Unorm;
        CHECK(pipe_tex_size_hook(fb, tt) == 11776u); // colour chains: LINEAR_ALIGNED
        tt.fmt = P::PipeFmt::kZ24UnormS8Uint;
        tt.fmt = P::PipeFmt::kZ24UnormS8Uint, tt.driver_layout = true, tt.mem = {0x700000u, 15616u};

        // Rendering into level 2: the DB addresses the level's Z and stencil planes with its pitch and height
        P::Surface lv = zs_tex_surface(tt, 2);
        CHECK(db_layout(lv) && !lv.pitch && lv.width == 16u && lv.height == 8u);
        reset();
        P::State zst;
        zst.zs = lv;
        P::Clear zc2;
        zc2.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, zc2.depth = 1.0f, zc2.stencil = 3;
        zst.ds.depth_write = true, zst.ds.front.writemask = 0xFF;
        CHECK(pipe_clear_hook(fb, zst, zc2) && g_dma.size() == 2u);
        if (g_dma.size() == 2u)
            CHECK(g_dma[0].dst == 0x700000u + 10240u && g_dma[0].bytes == 512u && g_dma[1].dst == 0x700000u + 14336u &&
                  g_dma[1].bytes == 256u);
        reset();
        zst.scissor_en = true, zst.scissor = {0, 0, 8, 8};
        ok = pipe_clear_hook(fb, zst, zc2);
        r = parse();
        CHECK(ok && r.size() == 1u);
        if (r.size() == 1u) {
            const DrawRec& a = r[0];
            CHECK(a.reg.at(kCtxDbZReadBase) == (0x700000u + 10240u) >> 8 &&
                  a.reg.at(kCtxDbStencilReadBase) == (0x700000u + 14336u) >> 8 &&
                  a.reg.at(kCtxDbDepthSize) == (1u | 0u << 11) && a.reg.at(kCtxDbDepthSlice) == 1u);
        }

        // Sampling the chain: level 0 base and pitch, BASE_LEVEL..LAST_LEVEL, POW2_PAD, LOD clamp and MIP_FILTER
        reset();
        P::State* ms = meta_state(d);
        ms->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        ms->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaSample));
        ms->color[0] = c8, ms->ncolor = 1;
        P::TexBinding& tb = ms->tex[1][0];
        tb.tex = tt, tb.tex.base_level = 1, tb.tex.max_level = 4;
        tb.samp.mip = abi::PipeMipFilter::kLinear, tb.samp.min_lod = 0.5f, tb.samp.max_lod = 3.0f;
        tb.samp.compare = static_cast<uint32_t>(abi::PipeCompare::kLessEqual);
        const float tc0[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
        r = parse();
        CHECK(ok && r.size() == 1u);
        if (r.size() == 1u) {
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            CHECK(uint64_t{rdu(tx)} << 8 == 0x700000u && ((rdu(tx + 4) >> 20) & 0x3Fu) == kGcnImgFmt8_24);
            CHECK(((rdu(tx + 12) >> 12) & 0xFu) == 1u && ((rdu(tx + 12) >> 16) & 0xFu) == 4u &&
                  ((rdu(tx + 12) >> 20) & 0x1Fu) == kGcnDbTileModeIndex && ((rdu(tx + 12) >> 25) & 1u) == 1u);
            CHECK(((rdu(tx + 16) >> 13) & 0x3FFFu) == 63u && (rdu(tx + 8) & 0x3FFFu) == 63u);
            CHECK(rdu(tx + 36) == (128u | 768u << 12) && ((rdu(tx + 40) >> 26) & 3u) == 2u);
            // DEPTH_COMPARE_FUNC in SQ_IMG_SAMP_WORD0 bits 12-14 (gfx6.json), MAX_ANISO_RATIO (9-11) clear
            CHECK(((rdu(tx + 32) >> 12) & 7u) == kGcnCmpLEqual && ((rdu(tx + 32) >> 9) & 7u) == 0u);
        }

        // GL's render target copy into a level (mirrored): Z24S8 draws into the level from the BO's planes
        reset();
        const P::Surface rb = zsurf(P::PipeFmt::kZ24UnormS8Uint, 32, 16, 0x600000, 4);
        lv = zs_tex_surface(tt, 1);
        ok = pipe_blit_hook(fb, lv, {0, 0, 32, 16}, rb, {0, 0, 32, 16}, abi::PipeFilter::kNearest, false, true);
        r = parse();
        CHECK(ok && r.size() == 10u && !d->base.pipe_reason);
        if (r.size() == 10u) CHECK(r[0].reg.at(kCtxDbZReadBase) == (0x700000u + 8192u) >> 8);
        // Reading level 2 back: the plane views start at the level
        reset();
        std::vector<uint32_t> lvl(16u * 8u);
        ok = pipe_tex_read_hook(fb, tt, 2, 0, 0, 0, 16, 8, lvl.data());
        r = parse();
        CHECK(ok && r.size() == 1u);
        if (r.size() == 1u) {
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            CHECK(uint64_t{rdu(tx)} << 8 == 0x700000u + 10240u && uint64_t{rdu(tx + 48)} << 8 == 0x700000u + 14336u &&
                  ((rdu(tx + 16) >> 13) & 0x3FFFu) == 15u && ((rdu(tx + 64) >> 13) & 0x3FFFu) == 15u);
        }
    }

    // Colour mip chains in addrlib's GFX6-8 LINEAR_ALIGNED layout with pow2Pad; offsets worked out by hand from
    // ac_surface gfx6_compute_level and addrlib (PostComputeMipLevel, SiLib linear pitch and slice alignment)
    {
        GcnTexLevel l;
        // RGBA8 64x32, 7 levels: 8192, 2048, 512, then 256-byte levels whose pitch grows to a 64-texel slice
        CHECK(gcn_tex_level(4, 64, 32, 1, false, 7, 0, 0, l) && l.off == 0u && l.pitch_px == 64u &&
              l.base_pitch_px == 64u && l.total == 11776u);
        CHECK(gcn_tex_level(4, 64, 32, 1, false, 7, 2, 0, l) && l.off == 10240u && l.pitch_px == 16u && l.height == 8u);
        CHECK(gcn_tex_level(4, 64, 32, 1, false, 7, 4, 0, l) && l.off == 11008u && l.pitch_px == 32u && l.height == 2u &&
              l.slice_bytes == 256u);
        CHECK(gcn_tex_level(4, 64, 32, 1, false, 7, 5, 0, l) && l.off == 11264u && l.pitch_px == 64u);
        // Non-pow2 100x60: level 0 padded to 128x64, later levels from its pitch
        CHECK(gcn_tex_level(4, 100, 60, 1, false, 7, 4, 0, l) && l.off == 43520u && l.pitch_px == 16u &&
              l.height == 4u && l.base_pitch_px == 128u && l.total == 44288u);
        // R8: 64-texel pitch steps, 256-texel slices; RGBA32F: 8-texel steps, 64-texel slices
        CHECK(gcn_tex_level(1, 16, 16, 1, false, 5, 3, 0, l) && l.off == 1792u && l.pitch_px == 128u && l.total == 2304u);
        CHECK(gcn_tex_level(16, 8, 8, 1, false, 4, 2, 0, l) && l.off == 2048u && l.pitch_px == 32u && l.total == 4096u);
        // Cube 16x16: six faces in eight slices per level; 3D 8x8x5: 8, 2, 1, 1 slices; arrays of 3 in 4
        CHECK(gcn_tex_level(4, 16, 16, 6, false, 5, 2, 5, l) && l.off == 12288u + 5u * 256u && l.total == 18432u);
        CHECK(gcn_tex_level(4, 8, 8, 5, true, 4, 1, 1, l) && l.off == 4096u + 256u && l.total == 5120u);
        CHECK(!gcn_tex_level(4, 8, 8, 5, true, 4, 1, 2, l));
        CHECK(gcn_tex_level(4, 32, 32, 3, false, 2, 1, 3, l) && l.off == 16384u + 3u * 1024u && l.total == 20480u);
        CHECK(!gcn_tex_level(12, 8, 8, 1, false, 2, 0, 0, l)); // 96-bit texels have no chains
        // 4x4 blocks: pow2 padding in texels, pitches and rows in blocks; level 0 whole blocks
        CHECK(gcn_tex_level(8, 64, 64, 1, false, 7, 0, 0, l, 4) && l.pitch_px == 16u && l.height == 16u &&
              l.base_pitch_px == 16u && l.total == 5120u);
        CHECK(gcn_tex_level(8, 64, 64, 1, false, 7, 1, 0, l, 4) && l.off == 2048u && l.pitch_px == 8u && l.height == 8u);
        CHECK(gcn_tex_level(8, 64, 64, 1, false, 7, 2, 0, l, 4) && l.off == 2560u && l.pitch_px == 16u && l.height == 4u);
        CHECK(gcn_tex_level(8, 64, 64, 1, false, 7, 3, 0, l, 4) && l.off == 3072u && l.pitch_px == 32u && l.height == 2u);
        CHECK(gcn_tex_level(8, 64, 64, 1, false, 7, 6, 0, l, 4) && l.off == 4608u && l.pitch_px == 64u && l.height == 1u);
        CHECK(gcn_tex_level(16, 10, 6, 1, false, 2, 0, 0, l, 4) && l.pitch_px == 32u && l.height == 2u);
        CHECK(gcn_tex_level(16, 10, 6, 1, false, 2, 1, 0, l, 4) && l.off == 1024u && l.pitch_px == 64u &&
              l.height == 1u && l.total == 2048u);
        CHECK(gcn_tex_level(8, 256, 256, 1, false, 3, 1, 0, l, 4) && l.off == 32768u && l.pitch_px == 32u && l.height == 32u);
        CHECK(!gcn_tex_level(8, 64, 64, 1, false, 7, 0, 0, l, 2));
        // gcn_tex_level0_macro (col_tiling's per-draw shortcut) decides level 0 as the whole chain walk does
        {
            uint32_t cases = 0, same = 0, macro = 0;
            for (const uint32_t bpe : {1u, 2u, 4u, 8u, 16u})
                for (const uint32_t blk : {1u, 4u}) {
                    GcnMacroLayout ml;
                    GcnTex2d t2;
                    if (!gcn_tex_2d(d, bpe, ml, t2)) continue;
                    for (uint32_t w = 1u; w <= 700u; w += w < 40u ? 1u : 23u)
                        for (uint32_t h = 1u; h <= 700u; h += h < 40u ? 3u : 29u)
                            for (const uint32_t lv : {1u, 2u, 5u, 10u})
                                for (const bool is3d : {false, true}) {
                                    GcnTexLevel l0;
                                    const bool full = gcn_tex_level(bpe, w, h, 3u, is3d, lv, 0u, 0u, l0, blk, gcn_interleave(d), &t2) && l0.macro;
                                    const bool fast = gcn_tex_level0_macro(bpe, w, h, 3u, is3d, lv, blk, gcn_interleave(d), &t2);
                                    ++cases, same += full == fast, macro += full;
                                }
                }
            CHECK(cases > 10000u && same == cases && macro > 100u && macro < cases);
            if (same != cases) std::printf("level 0 macro: %u of %u agree\n", same, cases);
        }

        // linear colour chains (tex_2d off: the switch for comparisons on hardware)
        d->tex_2d = false;
        P::Texture ct;
        ct.fmt = P::PipeFmt::kR8G8B8A8Unorm, ct.width = 64, ct.height = 32, ct.levels = 7;
        CHECK(pipe_tex_size_hook(fb, ct) == 11776u);
        ct.levels = 1;
        CHECK(pipe_tex_size_hook(fb, ct) == 0u); // single levels stay linear
        ct.levels = 7, ct.fmt = P::PipeFmt::kR32Uint;
        CHECK(pipe_tex_size_hook(fb, ct) == 11776u); // integer chains as any other 4-byte texels
        ct.fmt = P::PipeFmt::kR32G32B32Uint;
        CHECK(pipe_tex_size_hook(fb, ct) == 0u); // no IMG_DATA_FORMAT for sampling
        ct.fmt = P::PipeFmt::kR8G8B8A8Unorm, ct.target = abi::PipeTexTarget::kCube, ct.width = ct.height = 16;
        ct.depth = 6, ct.levels = 5;
        CHECK(pipe_tex_size_hook(fb, ct) == 18432u);
        ct.target = abi::PipeTexTarget::k3D, ct.width = ct.height = 8, ct.depth = 5, ct.levels = 4;
        CHECK(pipe_tex_size_hook(fb, ct) == 5120u);
        ct.target = abi::PipeTexTarget::k2D, ct.width = 64, ct.height = 32, ct.depth = 1, ct.levels = 7;
        ct.driver_layout = true, ct.mem = {0x780000u, 11776u};

        // Uploads and readback are CPU rows at the level: level 4 is 4x2 with a 128-byte pitch
        reset();
        const uint32_t up[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        CHECK(pipe_tex_write_hook(fb, ct, 4, 0, 0, 0, 4, 2, up));
        uint32_t got[8] = {};
        std::memcpy(got, &g_vram[0x780000u + 11008u], 16), std::memcpy(got + 4, &g_vram[0x780000u + 11008u + 128u], 16);
        CHECK(!std::memcmp(got, up, sizeof(up)));
        uint32_t back[3] = {};
        CHECK(pipe_tex_read_hook(fb, ct, 4, 0, 1, 1, 3, 1, back) && back[0] == 6u && back[2] == 8u);
        CHECK(!pipe_tex_write_hook(fb, ct, 4, 0, 1, 0, 4, 2, up) && why(*d, "texture region"));
        CHECK(!pipe_tex_write_hook(fb, ct, 4, 1, 0, 0, 4, 2, up) && why(*d, "texture region"));
        // Chain layouts by BO offset (col_chain_level0): every lookup equals a fresh layout, through growth, offsets
        // reused by other textures, tile switch and chip changes, and BOs freed in ranges; the probe chains stay whole
        {
            const bool t2d0 = d->tex_2d;
            const GcnGen g0 = d->gen;
            std::mt19937 rng(77);
            const P::PipeFmt fmts[] = {P::PipeFmt::kR8G8B8A8Unorm, P::PipeFmt::kR16Uint, P::PipeFmt::kR32G32Float,
                                       P::PipeFmt::kR8Unorm, P::PipeFmt::kBc1Unorm, P::PipeFmt::kR32G32B32A32Uint};
            const abi::PipeTexTarget tgs[] = {abi::PipeTexTarget::k2D, abi::PipeTexTarget::k2DArray, abi::PipeTexTarget::k3D,
                                              abi::PipeTexTarget::k1D};
            auto eq = [](const GcnTexLevel& a, const GcnTexLevel& b) {
                return a.pitch_px == b.pitch_px && a.height == b.height && a.base_pitch_px == b.base_pitch_px &&
                       a.tile_index == b.tile_index && a.align == b.align && a.off == b.off && a.slice_bytes == b.slice_bytes &&
                       a.total == b.total && a.macro == b.macro;
            };
            auto whole = [&] { // every entry reachable from its home slot
                const GcnChainCache& c = d->chains;
                uint32_t n = 0;
                for (size_t i = 0; i < c.slots.size(); ++i) {
                    if (c.slots[i].vram == ~0ull) continue;
                    ++n;
                    size_t j = chain_slot(c, c.slots[i].vram);
                    while (j != i && c.slots[j].vram != ~0ull) j = (j + 1u) & (c.slots.size() - 1u);
                    if (j != i) return false;
                }
                return n == c.used;
            };
            int bad = 0, hits = 0, freed_bad = 0;
            for (int k = 0; k < 6000; ++k) {
                if (k % 1500 == 1499) d->tex_2d = !d->tex_2d;
                if (k == 3000) set_gen(GcnGen::kVi);
                P::Texture t;
                t.target = tgs[rng() % 4], t.fmt = fmts[rng() % 6], t.driver_layout = true;
                t.width = 1u + rng() % 300, t.height = t.target == abi::PipeTexTarget::k1D ? 1u : 1u + rng() % 300;
                t.depth = t.target == abi::PipeTexTarget::k2DArray || t.target == abi::PipeTexTarget::k3D ? 1u + rng() % 6 : 1u;
                t.layers = t.target == abi::PipeTexTarget::k3D ? 1u : t.depth, t.levels = 1u + rng() % 5;
                const uint64_t size = pipe_tex_size_hook(fb, t);
                if (!size) continue;
                t.mem = {uint64_t{rng() % 700u} * 0x10000u, size + (rng() % 2u) * 4096u - (rng() % 8u == 0u ? 256u : 0u)};
                GcnTexLevel a, b, c;
                const bool oa = col_chain_level(d, t, 0u, 0u, a), ob = col_chain_level0(d, t, b);
                const uint32_t used = d->chains.used;
                const bool oc = col_chain_level0(d, t, c);
                bad += oa != ob || oa != oc || (oa && (!eq(a, b) || !eq(a, c)));
                hits += d->chains.used == used;
                if (k % 97 == 0) {
                    const uint64_t lo = uint64_t{rng() % 700u} * 0x10000u;
                    hw_vram_free_hook(fb, lo, 0x200000u);
                    for (const GcnChainEntry& e : d->chains.slots) freed_bad += e.vram != ~0ull && e.vram >= lo && e.vram < lo + 0x200000u;
                    freed_bad += !whole();
                }
            }
            CHECK(!bad && !freed_bad && hits > 5000 && whole() && d->chains.slots.size() >= 1024u && d->chains.used > 300u);
            // one texture across a tile switch and a chip change: other layouts, never the cached one
            P::Texture ft;
            ft.target = abi::PipeTexTarget::k2D, ft.fmt = P::PipeFmt::kR8G8B8A8Unorm, ft.width = ft.height = 256u, ft.depth = 1u;
            ft.layers = 1u, ft.levels = 3u, ft.driver_layout = true;
            GcnTexLevel fl[3];
            int fixed_ok = 0;
            for (int s2 = 0; s2 < 3; ++s2) {
                if (s2 == 1) d->tex_2d = !d->tex_2d;
                if (s2 == 2) set_gen(d->gen == GcnGen::kSi ? GcnGen::kVi : GcnGen::kSi);
                ft.mem = {0x2000000u, 4u << 20};
                GcnTexLevel fresh;
                fixed_ok += col_chain_level0(d, ft, fl[s2]) && col_chain_level(d, ft, 0u, 0u, fresh) && eq(fl[s2], fresh);
            }
            CHECK(fixed_ok == 3 && (fl[0].tile_index != fl[1].tile_index || fl[0].macro != fl[1].macro));
            d->tex_2d = t2d0;
            set_gen(g0);
        }


        // GPU uploads in ring order, no wait for the GPU: whole rows of linear levels by one CP DMA, other regions
        // through image_store (2D, array layers, 3D slices); a host model of every level and layer as reference
        {
            const GcnGen g0 = set_gen(GcnGen::kVi);
            static bool up_idled;
            g_on_idle = [] { up_idled = true, gpu_run(); };
            struct Case { abi::PipeTexTarget tg; P::PipeFmt f; uint32_t w, h, d, lv, level, layer, x, y, rw, rh; };
            const Case cs[] = {{abi::PipeTexTarget::k2D, P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 1, 7, 1, 0, 3, 4, 7, 6},
                               {abi::PipeTexTarget::k2DArray, P::PipeFmt::kR16Uint, 16, 16, 3, 5, 1, 2, 1, 2, 5, 3},
                               {abi::PipeTexTarget::k3D, P::PipeFmt::kR32G32Float, 8, 8, 5, 4, 1, 1, 1, 0, 2, 3},
                               {abi::PipeTexTarget::k2D, P::PipeFmt::kR8Unorm, 40, 24, 1, 6, 0, 0, 13, 5, 20, 17},
                               // rows of 16 KiB: staging bands of the vertex pool for both paths
                               {abi::PipeTexTarget::k2D, P::PipeFmt::kR32G32B32A32Uint, 1024, 64, 1, 2, 0, 0, 1, 3, 1023, 58}};
            int good = 0;
            for (bool tiled : {false, true})
            for (const Case& c : cs) {
                d->tex_2d = tiled;
                P::Texture t;
                t.target = c.tg, t.fmt = c.f, t.width = c.w, t.height = c.h, t.depth = c.d, t.levels = c.lv;
                t.layers = c.tg == abi::PipeTexTarget::k3D ? 1u : c.d, t.driver_layout = true;
                t.mem = {0x700000u, pipe_tex_size_hook(fb, t)};
                const uint32_t bpp = P::fmt_info(c.f).bytes;
                std::vector<std::vector<uint8_t>> model;
                std::mt19937 rng(c.w * 7u + c.lv);
                bool ok_ = t.mem.size != 0;
                reset();
                up_idled = false;
                g_dma.clear();
                uint32_t whole = 0;
                CsKernel::each_level(t, [&](uint32_t l, uint32_t z, uint32_t w, uint32_t h) {
                    model.emplace_back(size_t{w} * h * bpp);
                    for (uint8_t& b : model.back()) b = static_cast<uint8_t>(rng());
                    ++whole;
                    return ok_ = ok_ && pipe_tex_write_hook(fb, t, l, z, 0, 0, w, h, model.back().data());
                });
                const bool dmas = tiled || g_dma.size() >= whole; // linear whole levels: one copy each, or one per band
                const uint32_t lw = std::max(1u, c.w >> c.level);
                std::vector<uint8_t> part(size_t{c.rw} * c.rh * bpp);
                for (uint8_t& b : part) b = static_cast<uint8_t>(rng());
                size_t mi = 0;
                CsKernel::each_level(t, [&](uint32_t l, uint32_t z, uint32_t, uint32_t) {
                    if (l == c.level && z == c.layer)
                        for (uint32_t r = 0; r < c.rh; ++r)
                            std::memcpy(&model[mi][(size_t{c.y + r} * lw + c.x) * bpp], &part[size_t{r} * c.rw * bpp], size_t{c.rw} * bpp);
                    ++mi;
                    return true;
                });
                g_dma.clear();
                ok_ = ok_ && pipe_tex_write_hook(fb, t, c.level, c.layer, c.x, c.y, c.rw, c.rh, part.data()) && g_dma.empty();
                // the pool wraps between bands of large regions, after the GPU used the earlier ones
                ok_ = ok_ && (!up_idled || part.size() > (256u << 10)) && gpu_run();
                mi = 0;
                std::vector<uint8_t> back;
                CsKernel::each_level(t, [&](uint32_t l, uint32_t z, uint32_t w, uint32_t h) {
                    back.assign(size_t{w} * h * bpp, 0);
                    ok_ = ok_ && pipe_tex_read_hook(fb, t, l, z, 0, 0, w, h, back.data()) && back == model[mi];
                    ++mi;
                    return true;
                });
                if (ok_ && dmas) ++good;
                else std::printf("upload case target %u tiled %d: ok %d dmas %d (%zu of %u)\n", unsigned(c.tg), tiled, ok_, dmas, g_dma.size(), whole);
            }
            d->tex_2d = false;
            CHECK(good == 10);
            g_on_idle = nullptr;
            set_gen(g0);
        }

        // Upload bounds, with VRAM at a high GPU address as on APUs: random uploads (formats, targets, NPOT sizes,
        // levels, layers, regions, BO bases off the 2D alignment, both tile switches); every CP DMA and every shader
        // store lies inside the BO, DMA sources inside the vertex pool, no other VRAM byte changes, all levels read
        // back as uploaded
        {
            const GcnGen g0 = set_gen(GcnGen::kVi);
            const uint64_t mc0 = d->vram_mc_base;
            const bool t2d0 = d->tex_2d;
            d->vram_mc_base = 0xF400000000ull;
            static uint64_t lo, hi, bad_at, plo, phi;
            static uint32_t bad;
            // the BO, and the vertex pool where reads stage their rows
            GcnEmu::on_write = [](uint64_t a, uint32_t n) {
                if ((a < lo || a + n > hi) && (a < plo || a + n > phi)) bad_at = bad++ ? bad_at : a;
            };
            g_on_idle = [] { gpu_run(); };
            using T = abi::PipeTexTarget;
            const P::PipeFmt fmts[] = {P::PipeFmt::kR8Unorm, P::PipeFmt::kR8G8Unorm, P::PipeFmt::kR8G8B8A8Unorm,
                                       P::PipeFmt::kR16Uint, P::PipeFmt::kR16G16B16A16Float, P::PipeFmt::kR32G32Float,
                                       P::PipeFmt::kR32G32B32A32Uint, P::PipeFmt::kBc1Unorm, P::PipeFmt::kBc3Unorm};
            const T tgs[] = {T::k2D, T::k2D, T::k2DArray, T::kCube, T::k3D};
            const uint64_t pool_lo = d->vram_mc_base + d->vb_vram_off, pool_hi = pool_lo + d->vb_pool_bytes;
            plo = pool_lo, phi = pool_hi;
            std::mt19937 rng(77);
            std::vector<uint8_t> before;
            uint32_t runs = 0, good = 0, n_dma = 0;
            const uint64_t lanes0 = GcnEmu::image_lanes();
            for (uint32_t it = 0; it < 160u; ++it) {
                d->tex_2d = it & 1u;
                P::Texture t;
                t.fmt = fmts[rng() % 9u], t.target = tgs[rng() % 5u], t.driver_layout = true;
                const bool bc = P::fmt_info(t.fmt).compressed;
                if (bc && t.target == T::k3D) t.target = T::k2D;
                const uint32_t mx = t.target == T::k3D ? 40u : 300u;
                t.width = 1u + rng() % mx, t.height = t.target == T::kCube ? t.width : 1u + rng() % mx;
                t.depth = t.target == T::kCube ? 6u : t.target == T::k2DArray ? 1u + rng() % 5u : t.target == T::k3D ? 1u + rng() % 12u : 1u;
                uint32_t full = 1u;
                for (uint32_t m = std::max({t.width, t.height, t.target == T::k3D ? t.depth : 1u}); m > 1u; m >>= 1) ++full;
                t.levels = 2u + rng() % (full > 1u ? full - 1u : 1u);
                if (t.levels > full) t.levels = full;
                t.layers = t.target == T::k3D ? 1u : t.depth;
                const uint64_t sz = pipe_tex_size_hook(fb, t);
                if (!sz) continue;
                const uint64_t bo = 0x100000u + (rng() % 64u) * 256u;
                if (bo + sz > (12u << 20)) continue;
                t.mem = {bo, sz};
                lo = d->vram_mc_base + bo, hi = lo + sz, bad = 0;
                ++runs;
                const uint32_t bpe = P::fmt_info(t.fmt).bytes, blk = bc ? 4u : 1u;
                auto ebytes = [&](uint32_t w, uint32_t h) { return size_t{(w + blk - 1u) / blk} * ((h + blk - 1u) / blk) * bpe; };
                std::vector<std::vector<uint8_t>> model;
                bool ok = true;
                reset();
                before.assign(g_vram.begin(), g_vram.begin() + (12u << 20));
                CsKernel::each_level(t, [&](uint32_t l, uint32_t z, uint32_t w, uint32_t h) {
                    model.emplace_back(ebytes(w, h));
                    for (uint8_t& b : model.back()) b = static_cast<uint8_t>(rng());
                    return ok = ok && pipe_tex_write_hook(fb, t, l, z, 0, 0, w, h, model.back().data());
                });
                // a few sub-regions, whole blocks or to the level's edge
                for (uint32_t k = 0; k < 3u && ok; ++k) {
                    size_t mi = 0, pick = rng() % model.size(), at = 0;
                    uint32_t pl = 0, pz = 0, pw = 0, ph = 0;
                    CsKernel::each_level(t, [&](uint32_t l, uint32_t z, uint32_t w, uint32_t h) {
                        if (mi++ == pick) pl = l, pz = z, pw = w, ph = h, at = mi - 1;
                        return true;
                    });
                    const uint32_t bw = (pw + blk - 1u) / blk, bh = (ph + blk - 1u) / blk;
                    const uint32_t ex = rng() % bw, ey = rng() % bh, ew = 1u + rng() % (bw - ex), eh = 1u + rng() % (bh - ey);
                    const uint32_t x = ex * blk, y = ey * blk;
                    const uint32_t w = ex + ew == bw ? pw - x : ew * blk, h = ey + eh == bh ? ph - y : eh * blk;
                    std::vector<uint8_t> part(size_t{ew} * eh * bpe);
                    for (uint8_t& b : part) b = static_cast<uint8_t>(rng());
                    for (uint32_t r = 0; r < eh; ++r)
                        std::memcpy(&model[at][(size_t{ey + r} * bw + ex) * bpe], &part[size_t{r} * ew * bpe], size_t{ew} * bpe);
                    ok = pipe_tex_write_hook(fb, t, pl, pz, x, y, w, h, part.data());
                }
                ok = ok && gpu_run();
                bool dma_in = true;
                for (const DmaOp& m : g_dma) {
                    dma_in &= !m.fill && m.dst >= lo && m.dst + m.bytes <= hi && m.src >= pool_lo && m.src + m.bytes <= pool_hi;
                    ++n_dma;
                }
                size_t outside = 0;
                for (size_t i = 0; i < before.size(); ++i)
                    if (before[i] != g_vram[i] && (i < bo || i >= bo + sz)) ++outside;
                size_t mi = 0;
                std::vector<uint8_t> back;
                CsKernel::each_level(t, [&](uint32_t l, uint32_t z, uint32_t w, uint32_t h) {
                    back.assign(ebytes(w, h), 0);
                    ok = ok && pipe_tex_read_hook(fb, t, l, z, 0, 0, w, h, back.data()) && back == model[mi];
                    ++mi;
                    return true;
                });
                if (ok && dma_in && !bad && !outside) ++good;
                else
                    std::printf("upload bounds %u: fmt %u target %u %ux%ux%u levels %u tex_2d %d bo %#llx+%llu: ok %d dma %d "
                                "stores outside %u (first %#llx) bytes outside %zu\n", it, unsigned(t.fmt), unsigned(t.target),
                                t.width, t.height, t.depth, t.levels, d->tex_2d, (unsigned long long)bo,
                                (unsigned long long)sz, ok, dma_in, bad, (unsigned long long)bad_at, outside);
            }
            CHECK(runs > 120u && good == runs && n_dma > 50u && GcnEmu::image_lanes() - lanes0 > 10000u);
            // a chain past the end of video memory (and of every GART map): no GPU write, refused as before
            {
                P::Texture t;
                t.fmt = P::PipeFmt::kR8G8B8A8Unorm, t.target = T::k2D, t.width = t.height = 64, t.levels = 7, t.depth = 1;
                t.driver_layout = true;
                const uint64_t sz = pipe_tex_size_hook(fb, t);
                t.mem = {d->base.vram_bytes - 4096u, sz};
                std::vector<uint8_t> px(64u * 64u * 4u, 0x5A);
                reset();
                const size_t ring0 = g_ring.size();
                CHECK(sz > 4096u && !pipe_tex_write_hook(fb, t, 0, 0, 0, 0, 64, 64, px.data()) && g_dma.empty() &&
                      g_ring.size() == ring0 && why(*d, "texture region"));
            }
            // upload_gpu off: CPU copies, no CP DMA and no dispatch, the same texels
            {
                auto parse_dispatches = [] {
                    uint32_t k = 0;
                    for (size_t i = 0; i < g_ring.size();) {
                        const uint32_t h = g_ring[i];
                        if ((h & 0xFFFF0000u) == 0xDEAD0000u) { ++i; continue; }
                        k += ((h >> 8) & 0xFFu) == kPm4DispatchDirect;
                        i += ((h >> 16) & 0x3FFFu) + 2u;
                    }
                    return k;
                };
                P::Texture t;
                t.fmt = P::PipeFmt::kR16Uint, t.target = T::k2DArray, t.width = 40, t.height = 24, t.levels = 4, t.depth = 3;
                t.layers = 3, t.driver_layout = true;
                t.mem = {0x100000u, pipe_tex_size_hook(fb, t)};
                std::vector<uint8_t> px(40u * 24u * 2u), back(px.size());
                for (size_t i = 0; i < px.size(); ++i) px[i] = static_cast<uint8_t>(i * 7u);
                d->upload_gpu = false;
                reset();
                CHECK(pipe_tex_write_hook(fb, t, 0, 2, 0, 0, 40, 24, px.data()) && g_dma.empty() && parse_dispatches() == 0u &&
                      pipe_tex_read_hook(fb, t, 0, 2, 0, 0, 40, 24, back.data()) && back == px);
                d->upload_gpu = true;
                reset();
                CHECK(pipe_tex_write_hook(fb, t, 0, 1, 0, 0, 40, 24, px.data()) && (!g_dma.empty() || parse_dispatches()));
                // reads of the tiled level: a detile dispatch into staging rows, the same texels; off: the CPU detiles
                CHECK(gpu_run());
                std::fill(back.begin(), back.end(), 0);
                reset();
                uint64_t lanes = GcnEmu::image_lanes();
                CHECK(pipe_tex_read_hook(fb, t, 0, 1, 0, 0, 40, 24, back.data()) && GcnEmu::image_lanes() - lanes >= 2u * 960u &&
                      back == px);
                d->upload_gpu = false;
                std::fill(back.begin(), back.end(), 0);
                reset();
                lanes = GcnEmu::image_lanes();
                CHECK(pipe_tex_read_hook(fb, t, 0, 1, 0, 0, 40, 24, back.data()) && GcnEmu::image_lanes() == lanes && back == px);
                d->upload_gpu = true;
            }
            GcnEmu::on_write = nullptr;
            g_on_idle = nullptr;
            d->vram_mc_base = mc0, d->tex_2d = t2d0;
            set_gen(g0);
        }

        // Sampling the chain: level 0 base and pitch, LINEAR_ALIGNED, POW2_PAD, BASE..LAST_LEVEL, LOD clamp and bias
        fs.tex_mask = 1;
        P::State cst = st;
        cst.tex[1][0].tex = ct, cst.tex[1][0].samp.mip = abi::PipeMipFilter::kLinear;
        CHECK(pipe_draw_supported_hook(fb, cst, dr));
        cst.tex[1][0].tex.mem.size = 8192u;
        CHECK(!pipe_draw_supported_hook(fb, cst, dr) && why(*d, "texture layout", 0));
        reset();
        P::State* ms = meta_state(d);
        ms->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        ms->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaSample));
        ms->color[0] = c8, ms->ncolor = 1;
        P::TexBinding& tb = ms->tex[1][0];
        tb.tex = ct, tb.tex.base_level = 1, tb.tex.max_level = 5;
        tb.samp.mip = abi::PipeMipFilter::kLinear, tb.samp.min_lod = 0.5f, tb.samp.max_lod = 3.0f;
        tb.samp.lod_bias = -1.5f;
        const float tc0[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
        r = parse();
        CHECK(ok && r.size() == 1u);
        if (r.size() == 1u) {
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            CHECK(uint64_t{rdu(tx)} << 8 == 0x780000u && ((rdu(tx + 4) >> 20) & 0x3Fu) == kGcnImgFmt8_8_8_8);
            CHECK(((rdu(tx + 12) >> 12) & 0xFu) == 1u && ((rdu(tx + 12) >> 16) & 0xFu) == 5u &&
                  ((rdu(tx + 12) >> 20) & 0x1Fu) == kGcnTileLinearAligned && ((rdu(tx + 12) >> 25) & 1u) == 1u);
            CHECK(((rdu(tx + 16) >> 13) & 0x3FFFu) == 63u && (rdu(tx + 8) & 0x3FFFu) == 63u &&
                  ((rdu(tx + 8) >> 14) & 0x3FFFu) == 31u);
            // MIN_LOD/MAX_LOD u4.8 (SQ_IMG_SAMP_WORD1), LOD_BIAS s5.8 and MIP_FILTER LINEAR (WORD2)
            CHECK(rdu(tx + 36) == (128u | 768u << 12) && (rdu(tx + 40) & 0x3FFFu) == (0x4000u - 384u) &&
                  ((rdu(tx + 40) >> 26) & 3u) == 2u);
        }
        // Anisotropy (radeonsi): MAX_ANISO_RATIO log2 with THRESHOLD ratio / 2 and BIAS ratio (WORD0), PERF_MIP
        // ratio + 6 (WORD1), ANISO_POINT / ANISO_BILINEAR filters, ANISO_OVERRIDE on GFX8 (WORD2)
        {
            const uint32_t an[6] = {1, 2, 3, 4, 8, 16}, ratio[6] = {0, 1, 1, 2, 3, 4};
            int good = 0;
            tb.samp.mag = abi::PipeFilter::kLinear, tb.samp.min = abi::PipeFilter::kNearest;
            for (uint32_t k = 0; k < 6; ++k) {
                reset();
                tb.samp.max_aniso = an[k];
                const bool drawn = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
                const std::vector<DrawRec> ar = parse();
                if (!drawn || ar.size() != 1u) continue;
                const uint64_t tx = ud64(ar[0], kShSpiUserDataPs0);
                const uint32_t w0 = rdu(tx + 32), w1 = rdu(tx + 36), w2 = rdu(tx + 40), q = ratio[k];
                const uint32_t af = an[k] > 1u ? 2u : 0u;
                good += (w0 >> 9 & 7u) == q && (w0 >> 16 & 7u) == q >> 1 && (w0 >> 21 & 0x3Fu) == q &&
                        (w1 >> 24 & 15u) == (q ? q + 6u : 0u) && (w1 & 0xFFFFFFu) == (128u | 768u << 12) &&
                        (w2 >> 20 & 3u) == (1u | af) && (w2 >> 22 & 3u) == af && (w2 >> 26 & 3u) == 2u &&
                        (w2 >> 31) == (d->gen == GcnGen::kVi ? 1u : 0u);
            }
            CHECK(good == 6);
            tb.samp.max_aniso = 1, tb.samp.mag = tb.samp.min = abi::PipeFilter::kNearest;
        }
        // A non-pow2 chain keeps its size in WIDTH/HEIGHT and the padded level 0 pitch in PITCH
        reset();
        tb.tex.width = 100, tb.tex.height = 60, tb.tex.mem.size = 44288u;
        ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
        r = parse();
        CHECK(ok && r.size() == 1u);
        if (r.size() == 1u) {
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            CHECK(((rdu(tx + 16) >> 13) & 0x3FFFu) == 127u && (rdu(tx + 8) & 0x3FFFu) == 99u &&
                  ((rdu(tx + 8) >> 14) & 0x3FFFu) == 59u);
        }

        // Block-compressed chains in ARRAY_1D_TILED_THIN1 (tile index 13): WIDTH/HEIGHT in texels, PITCH the level 0
        // blocks in texels; uploads of whole blocks into 8x8 micro tiles
        {
            d->tex_2d = false; // 1D also for the textures over 16 texels
            const GcnGen up_gen0 = set_gen(GcnGen::kVi); // uploads run their GFX8 shader in the emulator
            P::Texture bt = ct;
            bt.fmt = P::PipeFmt::kBc1Unorm, bt.width = bt.height = 64, bt.levels = 7;
            CHECK(pipe_tex_size_hook(fb, bt) == 5120u);
            bt.mem.size = 5120u;
            const uint8_t blocks[32] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                                        17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
            CHECK(pipe_tex_write_hook(fb, bt, 1, 0, 4, 4, 8, 8, blocks) && gpu_run());
            const uint64_t lv1 = d->vram_mc_base + bt.mem.vram + 2048u;
            CHECK(rdu(lv1 + 3u * 8u) == 0x04030201u && rdu(lv1 + 6u * 8u + 4u) == 0x100F0E0Du &&
                  rdu(lv1 + 9u * 8u) == 0x14131211u && rdu(lv1 + 12u * 8u) == 0x1C1B1A19u);
            uint8_t back[32] = {};
            g_on_idle = [] { gpu_run(); }; // reads of tiled levels wait for their detile dispatch
            CHECK(pipe_tex_read_hook(fb, bt, 1, 0, 4, 4, 8, 8, back) && std::memcmp(back, blocks, 32) == 0);
            g_on_idle = nullptr;
            CHECK(!pipe_tex_write_hook(fb, bt, 1, 0, 2, 4, 8, 8, blocks) && why(*d, "texture region"));
            reset();
            tb.tex = bt, tb.tex.base_level = 0;
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u);
            if (r.size() == 1u) {
                const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
                CHECK(((rdu(tx + 4) >> 20) & 0x3Fu) == kGcnImgFmtBc1 && ((rdu(tx + 4) >> 26) & 0xFu) == kGcnImgNumUnorm);
                CHECK(((rdu(tx + 16) >> 13) & 0x3FFFu) == 63u && (rdu(tx + 8) & 0x3FFFu) == 63u &&
                      ((rdu(tx + 12) >> 20) & 0x1Fu) == 13u && ((rdu(tx + 12) >> 25) & 1u) == 1u);
            }
            // BC3 10x6: level 0 of 3x2 blocks pow2-padded to 4x2, in one 8x8 micro tile (PITCH 32 texels)
            reset();
            tb.tex.fmt = P::PipeFmt::kBc3Srgb, tb.tex.width = 10, tb.tex.height = 6, tb.tex.levels = 2;
            tb.tex.mem.size = pipe_tex_size_hook(fb, tb.tex);
            CHECK(tb.tex.mem.size == 2048u);
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u);
            if (r.size() == 1u) {
                const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
                CHECK(((rdu(tx + 4) >> 20) & 0x3Fu) == kGcnImgFmtBc1 + 2u && ((rdu(tx + 4) >> 26) & 0xFu) == kGcnImgNumSrgb);
                CHECK(((rdu(tx + 16) >> 13) & 0x3FFFu) == 31u && (rdu(tx + 8) & 0x3FFFu) == 9u &&
                      ((rdu(tx + 8) >> 14) & 0x3FFFu) == 5u && ((rdu(tx + 12) >> 20) & 0x1Fu) == 13u);
            }
            // Single-level BC1 20x12: tiled as well (5x3 blocks in an 8x8 micro tile), no POW2_PAD
            P::Texture st = {};
            st.fmt = P::PipeFmt::kBc1Unorm, st.width = 20, st.height = 12, st.levels = 1;
            CHECK(pipe_tex_size_hook(fb, st) == 512u);
            reset();
            tb.tex = {};
            tb.tex.fmt = P::PipeFmt::kBc1Unorm, tb.tex.width = 20, tb.tex.height = 12, tb.tex.levels = 1;
            tb.tex.mem = {0x300000, 512}, tb.tex.driver_layout = true;
            tb.samp.mip = abi::PipeMipFilter::kNone;
            const uint8_t blk5[8] = {9, 8, 7, 6, 5, 4, 3, 2};
            CHECK(pipe_tex_write_hook(fb, tb.tex, 0, 0, 16, 8, 4, 4, blk5) && gpu_run()); // block (4, 2): x2 y1 -> element 24
            CHECK(rdu(d->vram_mc_base + 0x300000 + 24u * 8u) == 0x06070809u);
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u);
            if (r.size() == 1u) {
                const uint64_t tx = ud64(r[0], kShSpiUserDataPs0), base = uint64_t{rdu(tx)} << 8;
                CHECK(((rdu(tx + 16) >> 13) & 0x3FFFu) == 31u && (rdu(tx + 8) & 0x3FFFu) == 19u &&
                      ((rdu(tx + 8) >> 14) & 0x3FFFu) == 11u && ((rdu(tx + 12) >> 20) & 0x1Fu) == 13u &&
                      ((rdu(tx + 12) >> 25) & 1u) == 0u && base == d->vram_mc_base + 0x300000 &&
                      ((rdu(tx + 8) >> 28) & 7u) == 4u); // PERF_MOD as radeonsi
            }
            // Linear RGBA8 20x12 of an 80-byte pitch: copied to 256-byte rows by CP DMA in ring order (earlier draws
            // and blits may still write it), not by the CPU while the GPU may be behind
            static bool idled;
            g_on_idle = [] { idled = true; };
            idled = false;
            reset();
            tb.tex = {};
            tb.tex.fmt = P::PipeFmt::kR8G8B8A8Unorm, tb.tex.width = 20, tb.tex.height = 12, tb.tex.levels = 1;
            tb.tex.pitch = 80, tb.tex.mem = {0x300000, 960};
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u && !idled);
            if (r.size() == 1u) {
                const uint64_t tx = ud64(r[0], kShSpiUserDataPs0), base = uint64_t{rdu(tx)} << 8;
                bool rows = g_dma.size() == 12u;
                for (uint32_t y = 0u; rows && y < 12u; ++y)
                    rows = !g_dma[y].fill && g_dma[y].bytes == 80u && g_dma[y].dst == base + y * 256u &&
                           g_dma[y].src == d->vram_mc_base + 0x300000 + y * 80u;
                CHECK(rows && ((rdu(tx + 16) >> 13) & 0x3FFFu) == 63u && ((rdu(tx + 12) >> 20) & 0x1Fu) == 9u);
            }
            // R8 3x5: rows the CP DMA cannot copy (3 bytes) go through the CPU once the GPU is idle; that wait inside
            // the draw keeps the vertex pool (driver.cc restarts it at idle only outside draws)
            g_on_idle = [] {
                idled = true;
                if (!g_d->vb_hold) g_d->vb_write_off = 0u;
            };
            reset();
            tb.tex.fmt = P::PipeFmt::kR8Unorm, tb.tex.width = 3, tb.tex.height = 5, tb.tex.pitch = 3, tb.tex.mem = {0x300000, 15};
            for (uint32_t i = 0u; i < 15u; ++i) g_vram[0x300000 + i] = static_cast<uint8_t>(i + 1u);
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u && idled && g_dma.empty());
            if (r.size() == 1u) {
                const uint64_t base = uint64_t{rdu(ud64(r[0], kShSpiUserDataPs0))} << 8;
                CHECK(g_vram[base - d->vram_mc_base + 256u * 4u + 2u] == 15u);
                const uint64_t verts = vsharp_base(ud64(r[0], kShSpiUserDataVs0)) - d->vram_mc_base - d->vb_vram_off;
                CHECK(d->vb_write_off >= verts + 128u && d->vb_hold == 0u);
            }
            g_on_idle = nullptr;
            tb.samp.mip = abi::PipeMipFilter::kLinear;
            d->tex_2d = true;
            // BC1 256x256 array of 2 layers, 9 levels in 2D_TILED_THIN1 (addrlib for Kabini): levels 0 and 1 in 2D at
            // the first 8 KiB boundary of the BO, the others 1D; element addresses with the banks rotated by slice
            reset();
            tb.tex = {};
            tb.tex.fmt = P::PipeFmt::kBc1Unorm, tb.tex.width = tb.tex.height = 256, tb.tex.levels = 9, tb.tex.depth = 2;
            tb.tex.target = abi::PipeTexTarget::k2DArray, tb.tex.layers = 2, tb.tex.driver_layout = true;
            CHECK(pipe_tex_size_hook(fb, tb.tex) == 92160u + 8192u - 256u);
            tb.tex.mem = {0x300100, 92160u + 8192u - 256u};
            const uint64_t t0 = 0x302000;
            const uint8_t bk[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
            CHECK(pipe_tex_write_hook(fb, tb.tex, 1, 1, 36, 40, 4, 4, bk) && pipe_tex_write_hook(fb, tb.tex, 1, 0, 36, 40, 4, 4, bk) &&
                  pipe_tex_write_hook(fb, tb.tex, 0, 1, 132, 68, 4, 4, bk) && pipe_tex_write_hook(fb, tb.tex, 2, 1, 4, 0, 4, 4, bk) &&
                  gpu_run());
            CHECK(rdu(t0 + 65536u + 11848u) == 0x44332211u && rdu(t0 + 65536u + 2120u + 4u) == 0x88776655u &&
                  rdu(t0 + 42520u) == 0x44332211u && rdu(t0 + 81920u + 2048u + 8u) == 0x44332211u);
            uint8_t bb[8] = {};
            g_on_idle = [] { gpu_run(); };
            CHECK(pipe_tex_read_hook(fb, tb.tex, 1, 1, 36, 40, 4, 4, bb) && std::memcmp(bb, bk, 8) == 0);
            g_on_idle = nullptr;
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u);
            if (r.size() == 1u) {
                const uint64_t tx = ud64(r[0], kShSpiUserDataPs0), base = uint64_t{rdu(tx)} << 8;
                CHECK(base == d->vram_mc_base + t0 && ((rdu(tx + 12) >> 20) & 0x1Fu) == 14u && ((rdu(tx + 12) >> 25) & 1u) == 1u &&
                      ((rdu(tx + 16) >> 13) & 0x3FFFu) == 255u && (rdu(tx + 8) & 0x3FFFu) == 255u);
            }
            // 16 texels wide: 1D as radeonsi picks it
            tb.tex.width = 16, tb.tex.mem.size = pipe_tex_size_hook(fb, tb.tex);
            reset();
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u && ((rdu(ud64(r[0], kShSpiUserDataPs0) + 12) >> 20) & 0x1Fu) == 13u);
            set_gen(up_gen0);
            // BC3 56x56, 6 levels (Quake on the Kabini): level 0 degrades to 1D, so the chain is 1D without 2D padding
            P::Texture q;
            q.fmt = P::PipeFmt::kBc3Unorm, q.width = q.height = 56, q.levels = 6, q.depth = 1, q.driver_layout = true;
            const uint64_t q2 = pipe_tex_size_hook(fb, q);
            d->tex_2d = false;
            const uint64_t q1 = pipe_tex_size_hook(fb, q);
            CHECK(q1 == 9216u && q2 == q1);
        }
        // Formats: IMG_DATA_FORMAT, IMG_NUM_FORMAT and the DST_SEL of R, G, B, A
        {
            struct F {
                P::PipeFmt f;
                uint32_t df, nf, sel;
            };
            const uint32_t rgba = 4u | 5u << 3 | 6u << 6 | 7u << 9, r001 = 4u | 0u << 3 | 0u << 6 | 1u << 9;
            const F fs_[] = {{P::PipeFmt::kR8G8B8A8Srgb, 10u, 9u, rgba}, {P::PipeFmt::kB8G8R8A8Srgb, 10u, 9u, 6u | 5u << 3 | 4u << 6 | 7u << 9},
                             {P::PipeFmt::kR16Float, 2u, 7u, r001}, {P::PipeFmt::kR16G16Float, 5u, 7u, 4u | 5u << 3 | 1u << 9},
                             {P::PipeFmt::kR16Unorm, 2u, 0u, r001}, {P::PipeFmt::kR16G16B16A16Unorm, 12u, 0u, rgba},
                             {P::PipeFmt::kR8Snorm, 1u, 1u, r001}, {P::PipeFmt::kR16G16Snorm, 5u, 1u, 4u | 5u << 3 | 1u << 9},
                             {P::PipeFmt::kR8G8B8A8Snorm, 10u, 1u, rgba}, {P::PipeFmt::kR11G11B10Float, 6u, 7u, 4u | 5u << 3 | 6u << 6 | 1u << 9},
                             {P::PipeFmt::kR9G9B9E5Float, 34u, 7u, 4u | 5u << 3 | 6u << 6 | 1u << 9},
                             {P::PipeFmt::kBc1Srgb, 35u, 9u, rgba}, {P::PipeFmt::kBc2Unorm, 36u, 0u, rgba},
                             {P::PipeFmt::kBc4Snorm, 38u, 1u, r001}, {P::PipeFmt::kBc5Unorm, 39u, 0u, 4u | 5u << 3 | 1u << 9},
                             // BPTC: BC6H signedness in the number format (UNORM / SNORM), BC7 as BC1-3
                             {P::PipeFmt::kBc6hUfloat, 40u, 0u, 4u | 5u << 3 | 6u << 6 | 1u << 9},
                             {P::PipeFmt::kBc6hSfloat, 40u, 1u, 4u | 5u << 3 | 6u << 6 | 1u << 9},
                             {P::PipeFmt::kBc7Unorm, 41u, 0u, rgba}, {P::PipeFmt::kBc7Srgb, 41u, 9u, rgba}};
            int good = 0;
            for (const F& f : fs_) {
                reset();
                tb.tex = {};
                tb.tex.fmt = f.f, tb.tex.width = tb.tex.height = 64, tb.tex.mem = {0x300000, 65536};
                ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
                r = parse();
                if (!ok || r.size() != 1u) continue;
                const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
                const bool e = ((rdu(tx + 4) >> 20) & 0x3Fu) == f.df && ((rdu(tx + 4) >> 26) & 0xFu) == f.nf &&
                               (rdu(tx + 12) & 0xFFFu) == f.sel;
                if (!e) std::printf("FAIL T# format %u\n", pipe_ev(f.f));
                good += e;
            }
            CHECK(good == 19);
        }
        // Texel buffers: the V# in the unit's T# slot: base, stride, elements, BUF formats, view swizzle composed
        {
            reset();
            tb.tex = {};
            tb.tex.target = abi::PipeTexTarget::kBuffer, tb.tex.fmt = P::PipeFmt::kR16G16B16A16Snorm;
            tb.tex.width = 1000, tb.tex.height = 1, tb.tex.mem = {0x300104, 8000};
            tb.tex.swizzle[0] = abi::kPipeSwzG, tb.tex.swizzle[1] = abi::kPipeSwzR, tb.tex.swizzle[3] = abi::kPipeSwzB;
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u);
            if (r.size() == 1u) {
                const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
                CHECK(vsharp_base(tx) == d->vram_mc_base + 0x300104u && ((rdu(tx + 4) >> 16) & 0x3FFFu) == 8u &&
                      rdu(tx + 8) == 1000u);
                CHECK((rdu(tx + 12) & 0xFFFu) == (5u | 4u << 3 | 6u << 6 | 6u << 9) && ((rdu(tx + 12) >> 12) & 7u) == kGcnBufNumSnorm &&
                      ((rdu(tx + 12) >> 15) & 0xFu) == kGcnBufFmt16_16_16_16);
            }
            tb.tex = ct, tb.samp.mip = abi::PipeMipFilter::kLinear;
        }

        // Rendering into level 2: the CB writes the level's rows (base, 16-texel pitch), gpu-srv's surface kept
        P::Surface lv;
        lv.mem = ct.mem, lv.fmt = ct.fmt, lv.width = 16, lv.height = 8, lv.level = 2;
        lv.tex_width = 64, lv.tex_height = 32, lv.depth = 1, lv.levels = 7;
        P::State lst;
        lst.color[0] = lv, lst.ncolor = 1, lst.blend[0].color_mask = 0x7;
        P::Clear cc;
        cc.mask = abi::kPipeClearColor, cc.color[0] = 1.0f;
        reset();
        ok = pipe_clear_hook(fb, lst, cc);
        r = parse();
        CHECK(ok && r.size() == 1u && lst.color[0].pitch == 0u && lst.color[0].level == 2u);
        if (r.size() == 1u)
            CHECK(r[0].reg.at(kCtxCbColor0Base) == (0x780000u + 10240u) >> 8 && r[0].reg.at(kCtxCbColor0Base + 4) == 1u &&
                  r[0].reg.at(kCtxCbColor0Base + 0x14) == kGcnTileLinearAligned);
        // Unmasked: the CP fills the level's 512 bytes
        reset();
        lst.blend[0].color_mask = 0xF;
        CHECK(pipe_clear_hook(fb, lst, cc) && g_dma.size() == 1u);
        if (g_dma.size() == 1u) CHECK(g_dma[0].dst == 0x780000u + 10240u && g_dma[0].bytes == 512u);
        // Sampling the texture after drawing into its level flushes the CB first
        auto ps_flushes = [] {
            uint32_t n = 0;
            for (size_t i = 0; i + 1 < g_ring.size(); ++i)
                n += g_ring[i] == pm4_type3(kPm4EventWrite, 1u) && g_ring[i + 1] == ((4u << 8) | 0x10u);
            return n;
        };
        ms = meta_state(d); // the clears used it
        ms->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        ms->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaSample));
        ms->tex[1][0].tex = ct, ms->color[0] = col_linear(d, lv), ms->ncolor = 1;
        CHECK(rect_draw(d, *ms, {0, 0, 16, 8}, 16, 8, 0.0f, tc0));
        reset();
        CHECK(rect_draw(d, *ms, {0, 0, 16, 8}, 16, 8, 0.0f, tc0) && ps_flushes() == 1u);
        ms->tex[1][0] = P::TexBinding{};
        ms->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaClear));
        reset();
        CHECK(rect_draw(d, *ms, {0, 0, 16, 8}, 16, 8, 0.0f, tc0) && ps_flushes() == 0u);

        // Mip generation as GL blits it: level 0 filtered into level 1, both as linear rows
        reset();
        P::Surface l0 = lv, l1 = lv;
        l0.level = 0, l0.width = 64, l0.height = 32, l1.level = 1, l1.width = 32, l1.height = 16;
        ok = pipe_blit_hook(fb, l1, {0, 0, 32, 16}, l0, {0, 0, 64, 32}, abi::PipeFilter::kLinear, false, false);
        r = parse();
        CHECK(ok && r.size() == 1u && !d->base.pipe_reason);
        if (r.size() == 1u) {
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            CHECK(r[0].reg.at(kCtxCbColor0Base) == (0x780000u + 8192u) >> 8 && r[0].reg.at(kCtxCbColor0Base + 4) == 3u);
            CHECK(uint64_t{rdu(tx)} << 8 == 0x780000u && ((rdu(tx + 16) >> 13) & 0x3FFFu) == 63u &&
                  ((rdu(tx + 12) >> 25) & 1u) == 0u && ((rdu(tx + 12) >> 16) & 0xFu) == 0u);
        }
        // Unscaled copies between levels of one size are CP DMA rows
        reset();
        P::Surface l2 = lv, l3 = lv;
        l3.level = 3, l3.width = 8, l3.height = 4, l2.width = 8, l2.height = 4;
        CHECK(pipe_blit_hook(fb, l3, {0, 0, 8, 4}, l2, {0, 0, 8, 4}, abi::PipeFilter::kNearest, false, false) &&
              g_dma.size() == 4u);
        if (g_dma.size() == 4u)
            CHECK(g_dma[1].dst == 0x780000u + 10752u + 64u && g_dma[1].src == 0x780000u + 10240u + 64u &&
                  g_dma[1].bytes == 32u);
        // Levels outside the BO decline by name
        P::Surface bad = lv;
        bad.mem.size = 4096u;
        reset();
        CHECK(!pipe_blit_hook(fb, bad, {0, 0, 16, 8}, l0, {0, 0, 64, 32}, abi::PipeFilter::kLinear, false, false) &&
              why(*d, "blit surface layout"));
        cst.color[0] = bad, cst.ncolor = 1, cst.tex[1][0].tex.mem.size = 11776u;
        CHECK(!pipe_draw_supported_hook(fb, cst, dr) && why(*d, "colour target layout", 0));
        d->tex_2d = true;
    }

    // Tiled colour chains as render targets (the default): RGBA8 256x256, 9 levels on Kabini (addrlib: levels 0-2 in
    // 2D_TILED_THIN1 at 8 KiB alignment, the others 1D; 350208 bytes); the BO at 0x700100 puts level 0 at 0x702000
    {
        P::Texture tt;
        tt.fmt = P::PipeFmt::kR8G8B8A8Unorm, tt.width = tt.height = 256, tt.levels = 9, tt.depth = 1;
        tt.target = abi::PipeTexTarget::k2D, tt.driver_layout = true;
        CHECK(pipe_tex_size_hook(fb, tt) == 350208u + 8192u - 256u);
        tt.mem = {0x700100u, 350208u + 8192u - 256u};
        auto lvl = [&](uint32_t l) {
            P::Surface s;
            s.fmt = tt.fmt, s.target = tt.target, s.width = s.height = 256u >> l, s.level = l;
            s.tex_width = s.tex_height = 256, s.depth = 1, s.levels = 9, s.mem = tt.mem;
            return s;
        };
        auto cb_ok = [&](const DrawRec& r, uint64_t base, uint32_t pt, uint32_t sl, uint32_t view, uint32_t ti) {
            auto at = [&](uint32_t o) { return r.reg.count(kCtxCbColor0Base + o) ? r.reg.at(kCtxCbColor0Base + o) : ~0u; };
            return at(0) == (d->vram_mc_base + base) >> 8 && at(4) == (pt | pt << 20) && at(8) == sl && at(12) == view &&
                   at(0x14) == (ti | ti << 5) && at(0x1C) == at(0) && at(0x20) == 0u && at(0x24) == at(0) && at(0x28) == sl;
        };
        P::State ts = st;
        ts.ncolor = 1, ts.blend[0].color_mask = 7, ts.scissor_en = false;
        P::Clear cl;
        cl.mask = abi::kPipeClearColor;
        // masked clears draw: level 0 (2D), level 3 (1D)
        ts.color[0] = lvl(0);
        reset();
        CHECK(pipe_clear_hook(fb, ts, cl));
        std::vector<DrawRec> r = parse();
        CHECK(r.size() == 1u && cb_ok(r[0], 0x702000u, 31u, 1023u, 0u, 14u));
        ts.color[0] = lvl(3);
        reset();
        CHECK(pipe_clear_hook(fb, ts, cl));
        r = parse();
        CHECK(r.size() == 1u && cb_ok(r[0], 0x702000u + 344064u, 3u, 15u, 0u, 13u));
        // an unmasked RGBA8 clear of a tiled level draws too (no CP fill of linear rows)
        ts.blend[0].color_mask = 15;
        reset();
        CHECK(pipe_clear_hook(fb, ts, cl) && g_dma.empty() && parse().size() == 1u);
        // mip generation: level 0 filtered into level 1, the source a level view of the chain (BASE_LEVEL 0, tile 14)
        reset();
        bool ok = pipe_blit_hook(fb, lvl(1), {0, 0, 128, 128}, lvl(0), {0, 0, 256, 256}, abi::PipeFilter::kLinear, false, false);
        r = parse();
        CHECK(ok && r.size() == 1u && !d->base.pipe_reason && g_dma.empty());
        if (r.size() == 1u) {
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            CHECK(cb_ok(r[0], 0x702000u + 262144u, 15u, 255u, 0u, 14u));
            CHECK(uint64_t{rdu(tx)} << 8 == d->vram_mc_base + 0x702000u && ((rdu(tx + 12) >> 20) & 0x1Fu) == 14u &&
                  ((rdu(tx + 12) >> 12) & 0xFFu) == 0u && ((rdu(tx + 16) >> 13) & 0x3FFFu) == 255u &&
                  ((rdu(tx + 12) >> 25) & 1u) == 1u);
        }
        // an unscaled copy into another level draws (no CP DMA rows): level 4 into level 5, BASE_LEVEL..LAST_LEVEL 4
        reset();
        ok = pipe_blit_hook(fb, lvl(5), {0, 0, 8, 8}, lvl(4), {4, 4, 8, 8}, abi::PipeFilter::kNearest, false, false);
        r = parse();
        CHECK(ok && r.size() == 1u && g_dma.empty());
        if (r.size() == 1u)
            CHECK(cb_ok(r[0], 0x702000u + 349184u, 0u, 0u, 0u, 13u) &&
                  ((rdu(ud64(r[0], kShSpiUserDataPs0) + 12) >> 12) & 0xFFu) == (4u | 4u << 4));
        // storage images of tiled levels: the T# at the level (tile 14 for level 1, 13 for level 4)
        P::Image im;
        im.tex = tt, im.level = 1;
        GcnImgEntry e;
        uint32_t val = 0;
        CHECK(!img_entry(d, im, e, val) && e.tsharp == 1u && uint64_t{e.desc[0]} << 8 == d->vram_mc_base + 0x702000u + 262144u &&
              (e.desc[3] >> 20 & 0x1Fu) == 14u && (e.desc[4] >> 13 & 0x3FFFu) == 127u);
        im.level = 4;
        CHECK(!img_entry(d, im, e, val) && e.tsharp == 1u && (e.desc[3] >> 20 & 0x1Fu) == 13u);
        // a layer of a tiled 2D array: the level start, the layer as SLICE_START..SLICE_MAX
        P::Surface la = lvl(0);
        la.target = abi::PipeTexTarget::k2DArray, la.depth = 3, la.layer = 2;
        P::Texture at = tt;
        at.target = la.target, at.depth = 3;
        la.mem = at.mem = {0x700100u, pipe_tex_size_hook(fb, at)};
        GcnTexLevel l0;
        CHECK(col_chain_level(d, at, 0u, 0u, l0) && l0.macro);
        ts.color[0] = la, ts.blend[0].color_mask = 7;
        reset();
        CHECK(pipe_clear_hook(fb, ts, cl));
        r = parse();
        CHECK(r.size() == 1u && cb_ok(r[0], 0x700100u + l0.off, 31u, l0.slice_bytes / 4u / 64u - 1u, 2u | 2u << 13, 14u));
    }

    // CMASK fast clears (radeonsi on GFX6-8): RGBA8 1024x1024, 11 levels; the CMASK of level 0 after the chain, a
    // nibble per 8x8 tile over the pitch and rows padded to 256 x 128 (2 pipes): 8 KiB, CMASK_SLICE 63, 512-byte
    // aligned; 512 - 256 bytes of slack and the CMASK added to the BO
    {
        P::Texture ft;
        ft.fmt = P::PipeFmt::kR8G8B8A8Unorm, ft.width = ft.height = 1024, ft.levels = 11, ft.depth = 1;
        ft.target = abi::PipeTexTarget::k2D, ft.driver_layout = true;
        d->fast_clear = false;
        const uint64_t plain = pipe_tex_size_hook(fb, ft);
        d->fast_clear = true;
        const uint64_t fsz = pipe_tex_size_hook(fb, ft);
        CHECK(plain && fsz == plain + 256u + 8192u);
        ft.mem = {0x200100u, fsz};
        GcnCmask cm;
        GcnTexLevel fl0;
        CHECK(col_cmask(d, ft, cm) && col_chain_level(d, ft, 0u, 0u, fl0) && cm.bytes == 8192u && cm.slice_tile_max == 63u &&
              cm.off >= fl0.total && ((d->vram_mc_base + 0x200100u + cm.off) & 511u) == 0u && cm.off + cm.bytes <= fsz);
        auto lvl = [&](uint32_t l) {
            P::Surface s;
            s.fmt = ft.fmt, s.target = ft.target, s.width = s.height = 1024u >> l, s.level = l;
            s.tex_width = s.tex_height = 1024, s.depth = 1, s.levels = 11, s.mem = ft.mem;
            return s;
        };
        const uint64_t cmask_mc = d->vram_mc_base + 0x200100u + cm.off, l0_mc = d->vram_mc_base + 0x200100u + fl0.off;
        auto cbr = [](const DrawRec& r, uint32_t o) { return r.reg.count(kCtxCbColor0Base + o) ? r.reg.at(kCtxCbColor0Base + o) : ~0u; };
        auto mode = [](const DrawRec& r) { return r.reg.count(kCtxCbColorControl) ? (r.reg.at(kCtxCbColorControl) >> 4 & 7u) : ~0u; };
        auto fast_regs = [&](const DrawRec& r, uint32_t w0) {
            return cbr(r, 0) == l0_mc >> 8 && (cbr(r, 0x10) >> 13 & 1u) && cbr(r, 0x1C) == cmask_mc >> 8 && cbr(r, 0x20) == 63u &&
                   cbr(r, 0x2C) == w0 && cbr(r, 0x30) == 0u;
        };
        auto meta_flushes = [] {
            uint32_t k = 0;
            for (size_t i = 0; i + 1 < g_ring.size(); ++i)
                k += g_ring[i] == pm4_type3(kPm4EventWrite, 1u) && g_ring[i + 1] == kEventFlushAndInvCbMeta;
            return k;
        };
        P::State fs_;
        fs_.ncolor = 1, fs_.blend[0].color_mask = 0xF, fs_.color[0] = lvl(0);
        P::Clear fc;
        fc.mask = abi::kPipeClearColor, fc.color[0] = 0.0f, fc.color[1] = 0.5f, fc.color[2] = 1.0f, fc.color[3] = 1.0f;
        const uint32_t w0 = 0xFFFF8000u; // R 0, G 0x80, B 0xFF, A 0xFF
        // the clear: CB caches flushed with their metadata, then one CP fill of the CMASK with CLEAR_REG (0), no draw
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && parse().empty() && g_dma.size() == 1u && meta_flushes() == 1u && d->fc.size() == 1u);
        if (g_dma.size() == 1u) CHECK(g_dma[0].fill && g_dma[0].dst == cmask_mc && g_dma[0].val == 0u && g_dma[0].bytes == 8192u);
        // clear -> partial draw: a masked clear of a rectangle renders with FAST_CLEAR, the CMASK and the clear words
        fs_.blend[0].color_mask = 0x7, fs_.scissor_en = true, fs_.scissor = {10, 20, 30, 40};
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc));
        std::vector<DrawRec> r = parse();
        CHECK(r.size() == 1u && fast_regs(r[0], w0) && mode(r[0]) == 1u && d->fc.size() == 1u);
        fs_.scissor_en = false, fs_.blend[0].color_mask = 0xF;
        // other levels have no CMASK
        fs_.color[0] = lvl(1);
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && g_dma.empty());
        r = parse();
        CHECK(r.size() == 1u && !(cbr(r[0], 0x10) >> 13 & 1u) && cbr(r[0], 0x2C) == 0u);
        // clear -> readback: the eliminate pass (CB_ELIMINATE_FAST_CLEAR with the CMASK) before the CPU reads level 0
        uint32_t px4[4];
        reset();
        CHECK(pipe_tex_read_hook(fb, ft, 0, 0, 0, 0, 2, 2, px4));
        r = parse();
        CHECK(r.size() == 1u && mode(r[0]) == 2u && fast_regs(r[0], w0) && cbr(r[0], 0x2C) == w0 && d->fc.empty());
        // "set fast_clear 0": the pending clear is eliminated first, then clears of level 0 draw without the CMASK;
        // "set fast_clear 1" fast-clears again
        fs_.color[0] = lvl(0), fs_.blend[0].color_mask = 0xF;
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && d->fc.size() == 1u);
        reset();
        CHECK(hw_set_hook(fb, "fast_clear", 10, 0) && !d->fast_clear && d->fc.empty());
        r = parse();
        CHECK(r.size() == 1u && mode(r[0]) == 2u && fast_regs(r[0], w0));
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && d->fc.empty());
        r = parse();
        CHECK(r.size() == 1u && mode(r[0]) == 1u && !(cbr(r[0], 0x10) >> 13 & 1u));
        CHECK(hw_set_hook(fb, "fast_clear", 10, 1) && d->fast_clear);
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && parse().empty() && d->fc.size() == 1u);
        CHECK(pipe_tex_read_hook(fb, ft, 0, 0, 0, 0, 2, 2, px4) && d->fc.empty());
        // ... and after it, draws to level 0 run without FAST_CLEAR
        fs_.color[0] = lvl(0), fs_.blend[0].color_mask = 0x7;
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc));
        r = parse();
        CHECK(r.size() == 1u && !(cbr(r[0], 0x10) >> 13 & 1u) && mode(r[0]) == 1u);
        // clear -> sample: a draw sampling the chain from level 0 gets the eliminate first; from level 1 it does not
        fs_.blend[0].color_mask = 0xF;
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && d->fc.size() == 1u);
        P::State smp;
        smp.vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        smp.fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaSample));
        smp.ncolor = 1, smp.blend[0].color_mask = 0xF, smp.color[0] = lvl(4);
        smp.tex[1][0].tex = ft, smp.tex[1][0].tex.base_level = 1;
        const float tc0[4] = {};
        reset();
        CHECK(rect_draw(d, smp, {0, 0, 64, 64}, 64, 64, 0.0f, tc0));
        r = parse();
        CHECK(r.size() == 1u && mode(r[0]) == 1u && d->fc.size() == 1u);
        smp.tex[1][0].tex.base_level = 0;
        reset();
        CHECK(rect_draw(d, smp, {0, 0, 64, 64}, 64, 64, 0.0f, tc0));
        r = parse();
        CHECK(r.size() == 2u && d->fc.empty());
        if (r.size() == 2u) CHECK(mode(r[0]) == 2u && fast_regs(r[0], w0) && mode(r[1]) == 1u && cbr(r[1], 0) != l0_mc >> 8);
        // clear -> blit: mip generation from level 0 eliminates first, then draws level 1 from the chain view
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && d->fc.size() == 1u);
        reset();
        CHECK(pipe_blit_hook(fb, lvl(1), {0, 0, 512, 512}, lvl(0), {0, 0, 1024, 1024}, abi::PipeFilter::kLinear, false, false));
        r = parse();
        CHECK(r.size() == 2u && d->fc.empty());
        if (r.size() == 2u) CHECK(mode(r[0]) == 2u && mode(r[1]) == 1u && !(cbr(r[1], 0x10) >> 13 & 1u));
        // uploads into level 0 eliminate first (the CMASK would put the clear colour back over them)
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && d->fc.size() == 1u);
        reset();
        CHECK(pipe_tex_write_hook(fb, ft, 0, 0, 0, 0, 2, 2, px4) && d->fc.empty() && !parse().empty() && mode(parse()[0]) == 2u);
        // freeing the BO forgets the fast clear
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && d->fc.size() == 1u);
        hw_vram_free_hook(fb, 0x200100u, fsz);
        CHECK(d->fc.empty());
        // no fast clear: masked, scissored, a layer of several, the switch off, 128-bit texels, chains up to 512x512
        auto none = [&](P::State& s, const P::Clear& c) {
            reset();
            const bool ok = pipe_clear_hook(fb, s, c);
            return ok && d->fc.empty() && g_dma.empty();
        };
        fs_.blend[0].color_mask = 0x7;
        CHECK(none(fs_, fc));
        fs_.blend[0].color_mask = 0xF, fs_.scissor_en = true, fs_.scissor = {0, 0, 1024, 1000};
        CHECK(none(fs_, fc));
        fs_.scissor_en = false, d->fast_clear = false;
        CHECK(none(fs_, fc));
        d->fast_clear = true;
        P::Texture big = ft;
        big.fmt = P::PipeFmt::kR32G32B32A32Float;
        CHECK(!col_cmask(d, P::Texture{big}, cm));
        P::Texture small = ft;
        small.width = small.height = 512, small.levels = 10;
        small.mem = {0x200100u, pipe_tex_size_hook(fb, small)};
        CHECK(!col_cmask(d, small, cm));
        // a 2D array of two 512x512 layers: one fill for both slices, an eliminate rectangle per layer
        P::Texture fa = ft;
        fa.target = abi::PipeTexTarget::k2DArray, fa.width = fa.height = 512, fa.levels = 2, fa.depth = 2, fa.layers = 2;
        fa.mem = {0x200100u, pipe_tex_size_hook(fb, fa)};
        CHECK(col_cmask(d, fa, cm) && cm.bytes == 2u * 2048u && cm.slice_tile_max == 15u);
        P::Surface as = lvl(0);
        as.target = fa.target, as.width = as.height = as.tex_width = as.tex_height = 512, as.levels = 2, as.depth = 2;
        as.layers = 2, as.mem = fa.mem;
        fs_.color[0] = as;
        reset();
        CHECK(pipe_clear_hook(fb, fs_, fc) && g_dma.size() == 1u && d->fc.size() == 1u);
        if (g_dma.size() == 1u) CHECK(g_dma[0].bytes == 4096u);
        as.layers = 1, fs_.color[0] = as;
        CHECK(none(fs_, fc) || d->fc.size() == 1u); // one layer of two: drawn
        reset();
        CHECK(pipe_tex_read_hook(fb, fa, 0, 1, 0, 0, 2, 2, px4));
        r = parse();
        CHECK(r.size() == 2u && d->fc.empty());
        if (r.size() == 2u) CHECK(mode(r[0]) == 2u && mode(r[1]) == 2u && cbr(r[0], 0x0C) == 0u && cbr(r[1], 0x0C) == (1u | 1u << 13));
    }

    // HTILE (radeonsi on GFX6-8, hiz on): single-sampled depth level 0 in the 1D layout gets an HTILE after the BO's
    // levels at interleave x pipes (512 bytes on Kabini's P2): a dword per 8x8 tile over pitch and rows aligned to
    // 256 x 256, slices aligned to 2 KiB x 2 pipes (tmp/private/addr compares the shape with addrlib on every chip)
    {
        d->hiz = true;
        const uint64_t hb = 0x500100u;
        GcnZsLayout hl;
        CHECK(gcn_zs_layout(P::PipeFmt::kZ24UnormS8Uint, 640, 480, 2560, hl) && hl.pitch_px == 640u && hl.height_px == 480u);
        // 640x480: 768 x 512 / 16 = 24576 bytes, with 512 - 256 bytes of slack; off, a plain BO
        CHECK(pipe_zs_size_hook(fb, P::PipeFmt::kZ24UnormS8Uint, 640, 480, 2560) == hl.total + 256u + 24576u);
        CHECK(hw_set_hook(fb, "hiz", 3, 0) && !d->hiz); // "set hiz 0"
        CHECK(pipe_zs_size_hook(fb, P::PipeFmt::kZ24UnormS8Uint, 640, 480, 2560) == hl.total);
        CHECK(hw_set_hook(fb, "hiz", 3, 1) && d->hiz);
        const P::Surface hs = zsurf(P::PipeFmt::kZ24UnormS8Uint, 640, 480, hb, 4);
        const uint64_t htile_mc = (d->vram_mc_base + hb + hl.total + 511u) & ~uint64_t{511};
        auto dbr = [](const DrawRec& r, uint32_t a) { return r.reg.count(a) ? r.reg.at(a) : 0xDEADBEEFu; };
        // ALLOW_EXPCLEAR, TILE_SURFACE_ENABLE, ZRANGE_PRECISION by the clear value; stencil ALLOW_EXPCLEAR;
        // ADDR5_SWIZZLE_MASK; the HTILE base; FULL_CACHE; HiZ / HiS not forced off; the clear values
        auto hz_regs = [&](const DrawRec& r, uint64_t base, float zc, uint32_t sc, bool stencil = true) {
            return (dbr(r, kCtxDbZInfo) >> 27 & 0x1Fu) == (1u | 1u << 2 | (zc != 0.0f ? 1u << 4 : 0u)) &&
                   (stencil ? (dbr(r, kCtxDbStencilInfo) >> 27 & 7u) == 1u : dbr(r, kCtxDbStencilInfo) == 1u << 29) &&
                   (dbr(r, 0x2803Cu) & 0xFu) == 1u && dbr(r, 0x28014u) == base >> 8 && dbr(r, 0x28ABCu) == 2u &&
                   (dbr(r, kCtxDbRenderOverride) & ~(1u << 16)) == 0u && dbr(r, 0x2802Cu) == f32_bits(zc) && dbr(r, 0x28028u) == sc &&
                   dbr(r, kCtxDbRenderControl) == 0u;
        };
        auto no_hz = [&](const DrawRec& r) {
            return !(dbr(r, kCtxDbZInfo) >> 29 & 1u) && dbr(r, 0x28ABCu) == 0u && (dbr(r, kCtxDbRenderOverride) & ~(1u << 16)) == 0x2Au &&
                   !(dbr(r, 0x2803Cu) & 0xFu);
        };
        auto decompress = [&](const DrawRec& r) {
            return dbr(r, kCtxDbRenderControl) == (3u << 5) && dbr(r, kCtxDbDepthControl) == 0u && (dbr(r, kCtxDbZInfo) >> 29 & 1u);
        };
        auto db_flushes = [] {
            uint32_t k = 0;
            for (size_t i = 0; i + 1 < g_ring.size(); ++i)
                k += g_ring[i] == pm4_type3(kPm4EventWrite, 1u) && g_ring[i + 1] == kEventFlushAndInvDbMeta;
            return k;
        };
        P::State* ms = meta_state(d);
        auto ztest = [&](const P::Surface& z) {
            ms = meta_state(d);
            ms->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
            ms->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaEmpty));
            ms->zs = z, ms->ds.depth_test = ms->ds.depth_write = true, ms->ds.depth_func = abi::PipeCompare::kLess;
            const float tc[4] = {};
            reset();
            return rect_draw(d, *ms, {0, 0, z.width, z.height}, z.width, z.height, 0.5f, tc);
        };
        // first bind: one fill of the HTILE with HTILE_ZS_UNCOMPRESSED, then the draw with it (clear value 1.0)
        CHECK(ztest(hs) && g_dma.size() == 1u && d->hz.size() == 1u);
        if (g_dma.size() == 1u) CHECK(g_dma[0].fill && g_dma[0].dst == htile_mc && g_dma[0].val == 0xFFFFF3FFu && g_dma[0].bytes == 24576u);
        std::vector<DrawRec> r = parse();
        CHECK(r.size() == 1u && hz_regs(r[0], htile_mc, 1.0f, 0u));
        CHECK(ztest(hs) && g_dma.empty() && parse().size() == 1u && hz_regs(parse()[0], htile_mc, 1.0f, 0u));
        // the fast clear: DB caches flushed with HTILE, one fill with HTILE_ZS_CLEAR_REG(0.5), no draw
        P::State cs;
        cs.zs = hs, cs.ds.depth_write = true, cs.ds.front.writemask = 0xFF;
        P::Clear hc;
        hc.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, hc.depth = 0.5f, hc.stencil = 7;
        reset();
        CHECK(pipe_clear_hook(fb, cs, hc) && parse().empty() && g_dma.size() == 1u && db_flushes() == 1u);
        if (g_dma.size() == 1u) CHECK(g_dma[0].dst == htile_mc && g_dma[0].val == (0xF0u | 8192u << 18) && g_dma[0].bytes == 24576u);
        // clear -> draw: DB_DEPTH_CLEAR 0.5 and DB_STENCIL_CLEAR 7 for the cleared tiles
        CHECK(ztest(hs) && g_dma.empty() && parse().size() == 1u && hz_regs(parse()[0], htile_mc, 0.5f, 7u));
        // a clear to 0: ZRANGE_PRECISION 0 (zbase is the minimum)
        hc.depth = 0.0f;
        reset();
        CHECK(pipe_clear_hook(fb, cs, hc) && g_dma.size() == 1u && g_dma[0].val == 0xF0u);
        CHECK(ztest(hs) && hz_regs(parse()[0], htile_mc, 0.0f, 7u));
        // clears the HTILE cannot take draw with it (the DB keeps it up to date), no fill of the planes: depth alone
        // with stencil present, a stencil write mask, a scissor
        auto drawn = [&](P::State& s2, const P::Clear& c2, float zc, uint32_t sc) {
            reset();
            const bool ok2 = pipe_clear_hook(fb, s2, c2);
            const std::vector<DrawRec> rr = parse();
            return ok2 && g_dma.empty() && rr.size() == 1u && hz_regs(rr[0], htile_mc, zc, sc);
        };
        hc.mask = abi::kPipeClearDepth;
        CHECK(drawn(cs, hc, 0.0f, 7u));
        hc.mask |= abi::kPipeClearStencil, cs.ds.front.writemask = 0x0F;
        CHECK(drawn(cs, hc, 0.0f, 7u));
        cs.ds.front.writemask = 0xFF, cs.scissor_en = true, cs.scissor = {0, 0, 640, 479};
        CHECK(drawn(cs, hc, 0.0f, 7u));
        cs.scissor_en = false;
        // without masks the state's depth write does not matter
        cs.ds.depth_write = false, hc.mask |= abi::kPipeClearNoMasks, hc.depth = 1.0f, hc.stencil = 0;
        reset();
        CHECK(pipe_clear_hook(fb, cs, hc) && parse().empty() && g_dma.size() == 1u && g_dma[0].val == (0xF0u | 16383u << 18));
        cs.ds.depth_write = true, hc.mask &= ~abi::kPipeClearNoMasks;
        // clear -> readback: a decompress draw (DEPTH_ and STENCIL_COMPRESS_DISABLE, no tests, the HTILE bound)
        // before the detile draws; then the HTILE is clean, and the next read does not decompress
        static std::vector<DrawRec> first_idle;
        first_idle.clear();
        gcn_wait_idle(fb), d->vb_write_off = 0u; // no pool wrap between the decompress and the detile draws
        g_on_idle = [] {
            if (first_idle.empty()) first_idle = parse();
            detile_gpu();
        };
        std::vector<uint32_t> hout(100u * 20u);
        reset();
        CHECK(hw_read_rect_hook(fb, hb, 0u, 2560u, 10, 5, 100, 20, hout.data()) && hz_find(d, hb) && !hz_find(d, hb)->dirty);
        CHECK(first_idle.size() == 2u);
        if (first_idle.size() == 2u)
            CHECK(decompress(first_idle[0]) && dbr(first_idle[0], 0x28014u) == htile_mc >> 8 && dbr(first_idle[1], kCtxDbRenderControl) == 0u &&
                  !dbr(first_idle[1], kCtxDbZInfo));
        bool hsame = true;
        for (uint32_t i = 0; i < 20u; ++i)
            for (uint32_t j = 0; j < 100u; ++j) hsame = hsame && hout[i * 100u + j] == zval(10 + j, 5 + i);
        CHECK(hsame);
        first_idle.clear();
        reset();
        CHECK(hw_read_rect_hook(fb, hb, 0u, 2560u, 10, 5, 100, 20, hout.data()) && first_idle.size() == 1u &&
              !decompress(first_idle[0]));
        g_on_idle = nullptr;
        // VI: DECOMPRESS_ON_N_ZPLANES 15 with ALLOW_EXPCLEAR (ac_get_decompress_on_z_planes without TC-compatible HTILE)
        {
            const GcnGen g0 = set_gen(GcnGen::kVi);
            CHECK(ztest(hs) && parse().size() == 1u && (dbr(parse()[0], kCtxDbZInfo) >> 23 & 0xFu) == 15u);
            set_gen(g0);
            CHECK(ztest(hs) && (dbr(parse()[0], kCtxDbZInfo) >> 23 & 0xFu) == 0u);
        }
        // a whole-surface DMA copy between driver_zs: the source decompressed first, the destination's HTILE starts
        // over (made again on its next bind)
        const P::Surface hd = zsurf(P::PipeFmt::kZ24UnormS8Uint, 640, 480, 0x300000, 4);
        CHECK(ztest(hd) && d->hz.size() == 2u);
        reset();
        CHECK(pipe_clear_hook(fb, cs, hc) && hz_find(d, hb)->dirty);
        reset();
        CHECK(pipe_blit_hook(fb, hd, {0, 0, 640, 480}, hs, {0, 0, 640, 480}, abi::PipeFilter::kNearest, false, false));
        r = parse();
        CHECK(r.size() == 1u && decompress(r[0]) && g_dma.size() == 1u && !g_dma[0].fill && g_dma[0].src == hb &&
              !hz_find(d, 0x300000u) && !hz_find(d, hb)->dirty);
        CHECK(ztest(hd) && g_dma.size() == 1u && g_dma[0].val == 0xFFFFF3FFu);
        hw_vram_free_hook(fb, 0x300000u, hd.mem.size);
        CHECK(d->hz.size() == 1u);
        // other levels, multisampled depth and (with hiz off) new surfaces have no HTILE; existing ones keep theirs
        P::Surface m4 = hs;
        m4.samples = 4;
        CHECK(!hz_of(d, m4, true));
        d->hiz = false;
        const P::Surface hn = zsurf(P::PipeFmt::kZ16Unorm, 64, 64, 0x300000, 2);
        CHECK(ztest(hn) && g_dma.empty() && parse().size() == 1u && no_hz(parse()[0]) && !hz_find(d, 0x300000u));
        CHECK(ztest(hs) && hz_regs(parse()[0], htile_mc, 1.0f, 0u));
        d->hiz = true;
        // Z16 (no stencil in HTILE): HTILE_Z_UNCOMPRESSED, TILE_STENCIL_DISABLE; HTILE_Z_CLEAR_REG(0.25) =
        // min = max = 4096
        const P::Surface h16 = zsurf(P::PipeFmt::kZ16Unorm, 256, 256, 0x300000, 2);
        GcnZsLayout l16;
        CHECK(gcn_zs_layout(h16.fmt, 256, 256, 512, l16));
        const uint64_t h16_mc = (0x300000u + l16.total + 511u) & ~uint64_t{511};
        CHECK(ztest(h16) && g_dma.size() == 1u && g_dma[0].val == 0xFFFC000Fu && g_dma[0].bytes == 4096u &&
              hz_regs(parse()[0], h16_mc, 1.0f, 0u, false));
        P::State c16;
        c16.zs = h16, c16.ds.depth_write = true;
        P::Clear z16c;
        z16c.mask = abi::kPipeClearDepth, z16c.depth = 0.25f;
        reset();
        CHECK(pipe_clear_hook(fb, c16, z16c) && parse().empty() && g_dma.size() == 1u &&
              g_dma[0].val == (4096u << 4 | 4096u << 18));
        hw_vram_free_hook(fb, 0x300000u, h16.mem.size);

        // a mipmapped 2D array Z32F 256x256 with 3 layers: the HTILE of level 0 covers its 4 slices (4 KiB each)
        P::Texture zt;
        zt.fmt = P::PipeFmt::kZ32Float, zt.target = abi::PipeTexTarget::k2DArray, zt.width = zt.height = 256;
        zt.levels = 9, zt.depth = 3, zt.layers = 3, zt.driver_layout = true;
        d->hiz = false;
        const uint64_t zt_plain = pipe_tex_size_hook(fb, zt);
        d->hiz = true;
        zt.mem = {0x200100u, pipe_tex_size_hook(fb, zt)};
        CHECK(zt.mem.size == zt_plain + 256u + 4u * 4096u);
        GcnZsLayout zl;
        CHECK(gcn_zs_level(zt.fmt, 256, 256, 9, 0, zl, 3));
        const uint64_t zt_htile = (0x200100u + zl.total + 511u) & ~uint64_t{511};
        P::Surface za = zs_tex_surface(zt, 0, 0);
        za.layers = 3;
        P::State zcs;
        zcs.zs = za, zcs.ds.depth_write = true;
        P::Clear zcc;
        zcc.mask = abi::kPipeClearDepth, zcc.depth = 1.0f;
        reset();
        CHECK(pipe_clear_hook(fb, zcs, zcc) && parse().empty() && g_dma.size() == 1u);
        if (g_dma.size() == 1u) CHECK(g_dma[0].dst == zt_htile && g_dma[0].bytes == 4u * 4096u && g_dma[0].val == (16383u << 4 | 16383u << 18));
        // one layer of three is no fast clear: drawn with that layer's HTILE slice
        za.layers = 1, za.layer = 2, zcs.zs = za;
        reset();
        CHECK(pipe_clear_hook(fb, zcs, zcc) && g_dma.empty() && parse().size() == 1u &&
              hz_regs(parse()[0], zt_htile + 2u * 4096u, 1.0f, 0u, false));
        // level 1: no HTILE
        CHECK(ztest(zs_tex_surface(zt, 1, 0)) && g_dma.empty() && parse().size() == 1u && no_hz(parse()[0]));
        // clear -> sample: a draw sampling from level 1 does not decompress; from level 0, a decompress draw per
        // layer at its HTILE slice first; then the texture is clean
        P::State smp;
        smp.vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        smp.fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaSample));
        smp.ncolor = 1, smp.blend[0].color_mask = 0xF, smp.color[0] = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 64, 0x100000, 4);
        smp.tex[1][0].tex = zt, smp.tex[1][0].tex.base_level = 1;
        const float tc0[4] = {};
        reset();
        CHECK(rect_draw(d, smp, {0, 0, 64, 64}, 64, 64, 0.0f, tc0) && parse().size() == 1u && hz_find(d, 0x200100u)->dirty);
        smp.tex[1][0].tex.base_level = 0;
        reset();
        CHECK(rect_draw(d, smp, {0, 0, 64, 64}, 64, 64, 0.0f, tc0) && !hz_find(d, 0x200100u)->dirty);
        r = parse();
        CHECK(r.size() == 4u && db_flushes() >= 1u);
        if (r.size() == 4u) {
            for (uint32_t k = 0; k < 3u; ++k)
                CHECK(decompress(r[k]) && dbr(r[k], 0x28014u) == (zt_htile + k * 4096u) >> 8 &&
                      dbr(r[k], kCtxDbZReadBase) == (0x200100u + k * zl.z_bytes) >> 8);
            CHECK(dbr(r[3], kCtxDbRenderControl) == 0u);
        }
        reset();
        CHECK(rect_draw(d, smp, {0, 0, 64, 64}, 64, 64, 0.0f, tc0) && parse().size() == 1u);
        // draw -> sample: a depth draw into level 0 (no clear) leaves it to decompress as well
        CHECK(ztest(zs_tex_surface(zt, 0, 1)) && hz_find(d, 0x200100u)->dirty);
        reset();
        CHECK(rect_draw(d, smp, {0, 0, 64, 64}, 64, 64, 0.0f, tc0) && parse().size() == 4u && decompress(parse()[0]));
        // draw -> dispatch sampling level 0: decompressed before the dispatch
        CHECK(ztest(zs_tex_surface(zt, 0, 0)) && hz_find(d, 0x200100u)->dirty);
        {
            P::State cst;
            cst.cs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaDownload));
            cst.tex[2][0].tex = zt;
            P::Dispatch dp;
            reset();
            (void)pipe_dispatch_hook(fb, cst, dp);
            r = parse();
            CHECK(!hz_find(d, 0x200100u)->dirty && r.size() == 3u && decompress(r[0]));
            (g_ring.clear(), g_ring_ran = 0);
        }
        // clear -> blit: mip generation from level 0 decompresses first
        za.layers = 3, za.layer = 0, zcs.zs = za;
        reset();
        CHECK(pipe_clear_hook(fb, zcs, zcc) && hz_find(d, 0x200100u)->dirty);
        reset();
        CHECK(pipe_blit_hook(fb, zs_tex_surface(zt, 1, 0), {0, 0, 128, 128}, zs_tex_surface(zt, 0, 0), {0, 0, 256, 256},
                             abi::PipeFilter::kNearest, false, false));
        r = parse();
        CHECK(r.size() == 4u && !hz_find(d, 0x200100u)->dirty);
        if (r.size() == 4u) CHECK(decompress(r[0]) && decompress(r[2]) && !decompress(r[3]) && no_hz(r[3]));
        // uploads into a fast-cleared level 0 draw with the HTILE (EXPCLEAR keeps the cleared tiles), no decompress
        reset();
        CHECK(pipe_clear_hook(fb, zcs, zcc));
        const float up[4] = {0.5f, 0.5f, 0.5f, 0.5f};
        reset();
        CHECK(pipe_tex_write_hook(fb, zt, 0, 1, 0, 0, 2, 2, up));
        r = parse();
        CHECK(!r.empty());
        for (const DrawRec& u : r) CHECK(!decompress(u) && hz_regs(u, zt_htile + 4096u, 1.0f, 0u, false));
        // blits from a fast-cleared level 0 decompress it first: a Z24S8 region (depth, then the stencil bits) and a
        // scaled depth copy (pipe_blit_region)
        reset();
        CHECK(pipe_clear_hook(fb, cs, hc) && hz_find(d, hb)->dirty);
        const P::Surface hd2 = zsurf(P::PipeFmt::kZ24UnormS8Uint, 640, 480, 0x300000, 4);
        reset();
        CHECK(pipe_blit_hook(fb, hd2, {0, 0, 64, 64}, hs, {8, 8, 64, 64}, abi::PipeFilter::kNearest, false, false));
        r = parse();
        CHECK(r.size() == 11u && !hz_find(d, hb)->dirty);
        if (r.size() == 11u) CHECK(decompress(r[0]) && dbr(r[0], 0x28014u) == htile_mc >> 8 && !decompress(r[1]));
        reset();
        CHECK(pipe_clear_hook(fb, zcs, zcc) && hz_find(d, 0x200100u)->dirty);
        P::Blit zb;
        zb.mask = abi::kPipeBlitDepth, zb.filter = abi::PipeFilter::kNearest, zb.clip = {0, 0, 128, 128};
        zb.dst[2] = zb.dst[3] = 128, zb.src[2] = zb.src[3] = 256;
        reset();
        CHECK(pipe_blit_region_hook(fb, zs_tex_surface(zt, 1, 0), zs_tex_surface(zt, 0, 0), zb));
        r = parse();
        CHECK(r.size() == 4u && !hz_find(d, 0x200100u)->dirty);
        if (r.size() == 4u) CHECK(decompress(r[0]) && decompress(r[2]) && !decompress(r[3]));
        hw_vram_free_hook(fb, 0x300000u, hd2.mem.size);
        // a driver_zs only ever fast-cleared reads back (hw_read_rect knows it), decompressed first
        const P::Surface hf = zsurf(P::PipeFmt::kZ24UnormS8Uint, 128, 64, 0x300000, 4);
        P::State fcs = cs;
        fcs.zs = hf;
        reset();
        CHECK(pipe_clear_hook(fb, fcs, hc) && parse().empty() && g_dma.size() == 1u);
        first_idle.clear();
        g_on_idle = [] {
            if (first_idle.empty()) first_idle = parse();
            detile_gpu();
        };
        reset();
        CHECK(hw_read_rect_hook(fb, 0x300000u, 0u, 512u, 0, 0, 16, 16, hout.data()) && first_idle.size() == 2u &&
              decompress(first_idle[0]));
        g_on_idle = nullptr;
        hw_vram_free_hook(fb, 0x300000u, hf.mem.size);
        // freeing the BOs forgets their HTILE
        hw_vram_free_hook(fb, 0x200100u, zt.mem.size);
        hw_vram_free_hook(fb, hb, hs.mem.size);
        CHECK(d->hz.empty());
        d->hiz = false;
    }

    // Layers of depth textures in the DB layout: every level holds its layers' slices, pow2-padded in number for
    // mip chains (addrlib PostComputeMipLevel); offsets worked out by hand from ac_surface gfx6_compute_level
    {
        GcnZsLayout l;
        // 2D array Z24S8 64x32, 7 levels, 3 layers in 4 slices: Z levels at 0, 32768, 40960, ...; stencil from 47104
        CHECK(gcn_zs_level(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 7, 2, l, 3, 2) && l.z_off == 40960u + 2u * 512u &&
              l.z_bytes == 512u && l.s_off == 57344u + 2u * 256u && l.s_bytes == 256u && l.pitch_px == 16u &&
              l.total == 62464u);
        CHECK(!gcn_zs_level(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 7, 2, l, 3, 3));
        // Single-level cube Z16 32x32: six slices of 2048 bytes; mipmapped cube Z32F 16x16: eight slices per level
        CHECK(gcn_zs_level(P::PipeFmt::kZ16Unorm, 32, 32, 1, 0, l, 6, 5) && l.z_off == 10240u && l.total == 12288u);
        CHECK(gcn_zs_level(P::PipeFmt::kZ32Float, 16, 16, 5, 1, l, 6, 3) && l.z_off == 8192u + 3u * 256u &&
              l.total == 16384u);
        P::Texture ta;
        ta.fmt = P::PipeFmt::kZ24UnormS8Uint, ta.target = abi::PipeTexTarget::k2DArray, ta.width = 64, ta.height = 32;
        ta.levels = 7, ta.depth = 3;
        CHECK(pipe_tex_size_hook(fb, ta) == 62464u);
        P::Texture tcube;
        tcube.fmt = P::PipeFmt::kZ16Unorm, tcube.target = abi::PipeTexTarget::kCube, tcube.width = tcube.height = 32;
        tcube.depth = 6;
        CHECK(pipe_tex_size_hook(fb, tcube) == 12288u);
        tcube.target = abi::PipeTexTarget::k1DArray, tcube.height = 1, tcube.depth = 4;
        CHECK(pipe_tex_size_hook(fb, tcube) == 4u * 32u * 8u * 2u);
        tcube.target = abi::PipeTexTarget::kCube, tcube.height = 32, tcube.depth = 6;
        ta.driver_layout = true, ta.mem = {0x700000u, 62464u};
        tcube.driver_layout = true, tcube.mem = {0x740000u, 12288u};

        // Clearing level 2, layer 2: DMA fills of that slice of both planes; the scissored draw's DB bases there
        P::Surface lv = zs_tex_surface(ta, 2, 2);
        CHECK(db_layout(lv) && lv.depth == 3u && lv.layer == 2u);
        reset();
        P::State zst;
        zst.zs = lv;
        P::Clear zc2;
        zc2.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, zc2.depth = 1.0f, zc2.stencil = 3;
        zst.ds.depth_write = true, zst.ds.front.writemask = 0xFF;
        CHECK(pipe_clear_hook(fb, zst, zc2) && g_dma.size() == 2u);
        if (g_dma.size() == 2u)
            CHECK(g_dma[0].dst == 0x700000u + 41984u && g_dma[0].bytes == 512u && g_dma[1].dst == 0x700000u + 57856u &&
                  g_dma[1].bytes == 256u);
        reset();
        zst.scissor_en = true, zst.scissor = {0, 0, 8, 8};
        ok = pipe_clear_hook(fb, zst, zc2);
        r = parse();
        CHECK(ok && r.size() == 1u);
        if (r.size() == 1u)
            CHECK(r[0].reg.at(kCtxDbZWriteBase) == (0x700000u + 41984u) >> 8 &&
                  r[0].reg.at(kCtxDbStencilWriteBase) == (0x700000u + 57856u) >> 8 &&
                  r[0].reg.at(kCtxDbDepthSize) == 1u && r[0].reg.at(kCtxDbDepthSlice) == 1u);
        // Reading cube face 5 back: the plane view starts at its slice
        reset();
        std::vector<uint16_t> face(32u * 32u);
        CHECK(pipe_tex_read_hook(fb, tcube, 0, 5, 0, 0, 32, 32, face.data()));
        r = parse();
        CHECK(r.size() == 1u && uint64_t{rdu(ud64(r[0], kShSpiUserDataPs0))} << 8 == 0x740000u + 10240u);
        reset();
        CHECK(!pipe_tex_read_hook(fb, tcube, 0, 6, 0, 0, 32, 32, face.data()) && why(*d, "driver layout texture"));
        // Sampling the array: the BO base, TYPE 2D_ARRAY over DB tile index 0, level 0 pitch, POW2_PAD of the chain
        auto* sfs = reinterpret_cast<GcnPipeShader*>(
            pipe_shader_create_hook(fb, tex_module(S::Stage::kFragment, S::Op::kTex, S::TexTarget::kShadow2DArray)));
        P::State* ms = meta_state(d);
        ms->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        ms->fs = reinterpret_cast<P::Shader*>(sfs);
        ms->color[0] = c8, ms->ncolor = 1;
        ms->tex[1][0].tex = ta, ms->tex[1][0].tex.max_level = 0;
        ms->tex[1][0].samp.compare = static_cast<uint32_t>(abi::PipeCompare::kLess);
        reset();
        CHECK(sfs && pipe_draw_supported_hook(fb, *ms, dr));
        const float tc0[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        ok = sfs && rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
        r = parse();
        CHECK(ok && r.size() == 1u);
        if (r.size() == 1u) {
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            CHECK(uint64_t{rdu(tx)} << 8 == 0x700000u && rdu(tx + 12) >> 28 == kGcnImgType2DArray &&
                  ((rdu(tx + 12) >> 20) & 0x1Fu) == kGcnDbTileModeIndex && ((rdu(tx + 12) >> 25) & 1u) == 1u &&
                  ((rdu(tx + 12) >> 16) & 0xFu) == 0u);
            CHECK((rdu(tx + 16) & 0x1FFFu) == 2u && ((rdu(tx + 16) >> 13) & 0x3FFFu) == 63u && rdu(tx + 20) == 2u << 13);
            CHECK(((rdu(tx + 32) >> 12) & 7u) == kGcnCmpLess);
        }
        // Stencil view of the array: the STENCIL_8 plane of level 0 (from 47104) as R8_UINT, DB tile index, same pitch
        ms->tex[1][0].tex.stencil = true, ms->tex[1][0].samp.compare = abi::kPipeNone;
        reset();
        ok = sfs && pipe_draw_supported_hook(fb, *ms, dr) && rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
        r = parse();
        CHECK(ok && r.size() == 1u);
        if (r.size() == 1u) {
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            const ImgFmtDesc s8 = map_tex_fmt(P::PipeFmt::kR8Uint);
            CHECK(uint64_t{rdu(tx)} << 8 == 0x700000u + 47104u && ((rdu(tx + 4) >> 20) & 0x3Fu) == s8.data_fmt &&
                  ((rdu(tx + 4) >> 26) & 0xFu) == s8.num_fmt && ((rdu(tx + 12) >> 20) & 0x1Fu) == kGcnDbTileModeIndex &&
                  ((rdu(tx + 16) >> 13) & 0x3FFFu) == 63u);
        }
        ms->tex[1][0].tex.stencil = false;
    }

    // Texel uploads and reads of DB layout textures (pipe_tex_write/read)
    {
        P::Texture tx;
        tx.fmt = P::PipeFmt::kZ24UnormS8Uint, tx.target = abi::PipeTexTarget::k2D, tx.width = 40, tx.height = 20;
        tx.levels = 1, tx.driver_zs = true;
        tx.mem = {0xD00000u, pipe_zs_size_hook(fb, tx.fmt, 40, 20, 160)};
        std::vector<uint32_t> px(16u * 8u);
        for (uint32_t i = 0; i < px.size(); ++i) px[i] = 0x5A000000u | i;
        reset();
        ok = pipe_tex_write_hook(fb, tx, 0, 0, 4, 2, 16, 8, px.data());
        r = parse();
        CHECK(ok && r.size() == 10u);
        if (r.size() == 10u) {
            const uint64_t t = ud64(r[0], kShSpiUserDataPs0);
            const uint64_t stg = uint64_t{rdu(t)} << 8;
            same = true;
            for (uint32_t i = 0; i < 8u; ++i)
                for (uint32_t j = 0; j < 16u; ++j) same = same && rdu(stg + i * 256u + j * 4u) == px[i * 16u + j];
            CHECK(same && vtx(r[0], 0, 0, 0) == ndc(4, 40) && vtx(r[0], 0, 3, 1) == ndc(10, 20));
            zs_passes(r, stg, stg, 9u, 24u, P::PipeFmt::kR32Uint);
        }
        reset();
        CHECK(!pipe_tex_write_hook(fb, tx, 1, 0, 0, 0, 4, 4, px.data()) && why(*d, "driver layout texture"));
        // Z16: packed 16-bit texels from the zero-extended detile words
        tx.fmt = P::PipeFmt::kZ16Unorm, tx.mem.size = pipe_zs_size_hook(fb, tx.fmt, 40, 20, 80);
        std::vector<uint16_t> z16(12u * 5u);
        reset();
        g_on_idle = detile_gpu;
        CHECK(pipe_tex_read_hook(fb, tx, 0, 0, 3, 1, 12, 5, z16.data()));
        g_on_idle = nullptr;
        same = true;
        for (uint32_t i = 0; i < 5u; ++i)
            for (uint32_t j = 0; j < 12u; ++j) same = same && z16[i * 12u + j] == static_cast<uint16_t>(zval(3 + j, 1 + i));
        CHECK(same);
    }

    // Array and cube sampling: every target and op compiles on GFX6, GFX7 and GFX8; the GFX8 code disassembles
    // cleanly with the MIMG opcode ACO picks, DA on array and cube addresses, v_cube* face coordinates
    {
        using T = S::TexTarget;
        const T targets[] = {T::k1D, T::k2D, T::k3D, T::kCube, T::k1DArray, T::k2DArray, T::kCubeArray, T::kShadow1D,
                             T::kShadow2D, T::kShadowCube, T::kShadow2DArray, T::kShadow1DArray, T::kShadowCubeArray};
        const S::Op ops[] = {S::Op::kTex, S::Op::kTxp, S::Op::kTxl, S::Op::kTxb, S::Op::kTxf, S::Op::kTxs};
        int compiled = 0, clean = 0, expected = 0, refused_ok = 0;
        for (S::Stage stg : {S::Stage::kFragment, S::Stage::kVertex})
            for (S::Op op : ops)
                for (T t : targets) {
                    const bool cube = t == T::kCube || t == T::kCubeArray || t == T::kShadowCube || t == T::kShadowCubeArray;
                    const bool arr = t == T::k1DArray || t == T::k2DArray || t == T::kCubeArray || t == T::kShadow2DArray ||
                                     t == T::kShadow1DArray || t == T::kShadowCubeArray;
                    const bool sh = t >= T::kShadow1D && t <= T::kShadowCubeArray;
                    // Not in the IR: projective arrays and cubes, fetches from cubes and shadow targets, the shadow
                    // cube array reference without s1, vertex bias
                    const bool valid = !(op == S::Op::kTxp && (cube || arr)) && !(op == S::Op::kTxf && (cube || sh)) &&
                                       !(t == T::kShadowCubeArray && (op == S::Op::kTex || op == S::Op::kTxp)) &&
                                       !(stg == S::Stage::kVertex && op == S::Op::kTxb);
                    const S::Module m = tex_module(stg, op, t);
                    GcnShaderProg pg;
                    GcnPipeShader mt;
                    if (!valid) {
                        refused_ok += op == S::Op::kTxb || !gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt);
                        continue;
                    }
                    const bool ok_all = gcn_compile_pipe_shader(GcnGen::kSi, m, pg, mt) &&
                                        gcn_compile_pipe_shader(GcnGen::kCik, m, pg, mt) &&
                                        gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt);
                    if (!ok_all) {
                        std::printf("FAIL compile op %u target %u stage %u\n", unsigned(op), unsigned(t), unsigned(stg));
                        continue;
                    }
                    ++compiled;
                    const std::string a = gfx8_disasm(pg.code.data(), pg.count);
                    clean += disasm_clean(a);
                    const char* mn = "v_bfe_u32";
                    if (op == S::Op::kTxf) mn = "image_load_mip ";
                    else if (op == S::Op::kTxl) mn = sh ? "image_sample_c_l " : "image_sample_l ";
                    else if (op == S::Op::kTxb) mn = sh ? "image_sample_c_b " : "image_sample_b ";
                    else if (op != S::Op::kTxs && stg == S::Stage::kVertex) mn = sh ? "image_sample_c_lz " : "image_sample_lz ";
                    else if (op != S::Op::kTxs) mn = sh ? "image_sample_c " : "image_sample ";
                    const bool img = op != S::Op::kTxs;
                    const bool e = has(a, mn) && (!img || has(a, " da") == (cube || arr)) &&
                                   has(a, "v_cubeid_f32") == (cube && img && op != S::Op::kTxf);
                    if (!e) std::printf("FAIL listing op %u target %u stage %u:\n%s", unsigned(op), unsigned(t), unsigned(stg), a.c_str());
                    expected += e;
                }
        CHECK(compiled == 109 && clean == compiled && expected == compiled && refused_ok == 47);
        // Address order (bias, reference, coordinates, slice, lod) into v8..: s0 in v16..v19, s1.xy in v20, v21
        auto listing = [](S::Op op, T t) {
            GcnShaderProg pg;
            GcnPipeShader mt;
            const std::string a = gcn_compile_pipe_shader(GcnGen::kVi, tex_module(S::Stage::kFragment, op, t), pg, mt)
                                      ? gfx8_disasm(pg.code.data(), pg.count) : std::string();
            if (std::getenv("GCN_LIST")) std::printf("--- op %u target %u\n%s", unsigned(op), unsigned(t), a.c_str());
            return a;
        };
        std::string a = listing(S::Op::kTxb, T::kShadowCubeArray); // bias, s1.y reference, face coordinates
        CHECK(addr_src(a, 0) == "0.5" && addr_src(a, 1) == "0x3e800000" && addr_src(a, 2) == dst_of(a, "v_madak_f32", 0) &&
              addr_src(a, 3) == dst_of(a, "v_madak_f32", 1) && addr_src(a, 4) == dst_of(a, "v_madmk_f32", 0) &&
              has(a, "0x41000000") && has(a, "0x3fc00000") && has(a, "v_cubema_f32") && has(a, "v_rndne_f32"));
        a = listing(S::Op::kTxl, T::kShadow2DArray); // reference, x, y, rounded layer, lod
        CHECK(addr_src(a, 4) == "0.5" && addr_src(a, 3) == dst_of(a, "v_rndne_f32_e32", 0) && addr_src(a, 0) != addr_src(a, 1));
        a = listing(S::Op::kTxp, T::kShadow1D); // x and the reference divided by q, reference first
        CHECK(addr_src(a, 0) == dst_of(a, "v_mul_f32_e32", 1) && addr_src(a, 1) == dst_of(a, "v_mul_f32_e32", 0) &&
              dst_of(a, "v_mul_f32_e32", 2).empty());
        // unread components are not interpolated: x and y of the 2D coordinate only
        a = listing(S::Op::kTex, T::k2D);
        {
            size_t n = 0;
            for (size_t p = 0; (p = a.find("v_interp_p1_f32", p)) != std::string::npos; ++p) ++n;
            CHECK(n == 2 && has(a, "attr0.y") && !has(a, "attr0.z"));
        }
        a = listing(S::Op::kTxf, T::k2DArray); // (x, y, layer, lod)
        CHECK(addr_src(a, 3) == "1" && has(a, "dmask:0xf unorm da"));
        // TXS: cube array layers / 6 by the 0xAAAAAAAB reciprocal, 1D array layers in y (T# word 5 fields)
        a = listing(S::Op::kTxs, T::kCubeArray);
        CHECK(has(a, "v_mul_hi_u32") && has(a, "0xaaaaaaab") && has(a, ", 13, 13\n"));
        a = listing(S::Op::kTxs, T::k1DArray);
        CHECK(has(a, ", 13, 13\n") && !has(a, "v_mul_hi_u32"));
    }

    // TG4 on 2D and cube targets (arrays, shadow), LODQ on every target, TXD on all but the shadow cube array
    {
        using T = S::TexTarget;
        const T targets[] = {T::k1D, T::k2D, T::k3D, T::kCube, T::k1DArray, T::k2DArray, T::kCubeArray, T::kShadow1D,
                             T::kShadow2D, T::kShadowCube, T::kShadow2DArray, T::kShadow1DArray, T::kShadowCubeArray};
        int compiled = 0, expected = 0, refused = 0;
        for (S::Op op : {S::Op::kTg4, S::Op::kLodq, S::Op::kTxd})
            for (T t : targets) {
                const bool cube = t == T::kCube || t == T::kCubeArray || t == T::kShadowCube || t == T::kShadowCubeArray;
                const bool arr = t == T::k1DArray || t == T::k2DArray || t == T::kCubeArray || t == T::kShadow2DArray ||
                                 t == T::kShadow1DArray || t == T::kShadowCubeArray;
                const bool sh = t >= T::kShadow1D && t <= T::kShadowCubeArray;
                const bool d1 = t == T::k1D || t == T::k1DArray || t == T::kShadow1D || t == T::kShadow1DArray;
                const bool valid = op == S::Op::kLodq || (op == S::Op::kTg4 && !d1 && t != T::k3D) ||
                                   (op == S::Op::kTxd && t != T::kShadowCubeArray);
                GcnShaderProg pg;
                GcnPipeShader mt;
                const S::Module m = tex3_module(S::Stage::kFragment, op, t);
                if (!valid) {
                    refused += !gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt);
                    continue;
                }
                if (!gcn_compile_pipe_shader(GcnGen::kSi, m, pg, mt) || !gcn_compile_pipe_shader(GcnGen::kCik, m, pg, mt) ||
                    !gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt)) {
                    std::printf("FAIL compile op %u target %u\n", unsigned(op), unsigned(t));
                    continue;
                }
                ++compiled;
                const std::string a = gfx8_disasm(pg.code.data(), pg.count);
                const char* mn = op == S::Op::kLodq ? "image_get_lod " : op == S::Op::kTg4 ? (sh ? "image_gather4_c_lz " : "image_gather4_lz ")
                                                                                             : (sh ? "image_sample_c_d " : "image_sample_d ");
                const bool e = disasm_clean(a) && has(a, mn) && has(a, " da") == (cube || arr) && has(a, "v_cubeid_f32") == cube &&
                               has(a, "v_rndne_f32") == (arr && op != S::Op::kLodq) &&
                               (op != S::Op::kTg4 || has(a, sh ? "dmask:0x1" : "dmask:0x2"));
                if (!e) std::printf("FAIL listing op %u target %u:\n%s", unsigned(op), unsigned(t), a.c_str());
                expected += e;
            }
        CHECK(compiled == 33 && expected == compiled && refused == 6);
        // Multisampled targets: TXF as IMAGE_LOAD with the sample index after x, y (and the layer), no lod; other
        // sampling ops refused
        {
            int good = 0;
            for (T t : {T::k2DMS, T::k2DMSArray}) {
                S::Module m;
                m.stage = S::Stage::kFragment;
                const uint32_t in = m.input(S::Sem::kGeneric, 0), si = m.input(S::Sem::kGeneric, 1), r = m.temp();
                m.sampler(0, t, S::TexRet::kFloat);
                S::Inst& i = m.emit(S::Op::kTxf, S::rdst(r), S::isrc(in), S::isrc(si));
                i.unit = 0, i.target = t;
                m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 0)), S::rsrc(r));
                GcnShaderProg pg;
                GcnPipeShader mt;
                if (!gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt)) continue;
                GcnEmu e;
                e.code.assign(pg.code.data(), pg.code.data() + pg.count);
                e.mem.assign(0x4000, 0);
                e.s[0] = 0x200, e.s[2] = 0x100;
                for (int l = 0; l < 64; ++l)
                    for (int c = 0; c < 4; ++c)
                        e.interp[0][c][l] = GcnEmu::f(static_cast<uint32_t>(l * 4 + c)), e.interp[1][c][l] = GcnEmu::f(static_cast<uint32_t>(l & 7));
                if (!e.run() || e.mimgs.size() != 1u) continue;
                const GcnEmu::Mimg& mi = e.mimgs[0];
                const bool arr = t == T::k2DMSArray;
                bool v = mi.op == 0x00u && mi.da == arr && mi.unrm && mi.dmask == 0xFu;
                for (int l = 0; v && l < 64; ++l)
                    v = mi.addr[0][l] == uint32_t(l * 4) && mi.addr[1][l] == uint32_t(l * 4 + 1) &&
                        (!arr || mi.addr[2][l] == uint32_t(l * 4 + 2)) && mi.addr[arr ? 3 : 2][l] == uint32_t(l & 7);
                good += v;
                const S::Module tx = tex3_module(S::Stage::kFragment, S::Op::kTex, t);
                good += !gcn_compile_pipe_shader(GcnGen::kVi, tx, pg, mt);
            }
            CHECK(good == 4);
        }
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(!gcn_compile_pipe_shader(GcnGen::kVi, tex3_module(S::Stage::kVertex, S::Op::kLodq, T::k2D), pg, mt) &&
              gcn_compile_pipe_shader(GcnGen::kVi, tex3_module(S::Stage::kVertex, S::Op::kTg4, T::kCubeArray), pg, mt));
        auto listing = [](S::Op op, T t) {
            GcnShaderProg pg;
            GcnPipeShader mt;
            const std::string a = gcn_compile_pipe_shader(GcnGen::kVi, tex3_module(S::Stage::kFragment, op, t), pg, mt)
                                      ? gfx8_disasm(pg.code.data(), pg.count) : std::string();
            if (std::getenv("GCN_LIST")) std::printf("--- op %u target %u\n%s", unsigned(op), unsigned(t), a.c_str());
            return a;
        };
        // TXD: reference, ddx.xy, ddy.xy, x, y, rounded layer
        std::string a = listing(S::Op::kTxd, T::kShadow2DArray);
        CHECK(addr_src(a, 5) != addr_src(a, 6) && addr_src(a, 7) == dst_of(a, "v_rndne_f32_e32", 0) && !addr_src(a, 0).empty() &&
              addr_src(a, 8).empty());
        // TG4 on the shadow cube array: the s1.y reference, then the face coordinates
        a = listing(S::Op::kTg4, T::kShadowCubeArray);
        CHECK(addr_src(a, 0) == "0x3ec00000" && addr_src(a, 1) == dst_of(a, "v_madak_f32", 0) &&
              addr_src(a, 3) == dst_of(a, "v_madmk_f32", 0));
        // LODQ on a 2D array: x, y and the layer as given
        a = listing(S::Op::kLodq, T::k2DArray);
        CHECK(!addr_src(a, 2).empty() && !has(a, "v_rndne_f32") && has(a, "dmask:0x3"));
    }

    // TXD on cubes run on the emulator: face coordinates and the direction derivatives projected onto the face
    // against central differences of GL's face coordinates in double precision (layers as face + 8 * layer)
    {
        using T = S::TexTarget;
        auto gl_face = [](const double* v, int& face, double& sc, double& tc, double& ma) {
            const double ax = std::fabs(v[0]), ay = std::fabs(v[1]), az = std::fabs(v[2]);
            if (ax >= ay && ax >= az) face = v[0] >= 0 ? 0 : 1;
            else if (ay >= az) face = v[1] >= 0 ? 2 : 3;
            else face = v[2] >= 0 ? 4 : 5;
            const double x = v[0], y = v[1], z = v[2];
            switch (face) {
                case 0: sc = -z, tc = -y, ma = x; break;
                case 1: sc = z, tc = -y, ma = x; break;
                case 2: sc = x, tc = z, ma = y; break;
                case 3: sc = x, tc = -z, ma = y; break;
                case 4: sc = x, tc = -y, ma = z; break;
                default: sc = -x, tc = -y, ma = z; break;
            }
        };
        // s, t of v on a given face (the face of the unperturbed direction)
        auto st_on = [](const double* v, int face, double& s_, double& t_) {
            double sc, tc, ma;
            const double x = v[0], y = v[1], z = v[2];
            switch (face) {
                case 0: sc = -z, tc = -y, ma = x; break;
                case 1: sc = z, tc = -y, ma = x; break;
                case 2: sc = x, tc = z, ma = y; break;
                case 3: sc = x, tc = -z, ma = y; break;
                case 4: sc = x, tc = -y, ma = z; break;
                default: sc = -x, tc = -y, ma = z; break;
            }
            s_ = (sc / std::fabs(ma) + 1.0) * 0.5, t_ = (tc / std::fabs(ma) + 1.0) * 0.5;
        };
        for (T t : {T::kCube, T::kCubeArray, T::kShadowCube}) {
            GcnShaderProg pg;
            GcnPipeShader mt;
            GcnCgOpts co;
            co.exp_f32 = true;
            if (!gcn_compile_pipe_shader(GcnGen::kVi, tex3_module(S::Stage::kFragment, S::Op::kTxd, t), pg, mt, co)) {
                CHECK(!"TXD cube compile");
                continue;
            }
            GcnEmu e;
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x4000, 0);
            e.s[0] = 0x200, e.s[2] = 0x100;
            std::mt19937 rng(77u + static_cast<uint32_t>(t));
            auto uni = [&](double a, double b) { return a + (b - a) * (rng() / 4294967296.0); };
            for (int l = 0; l < 64; ++l) {
                const int axis = static_cast<int>(rng() % 3);
                for (int c = 0; c < 3; ++c) {
                    const float v = static_cast<float>(c == axis ? (rng() & 1 ? 1.0 : -1.0) * uni(1.5, 2.0) : uni(-1.0, 1.0));
                    e.interp[0][c][l] = v;
                    e.interp[1][c][l] = static_cast<float>(uni(-0.05, 0.05));
                    e.interp[2][c][l] = static_cast<float>(uni(-0.05, 0.05));
                }
                e.interp[0][3][l] = static_cast<float>(uni(0.0, 5.0)); // layer, or the shadow reference
            }
            CHECK(e.run() && e.mimgs.size() == 1u);
            if (e.mimgs.size() != 1u) continue;
            const GcnEmu::Mimg& mi = e.mimgs[0];
            const int o = t == T::kShadowCube ? 1 : 0;
            int good = 0;
            double worst = 0;
            for (int l = 0; l < 64; ++l) {
                double dir[3], dx[3], dy[3];
                for (int c = 0; c < 3; ++c) dir[c] = e.interp[0][c][l], dx[c] = e.interp[1][c][l], dy[c] = e.interp[2][c][l];
                int face;
                double sc, tc, ma, s0, t0;
                gl_face(dir, face, sc, tc, ma);
                st_on(dir, face, s0, t0);
                double ref[4];
                const double h = 1e-4;
                for (int k = 0; k < 2; ++k) {
                    const double* dd = k ? dy : dx;
                    double p[3], q[3], sp, tp, sq, tq;
                    for (int c = 0; c < 3; ++c) p[c] = dir[c] + h * dd[c], q[c] = dir[c] - h * dd[c];
                    st_on(p, face, sp, tp), st_on(q, face, sq, tq);
                    ref[2 * k] = (sp - sq) / (2 * h), ref[2 * k + 1] = (tp - tq) / (2 * h);
                }
                const double layer = t == T::kCubeArray ? std::nearbyint(static_cast<double>(e.interp[0][3][l])) : 0.0;
                auto A = [&](int i) { return static_cast<double>(GcnEmu::f(mi.addr[o + i][l])); };
                double err = std::fabs(A(4) - 1.0 - s0) + std::fabs(A(5) - 1.0 - t0) + std::fabs(A(6) - (face + 8.0 * layer));
                for (int i = 0; i < 4; ++i) err += std::fabs(A(i) - ref[i]) / (1.0 + std::fabs(ref[i]));
                worst = err > worst ? err : worst;
                good += err < 1e-4 && (o == 0 || GcnEmu::f(mi.addr[0][l]) == e.interp[0][3][l]);
            }
            if (good != 64) std::printf("TXD cube target %u: %d/64 lanes, worst %g\n", unsigned(t), good, worst);
            CHECK(good == 64 && mi.op == (o ? 0x2Au : 0x22u) && mi.da);
        }
    }

    // 32 varyings (PARAM0..31, SPI_PS_INPUT_CNTL_0..31) as the caps report, a 33rd declines
    {
        abi::PipeCaps pc{};
        pipe_caps_hook(fb, pc);
        auto vs = [](uint32_t n) {
            S::Module m;
            m.stage = S::Stage::kVertex;
            const uint32_t in = m.input(S::Sem::kGeneric, 0), pos = m.output(S::Sem::kPosition, 0);
            m.emit(S::Op::kMov, S::odst(pos), S::isrc(in));
            for (uint32_t i = 0; i < n; ++i) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kGeneric, static_cast<uint8_t>(i))), S::isrc(in));
            return m;
        };
        auto fs = [](uint32_t n) {
            S::Module m;
            m.stage = S::Stage::kFragment;
            const uint32_t o = m.output(S::Sem::kColor, 0), r = m.temp();
            m.emit(S::Op::kMov, S::rdst(r), S::isrc(m.input(S::Sem::kGeneric, 0)));
            for (uint32_t i = 1; i < n; ++i) m.emit(S::Op::kAdd, S::rdst(r), S::rsrc(r), S::isrc(m.input(S::Sem::kGeneric, static_cast<uint8_t>(i))));
            m.emit(S::Op::kMov, S::odst(o), S::rsrc(r));
            return m;
        };
        GcnShaderProg pg;
        GcnPipeShader mt;
        const bool v32 = gcn_compile_pipe_shader(GcnGen::kVi, vs(32), pg, mt) && mt.num_params == 32u &&
                         has(gfx8_disasm(pg.code.data(), pg.count), "param31");
        const bool f32 = gcn_compile_pipe_shader(GcnGen::kVi, fs(32), pg, mt) && mt.num_params == 32u &&
                         has(gfx8_disasm(pg.code.data(), pg.count), "attr31.w");
        CHECK(pc.max_varyings == 32u && v32 && f32 && !gcn_compile_pipe_shader(GcnGen::kVi, vs(33), pg, mt) &&
              !gcn_compile_pipe_shader(GcnGen::kVi, fs(33), pg, mt));
    }

    // Texel offsets on the emulator against the same program without them: the _O forms take the packed 6-bit
    // offsets as their first address dword ahead of an unchanged address, TXF adds them to the integer coordinates;
    // cube maps, TXP and LOD queries take none (refused by validation and by the compiler)
    {
        using T = S::TexTarget;
        const T targets[] = {T::k1D, T::k2D, T::k3D, T::k1DArray, T::k2DArray, T::kShadow1D, T::kShadow2D,
                             T::kShadow2DArray, T::kShadow1DArray};
        const int8_t want[3] = {-8, 7, -3};
        auto build = [](S::Op op, T t, const int8_t* o) {
            const bool three = op == S::Op::kTxd || op == S::Op::kTg4 || op == S::Op::kLodq;
            S::Module m = three ? tex3_module(S::Stage::kFragment, op, t) : tex_module(S::Stage::kFragment, op, t);
            for (S::Inst& i : m.code)
                if (i.op == op)
                    for (uint8_t k = 0; k < 3; ++k) i.offset[k] = o ? o[k] : int8_t(0);
            return m;
        };
        auto run = [](const S::Module& m, GcnEmu& e) {
            GcnShaderProg pg;
            GcnPipeShader mt;
            GcnCgOpts co;
            co.exp_f32 = true;
            if (!gcn_compile_pipe_shader(GcnGen::kSi, m, pg, mt, co) || !gcn_compile_pipe_shader(GcnGen::kCik, m, pg, mt, co) ||
                !gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt, co))
                return false;
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x4000, 0);
            e.s[0] = 0x200, e.s[2] = 0x100;
            std::mt19937 rng(5u);
            for (int l = 0; l < 64; ++l)
                for (int a = 0; a < 3; ++a)
                    for (int c = 0; c < 4; ++c) e.interp[a][c][l] = static_cast<float>(static_cast<int>(rng() % 61) - 30) * 0.25f;
            return e.run() && e.mimgs.size() == 1u;
        };
        int good = 0, cases = 0;
        for (S::Op op : {S::Op::kTex, S::Op::kTxl, S::Op::kTxb, S::Op::kTxd, S::Op::kTxf, S::Op::kTg4})
            for (T t : targets) {
                const bool sh = t >= T::kShadow1D;
                if (op == S::Op::kTxf && sh) continue;
                if (op == S::Op::kTg4 && t != T::k2D && t != T::k2DArray && t != T::kShadow2D && t != T::kShadow2DArray)
                    continue;
                const uint8_t axes = S::offset_axes(t);
                int8_t o[3] = {};
                for (uint8_t k = 0; k < axes; ++k) o[k] = want[k];
                const S::Module m0 = build(op, t, nullptr), m1 = build(op, t, o);
                ++cases;
                GcnEmu e0, e1;
                if (!S::validate(m1, nullptr) || !run(m0, e0) || !run(m1, e1)) {
                    std::printf("FAIL offsets op %u target %u: compile or run\n", unsigned(op), unsigned(t));
                    continue;
                }
                const GcnEmu::Mimg &a0 = e0.mimgs[0], &a1 = e1.mimgs[0];
                const bool arr = t == T::k1DArray || t == T::k2DArray || t == T::kShadow2DArray || t == T::kShadow1DArray;
                const uint32_t dims = axes;
                // address dwords of the plain form
                uint32_t n = dims + arr + (sh ? 1u : 0u);
                if (op == S::Op::kTxl || op == S::Op::kTxb || op == S::Op::kTxf) ++n;
                if (op == S::Op::kTxd) n += 2u * dims;
                bool e = a0.da == a1.da && a0.dmask == a1.dmask;
                const uint32_t packed = (o[0] & 0x3Fu) | (o[1] & 0x3Fu) << 8 | (o[2] & 0x3Fu) << 16;
                if (op == S::Op::kTxf) {
                    e &= a1.op == a0.op;
                    for (int l = 0; l < 64; ++l)
                        for (uint32_t i = 0; i < n; ++i)
                            e &= a1.addr[i][l] == a0.addr[i][l] + static_cast<uint32_t>(i < dims ? o[i] : 0);
                } else {
                    e &= a1.op == a0.op + 0x10u;
                    for (int l = 0; l < 64; ++l) {
                        e &= a1.addr[0][l] == packed;
                        for (uint32_t i = 0; i < n; ++i) e &= a1.addr[i + 1][l] == a0.addr[i][l];
                    }
                }
                if (!e) std::printf("FAIL offsets op %u target %u: op %#x/%#x\n", unsigned(op), unsigned(t), a0.op, a1.op);
                good += e;
            }
        CHECK(cases == 45 && good == cases);
        // no offsets on cube maps, TXP and LOD queries, nor past a target's axes
        const int8_t one[3] = {1, 0, 0}, z1[3] = {0, 0, 1};
        GcnShaderProg pg;
        GcnPipeShader mt;
        int refused = 0;
        const S::Module bad[] = {build(S::Op::kTex, T::kCube, one), build(S::Op::kTxl, T::kCubeArray, one),
                                 build(S::Op::kTxd, T::kShadowCube, one), build(S::Op::kTxp, T::k2D, one),
                                 build(S::Op::kTg4, T::k2D, z1), build(S::Op::kLodq, T::k2D, one),
                                 build(S::Op::kTex, T::k2DArray, z1)};
        for (const S::Module& m : bad) {
            S::Module c = cgcheck::clone(m, ~0u);
            for (S::Inst& i : c.code)
                for (int8_t& x : i.offset) x = 0;
            refused += !S::validate(m, nullptr) && !gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt) &&
                       gcn_compile_pipe_shader(GcnGen::kVi, c, pg, mt);
        }
        CHECK(refused == 7);
    }

    // Integer gathers move the coordinates back by half a base level texel (ACO tg4_integer_workarounds), by
    // -0.5 for rectangles and unnormalized samplers; rectangles sample with UNRM
    {
        using T = S::TexTarget;
        // T#: WIDTH, HEIGHT, BASE_LEVEL; S# FORCE_UNNORMALIZED
        auto run = [](const S::Module& m, GcnEmu& e, uint32_t w, uint32_t h, uint32_t base, bool unrm, uint32_t w1 = 0) {
            GcnShaderProg pg;
            GcnPipeShader mt;
            GcnCgOpts co;
            co.exp_f32 = true;
            if (!gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt, co)) return false;
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x4000, 0);
            e.s[0] = 0x200, e.s[2] = 0x100;
            e.wr32(0x200 + 4, w1), e.wr32(0x200 + 8, (w - 1) | (h - 1) << 14), e.wr32(0x200 + 12, base << 12);
            e.wr32(0x200 + 32, unrm ? 1u << 15 : 0u);
            std::mt19937 rng(9u);
            for (int l = 0; l < 64; ++l)
                for (int c = 0; c < 4; ++c) e.interp[0][c][l] = static_cast<float>(static_cast<int>(rng() % 61) - 30) * 0.03f;
            return e.run() && e.mimgs.size() == 1u;
        };
        struct Case {
            T t;
            uint32_t w, h, base;
            bool unrm;
        };
        const Case cases[] = {{T::k2D, 37, 6, 1, false}, {T::k2D, 37, 6, 0, true}, {T::k2DArray, 5, 64, 0, false},
                              {T::kCube, 16, 16, 2, false}, {T::kCubeArray, 8, 8, 0, false}, {T::kRect, 9, 7, 0, false}};
        int good = 0;
        for (const Case& c : cases) {
            S::Module mf = tex3_module(S::Stage::kFragment, S::Op::kTg4, c.t), mi = tex3_module(S::Stage::kFragment, S::Op::kTg4, c.t);
            mi.samplers[0].ret = S::TexRet::kInt;
            GcnEmu ef, ei;
            if (!run(mf, ef, c.w, c.h, c.base, c.unrm) || !run(mi, ei, c.w, c.h, c.base, c.unrm)) {
                std::printf("FAIL integer gather target %u: compile or run\n", unsigned(c.t));
                continue;
            }
            const GcnEmu::Mimg &a = ef.mimgs[0], &b = ei.mimgs[0];
            const bool flat = c.unrm || c.t == T::kRect;
            const uint32_t sz[2] = {std::max(1u, c.w >> c.base), std::max(1u, c.h >> c.base)};
            bool e = a.op == b.op && a.op == 0x47u && a.da == b.da && b.unrm == (c.t == T::kRect) && a.unrm == b.unrm;
            for (int l = 0; l < 64; ++l) {
                for (int k = 0; k < 2; ++k) {
                    const float want = GcnEmu::f(a.addr[k][l]) + (flat ? -0.5f : -0.5f / static_cast<float>(sz[k]));
                    e &= std::fabs(GcnEmu::f(b.addr[k][l]) - want) <= 1e-6f * (1.0f + std::fabs(want));
                }
                if (c.t != T::k2D && c.t != T::kRect) e &= a.addr[2][l] == b.addr[2][l]; // layer or face
            }
            if (!e) std::printf("FAIL integer gather target %u\n", unsigned(c.t));
            good += e;
        }
        CHECK(good == 6);
        // 8_8_8_8 integer cube maps gather as USCALED / SSCALED, the floats converted back; others unchanged
        int scaled = 0;
        for (S::TexRet ret : {S::TexRet::kUint, S::TexRet::kInt})
            for (uint32_t df : {kGcnImgFmt8_8_8_8, kGcnImgFmt32}) {
                S::Module m = tex3_module(S::Stage::kFragment, S::Op::kTg4, T::kCube);
                m.samplers[0].ret = ret;
                const uint32_t nf = ret == S::TexRet::kUint ? kGcnImgNumUint : kGcnImgNumSint;
                GcnEmu e;
                if (!run(m, e, 16, 16, 0, false, df << 20 | nf << 26 | 0x1234u)) continue;
                const bool wa = df == kGcnImgFmt8_8_8_8;
                const uint32_t want1 = df << 20 | (wa ? (ret == S::TexRet::kUint ? 2u : 3u) : nf) << 26 | 0x1234u;
                bool ok1 = e.mimgs[0].t[1] == want1 && !e.exports.empty();
                for (int l = 0; ok1 && l < 64; ++l)
                    for (uint32_t c = 0; c < 4; ++c) {
                        const float v = GcnEmu::f(e.mimgs[0].addr[0][l]) + static_cast<float>(c);
                        const uint32_t r = !wa ? GcnEmu::u(v) : ret == S::TexRet::kUint ? static_cast<uint32_t>(std::max(v, 0.0f))
                                                                                   : static_cast<uint32_t>(static_cast<int32_t>(v));
                        ok1 &= e.exports[0].val[c][l] == r;
                    }
                scaled += ok1;
            }
        CHECK(scaled == 4);
        // rectangles sample, fetch, take gradients and sizes as 2D textures with unnormalized coordinates
        int rect = 0;
        for (T t : {T::kRect, T::kShadowRect})
            for (S::Op op : {S::Op::kTex, S::Op::kTxl, S::Op::kTxd, S::Op::kTxf, S::Op::kTxs}) {
                if (t == T::kShadowRect && (op == S::Op::kTxf || op == S::Op::kTxd)) continue;
                const bool three = op == S::Op::kTxd;
                const S::Module m = three ? tex3_module(S::Stage::kFragment, op, t) : tex_module(S::Stage::kFragment, op, t);
                GcnEmu e;
                GcnShaderProg pg;
                GcnPipeShader mt;
                if (op == S::Op::kTxs ? !gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt) : !run(m, e, 9, 7, 0, false)) {
                    std::printf("FAIL rect op %u target %u\n", unsigned(op), unsigned(t));
                    continue;
                }
                rect += op == S::Op::kTxs || e.mimgs[0].unrm; // image_load has UNRM set anyway
            }
        CHECK(rect == 8);
    }

    // Every gpu::pipe texture format samples, every colour one renders, but for the named exceptions (96-bit
    // texels; the shared exponent and block formats only sample; depth renders through the DB)
    {
        int bad = 0;
        for (uint32_t i = 1; i < static_cast<uint32_t>(P::PipeFmt::kCount); ++i) {
            const P::PipeFmt f = static_cast<P::PipeFmt>(i);
            if (!P::fmt_is_texture(f) || (f >= P::PipeFmt::kEtc2Rgb8Unorm && f <= P::PipeFmt::kEacRg11Snorm)) continue; // libGL decodes ETC2
            // screen formats of 24, 8 bpp and FFB displays: the DCE scans out 32 bpp only, so no window takes them
            if (f == P::PipeFmt::kB8G8R8Unorm || f == P::PipeFmt::kB2G3R3Unorm || f == P::PipeFmt::kX8B8G8R8Unorm) continue;
            const P::FmtInfo& fi = P::fmt_info(f);
            const bool rgb96 = fi.bytes == 12u, depth = fi.kind == P::kDepth;
            const bool tex_ok = map_tex_fmt(f).valid || rgb96 || f == P::PipeFmt::kZ32FloatS8X24Uint;
            const bool rt_ok = map_cb_fmt(f).valid || rgb96 || depth || fi.compressed || f == P::PipeFmt::kR9G9B9E5Float;
            if (!tex_ok || !rt_ok) {
                std::printf("FAIL format %u: texture %d render %d\n", i, map_tex_fmt(f).valid, map_cb_fmt(f).valid);
                ++bad;
            }
        }
        CHECK(bad == 0);
    }

    // Every vertex format but sRGB fetches with a buffer DATA_FORMAT / NUM_FORMAT pair (ac_get_vtx_format_info)
    {
        int bad = 0;
        for (uint32_t i = 1; i < static_cast<uint32_t>(P::PipeFmt::kCount); ++i) {
            const P::PipeFmt f = static_cast<P::PipeFmt>(i);
            if (!P::fmt_is_vertex(f)) continue;
            if (map_vtx_fmt(f).valid == P::fmt_info(f).srgb) std::printf("FAIL vertex format %u\n", i), ++bad;
        }
        CHECK(bad == 0 && !map_vtx_fmt(P::PipeFmt::kBc1Unorm).valid && !map_vtx_fmt(P::PipeFmt::kZ16Unorm).valid);
        // packed words as radeonsi: 2_10_10_10 UNORM, 10_11_11 FLOAT with W 1 (not 8_8_8_8 by their byte size)
        const VtxFmtDesc p10 = map_vtx_fmt(P::PipeFmt::kR10G10B10A2Unorm), p11 = map_vtx_fmt(P::PipeFmt::kR11G11B10Float);
        CHECK(p10.data_fmt == 9u && p10.num_fmt == kGcnBufNumUnorm && p10.swz[3] == 7u && p11.data_fmt == 6u &&
              p11.num_fmt == kGcnBufNumFloat && p11.swz[2] == 6u && p11.swz[3] == 1u);
        struct V {
            P::PipeFmt f;
            uint32_t data, num;
            uint8_t swz[4];
        };
        const V vs[] = {
            {P::PipeFmt::kR8Unorm, kGcnBufFmt8, kGcnBufNumUnorm, {4, 0, 0, 1}},
            {P::PipeFmt::kR8G8Snorm, kGcnBufFmt8_8, kGcnBufNumSnorm, {4, 5, 0, 1}},
            {P::PipeFmt::kR8G8Uint, kGcnBufFmt8_8, kGcnBufNumUint, {4, 5, 0, 1}},
            {P::PipeFmt::kR8Sint, kGcnBufFmt8, kGcnBufNumSint, {4, 0, 0, 1}},
            {P::PipeFmt::kR16Unorm, kGcnBufFmt16, kGcnBufNumUnorm, {4, 0, 0, 1}},
            {P::PipeFmt::kR16Snorm, kGcnBufFmt16, kGcnBufNumSnorm, {4, 0, 0, 1}},
            {P::PipeFmt::kR16Uint, kGcnBufFmt16, kGcnBufNumUint, {4, 0, 0, 1}},
            {P::PipeFmt::kR16G16Uint, kGcnBufFmt16_16, kGcnBufNumUint, {4, 5, 0, 1}},
            {P::PipeFmt::kR16G16B16A16Uint, kGcnBufFmt16_16_16_16, kGcnBufNumUint, {4, 5, 6, 7}},
            {P::PipeFmt::kR16G16B16A16Sint, kGcnBufFmt16_16_16_16, kGcnBufNumSint, {4, 5, 6, 7}},
            {P::PipeFmt::kR16G16Sscaled, kGcnBufFmt16_16, kGcnBufNumSscaled, {4, 5, 0, 1}},
            {P::PipeFmt::kR8G8B8A8Uscaled, kGcnBufFmt8_8_8_8, kGcnBufNumUscaled, {4, 5, 6, 7}},
            {P::PipeFmt::kB8G8R8A8Unorm, kGcnBufFmt8_8_8_8, kGcnBufNumUnorm, {6, 5, 4, 7}},
            {P::PipeFmt::kR32G32B32Sint, kGcnBufFmt32_32_32, kGcnBufNumSint, {4, 5, 6, 1}},
            {P::PipeFmt::kR16Float, kGcnBufFmt16, kGcnBufNumFloat, {4, 0, 0, 1}},
        };
        for (const V& v : vs) {
            const VtxFmtDesc m = map_vtx_fmt(v.f);
            CHECK(m.valid && m.data_fmt == v.data && m.num_fmt == v.num && !std::memcmp(m.swz, v.swz, 4));
        }
    }
    // Two-sided colours select the back colour (the parameter after the colour) where FRONT_FACE is not positive (the
    // hardware's -1.0 on back faces with FRONT_FACE_ALL_BITS 0); the clamp takes the outputs of its targets to [0, 1],
    // NaN to 0
    {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t ci = fm.input(S::Sem::kColor, 0), gi = fm.input(S::Sem::kGeneric, 0);
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 0)), S::isrc(ci));
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 1)), S::isrc(gi));
        GcnCgOpts o;
        o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr | kGcnSpi32Abgr << 4, o.raster = kGcnFsTwoSide, o.clamp_mask = 2u;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) && mt.num_params == 3u && mt.uses_front_face &&
              mt.varyings[0].sem == S::Sem::kColor && mt.varyings[1].sem == S::Sem::kBackColor &&
              mt.varyings[2].sem == S::Sem::kGeneric);
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        const float gv[4] = {-2.0f, 0.5f, 3.0f, std::nanf("")}, want[4] = {0.0f, 0.5f, 1.0f, 0.0f};
        for (int l = 0; l < 64; ++l) {
            e.V(2, l) = l & 1 ? (l & 2 ? 0u : 0xBF800000u) : 0x3F800000u; // FRONT_FACE: odd lanes back-facing
            for (int c = 0; c < 4; ++c)
                e.interp[0][c][l] = float(l + c), e.interp[1][c][l] = -float(l + c), e.interp[2][c][l] = gv[(l + c) & 3];
        }
        bool v = e.run() && e.exports.size() == 2u;
        int good = 0;
        for (int l = 0; v && l < 64; ++l)
            for (int c = 0; c < 4; ++c) {
                const float col = GcnEmu::f(e.exports[0].val[c][l]), cl = GcnEmu::f(e.exports[1].val[c][l]);
                good += col == (l & 1 ? -float(l + c) : float(l + c)) && cl == want[(l + c) & 3];
            }
        if (good != 256) std::printf("two-side / clamp: %d of 256 (%s)\n", good, e.err.c_str());
        CHECK(good == 256);
        // gl_FrontFacing: ~0 where FRONT_FACE is positive
        S::Module ffm;
        ffm.stage = S::Stage::kFragment;
        const uint32_t fi = ffm.input(S::Sem::kFrontFace);
        ffm.emit(S::Op::kMov, S::odst(ffm.output(S::Sem::kColor, 0)), S::isrc(fi));
        GcnCgOpts fo;
        fo.exp_f32 = true, fo.col_fmt = kGcnSpi32Abgr;
        GcnShaderProg fpg;
        GcnPipeShader fmt;
        v = gcn_compile_pipe_shader(GcnGen::kVi, ffm, fpg, fmt, fo) && fmt.ps_input_ena == (1u << 12 | 1u << 1);
        GcnEmu fe;
        fe.code.assign(fpg.code.data(), fpg.code.data() + fpg.count);
        fe.mem.assign(0x1000, 0);
        for (int l = 0; l < 64; ++l) fe.V(2, l) = l & 1 ? (l & 2 ? 0u : 0xBF800000u) : 0x3F800000u;
        v = v && fe.run() && fe.exports.size() == 1u;
        for (int l = 0; v && l < 64; ++l) v = fe.exports[0].val[0][l] == (l & 1 ? 0u : ~0u);
        CHECK(v);
    }

    // Storage buffers of graphics stages: V# b of the table at the address in the texture table (s[0:1] in the FS) at
    // kGcnGfxSbufPtrDw; slots from kGcnGfxSbufs on do not compile
    {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t t = fm.temp();
        fm.emit(S::Op::kLdG, S::rdst(t), S::msrc(fm.imm_u(8, 0, 0, 0))).unit = kGcnGfxSbufs - 1u;
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 0)), S::rsrc(t));
        GcnCgOpts o;
        o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) && mt.sbuf_mask == 1u << (kGcnGfxSbufs - 1u));
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        e.wr32(0x200u + kGcnGfxSbufPtrDw * 4u, 0xC00u);
        const uint32_t vd = 0xC00u + (kGcnGfxSbufs - 1u) * 16u;
        e.wr32(vd, 0x800u), e.wr32(vd + 4u, 0u), e.wr32(vd + 8u, 64u);
        e.wr32(vd + 12u, 4u | 5u << 3 | 6u << 6 | 7u << 9 | kGcnBufNumFloat << 12 | kGcnBufFmt32 << 15);
        for (uint32_t i = 0; i < 16u; ++i) e.wr32(0x800u + i * 4u, 0x1000u + i);
        e.s[0] = 0x200, e.s[1] = 0, e.s[2] = 0x100, e.s[3] = 0;
        bool v = e.run() && e.exports.size() == 1u;
        for (int c = 0; v && c < 4; ++c) v = e.exports[0].val[c][5] == 0x1002u + uint32_t(c);
        if (!v) std::printf("gfx storage buffer load: %s\n", e.err.c_str());
        CHECK(v);
        fm.code[0].unit = kGcnGfxSbufs;
        CHECK(!gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o));
        CHECK(!mt.writes_mem && !mt.early_depth);
    }
    // Fragment shader stores and atomics: only the live pixels, not the helper lanes s_wqm adds; the result of the
    // atomic reaches the live lanes, the export keeps its EXEC
    {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        fm.early_depth = true;
        const uint32_t t = fm.temp();
        S::Inst& at = fm.emit(S::Op::kAtomG, S::rdst(t, 1), S::msrc(fm.imm_u(0, 0, 0, 0)), S::msrc(fm.imm_u(1, 0, 0, 0)));
        at.unit = 2, at.atom = S::AtomOp::kAdd;
        fm.emit(S::Op::kStG, S::Dst{}, S::msrc(fm.imm_u(8, 0, 0, 0)), S::rsrc(t, S::swz(0, 0, 0, 0))).unit = 2;
        fm.emit(S::Op::kMemBar);
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 0)), S::rsrc(t, S::swz(0, 0, 0, 0)));
        GcnCgOpts o;
        o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) && mt.writes_mem && mt.early_depth && mt.sbuf_mask == 4u);
        GcnShaderProg p2;
        GcnPipeShader m2;
        CHECK(gcn_compile_pipe_shader(GcnGen::kCik, fm, p2, m2, o) && gcn_compile_pipe_shader(GcnGen::kSi, fm, p2, m2, o));
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        constexpr uint64_t kLive = 0x00F0F1F2F4F8F9FAull;
        e.exec = kLive;
        e.wr32(0x200u + kGcnGfxSbufPtrDw * 4u, 0xC00u);
        const uint32_t vd = 0xC00u + 2u * 16u;
        e.wr32(vd, 0x800u), e.wr32(vd + 4u, 0u), e.wr32(vd + 8u, 64u);
        e.wr32(vd + 12u, 4u | 5u << 3 | 6u << 6 | 7u << 9 | kGcnBufNumFloat << 12 | kGcnBufFmt32 << 15);
        e.s[0] = 0x200, e.s[1] = 0, e.s[2] = 0x100, e.s[3] = 0;
        const uint32_t n = static_cast<uint32_t>(__builtin_popcountll(kLive));
        bool v = e.run() && e.exports.size() == 1u && e.exports[0].exec == kLive && e.rd32(0x800u) == n &&
                 e.rd32(0x808u) < n;
        uint64_t seen = 0; // every live lane got one of the old values 0 .. n - 1
        for (int l = 0; v && l < 64; ++l)
            if (kLive >> l & 1u) seen |= 1ull << e.exports[0].val[0][l];
        v = v && seen == (1ull << n) - 1u;
        if (!v) std::printf("fs storage atomics: %u %u %s\n", e.rd32(0x800u), e.rd32(0x808u), e.err.c_str());
        CHECK(v);
    }
    // Fragment shader image atomics: the image table at the address in the texture table, live pixels only
    {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        S::Image im;
        im.unit = 1, im.target = S::TexTarget::kBuffer, im.ret = S::TexRet::kUint, im.writes = true;
        fm.images.push(im);
        const uint32_t t = fm.temp();
        S::Inst& at = fm.emit(S::Op::kAtomImg, S::rdst(t, 1), S::msrc(fm.imm_u(3, 0, 0, 0)), S::msrc(fm.imm_u(1, 0, 0, 0)));
        at.unit = 1, at.target = S::TexTarget::kBuffer, at.atom = S::AtomOp::kAdd;
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 0)), S::rsrc(t, S::swz(0, 0, 0, 0)));
        GcnCgOpts o;
        o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) && mt.writes_mem && mt.img_count == 1u && mt.img_units[0] == 1u);
        GcnShaderProg p2;
        GcnPipeShader m2;
        CHECK(gcn_compile_pipe_shader(GcnGen::kCik, fm, p2, m2, o) && gcn_compile_pipe_shader(GcnGen::kSi, fm, p2, m2, o));
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        constexpr uint64_t kLive = 0x0F0F00F0F0F00003ull;
        e.exec = kLive;
        e.wr32(0x200u + kGcnGfxImgPtrDw * 4u, 0xC00u), e.wr32(0x204u + kGcnGfxImgPtrDw * 4u, 0u);
        GcnImgEntry ie{};
        ie.desc[0] = 0xE00u, ie.desc[2] = 64u * 4u;
        ie.desc[3] = 4u | 5u << 3 | 6u << 6 | 7u << 9 | kGcnBufNumUint << 12 | kGcnBufFmt32 << 15;
        ie.w = 64u, ie.h = ie.d = 1u, ie.shift = 2u, ie.atomics = 1u;
        const auto* iw = reinterpret_cast<const uint32_t*>(&ie);
        for (uint32_t i = 0; i < kGcnImgEntryBytes / 4u; ++i) e.wr32(0xC00u + i * 4u, iw[i]);
        e.s[0] = 0x200, e.s[1] = 0, e.s[2] = 0x100, e.s[3] = 0;
        const uint32_t n = static_cast<uint32_t>(__builtin_popcountll(kLive));
        bool v = e.run() && e.exports.size() == 1u && e.exports[0].exec == kLive && e.rd32(0xE0Cu) == n;
        uint64_t seen = 0;
        for (int l = 0; v && l < 64; ++l)
            if (kLive >> l & 1u) seen |= 1ull << e.exports[0].val[0][l];
        v = v && seen == (1ull << n) - 1u;
        if (!v) std::printf("fs image atomics: %u %s\n", e.rd32(0xE0Cu), e.err.c_str());
        CHECK(v);
    }

    // Tile modes as amdgpu programs them: the chip's table (1D depth at 5 with DEPTH micro tiling, LINEAR_ALIGNED 8,
    // 2D colour 14 ...), TILE_SPLIT of the row-size entries from ROW_SIZE, LINEAR_GENERAL at the driver's 9
    {
        GcnDev t{};
        t.gen = GcnGen::kCik, t.device_id = 0x9830u, t.gb_addr_config = 0x02010001u; // Kabini, 1 KiB rows
        CHECK(gcn_tile_mode(&t, kGcnDbTileModeIndex) == 0x00800008u && gcn_tile_mode(&t, 8u) == 0x4u &&
              gcn_tile_mode(&t, 9u) == 0u && gcn_tile_mode(&t, 14u) == 0x02400010u && gcn_db_depth_info(&t) == 0x20u &&
              gcn_tile_mode(&t, 4u) == (0x00800010u | 4u << 11) && gcn_macrotile_mode(&t, 0u) == 0xA8u);
        t.gb_addr_config = 0x22010001u; // 4 KiB rows
        CHECK(gcn_tile_mode(&t, 4u) == (0x00800010u | 6u << 11) && gcn_pipe_config(&t) == 0u);
        t.device_id = 0x6649u; // Bonaire: P4_16x16
        CHECK(gcn_tile_mode(&t, 5u) == 0x00800148u && gcn_tile_mode(&t, 8u) == 0x144u && gcn_tile_mode(&t, 9u) == 0x140u &&
              gcn_db_depth_info(&t) == 0x520u && gcn_macrotile_mode(&t, 0u) == 0xE8u);
        t.device_id = 0x67B0u; // Hawaii: P16_32x32_16x16
        CHECK(gcn_pipe_config(&t) == 17u && gcn_tile_mode(&t, 14u) == 0x02400450u);
        t.gen = GcnGen::kVi, t.device_id = 0x67DFu; // Polaris 10 as Tonga: P8_32x32_16x16
        CHECK(gcn_pipe_config(&t) == 12u && gcn_tile_mode(&t, 8u) == 0x304u && gcn_macrotile_mode(&t, 8u) == 0xECu);
        t.device_id = 0x67EFu; // Polaris 11
        CHECK(gcn_pipe_config(&t) == 5u);
        t.device_id = 0x9874u; // Carrizo: amdgpu leaves 7, 12, 17 and 23 alone
        CHECK(!gcn_tile_programmed(&t, 7u) && !gcn_tile_programmed(&t, 23u) && gcn_tile_programmed(&t, 9u) &&
              gcn_tile_programmed(&t, 14u));
        t.gen = GcnGen::kSi;
        CHECK(gcn_db_depth_info(&t) == 0u);
    }
    // 2D macro tiled layouts of multisampled surfaces, as addrlib computes them (tmp/gcn-tiling/compare.cc sweeps
    // every chip, row size, format and sample count)
    {
        GcnDev t{};
        GcnMacroLayout c, z, sl;
        t.gen = GcnGen::kCik, t.device_id = 0x9830u, t.gb_addr_config = 0x02010001u; // Kabini
        CHECK(gcn_macro_layout(&t, GcnSurfKind::kColor, 4u, 4u, 300u, 200u, c) && c.tile_index == 14u &&
              c.macro_index == 3u && c.pitch == 320u && c.height == 224u && c.slice_bytes == 1146880u &&
              c.base_align == 8192u && c.tile_split == 512u);
        CHECK(gcn_macro_layout(&t, GcnSurfKind::kDepth, 4u, 8u, 300u, 200u, z) && z.tile_index == 2u &&
              z.macro_index == 2u && z.pitch == 320u && z.height == 256u && z.slice_bytes == 2621440u);
        CHECK(gcn_macro_layout(&t, GcnSurfKind::kStencil, 1u, 8u, 300u, 200u, sl, &z) && sl.tile_index == 2u &&
              sl.macro_index == 2u && sl.tile_split == 256u);
        CHECK(gcn_db_depth_info_2d(&t, z) == (4u << 4 | 0x94u << 13) && !(z.pitch % sl.pitch_align));
        t.device_id = 0x67B0u, t.gb_addr_config = 0x22011003u; // Hawaii, 4 KiB rows
        CHECK(gcn_macro_layout(&t, GcnSurfKind::kColor, 4u, 4u, 300u, 200u, c) && c.pitch == 384u && c.height == 256u &&
              c.base_align == 131072u && c.banks == 16u);
        t.gen = GcnGen::kVi, t.device_id = 0x67DFu, t.gb_addr_config = 0x02011003u; // Polaris 10, 1 KiB rows
        CHECK(gcn_macro_layout(&t, GcnSurfKind::kColor, 16u, 8u, 300u, 200u, c) && c.macro_index == 4u &&
              c.slice_bytes == 12582912u && c.base_align == 262144u);
        CHECK(gcn_macro_layout(&t, GcnSurfKind::kDepth, 2u, 2u, 300u, 200u, z) && z.pitch == 512u && z.bank_h == 4u);
        t.gen = GcnGen::kSi;
        CHECK(!gcn_macro_layout(&t, GcnSurfKind::kColor, 4u, 4u, 300u, 200u, c));
    }
    // Multisampling (CIK / VI): caps, 2D macro tiled textures and targets, MSAA registers, resolves and copies
    {
        abi::PipeCaps caps{};
        pipe_caps_hook(fb, caps);
        CHECK(caps.sample_counts == 0xFu && (caps.features & abi::kPipeFeatTexMs));
        auto mssurf = [&](P::PipeFmt f, uint32_t w, uint32_t h, uint64_t vram, uint32_t n, GcnMsLayout& l) {
            P::Surface m;
            m.fmt = f, m.width = m.tex_width = w, m.height = m.tex_height = h, m.samples = n;
            CHECK(gcn_ms_layout(d, f, n, w, h, 1u, l));
            m.mem = {vram, l.bytes};
            return m;
        };
        P::Texture mt;
        mt.fmt = P::PipeFmt::kR8G8B8A8Unorm, mt.width = 64, mt.height = 32, mt.samples = 4;
        GcnMsLayout ml, zl;
        const P::Surface ms = mssurf(mt.fmt, 64, 32, 0x400100, 4, ml);
        CHECK(pipe_tex_size_hook(fb, mt) == ml.bytes && ml.c.tile_index == 14u && ml.bytes >= ml.c.slice_bytes + ml.align - 256u);
        const uint64_t mbase = ms_base(d, 0x400100, ml);
        CHECK(!(mbase & (ml.align - 1u)) && mbase >= d->vram_mc_base + 0x400100);
        const P::Surface one = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x600000, 4);
        P::Blit b;
        b.dst[2] = b.src[2] = 64, b.dst[3] = b.src[3] = 32, b.clip = {0, 0, 64, 32};
        // resolve: the average of the 4 samples through the 2D_MSAA T# (LAST_LEVEL log2 samples, the 2D tile index)
        reset();
        bool mok = pipe_blit_region_hook(fb, one, ms, b);
        std::vector<DrawRec> mr = parse();
        CHECK(mok && mr.size() == 1u && d->meta_sh[kMetaResolve4]);
        if (mr.size() == 1u) {
            const uint64_t t = ud64(mr[0], kShSpiUserDataPs0);
            CHECK(uint64_t{rdu(t)} << 8 == mbase && rdu(t + 12) >> 28 == kGcnImgType2DMsaa &&
                  ((rdu(t + 12) >> 20) & 0x1Fu) == 14u && ((rdu(t + 12) >> 16) & 0xFu) == 2u &&
                  ((rdu(t + 16) >> 13) & 0x3FFFu) == ml.c.pitch - 1u);
            CHECK(!mr[0].reg.count(kCtxPaScAaConfig) && d->msaa.locs_n == 1u);
        }
        // one sample to all: the 4x target in 2D tiles, the rasterizer at the pixel centres
        reset();
        mok = pipe_blit_region_hook(fb, ms, one, b);
        mr = parse();
        CHECK(mok && mr.size() == 1u);
        if (mr.size() == 1u) {
            const uint32_t pt = ml.c.pitch / 8u - 1u;
            CHECK(mr[0].reg.at(kCtxCbColor0Base) == static_cast<uint32_t>(mbase >> 8) &&
                  mr[0].reg.at(kCtxCbColor0Base + 4u) == (pt | pt << 20) &&
                  mr[0].reg.at(kCtxCbColor0Base + 0x14u) == (14u | 14u << 5 | 2u << 12 | 2u << 15) &&
                  mr[0].reg.at(kCtxCbColor0Base + 0x24u) == static_cast<uint32_t>(mbase >> 8));
            CHECK(!mr[0].reg.count(kCtxPaScAaConfig) && mr[0].reg.at(kCtxDbEqaa) == (2u | 2u << 8 | 2u << 12 | 0x130000u) &&
                  mr[0].reg.at(0x28BF8u) == 0x622AE6AEu && mr[0].reg.at(0x28C28u) == 0x622AE6AEu &&
                  !(mr[0].reg.at(kCtxPaScModeCntl0) & 1u));
        }
        // layer 1 of a 2-layer target: the first slice's base and SLICE_START 1 (2D tiles rotate banks by slice)
        {
            GcnMsLayout al;
            CHECK(gcn_ms_layout(d, mt.fmt, 4u, 64u, 32u, 2u, al));
            P::Surface ma = ms;
            ma.depth = 2, ma.layer = 1, ma.mem = {0x400100, al.bytes};
            reset();
            mok = pipe_blit_region_hook(fb, ma, one, b);
            mr = parse();
            CHECK(mok && mr.size() == 1u);
            if (mr.size() == 1u)
                CHECK(mr[0].reg.at(kCtxCbColor0Base) == static_cast<uint32_t>(ms_base(d, 0x400100, al) >> 8) &&
                      mr[0].reg.at(kCtxCbColor0View) == (1u | 1u << 13));
        }
        // equal sample counts: one pass per sample through PA_SC_AA_MASK, multisampled rasterization
        reset();
        mok = pipe_blit_region_hook(fb, ms, ms, b);
        mr = parse();
        CHECK(mok && mr.size() == 4u);
        if (mr.size() == 4u)
            CHECK(mr[0].reg.at(kCtxPaScAaConfig) == (2u | 6u << 13 | 2u << 20) && (mr[0].reg.at(kCtxPaScModeCntl0) & 1u) &&
                  mr[0].reg.at(kCtxPaScAaMaskX0Y0X1Y0) == 0x11111111u && mr[2].reg.at(kCtxPaScAaMaskX0Y1X1Y1) == 0x44444444u);
        // glsuite multisample_feedback: clears of multisampled RGBA8 targets draw into their 2D layout (linear CP DMA
        // rows from the BO start left the samples covered)
        {
            P::State mc;
            mc.color[0] = ms, mc.ncolor = 1;
            P::Clear cc;
            cc.mask = abi::kPipeClearColor;
            reset();
            mok = pipe_clear_hook(fb, mc, cc);
            mr = parse();
            CHECK(mok && g_dma.empty() && mr.size() == 1u && mr[0].reg.count(kCtxCbColor0Base) &&
                  mr[0].reg.at(kCtxCbColor0Base) == static_cast<uint32_t>(mbase >> 8));
        }
        // sample shading: per-sample inputs or min_shading run every sample (PS_ITER_SAMPLES, PS_ITER_SAMPLE, POS at
        // the sample); the sample mask exports through MRTZ (32_ABGR, MASK_EXPORT_ENABLE)
        {
            CHECK(caps.features2 & abi::kPipeFeat2SampleShading);
            S::Module vm;
            vm.stage = S::Stage::kVertex;
            const uint32_t vp = vm.input(S::Sem::kGeneric, 0);
            vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vp));
            vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(vp));
            auto fs_mod = [](int kind) {
                S::Module m;
                m.stage = S::Stage::kFragment;
                const uint32_t g = m.input(S::Sem::kGeneric, 0), c = m.output(S::Sem::kColor, 0);
                m.emit(S::Op::kMov, S::odst(c), S::isrc(g));
                if (kind == 1) m.emit(S::Op::kMov, S::odst(c, 1), S::isrc(m.input(S::Sem::kSampleId)));
                if (kind == 2) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kSampleMask), 1), S::msrc(m.imm_u(1, 0, 0, 0)));
                return m;
            };
            auto* svs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
            GcnPipeShader* sfs[3];
            for (int k = 0; k < 3; ++k) sfs[k] = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fs_mod(k)));
            CHECK(svs && sfs[0] && sfs[1] && sfs[2] && sfs[1]->per_sample && sfs[2]->writes_mask);
            if (svs && sfs[0] && sfs[1] && sfs[2]) {
                P::State ss;
                ss.vs = reinterpret_cast<P::Shader*>(svs);
                ss.color[0] = ms, ss.ncolor = 1;
                ss.vb[0].mem = {0x20000, 4096}, ss.vb[0].stride = 16;
                ss.attrib[0] = {0u, 0u, P::PipeFmt::kR32G32B32A32Float, 0u}, ss.nattrib = 1;
                ss.rs.flags |= abi::kPipeRsMultisample;
                P::Draw sd;
                sd.count = 3, sd.prim = abi::PipePrim::kTriangles;
                auto draw = [&](int k, float minsh) {
                    ss.fs = reinterpret_cast<P::Shader*>(sfs[k]), ss.ms.min_shading = minsh;
                    reset();
                    const bool good = pipe_draw_supported_hook(fb, ss, sd) && pipe_draw_hook(fb, ss, sd);
                    std::vector<DrawRec> v = parse();
                    CHECK(good && v.size() == 1u);
                    return v.size() == 1u ? v[0] : DrawRec{};
                };
                auto reg = [](const DrawRec& x, uint32_t a) { return x.reg.count(a) ? x.reg.at(a) : 0xDEADBEEFu; };
                DrawRec x = draw(1, 0.0f);
                CHECK(P::target_samples(ss) >= 4u && d->msaa.ro2 == 1u << 8); // DECOMPRESS_Z_ON_FLUSH at 4x and 8x
                CHECK((reg(x, kCtxDbEqaa) >> 4 & 7u) == 2u && reg(x, kCtxPaScModeCntl1) == gcn_sc_mode_cntl1(gcn_tile_pipes(d), false, true) &&
                      reg(x, kCtxSpiBarycCntl) == 2u << 16 && (reg(x, kCtxSpiPsInputEna) & (1u << 13 | 1u)) == (1u << 13 | 1u));
                x = draw(0, 0.0f);
                CHECK((reg(x, kCtxDbEqaa) >> 4 & 7u) == 0u && reg(x, kCtxPaScModeCntl1) == gcn_sc_mode_cntl1(gcn_tile_pipes(d), false, false) &&
                      reg(x, kCtxSpiBarycCntl) == 0u && reg(x, kCtxSpiPsInputEna) == 2u);
                x = draw(0, 0.5f); // 2 of 4 samples: every sample, the inputs at their sample
                CHECK((reg(x, kCtxDbEqaa) >> 4 & 7u) == 2u && reg(x, kCtxPaScModeCntl1) == gcn_sc_mode_cntl1(gcn_tile_pipes(d), false, true) &&
                      reg(x, kCtxSpiPsInputEna) == 1u);
                x = draw(0, 0.25f); // one invocation a pixel
                CHECK((reg(x, kCtxDbEqaa) >> 4 & 7u) == 0u && reg(x, kCtxSpiPsInputEna) == 2u);
                x = draw(2, 0.0f);
                CHECK((reg(x, kCtxDbShaderControl) & (1u << 8 | 3u << 4)) == (1u << 8 | 1u << 4) && reg(x, kCtxSpiShaderZFormat) == kGcnSpiUint16Abgr);
                // alpha to coverage beside an exported sample mask: DB_ALPHA_TO_MASK ANDs both (CIK register reference)
                const uint8_t cm0 = ss.blend[0].color_mask;
                ss.blend[0].color_mask = 0xF;
                ss.ms.alpha_to_coverage = true;
                reset();
                CHECK(pipe_draw_supported_hook(fb, ss, sd));
                x = draw(2, 0.0f);
                CHECK((reg(x, 0x28B70u) & 1u) && (reg(x, kCtxDbShaderControl) & (1u << 8 | 1u << 10)) == 1u << 8);
                ss.ms.alpha_to_coverage = false, ss.blend[0].color_mask = cm0;
                x = draw(0, 0.0f);
                CHECK(reg(x, 0x28B70u) == 0u);
                // alpha to coverage with one sample (Vulkan): DB_ALPHA_TO_MASK as radeonsi
                ss.color[0] = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x900000, 4), ss.blend[0].color_mask = 0xF;
                ss.ms.alpha_to_coverage = true;
                x = draw(0, 0.0f);
                CHECK(reg(x, 0x28B70u) == (1u | 3u << 8 | 1u << 10 | 2u << 14 | 1u << 16));
                ss.ms.alpha_to_coverage = false;
                x = draw(0, 0.0f);
                CHECK(reg(x, 0x28B70u) == 0u);
                // no target: the window covers the hardware maximum, the scissor cuts it; 4 empty samples
                ss.ncolor = 0, ss.empty_samples = 4;
                x = draw(0, 0.0f);
                CHECK(reg(x, kCtxPaScWindowScissorBr) == (16384u | 16384u << 16) && (reg(x, kCtxPaScAaConfig) & 7u) == 2u);
                ss.scissor_en = true, ss.scissor = {4, 2, 30, 20};
                x = draw(0, 0.0f);
                CHECK(reg(x, kCtxPaScWindowScissorTl) == (4u | 2u << 16 | 1u << 31) && reg(x, kCtxPaScWindowScissorBr) == (34u | 22u << 16));
                ss.scissor_en = false, ss.empty_samples = 1, ss.color[0] = ms, ss.ncolor = 1;
                for (int k = 0; k < 3; ++k) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(sfs[k]));
                pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(svs));
            }
        }
        // depth and stencil: 4x Z24S8 resolved into the 1D DB layout (sample 0), then copied into every sample
        const P::Surface mz = mssurf(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 0x800100, 4, zl);
        const P::Surface oz = zsurf(P::PipeFmt::kZ24UnormS8Uint, 64, 32, 0xA00000, 4);
        b.mask = abi::kPipeBlitDepth | abi::kPipeBlitStencil;
        reset();
        mok = pipe_blit_region_hook(fb, oz, mz, b);
        mr = parse();
        CHECK(mok && mr.size() == 10u && zl.stencil && zl.c.tile_index == 1u);
        if (mr.size() == 10u) {
            const uint64_t zb = ms_base(d, 0x800100, zl), t0 = ud64(mr[0], kShSpiUserDataPs0), t2 = ud64(mr[2], kShSpiUserDataPs0);
            CHECK(uint64_t{rdu(t0)} << 8 == zb && ((rdu(t0 + 12) >> 20) & 0x1Fu) == zl.c.tile_index &&
                  uint64_t{rdu(t2)} << 8 == zb + zl.s_off && ((rdu(t2 + 12) >> 20) & 0x1Fu) == zl.s.tile_index &&
                  ((rdu(t2 + 4) >> 20) & 0x3Fu) == map_tex_fmt(P::PipeFmt::kR8Uint).data_fmt);
        }
        reset();
        mok = pipe_blit_region_hook(fb, mz, oz, b);
        mr = parse();
        CHECK(mok && mr.size() == 10u);
        if (mr.size() == 10u) {
            const uint64_t zb = ms_base(d, 0x800100, zl);
            CHECK(mr[0].reg.at(0x2803Cu) == gcn_db_depth_info_2d(d, zl.c) &&
                  mr[0].reg.at(kCtxDbZInfo) == (kGcnDepthFmt24 | 2u << 2 | (gcn_tile_mode(d, zl.c.tile_index) >> 11 & 7u) << 13) &&
                  mr[0].reg.at(kCtxDbZReadBase) == static_cast<uint32_t>(zb >> 8) &&
                  mr[1].reg.at(kCtxDbStencilReadBase) == static_cast<uint32_t>((zb + zl.s_off) >> 8) &&
                  mr[1].reg.at(kCtxDbDepthSize) == ((zl.c.pitch / 8u - 1u) | (zl.c.height / 8u - 1u) << 11));
        }
        { // layer 1 of 2: the first slices of both planes, DB_DEPTH_VIEW SLICE_START 1
            GcnMsLayout al;
            CHECK(gcn_ms_layout(d, mz.fmt, 4u, 64u, 32u, 2u, al));
            P::Surface za = mz;
            za.depth = 2, za.layer = 1, za.mem = {0x800100, al.bytes};
            reset();
            mok = pipe_blit_region_hook(fb, za, oz, b);
            mr = parse();
            CHECK(mok && mr.size() == 10u);
            if (mr.size() == 10u) {
                const uint64_t zb = ms_base(d, 0x800100, al);
                CHECK(mr[0].reg.at(kCtxDbZWriteBase) == static_cast<uint32_t>(zb >> 8) &&
                      mr[1].reg.at(kCtxDbStencilWriteBase) == static_cast<uint32_t>((zb + al.s_off) >> 8) &&
                      mr[0].reg.at(kCtxDbDepthView) == (1u | 1u << 13));
            }
        }
        { // glsuite multisample_textures: whole clears of multisampled depth fill the bound layers' slices of both planes
            GcnMsLayout al;
            CHECK(gcn_ms_layout(d, mz.fmt, 4u, 64u, 32u, 2u, al));
            for (uint32_t layer = 0; layer < 2u; ++layer) {
                P::State zc;
                zc.zs = mz, zc.zs.depth = 2, zc.zs.layer = layer, zc.zs.mem = {0x800100, al.bytes};
                P::Clear cc;
                cc.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks, cc.depth = 1.0f, cc.stencil = 7;
                reset();
                mok = pipe_clear_hook(fb, zc, cc);
                const uint64_t zb = ms_base(d, 0x800100, al);
                CHECK(mok && parse().empty() && g_dma.size() == 2u && al.c.slice_bytes && al.s.slice_bytes);
                if (g_dma.size() == 2u)
                    CHECK(g_dma[0].fill && g_dma[0].dst == zb + al.c.slice_bytes * layer && g_dma[0].bytes == al.c.slice_bytes &&
                          g_dma[0].val == 0xFFFFFFu && g_dma[1].fill && g_dma[1].dst == zb + al.s_off + al.s.slice_bytes * layer &&
                          g_dma[1].bytes == al.s.slice_bytes && g_dma[1].val == 0x07070707u &&
                          g_dma[1].dst + g_dma[1].bytes <= d->vram_mc_base + 0x800100 + al.bytes);
            }
        }
        // single-sampled depth between formats or of one aspect: the depth pass, the stencil zero and bit passes into
        // the destination's DB layout; whole same-format copies stay with pipe_blit
        {
            const P::Surface zf = zsurf(P::PipeFmt::kZ32FloatS8X24Uint, 64, 32, 0xC00000, 8);
            P::Blit zb;
            zb.dst[2] = zb.src[2] = 64, zb.dst[3] = zb.src[3] = 32, zb.clip = {0, 0, 64, 32}, zb.mask = abi::kPipeBlitDepth;
            reset();
            bool zok = pipe_blit_region_hook(fb, zf, oz, zb);
            std::vector<DrawRec> zr = parse();
            CHECK(zok && zr.size() == 1u && !d->base.pipe_reason);
            if (zr.size() == 1u) {
                GcnZsLayout zl2;
                CHECK(gcn_zs_layout(zf.fmt, 64, 32, zf.pitch, zl2) &&
                      zr[0].reg.at(kCtxDbZWriteBase) == static_cast<uint32_t>((d->vram_mc_base + 0xC00000 + zl2.z_off) >> 8));
            }
            zb.mask = abi::kPipeBlitDepth | abi::kPipeBlitStencil;
            reset();
            zok = pipe_blit_region_hook(fb, zf, oz, zb);
            CHECK(zok && parse().size() == 10u);
            reset();
            CHECK(!pipe_blit_region_hook(fb, oz, oz, zb) && !d->base.pipe_reason);
            zb.mask = abi::kPipeBlitStencil; // one aspect of one format
            reset();
            CHECK(pipe_blit_region_hook(fb, oz, oz, zb));
            zr = parse();
            CHECK(zr.size() == 9u);
            // the stencil passes export nothing: export memory as radeonsi (32_R, not in CB_SHADER_MASK) or GFX6-9
            // ignore the EXEC mask and KILL does not apply
            uint32_t no_exp = 0;
            for (const DrawRec& r : zr)
                no_exp += r.reg.at(kCtxSpiShaderColFormat) != kGcnSpi32R || r.reg.at(kCtxSpiShaderZFormat) != 0u ||
                          r.reg.at(kCtxCbShaderMask) != 0u;
            CHECK(no_exp == 0u);
            // scaled copies of one format: here as well when the clip cuts them (pipe_blit takes no clip); depth
            // nearest for blits, filtered for linear mip reductions (util_gen_mipmap)
            const P::Surface z16s = zsurf(P::PipeFmt::kZ16Unorm, 16, 16, 0xC80000, 2), z16d = zsurf(P::PipeFmt::kZ16Unorm, 48, 48, 0xC90000, 2);
            P::Blit sb;
            sb.src[2] = sb.src[3] = 16, sb.dst[2] = sb.dst[3] = 48, sb.clip = {3, 5, 31, 29}, sb.mask = abi::kPipeBlitDepth;
            reset();
            zok = pipe_blit_region_hook(fb, z16d, z16s, sb);
            zr = parse();
            CHECK(zok && zr.size() == 1u && !d->base.pipe_reason);
            if (zr.size() == 1u) {
                const uint64_t smp = ud64(zr[0], kShSpiUserDataPs0) + 32u;
                CHECK(((rdu(smp + 8) >> 20) & 15u) == 0u && vtx(zr[0], 0, 0, 0) == ndc(3, 48) && vtx(zr[0], 0, 3, 1) == ndc(34, 48) &&
                      vtx(zr[0], 1, 0, 0) == 1.0f);
            }
            const P::Surface z16h = zsurf(P::PipeFmt::kZ16Unorm, 8, 8, 0xCA0000, 2);
            sb.dst[2] = sb.dst[3] = 8, sb.clip = {0, 0, 8, 8}, sb.filter = abi::PipeFilter::kLinear;
            reset();
            zok = pipe_blit_region_hook(fb, z16h, z16s, sb);
            zr = parse();
            CHECK(zok && zr.size() == 1u && !d->base.pipe_reason);
            if (zr.size() == 1u) {
                const uint64_t smp = ud64(zr[0], kShSpiUserDataPs0) + 32u;
                CHECK(((rdu(smp + 8) >> 20) & 15u) == 5u && vtx(zr[0], 1, 3, 0) == 1.0f && vtx(zr[0], 1, 3, 1) == 1.0f);
            }
        }
        // scaled colour blits cut by the clip or the edges: one draw over the clipped pixels; others go to pipe_blit
        {
            const P::Surface cd = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0xE00000, 4), cs = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0xE10000, 4);
            P::Blit cb;
            cb.dst[2] = 1 << 30, cb.dst[3] = 32, cb.src[2] = 64, cb.src[3] = 32, cb.clip = {0, 0, 64, 32};
            reset();
            bool cok = pipe_blit_region_hook(fb, cd, cs, cb);
            std::vector<DrawRec> cr = parse();
            CHECK(cok && cr.size() == 1u && !d->base.pipe_reason);
            if (cr.size() == 1u) CHECK(cr[0].reg.at(kCtxCbColor0Base) == static_cast<uint32_t>((d->vram_mc_base + 0xE00000) >> 8));
            cb.dst[2] = 32;
            reset();
            CHECK(!pipe_blit_region_hook(fb, cd, cs, cb) && g_ring.empty());
            cb.dst[2] = 64;
            CHECK(!pipe_blit_region_hook(fb, cd, cs, cb));
        }
        // refusals: scaled, between sample counts, mixed target sample counts, SI
        b.dst[2] = 32;
        reset();
        CHECK(!pipe_blit_region_hook(fb, one, ms, b) && why(*d, "scaled multisampled blit"));
        b.dst[2] = 64, b.mask = abi::kPipeBlitColor;
        GcnMsLayout ml2;
        const P::Surface ms2 = mssurf(mt.fmt, 64, 32, 0x400100, 2, ml2);
        CHECK(!pipe_blit_region_hook(fb, ms2, ms, b) && why(*d, "multisampled blit between sample counts"));
        CHECK(!pipe_blit_region_hook(fb, one, one, b));
        const GcnGen g0 = d->gen;
        d->gen = GcnGen::kSi;
        pipe_caps_hook(fb, caps);
        CHECK(caps.sample_counts == 1u && !(caps.features & abi::kPipeFeatTexMs) && !pipe_tex_size_hook(fb, mt) &&
              !(caps.features2 & abi::kPipeFeat2SampleShading) &&
              !(pipe_fmt_caps_hook(fb, P::PipeFmt::kR8G8B8A8Unorm) & abi::kFmtCapMultisample));
        d->gen = g0;
    }

    // Dual-source blending: Sem::kColor1 exports to MRT1, further colours are dropped; without dual_src it is not
    // exported
    for (bool dual : {true, false}) {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t gi = fm.input(S::Sem::kGeneric, 0), t = fm.temp();
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 0)), S::isrc(gi));
        fm.emit(S::Op::kMul, S::rdst(t), S::isrc(gi), S::isrc(gi));
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor1, 0)), S::rsrc(t));
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 1)), S::isrc(gi));
        GcnCgOpts o;
        o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr | kGcnSpi32Abgr << 4, o.dual_src = dual;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) && mt.writes_color1 && mt.mrt_mask == 3u);
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        for (int l = 0; l < 64; ++l)
            for (int c = 0; c < 4; ++c) e.interp[0][c][l] = float(l + c) * 0.5f;
        bool v = e.run() && e.exports.size() == 2u && e.exports[0].target == 0u && e.exports[1].target == 1u;
        for (int l = 0; v && l < 64; ++l)
            for (int c = 0; v && c < 4; ++c) {
                const float x = float(l + c) * 0.5f;
                v = GcnEmu::f(e.exports[0].val[c][l]) == x && GcnEmu::f(e.exports[1].val[c][l]) == (dual ? x * x : x);
            }
        if (!v) std::printf("dual source %d: %s\n", dual, e.err.c_str());
        CHECK(v);
    }
    // Dual-source blending with one colour unwritten: the other exports to both MRT0 and MRT1
    for (bool second : {false, true}) {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        fm.emit(S::Op::kMov, S::odst(fm.output(second ? S::Sem::kColor1 : S::Sem::kColor, 0)), S::isrc(fm.input(S::Sem::kGeneric, 0)));
        GcnCgOpts o;
        o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr | kGcnSpi32Abgr << 4, o.dual_src = true;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) && mt.writes_color1 == second && mt.mrt_mask == 3u);
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        for (int l = 0; l < 64; ++l)
            for (int c = 0; c < 4; ++c) e.interp[0][c][l] = float(l - c) * 0.25f;
        bool v = e.run() && e.exports.size() == 2u && e.exports[0].target == 0u && e.exports[1].target == 1u;
        for (int l = 0; v && l < 64; ++l)
            for (int c = 0; v && c < 4; ++c)
                v = e.exports[1].val[c][l] == e.exports[0].val[c][l] && GcnEmu::f(e.exports[0].val[c][l]) == float(l - c) * 0.25f;
        CHECK(v);
    }

    // FragCoord: x and z as the SPI gives them, y = POS_Y * s5 + s4, w = 1 / POS_W (POS_W_FLOAT is clip w)
    {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t fi = fm.input(S::Sem::kFragCoord, 0);
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 0)), S::isrc(fi));
        GcnCgOpts o;
        o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) && mt.uses_frag_coord);
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        e.s[4] = GcnEmu::u(48.0f), e.s[5] = GcnEmu::u(-1.0f);
        for (int l = 0; l < 64; ++l)
            e.V(2, l) = GcnEmu::u(float(l) + 0.5f), e.V(3, l) = GcnEmu::u(float(l / 2) + 0.5f),
            e.V(4, l) = GcnEmu::u(0.25f), e.V(5, l) = GcnEmu::u(float(l + 1) * 2.0f);
        bool v = e.run() && e.exports.size() == 1u;
        for (int l = 0; v && l < 64; ++l) {
            const auto& x = e.exports[0].val;
            v = GcnEmu::f(x[0][l]) == float(l) + 0.5f && GcnEmu::f(x[1][l]) == 48.0f - (float(l / 2) + 0.5f) &&
                GcnEmu::f(x[2][l]) == 0.25f && std::fabs(GcnEmu::f(x[3][l]) * float(l + 1) * 2.0f - 1.0f) < 1e-6f;
        }
        if (!v) std::printf("frag coord: %s\n", e.err.c_str());
        CHECK(v);
    }

    // Polygon stipple: the FS drops pixels whose bit (x % 32) of the row at (y % 32) in the stipple V# is 0, as
    // helpers (EXEC at export only); with one filled face only the pixels of that face
    for (uint8_t stip : {kGcnFsStipple, kGcnFsStippleFront, kGcnFsStippleBack}) {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t gi = fm.input(S::Sem::kGeneric, 0);
        fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor, 0)), S::isrc(gi));
        GcnCgOpts o;
        o.exp_f32 = true, o.col_fmt = kGcnSpi32Abgr, o.raster = stip;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, fm, pg, mt, o) && mt.uses_kill && mt.uses_frag_coord &&
              mt.uses_front_face == (stip != kGcnFsStipple));
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        e.fmt_io = cs_fmt;
        uint32_t rows[32];
        for (uint32_t r = 0; r < 32u; ++r) rows[r] = 0x9E3779B9u * (r + 1u), std::memcpy(&e.mem[0x400 + r * 4u], &rows[r], 4);
        const uint8_t swz[4] = {4, 0, 0, 0};
        write_vsharp(reinterpret_cast<volatile uint32_t*>(&e.mem[kGcnStippleDescDw * 4u]), 0x400, 0u, 128u, kGcnBufFmt32,
                     kGcnBufNumUint, swz);
        e.s[0] = 0;
        for (int l = 0; l < 64; ++l) {
            const uint32_t x = uint32_t(l * 7 + 3), y = uint32_t(l * 13 + 40);
            e.V(2, l) = GcnEmu::u(float(x) + 0.5f), e.V(3, l) = GcnEmu::u(float(y) + 0.5f);
            e.V(4, l) = 0u, e.V(5, l) = GcnEmu::u(1.0f), e.V(6, l) = l & 2 ? 0u : 0x3F800000u;
        }
        bool v = e.run() && e.exports.size() == 1u;
        for (int l = 0; v && l < 64; ++l) {
            const uint32_t x = uint32_t(l * 7 + 3), y = uint32_t(l * 13 + 40);
            const bool front = !(l & 2), filled = stip == kGcnFsStipple || (stip == kGcnFsStippleFront) == front;
            const bool on = !filled || (rows[y & 31u] >> (x & 31u) & 1u);
            v = (e.exports[0].exec >> l & 1u) == on;
        }
        if (!v) std::printf("stipple %u: %s\n", stip, e.err.c_str());
        CHECK(v);
    }

    // Instance divisors: the multiply-shift quotient is exact for every 32-bit n and d; the VS fetches attribute
    // base_instance + INSTANCE_ID / divisor (emulated: R32_UINT texels holding their index), VERTEX_ID without
    {
        std::mt19937 rng(5u);
        int bad = 0;
        const uint32_t ds[] = {1u, 2u, 3u, 5u, 7u, 8u, 641u, 0x7FFFFFFFu, 0x80000000u, 0x80000001u, 0xFFFFFFFEu, 0xFFFFFFFFu};
        auto quot = [](uint32_t n, const uint32_t m[4]) {
            const uint32_t t = static_cast<uint32_t>((uint64_t{m[1]} * n) >> 32);
            return (t + ((n - t) >> m[2])) >> m[3];
        };
        for (uint32_t k = 0; k < 20000u; ++k) {
            const uint32_t dd = k < 12u ? ds[k] : k & 1u ? (rng() >> (rng() % 32u)) | 1u : rng() % 100u + 1u;
            uint32_t m[4];
            gcn_vtx_divisor(dd, m);
            for (uint32_t n : {0u, 1u, dd - 1u, dd, dd + 1u, 0xFFFFFFFFu, 0xFFFFFFFEu, static_cast<uint32_t>(rng())})
                bad += quot(n, m) != n / dd;
        }
        CHECK(bad == 0);
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vin = vm.input(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vin));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(vin));
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, vm, pg, mt) && mt.uses_instance_id);
        int good = 0;
        for (uint32_t dd : {0u, 1u, 3u, 7u}) {
            GcnEmu e;
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x4000, 0);
            e.fmt_io = cs_fmt;
            for (uint32_t i = 0; i < 512u; ++i) std::memcpy(&e.mem[0x1000 + i * 4u], &i, 4);
            const uint8_t swz[4] = {4, 0, 0, 1};
            write_vsharp(reinterpret_cast<volatile uint32_t*>(&e.mem[0x100]), 0x1000, 4u, 512u * 4u, kGcnBufFmt32,
                         kGcnBufNumUint, swz);
            if (dd) {
                uint32_t m[4];
                gcn_vtx_divisor(dd, m);
                std::memcpy(&e.mem[0x100 + kGcnVtxDivOff], m, 16);
            }
            e.s[0] = 0x100, e.s[6] = 11u; // base_instance
            for (int l = 0; l < 64; ++l) e.V(0, l) = static_cast<uint32_t>(200 + l), e.V(3, l) = static_cast<uint32_t>(l * 5);
            bool v = e.run();
            const GcnEmu::Export* x = nullptr;
            for (const GcnEmu::Export& ex : e.exports)
                if (ex.target == 32u) x = &ex;
            v = v && x;
            for (int l = 0; v && l < 64; ++l)
                v = x->val[0][l] == (dd ? 11u + uint32_t(l * 5) / dd : uint32_t(200 + l));
            if (!v) std::printf("divisor %u: %s\n", dd, e.err.c_str());
            good += v;
        }
        CHECK(good == 4);
    }

    // Stream output: lanes below the VGT's vertex count (config bits 16-22) store at (write index + lane) * stride
    // + buffer offset * 4 plus the declared offset, the others not; the exports stay whole
    for (GcnGen gen : {GcnGen::kSi, GcnGen::kVi}) {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vin = vm.input(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vin));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(vin));
        P::StreamOut so;
        const P::StreamDecl sd[2] = {{S::Sem::kGeneric, 0, 0, 4, 0, 0}, {S::Sem::kPosition, 0, 0, 1, 1, 4}};
        so.nbuf = 2, so.buf[0].stride = 16, so.buf[1].stride = 8, so.ndecl = 2, so.decl = sd;
        GcnCgOpts o;
        o.so = &so;
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(gen, vm, pg, mt, o) && mt.so_nbuf == 2u);
        if (gen == GcnGen::kSi) continue; // the emulator decodes GFX8
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x4000, 0xEE);
        e.fmt_io = cs_fmt;
        std::memset(&e.mem[0x100], 0, kGcnVtxTabBytes); // no divisors
        for (uint32_t i = 0; i < 512u; ++i) std::memcpy(&e.mem[0x1000 + i * 4u], &i, 4);
        const uint8_t swz[4] = {4, 0, 0, 1}, raw[4] = {4, 5, 6, 7};
        auto* vt = reinterpret_cast<volatile uint32_t*>(&e.mem[0x100]);
        write_vsharp(vt, 0x1000, 4u, 512u * 4u, kGcnBufFmt32, kGcnBufNumUint, swz);
        write_vsharp(vt + kGcnVtxSoOff / 4u, 0x2000, 0u, 0x400u, kGcnBufFmt32, kGcnBufNumFloat, raw);
        write_vsharp(vt + kGcnVtxSoOff / 4u + 4u, 0x2800, 0u, 0x100u, kGcnBufFmt32, kGcnBufNumFloat, raw);
        e.s[0] = 0x100, e.s[6] = 0u;
        e.s[7] = 10u << 16 | 3u, e.s[8] = 3u, e.s[9] = 4u, e.s[10] = 0u; // 10 vertices, write index 3, offsets
        for (int l = 0; l < 64; ++l) e.V(0, l) = static_cast<uint32_t>(200 + l);
        bool v = e.run();
        auto rd = [&](uint32_t a) { uint32_t x; std::memcpy(&x, &e.mem[a], 4); return x; };
        for (uint32_t l = 0; v && l < 10u; ++l) {
            const uint32_t a = 0x2000 + 16u + (3u + l) * 16u, b = 0x2800 + (3u + l) * 8u;
            v = rd(a) == 200u + l && rd(a + 4) == 0u && rd(a + 8) == 0u && rd(a + 12) == 1u && rd(b + 4) == 200u + l &&
                rd(b) == 0xEEEEEEEEu;
        }
        v = v && rd(0x2000 + 16u + 13u * 16u) == 0xEEEEEEEEu && rd(0x2800 + 13u * 8u + 4u) == 0xEEEEEEEEu &&
            rd(0x2000 + 16u + 2u * 16u) == 0xEEEEEEEEu;
        const GcnEmu::Export* x = nullptr;
        for (const GcnEmu::Export& ex : e.exports)
            if (ex.target == 32u) x = &ex;
        v = v && x && x->val[0][63] == 263u;
        if (!v) std::printf("stream output: %s\n", e.err.c_str());
        CHECK(v);
    }

    // VSPrimID: the VS copies v2 into a flat parameter after the others
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vin = vm.input(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vin));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(vin));
        GcnShaderProg vp;
        GcnPipeShader vmeta;
        GcnCgOpts o;
        o.vs_primid = true;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, vm, vp, vmeta, o) && vmeta.vs_primid && vmeta.num_params == 2u &&
              vmeta.varyings[1].sem == S::Sem::kPrimitiveId);
        GcnEmu e;
        e.code.assign(vp.code.data(), vp.code.data() + vp.count);
        e.mem.assign(0x10000, 0);
        e.fmt_io = cs_fmt;
        const uint8_t swz[4] = {4, 4, 4, 4};
        write_vsharp(reinterpret_cast<volatile uint32_t*>(&e.mem[0x100]), 0x1000, 4u, 64u * 4u, kGcnBufFmt32, kGcnBufNumUint, swz);
        e.s[0] = 0x100;
        for (int l = 0; l < 64; ++l) e.V(0, l) = static_cast<uint32_t>(l), e.V(2, l) = static_cast<uint32_t>(500 + l / 3);
        bool v = e.run();
        const GcnEmu::Export* p1 = nullptr;
        for (const GcnEmu::Export& x : e.exports)
            if (x.target == 33u) p1 = &x;
        for (int l = 0; v && p1 && l < 64; ++l) v = p1->val[0][l] == static_cast<uint32_t>(500 + l / 3);
        CHECK(v && p1);
    }

    // Geometry shaders (radeonsi's legacy GS): the ES stores what the GS reads to the ESGS ring, the GS reads it by
    // vertex offset and writes its vertices to the GSVS ring with GS EMIT / CUT / DONE messages, the copy shader
    // reads them back. 21 triangles of 64 ES lanes, wrapping around.
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vin = vm.input(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vin));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 3)), S::isrc(vin)); // not read by the GS
        vm.emit(S::Op::kIAdd, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(vin), S::msrc(vm.imm_u(1000, 2000, 3000, 4000)));
        S::Module gm;
        gm.stage = S::Stage::kGeometry, gm.gs_in = S::GsPrim::kTriangles, gm.gs_out = S::GsPrim::kTriangles, gm.gs_max_vertices = 4;
        const uint32_t ipid = gm.input(S::Sem::kPrimitiveId, 0, S::Interp::kFlat, 1);
        const uint32_t ig = gm.input(S::Sem::kGeneric, 0), ipos = gm.input(S::Sem::kPosition);
        const uint32_t opos = gm.output(S::Sem::kPosition), og = gm.output(S::Sem::kGeneric, 0), oid = gm.output(S::Sem::kGeneric, 1);
        const uint32_t t = gm.temp();
        for (uint32_t v = 0; v < 3; ++v) {
            gm.emit(S::Op::kMov, S::odst(opos), S::gsrc(v, ipos));
            gm.emit(S::Op::kMov, S::odst(og), S::gsrc(v, ig));
            gm.emit(S::Op::kMov, S::odst(oid, 1), S::isrc(ipid, S::swz_rep(0)));
            gm.emit(S::Op::kMov, S::rdst(t, 1), S::msrc(gm.imm_u(2, 0, 0, 0)));
            S::Src rel = S::gsrc(0, ig, S::swz_rep(1)); // input 0 + r.x = vertex 2
            rel.rel = t, rel.rel_comp = 0;
            gm.emit(S::Op::kMov, S::odst(oid, 2), rel);
            gm.emit(S::Op::kEmit);
        }
        gm.emit(S::Op::kEndPrim);
        for (uint32_t v = 0; v < 2; ++v) gm.emit(S::Op::kEmit); // the fifth is past gs_max_vertices
        gm.emit(S::Op::kRet);
        // the copy shader: GS output i is input i
        S::Module cm;
        cm.stage = S::Stage::kVertex;
        for (const S::Io& o : gm.outputs) {
            const uint32_t i = cm.input(o.sem, o.index);
            cm.emit(S::Op::kMov, S::odst(cm.output(o.sem, o.index)), S::isrc(i));
        }
        const GcnGsIn slots[2] = {{S::Sem::kGeneric, 0}, {S::Sem::kPosition, 0}};
        int good = 0;
        for (GcnGen gen : {GcnGen::kSi, GcnGen::kVi}) {
            GcnShaderProg ep, gp, cp;
            GcnPipeShader em, gsm, cmm;
            GcnCgOpts eo, co;
            eo.es = slots, eo.es_slots = 2, co.gs_copy_max = 4;
            const bool built = gcn_compile_pipe_shader(gen, vm, ep, em, eo) && gcn_compile_pipe_shader(gen, gm, gp, gsm) &&
                               gcn_compile_pipe_shader(gen, cm, cp, cmm, co);
            CHECK(built && em.es && em.esgs_slots == 2u && gsm.esgs_slots == 2u && gsm.gsvs_comps == 12u &&
                  gsm.gs_max_vert == 4u && cmm.gs_copy && cmm.num_params == 2u);
            if (!built || gen == GcnGen::kSi) continue; // the emulator decodes GFX8
            std::vector<uint8_t> mem(0x100000, 0xEE);
            const uint32_t vt = 0x100, gt = 0x800, attr = 0x1000, esgs = 0x10000, gsvs = 0x40000, es2gs = 0x400;
            std::memset(&mem[vt], 0, kGcnVtxTabBytes);
            for (uint32_t i = 0; i < 64u; ++i) std::memcpy(&mem[attr + i * 4u], &i, 4);
            const uint8_t swz[4] = {4, 4, 4, 4};
            auto* vtp = reinterpret_cast<volatile uint32_t*>(&mem[vt]);
            write_vsharp(vtp, attr, 4u, 64u * 4u, kGcnBufFmt32, kGcnBufNumUint, swz);
            write_ring_vsharp(vtp + kGcnVtxRingOff / 4u, esgs, 0u, 0x20000u, true, 3u, gen);
            auto* gtp = reinterpret_cast<volatile uint32_t*>(&mem[gt]);
            write_ring_vsharp(gtp, esgs, 0u, 0x20000u, false, 0u, gen);
            write_ring_vsharp(gtp + 4, gsvs, 4u * 12u * 4u, 64u, true, 1u, gen);
            GcnEmu e;
            e.code.assign(ep.code.data(), ep.code.data() + ep.count);
            e.mem = mem;
            e.fmt_io = cs_fmt;
            e.s[0] = vt, e.s[7] = es2gs;
            for (int l = 0; l < 64; ++l) e.V(0, l) = static_cast<uint32_t>(l);
            bool v = e.run();
            GcnEmu g;
            g.code.assign(gp.code.data(), gp.code.data() + gp.count);
            g.mem = e.mem;
            g.s[0] = gt, g.s[7] = 0x80u /* gs2vs */, g.s[8] = 5u /* wave id */;
            g.exec = (1ull << 21) - 1u;
            for (int l = 0; l < 21; ++l) {
                const uint32_t o[3] = {es2gs / 4u + (3u * l) % 64u, es2gs / 4u + (3u * l + 1u) % 64u, es2gs / 4u + (3u * l + 2u) % 64u};
                g.V(0, l) = o[0], g.V(1, l) = o[1], g.V(3, l) = o[2], g.V(2, l) = static_cast<uint32_t>(100 + l);
            }
            v = v && g.run();
            // EMIT x3 of 21 lanes, CUT, EMIT, the 5th EMIT (past max) skipped: no s_sendmsg with EXEC 0, DONE
            v = v && g.msgs.size() == 6u && g.msgs[0].simm == 0x22u && g.msgs[0].m0 == 5u && g.msgs[0].exec == g.exec &&
                g.msgs[3].simm == 0x12u && g.msgs[4].simm == 0x22u && g.msgs[4].exec == g.exec && g.msgs[5].simm == 0x03u &&
                g.msgs[5].exec == g.exec;
            if (!v) for (auto& m : g.msgs) std::printf("msg %x m0 %u exec %llx\n", m.simm, m.m0, (unsigned long long)m.exec);
            GcnEmu c;
            c.code.assign(cp.code.data(), cp.code.data() + cp.count);
            c.mem = g.mem;
            std::memset(&c.mem[vt], 0, kGcnVtxTabBytes);
            write_ring_vsharp(reinterpret_cast<volatile uint32_t*>(&c.mem[vt]) + kGcnVtxRingOff / 4u, gsvs + 0x80u, 0u,
                              0x10000u, false, 0u, gen);
            c.s[0] = vt;
            // lane L of GS lane l, vertex n: 16 lanes per swizzle group, stride 4 * 12 * 4 bytes per lane group
            for (int L = 0; L < 64; ++L) {
                const uint32_t l = static_cast<uint32_t>(L) % 21u, n = static_cast<uint32_t>(L) / 21u;
                c.V(0, L) = (l / 16u) * 16u * 12u * 4u + n * 16u + l % 16u;
            }
            v = v && c.run();
            const GcnEmu::Export *pos = nullptr, *p0 = nullptr, *p1 = nullptr;
            for (const GcnEmu::Export& x : c.exports) {
                if (x.target == 12u) pos = &x;
                if (x.target == 32u) p0 = &x;
                if (x.target == 33u) p1 = &x;
            }
            if (getenv("GCN_GSDIS")) std::printf("%s\n%s\n%s\n", gfx8_disasm(ep.code.data(), ep.count).c_str(), gfx8_disasm(gp.code.data(), gp.count).c_str(), gfx8_disasm(cp.code.data(), cp.count).c_str());
            v = v && pos && p0 && p1;
            for (int L = 0; v && L < 64; ++L) {
                const uint32_t l = static_cast<uint32_t>(L) % 21u, n = static_cast<uint32_t>(L) / 21u;
                if (n > 3u) continue;
                const uint32_t j = (3u * l + (n < 3u ? n : 0u)) % 64u, j2 = (3u * l + 2u) % 64u;
                if (n == 3u) { // the fourth vertex: outputs as the third left them
                    const uint32_t j3 = (3u * l + 2u) % 64u;
                    v = pos->val[0][L] == j3 && p0->val[0][L] == j3 + 1000u && p1->val[0][L] == 100u + l;
                    continue;
                }
                v = pos->val[0][L] == j && p0->val[0][L] == j + 1000u && p0->val[1][L] == j + 2000u &&
                    p1->val[0][L] == 100u + l && p1->val[1][L] == j2 + 2000u;
                if (!v) std::printf("gs lane %d: %u %u %u %u %u\n", L, pos->val[0][L], p0->val[0][L], p0->val[1][L], p1->val[0][L], p1->val[1][L]);
            }
            if (!v) std::printf("geometry: %s %s %s %zu\n", e.err.c_str(), g.err.c_str(), c.err.c_str(), g.msgs.size());
            good += v;
        }
        CHECK(good == 1);
    }
    // Antialiased line quads (core/util/prim_aa.h) on GCN: the line geometry shader between the rings makes four
    // vertices per segment one pixel beyond its ends and half the width + 1 to its sides; the coverage variant of a
    // fragment shader weights alpha by coverage and stipple
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vin = vm.input(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vin));
        vm.emit(S::Op::kMul, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(vin), S::msrc(vm.imm_f(2.0f, 3.0f, 4.0f, 5.0f)));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kColor, 0)), S::isrc(vin));
        S::Module gm;
        CHECK(gpu::core::util::line_aa_gs(vm.outputs, 1u << 2, false, gm));
        GcnGsIn slots[8];
        uint32_t ns = 0;
        for (const S::Io& in : gm.inputs) slots[ns++] = {in.sem, in.index};
        S::Module cm;
        cm.stage = S::Stage::kVertex;
        for (const S::Io& o : gm.outputs) {
            const uint32_t i = cm.input(S::Sem::kGeneric, static_cast<uint8_t>(&o - gm.outputs.data()));
            cm.emit(S::Op::kMov, S::odst(cm.output(o.sem, o.index, o.mask)), S::isrc(i));
        }
        cm.emit(S::Op::kRet);
        GcnShaderProg ep, gp, cp;
        GcnPipeShader em, gsm, cmm;
        GcnCgOpts eo, co;
        eo.es = slots, eo.es_slots = ns, co.gs_copy_max = 4;
        bool built = true;
        for (GcnGen gen : {GcnGen::kSi, GcnGen::kCik, GcnGen::kVi})
            built = built && gcn_compile_pipe_shader(gen, vm, ep, em, eo) && gcn_compile_pipe_shader(gen, gm, gp, gsm) &&
                    gcn_compile_pipe_shader(gen, cm, cp, cmm, co);
        const uint32_t comps = gsm.gsvs_comps;
        CHECK(built && gsm.gs_max_vert == 4u && comps == 16u && cmm.num_params == 3u);
        // a segment 50 pixels long, then one in perspective (w 1 to 2), entirely behind the eye, half behind
        const float ends[4][2][4] = {{{-0.5f, 0.1f, 0.2f, 1.0f}, {0.5f, 0.1f, 0.4f, 1.0f}}, {{-0.5f, 0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 2.0f}},
                                     {{0, 0, 0, -1}, {1, 0, 0, -2}}, {{0, 0, 0, 1}, {1, 0, 0, -1}}};
        uint32_t lw[8];
        gpu::core::util::line_aa_params(100.0f, -100.0f, 3.0f, true, 8, 0x5555, lw);
        std::vector<uint8_t> mem(0x100000, 0xEE);
        const uint32_t vt = 0x100, gt = 0x800, ct = 0xA00, cbv = 0xC00, attr = 0x1000, esgs = 0x10000, gsvs = 0x40000, es2gs = 0x400;
        std::memset(&mem[vt], 0, kGcnVtxTabBytes);
        std::memcpy(&mem[cbv], lw, sizeof(lw));
        std::memcpy(&mem[attr], ends, sizeof(ends));
        const uint8_t swz[4] = {4, 5, 6, 7};
        write_vsharp(reinterpret_cast<volatile uint32_t*>(&mem[vt]), attr, 16u, sizeof(ends), kGcnBufFmt32_32_32_32, kGcnBufNumFloat, swz);
        write_ring_vsharp(reinterpret_cast<volatile uint32_t*>(&mem[vt]) + kGcnVtxRingOff / 4u, esgs, 0u, 0x20000u, true, 3u, GcnGen::kVi);
        write_ring_vsharp(reinterpret_cast<volatile uint32_t*>(&mem[gt]), esgs, 0u, 0x20000u, false, 0u, GcnGen::kVi);
        write_ring_vsharp(reinterpret_cast<volatile uint32_t*>(&mem[gt]) + 4, gsvs, 4u * comps * 4u, 64u, true, 1u, GcnGen::kVi);
        write_vsharp(reinterpret_cast<volatile uint32_t*>(&mem[ct]), cbv, 0u, sizeof(lw), kGcnBufFmt32_32_32_32, kGcnBufNumFloat, swz);
        GcnEmu e;
        e.code.assign(ep.code.data(), ep.code.data() + ep.count);
        e.mem = mem;
        e.fmt_io = cs_fmt;
        e.s[0] = vt, e.s[7] = es2gs;
        e.exec = 0xFFu;
        for (int l = 0; l < 8; ++l) e.V(0, l) = static_cast<uint32_t>(l);
        bool v = built && e.run();
        GcnEmu g;
        g.code.assign(gp.code.data(), gp.code.data() + gp.count);
        g.mem = e.mem;
        g.s[0] = gt, g.s[2] = ct, g.s[3] = 0u, g.s[7] = 0u /* gs2vs */, g.s[8] = 0u;
        g.exec = 0xFu;
        for (int l = 0; l < 4; ++l) g.V(0, l) = es2gs / 4u + 2u * l, g.V(1, l) = es2gs / 4u + 2u * l + 1u;
        v = v && g.run();
        uint32_t emits[4] = {};
        for (const GcnEmu::Msg& m : g.msgs)
            if (m.simm == 0x22u)
                for (int l = 0; l < 4; ++l) emits[l] += m.exec >> l & 1u;
        // GS lane 3 emits for the visible part; 2 nothing
        CHECK(v && emits[0] == 4u && emits[1] == 4u && emits[2] == 0u && emits[3] == 4u);
        GcnEmu c;
        c.code.assign(cp.code.data(), cp.code.data() + cp.count);
        c.mem = g.mem;
        std::memset(&c.mem[vt], 0, kGcnVtxTabBytes);
        write_ring_vsharp(reinterpret_cast<volatile uint32_t*>(&c.mem[vt]) + kGcnVtxRingOff / 4u, gsvs, 0u, 0x10000u, false, 0u, GcnGen::kVi);
        c.s[0] = vt;
        for (int L = 0; L < 16; ++L) c.V(0, L) = (L / 4u) * 16u * 0u + (L % 4u) * 16u + L / 4u; // GS lane L / 4, vertex L % 4
        c.exec = 0xFFFFu;
        v = v && c.run();
        const GcnEmu::Export *pos = nullptr, *par[3] = {};
        for (const GcnEmu::Export& x : c.exports) {
            if (x.target == 12u) pos = &x;
            if (x.target >= 32u && x.target < 35u) par[x.target - 32u] = &x;
        }
        v = v && pos && par[0] && par[1] && par[2];
        int bad = 0;
        for (uint32_t k = 0; v && k < 2; ++k) {
            const float w0 = ends[k][0][3], w1 = ends[k][1][3];
            const float x0 = ends[k][0][0] / w0 * 50.0f, x1 = ends[k][1][0] / w1 * 50.0f, len = x1 - x0;
            for (uint32_t i = 0; i < 4; ++i) {
                const int L = static_cast<int>(k * 4u + i);
                auto F = [&](const GcnEmu::Export* x, int c2) { return GcnEmu::f(x->val[c2][L]); };
                const bool end = i >= 2, side = i & 1;
                const float wx = F(pos, 0) / F(pos, 3) * 50.0f, wy = F(pos, 1) / F(pos, 3) * 50.0f;
                const float ex = end ? x1 + 1.0f : x0 - 1.0f, ey = (k ? 0.0f : 5.0f) + (side ? 2.5f : -2.5f);
                bad += !(std::fabs(wx - ex) < 1e-3f && std::fabs(wy - ey) < 1e-3f);
                const float u = end ? 1.0f + 1.0f / len : -1.0f / len, iw = (1.0f - u) / w0 + u / w1;
                const float sc[4] = {2.0f, 3.0f, 4.0f, 5.0f};
                uint32_t pg = 0, pc = 0, pl = 0;
                for (uint32_t m = 0; m < cmm.num_params; ++m) {
                    if (cmm.varyings[m].sem == S::Sem::kGeneric && cmm.varyings[m].index == 0) pg = m;
                    if (cmm.varyings[m].sem == S::Sem::kColor) pc = m;
                    if (cmm.varyings[m].index == gpu::core::util::kLineVarying) pl = m;
                }
                for (int c2 = 0; c2 < 4; ++c2) {
                    const float want = ((1.0f - u) * ends[k][0][c2] * sc[c2] / w0 + u * ends[k][1][c2] * sc[c2] / w1) / iw;
                    bad += !(std::fabs(F(par[pg], c2) - want) < 1e-4f * (1.0f + std::fabs(want)));
                    bad += F(par[pc], c2) != ends[k][1][c2]; // flat from the last vertex
                }
                const float lv[4] = {side ? 2.5f : -2.5f, end ? len + 1.0f : -1.0f, len, 1.5f};
                for (int c2 = 0; c2 < 4; ++c2) bad += !(std::fabs(F(par[pl], c2) - lv[c2]) < 1e-3f);
                if (bad) std::printf("line quad %u vertex %u: at %g %g want %g %g\n", k, i, wx, wy, ex, ey), v = false;
            }
        }
        if (!v) std::printf("line quads: %s %s %s %zu\n", e.err.c_str(), g.err.c_str(), c.err.c_str(), g.msgs.size());
        CHECK(v && !bad);
        // coverage: across [a - 0.5, a + 0.5] within the half width, along the stipple of 0x5555 with factor 8
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t fc = fm.input(S::Sem::kColor, 0), ff = fm.input(S::Sem::kFrontFace, 0, S::Interp::kFlat, 1);
        const uint32_t oc = fm.output(S::Sem::kColor, 0);
        fm.emit(S::Op::kIf, {}, S::isrc(ff, S::swz_rep(0)));
        fm.emit(S::Op::kMov, S::odst(oc), S::isrc(fc));
        fm.emit(S::Op::kRet);
        fm.emit(S::Op::kEndIf);
        fm.emit(S::Op::kMov, S::odst(oc), S::msrc(fm.imm_f(0, 0, 0, 0)));
        fm.emit(S::Op::kRet);
        S::Module fv;
        uint16_t b = 9;
        GcnShaderProg fp;
        GcnPipeShader fmt;
        GcnCgOpts fo;
        fo.exp_f32 = true;
        bool fok = gpu::core::util::line_aa_fs(fm, fv, &b) && b == 0u;
        for (GcnGen gen : {GcnGen::kSi, GcnGen::kCik, GcnGen::kVi}) fok = fok && gcn_compile_pipe_shader(gen, fv, fp, fmt, fo);
        CHECK(fok);
        if (fok) {
            uint32_t pl = 99, pc = 99;
            for (uint32_t m = 0; m < fmt.num_params; ++m) {
                if (fmt.varyings[m].index == gpu::core::util::kLineVarying) pl = m;
                if (fmt.varyings[m].sem == S::Sem::kColor) pc = m;
            }
            GcnEmu f;
            f.code.assign(fp.code.data(), fp.code.data() + fp.count);
            f.mem.assign(0x4000, 0);
            std::memcpy(&f.mem[0x200], lw, sizeof(lw));
            write_vsharp(reinterpret_cast<volatile uint32_t*>(&f.mem[0x100]), 0x200, 0u, sizeof(lw), kGcnBufFmt32_32_32_32,
                         kGcnBufNumFloat, swz);
            f.s[2] = 0x100, f.s[3] = 0;
            auto pig = [](float c2) {
                c2 -= std::floor(c2 / 16.0f) * 16.0f;
                return std::min(std::max(std::fabs(c2 - 8.0f) - 3.5f, 0.0f), 1.0f);
            };
            float want[64];
            for (int l = 0; l < 64; ++l) {
                const float a = 0.5f * static_cast<float>(l % 5), s = 0.5f + 1.25f * static_cast<float>(l);
                const float in[4] = {a, s, 100.0f, 1.5f}, col[4] = {0.25f, 0.5f, 0.75f, 0.8f};
                for (int c2 = 0; c2 < 4; ++c2) f.interp[pl][c2][l] = in[c2], f.interp[pc][c2][l] = col[c2];
                const float ca = std::min(std::max(std::min(a + 0.5f, 1.5f) - std::max(a - 0.5f, -1.5f), 0.0f), 1.0f);
                want[l] = 0.8f * ca * pig(s - 4.0f);
            }
            bool cv = pl < 99u && pc < 99u && f.run();
            const GcnEmu::Export* x0 = nullptr;
            for (const GcnEmu::Export& x : f.exports)
                if (x.target == 0u) x0 = &x;
            cv = cv && x0;
            for (int l = 0; cv && l < 64; ++l) {
                cv = std::fabs(GcnEmu::f(x0->val[3][l]) - want[l]) < 1e-4f && GcnEmu::f(x0->val[0][l]) == 0.25f;
                if (!cv) std::printf("line coverage lane %d: %g, not %g\n", l, GcnEmu::f(x0->val[3][l]), want[l]);
            }
            if (!x0) std::printf("line coverage: %s\n", f.err.c_str());
            CHECK(cv);
        }
    }
    // Smooth points: the coverage variant takes the size from the PointCoord derivative and weights alpha by
    // clamp(size / 2 - distance from the centre, 0, 1); an 8x8 pixel point in 16 quads
    {
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t fc = fm.input(S::Sem::kColor, 0), oc = fm.output(S::Sem::kColor, 0);
        fm.emit(S::Op::kMov, S::odst(oc), S::isrc(fc));
        fm.emit(S::Op::kRet);
        S::Module pv;
        GcnShaderProg pp;
        GcnPipeShader pmt;
        GcnCgOpts po;
        po.exp_f32 = true;
        bool ok = gpu::core::util::point_aa_fs(fm, pv);
        for (GcnGen gen : {GcnGen::kSi, GcnGen::kCik, GcnGen::kVi}) ok = ok && gcn_compile_pipe_shader(gen, pv, pp, pmt, po);
        uint32_t ppc = 99u, pcol = 99u;
        for (uint32_t m = 0; ok && m < pmt.num_params; ++m) {
            if (pmt.varyings[m].sem == S::Sem::kPointCoord) ppc = m;
            if (pmt.varyings[m].sem == S::Sem::kColor) pcol = m;
        }
        ok = ok && ppc < 99u && pcol < 99u;
        GcnEmu f;
        float want[64];
        if (ok) {
            f.code.assign(pp.code.data(), pp.code.data() + pp.count);
            f.mem.assign(0x1000, 0);
            for (int l = 0; l < 64; ++l) {
                const int q = l / 4, x = 2 * (q % 4) + (l & 1), y = 2 * (q / 4) + (l >> 1 & 1);
                const float s = (static_cast<float>(x) + 0.5f) / 8.0f, t = 1.0f - (static_cast<float>(y) + 0.5f) / 8.0f;
                f.interp[ppc][0][l] = s, f.interp[ppc][1][l] = t;
                const float col[4] = {0.5f, 0.25f, 1.0f, 0.5f};
                for (int c2 = 0; c2 < 4; ++c2) f.interp[pcol][c2][l] = col[c2];
                const float dx = (s - 0.5f) * 8.0f, dy = (t - 0.5f) * 8.0f;
                want[l] = 0.5f * std::min(std::max(4.0f - std::sqrt(dx * dx + dy * dy), 0.0f), 1.0f);
            }
            ok = f.run();
        }
        const GcnEmu::Export* x0 = nullptr;
        for (const GcnEmu::Export& x : f.exports)
            if (x.target == 0u) x0 = &x;
        ok = ok && x0;
        for (int l = 0; ok && l < 64; ++l) {
            ok = std::fabs(GcnEmu::f(x0->val[3][l]) - want[l]) < 1e-5f && GcnEmu::f(x0->val[2][l]) == 1.0f;
            if (!ok) std::printf("point coverage lane %d: %g, not %g\n", l, GcnEmu::f(x0->val[3][l]), want[l]);
        }
        CHECK(ok);
    }
    // A vertex shader without outputs (before a geometry shader that makes its vertices from gl_InvocationID):
    // POS0 (0, 0, 0, 1) with DONE
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        vm.emit(S::Op::kRet);
        GcnShaderProg pg;
        GcnPipeShader mt;
        bool v = gcn_compile_pipe_shader(GcnGen::kVi, vm, pg, mt) && gcn_compile_pipe_shader(GcnGen::kSi, vm, pg, mt);
        CHECK(v && gcn_compile_pipe_shader(GcnGen::kVi, vm, pg, mt));
        GcnEmu e;
        e.code.assign(pg.code.data(), pg.code.data() + pg.count);
        e.mem.assign(0x1000, 0);
        e.s[0] = 0x100;
        v = v && e.run() && e.exports.size() == 1u && e.exports[0].target == 12u && e.exports[0].val[0][5] == 0u &&
            e.exports[0].val[3][5] == 0x3F800000u;
        CHECK(v);
    }
    // Vertex streams: EMIT / CUT of stream 1 carry it in message bits 8-9 and write the stream's GSVS ring (the
    // second V# of the streams after the ESGS one); the copy shader of a wave of stream 1 stores only into the
    // buffers of stream 1 and ends without exports, a wave of stream 0 exports and stores only into stream 0's
    {
        S::Module gm;
        gm.stage = S::Stage::kGeometry, gm.gs_in = S::GsPrim::kPoints, gm.gs_out = S::GsPrim::kPoints, gm.gs_max_vertices = 2;
        const uint32_t ipos = gm.input(S::Sem::kPosition);
        const uint32_t opos = gm.output(S::Sem::kPosition), og = gm.output(S::Sem::kGeneric, 0);
        gm.emit(S::Op::kMov, S::odst(opos), S::gsrc(0, ipos));
        gm.emit(S::Op::kMov, S::odst(og), S::msrc(gm.imm_u(7, 8, 9, 10)));
        gm.emit(S::Op::kEmit);
        gm.emit(S::Op::kMov, S::odst(og), S::msrc(gm.imm_u(70, 80, 90, 100)));
        gm.emit(S::Op::kEmit).unit = 1;
        gm.emit(S::Op::kEndPrim).unit = 1;
        gm.emit(S::Op::kRet);
        S::Module cm;
        cm.stage = S::Stage::kVertex;
        for (const S::Io& o : gm.outputs) {
            const uint32_t i = cm.input(S::Sem::kGeneric, static_cast<uint8_t>(&o - gm.outputs.data()));
            cm.emit(S::Op::kMov, S::odst(cm.output(o.sem, o.index)), S::isrc(i));
        }
        cm.emit(S::Op::kRet);
        P::StreamOut so;
        const P::StreamDecl sd[2] = {{S::Sem::kGeneric, 0, 0, 1, 0, 0, 0}, {S::Sem::kGeneric, 0, 0, 1, 1, 0, 1}};
        so.nbuf = 2, so.buf[0].stride = 4, so.buf[1].stride = 4, so.buf[1].stream = 1, so.ndecl = 2, so.decl = sd;
        GcnShaderProg gp, cp;
        GcnPipeShader gsm, cmm;
        GcnCgOpts co;
        co.gs_copy_max = 2, co.gs_copy_streams = 2, co.so = &so;
        GcnShaderProg p6;
        GcnPipeShader m6;
        bool v = gcn_compile_pipe_shader(GcnGen::kVi, gm, gp, gsm) && gcn_compile_pipe_shader(GcnGen::kVi, cm, cp, cmm, co) &&
                 gsm.gs_streams == 2u && cmm.gs_streams == 2u && gsm.gsvs_comps == 8u &&
                 gcn_compile_pipe_shader(GcnGen::kSi, gm, p6, m6) && gcn_compile_pipe_shader(GcnGen::kSi, cm, p6, m6, co);
        CHECK(v);
        std::vector<uint8_t> mem(0x20000, 0xEE);
        const uint32_t gt = 0x800, gsvs = 0x4000, stride = 4u * 8u * 2u;
        auto* gtp = reinterpret_cast<volatile uint32_t*>(&mem[gt]);
        write_ring_vsharp(gtp, 0x2000, 0u, 0x1000u, false, 0u, GcnGen::kVi);
        for (uint32_t k = 0; k < 2u; ++k)
            write_ring_vsharp(gtp + 4u + k * 4u, gsvs + k * stride * 64u, stride, 64u, true, 1u, GcnGen::kVi);
        GcnEmu g;
        g.code.assign(gp.code.data(), gp.code.data() + gp.count);
        g.mem = mem;
        g.fmt_io = cs_fmt;
        g.s[0] = gt, g.s[7] = 0u, g.s[8] = 3u;
        g.exec = 1u;
        g.V(0, 0) = 0x2000u / 4u;
        v = v && g.run() && g.msgs.size() == 4u && g.msgs[0].simm == 0x22u && g.msgs[1].simm == 0x122u &&
            g.msgs[2].simm == 0x112u && g.msgs[3].simm == 0x03u;
        auto rd = [](const std::vector<uint8_t>& m, uint32_t a) { uint32_t x; std::memcpy(&x, &m[a], 4); return x; };
        // lane 0, vertex 0: generic.x (output 1, component 0 = dword 4 * max) of stream 0 and of stream 1
        v = v && rd(g.mem, gsvs + 4u * 2u * 4u * 16u) == 7u && rd(g.mem, gsvs + stride * 64u + 4u * 2u * 4u * 16u) == 70u;
        for (uint32_t sid = 0; sid < 2u; ++sid) {
            GcnEmu c;
            c.code.assign(cp.code.data(), cp.code.data() + cp.count);
            c.mem = g.mem;
            c.fmt_io = cs_fmt;
            auto* vt = reinterpret_cast<volatile uint32_t*>(&c.mem[0x100]);
            std::memset(&c.mem[0x100], 0, kGcnVtxTabBytes);
            write_ring_vsharp(vt + kGcnVtxRingOff / 4u, gsvs, 0u, 0x10000u, false, 0u, GcnGen::kVi);
            const uint8_t raw[4] = {4, 5, 6, 7};
            write_vsharp(vt + kGcnVtxSoOff / 4u, 0x10000, 0u, 0x100u, kGcnBufFmt32, kGcnBufNumFloat, raw);
            write_vsharp(vt + kGcnVtxSoOff / 4u + 4u, 0x10800, 0u, 0x100u, kGcnBufFmt32, kGcnBufNumFloat, raw);
            c.s[0] = 0x100, c.s[6] = 0u;
            c.s[7] = sid << 24 | 1u << 16, c.s[8] = 0u, c.s[9] = 0u, c.s[10] = 0u; // one vertex of stream sid
            c.exec = 1u;
            c.V(0, 0) = sid * stride * 16u; // the VGT's vertex offset includes the stream's region
            v = v && c.run();
            const bool exp = !c.exports.empty();
            v = v && exp == (sid == 0u) && rd(c.mem, 0x10000) == (sid ? 0xEEEEEEEEu : 7u) &&
                rd(c.mem, 0x10800) == (sid ? 70u : 0xEEEEEEEEu);
            if (!v) std::printf("copy stream %u: exports %zu %x %x %s\n", sid, c.exports.size(), rd(c.mem, 0x10000), rd(c.mem, 0x10800), c.err.c_str());
        }
        if (!v) for (auto& m : g.msgs) std::printf("msg %x exec %llx %s\n", m.simm, (unsigned long long)m.exec, g.err.c_str());
        CHECK(v);
    }

    // pipe_fmt_caps from the format maps: multisampled render formats, blending on non-integer colour targets
    {
        CHECK(pipe_fmt_caps_hook(fb, P::PipeFmt::kNone) == 0u);
        using F = P::PipeFmt;
        const uint32_t R = abi::kFmtCapRender, B = abi::kFmtCapBlend, Fl = abi::kFmtCapFilter, T = abi::kFmtCapTexBuffer,
                       V = abi::kFmtCapVertex, M = abi::kFmtCapMultisample;
        const std::pair<F, uint32_t> want[] = {
            {F::kR8G8B8A8Unorm, R | M | B | Fl | T | V}, {F::kB8G8R8A8Unorm, R | M | B | Fl | V},
            {F::kR8G8B8A8Srgb, R | M | B | Fl}, {F::kR32G32B32A32Uint, R | M | T | V}, {F::kR32G32B32Float, T | V},
            {F::kR16G16B16A16Float, R | M | B | Fl | T | V}, {F::kR8G8B8A8Uscaled, V}, {F::kZ24UnormS8Uint, R | M | Fl},
            {F::kZ32FloatS8X24Uint, R | M | Fl}, {F::kZ16Unorm, R | M | Fl}, {F::kBc1Unorm, Fl},
            {F::kR11G11B10Float, R | M | B | Fl | T | V}, {F::kR10G10B10A2Uint, R | M | T}, {F::kB5G6R5Unorm, R | M | B | Fl},
            {F::kR16Snorm, R | M | B | Fl | T | V}, {F::kR9G9B9E5Float, Fl},
            {F::kBc6hSfloat, Fl}, {F::kBc7Srgb, Fl}};
        for (const auto& w : want) {
            const uint32_t c = pipe_fmt_caps_hook(fb, w.first);
            if (c != w.second) std::printf("fmt caps %u: 0x%x, want 0x%x\n", unsigned(w.first), c, w.second);
            CHECK(c == w.second);
        }
        int bad = 0; // multisampled formats render
        for (uint32_t i = 1; i < static_cast<uint32_t>(F::kCount); ++i) {
            const uint32_t c = pipe_fmt_caps_hook(fb, static_cast<F>(i));
            bad += (c & abi::kFmtCapMultisample) && !(c & abi::kFmtCapRender);
        }
        CHECK(bad == 0);
    }

    // The fetch: a VS passing attribute 0 through, emulated per vertex with gpu::sw's unpacking of the format
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vin = vm.input(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vin));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(vin));
        GcnShaderProg pg;
        GcnPipeShader mt;
        CHECK(gcn_compile_pipe_shader(GcnGen::kVi, vm, pg, mt));
        const P::PipeFmt fs[] = {P::PipeFmt::kR8Unorm, P::PipeFmt::kR8Snorm, P::PipeFmt::kR8Uint, P::PipeFmt::kR8Sint,
                                 P::PipeFmt::kR8G8Unorm, P::PipeFmt::kR8G8Snorm, P::PipeFmt::kR8G8Uint, P::PipeFmt::kR8G8Sint,
                                 P::PipeFmt::kR16Unorm, P::PipeFmt::kR16Snorm, P::PipeFmt::kR16Uint, P::PipeFmt::kR16Sint,
                                 P::PipeFmt::kR16G16Uint, P::PipeFmt::kR16G16Sint, P::PipeFmt::kR16G16B16A16Uint,
                                 P::PipeFmt::kR16G16B16A16Sint, P::PipeFmt::kR16Float, P::PipeFmt::kR8G8B8A8Snorm};
        int good = 0;
        for (P::PipeFmt f : fs) {
            const VtxFmtDesc m = map_vtx_fmt(f);
            const uint32_t bpe = P::fmt_info(f).bytes;
            GcnEmu e;
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x2000, 0);
            e.fmt_io = cs_fmt;
            std::mt19937 rng(static_cast<uint32_t>(f));
            for (uint32_t i = 0; i < 64u * bpe; ++i) e.mem[0x1000 + i] = static_cast<uint8_t>(rng());
            write_vsharp(reinterpret_cast<volatile uint32_t*>(&e.mem[0x100]), 0x1000, bpe, 64u * bpe, m.data_fmt, m.num_fmt, m.swz);
            e.s[0] = 0x100;
            for (int l = 0; l < 64; ++l) e.V(0, l) = static_cast<uint32_t>(l);
            bool v = m.valid && e.run();
            const GcnEmu::Export* x = nullptr;
            for (const GcnEmu::Export& ex : e.exports)
                if (ex.target == 32u) x = &ex;
            v = v && x;
            for (int l = 0; v && l < 64; ++l) {
                uint32_t c[4] = {0u, 0u, 0u, 0u};
                v = cs_fmt(m.data_fmt, m.num_fmt, false, &e.mem[0x1000 + l * bpe], c);
                for (uint32_t k = 0; v && k < 4u; ++k) {
                    const uint32_t sel = m.swz[k];
                    const uint32_t want = sel >= 4u ? c[sel - 4u] : sel == 1u ? (P::fmt_is_integer(f) ? 1u : 0x3F800000u) : 0u;
                    v = x->val[k][l] == want;
                }
            }
            if (!v) std::printf("vertex fetch %u: %s\n", unsigned(f), e.err.c_str());
            good += v;
        }
        CHECK(good == static_cast<int>(sizeof(fs) / sizeof(fs[0])));
    }

    // Colour exports follow SPI_SHADER_COL_FORMAT per MRT: 32-bit components by enable mask, 16-bit ABGR packed
    // in pairs (FP16 RTZ, UNORM16, SNORM16, UINT16, SINT16 saturated); ZERO targets get none, the last export
    // has DONE, the NULL target when nothing is left; colour 0 broadcast to rt_count targets
    {
        auto two = [](bool all) {
            S::Module m;
            m.stage = S::Stage::kFragment;
            const uint32_t a = m.input(S::Sem::kGeneric, 0), b = m.input(S::Sem::kGeneric, 1);
            m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 0)), S::isrc(a));
            if (!all) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 1)), S::isrc(b));
            m.color0_all = all;
            return m;
        };
        auto run = [](const S::Module& m, uint32_t col, uint8_t rt, GcnEmu& e, GcnPipeShader& mt) {
            GcnShaderProg pg;
            GcnCgOpts co;
            co.col_fmt = col, co.rt_count = rt;
            for (GcnGen g : {GcnGen::kSi, GcnGen::kCik})
                if (!gcn_compile_pipe_shader(g, m, pg, mt, co)) return false;
            if (!gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt, co)) return false;
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x4000, 0);
            const float vals[4][4] = {{0.25f, -0.5f, 1.5f, 70000.0f}, {3.0f, -2.0f, 0.75f, 1.0f},
                                      {-1e-6f, 2.0f, 65536.0f, -40000.0f}, {0.5f, 1.0f, 0.0f, -1.0f}};
            for (int l = 0; l < 64; ++l)
                for (int c = 0; c < 4; ++c) {
                    e.interp[0][c][l] = vals[l & 3][c];
                    e.interp[1][c][l] = vals[(l + 1) & 3][c] * 2.0f;
                }
            return e.run();
        };
        auto f16 = [](float x) { // binary16 toward zero, finite inputs of normal range here
            uint32_t b;
            std::memcpy(&b, &x, 4);
            const uint32_t sg = b >> 16 & 0x8000u;
            const int e = static_cast<int>(b >> 23 & 0xFF) - 112;
            if (e >= 31) return sg | 0x7BFFu;
            if (e <= 0) return sg;
            return sg | static_cast<uint32_t>(e) << 10 | (b >> 13 & 0x3FFu);
        };
        auto pack = [&](uint32_t fmt, float a, float b) {
            auto one = [&](float v) -> uint32_t {
                switch (fmt) {
                    case kGcnSpiUnorm16Abgr: return static_cast<uint32_t>(std::lrint(std::fmin(std::fmax(v, 0.0f), 1.0f) * 65535.0f));
                    case kGcnSpiSnorm16Abgr: return static_cast<uint32_t>(std::lrint(std::fmin(std::fmax(v, -1.0f), 1.0f) * 32767.0f)) & 0xFFFFu;
                    case kGcnSpiUint16Abgr: { uint32_t u; std::memcpy(&u, &v, 4); return std::min(u, 0xFFFFu); }
                    case kGcnSpiSint16Abgr: { int32_t i; std::memcpy(&i, &v, 4); return static_cast<uint32_t>(std::min(std::max(i, -32768), 32767)) & 0xFFFFu; }
                    default: return f16(v);
                }
            };
            return one(a) | one(b) << 16;
        };
        int good = 0, n = 0;
        for (uint32_t fmt = kGcnSpi32R; fmt <= kGcnSpi32Abgr; ++fmt) {
            ++n;
            GcnEmu e;
            GcnPipeShader mt;
            if (!run(two(false), fmt | kGcnSpiZero << 4, 1, e, mt) || e.exports.size() != 1u) {
                std::printf("FAIL export format %u: run\n", fmt);
                continue;
            }
            const GcnEmu::Export& x = e.exports[0];
            const bool packed = fmt >= kGcnSpiFp16Abgr && fmt != kGcnSpi32Abgr;
            const uint32_t en = fmt == kGcnSpi32R ? 0x1u : fmt == kGcnSpi32Gr ? 0x3u : fmt == kGcnSpi32Ar ? 0x9u : 0xFu;
            bool v = x.target == 0u && x.done && x.compr == packed && x.en == en && mt.col_fmt == fmt;
            for (int l = 0; l < 64 && v; ++l) {
                const float* in = nullptr;
                float t[4];
                for (int c = 0; c < 4; ++c) t[c] = e.interp[0][c][l];
                in = t;
                if (packed) {
                    v &= x.val[0][l] == pack(fmt, in[0], in[1]) && x.val[1][l] == pack(fmt, in[2], in[3]);
                } else {
                    for (int c = 0; c < 4; ++c)
                        if (en >> c & 1u) v &= x.val[c][l] == GcnEmu::u(in[c]);
                }
            }
            if (!v) std::printf("FAIL export format %u\n", fmt);
            good += v;
        }
        // UINT16 / SINT16 of integer words: the interpolants hold the words themselves
        ++n;
        {
            GcnEmu e;
            GcnPipeShader mt;
            bool v = run(two(false), kGcnSpi32Abgr | kGcnSpiUint16Abgr << 4, 1, e, mt) && e.exports.size() == 2u &&
                     e.exports[0].target == 0u && !e.exports[0].done && e.exports[1].target == 1u &&
                     e.exports[1].done && e.exports[1].compr;
            good += v;
        }
        // nothing exported: the NULL target ends the shader
        ++n;
        {
            GcnEmu e;
            GcnPipeShader mt;
            good += run(two(false), 0u, 1, e, mt) && e.exports.size() == 1u && e.exports[0].target == 9u &&
                    e.exports[0].done && mt.col_fmt == 0u;
        }
        // gl_FragColor to three targets: 32_R, FP16, 32_ABGR
        ++n;
        {
            GcnEmu e;
            GcnPipeShader mt;
            bool v = run(two(true), kGcnSpi32R | kGcnSpiFp16Abgr << 4 | kGcnSpi32Abgr << 8, 3, e, mt) &&
                     e.exports.size() == 3u && mt.rt_count == 3u;
            for (uint32_t k = 0; v && k < 3u; ++k) v &= e.exports[k].target == k && e.exports[k].done == (k == 2u);
            v = v && e.exports[1].compr && e.exports[0].en == 1u && e.exports[2].val[3][5] == GcnEmu::u(e.interp[0][3][5]);
            good += v;
        }
        CHECK(good == n);
    }

    // Texel buffers: TXF loads by index from the V# (BUFFER_LOAD_FORMAT_XYZW, IDXEN; 0 past NUM_RECORDS), TXS
    // returns NUM_RECORDS
    {
        int good = 0;
        for (S::Op op : {S::Op::kTxf, S::Op::kTxs}) {
            GcnShaderProg pg;
            GcnPipeShader mt;
            GcnCgOpts co;
            co.exp_f32 = true;
            const S::Module m = tex_module(S::Stage::kFragment, op, S::TexTarget::kBuffer);
            if (!gcn_compile_pipe_shader(GcnGen::kSi, m, pg, mt, co) || !gcn_compile_pipe_shader(GcnGen::kCik, m, pg, mt, co) ||
                !gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt, co))
                continue;
            GcnEmu e; // GFX8 encodings
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x4000, 0);
            e.s[0] = 0x200, e.s[2] = 0x100;
            e.wr32(0x200, 0x1000), e.wr32(0x204, 16u << 16), e.wr32(0x208, 40u);
            e.wr32(0x20C, 4u | 5u << 3 | 6u << 6 | 7u << 9 | kGcnBufNumUint << 12 | kGcnBufFmt32_32_32_32 << 15);
            for (uint32_t i = 0u; i < 160u; ++i) e.wr32(0x1000 + 4u * i, 0xC0DE0000u | i);
            for (int l = 0; l < 64; ++l) e.interp[0][0][l] = static_cast<float>(l - 8);
            if (!e.run() || !e.mimgs.empty() || e.exports.empty() || mt.tex_mask != 1u) continue;
            bool v = true;
            for (int l = 0; l < 64; ++l)
                for (uint32_t c = 0; c < 4; ++c) {
                    const int idx = l - 8;
                    const uint32_t want = op == S::Op::kTxs ? (c ? 0u : 40u)
                                          : idx >= 0 && idx < 40 ? 0xC0DE0000u | (idx * 4u + c) : 0u;
                    v &= e.exports[0].val[c][l] == want;
                }
            good += v;
        }
        CHECK(good == 2);
    }

    // Results of several samples kept and mixed across components on the emulator (its MIMG result i is the first
    // address dword + i + 16 * number): group registers handed to later values only after their last read
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        const uint32_t in0 = m.input(S::Sem::kGeneric, 0), in1 = m.input(S::Sem::kGeneric, 1);
        const uint32_t o = m.output(S::Sem::kColor, 0), r0 = m.temp(), r1 = m.temp(), r2 = m.temp();
        m.sampler(0, S::TexTarget::k2D);
        m.sampler(1, S::TexTarget::k2DArray);
        S::Inst& t0 = m.emit(S::Op::kTex, S::rdst(r0), S::isrc(in0));
        t0.unit = 0, t0.target = S::TexTarget::k2D;
        S::Inst& t1 = m.emit(S::Op::kTex, S::rdst(r1), S::isrc(in1, S::swz(1, 0, 3, 2)));
        t1.unit = 1, t1.target = S::TexTarget::k2DArray;
        S::Inst& t2 = m.emit(S::Op::kTex, S::rdst(r2, 0x5), S::rsrc(r1, S::swz(3, 0, 1, 2)));
        t2.unit = 0, t2.target = S::TexTarget::k2D;
        m.emit(S::Op::kMad, S::rdst(r0), S::rsrc(r0, S::swz(3, 2, 1, 0)), S::rsrc(r1), S::rsrc(r2, S::swz(2, 2, 0, 0)));
        m.emit(S::Op::kMov, S::odst(o), S::rsrc(r0));
        GcnShaderProg pg;
        GcnPipeShader mt;
        GcnCgOpts co;
        co.exp_f32 = true;
        bool good = gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt, co);
        GcnEmu e;
        if (good) {
            e.code.assign(pg.code.data(), pg.code.data() + pg.count);
            e.mem.assign(0x4000, 0);
            e.s[0] = 0x200, e.s[2] = 0x100;
            for (int l = 0; l < 64; ++l)
                for (int c = 0; c < 4; ++c)
                    e.interp[0][c][l] = static_cast<float>(l + c) * 0.5f, e.interp[1][c][l] = static_cast<float>(l - 7 * c);
            good = e.run() && e.mimgs.size() == 3u;
        }
        const GcnEmu::Export* ex = nullptr;
        for (const auto& x : e.exports)
            if (x.target == 0) ex = &x;
        int lanes = 0;
        for (int l = 0; good && ex && l < 64; ++l) {
            float a[4], b[4], c[4];
            const float in1y = e.interp[1][1][l]; // first address dword of the array sample
            for (int k = 0; k < 4; ++k) a[k] = e.interp[0][0][l] + k, b[k] = in1y + k + 16, c[k] = 0;
            for (int k = 0; k < 4; k += 2) c[k] = b[3] + k + 32; // r2.xz from (r1.w, ...)
            bool ok = true;
            for (int k = 0; k < 4; ++k) {
                const float zz[4] = {c[2], c[2], c[0], c[0]};
                ok &= GcnEmu::f(ex->val[k][l]) == a[3 - k] * b[k] + zz[k];
            }
            lanes += ok;
            if (!ok && l == 3)
                for (int k = 0; k < 4; ++k)
                    std::printf("lane 3 comp %d: %g want %g\n", k, GcnEmu::f(ex->val[k][l]),
                                a[3 - k] * b[k] + (k < 2 ? c[2] : c[0]));
        }
        if (getenv("GCN_LIST") && good) std::printf("%s", gfx8_disasm(pg.code.data(), pg.count).c_str());
        CHECK(good && ex && lanes == 64);
    }

    // Raster state: point and line sizes (half sizes in 12.4), per-vertex sizes only with kPipeRsProgPointSize,
    // PROVOKING_VTX_LAST, line stipple with SWITCH_ON_EOP, point sprites (PT_SPRITE_TEX inputs), flat colours;
    // state without hardware support is refused by name
    {
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        const uint32_t vp = vm.input(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vp));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kColor, 0)), S::isrc(vp));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(vp));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPointSize)), S::isrc(vp));
        S::Module fm;
        fm.stage = S::Stage::kFragment;
        const uint32_t fc = fm.input(S::Sem::kColor, 0), fpc = fm.input(S::Sem::kPointCoord), fg = fm.input(S::Sem::kGeneric, 0);
        const uint32_t ft = fm.temp();
        fm.emit(S::Op::kAdd, S::rdst(ft), S::isrc(fc), S::isrc(fpc));
        fm.emit(S::Op::kAdd, S::odst(fm.output(S::Sem::kColor)), S::rsrc(ft), S::isrc(fg));
        auto* rvs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        auto* rfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, fm));
        CHECK(rvs && rfs && rvs->writes_point_size && rfs->num_params == 3u);
        abi::PipeCaps pc{};
        pipe_caps_hook(fb, pc);
        CHECK(pc.max_point_size == f32_bits(2048.0f) && pc.max_line_width == f32_bits(2048.0f));
        if (rvs && rfs) {
            P::State rs;
            rs.vs = reinterpret_cast<P::Shader*>(rvs), rs.fs = reinterpret_cast<P::Shader*>(rfs);
            rs.color[0] = c8, rs.ncolor = 1;
            rs.vb[0].mem = {0x20000, 4096}, rs.vb[0].stride = 16;
            rs.attrib[0] = {0u, 0u, P::PipeFmt::kR32G32B32A32Float, 0u}, rs.nattrib = 1;
            rs.rs.point_size = 4.5f, rs.rs.line_width = 3.0f;
            rs.rs.flags = abi::kPipeRsPointSprite | abi::kPipeRsFlatShade | abi::kPipeRsLineStipple;
            rs.rs.line_factor = 3, rs.rs.line_pattern = 0xF0F0;
            P::Draw rd;
            rd.count = 4, rd.prim = abi::PipePrim::kLineStrip;
            auto rg = [](const DrawRec& x, uint32_t k) {
                if (!x.reg.count(k)) std::printf("register 0x%x not written\n", k);
                return x.reg.count(k) ? x.reg.at(k) : 0xDEADBEEFu;
            };
            auto run = [&](const P::Draw& dd) {
                reset();
                const bool good = pipe_draw_supported_hook(fb, rs, dd) && pipe_draw_hook(fb, rs, dd);
                const std::vector<DrawRec> rr = parse();
                return good && rr.size() == 1u ? rr[0] : DrawRec{};
            };
            DrawRec a = run(rd);
            CHECK(a.reg.size() > 0u);
            if (a.reg.size()) {
                CHECK(rg(a, kCtxPaSuPointSize) == (36u | 36u << 16) && rg(a, kCtxPaSuPointMinmax) == (36u | 36u << 16) &&
                      rg(a, kCtxPaSuLineCntl) == 24u && !(rg(a, kCtxPaClVsOutCntl) & (1u << 16)));
                CHECK((rg(a, kCtxPaSuScModeCntl) & (1u << 19)) && !(rg(a, kCtxPaSuScModeCntl) & (1u << 16)));
                CHECK(rg(a, kCtxPaScLineStipple) == (0xF0F0u | 2u << 16 | 2u << 29) && rg(a, kCtxPaScModeCntl0) == 6u);
                const uint32_t ia = d->gen == GcnGen::kSi ? 0x2007Fu : 0x12007Fu;
                CHECK(rg(a, kCtxIaMultiVgtParam) == ia);
                // a context register on GFX6-8 (0xa2aa in amdgpu's gfx_7 headers), SET_CONTEXT_REG INDEX 1 from GFX7 on
                bool idx1 = false;
                for (size_t i = 0; i + 1 < g_ring.size(); ++i)
                    idx1 |= g_ring[i] == pm4_type3(kPm4SetContextReg, 2u) &&
                            (g_ring[i + 1] & 0xFFFFu) == (kCtxIaMultiVgtParam - kPm4ContextRegBase) >> 2 &&
                            (g_ring[i + 1] >> 28) == (d->gen == GcnGen::kSi ? 0u : 1u);
                CHECK(idx1 && !a.reg.count(0x30960u));
                CHECK(rg(a, kCtxSpiInterpControl0) == (1u | 2u | 2u << 2 | 3u << 5 | 1u << 11));
                // NUM_RECORDS: whole vertices of STRIDE on GFX6-7 ((4096 - 16) / 16 + 1), bytes on GFX8
                CHECK(rdu(ud64(a, kShSpiUserDataVs0) + 8u) == (d->gen == GcnGen::kVi ? 4096u : 256u));
                CHECK(rdu(ud64(a, kShSpiUserDataVs0) + kGcnVtxDivOff) == 0u);
                rs.vb[0].divisor = 3; // instanced: the divisor entry after the V#s
                const DrawRec ad = run(rd);
                rs.vb[0].divisor = 0;
                uint32_t dm[4];
                gcn_vtx_divisor(3u, dm);
                const uint64_t dt = ad.reg.size() ? ud64(ad, kShSpiUserDataVs0) + kGcnVtxDivOff : 0u;
                CHECK(dt && rdu(dt) == 1u && rdu(dt + 4) == dm[1] && rdu(dt + 8) == dm[2] && rdu(dt + 12) == dm[3]);
                rs.vb[0].stride = 20; // a last vertex in the 16 bytes after 204 whole strides: (4096 - 16) / 20 + 1
                const DrawRec a20 = run(rd);
                rs.vb[0].stride = 16;
                CHECK(a20.reg.size() && rdu(ud64(a20, kShSpiUserDataVs0) + 8u) == (d->gen == GcnGen::kVi ? 4096u : 205u));
                // colour: the VS colour export, FLAT_SHADE; point coordinate: PT_SPRITE_TEX; generic: no FLAT_SHADE
                uint32_t cn[3] = {};
                for (uint32_t k = 0; k < 3u; ++k) cn[k] = rg(a, kCtxSpiPsInputCntl0 + k * 4u);
                CHECK(cn[0] == (rvs->varyings[0].sem == S::Sem::kColor ? 0u : 1u) + (1u << 10) && cn[1] == 1u << 17 &&
                      !(cn[2] & (1u << 10)) && !(cn[2] & (1u << 17)));
            }
            // colour targets: drawn exactly for the formats pipe_fmt_caps renders
            {
                int bad = 0;
                const P::Surface c0 = rs.color[0];
                for (uint32_t i = 1; i < static_cast<uint32_t>(P::PipeFmt::kCount); ++i) {
                    const P::PipeFmt f = static_cast<P::PipeFmt>(i);
                    const P::FmtInfo& fi = P::fmt_info(f);
                    if (fi.kind == P::kDepth || fi.compressed) continue;
                    rs.color[0] = surf(f, 64, 64, 0x100000, fi.bytes);
                    const bool ok = pipe_draw_supported_hook(fb, rs, rd);
                    if (ok != ((pipe_fmt_caps_hook(fb, f) & abi::kFmtCapRender) != 0u))
                        std::printf("colour target %u: drawn %d\n", i, ok), ++bad;
                }
                rs.color[0] = c0;
                CHECK(bad == 0);
            }
            // lists restart the pattern per line; the vertex point size range with kPipeRsProgPointSize
            rd.prim = abi::PipePrim::kLines;
            rs.rs.flags = abi::kPipeRsLineStipple | abi::kPipeRsProgPointSize | abi::kPipeRsFlatFirst |
                          abi::kPipeRsPointSpriteLowerLeft;
            a = run(rd);
            CHECK(a.reg.size() > 0u);
            if (a.reg.size()) {
                CHECK((rg(a, kCtxPaScLineStipple) >> 29) == 1u && (rg(a, kCtxPaClVsOutCntl) & (1u << 16)) &&
                      rg(a, kCtxPaSuPointMinmax) == (8u | 16384u << 16) && !(rg(a, kCtxPaSuScModeCntl) & (1u << 19)));
                CHECK(rg(a, kCtxSpiInterpControl0) == (1u | 2u << 2 | 3u << 5 | 1u << 11 | 1u << 14) &&
                      !(rg(a, kCtxSpiPsInputCntl0) & (1u << 10)));
            }
            // points and triangles: no stipple, SWITCH_ON_EOP off
            rd.prim = abi::PipePrim::kTriangles, rd.count = 3;
            a = run(rd);
            CHECK(a.reg.size() > 0u && rg(a, kCtxPaScModeCntl0) == 2u &&
                  rg(a, kCtxIaMultiVgtParam) == 0x7Fu);
            // ... but triangles drawn as lines stipple
            rs.rs.poly_front = abi::PipePolyMode::kLine;
            a = run(rd);
            CHECK(a.reg.size() > 0u && rg(a, kCtxPaScModeCntl0) == 6u);
            // polygon offset per face by the mode it is drawn in (GL 3.3 section 3.6.4, sw_pipe), never lines and
            // points themselves: POLY_OFFSET_FRONT_ENABLE 11, BACK 12, PARA 13 (piglit general-polygon-mode-offset)
            {
                struct Off {
                    uint32_t flags;
                    abi::PipePolyMode front, back;
                    abi::PipePrim prim;
                    uint32_t want;
                };
                using M = abi::PipePolyMode;
                const Off offs[] = {
                    {abi::kPipeRsOffsetFill, M::kLine, M::kLine, abi::PipePrim::kTriangles, 0u},
                    {abi::kPipeRsOffsetFill, M::kFill, M::kLine, abi::PipePrim::kTriangles, 1u << 11},
                    {abi::kPipeRsOffsetFill, M::kLine, M::kFill, abi::PipePrim::kTriangles, 1u << 12},
                    {abi::kPipeRsOffsetLine, M::kLine, M::kFill, abi::PipePrim::kTriangles, 1u << 11},
                    {abi::kPipeRsOffsetPoint, M::kFill, M::kPoint, abi::PipePrim::kTriangles, 1u << 12},
                    {abi::kPipeRsOffsetFill | abi::kPipeRsOffsetLine, M::kFill, M::kLine, abi::PipePrim::kTriangles, 3u << 11},
                    {abi::kPipeRsOffsetLine | abi::kPipeRsOffsetPoint, M::kFill, M::kFill, abi::PipePrim::kLines, 0u},
                };
                const uint32_t f0 = rs.rs.flags;
                rs.rs.offset_factor = 1.0f, rs.rs.offset_units = 1.0f;
                int bad = 0;
                for (const Off& o : offs) {
                    rs.rs.flags = f0 | o.flags, rs.rs.poly_front = o.front, rs.rs.poly_back = o.back, rd.prim = o.prim;
                    rd.count = o.prim == abi::PipePrim::kLines ? 2u : 3u;
                    a = run(rd);
                    const uint32_t got = a.reg.size() ? rg(a, kCtxPaSuScModeCntl) & (7u << 11) : ~0u;
                    if (got != o.want) std::printf("offset flags %x modes %u/%u: %x, want %x\n", o.flags, unsigned(o.front),
                                                   unsigned(o.back), got, o.want), ++bad;
                }
                CHECK(bad == 0);
                rs.rs.flags = f0, rs.rs.offset_factor = rs.rs.offset_units = 0.0f, rd.prim = abi::PipePrim::kTriangles, rd.count = 3;
                rs.rs.poly_back = abi::PipePolyMode::kFill;
            }
            rs.rs.poly_front = abi::PipePolyMode::kFill;
            struct Refuse {
                uint32_t flag;
                abi::PipePrim prim;
                const char* why;
            };
            const Refuse refuse[] = {
                {abi::kPipeRsPointSmooth, abi::PipePrim::kTriangles, "smooth points"}, // back faces filled
                {abi::kPipeRsLineSmooth | abi::kPipeRsLineStipple, abi::PipePrim::kLineLoop, "stippled smooth line strips"},
            };
            rs.rs.poly_front = abi::PipePolyMode::kPoint;
            for (const Refuse& k : refuse) {
                rs.rs.flags = k.flag, rd.prim = k.prim;
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, k.why));
                if (!why(*d, k.why)) std::printf("refusal %s: %s\n", k.why, d->base.pipe_reason ? d->base.pipe_reason : "-");
            }
            // smooth points: the coverage variant of the fragment shader, also for polygons drawn as points
            for (const abi::PipePrim p : {abi::PipePrim::kPoints, abi::PipePrim::kTriangles}) {
                rs.rs.flags = abi::kPipeRsPointSmooth, rs.rs.poly_back = abi::PipePolyMode::kPoint, rd.prim = p;
                a = run(rd);
                const GcnPipeShader* pf = rfs->variants->point_fs ? fs_for_targets(d, rfs->variants->point_fs, rs, p) : nullptr;
                CHECK(a.reg.size() && pf && rg(a, kShSpiPgmLoPs) == static_cast<uint32_t>((d->vram_mc_base + pf->code_off) >> 8));
                CHECK(rg(a, kCtxSpiInterpControl0) & 2u); // drawn as sprites for the coverage, kPipeRsPointSprite or not
            }
            rs.rs.poly_front = rs.rs.poly_back = abi::PipePolyMode::kFill;
            // several viewports: a VS writing the index exports it in the misc vector's w (USE_VTX_VIEWPORT_INDX);
            // every index gets its transform, depth range and scissor, the screen scissor covers the target
            {
                S::Module mv;
                mv.stage = S::Stage::kVertex;
                const uint32_t mi = mv.input(S::Sem::kGeneric, 0);
                mv.emit(S::Op::kMov, S::odst(mv.output(S::Sem::kPosition)), S::isrc(mi));
                mv.emit(S::Op::kMov, S::odst(mv.output(S::Sem::kViewport, 0, 1), 1), S::msrc(mv.imm_u(2, 0, 0, 0)));
                auto* mvs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, mv));
                CHECK(mvs && mvs->writes_viewport && (pc.features2 & abi::kPipeFeat2MultiViewport));
                if (mvs) {
                    GcnShaderProg mp;
                    GcnPipeShader mm;
                    bool exp_w = gcn_compile_pipe_shader(GcnGen::kVi, mv, mp, mm);
                    GcnEmu e;
                    e.code.assign(mp.code.data(), mp.code.data() + mp.count);
                    e.mem.assign(0x10000, 0);
                    const uint8_t sw4[4] = {4, 5, 6, 7};
                    write_vsharp(reinterpret_cast<volatile uint32_t*>(&e.mem[0x100]), 0x1000, 16u, 0x1000, kGcnBufFmt32_32_32_32,
                                 kGcnBufNumFloat, sw4);
                    e.s[0] = 0x100;
                    e.fmt_io = cs_fmt;
                    exp_w = exp_w && e.run();
                    const GcnEmu::Export* misc = nullptr;
                    for (const GcnEmu::Export& x : e.exports)
                        if (x.target == 13u) misc = &x;
                    CHECK(exp_w && misc && misc->en == 0x8u && misc->val[3][0] == 2u);
                    P::State ms = rs;
                    ms.vs = reinterpret_cast<P::Shader*>(mvs), ms.rs.flags = 0u, ms.views = 3;
                    ms.vp = {0, 0, 64, 32, 0, 1};
                    ms.more_views[0].vp = {10, 20, 30, 40, 0.25f, 0.5f};
                    ms.more_views[1].vp = {1, 2, 8, 6, 0, 1};
                    ms.more_views[1].scissor_en = true, ms.more_views[1].scissor = {4, 5, 10, 20};
                    ms.rs.flags = abi::kPipeRsDepthClamp;
                    rd.prim = abi::PipePrim::kTriangles, rd.count = 3;
                    reset();
                    const bool good = pipe_draw_supported_hook(fb, ms, rd) && pipe_draw_hook(fb, ms, rd);
                    const std::vector<DrawRec> rr = parse();
                    a = good && rr.size() == 1u ? rr[0] : DrawRec{};
                    CHECK(a.reg.size() && (rg(a, kCtxPaClVsOutCntl) & (1u << 19 | 1u << 21)) == (1u << 19 | 1u << 21) &&
                          rg(a, kCtxPaClVportXscale0 + 0x18u) == f32_bits(15.0f) && rg(a, kCtxPaClVportXscale0 + 0x18u + 4u) == f32_bits(25.0f) &&
                          rg(a, kCtxPaClVportXscale0 + 0x30u + 12u) == f32_bits(5.0f) &&
                          rg(a, kCtxPaScVportZmin0 + 8u) == f32_bits(0.25f) && rg(a, kCtxPaScVportZmin0 + 12u) == f32_bits(0.5f) &&
                          rg(a, kCtxPaScVportScissor0Tl + 16u) == (4u | 5u << 16 | 1u << 31) &&
                          rg(a, kCtxPaScVportScissor0Tl + 20u) == (14u | 25u << 16) &&
                          rg(a, kCtxPaScScreenScissorTl) == 0u && rg(a, kCtxPaScScreenScissorBr) == (64u | 32u << 16));
                    // a VS without the index: viewport 0 only
                    ms.vs = rs.vs;
                    reset();
                    CHECK(pipe_draw_supported_hook(fb, ms, rd) && pipe_draw_hook(fb, ms, rd) && parse().size() == 1u &&
                          !(parse()[0].reg.count(kCtxPaClVportXscale0 + 0x18u)));
                    pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(mvs));
                }
            }
            // ... only where they apply
            rs.rs.flags = abi::kPipeRsPolyStipple | abi::kPipeRsPointSmooth, rd.prim = abi::PipePrim::kLines;
            CHECK(pipe_draw_supported_hook(fb, rs, rd));
            rs.rs.flags = abi::kPipeRsLineSmooth, rd.prim = abi::PipePrim::kTriangles;
            CHECK(pipe_draw_supported_hook(fb, rs, rd));
            // the colour clamp: unorm targets clamp anyway, float ones take a clamping variant
            rs.rs.flags = abi::kPipeRsClampFragColor;
            CHECK(pipe_draw_supported_hook(fb, rs, rd) && fs_for_targets(d, rfs, rs, rd.prim) == rfs);
            rs.color[0] = surf(P::PipeFmt::kR16G16B16A16Float, 64, 32, 0x600000, 8);
            const GcnPipeShader* cv = fs_for_targets(d, rfs, rs, rd.prim);
            CHECK(pipe_draw_supported_hook(fb, rs, rd) && cv && cv != rfs && cv->clamp_mask == 1u && !cv->raster);
            // FragCoord.y rows in s4 (offset) and s5 (scale): down from the top, up from the bottom or coord_row
            {
                const float want[3][2] = {{-0.0f, 1.0f}, {32.0f, -1.0f}, {20.0f, -1.0f}};
                int good = 0;
                for (uint32_t k = 0; k < 3u; ++k) {
                    rs.rs.flags = k ? abi::kPipeRsFragCoordLowerLeft : 0u, rs.rs.coord_row = k == 2u ? 20u : abi::kPipeNone;
                    a = run(rd);
                    if (a.reg.size())
                        good += a.reg.at(kShSpiUserDataPs0 + 16u) == GcnEmu::u(want[k][0]) &&
                                a.reg.at(kShSpiUserDataPs0 + 20u) == GcnEmu::u(want[k][1]);
                }
                CHECK(good == 3);
                rs.rs.flags = 0u, rs.rs.coord_row = abi::kPipeNone;
            }
            // dual-source blending: a variant exporting the second colour to MRT1 in target 0's format, CB_BLEND1
            // ENABLE only (radeonsi), SRC1 factors 15..18
            {
                S::Module dm;
                dm.stage = S::Stage::kFragment;
                const uint32_t dg = dm.input(S::Sem::kGeneric, 0);
                dm.emit(S::Op::kMov, S::odst(dm.output(S::Sem::kColor, 0)), S::isrc(dg));
                dm.emit(S::Op::kMov, S::odst(dm.output(S::Sem::kColor1, 0)), S::isrc(dg));
                auto* dfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, dm));
                CHECK(dfs && dfs->writes_color1 && !dfs->dual_src && dfs->mrt_mask == 1u);
                P::Shader* const keep = rs.fs;
                rs.fs = reinterpret_cast<P::Shader*>(dfs), rd.prim = abi::PipePrim::kTriangles, rs.rs.flags = 0u;
                P::Blend& b0 = rs.blend[0];
                b0.enable = true, b0.src_rgb = abi::PipeBlendFactor::kSrc1Color, b0.dst_rgb = abi::PipeBlendFactor::kOneMinusSrc1Color;
                b0.src_a = abi::PipeBlendFactor::kSrc1Alpha, b0.dst_a = abi::PipeBlendFactor::kOneMinusSrc1Alpha;
                const GcnPipeShader* dv = dfs ? fs_for_targets(d, dfs, rs, rd.prim) : nullptr;
                CHECK(dv && dv->dual_src && dv->mrt_mask == 3u && (dv->col_fmt >> 4 & 0xFu) == (dv->col_fmt & 0xFu));
                a = run(rd);
                CHECK(a.reg.size() && rg(a, kCtxCbBlend0Control) == (15u | 16u << 8 | 17u << 16 | 18u << 24 | 3u << 29) &&
                      rg(a, kCtxCbBlend0Control + 4u) == 1u << 30 && (rg(a, kCtxCbShaderMask) & 0xFFu) == 0xFFu &&
                      (rg(a, kCtxSpiShaderColFormat) >> 4 & 0xFu) == (rg(a, kCtxSpiShaderColFormat) & 0xFu));
                // MIN and MAX ignore the factors: no second colour
                b0.eq_rgb = b0.eq_a = abi::PipeBlendEq::kMax;
                CHECK(dfs && fs_for_targets(d, dfs, rs, rd.prim) == dfs);
                a = run(rd);
                CHECK(a.reg.size() && rg(a, kCtxCbBlend0Control) == (1u | 3u << 5 | 1u << 8 | 1u << 16 | 3u << 21 | 1u << 24 | 3u << 29) &&
                      rg(a, kCtxCbBlend0Control + 4u) == 0u);
                b0.eq_rgb = b0.eq_a = abi::PipeBlendEq::kAdd;
                // no second colour written: colour 0 stands in for it in MRT1 (as gpu::sw); refused: a second target,
                // second-colour factors on target 1
                rs.fs = keep;
                const GcnPipeShader* kv = fs_for_targets(d, gcn_sh(keep), rs, rd.prim);
                CHECK(pipe_draw_supported_hook(fb, rs, rd) && kv && kv->dual_src && !kv->writes_color1 && kv->mrt_mask == 3u);
                rs.fs = reinterpret_cast<P::Shader*>(dfs), rs.color[1] = c8, rs.ncolor = 2;
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "dual-source blending with several targets"));
                rs.blend[1] = b0, b0 = P::Blend{};
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "dual-source blending on target", 1));
                rs.blend[1] = P::Blend{}, rs.color[1] = P::Surface{}, rs.ncolor = 1, rs.fs = keep;
                if (dfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(dfs));
            }
            // stream output: a VS variant with SO_EN and the buffer bases, VGT configuration around the draw,
            // the start from the packet or appending from the position slot that the end stores
            {
                static uint64_t bump; // the position slots: a query page at 8 MiB, given back below
                bump = 8u << 20;
                fb->vram_take = [](FbDev*, uint64_t bytes, uint64_t, uint64_t& off) { return off = bump, bump += bytes, true; };
                fb->vram_give = [](FbDev*, uint64_t, uint64_t) {};
                const P::StreamDecl sd[1] = {{S::Sem::kGeneric, 0, 0, 4, 1, 0}}, sd0[1] = {{S::Sem::kGeneric, 0, 0, 4, 0, 0}};
                rs.so.nbuf = 2, rs.so.ndecl = 1, rs.so.decl = sd;
                rs.so.buf[0] = {{0x30000, 4096}, 16}, rs.so.buf[1] = {{0x40000, 1024}, 32};
                rd.prim = abi::PipePrim::kTriangles, rs.rs.flags = abi::kPipeRsDiscard;
                auto updates = [] {
                    std::vector<std::vector<uint32_t>> u;
                    for (size_t i = 0; i < g_ring.size();) {
                        const uint32_t h = g_ring[i];
                        if ((h & 0xFFFF0000u) == 0xDEAD0000u) { ++i; continue; }
                        const uint32_t n = ((h >> 16) & 0x3FFFu) + 1u;
                        if (((h >> 8) & 0xFFu) == kPm4StrmoutBufferUpdate) u.emplace_back(&g_ring[i + 1], &g_ring[i + 1 + n]);
                        i += 1u + n;
                    }
                    return u;
                };
                rs.so.append = true; // nothing written there yet
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "stream output appended to nothing"));
                rs.so.append = false;
                a = run(rd);
                auto u = updates();
                const GcnPipeShader* sv = vs_for_stream(d, rvs, rs);
                CHECK(sv && sv != rvs && sv->so_nbuf == 2u && vs_for_stream(d, rvs, rs) == sv);
                CHECK(a.reg.size() && rg(a, kCtxVgtStrmoutConfig) == 0xFu && rg(a, kCtxVgtStrmoutConfig + 4u) == 3u &&
                      rg(a, kCtxVgtStrmoutBufferSize0) == 1024u && rg(a, kCtxVgtStrmoutBufferSize0 + 4u) == 4u &&
                      rg(a, kCtxVgtStrmoutBufferSize0 + 16u) == 256u && rg(a, kCtxVgtStrmoutBufferSize0 + 20u) == 8u &&
                      (rg(a, kShSpiPgmLoVs + 12u) >> 8 & 0x1Fu) == 0x13u && (rg(a, kCtxPaClClipCntl) & 1u << 22));
                uint64_t slot[2] = {};
                CHECK(u.size() == 4u && u[0].size() == 5u && u[0][0] == (1u << 7) && u[0][3] == 0u &&
                      u[1][0] == (1u << 8 | 1u << 7) && u[2][0] == (1u << 7 | 3u << 1 | 1u) && u[3][0] == (1u << 8 | 1u << 7 | 3u << 1 | 1u));
                if (u.size() == 4u)
                    for (uint32_t b = 0; b < 2u; ++b) slot[b] = u[2u + b][1] | uint64_t{u[2u + b][2]} << 32;
                CHECK(slot[0] && slot[1] && slot[0] != slot[1]);
                rs.so.append = true;
                a = run(rd);
                u = updates();
                CHECK(u.size() == 4u && u[0][0] == (1u << 7 | 2u << 1) && (u[0][3] | uint64_t{u[0][4]} << 32) == slot[0] &&
                      u[1][0] == (1u << 8 | 1u << 7 | 2u << 1) && (u[1][3] | uint64_t{u[1][4]} << 32) == slot[1]);
                // a new range at an overlapping start reuses the slot; freed memory forgets it
                rs.so.append = false, rs.so.buf[0].mem = {0x30100, 2048};
                a = run(rd);
                u = updates();
                CHECK(u.size() == 4u && (u[2][1] | uint64_t{u[2][2]} << 32) == slot[0]);
                // one range over both: the second slot returns after an EOP fence
                rs.so.nbuf = 1, rs.so.buf[0].mem = {0x30000, 0x10400}, rs.so.decl = sd0;
                const size_t orph = d->qorphans.size();
                a = run(rd);
                u = updates();
                CHECK(a.reg.size() && d->so_pos.size() == 1u && d->qorphans.size() == orph + 1u && u.size() == 2u &&
                      (u[1][1] | uint64_t{u[1][2]} << 32) == slot[0]);
                query_gpu(); // EOP writes the fence: the next slot_alloc frees it
                rs.so.nbuf = 2, rs.so.buf[0].mem = {0x30100, 2048}, rs.so.decl = sd;
                rs.so.buf[1].mem = {0x30200, 64};
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "stream output buffers overlapping", 1));
                rs.so.buf[1].mem = {0x40000, 1024};
                a = run(rd);
                CHECK(a.reg.size() && d->so_pos.size() == 2u && d->qorphans.size() == orph);
                hw_vram_free_hook(fb, 0x30000, 8192);
                rs.so.append = true;
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "stream output appended to nothing"));
                rs.so.append = false;
                rd.prim = abi::PipePrim::kQuads;
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "stream output primitive", pipe_ev(rd.prim)));
                rd.prim = abi::PipePrim::kTriangles, rs.so.buf[1].stride = 30;
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "stream output buffer", 1));
                // GL moves the range every draw: the least recently drawn beyond 64 positions go after a fence
                rs.so.nbuf = 1, rs.so.decl = sd0;
                const size_t orph0 = d->qorphans.size();
                int drawn = 0;
                for (uint32_t k = 0; k < 70u; ++k) {
                    rs.so.buf[0].mem = {0x50000 + k * 256u, 256};
                    reset(), g_qpos = 0;
                    drawn += pipe_draw_supported_hook(fb, rs, rd) && pipe_draw_hook(fb, rs, rd);
                    query_gpu(); // the fences of evicted positions
                }
                CHECK(drawn == 70 && d->so_pos.size() == 64u && d->qorphans.size() <= orph0 + 1u); // passed fences free them
                rs.so.append = true;
                CHECK(pipe_draw_supported_hook(fb, rs, rd)); // the last range
                rs.so.buf[0].mem = {0x50000, 256};
                CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "stream output appended to nothing"));
                rs.so.append = false, rs.so.decl = sd;
                hw_vram_free_hook(fb, 0x50000, 70u * 256u);
                {
                    GcnQSlot t; // frees the orphans whose fence passed
                    CHECK(slot_alloc(d, t));
                    (void)d->qfree.push(t.off);
                }
                hw_vram_free_hook(fb, 0x40000, 1024);
                CHECK(d->qorphans.empty() && d->so_pos.empty() && query_pages_release(d) && d->qpages.empty());
                fb->vram_take = nullptr, fb->vram_give = nullptr;
                rs.so = P::StreamOut{}, rs.rs.flags = 0u;
                a = run(rd);
                CHECK(a.reg.size() && !(rg(a, kShSpiPgmLoVs + 12u) >> 12 & 1u) && !(rg(a, kCtxPaClClipCntl) & 1u << 22) &&
                      updates().empty());
            }
            // tessellation: the vertex shader as LS, the control shader as HS, the evaluation shader in the VS stage;
            // the rings once, VGT_LS_HS_CONFIG with index 2 from GFX7 on, VGT_TF_PARAM of the TES; tess 0 refuses
            {
                static uint64_t tbump;
                tbump = 12u << 20;
                fb->vram_take = [](FbDev*, uint64_t bytes, uint64_t, uint64_t& off) { return off = tbump, tbump += bytes, true; };
                fb->vram_give = [](FbDev*, uint64_t, uint64_t) {};
                S::Module cm;
                cm.stage = S::Stage::kTessCtrl, cm.patch_vertices = 3;
                const uint32_t ci = cm.input(S::Sem::kGeneric, 0), cinv = cm.input(S::Sem::kInvocationId, 0, S::Interp::kFlat, 1);
                const uint32_t co = cm.output(S::Sem::kGeneric, 0), coo = cm.output(S::Sem::kTessOuter), cio = cm.output(S::Sem::kTessInner, 0, 3);
                const uint32_t ct = cm.temp();
                cm.emit(S::Op::kMov, S::rdst(ct, 1), S::isrc(cinv));
                S::Src crel = S::gsrc(0, ci);
                crel.rel = ct, crel.rel_comp = 0;
                cm.emit(S::Op::kMov, S::odst(co), crel);
                cm.emit(S::Op::kMov, S::odst(coo), S::msrc(cm.imm_f(4, 4, 4, 4)));
                cm.emit(S::Op::kMov, S::odst(cio, 3), S::msrc(cm.imm_f(4, 4, 4, 4)));
                cm.emit(S::Op::kRet);
                S::Module em;
                em.stage = S::Stage::kTessEval, em.domain = S::Domain::kQuads, em.spacing = S::Spacing::kFractionalOdd;
                const uint32_t etc = em.input(S::Sem::kTessCoord, 0, S::Interp::kSmooth, 3), eg = em.input(S::Sem::kGeneric, 0);
                const uint32_t et = em.temp();
                em.emit(S::Op::kMad, S::rdst(et), S::gsrc(0, eg), S::isrc(etc, S::swz(0, 0, 0, 0)), S::gsrc(2, eg));
                em.emit(S::Op::kMov, S::odst(em.output(S::Sem::kPosition)), S::rsrc(et));
                em.emit(S::Op::kMov, S::odst(em.output(S::Sem::kColor, 0)), S::rsrc(et));
                em.emit(S::Op::kMov, S::odst(em.output(S::Sem::kGeneric, 0)), S::rsrc(et));
                em.emit(S::Op::kRet);
                auto* tcs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, cm));
                auto* tes = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, em));
                CHECK(tcs && tes && tcs->tio && tes->tio && tcs->tio->vtx.size() == 1u && tes->tio->vtx.size() == 1u &&
                      tes->tio->patch.empty() && tes->tio->domain == S::Domain::kQuads);
                if (tcs && tes) {
                    rs.tcs = reinterpret_cast<P::Shader*>(tcs), rs.tes = reinterpret_cast<P::Shader*>(tes), rs.patch_vertices = 4;
                    P::Draw td;
                    td.prim = abi::PipePrim::kPatches, td.count = 8;
                    a = run(td);
                    const GcnPipeShader* ls = ls_for(d, rvs, *tcs->tio);
                    const GcnPipeShader* hs = hs_for(d, tcs, *tes->tio);
                    CHECK(a.reg.size() && ls && ls->ls && hs && hs->hs && hs->hs_out_cp == 3u && ls_for(d, rvs, *tcs->tio) == ls &&
                          hs_for(d, tcs, *tes->tio) == hs && hs->tess_vtx_slots == 1u && hs->tess_patch_slots == 0u);
                    if (a.reg.size() && ls && hs) {
                        TessLayout tl;
                        CHECK(tess_layout(d, hs, 4u, false, tl) && tl.patches >= 1u && tl.patches <= 64u);
                        const bool si = d->gen == GcnGen::kSi;
                        CHECK(rg(a, kCtxVgtShaderStagesEn) == (1u | 1u << 2 | 1u << 6 | 1u << 8) &&
                              rg(a, kCtxVgtLsHsConfig) == (tl.patches | 4u << 8 | 3u << 14) &&
                              rg(a, kCtxVgtTfParam) == (2u | 2u << 2 | 2u << 5) &&
                              rg(a, kCtxVgtHosMaxTessLevel) == f32_bits(64.0f) && rg(a, kCtxVgtHosMaxTessLevel + 4u) == 0u &&
                              a.prim == kVgtPrimPatch &&
                              (rg(a, kCtxIaMultiVgtParam) & 0xFFu) == tl.patches - 1u);
                        bool idx2 = false; // SET_CONTEXT_REG INDEX 2 for VGT_LS_HS_CONFIG on GFX7 and later
                        for (size_t i = 0; i + 1 < g_ring.size(); ++i)
                            idx2 |= g_ring[i] == pm4_type3(kPm4SetContextReg, 2u) &&
                                    (g_ring[i + 1] & 0xFFFFu) == (kCtxVgtLsHsConfig - kPm4ContextRegBase) >> 2 &&
                                    (g_ring[i + 1] >> 28) == (si ? 0u : 2u);
                        CHECK(idx2);
                        const uint32_t rsz = si ? kCfgVgtTfRingSizeSi : kUcVgtTfRingSize;
                        const uint64_t tf = d->vram_mc_base + d->tess_off + d->tess_bytes;
                        CHECK(d->tess_bytes && d->tf_bytes && !d->tess_rings_dirty && rg(a, rsz) == d->tf_bytes / 4u &&
                              rg(a, si ? kCfgVgtTfMemoryBaseSi : kUcVgtTfRingSize + 8u) == static_cast<uint32_t>(tf >> 8));
                        const uint64_t lmc = d->vram_mc_base + ls->code_off, hmc = d->vram_mc_base + hs->code_off,
                                       emc = d->vram_mc_base + tes->code_off;
                        const uint32_t gran = si ? 256u : 512u;
                        CHECK(rg(a, kShSpiPgmLoLs) == static_cast<uint32_t>(lmc >> 8) && rg(a, kShSpiPgmLoHs) == static_cast<uint32_t>(hmc >> 8) &&
                              rg(a, kShSpiPgmLoVs) == static_cast<uint32_t>(emc >> 8));
                        CHECK((rg(a, kShSpiPgmRsrc2Ls) >> 7 & 0x1FFu) == (tl.lds + gran - 1u) / gran &&
                              (rg(a, kShSpiPgmLoLs + 8u) >> 24 & 3u) == 2u); // INSTANCE_ID for the attribute divisors
                        CHECK(
                              (rg(a, kShSpiPgmLoHs + 12u) >> 1 & 0x1Fu) == kGcnHsUserSgprs && (rg(a, kShSpiPgmLoHs + 12u) >> 7 & 1u) &&
                              (rg(a, kShSpiPgmLoVs + 12u) >> 1 & 0x1Fu) == kGcnTesUserSgprs && (rg(a, kShSpiPgmLoVs + 12u) >> 7 & 1u) &&
                              (rg(a, kShSpiPgmLoVs + 8u) >> 24 & 3u) == 2u);
                        // the HS layout SGPRs and tables: the offchip and TF V#s, the TES's offchip V#
                        for (uint32_t k = 0; k < 6u; ++k) CHECK(rg(a, kShSpiUserDataHs0 + 24u + 4u * k) == tl.hs[k]);
                        for (uint32_t k = 0; k < 4u; ++k) CHECK(rg(a, kShSpiUserDataVs0 + 24u + 4u * k) == tl.tes[k]);
                        const uint64_t ht = ud64(a, kShSpiUserDataHs0), vt = ud64(a, kShSpiUserDataVs0);
                        const uint64_t oc = d->vram_mc_base + d->tess_off;
                        CHECK(vsharp_base(ht) == oc && rdu(ht + 8u) == d->tess_bytes && vsharp_base(ht + 16u) == tf &&
                              rdu(ht + 24u) == d->tf_bytes && vsharp_base(vt + kGcnVtxTessOff) == oc);
                        // the LS has the vertex shader's attributes
                        CHECK(vsharp_base(ud64(a, kShSpiUserDataLs0)) == d->vram_mc_base + 0x20000u);
                        uint32_t last_stages = 0xDEADu;
                        for (size_t i = 0; i + 2 < g_ring.size(); ++i)
                            if (g_ring[i] == pm4_type3(kPm4SetContextReg, 2u) &&
                                g_ring[i + 1] == (kCtxVgtShaderStagesEn - kPm4ContextRegBase) >> 2)
                                last_stages = g_ring[i + 2];
                        CHECK(last_stages == 0u);
                    }
                    a = run(td); // the rings go out once
                    CHECK(a.reg.size() && !a.reg.count(d->gen == GcnGen::kSi ? kCfgVgtTfRingSizeSi : kUcVgtTfRingSize));
                    td.prim = abi::PipePrim::kTriangles;
                    CHECK(!pipe_draw_supported_hook(fb, rs, td) && why(*d, "tessellation of", pipe_ev(td.prim)));
                    td.prim = abi::PipePrim::kPatches, rs.patch_vertices = 0;
                    CHECK(!pipe_draw_supported_hook(fb, rs, td) && why(*d, "tessellation layout", 0));
                    rs.patch_vertices = 4;
                    CHECK(hw_set_hook(fb, "tess", 4, 0) && !pipe_draw_supported_hook(fb, rs, td) && why(*d, "tessellation switched off"));
                    CHECK(hw_set_hook(fb, "tess", 4, 1) && pipe_draw_supported_hook(fb, rs, td));
                    // smoothing after the tessellator follows its primitives: filled triangles draw, the quads and
                    // circle variants are not built for them, lines and points of polygon modes refuse
                    rs.rs.flags = abi::kPipeRsLineSmooth | abi::kPipeRsPointSmooth;
                    CHECK(pipe_draw_supported_hook(fb, rs, td));
                    rs.rs.poly_front = abi::PipePolyMode::kLine;
                    CHECK(!pipe_draw_supported_hook(fb, rs, td) && why(*d, "smooth lines"));
                    rs.rs.poly_front = abi::PipePolyMode::kPoint;
                    CHECK(!pipe_draw_supported_hook(fb, rs, td) && why(*d, "smooth points"));
                    rs.rs.poly_front = abi::PipePolyMode::kFill, rs.rs.flags = 0u;
                    // an evaluation shader selecting the viewport: USE_VTX_VIEWPORT_INDX and every viewport's registers
                    S::Module ev;
                    ev.stage = S::Stage::kTessEval, ev.domain = S::Domain::kQuads, ev.spacing = S::Spacing::kFractionalOdd;
                    const uint32_t evc = ev.input(S::Sem::kTessCoord, 0, S::Interp::kSmooth, 3), evg = ev.input(S::Sem::kGeneric, 0);
                    const uint32_t evp = ev.output(S::Sem::kViewport, 0, 1), evt = ev.temp();
                    ev.emit(S::Op::kMad, S::rdst(evt), S::gsrc(0, evg), S::isrc(evc, S::swz(0, 0, 0, 0)), S::gsrc(2, evg));
                    ev.emit(S::Op::kMov, S::odst(ev.output(S::Sem::kPosition)), S::rsrc(evt));
                    ev.emit(S::Op::kMov, S::odst(ev.output(S::Sem::kColor, 0)), S::rsrc(evt));
                    ev.emit(S::Op::kMov, S::odst(ev.output(S::Sem::kGeneric, 0)), S::rsrc(evt));
                    ev.emit(S::Op::kMov, S::odst(evp, 1), S::msrc(ev.imm_u(1, 0, 0, 0)));
                    ev.emit(S::Op::kRet);
                    auto* tev = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, ev));
                    CHECK(tev && tev->tio);
                    if (tev && tev->tio) {
                        rs.tes = reinterpret_cast<P::Shader*>(tev), rs.views = 2;
                        rs.more_views[0].vp = {10, 20, 30, 40, 0.25f, 0.5f};
                        a = run(td);
                        const GcnPipeShader* tvs = vs_for_stream(d, tev, rs, nullptr, false, false);
                        CHECK(a.reg.size() && tvs && tvs->writes_viewport && (rg(a, kCtxPaClVsOutCntl) & 1u << 19) &&
                              rg(a, kCtxPaClVportXscale0 + 0x18u) == f32_bits(15.0f));
                        rs.tes = reinterpret_cast<P::Shader*>(tes), rs.views = 1;
                        pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(tev));
                    }
                    rs.tcs = rs.tes = nullptr, rs.patch_vertices = 0;
                    CHECK(!pipe_draw_supported_hook(fb, rs, td) && why(*d, "patches without tessellation"));
                }
                if (tcs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(tcs));
                if (tes) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(tes));
                tess_rings_release(d);
                fb->vram_take = nullptr, fb->vram_give = nullptr;
            }
            // geometry shader: the vertex shader as ES storing what the GS reads, the GS between the rings, its copy
            // shader in the VS stage feeding the FS; the VGT goes back to VS and PS after the draw
            {
                static uint64_t gbump;
                gbump = 8u << 20; // the rings of 4 SEs and a query page within the 16 MiB
                fb->vram_take = [](FbDev*, uint64_t bytes, uint64_t, uint64_t& off) { return off = gbump, gbump += bytes, true; };
                fb->vram_give = [](FbDev*, uint64_t, uint64_t) {};
                // smooth lines: the quads of a line geometry shader of the vertex shader (core/util/prim_aa.h)
                // and the coverage variant of the fragment shader, line_aa_params() in GS buffer 0 and the
                // variant's buffer; no hardware stipple, a second draw takes the same shaders
                {
                    const P::Draw keep_d = rd;
                    rs.gs = nullptr, rd.prim = abi::PipePrim::kLines, rd.count = 4;
                    rs.rs.flags = abi::kPipeRsLineSmooth | abi::kPipeRsLineStipple | abi::kPipeRsFlatShade;
                    rs.vp.w = 64.0f, rs.vp.h = 32.0f;
                    a = run(rd);
                    const GcnPsVariants &vv = *rvs->variants, &fv = *rfs->variants;
                    CHECK(a.reg.size() && vv.line_gs.size() == 1u && fv.line_fs && fv.line_cb == 0u);
                    if (a.reg.size() && vv.line_gs.size() == 1u && fv.line_fs) {
                        const GcnPipeShader *lg = vv.line_gs[0].gs, *lf = fs_for_targets(d, fv.line_fs, *d->aa_st, rd.prim);
                        CHECK(lf && rg(a, kCtxVgtShaderStagesEn) == 0xB0u && rg(a, kCtxVgtGsOutPrimType) == 2u &&
                              rg(a, kCtxVgtGsMaxVertOut) == 4u && rg(a, kCtxPaScModeCntl0) == 2u &&
                              rg(a, kShSpiPgmLoGs) == static_cast<uint32_t>((d->vram_mc_base + lg->code_off) >> 8) &&
                              rg(a, kShSpiPgmLoPs) == static_cast<uint32_t>((d->vram_mc_base + lf->code_off) >> 8));
                        // the colour is flat: one value for the quad, from the provoking vertex in the GS
                        CHECK(vv.line_gs[0].key == 1u << 1 && !(rg(a, kCtxSpiPsInputCntl0) & (1u << 10)));
                        uint32_t pl = 99u, got = 99u;
                        for (uint32_t k = 0; k < lg->gsi->copy->num_params; ++k)
                            if (lg->gsi->copy->varyings[k].index == gpu::core::util::kLineVarying) pl = k;
                        for (uint32_t k = 0; lf && k < lf->num_params; ++k)
                            if (lf->varyings[k].index == gpu::core::util::kLineVarying) got = rg(a, kCtxSpiPsInputCntl0 + k * 4u) & 0x1Fu;
                        uint32_t lw[8];
                        gpu::core::util::line_aa_params(64.0f, 32.0f, 3.0f, true, 3, 0xF0F0, lw);
                        const uint64_t gcb = vsharp_base(ud64(a, kShSpiUserDataGs0 + 8u)), fcb = vsharp_base(ud64(a, kShSpiUserDataPs0 + 8u));
                        bool same = true;
                        for (uint32_t k = 0; k < 8u; ++k) same = same && rdu(gcb + 4u * k) == lw[k] && rdu(fcb + 4u * k) == lw[k];
                        CHECK(pl < 99u && got == pl && same);
                    }
                    a = run(rd);
                    CHECK(a.reg.size() && rvs->variants->line_gs.size() == 1u);
                    // flat colours from the first vertex: another geometry shader
                    rs.rs.flags = abi::kPipeRsLineSmooth | abi::kPipeRsFlatShade | abi::kPipeRsFlatFirst, rd.prim = abi::PipePrim::kLineLoop;
                    a = run(rd);
                    CHECK(a.reg.size() && rvs->variants->line_gs.size() == 2u && rvs->variants->line_gs[1].key == (1u << 1 | 1ull << 63));
                    // refused: stippled strips, after a geometry shader; multisampling draws them as lines
                    rs.rs.flags |= abi::kPipeRsLineStipple;
                    CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "stippled smooth line strips"));
                    rs.rs.flags &= ~abi::kPipeRsLineStipple, rs.gs = rs.vs;
                    CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "smooth lines after a geometry or tessellation shader"));
                    rs.gs = nullptr;
                    rs.color[0].samples = 4, rs.rs.flags |= abi::kPipeRsMultisample;
                    CHECK(!aa_lines(rs, rd) && !raster_refusal(rs, rd.prim, rfs));
                    rs.color[0].samples = 1, rs.rs.flags = abi::kPipeRsLineSmooth;
                    // the shared decisions (line_aa_draw): no coverage on integer targets, nothing under rasterizer discard
                    const P::PipeFmt f0 = rs.color[0].fmt;
                    rs.color[0].fmt = P::PipeFmt::kR8G8B8A8Uint;
                    CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "smooth lines on integer targets"));
                    rs.color[0].fmt = f0, rs.rs.flags |= abi::kPipeRsDiscard;
                    CHECK(!aa_lines(rs, rd) && !raster_refusal(rs, rd.prim, rfs));
                    rs.rs.flags = 0u, rd = keep_d;
                    gs_rings_release(d);
                    gbump = 8u << 20;
                }
                // a geometry shader that reads no input (piglit gs-conditional-emit, vksuite geometry-rows): the ES
                // still gets a vertex of one vec4 in the ESGS ring, never VGT_ESGS_RING_ITEMSIZE 0 (hung the Kabini)
                {
                    S::Module nm;
                    nm.stage = S::Stage::kGeometry, nm.gs_in = S::GsPrim::kPoints, nm.gs_out = S::GsPrim::kTriangles;
                    nm.gs_max_vertices = 4;
                    const uint32_t np = nm.output(S::Sem::kPosition);
                    nm.emit(S::Op::kMov, S::odst(np), S::msrc(nm.imm_f(0.0f, 0.0f, 0.0f, 1.0f)));
                    nm.emit(S::Op::kEmit);
                    nm.emit(S::Op::kRet);
                    auto* ngs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, nm));
                    CHECK(ngs && ngs->esgs_slots == 1u);
                    if (ngs) {
                        const P::Draw keep = rd;
                        rs.gs = reinterpret_cast<P::Shader*>(ngs), rd.prim = abi::PipePrim::kPoints, rs.rs.flags = 0u;
                        a = run(rd);
                        CHECK(a.reg.size() && rg(a, kCtxVgtEsgsRingItemsize) == 4u);
                        rs.gs = nullptr, rd = keep;
                    }
                }
                S::Module gm;
                gm.stage = S::Stage::kGeometry, gm.gs_in = S::GsPrim::kTriangles, gm.gs_out = S::GsPrim::kTriangles;
                gm.gs_max_vertices = 3, gm.gs_invocations = 2;
                const uint32_t ipos = gm.input(S::Sem::kPosition), ig = gm.input(S::Sem::kGeneric, 0);
                const uint32_t ipid = gm.input(S::Sem::kPrimitiveId, 0, S::Interp::kFlat, 1);
                const uint32_t opos = gm.output(S::Sem::kPosition), oc = gm.output(S::Sem::kColor, 0),
                               og = gm.output(S::Sem::kGeneric, 0), oid = gm.output(S::Sem::kPrimitiveId, 0, 1);
                for (uint32_t v = 0; v < 3; ++v) {
                    gm.emit(S::Op::kMov, S::odst(opos), S::gsrc(v, ipos));
                    gm.emit(S::Op::kMov, S::odst(oc), S::gsrc(v, ig));
                    gm.emit(S::Op::kMov, S::odst(og), S::gsrc(v, ig));
                    gm.emit(S::Op::kMov, S::odst(oid, 1), S::isrc(ipid));
                    gm.emit(S::Op::kEmit);
                }
                gm.emit(S::Op::kRet);
                auto* gsh = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, gm));
                CHECK(gsh && gsh->gsi && gsh->gsi->copy && gsh->gsi->copy->gs_copy && gsh->gsi->in.size() == 2u &&
                      gsh->esgs_slots == 2u && gsh->gsvs_comps == 16u && gsh->gs_max_vert == 3u &&
                      gsh->gsi->copy->num_params == 3u);
                if (gsh) {
                    rs.gs = reinterpret_cast<P::Shader*>(gsh), rd.prim = abi::PipePrim::kTriangleStrip, rs.rs.flags = 0u;
                    a = run(rd);
                    const GcnPipeShader* es = es_for(d, rvs, *gsh->gsi);
                    CHECK(a.reg.size() && es && es->es && es->esgs_slots == 2u && es_for(d, rvs, *gsh->gsi) == es);
                    if (a.reg.size() && es) {
                        const bool si = d->gen == GcnGen::kSi;
                        const uint32_t rsz = si ? kCfgVgtEsgsRingSizeSi : kUcVgtEsgsRingSize;
                        CHECK(rg(a, kCtxVgtShaderStagesEn) == 0xB0u && rg(a, kCtxVgtGsMode) == (3u | 3u << 4 | 3u << 19) &&
                              rg(a, kCtxVgtEsgsRingItemsize) == 8u && rg(a, kCtxVgtGsvsRingItemsize) == 48u &&
                              rg(a, kCtxVgtGsvsRingOffset1) == 48u && rg(a, kCtxVgtGsMaxVertOut) == 3u &&
                              rg(a, kCtxVgtGsVertItemsize) == 16u && rg(a, kCtxVgtGsInstanceCnt) == (1u | 2u << 2) &&
                              rg(a, kCtxVgtGsOutPrimType) == 2u && rg(a, kCtxVgtGsPerEs) == 128u);
                        CHECK(rg(a, rsz) == d->esgs_bytes >> 8 && rg(a, rsz + 4u) == d->gsvs_bytes >> 8 && d->esgs_bytes &&
                              d->gsvs_bytes >= 2u * 64u * 48u * 4u && !d->gs_rings_dirty);
                        const uint64_t emc = d->vram_mc_base + es->code_off, gmc = d->vram_mc_base + gsh->code_off,
                                       cmc = d->vram_mc_base + gsh->gsi->copy->code_off;
                        CHECK(rg(a, kShSpiPgmLoEs) == static_cast<uint32_t>(emc >> 8) &&
                              rg(a, kShSpiPgmLoGs) == static_cast<uint32_t>(gmc >> 8) &&
                              rg(a, kShSpiPgmLoVs) == static_cast<uint32_t>(cmc >> 8) &&
                              (rg(a, kShSpiPgmLoEs + 12u) >> 1 & 0x1Fu) == kGcnVsUserSgprs &&
                              (rg(a, kShSpiPgmLoGs + 12u) >> 1 & 0x1Fu) == kGcnGsUserSgprs);
                        // the ES table: attributes and the swizzled ESGS ring; the copy table: the GSVS ring
                        const uint64_t et = ud64(a, kShSpiUserDataEs0), ct = ud64(a, kShSpiUserDataVs0),
                                       gt = ud64(a, kShSpiUserDataGs0);
                        const uint64_t esgs = d->vram_mc_base + d->esgs_off, gsvs = d->vram_mc_base + d->gsvs_off;
                        CHECK(vsharp_base(et) == d->vram_mc_base + 0x20000u && vsharp_base(et + kGcnVtxRingOff) == esgs &&
                              (rdu(et + kGcnVtxRingOff + 4u) >> 31) && (rdu(et + kGcnVtxRingOff + 12u) >> 19 & 0x1Fu) == (1u | 3u << 2 | 1u << 4));
                        CHECK(vsharp_base(ct + kGcnVtxRingOff) == gsvs && !(rdu(ct + kGcnVtxRingOff + 4u) >> 31) &&
                              rdu(ct + kGcnVtxRingOff + 8u) == d->gsvs_bytes);
                        CHECK(vsharp_base(gt) == esgs && !(rdu(gt + 4u) >> 31) && vsharp_base(gt + 16u) == gsvs &&
                              (rdu(gt + 20u) >> 16 & 0x3FFFu) == 192u && rdu(gt + 24u) == 64u &&
                              (rdu(gt + 28u) >> 19 & 0x1Fu) == (1u | 1u << 2 | 1u << 4));
                        // FS colour 0 and generic 0 from the copy shader's parameters
                        const GcnPipeShader* cp = gsh->gsi->copy;
                        uint32_t pc0 = 99u, pg0 = 99u;
                        for (uint32_t k = 0; k < cp->num_params; ++k) {
                            if (cp->varyings[k].sem == S::Sem::kColor) pc0 = k;
                            if (cp->varyings[k].sem == S::Sem::kGeneric) pg0 = k;
                        }
                        uint32_t got = 0u;
                        for (uint32_t k = 0; k < rfs->num_params; ++k) {
                            const uint32_t c = rg(a, kCtxSpiPsInputCntl0 + k * 4u) & 0x1Fu;
                            if (rfs->varyings[k].sem == S::Sem::kColor) got |= c == pc0 ? 1u : 0u;
                            if (rfs->varyings[k].sem == S::Sem::kGeneric) got |= c == pg0 ? 2u : 0u;
                        }
                        CHECK(got == 3u);
                        // the VGT is back to VS and PS after the draw
                        uint32_t last_stages = 0xDEADu;
                        for (size_t i = 0; i + 2 < g_ring.size(); ++i)
                            if (g_ring[i] == pm4_type3(kPm4SetContextReg, 2u) &&
                                g_ring[i + 1] == (kCtxVgtShaderStagesEn - kPm4ContextRegBase) >> 2)
                                last_stages = g_ring[i + 2];
                        CHECK(last_stages == 0u);
                    }
                    // the sizes go out once; streamout from the copy shader
                    a = run(rd);
                    CHECK(a.reg.size() && !a.reg.count(d->gen == GcnGen::kSi ? kCfgVgtEsgsRingSizeSi : kUcVgtEsgsRingSize));
                    const P::StreamDecl gsd[1] = {{S::Sem::kGeneric, 0, 0, 4, 0, 0}};
                    rs.so.nbuf = 1, rs.so.ndecl = 1, rs.so.decl = gsd, rs.so.buf[0] = {{0x30000, 4096}, 16};
                    a = run(rd);
                    const GcnPipeShader* cv = vs_for_stream(d, gsh->gsi->copy, rs, gsh->gsi);
                    CHECK(a.reg.size() && cv && cv->gs_copy && cv->so_nbuf == 1u && cv->gs_max_vert == 3u &&
                          rg(a, kShSpiPgmLoVs) == static_cast<uint32_t>((d->vram_mc_base + cv->code_off) >> 8) &&
                          rg(a, kCtxVgtStrmoutConfig) == 0xFu && rg(a, kCtxVgtStrmoutConfig + 4u) == 1u &&
                          vsharp_base(ud64(a, kShSpiUserDataVs0) + kGcnVtxSoOff) == d->vram_mc_base + 0x30000u);
                    rs.so = P::StreamOut{};
                    // a second vertex stream: its GSVS region after stream 0's, its own V#, buffers by stream
                    {
                        S::Module g2;
                        gpu::Vec<uint8_t> wire;
                        CHECK(S::serialize(gm, wire) && S::deserialize(wire.data(), wire.size(), g2));
                        g2.code.pop();
                        g2.gs_max_vertices = 1; // rings within those of the GS before
                        g2.emit(S::Op::kEmit).unit = 1;
                        g2.emit(S::Op::kRet);
                        auto* gs2 = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, g2));
                        CHECK(gs2 && gs2->gs_streams == 2u && gs2->gsi->copy->gs_streams == 2u);
                        const P::StreamDecl sd2[1] = {{S::Sem::kGeneric, 0, 0, 4, 0, 0, 1}};
                        rs.gs = reinterpret_cast<P::Shader*>(gs2);
                        rs.so.nbuf = 1, rs.so.ndecl = 1, rs.so.decl = sd2, rs.so.buf[0] = {{0x30000, 4096}, 16, 1};
                        a = run(rd);
                        const uint64_t gt = ud64(a, kShSpiUserDataGs0);
                        CHECK(a.reg.size() && rg(a, kCtxVgtGsvsRingItemsize) == 32u && rg(a, kCtxVgtGsvsRingOffset1) == 16u &&
                              rg(a, kCtxVgtGsvsRingOffset1 + 4u) == 32u && rg(a, kCtxVgtGsvsRingOffset1 + 8u) == 32u &&
                              rg(a, kCtxVgtGsVertItemsize + 4u) == 16u && rg(a, kCtxVgtGsVertItemsize + 8u) == 0u &&
                              rg(a, kCtxVgtStrmoutConfig) == 0xFu && rg(a, kCtxVgtStrmoutConfig + 4u) == 1u << 4 &&
                              vsharp_base(gt + 32u) == vsharp_base(gt + 16u) + 4u * 16u * 1u * 64u);
                        rs.gs = reinterpret_cast<P::Shader*>(gsh), rs.so = P::StreamOut{};
                        pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(gs2));
                    }
                    hw_vram_free_hook(fb, 0x30000, 4096);
                    // refused: other input primitives, linear layers apart from the CB slice
                    rd.prim = abi::PipePrim::kLines;
                    CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "geometry input primitive", pipe_ev(rd.prim)));
                    rd.prim = abi::PipePrim::kTriangles, rs.color[0].layers = 4;
                    CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "layered colour target layout", 0));
                    rs.color[0].layers = 1;
                    // all six faces of a cube map chain's level 0: slices of 16x16 one after the other, SLICE_MAX 5
                    P::Surface cube;
                    cube.fmt = P::PipeFmt::kR8G8B8A8Unorm, cube.width = cube.height = 16, cube.target = abi::PipeTexTarget::kCube;
                    cube.tex_width = cube.tex_height = 16, cube.depth = 6, cube.levels = 5, cube.layers = 6;
                    cube.mem = {0x700000u, 18432u};
                    const P::Surface keep_c = rs.color[0];
                    rs.color[0] = cube;
                    a = run(rd);
                    CHECK(a.reg.size() && rg(a, kCtxCbColor0Base) == (d->vram_mc_base + 0x700000u) >> 8 &&
                          rg(a, kCtxCbColor0Base + 8u) == 3u && rg(a, kCtxCbColor0Base + 12u) == 5u << 13);
                    cube.layers = 7;
                    rs.color[0] = cube;
                    CHECK(!pipe_draw_supported_hook(fb, rs, rd) && why(*d, "layered colour target layout", 0));
                    // a masked clear covers every layer: a rectangle at each face, one slice each
                    // linear: the base at each face; 1D tiled (the default for 16x16): the level start, the face SLICE_START
                    cube.layer = 2, cube.layers = 4;
                    for (bool tiled : {false, true}) {
                        d->tex_2d = tiled;
                        rs.color[0] = cube, rs.blend[0].color_mask = 7;
                        reset();
                        P::Clear cl;
                        cl.mask = abi::kPipeClearColor;
                        CHECK(pipe_clear_hook(fb, rs, cl));
                        rs.blend[0].color_mask = 15;
                        const std::vector<DrawRec> cr = parse();
                        int faces = 0;
                        for (uint32_t k = 0; k < cr.size() && k < 4u; ++k)
                            faces += cr[k].reg.count(kCtxCbColor0Base) &&
                                     cr[k].reg.at(kCtxCbColor0Base) == (d->vram_mc_base + 0x700000u + (tiled ? 0u : (2u + k) * 1024u)) >> 8 &&
                                     cr[k].reg.at(kCtxCbColor0Base + 12u) == (tiled ? (2u + k) | (2u + k) << 13 : 0u) &&
                                     cr[k].reg.at(kCtxCbColor0Base + 0x14u) == (tiled ? 13u | 13u << 5 : kGcnTileLinearAligned);
                        CHECK(cr.size() == 4u && faces == 4 && rs.color[0].layers == 4u && rs.color[0].layer == 2u);
                    }
                    rs.color[0] = keep_c;
                    // gl_PrimitiveID in the FS: the copy shader's parameter, refused without a GS
                    S::Module pm;
                    pm.stage = S::Stage::kFragment;
                    const uint32_t ppid = pm.input(S::Sem::kPrimitiveId, 0, S::Interp::kFlat, 1);
                    pm.emit(S::Op::kMov, S::odst(pm.output(S::Sem::kColor)), S::isrc(ppid, S::swz_rep(0)));
                    auto* pfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, pm));
                    P::Shader* keep_fs = rs.fs;
                    rs.fs = reinterpret_cast<P::Shader*>(pfs);
                    CHECK(pfs && pipe_draw_supported_hook(fb, rs, rd));
                    // without a GS: a VS variant exporting VSPrimID (v2) with VGT_PRIMITIVEID_EN, GS SCENARIO_A and
                    // VGPR_COMP_CNT 2 or more (radeonsi vs_export_prim_id)
                    rs.gs = nullptr;
                    a = run(rd);
                    const GcnPipeShader* pv = vs_for_stream(d, rvs, rs, nullptr, true);
                    CHECK(a.reg.size() && pv && pv != rvs && pv->vs_primid && vs_for_stream(d, rvs, rs, nullptr, true) == pv &&
                          rg(a, kShSpiPgmLoVs) == static_cast<uint32_t>((d->vram_mc_base + pv->code_off) >> 8) &&
                          rg(a, kCtxVgtPrimitiveIdEn) == 1u && rg(a, kCtxVgtGsMode) == 1u &&
                          (rg(a, kShSpiPgmLoVs + 8u) >> 24 & 3u) >= 2u && pv->varyings[pv->num_params - 1u].sem == S::Sem::kPrimitiveId &&
                          (rg(a, kCtxSpiPsInputCntl0) & 0x1Fu) == pv->num_params - 1u && (rg(a, kCtxSpiPsInputCntl0) & 1u << 10));
                    rs.fs = keep_fs;
                    a = run(rd);
                    CHECK(a.reg.size() && rg(a, kCtxVgtPrimitiveIdEn) == 0u && rg(a, kCtxVgtGsMode) == 0u);
                    if (pfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(pfs));
                    // gl_Layer nobody writes reads 0: DEFAULT_VAL 0; an unwritten generic input (0,0,0,1): DEFAULT_VAL 1
                    {
                        S::Module lm;
                        lm.stage = S::Stage::kFragment;
                        const uint32_t ll = lm.input(S::Sem::kLayer, 0, S::Interp::kFlat, 1);
                        const uint32_t lg = lm.input(S::Sem::kGeneric, 29, S::Interp::kSmooth, 4);
                        const uint32_t lo = lm.output(S::Sem::kColor);
                        lm.emit(S::Op::kAdd, S::odst(lo), S::isrc(ll, S::swz_rep(0)), S::isrc(lg));
                        auto* lfs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, lm));
                        rs.fs = reinterpret_cast<P::Shader*>(lfs);
                        a = run(rd);
                        uint32_t want_l = ~0u, want_g = ~0u;
                        for (uint32_t k = 0; lfs && k < lfs->num_params; ++k) {
                            const uint32_t c = rg(a, kCtxSpiPsInputCntl0 + k * 4u);
                            if (lfs->varyings[k].sem == S::Sem::kLayer) want_l = c & 0x320u;
                            if (lfs->varyings[k].sem == S::Sem::kGeneric) want_g = c & 0x320u;
                        }
                        CHECK(lfs && a.reg.size() && want_l == 0x20u && want_g == (0x20u | 1u << 8));
                        rs.fs = keep_fs;
                        if (lfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(lfs));
                    }
                    // without the GS: VS and PS again
                    a = run(rd);
                    CHECK(a.reg.size() && rg(a, kShSpiPgmLoVs) == static_cast<uint32_t>((d->vram_mc_base + rvs->code_off) >> 8));
                    pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(gsh));
                }
                // output beyond the 14-bit GSVS stride
                gm.gs_max_vertices = 256;
                CHECK(!pipe_shader_create_hook(fb, gm) && why(*d, "geometry output size", 16u * 256u));
                gs_rings_release(d);
                CHECK(!d->esgs_bytes && !d->gsvs_bytes && gbump <= (16u << 20) && query_pages_release(d));
                fb->vram_take = nullptr, fb->vram_give = nullptr;
            }
            // polygon stipple: a variant and the rows in the FS table, bit-reversed, counted from the bottom
            rs.color[0] = c8, rs.rs.flags = abi::kPipeRsPolyStipple | abi::kPipeRsFragCoordLowerLeft;
            for (uint32_t r = 0; r < 32u; ++r) rs.rs.poly_stipple[r] = 0x80000000u >> r | 1u;
            const GcnPipeShader* sv = fs_for_targets(d, rfs, rs, rd.prim);
            CHECK(pipe_draw_supported_hook(fb, rs, rd) && sv && sv->raster == kGcnFsStipple);
            a = run(rd);
            {
                const uint64_t tt = a.reg.size() ? ud64(a, kShSpiUserDataPs0) : 0u;
                int good = 0;
                for (uint32_t r = 0; tt && r < 32u; ++r) // target rows 32: hardware row r is GL row 31 - r
                    good += rdu(tt + (kGcnStippleRowsDw + r) * 4u) == (1u << (31u - r) | 0x80000000u);
                CHECK(good == 32);
            }
            rs.rs.poly_front = abi::PipePolyMode::kLine;
            sv = fs_for_targets(d, rfs, rs, rd.prim);
            CHECK(sv && sv->raster == kGcnFsStippleBack);
            rs.rs.poly_front = abi::PipePolyMode::kFill, rd.prim = abi::PipePrim::kLines;
            CHECK(fs_for_targets(d, rfs, rs, rd.prim) == rfs);
            rd.prim = abi::PipePrim::kTriangles, rs.rs.flags = 0u;
            // two-sided colours: a variant reading the back colour after the colour; the VS writes none, so the
            // front colour's parameter feeds both
            rs.color[0] = c8, rs.rs.flags = abi::kPipeRsTwoSide, rd.prim = abi::PipePrim::kTriangles;
            const GcnPipeShader* tv2 = fs_for_targets(d, rfs, rs, rd.prim);
            CHECK(tv2 && tv2->raster == kGcnFsTwoSide && tv2->num_params == 4u && tv2->uses_front_face &&
                  tv2->varyings[1].sem == S::Sem::kBackColor);
            a = run(rd);
            if (a.reg.size() && tv2) {
                const uint32_t c0 = rg(a, kCtxSpiPsInputCntl0), c1 = rg(a, kCtxSpiPsInputCntl0 + 4u);
                CHECK((c0 & 0x1Fu) == (c1 & 0x1Fu) && !(c1 & (1u << 5)) && (rg(a, kCtxSpiPsInputEna) & (1u << 12)));
            } else {
                CHECK(!"two-sided draw");
            }
            // line loops, quads, quad strips and polygons are VGT primitives; polygons provoke with the first vertex
            {
                const abi::PipePrim pp[4] = {abi::PipePrim::kLineLoop, abi::PipePrim::kQuads, abi::PipePrim::kQuadStrip,
                                             abi::PipePrim::kPolygon};
                const uint32_t vp[4] = {kVgtPrimLineLoop, kVgtPrimQuadList, kVgtPrimQuadStrip, kVgtPrimPolygon};
                rs.color[0] = c8, rs.rs.flags = 0u;
                for (uint32_t k = 0; k < 4u; ++k) {
                    P::Draw pd;
                    pd.count = 8, pd.prim = pp[k];
                    a = run(pd);
                    CHECK(a.reg.size() > 0u && a.prim == vp[k] && ((rg(a, kCtxPaSuScModeCntl) >> 19) & 1u) == (k < 3u ? 1u : 0u));
                }
            }
            // sizes past the range clamp to 2048 (0xFFFF would be 8191.9)
            rs.color[0] = c8, rs.rs.flags = 0u, rs.rs.point_size = 5000.0f;
            a = run(rd);
            CHECK(a.reg.size() > 0u && rg(a, kCtxPaSuPointSize) == (16384u | 16384u << 16));
        }
        if (rvs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(rvs));
        if (rfs) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(rfs));
    }

    // Array and cube bindings: T# TYPE, DEPTH in stored layers (cubes for TYPE CUBE), BASE_ARRAY..LAST_ARRAY of
    // the view; 1D and 2D views of stored arrays keep the array type (si_tex_dim); caps and DISABLE_CUBE_WRAP
    {
        abi::PipeCaps pc{};
        pipe_caps_hook(fb, pc);
        CHECK(pc.max_layers == 2048u && (pc.features & abi::kPipeFeatTexArray) && (pc.features & abi::kPipeFeatTexCube) &&
              (pc.features & abi::kPipeFeatTexCubeArray) && (pc.features & abi::kPipeFeatShadow) &&
              (pc.features & abi::kPipeFeatCubeFaces) && (pc.features & abi::kPipeFeatDepthFloat));
        // 16384 texels per edge (T# WIDTH and HEIGHT minus one in 14 bits, CB/DB and scissors kGcnMaxRtDim): OpenGL 4.1
        CHECK(pc.max_tex_size == 16384u && pc.max_cube_size == 16384u && pc.max_tex3d_size == 2048u);
        {
            P::Texture big;
            big.target = abi::PipeTexTarget::k2D, big.fmt = P::PipeFmt::kR8G8B8A8Unorm, big.width = big.height = 16384u;
            big.levels = 15u, big.depth = 1u;
            const uint64_t sz = pipe_tex_size_hook(fb, big);
            P::Texture cube = big;
            cube.target = abi::PipeTexTarget::kCube, cube.depth = 6u;
            CHECK(sz >= 16384ull * 16384u * 4u && pipe_tex_size_hook(fb, cube) >= 6ull * sz);
        }
        // vertex textures: the VS table at s[4:5], samples at LOD 0 (IMAGE_SAMPLE_LZ, MIMG op 0x27)
        CHECK((pc.features & abi::kPipeFeatVsTexture) && (pc.features & abi::kPipeFeatDualSrc) && pc.max_vs_units == kPipeMaxUnits &&
              pc.max_aniso == 16u && (pc.features & abi::kPipeFeatStreamOut) && pc.max_xfb_components == 64u &&
              pc.max_gfx_storage_bufs == kGcnGfxSbufs && pc.max_storage_range == 1u << 31 &&
              (pc.features2 & abi::kPipeFeat2TexBptc));
        CHECK((pc.features & abi::kPipeFeatGeometry) && pc.max_gs_vertices == 256u && pc.max_gs_vec4s == 256u && pc.max_gs_outputs == 32u);
        // stores and images in graphics stages, not with gfx_stores 0 (contexts created afterwards)
        constexpr uint32_t kStores = abi::kPipeFeat2FragmentStores | abi::kPipeFeat2VertexStores;
        CHECK((pc.features2 & kStores) == kStores && pc.max_gfx_images == 16u);
        CHECK(hw_set_hook(fb, "gfx_stores", 10, 0));
        abi::PipeCaps p0{};
        pipe_caps_hook(fb, p0);
        CHECK(!(p0.features2 & kStores) && p0.max_gfx_images == 0u && p0.max_gfx_storage_bufs == kGcnGfxSbufs);
        CHECK(hw_set_hook(fb, "gfx_stores", 10, 1));
        // tessellation: GL 4.0 limits, none with tess 0
        CHECK((pc.features2 & abi::kPipeFeat2Tessellation) && pc.max_patch_vertices == 32u && pc.max_tess_level == 64u &&
              pc.max_tess_vec4s == 32u && pc.max_patch_vec4s == 30u && pc.max_tess_total_vec4s == 1024u);
        CHECK(hw_set_hook(fb, "tess", 4, 0));
        abi::PipeCaps pt{};
        pipe_caps_hook(fb, pt);
        CHECK(!(pt.features2 & abi::kPipeFeat2Tessellation) && pt.max_patch_vertices == 0u);
        CHECK(hw_set_hook(fb, "tess", 4, 1));
        // msaa 0: one sample only, multisampled textures refused
        CHECK(hw_set_hook(fb, "msaa", 4, 0));
        abi::PipeCaps p1{};
        pipe_caps_hook(fb, p1);
        P::Texture mt{};
        mt.fmt = P::PipeFmt::kR8G8B8A8Unorm, mt.width = mt.height = 64u, mt.depth = mt.layers = mt.levels = 1u, mt.samples = 4u;
        mt.target = abi::PipeTexTarget::k2D;
        CHECK(p1.sample_counts == 1u && !(p1.features & abi::kPipeFeatTexMs) && !(p1.features2 & abi::kPipeFeat2SampleShading) &&
              !(pipe_fmt_caps_hook(fb, P::PipeFmt::kR8G8B8A8Unorm) & abi::kFmtCapMultisample) &&
              pipe_tex_size_hook(fb, mt) == 0u);
        CHECK(hw_set_hook(fb, "msaa", 4, 1));
        pipe_caps_hook(fb, p1);
        CHECK(p1.sample_counts == (1u | 2u | 4u | 8u) && (pipe_fmt_caps_hook(fb, P::PipeFmt::kR8G8B8A8Unorm) & abi::kFmtCapMultisample) &&
              pipe_tex_size_hook(fb, mt) != 0u);
        {
            const S::Module vm = tex_module(S::Stage::kVertex, S::Op::kTex, S::TexTarget::k2D);
            GcnShaderProg pg;
            GcnPipeShader mt;
            bool lz = false;
            const bool ok = gcn_compile_pipe_shader(d->gen, vm, pg, mt);
            for (uint32_t i = 0; ok && i + 1u < pg.count; ++i)
                if ((pg.code[i] >> 26) == 0x3Cu) lz |= (pg.code[i] >> 18 & 0x7Fu) == 0x27u, ++i;
            CHECK(ok && mt.tex_mask == 1u && lz);
        }
        auto* afs = reinterpret_cast<GcnPipeShader*>(
            pipe_shader_create_hook(fb, tex_module(S::Stage::kFragment, S::Op::kTex, S::TexTarget::kCubeArray)));
        CHECK(afs && afs->tex_mask == 1u);
        struct Case {
            abi::PipeTexTarget target;
            uint32_t depth, first, layers, type, t_depth, last;
        };
        const Case cases[] = {
            {abi::PipeTexTarget::kCubeArray, 12, 0, 12, kGcnImgTypeCube, 2, 11},
            {abi::PipeTexTarget::kCube, 12, 6, 6, kGcnImgTypeCube, 2, 6},
            {abi::PipeTexTarget::k2DArray, 6, 2, 3, kGcnImgType2DArray, 6, 4},
            {abi::PipeTexTarget::k2D, 6, 3, 1, kGcnImgType2DArray, 6, 3},
            {abi::PipeTexTarget::k1DArray, 5, 1, 4, kGcnImgType1DArray, 5, 4},
            {abi::PipeTexTarget::k2D, 1, 0, 0, kGcnImgType2D, 1, 0},
            {abi::PipeTexTarget::k3D, 8, 0, 0, kGcnImgType3D, 8, 0},
        };
        for (const Case& k : cases) {
            if (!afs) break;
            P::State* ms = meta_state(d);
            ms->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
            ms->fs = reinterpret_cast<P::Shader*>(afs);
            ms->color[0] = c8, ms->ncolor = 1;
            P::TexBinding& tb = ms->tex[1][0];
            tb.tex.fmt = P::PipeFmt::kR8G8B8A8Unorm, tb.tex.target = k.target, tb.tex.width = 64;
            tb.tex.height = k.target == abi::PipeTexTarget::k1DArray ? 1 : 64, tb.tex.depth = k.depth;
            tb.tex.first_layer = k.first, tb.tex.layers = k.layers, tb.tex.mem = {0x900000u, 64u * 64u * 4u * k.depth};
            tb.samp.cube_faces = k.target == abi::PipeTexTarget::kCube;
            reset();
            CHECK(pipe_draw_supported_hook(fb, *ms, dr));
            const float tc0[4] = {0.0f, 0.0f, 1.0f, 1.0f};
            ok = rect_draw(d, *ms, {0, 0, 16, 16}, 64, 32, 0.0f, tc0);
            r = parse();
            CHECK(ok && r.size() == 1u);
            if (r.size() != 1u) continue;
            const uint64_t tx = ud64(r[0], kShSpiUserDataPs0);
            CHECK(uint64_t{rdu(tx)} << 8 == 0x900000u && rdu(tx + 12) >> 28 == k.type && ((rdu(tx + 12) >> 20) & 0x1Fu) == 9u);
            CHECK((rdu(tx + 16) & 0x1FFFu) == k.t_depth - 1u && ((rdu(tx + 16) >> 13) & 0x3FFFu) == 63u);
            CHECK((rdu(tx + 20) & 0x1FFFu) == k.first && ((rdu(tx + 20) >> 13) & 0x1FFFu) == k.last);
            CHECK(((rdu(tx + 32) >> 28) & 1u) == (tb.samp.cube_faces ? 1u : 0u));
        }
    }

    // Z32FS8 textures: the DB layout's Z_32_FLOAT plane as 32 float, packed linear texels as the depth word of 32_32
    {
        P::State zst;
        P::TexBinding& zt = zst.tex[1][0];
        zt.tex.width = zt.tex.height = 64, zt.tex.mem = {0x900000u, 64u * 64u * 8u};
        zt.tex.fmt = abi::PipeFmt::kZ32FloatS8X24Uint;
        for (bool drv : {true, false}) {
            zt.tex.driver_layout = drv;
            const uint64_t tx = build_tex_table(d, zst, 1u, 1u, false);
            CHECK(((rdu(tx + 4) >> 20) & 0x3Fu) == (drv ? kGcnImgFmt32 : kGcnImgFmt32_32) &&
                  ((rdu(tx + 4) >> 26) & 0xFu) == kGcnImgNumFloat);
        }
    }
    // Graphics storage buffers: raw dword V#s of the bound ranges in the table the stage's texture table points to;
    // unaligned ones refused
    {
        P::State bst;
        bst.gfx_sbuf[0][2] = {0x700004u, 4099u};
        bst.gfx_sbuf[0][15] = {0x710000u, 64u};
        const uint64_t tx = build_tex_table(d, bst, 0u, 0u, false, false, 1u << 2 | 1u << 15);
        const uint64_t sv = rdu(tx + kGcnGfxSbufPtrDw * 4u) | uint64_t{rdu(tx + kGcnGfxSbufPtrDw * 4u + 4u)} << 32;
        const uint64_t vd = sv + 2u * 16u;
        CHECK(sv && rdu(vd) == uint32_t(d->vram_mc_base + 0x700004u) && rdu(vd + 8) == 4096u &&
              ((rdu(vd + 12) >> 15) & 0xFu) == kGcnBufFmt32 && rdu(sv + 16u) == 0u && rdu(sv + 28u) == 0u &&
              rdu(sv + 15u * 16u) == uint32_t(d->vram_mc_base + 0x710000u) && rdu(sv + 15u * 16u + 8u) == 64u);
        CHECK(rdu(build_tex_table(d, bst, 0u, 0u, true) + kGcnGfxSbufPtrDw * 4u) == 0u); // no buffers, no table
        GcnPipeShader sh{};
        sh.sbuf_mask = 4u;
        CHECK(tex_stage_ok(d, bst, 0u, &sh));
        bst.gfx_sbuf[0][2].vram = 0x700002u;
        CHECK(!tex_stage_ok(d, bst, 0u, &sh) && why(*d, "storage buffer alignment", 2));
        // graphics images: the address of the stage's image table
        const uint64_t ti = build_tex_table(d, bst, 1u, 0u, false, false, 0u, 0x1234567800ull);
        CHECK(ti && rdu(ti + kGcnGfxImgPtrDw * 4u) == 0x34567800u && rdu(ti + kGcnGfxImgPtrDw * 4u + 4u) == 0x12u);
    }
    // Fragment shaders that write memory (radeonsi si_shader_ps): LATE_Z with EXEC_ON_HIER_FAIL, with early tests
    // DEPTH_BEFORE_SHADER, EARLY_Z_THEN_LATE_Z and EXEC_ON_NOOP; draws with stores end with VS and PS partial flushes
    {
        GcnPipeShader* fsh = meta_shader(d, kMetaClear);
        const float zc4[4] = {};
        struct K { bool wm, early; uint32_t ctl; } ks[] = {{false, false, 1u << 4}, {true, false, 1u << 9},
                                                          {true, true, 1u << 12 | 1u << 4 | 1u << 10}, {false, true, 1u << 12 | 1u << 4}};
        for (const K& k : ks) {
            P::State* st2 = meta_state(d);
            st2->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs)), st2->fs = reinterpret_cast<P::Shader*>(fsh);
            st2->color[0] = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x500000, 4), st2->ncolor = 1u;
            st2->cb[1][0].cpu = reinterpret_cast<const uint8_t*>(zc4), st2->cb[1][0].bytes = 16u;
            st2->gfx_stores = k.wm;
            fsh->writes_mem = k.wm, fsh->early_depth = k.early;
            reset();
            CHECK(rect_draw(d, *st2, {0, 0, 16, 16}, 64, 32, 0.0f, zc4));
            r = parse();
            CHECK(r.size() == 1u && (r[0].reg.at(kCtxDbShaderControl) & (3u << 4 | 15u << 9)) == k.ctl);
            bool ev = false; // VS then PS partial flush after the draw
            for (size_t i = 0; i + 3u < g_ring.size(); ++i)
                ev |= g_ring[i] == pm4_type3(kPm4EventWrite, 1u) && g_ring[i + 1u] == (4u << 8 | 0x0Fu) &&
                      g_ring[i + 2u] == pm4_type3(kPm4EventWrite, 1u) && g_ring[i + 3u] == (4u << 8 | 0x10u) &&
                      i > static_cast<size_t>(std::find(g_ring.begin(), g_ring.end(), pm4_type3(kPm4DrawIndexAuto, 2u)) - g_ring.begin());
            CHECK(ev == k.wm);
            if (k.wm) CHECK(d->untracked); // CPU writes after it wait for idle
        }
        fsh->writes_mem = fsh->early_depth = false;
    }
    for (GcnPipeShader* sh : {g_ubo_vs, g_ubo_fs}) {
        if (!std::getenv("GCN_DUMP") || !sh) continue;
        std::printf("# ubo %s\n", sh == g_ubo_vs ? "vs" : "fs");
        const uint8_t* c = &g_vram[sh->code_off];
        for (uint32_t k = 0; k < sh->code_bytes; k += 4) {
            uint32_t w;
            std::memcpy(&w, c + k, 4);
            std::printf("0x%02x 0x%02x 0x%02x 0x%02x\n", c[k], c[k + 1], c[k + 2], c[k + 3]);
            if (w == 0xBF810000u) break;
        }
    }
    // Random structured programs: GFX8 emulation matches the IR interpreter
    {
        cgcheck::Stats st;
        CHECK(cg_suite("cg random", 300, [](uint32_t seed, cgcheck::Opts& o) {
            o.array_len = seed % 3 == 0 ? 6 + seed % 5 : 0;
            o.uniforms = seed % 4 == 1 ? 3 : 0;
        }, st));
        // hundreds of live temps: VGPR spills to scratch
        CHECK(cg_suite("cg spills", 12, [](uint32_t seed, cgcheck::Opts& o) {
            o.temps = 120 + seed * 20, o.ops = 80, o.uniforms = 40;
        }, st) && st.scratch == 12 && st.max_v == 256);
        // Temp arrays of 4 KiB per invocation up to 64 KiB (4096 temps) and 96 KiB past the former IR temp limit,
        // dynamically indexed
        CHECK(cg_suite("cg arrays", 5, [](uint32_t seed, cgcheck::Opts& o) {
            o.array_len = seed < 4 ? 256u << (seed + seed / 3 - 1) : seed == 4 ? 4096u : 6144u, o.ops = 40;
        }, st) && st.max_scratch >= 6144u * 16u);
        // 64 KiB uniform buffer with relative indexing
        CHECK(cg_suite("cg cbuf", 8, [](uint32_t, cgcheck::Opts& o) { o.cbuf_vec4s = 4096; }, st));
        // many live texture results: 80 samples over 8 units, all summed at the end
        {
            S::Module m;
            m.stage = S::Stage::kFragment;
            const uint32_t in = m.input(S::Sem::kGeneric, 0), out = m.output(S::Sem::kColor, 0);
            const uint32_t n = 80, t0 = m.temp(n), acc = m.temp();
            for (uint8_t u = 0; u < 8; ++u) m.sampler(u, S::TexTarget::k2D);
            for (uint32_t i = 0; i < n; ++i) {
                S::Inst& ti = m.emit(S::Op::kTex, S::rdst(t0 + i), S::isrc(in, static_cast<uint8_t>(i * 37u)));
                ti.unit = static_cast<uint8_t>(i % 8u), ti.target = S::TexTarget::k2D;
            }
            m.emit(S::Op::kMov, S::rdst(acc), S::rsrc(t0));
            for (uint32_t i = 1; i < n; ++i) m.emit(S::Op::kAdd, S::rdst(acc), S::rsrc(acc), S::rsrc(t0 + i));
            m.emit(S::Op::kMov, S::odst(out), S::rsrc(acc));
            CHECK(S::validate(m, nullptr));
            GcnShaderProg pg;
            GcnPipeShader mt;
            bool all = gcn_compile_pipe_shader(GcnGen::kSi, m, pg, mt) && gcn_compile_pipe_shader(GcnGen::kCik, m, pg, mt);
            all = all && gcn_compile_pipe_shader(GcnGen::kVi, m, pg, mt);
            const std::string a = all ? gfx8_disasm(pg.code.data(), pg.count) : std::string();
            size_t samples = 0;
            for (size_t p = a.find("image_sample "); p != std::string::npos; p = a.find("image_sample ", p + 1)) ++samples;
            CHECK(all && disasm_clean(a) && samples == n && mt.uses_scratch && mt.num_vgprs == 256u &&
                  mt.tex_mask == 0xFFu);
            // the shader runs with its spills in the scratch ring
            auto* sh = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, m));
            CHECK(sh && sh->uses_scratch && sh->scratch_lane_bytes == mt.scratch_lane_bytes);
            if (sh) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(sh));
        }
        // Component order: a component read by other components of the same instruction is written after them; only
        // cycles go through a temp. Each case matches the interpreter and executes as many moves as its expectation.
        {
            auto build = [](uint8_t sa, uint8_t sb, S::Op op) {
                S::Module m;
                m.stage = S::Stage::kFragment;
                const uint32_t in = m.input(S::Sem::kGeneric, 0), out = m.output(S::Sem::kColor, 0);
                m.cbuf(0, 1);
                const uint32_t r = m.temp();
                m.emit(S::Op::kMul, S::rdst(r), S::isrc(in), S::isrc(in, S::swz(2, 3, 0, 1)));
                m.emit(op, S::rdst(r), S::rsrc(r, sa), S::rsrc(r, sb));
                m.emit(S::Op::kMov, S::odst(out), S::rsrc(r));
                return m;
            };
            const uint8_t id = S::kSwzId;
            const cgcheck::Result base = cgcheck::run(build(S::swz_rep(3), id, S::Op::kAdd), 1);
            const cgcheck::Result first = cgcheck::run(build(S::swz_rep(0), id, S::Op::kAdd), 1);
            const cgcheck::Result two = cgcheck::run(build(S::swz_rep(0), S::swz_rep(1), S::Op::kAdd), 1);
            const cgcheck::Result swap = cgcheck::run(build(S::swz(1, 0, 3, 2), id, S::Op::kMax), 1);
            const cgcheck::Result rot = cgcheck::run(build(S::swz(1, 2, 3, 0), id, S::Op::kMul), 1);
            CHECK(base.match && first.match && two.match && swap.match && rot.match);
            // x read by y, z, w: x goes last, no temp; x and y read by each other: one temp, as for the rotation
            CHECK(first.movs == base.movs && two.movs == base.movs + 1u && rot.movs == base.movs + 1u &&
                  swap.movs == base.movs + 2u);
            if (!(first.movs == base.movs && two.movs == base.movs + 1u))
                std::printf("component order moves: base %llu first %llu two %llu swap %llu rot %llu\n",
                            (unsigned long long)base.movs, (unsigned long long)first.movs,
                            (unsigned long long)two.movs, (unsigned long long)swap.movs, (unsigned long long)rot.movs);
        }
        // loop bodies past the 16-bit branch range: long jumps
        CHECK(cg_suite("cg long", 3, [](uint32_t, cgcheck::Opts& o) {
            o.big_loop_ops = 9000, o.ops = 10, o.depth = 1;
        }, st) && st.max_dw > 40000 && st.long_jumps);
    }

    // Shader code past the 64 KiB tail pool lives in vram_take memory; the least recently drawn shaders are evicted
    // when it runs out and uploaded again for their next draw; hw_vram_reclaim gives back scratch, then shaders
    {
        static gpu::RangeHeap heap;
        static uint64_t taken = 0, limit = 4u << 20;
        CHECK(heap.init(8u << 20, 4u << 20));
        fb->vram_take = [](FbDev*, uint64_t bytes, uint64_t align, uint64_t& off) {
            bytes = (bytes + 255u) & ~uint64_t{255};
            if (taken + bytes > limit) return false;
            off = heap.alloc(bytes, align);
            taken += off ? bytes : 0u;
            return off != 0;
        };
        fb->vram_give = [](FbDev*, uint64_t off, uint64_t bytes) {
            heap.release(off, bytes);
            taken -= (bytes + 255u) & ~uint64_t{255};
        };
        gcn_pipe_attach(d);
        CHECK(fb->hw_vram_reclaim == gcn_vram_reclaim);
        // views and unnormalized samplers stay on the GPU (gpu-srv runs them in software without the flag)
        CHECK(fb->pipe_tex_views && fb->pipe_fmt_caps == pipe_fmt_caps_hook);
        // Occlusion and fence queries: ZPASS_DONE per RB around the counted draws, an EOP fence completes them
        {
            abi::PipeCaps qc{};
            pipe_caps_hook(fb, qc);
            CHECK(qc.samples_bits == 63u && fb->pipe_query_create == query_create_hook && fb->pipe_query_result);
            reset();
            CHECK(!query_create_hook(fb, abi::PipeQueryType::kTimeElapsed, 0) && fb->pipe_reason &&
                  !std::strcmp(fb->pipe_reason, "query type"));
            S::Module vm, fm;
            vm.stage = S::Stage::kVertex, fm.stage = S::Stage::kFragment;
            vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(vm.input(S::Sem::kGeneric, 0)));
            fm.emit(S::Op::kMov, S::odst(fm.output(S::Sem::kColor)), S::msrc(fm.imm_f(1, 0, 0, 1)));
            P::Shader* qvs = pipe_shader_create_hook(fb, vm);
            P::Shader* qfs = pipe_shader_create_hook(fb, fm);
            P::State qs;
            qs.vs = qvs, qs.fs = qfs;
            qs.color[0] = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x100000, 4), qs.ncolor = 1;
            qs.vb[0].mem = {0x20000, 4096}, qs.vb[0].stride = 16;
            qs.attrib[0] = {0u, 0u, P::PipeFmt::kR32G32B32A32Float, 0u}, qs.nattrib = 1;
            auto draw = [&](uint32_t n, bool counted) {
                P::Draw dd;
                dd.count = n, dd.prim = abi::PipePrim::kTriangles;
                qs.count_samples = counted;
                return pipe_draw_hook(fb, qs, dd);
            };
            (g_ring.clear(), g_ring_ran = 0), g_qpos = 0, g_count_ctl = 0, std::memset(g_rb, 0, sizeof(g_rb));
            g_on_idle = query_gpu;
            P::Query* q = query_create_hook(fb, abi::PipeQueryType::kSamplesPassed, 0);
            uint64_t v = ~0ull;
            CHECK(q && query_begin_hook(fb, q) && draw(6, true) && draw(9, false) && draw(3, true) && query_end_hook(fb, q));
            const std::vector<DrawRec> qr = parse();
            const uint32_t on = d->gen == GcnGen::kSi ? 2u : 0x11000102u, off = d->gen == GcnGen::kSi ? 1u : 0u;
            CHECK(qr.size() == 3u && qr[0].reg.at(kCtxDbCountControl) == on && qr[1].reg.at(kCtxDbCountControl) == off &&
                  qr[2].reg.at(kCtxDbCountControl) == on);
            CHECK((query_result_hook(fb, q, false, v) != fb::QueryState::kReady)); // the GPU has not run
            query_gpu();
            CHECK((query_result_hook(fb, q, false, v) == fb::QueryState::kReady) && v == 9u * 10u);
            // a resumed interval adds to it; waiting idles the GPU
            CHECK(query_begin_hook(fb, q) && draw(3, true) && query_end_hook(fb, q));
            CHECK((query_result_hook(fb, q, true, v) == fb::QueryState::kReady) && v == 12u * 10u);
            // an empty interval adds nothing; RBs that never write (here 12 of 16) count zero
            CHECK(query_begin_hook(fb, q) && query_end_hook(fb, q) && (query_result_hook(fb, q, true, v) == fb::QueryState::kReady) && v == 120u);
            // slots of a destroyed open query come back once the fence it got passes
            const size_t nfree = d->qfree.size();
            CHECK(query_begin_hook(fb, q) && d->qfree.size() == nfree - 1u);
            query_destroy_hook(fb, q);
            CHECK(d->qorphans.size() == 1u);
            P::Query* f = query_create_hook(fb, abi::PipeQueryType::kFence, 0);
            CHECK(f && query_begin_hook(fb, f) && query_end_hook(fb, f) && d->qorphans.size() == 1u);
            query_gpu();
            CHECK((query_result_hook(fb, f, false, v) == fb::QueryState::kReady) && v == 0u && d->qfree.size() == nfree - 1u);
            CHECK(query_begin_hook(fb, f) && query_end_hook(fb, f) && d->qorphans.empty() && d->qfree.size() == nfree - 1u);
            // a GPU that never completes: waiting fails by name
            g_on_idle = nullptr;
            fb->pipe_reason = nullptr;
            CHECK((query_result_hook(fb, f, true, v) == fb::QueryState::kLost) && fb->pipe_reason && !std::strcmp(fb->pipe_reason, "query results lost"));
            query_gpu();
            CHECK((query_result_hook(fb, f, false, v) == fb::QueryState::kReady));
            // the ring went down after a timeout: pending results are lost without waiting
            CHECK(query_begin_hook(fb, f) && query_end_hook(fb, f));
            d->ring_ready = false;
            CHECK(query_result_hook(fb, f, false, v) == fb::QueryState::kLost);
            d->ring_ready = true;
            query_gpu();
            CHECK(query_result_hook(fb, f, false, v) == fb::QueryState::kReady);
            // more open intervals than a page of slots takes further pages
            std::vector<P::Query*> many;
            for (uint32_t k = 0; k < 20u; ++k) {
                many.push_back(query_create_hook(fb, abi::PipeQueryType::kSamplesPassed, 0));
                CHECK(many.back() && query_begin_hook(fb, many.back()));
            }
            int ended = 0;
            for (P::Query* m : many) ended += query_end_hook(fb, m);
            CHECK(ended == 20);
            query_gpu();
            int got = 0;
            for (P::Query* m : many) got += (query_result_hook(fb, m, false, v) == fb::QueryState::kReady) && v == 0u, query_destroy_hook(fb, m);
            CHECK(got == 20);
            // primitive queries: SAMPLE_STREAMOUTSTATS before and after; generated draws enable STREAMOUT_0..3_EN
            // without buffers (radeonsi), written ones count only into buffers
            {
                P::Query* pg = query_create_hook(fb, abi::PipeQueryType::kPrimsGenerated, 0);
                P::Query* pw = query_create_hook(fb, abi::PipeQueryType::kPrimsWritten, 0);
                CHECK(pg && pw && query_begin_hook(fb, pg) && query_begin_hook(fb, pw));
                qs.count_prims = true;
                const size_t r0 = g_ring.size();
                CHECK(draw(9, false));
                bool en = false, off = false;
                for (size_t i = r0; i + 2 < g_ring.size(); ++i)
                    if (g_ring[i] == pm4_type3(kPm4SetContextReg, 2u) && g_ring[i + 1] == (kCtxVgtStrmoutConfig - kPm4ContextRegBase) >> 2)
                        (g_ring[i + 2] == 0xFu ? en : off) = true;
                CHECK(en && off);
                qs.count_prims = false;
                CHECK(draw(6, false)); // not counted
                CHECK(query_end_hook(fb, pg) && query_end_hook(fb, pw));
                CHECK((query_result_hook(fb, pg, false, v) != fb::QueryState::kReady));
                query_gpu();
                CHECK((query_result_hook(fb, pg, false, v) == fb::QueryState::kReady) && v == 3u && (query_result_hook(fb, pw, false, v) == fb::QueryState::kReady) && v == 0u);
                query_destroy_hook(fb, pg), query_destroy_hook(fb, pw);
            }
            // statistics: PIPELINESTAT_START, SAMPLE_PIPELINESTAT before and after, each type its hardware counter
            {
                CHECK(qc.features2 & abi::kPipeFeat2PipelineStats);
                const uint32_t hw[abi::kPipeQueryStats] = {7, 6, 3, 4, 5, 2, 1, 0, 8, 9, 10};
                int good = 0;
                for (uint32_t k = 0; k < abi::kPipeQueryStats; ++k) {
                    P::Query* sq = query_create_hook(fb, static_cast<abi::PipeQueryType>(abi::kPipeQueryStatFirst + k), 0);
                    const bool ran = sq && query_begin_hook(fb, sq) && draw(6, false) && draw(3, false) && query_end_hook(fb, sq);
                    (void)draw(3, false); // after the end: not counted
                    query_gpu();
                    good += ran && query_result_hook(fb, sq, false, v) == fb::QueryState::kReady && v == 9u * (hw[k] + 1u);
                    if (sq) query_destroy_hook(fb, sq);
                }
                CHECK(good == static_cast<int>(abi::kPipeQueryStats) && g_stat_on);
                CHECK(!query_create_hook(fb, abi::PipeQueryType::kVsInvocations, 1));
            }
            const size_t pages = d->qpages.size();
            CHECK(query_begin_hook(fb, f) && query_end_hook(fb, f)); // f's pending interval holds a slot
            if (pages != 3u) std::printf("query pages %zu\n", pages);
            CHECK(pages == 3u && !query_pages_release(d));
            query_destroy_hook(fb, f); // its slot comes back once the fence passes
            query_gpu();
            P::Query* g = query_create_hook(fb, abi::PipeQueryType::kFence, 0);
            CHECK(g && query_begin_hook(fb, g) && query_end_hook(fb, g)); // reclaims the orphan
            query_gpu();
            CHECK((query_result_hook(fb, g, false, v) == fb::QueryState::kReady));
            query_destroy_hook(fb, g);
            CHECK(fb->hw_vram_reclaim(fb) && d->qpages.empty() && d->qfree.empty());
            pipe_shader_destroy_hook(fb, qvs), pipe_shader_destroy_hook(fb, qfs);
            (g_ring.clear(), g_ring_ran = 0);
        }
        auto big_fs = [](uint32_t salt) {
            S::Module m;
            m.stage = S::Stage::kFragment;
            const uint32_t in = m.input(S::Sem::kGeneric, 0), out = m.output(S::Sem::kColor, 0), t = m.temp();
            m.emit(S::Op::kMov, S::rdst(t), S::isrc(in));
            for (uint32_t i = 0; i < 20; ++i)
                m.emit(S::Op::kMad, S::rdst(t), S::rsrc(t), S::isrc(in), S::msrc(m.imm_f(float(salt), float(i), 1, 2)));
            m.emit(S::Op::kMov, S::odst(out), S::rsrc(t));
            return m;
        };
        auto same = [](const GcnPipeShader* sh) { return !std::memcmp(&g_vram[sh->code_off], sh->code, sh->code_bytes); };
        std::vector<GcnPipeShader*> fss;
        uint32_t in_tail = 0, in_take = 0, ok_code = 0;
        for (uint32_t i = 0; i < 400 && in_take < 10u; ++i) {
            auto* sh = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, big_fs(i)));
            if (!sh) {
                std::printf("shader %u: %s\n", i, d->base.pipe_reason ? d->base.pipe_reason : "?");
                break;
            }
            fss.push_back(sh);
            in_tail += sh->code_tail, in_take += !sh->code_tail && sh->code_off >= (8u << 20) && sh->code_off < (12u << 20);
            ok_code += same(sh) && sh->code_off % 256u == 0;
        }
        const uint32_t n0 = static_cast<uint32_t>(fss.size());
        CHECK(in_tail + in_take == n0 && in_tail >= 10u && in_take == 10u && ok_code == n0);
        // without more room, new shaders evict the least recently drawn ones (older tests' shaders first)
        limit = taken;
        GcnPipeShader* ev = nullptr;
        for (uint32_t i = n0; i < n0 + 200u && !ev; ++i) {
            auto* sh = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, big_fs(i)));
            if (!sh) break;
            fss.push_back(sh);
            for (GcnPipeShader* o : fss)
                if (!ev && !o->resident) ev = o;
        }
        CHECK(ev && fss.back()->resident && same(fss.back()) && taken <= limit);
        if (!ev) return 1;

        // a draw brings an evicted shader back; its scratch ring is sized from the larger per-lane need
        S::Module vm;
        vm.stage = S::Stage::kVertex;
        vm.input(S::Sem::kGeneric, 0);
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kPosition)), S::isrc(0));
        vm.emit(S::Op::kMov, S::odst(vm.output(S::Sem::kGeneric, 0)), S::isrc(0));
        auto* vs = reinterpret_cast<GcnPipeShader*>(pipe_shader_create_hook(fb, vm));
        CHECK(vs != nullptr);
        P::State ds;
        ds.vs = reinterpret_cast<P::Shader*>(vs), ds.fs = reinterpret_cast<P::Shader*>(ev);
        ds.color[0] = c8, ds.ncolor = 1;
        ds.vb[0].mem = {0x20000, 4096}, ds.vb[0].stride = 16;
        ds.attrib[0] = {0u, 0u, P::PipeFmt::kR32G32B32A32Float, 0u}, ds.nattrib = 1;
        P::Draw dd;
        dd.count = 3, dd.prim = abi::PipePrim::kTriangles;
        limit = 4u << 20;
        ev->uses_scratch = true, ev->scratch_lane_bytes = 1000u;
        reset();
        ok = pipe_draw_hook(fb, ds, dd);
        if (!ok) std::printf("draw: %s\n", d->base.pipe_reason ? d->base.pipe_reason : "?");
        r = parse();
        CHECK(ok && r.size() == 1u && ev->resident && same(ev) &&
              r[0].reg.at(kShSpiPgmLoPs) == static_cast<uint32_t>(ev->code_off >> 8));
        // 64000 bytes per wave in 1 KiB units, odd (63); a quarter of the 12 MiB offscreen VRAM fits 32 waves
        CHECK(d->scratch_wave_bytes == 63u * 1024u && d->scratch_waves == 32u);
        if (r.size() == 1u) {
            CHECK(r[0].reg.at(kCtxSpiTmpringSize) == (32u | 63u << 12) && (r[0].reg.at(kShSpiPgmLoPs + 12) & 1u) &&
                  !(r[0].reg.at(kShSpiPgmLoVs + 12) & 1u));
            const uint64_t tt = ud64(r[0], kShSpiUserDataPs0) + kGcnScratchDescDw * 4u;
            const uint32_t w3 = d->gen == GcnGen::kVi ? 0u : (7u << 12 | 4u << 15);
            CHECK(rdu(tt) == static_cast<uint32_t>(d->scratch_off) && rdu(tt + 4) == 1u << 31 &&
                  rdu(tt + 8) == 0xFFFFFFFFu && rdu(tt + 12) == (w3 | 1u << 19 | 3u << 21 | 1u << 23));
        }
        // a larger need replaces the ring; per-lane needs past the 13-bit WAVESIZE decline by name
        ev->scratch_lane_bytes = 1500u;
        CHECK(pipe_draw_hook(fb, ds, dd) && d->scratch_wave_bytes == 95u * 1024u && d->scratch_waves == 32u);
        ev->scratch_lane_bytes = 200000u;
        CHECK(!pipe_draw_supported_hook(fb, ds, dd) && why(*d, "scratch space", 200000u));
        CHECK(!pipe_draw_hook(fb, ds, dd) && why(*d, "scratch space", 200000u));
        ev->scratch_lane_bytes = 1500u;

        // reclaim: the scratch ring first, then shaders outside the tail pool, then nothing
        const uint64_t with_ring = taken;
        CHECK(fb->hw_vram_reclaim(fb) && d->scratch_waves == 0u && taken < with_ring);
        ds.fs = reinterpret_cast<P::Shader*>(fss.back());
        CHECK(pipe_draw_hook(fb, ds, dd) && fss.back()->resident && (fss.back()->code_tail || taken > 0u));
        while (fb->hw_vram_reclaim(fb)) {}
        uint32_t out_of_tail = 0;
        for (GcnPipeShader* sh : fss) out_of_tail += sh->resident && !sh->code_tail;
        CHECK(taken == 0u && out_of_tail == 0u);
        ds.fs = reinterpret_cast<P::Shader*>(ev);
        CHECK(pipe_draw_hook(fb, ds, dd) && ev->resident && same(ev) && d->scratch_waves == 32u);
        // 32 waves per active CU, never a multiple of 1024 (the Kabini locks up); the debug cap sets the count
        ev->scratch_lane_bytes = 16u;
        const uint32_t cu_waves[4][3] = {{2u, 0u, 64u}, {32u, 0u, 992u}, {0u, 0u, 32u}, {2u, 100u, 100u}};
        for (const auto& c : cu_waves) {
            while (fb->hw_vram_reclaim(fb)) {}
            d->num_cu = c[0], d->scratch_cap = c[1];
            reset();
            CHECK(pipe_draw_hook(fb, ds, dd) && d->scratch_waves == c[2] && d->scratch_wave_bytes == 1024u);
            r = parse();
            CHECK(r.size() == 1u && r[0].reg.at(kCtxSpiTmpringSize) == (c[2] | 1u << 12));
        }
        d->num_cu = 0u, d->scratch_cap = 0u;

        for (GcnPipeShader* sh : fss) pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(sh));
        pipe_shader_destroy_hook(fb, reinterpret_cast<P::Shader*>(vs));
        CHECK(fb->hw_vram_reclaim(fb) && taken == 0u && !fb->hw_vram_reclaim(fb));
        fb->vram_take = nullptr, fb->vram_give = nullptr;
    }

    // GART: past the FB and an AGP window, PTEs below gpu-srv's VRAM; a system BO maps its scattered pages
    // there, a blit draw samples it as a texture, a copy reads it by DMA; giving it back clears the PTEs
    {
        static std::vector<uint32_t> mmio(0x6000u / 4u, 0u);
        d->mmio = reinterpret_cast<uintptr_t>(mmio.data());
        auto reg = [](uintptr_t r) -> uint32_t& { return mmio[r / 4u]; };
        reg(kRegMcVmFbLocation) = 0x000F0000u;                      // [0, 256 MiB)
        reg(kRegMcVmSysAperLow) = 0u, reg(kRegMcVmSysAperHigh) = 0xFFFFu;
        reg(kRegMcVmAgpBot) = 0u, reg(kRegMcVmAgpTop) = 0u;           // firmware's live AGP [0, 4) MiB to host RAM 0
        const uint64_t vram0 = d->base.vram_bytes, table = (64ull << 20) / 4096u * 8u;
        reg(kRegMcVmSysAperDefault) = 0u, d->mc_default_off = vram0 + kMcDefaultPageRel; // in the tail above gpu-srv's heap
        CHECK(gcn_gart_init(d, 64ull << 20) == nullptr && fb->hw_sys_take && fb->hw_sys_give);
        CHECK(reg(kRegMcVmAgpBot) > reg(kRegMcVmAgpTop) && reg(kRegMcVmAgpBase) == 0u); // AGP closed
        CHECK(reg(kRegMcVmSysAperDefault) == (d->vram_mc_base + d->mc_default_off) >> 12 && d->mc_default_off >= vram0); // misses to the reserved page, not VRAM offset 0
        const uint64_t start = 256ull << 20;
        CHECK(d->gart_off == start && d->gart_bytes == (64ull << 20) && d->base.vram_bytes == vram0 - table &&
              d->gart_pt_off == vram0 - table);
        CHECK(reg(kRegVmContext0PtStart) == start >> 12 && reg(kRegVmContext0PtEnd) == ((start + (64ull << 20)) >> 12) - 1u &&
              reg(kRegVmContext0PtBase) == (vram0 - table) >> 12 && (reg(kRegVmContext0Cntl) & 7u) == 1u &&
              (reg(kRegMcVmMxL1TlbCntl) & 0x7Fu) == 0x5Bu && (reg(kRegVmL2Cntl) & 1u) &&
              reg(kRegVmContext0FaultDefault) == dma_bus(1, 1, 0) >> 12 && reg(kRegVmInvalidateRequest) == 1u);
        auto pte = [&](uint64_t off) {
            uint64_t v;
            std::memcpy(&v, &g_vram[d->gart_pt_off + (off - d->gart_off) / 4096u * 8u], 8);
            return v;
        };
        fb->sys_limit = 1u << 20;
        uint64_t off = 0;
        uint8_t* cpu = nullptr;
        reg(kRegVmInvalidateRequest) = 0u;
        const uint32_t h = g_dma_next;
        CHECK(fb->hw_sys_take(fb, 3u * 4096u + 100u, off, cpu) && off == start && cpu && fb->sys_used == 4u * 4096u &&
              reg(kRegVmInvalidateRequest) == 1u);
        bool ptes = true;
        for (uint32_t i = 0; i < 4; ++i) ptes &= pte(off + i * 4096u) == (dma_bus(h, 4, i) | kGcnPteSys);
        CHECK(ptes && pte(off + 4u * 4096u) == 0u);
        CHECK(gcn_mem_cpu(d, off + 5u, 10u) == cpu + 5 && !gcn_mem_cpu(d, off, 5u * 4096u) && gcn_mem_gpu(d, off, 4u * 4096u) &&
              !gcn_mem_gpu(d, off + 4u * 4096u, 4u) && gcn_mem_cpu(d, 0x1000u, 4u) == &g_vram[0x1000u]);
        uint64_t off2 = 0;
        uint8_t* cpu2 = nullptr;
        CHECK(!fb->hw_sys_take(fb, 1u << 20, off2, cpu2) && fb->sys_used == 4u * 4096u); // sys_limit
        // CPU writes land in the pages, the texture's T# addresses the GART
        uint32_t texel[64];
        for (uint32_t i = 0; i < 64; ++i) texel[i] = 0x01020304u * i;
        reset();
        CHECK(pipe_write_hook(fb, off + 256u, texel, sizeof(texel)) && run_ring_writes().size() == 1u &&
              !std::memcmp(cpu + 256, texel, sizeof(texel)));
        const P::Surface ts = surf(P::PipeFmt::kB8G8R8A8Unorm, 16, 16, off, 4);
        reset();
        ok = pipe_blit_hook(fb, dst, {0, 0, 8, 8}, ts, {0, 0, 16, 16}, abi::PipeFilter::kLinear, false, false);
        r = parse();
        CHECK(ok && r.size() == 1u && !d->base.pipe_reason);
        if (r.size() == 1u) {
            const uint64_t t = ud64(r[0], kShSpiUserDataPs0);
            CHECK(rdu(t) == static_cast<uint32_t>((d->vram_mc_base + off) >> 8) && (rdu(t + 4) & 0xFFu) == 0u);
        }
        reset();
        CHECK(pipe_copy_hook(fb, 0x500000u, off, 4096u) && g_dma.size() == 1u && g_dma[0].src == d->vram_mc_base + off &&
              !pipe_copy_hook(fb, 0x500000u, off, 5u * 4096u));
        fb->hw_sys_give(fb, off);
        ptes = true;
        for (uint32_t i = 0; i < 4; ++i) ptes &= pte(off + i * 4096u) == 0u;
        CHECK(ptes && fb->sys_used == 0u && !g_dma_mem.count(h) && !gcn_mem_cpu(d, off, 4u) && d->sys_maps.size() == 0u);
        // Pages refused: the GART range returns
        g_dma_fail = true;
        CHECK(!fb->hw_sys_take(fb, 4096u, off2, cpu2) && d->sys_maps.size() == 0u);
        g_dma_fail = false;
        CHECK(fb->hw_sys_take(fb, 4096u, off2, cpu2) && off2 == start);
        fb->hw_sys_give(fb, off2);
        CHECK(gcn_gart_init(d, 64ull << 20) == nullptr && d->base.vram_bytes == vram0 - table); // once
        d->mmio = 0;
    }

    // SH_MEM_* for every VMID through SRBM_GFX_CNTL, back to VMID 0; ALIGNMENT_MODE UNALIGNED, not PTR32
    {
        static std::vector<uint32_t> mmio(0x10000u / 4u, 0u);
        d->mmio = reinterpret_cast<uintptr_t>(mmio.data());
        const GcnGen g0 = d->gen;
        for (const GcnGen g : {GcnGen::kCik, GcnGen::kVi}) {
            d->gen = g;
            mmio[0x8C38u / 4u] = 0x5Au;
            gcn_sh_mem_init(d);
            CHECK(mmio[kRegSrbmGfxCntl / 4u] == 0u && mmio[kRegShMemConfig / 4u] == 0x19Cu &&
                  mmio[kRegShMemApe1Base / 4u] > mmio[kRegShMemApe1Limit / 4u] && mmio[kRegShMemBases / 4u] == 0u &&
                  mmio[0x8C38u / 4u] == 0x5Au); // SQC_POLICY untouched
        }
        d->gen = g0, d->mmio = 0;
    }
    // hw_fence_passed: a miss flushes the HDP and reads again (the fence written behind it counts); a GPU that hangs is
    // left to gpu-srv's hw_wait_idle (driver.cc, not linked here)
    {
        static std::vector<uint32_t> mmio(0xA000u / 4u, 0u), ring(kRingDwords, 0u), wb(1024u, 0u);
        static volatile uint32_t* s_wb = nullptr;
        GcnDev& l = *new GcnDev{};
        l.mmio = reinterpret_cast<uintptr_t>(mmio.data());
        l.ring_va = reinterpret_cast<uintptr_t>(ring.data()), l.wb_va = reinterpret_cast<uintptr_t>(wb.data());
        l.ring_ready = true, l.base.hw_3d_accel = true;
        l.fence_seq = 5, l.fence_wptr = l.ring_wptr = 100;
        wb[kWbFenceIdx] = 3;
        s_wb = wb.data();
        g_on_hdp = [] { s_wb[kWbFenceIdx] = 4; };
        CHECK(!gcn_fence_passed(&l.base, 5) && wb[kWbFenceIdx] == 4u && gcn_fence_passed(&l.base, 4));
        g_on_hdp = nullptr;
        CHECK(!gcn_fence_passed(&l.base, 5));
        delete &l;
    }
    // A ring timeout gives the ring up: queued work is lost, the device is lost (hw_lost) with its pipe hooks kept for
    // gpu-srv to refuse its work; a ring that answers its fence again clears it
    {
        static std::vector<uint32_t> mmio(0xA000u / 4u, 0u), ring(kRingDwords, 0u), wb(1024u, 0u);
        static GpuReset got;
        static int resets;
        GcnDev& l = *new GcnDev{};
        l.mmio = reinterpret_cast<uintptr_t>(mmio.data());
        l.ring_va = reinterpret_cast<uintptr_t>(ring.data()), l.wb_va = reinterpret_cast<uintptr_t>(wb.data());
        l.base.gpu_reset = [](FbDev*, const GpuReset& r) { got = r, ++resets; };
        l.base.pipe_draw = pipe_draw_hook, l.base.pipe_caps = fb->pipe_caps;
        l.ring_ready = true, l.base.hw_3d_accel = true;
        l.fence_seq = 5, l.fence_wptr = 80, l.ring_wptr = 100; // work after the last fence
        wb[kWbFenceIdx] = 3;
        mmio[kRegCpRb0Rptr / 4u] = 90;
        gcn_ring_disable(&l, 'i');
        CHECK(l.base.hw_lost && !l.ring_ready && !l.base.hw_3d_accel && l.reset_count == 1u && l.lost.where == 'i' &&
              l.lost.rptr == 90u);
        CHECK(resets == 1 && !got.ok && got.named && got.hung == 4u && got.last == 6u && l.fence_seq == 6u &&
              wb[kWbFenceIdx] == 6u && l.fence_wptr == l.ring_wptr && l.untracked);
        CHECK(l.base.pipe_draw == pipe_draw_hook && l.base.pipe_caps == fb->pipe_caps);
        l.pipeline_inited = true;
        gcn_ring_up(&l);
        CHECK(!l.base.hw_lost && l.ring_ready && !l.pipeline_inited && l.gs_rings_dirty && l.tess_rings_dirty);
        delete &l;
    }

    // ctl shows the settings boot scripts check after "set"
    {
        char sw[192];
        CHECK(hw_set_hook(fb, "tex_2d", 6, 0) && hw_set_hook(fb, "hiz", 3, 0) && hw_set_hook(fb, "ring_write", 10, 0));
        std::string a(sw, gcn_settings_str(d, sw, 0u));
        CHECK(a == " upload_gpu=1 ring_write=0 tex_2d=0 fast_clear=1 hiz=0 dma_clear=1 blit_draw=1 gfx_stores=1 msaa=1 tess=1 compute=1 fences=1");
        CHECK(hw_set_hook(fb, "tex_2d", 6, 1) && hw_set_hook(fb, "hiz", 3, 1) && hw_set_hook(fb, "ring_write", 10, 1) &&
              hw_set_hook(fb, "fast_clear", 10, 0) && hw_set_hook(fb, "upload_gpu", 10, 0));
        a.assign(sw, gcn_settings_str(d, sw, 0u));
        CHECK(a == " upload_gpu=0 ring_write=1 tex_2d=1 fast_clear=0 hiz=1 dma_clear=1 blit_draw=1 gfx_stores=1 msaa=1 tess=1 compute=1 fences=1");
        CHECK(hw_set_hook(fb, "tess", 4, 0) && !d->tess && hw_set_hook(fb, "tess", 4, 1) && d->tess);
        // compute 0: no compute feature for new contexts, dispatches refused
        abi::PipeCaps cc{};
        CHECK(hw_set_hook(fb, "compute", 7, 0) && !d->compute);
        pipe_caps_hook(fb, cc);
        CHECK(!(cc.features & abi::kPipeFeatCompute));
        a.assign(sw, gcn_settings_str(d, sw, 0u));
        CHECK(a.size() > 10 && a.find(" compute=0 fences=1") != std::string::npos);
        CHECK(hw_set_hook(fb, "compute", 7, 1) && d->compute);
        pipe_caps_hook(fb, cc);
        CHECK(cc.features & abi::kPipeFeatCompute);
        CHECK(hw_set_hook(fb, "fast_clear", 10, 1) && hw_set_hook(fb, "upload_gpu", 10, 1));
    }

    // trace: the op log keeps the newest entries within 6 KiB, blits with their pitches, levels, layers and path
    {
        CHECK(hw_set_hook(fb, "trace", 5, 1));
        const P::Surface a = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x500000u, 4), c = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 32, 0x510000u, 4);
        bool all = true;
        for (uint32_t i = 0; i < 1500; ++i) {
            reset();
            all = pipe_blit_hook(fb, a, {0, 0, 32, 16}, c, {0, 0, 64, 32}, abi::PipeFilter::kLinear, false, false) && all;
        }
        CHECK(all);
        P::Surface e = c;
        e.pitch = 512, e.width = 128;
        reset();
        CHECK(pipe_blit_hook(fb, a, {0, 0, 16, 16}, e, {0, 0, 16, 16}, abi::PipeFilter::kNearest, false, false));
        const std::string t(d->trace_ops.data(), d->trace_ops.size());
        const std::string last = t.substr(t.rfind(" op=") == std::string::npos ? 0 : t.rfind(" op="));
        CHECK(t.size() <= kTraceOpsBytes && t.size() > kTraceOpsBytes - 256u && t.compare(0, 4, " op=") == 0 &&
              last.find(",0,0,256,512,0,0," + std::to_string('D') + "/ok") != std::string::npos);
        // trace 2: blits and texture writes, no draws
        CHECK(hw_set_hook(fb, "trace", 5, 2) && d->trace_ops.size() == 0u);
        reset();
        bool tok = pipe_blit_hook(fb, a, {0, 0, 32, 16}, c, {0, 0, 64, 32}, abi::PipeFilter::kLinear, false, false);
        const std::string t2(d->trace_ops.data(), d->trace_ops.size());
        CHECK(tok && t2.find("op=blit:") != std::string::npos && t2.find("op=draw") == std::string::npos);
        CHECK(hw_set_hook(fb, "trace", 5, 1));
        reset();
        tok = pipe_blit_hook(fb, a, {0, 0, 32, 16}, c, {0, 0, 64, 32}, abi::PipeFilter::kLinear, false, false);
        CHECK(tok && std::string(d->trace_ops.data(), d->trace_ops.size()).find("op=draw") != std::string::npos);
        CHECK(hw_set_hook(fb, "trace", 5, 0));
    }

    // glGetTexImage of a large RGBA32F texture (glsuite tex_image_bands): libGL blits bands of rows of the texture
    // (linear, one level: rows of 24000 bytes) into a linear BO of the read width, then reads it
    {
        const uint32_t row = 1500u * 16u, h = 300u, band = 199u;
        P::Surface ts;
        ts.fmt = P::PipeFmt::kR32G32B32A32Float, ts.width = 1500, ts.height = h, ts.pitch = row, ts.mem = {0x100000u, uint64_t{row} * h};
        for (size_t i = 0; i < size_t{row} * h; ++i) g_vram[0x100000u + i] = static_cast<uint8_t>(i * 7u + i / 4093u);
        bool ok = true;
        uint32_t bad = 0;
        for (uint32_t y0 = 0; ok && y0 < h; y0 += band) {
            const uint32_t n = h - y0 < band ? h - y0 : band;
            P::Surface tmp = ts;
            tmp.height = n, tmp.mem = {0x900000u, uint64_t{row} * n};
            std::memset(&g_vram[0x900000u], 0xEE, size_t{row} * band);
            P::Blit b;
            b.dst[2] = 1500, b.dst[3] = static_cast<int32_t>(n), b.src[1] = static_cast<int32_t>(y0);
            b.src[2] = 1500, b.src[3] = static_cast<int32_t>(y0 + n), b.clip = {0, 0, 1500, n}, b.mask = abi::kPipeBlitColor;
            reset();
            const bool region = pipe_blit_region_hook(fb, tmp, ts, b);
            ok = region || pipe_blit_hook(fb, tmp, {0, 0, 1500, n}, ts, {0, y0, 1500, n}, abi::PipeFilter::kNearest, false, false);
            for (uint32_t r = 0; ok && r < n; ++r)
                bad += std::memcmp(&g_vram[0x900000u + size_t{r} * row], &g_vram[0x100000u + size_t{y0 + r} * row], row) != 0;
        }
        if (bad) std::printf("tex_image_bands: %u rows differ\n", bad);
        CHECK(ok && !bad);
    }

    // The same reads from a linear 11-level chain (tex_2d 0, as on the Kabini; pow2-padded: 22 MiB for 1500x300),
    // uploaded by the CPU and the GPU: rows of the chain pitch (24576 bytes) copied row by row
    {
        const bool t2d0 = d->tex_2d;
        d->tex_2d = false;
        const uint32_t row = 1500u * 16u, h = 300u, band = 199u;
        P::Texture t;
        t.fmt = P::PipeFmt::kR32G32B32A32Float, t.target = abi::PipeTexTarget::k2D, t.width = 1500, t.height = h, t.levels = 11;
        t.depth = 1, t.driver_layout = true;
        t.mem = {16u << 20, pipe_tex_size_hook(fb, t)};
        const uint64_t vb0 = d->base.vram_bytes;
        d->base.vram_bytes = 96u << 20;
        std::vector<uint8_t> px(size_t{row} * h);
        for (size_t i = 0; i < px.size(); ++i) px[i] = static_cast<uint8_t>(i * 7u + i / 4093u);
        for (int gpu = 0; gpu < 2; ++gpu) {
        d->upload_gpu = gpu;
        reset();
        bool ok = t.mem.size && t.mem.vram + t.mem.size <= (80u << 20) && pipe_tex_write_hook(fb, t, 0, 0, 0, 0, 1500, h, px.data());
        if (ok && gpu) ok = gpu_run();
        P::Surface ts;
        ts.fmt = t.fmt, ts.target = t.target, ts.width = 1500, ts.height = h, ts.tex_width = 1500, ts.tex_height = h;
        ts.depth = 1, ts.levels = 11, ts.mem = t.mem;
        uint32_t bad = 0;
        for (uint32_t y0 = 0; ok && y0 < h; y0 += band) {
            const uint32_t n = h - y0 < band ? h - y0 : band;
            P::Surface tmp;
            tmp.fmt = t.fmt, tmp.width = 1500, tmp.height = n, tmp.pitch = row, tmp.mem = {(80u << 20), uint64_t{row} * n};
            std::memset(&g_vram[(80u << 20)], 0xEE, size_t{row} * band);
            P::Blit b;
            b.dst[2] = 1500, b.dst[3] = static_cast<int32_t>(n), b.src[1] = static_cast<int32_t>(y0);
            b.src[2] = 1500, b.src[3] = static_cast<int32_t>(y0 + n), b.clip = {0, 0, 1500, n}, b.mask = abi::kPipeBlitColor;
            reset();
            const bool region = pipe_blit_region_hook(fb, tmp, ts, b);
            ok = region || pipe_blit_hook(fb, tmp, {0, 0, 1500, n}, ts, {0, y0, 1500, n}, abi::PipeFilter::kNearest, false, false);
            for (uint32_t r = 0; ok && r < n; ++r)
                bad += std::memcmp(&g_vram[(80u << 20) + size_t{r} * row], &px[size_t{y0 + r} * row], row) != 0;
        }
        CHECK(ok && !bad);
        }
        d->upload_gpu = true, d->base.vram_bytes = vb0, d->tex_2d = t2d0;
    }
    // glsuite blit_scaled_clipped: a 16x16 texture scaled to 90x90 into the window (rows top-down), whole, cut by a
    // scissor, and off the window; the clipped draws give the pixels of the whole blit
    {
        const uint32_t W = 1280, H = 768;
        P::Surface win = surf(P::PipeFmt::kB8G8R8A8Unorm, W, H, 0x100000u, 4), tex;
        tex.fmt = P::PipeFmt::kB8G8R8A8Unorm, tex.width = tex.height = 16, tex.pitch = 64, tex.mem = {0x600000u, 1024u};
        for (uint32_t i = 0; i < 256; ++i) {
            const uint32_t px = 0xff000000u | (i * 0x35a7c1u & 0xffffffu);
            std::memcpy(&g_vram[0x600000u + i * 4u], &px, 4);
        }
        std::vector<uint8_t> ref(g_vram.size());
        uint32_t bad_cases = 0;
        for (int up = 0; up < 2; ++up)
        for (int k = 0; k < 2; ++k)
            for (int c = 0; c < 3; ++c) {
                P::Blit b;
                const int32_t sx0 = k ? 16 : 0, sx1 = 16 - sx0;
                const int32_t o = c == 2 ? -80 : 0; // off the window: GL (-40, -40)-(50, 50)
                const int32_t hh = static_cast<int32_t>(H);
                b.src[0] = sx0, b.src[1] = 0, b.src[2] = sx1, b.src[3] = 16;
                b.dst[0] = 40 + o, b.dst[2] = 130 + o;
                b.dst[1] = up ? 40 + o : hh - 40 - o, b.dst[3] = up ? 130 + o : hh - 130 - o;
                b.clip = c == 1 ? P::Rect{53, up ? 61u : H - 61 - 38, 47, 38} : P::Rect{0, 0, W, H};
                b.mask = abi::kPipeBlitColor;
                std::memset(&g_vram[0x100000u], 0, size_t{win.pitch} * H);
                std::memcpy(ref.data(), g_vram.data(), g_vram.size());
                CHECK(gpu::sw::sw_pipe_blit_region(ref.data(), ref.size(), win, tex, b));
                reset();
                bool ok = pipe_blit_region_hook(fb, win, tex, b);
                if (!ok) { // gpu-srv's pipe_blit when the clip keeps the whole destination
                    const P::Rect dr{40u, up ? 40u : H - 130u, 90u, 90u}, sr{0u, 0u, 16u, 16u};
                    ok = c != 2 && pipe_blit_hook(fb, win, dr, tex, sr, abi::PipeFilter::kNearest, k == 1, !up);
                }
                std::vector<DrawRec> r = parse();
                for (const DrawRec& dr : r) ok = ok && eval_rect(dr, true);
                uint32_t bad = 0;
                for (uint32_t i = 0; i < size_t{win.pitch} * H; ++i) bad += g_vram[0x100000u + i] != ref[0x100000u + i];
                if (!ok || bad) std::printf("blit_scaled_clipped up %d %s %d: ok %d, %zu draws, %u bytes differ\n", up, k ? "mirrored" : "", c, ok, r.size(), bad);
                bad_cases += !ok || bad;
            }
        CHECK(bad_cases == 0u);
    }

    // piglit copyteximage-clipping: unscaled blits whose source rectangle leaves the source (window rows top-down or
    // not) draw the pixels inside it; those within the source stay with gpu-srv's exact rectangles
    {
        const P::Surface src = surf(P::PipeFmt::kR8G8B8A8Unorm, 64, 48, 0x600000u, 4), dst = surf(P::PipeFmt::kR8G8B8A8Unorm, 32, 32, 0x700000u, 4);
        for (uint32_t i = 0; i < 64u * 48u; ++i) {
            const uint32_t px = i * 0x9e3779b1u;
            std::memcpy(&g_vram[0x600000u + (i / 64u) * src.pitch + (i % 64u) * 4u], &px, 4);
        }
        std::vector<uint8_t> ref(g_vram.size());
        uint32_t bad_cases = 0;
        const int32_t at[4][2] = {{-8, 4}, {40, -10}, {-20, 30}, {50, 40}};
        for (int up = 0; up < 2; ++up)
            for (const auto& a : at) {
                P::Blit b;
                b.src[0] = a[0], b.src[2] = a[0] + 32, b.src[1] = up ? a[1] + 32 : a[1], b.src[3] = up ? a[1] : a[1] + 32;
                b.dst[2] = 32, b.dst[3] = 32, b.clip = {0, 0, 32, 32}, b.mask = abi::kPipeBlitColor;
                std::memset(&g_vram[0x700000u], 0xEE, size_t{dst.pitch} * 32u);
                std::memcpy(ref.data(), g_vram.data(), g_vram.size());
                CHECK(gpu::sw::sw_pipe_blit_region(ref.data(), ref.size(), dst, src, b));
                reset();
                bool ok = pipe_blit_region_hook(fb, dst, src, b);
                const std::vector<DrawRec> r = parse();
                ok = ok && r.size() == 1u;
                for (const DrawRec& dr : r) ok = ok && eval_rect(dr, true);
                uint32_t bad = 0;
                for (uint32_t i = 0; i < size_t{dst.pitch} * 32u; ++i) bad += g_vram[0x700000u + i] != ref[0x700000u + i];
                if (!ok || bad) std::printf("copyteximage clipping up %d at %d,%d: ok %d, %zu draws, %u bytes differ\n", up, a[0], a[1], ok, r.size(), bad);
                bad_cases += !ok || bad;
            }
        CHECK(bad_cases == 0u);
        P::Blit in;
        in.src[0] = 4, in.src[1] = 4, in.src[2] = 36, in.src[3] = 36, in.dst[2] = 32, in.dst[3] = 32, in.clip = {0, 0, 32, 32}, in.mask = abi::kPipeBlitColor;
        reset();
        CHECK(!pipe_blit_region_hook(fb, dst, src, in) && g_ring.empty());
    }
    // piglit getteximage-formats: unscaled copies of RGB9E5, which the CB does not write, draw its bits as R32_UINT
    // (mirrored rows here: the CP DMA copy takes the others)
    {
        P::Surface src = surf(P::PipeFmt::kR9G9B9E5Float, 8, 8, 0x600000u, 4), dst = surf(P::PipeFmt::kR9G9B9E5Float, 8, 8, 0x700000u, 4);
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t px = i * 0x9e3779b1u;
            std::memcpy(&g_vram[0x600000u + (i / 8u) * src.pitch + (i % 8u) * 4u], &px, 4);
        }
        std::memset(&g_vram[0x700000u], 0xEE, size_t{dst.pitch} * 8u);
        reset();
        bool ok = pipe_blit_hook(fb, dst, {0u, 0u, 8u, 8u}, src, {0u, 0u, 8u, 8u}, abi::PipeFilter::kLinear, false, true);
        const std::vector<DrawRec> r = parse();
        ok = ok && r.size() == 1u && !d->base.pipe_reason;
        if (ok) {
            const uint32_t info = r[0].reg.at(kCtxCbColor0Info);
            ok = (info >> 2 & 0x1Fu) == map_cb_fmt(P::PipeFmt::kR32Uint).data_fmt && (info >> 8 & 7u) == 4u;
        }
        for (const DrawRec& dr : r) ok = ok && eval_rect(dr, false);
        uint32_t bad = 0;
        for (uint32_t y = 0; y < 8; ++y)
            bad += std::memcmp(&g_vram[0x700000u + y * dst.pitch], &g_vram[0x600000u + (7u - y) * src.pitch], 32) != 0;
        CHECK(ok && !bad);
    }
    // glsuite texture_sub_image: a format-converting blit into a linear target 3 pixels wide (pitch 12 bytes, below
    // the CB's linear pitch granularity of max(8, 64 / bpe) pixels): rows land at the destination pitch only
    {
        const P::Surface src = surf(P::PipeFmt::kR8G8B8A8Unorm, 8, 8, 0x600000u, 4);
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t px = i * 0x9e3779b1u;
            std::memcpy(&g_vram[0x600000u + (i / 8u) * src.pitch + (i % 8u) * 4u], &px, 4);
        }
        P::Surface dst;
        dst.fmt = P::PipeFmt::kR8G8B8A8Unorm, dst.width = 3, dst.height = 4, dst.pitch = 12, dst.mem = {0x700000u, 48u};
        std::memset(&g_vram[0x700000u], 0xEE, 512);
        reset();
        bool ok = pipe_blit_hook(fb, dst, {0u, 0u, 3u, 4u}, src, {2u, 3u, 3u, 4u}, abi::PipeFilter::kNearest, true, false);
        const std::vector<DrawRec> r = parse();
        for (const DrawRec& dr : r) ok = ok && eval_rect(dr, false);
        for (const DmaOp& m : g_dma) // the copies out of staging follow the draws that fill it
            if (!m.fill) std::memmove(&g_vram[m.dst - d->vram_mc_base], &g_vram[m.src - d->vram_mc_base], m.bytes);
        uint32_t bad = 0;
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 0; x < 3; ++x)
                bad += std::memcmp(&g_vram[0x700000u + y * 12u + x * 4u], &g_vram[0x600000u + (3u + y) * src.pitch + (4u - x) * 4u], 4) != 0;
        for (uint32_t i = 48; i < 512; ++i) bad += g_vram[0x700000u + i] != 0xEE;
        CHECK(ok && !r.empty() && !bad);
    }

    sample_shading_cg();
    msaa_regs_cg();
    compute_tests();
    tess_emu_tests();
    vote_helper_tests();
    fp64_tests();
    fence_tests();
    std::printf("ring overshoot max %u dwords\n", g_over_max);
    std::printf("gcn_pipe_test: %d passed, %d failed\n", g_pass, g_fail);
    // GCN_IRD_DIFF=<dir>: the recorded shaders after the tests, on the device they set up
    if (const char* dir = std::getenv("GCN_IRD_DIFF")) return ird_diff(dir) || g_fail != 0;
    return g_fail != 0;
}
