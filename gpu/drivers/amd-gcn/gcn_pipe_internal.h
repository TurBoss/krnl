// AMD Radeon GCN (GFX6 SI / GFX7 CIK / GFX8 VI) gpu::pipe internal shared declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/mem.h"
#include "core/util/prim_aa.h"
#include "core/util/sw_pipe.h"
#include "drivers/amd-gcn/gcn_internal.h"

namespace fb::gcn::pipe_priv {

namespace P = gpu::pipe;
namespace S = gpu::shader;

constexpr uint32_t kPipeMaxUnits   = kGcnTexUnits;
constexpr uint32_t kPipeMaxCbufs   = P::kMaxCbufs; // uniforms in 0, uniform blocks bound as buffers after it
constexpr uint32_t kPipeMaxTargets = P::kMaxTargets; // CB_COLOR0..7

inline uint32_t f32_bits(float f) {
    uint32_t u = 0u;
    __builtin_memcpy(&u, &f, 4);
    return u;
}

inline GcnDev* gcn_dev(FbDev* self) { return reinterpret_cast<GcnDev*>(self); }

// Declines a pipe operation with the reason gpu-srv reports (FbDev::pipe_reason)
inline bool no(const GcnDev* d, const char* why, uint32_t val = FbDev::kPipeNoReasonVal) {
    return pipe_decline(d->base, why, val);
}
inline GcnPipeShader* gcn_sh(P::Shader* s) { return reinterpret_cast<GcnPipeShader*>(s); }

inline uintptr_t vram_cpu(const GcnDev* d, uint64_t off) { return d->shader_va - d->shader_vram_off + off; }

inline uint32_t lin_pitch_align(uint32_t bpp) { return bpp >= 4u ? 64u : 256u / bpp; }
inline uint32_t lin_pitch_bytes(uint32_t row, uint32_t bpp) {
    const uint32_t a = lin_pitch_align(bpp) * bpp;
    return (row + a - 1u) / a * a;
}
inline uint32_t tex_blk(P::PipeFmt f) { return P::fmt_info(f).compressed ? 4u : 1u; }
inline bool dev_in(const GcnDev* d, uint16_t lo, uint16_t hi) { return d->device_id >= lo && d->device_id <= hi; }
inline bool gcn_hawaii(const GcnDev* d) { return dev_in(d, 0x67A0u, 0x67BFu); }
inline uint32_t gcn_offchip_wg_bytes(const GcnDev* d) { return gcn_hawaii(d) ? 4096u * 4u : 8192u * 4u; }

// Cache sync after shader stores: L1 and L2 write back and invalidate (TC_ACTION_ENA alone invalidates on VI)
inline uint32_t coher_l2(const GcnDev* d) {
    return kCoherTcActionEna | kCoherTcl1ActionEna | (d->gen == GcnGen::kVi ? kCoherTcWbActionEna : 0u);
}

struct CbFmtDesc {
    uint32_t data_fmt = 0u;
    uint32_t num_type = 0u;  // CB NUMBER_TYPE: 0 UNORM, 1 SNORM, 4 UINT, 5 SINT, 6 SRGB, 7 FLOAT
    uint32_t comp_swap = 0u; // 0=STD(RGBA), 1=ALT(BGRA), 2=STD_REV(ABGR, BGR)
    uint32_t col_fmt = 4u;   // SPI_SHADER_COL_FORMAT of the export
    uint32_t bpp = 4u;
    bool     is_float = false;
    bool     valid = false;
    bool     internal = false; // raw copies of internal draws only
};
constexpr uint32_t kCbNumUnorm = 0u, kCbNumSnorm = 1u, kCbNumUint = 4u, kCbNumSint = 5u, kCbNumSrgb = 6u,
                   kCbNumFloat = 7u;

struct ImgFmtDesc {
    uint32_t data_fmt = 0u;
    uint32_t num_fmt = 0u;
    uint8_t  swz[4] = {4u, 5u, 6u, 7u}; // GCN DST_SEL: 0=0, 1=1, 4=X, 5=Y, 6=Z, 7=W
    uint32_t bpp = 4u;
    bool     valid = false;
    bool     internal = false; // plane views of internal depth copies only
};

struct VtxFmtDesc {
    uint32_t data_fmt = 0u;
    uint32_t num_fmt = 0u;
    uint8_t  swz[4] = {4u, 5u, 6u, 7u};
    bool     valid = false;
};

struct DrawShaders {
    GcnPipeShader *vx = nullptr, *gs = nullptr, *vs = nullptr, *fs = nullptr, *ls = nullptr, *hs = nullptr, *tes = nullptr;
};

struct TessLayout {
    uint32_t patches = 0u, lds = 0u;
    uint32_t hs[6] = {}, tes[4] = {};
};

struct MsView {
    uint64_t mc = 0;
    uint32_t pitch = 0, tile = 0;
};

struct VbHold {
    GcnDev* d;
    explicit VbHold(GcnDev* x) : d(x) { ++d->vb_hold; }
    ~VbHold() { --d->vb_hold; }
};

struct GcnCmask {
    uint64_t off = 0u, bytes = 0u;
    uint32_t slice_tile_max = 0u, align = 256u;
};

enum MetaSh : uint32_t {
    kMetaVs, kMetaEmpty, kMetaClear, kMetaFetch, kMetaSample,
    kMetaFetchZ, kMetaSampleZ, kMetaDetileZS, kMetaStencilBit,
    kMetaFetchMs, kMetaFetchMsZ, kMetaStencilBitMs, kMetaResolve2, kMetaResolve4, kMetaResolve8, kMetaClampGroups,
    kMetaUpload, kMetaDownload,
};
static_assert(kMetaDownload + 1u == kGcnMetaShaders);

template <class Emit>
inline void emit_border_base(const GcnDev* d, bool compute, Emit&& emit) {
    if (!d->bc_cap) return;
    const uint64_t mc = d->vram_mc_base + d->bc_off;
    const uint32_t v[2] = {static_cast<uint32_t>(mc >> 8), static_cast<uint32_t>(mc >> 40)};
    if (!compute) pm4_set_context_reg_seq(emit, kCtxTaBcBaseAddr, v, d->gen == GcnGen::kSi ? 1u : 2u);
    else if (d->gen == GcnGen::kSi) pm4_set_config_reg(emit, kCfgTaCsBcBaseAddrSi, v[0]);
    else pm4_set_uconfig_reg(emit, kUcTaCsBcBaseAddr, v[0]), pm4_set_uconfig_reg(emit, kUcTaCsBcBaseAddr + 4u, v[1]);
}

// --- Core / code residency / scratch / compute / queries (gcn_pipe.cc) ---
void code_free(GcnDev* d, GcnPipeShader* sh);
bool code_evict(GcnDev* d, GcnPipeShader* const* keep, uint32_t nkeep, bool tail);
bool code_resident(GcnDev* d, GcnPipeShader* const* set, uint32_t n);
uint32_t scratch_waves(const GcnDev* d);
bool scratch_release(GcnDev* d);
bool scratch_ring(GcnDev* d, uint32_t lane_bytes);
const char* img_entry(const GcnDev* d, const P::Image& im, GcnImgEntry& e, uint32_t& val);
bool build_img_table(GcnDev* d, const P::Image* imgs, const GcnPipeShader* cs, uint64_t& mc);
bool col_upload(GcnDev* d, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                uint32_t h, const uint8_t* data, bool& done);
bool col_download(GcnDev* d, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                  uint32_t h, uint8_t* data, bool& done);
bool query_pages_release(GcnDev* d);
bool so_position(GcnDev* d, uint64_t start, uint64_t end, bool append, uint64_t& off);
bool so_appendable(const GcnDev* d, uint64_t start);
void so_forget(GcnDev* d, uint64_t start, uint64_t end);

// --- State / formats / shaders / layouts / metadata (gcn_pipe_state.cc) ---
CbFmtDesc map_cb_fmt(P::PipeFmt f);
uint32_t spi_comp_mask(uint32_t col_fmt);
ImgFmtDesc map_tex_fmt(P::PipeFmt f);
VtxFmtDesc map_vtx_fmt(P::PipeFmt f);
uint32_t map_cmp(abi::PipeCompare c);
uint32_t map_blend_factor(abi::PipeBlendFactor f);
uint32_t map_blend_eq(abi::PipeBlendEq eq);
uint32_t map_wrap(abi::PipeWrap w);
uint32_t map_prim(abi::PipePrim p, bool* ok);
VtxFmtDesc map_img_fmt(P::PipeFmt f);
uint8_t compose_swz(const uint8_t fmt_swz[4], uint8_t swz_enum);
uint32_t img_type(const P::Texture& t);
void write_vsharp(volatile uint32_t* dst, uint64_t mc, uint32_t stride, uint32_t num_records,
                  uint32_t data_fmt, uint32_t num_fmt, const uint8_t swz[4]);
void write_ring_vsharp(volatile uint32_t* dst, uint64_t mc, uint32_t stride, uint32_t num_records, bool swizzle,
                       uint32_t istride, GcnGen gen);
void pipe_caps_hook(FbDev* self, abi::PipeCaps& c);
GcnPipeShader* shader_upload(GcnDev* d, const S::Module& ir, const GcnCgOpts& opts);
abi::PipePrim tes_prim(const GcnTessIo& t);
bool draw_shaders(GcnDev* d, const P::State& st, abi::PipePrim prim, DrawShaders& ds);
uint32_t gcn_num_se(const GcnDev* d);
void gs_ring_bytes(const GcnDev* d, const GcnPipeShader* gs, uint32_t& esgs, uint32_t& gsvs);
void gs_rings_release(GcnDev* d);
bool gs_rings(GcnDev* d, uint32_t esgs, uint32_t gsvs);
bool distributed_tess(const GcnDev* d);
void tess_rings_release(GcnDev* d);
bool tess_rings(GcnDev* d);
bool tess_layout(const GcnDev* d, const GcnPipeShader* hs, uint32_t icp, bool primid, TessLayout& t);
P::Blend cb_blend(const P::Blend& b);
uint32_t logic_rop3(const P::State& st, bool* mixed = nullptr);
bool dual_src(const P::State& st);
GcnPipeShader* fs_for_targets(GcnDev* d, GcnPipeShader* fs, const P::State& st, abi::PipePrim prim);
GcnPipeShader* gs_create(GcnDev* d, const S::Module& ir);
P::Shader* pipe_shader_create_hook(FbDev* self, const S::Module& ir);
void pipe_shader_destroy_hook(FbDev* self, P::Shader* s);
uint32_t map_stencil_op(abi::PipeStencilOp op);
uint32_t half_12p4(float px);
bool tri_prim(abi::PipePrim p);
bool line_raster(const P::State& st, abi::PipePrim p);
bool point_raster(const P::State& st, abi::PipePrim p);
uint32_t map_poly_mode(abi::PipePolyMode m);
bool ms_surf_layout(const GcnDev* d, const P::Surface& s, GcnMsLayout& l);
uint64_t ms_base(const GcnDev* d, uint64_t vram, const GcnMsLayout& l);
bool ms_tex_view(const GcnDev* d, const P::Texture& t, MsView& v);
bool db_layout(const P::Surface& s);
bool zs_surf_layout(const P::Surface& s, GcnZsLayout& l);
const char* zs_refusal(const GcnDev* d, const P::Surface& zs, GcnZsLayout& l, uint32_t& val);
bool zs_layered_ok(const GcnDev* d, const P::Surface& zs);
uint64_t pipe_zs_size_hook(FbDev* self, abi::PipeFmt fmt, uint32_t width, uint32_t height, uint32_t pitch);
bool col_chain(const P::Texture& t);
bool col_chain_level(const GcnDev* d, const P::Texture& t, uint32_t level, uint32_t layer, GcnTexLevel& l,
                     GcnMacroLayout* ml = nullptr);
bool col_chain_level0(GcnDev* d, const P::Texture& t, GcnTexLevel& l);
void chain_forget(GcnChainCache& c, uint64_t lo, uint64_t hi);
bool col_layout(const P::Surface& s);
P::Texture chain_tex(const P::Surface& s);
bool col_tiled_level(const GcnDev* d, const P::Surface& s, GcnTexLevel& l);
bool col_cmask(const GcnDev* d, const P::Texture& t, GcnCmask& c);
GcnFastClear* fc_find(GcnDev* d, uint64_t vram);
void fc_drop(GcnDev* d, uint64_t lo, uint64_t hi);
bool fc_resolve_tex(GcnDev* d, const P::Texture& t, uint32_t level0);
bool hz_level0(const P::Surface& s, P::Surface& z, uint32_t& slices);
GcnHiz* hz_find(GcnDev* d, uint64_t vram);
void hz_drop(GcnDev* d, uint64_t lo, uint64_t hi);
GcnHiz* hz_of(GcnDev* d, const P::Surface& s, bool make = false, bool init = true);
bool hz_resolve_state(GcnDev* d, const P::State& st);
P::Surface col_linear(const GcnDev* d, const P::Surface& s);
bool col_layered_ok(const GcnDev* d, const P::Surface& s);
uint64_t pipe_tex_size_hook(FbDev* self, const P::Texture& t);
uint32_t pipe_fmt_caps_hook(FbDev* self, abi::PipeFmt f);

struct ColorViews {
    P::State& st;
    P::Surface saved[P::kMaxTargets];
    ColorViews(const GcnDev* d, P::State& s) : st(s) {
        for (uint32_t i = 0u; i < P::kMaxTargets; ++i) saved[i] = st.color[i], st.color[i] = col_linear(d, st.color[i]);
    }
    ~ColorViews() {
        for (uint32_t i = 0u; i < P::kMaxTargets; ++i) st.color[i] = saved[i];
    }
};

// --- Draw validation, descriptors, and draw submission (gcn_pipe_draw.cc) ---
bool tex_stage_ok(GcnDev* d, const P::State& st, uint32_t stg, const GcnPipeShader* sh);
bool pipe_draw_supported_hook(FbDev* self, const P::State& st, const P::Draw& dr);
uint64_t build_cbuf_table(GcnDev* d, const P::State& st, uint32_t stg, uint32_t mask);
uint64_t build_tex_table(GcnDev* d, const P::State& st, uint32_t stg, uint32_t mask, bool scratch, bool stipple = false,
                         uint32_t sbuf_mask = 0u, uint64_t img_mc = 0u);
void cpu_write_wait(GcnDev* d, uint64_t lo, uint64_t hi);
bool pipe_draw_hook(FbDev* self, P::State& st, const P::Draw& dr);

// --- Meta shaders, clears, ring writes, and blits (gcn_pipe_blit.cc) ---
GcnPipeShader* meta_shader(GcnDev* d, MetaSh id);
P::State* meta_state(GcnDev* d);
bool fc_eliminate(GcnDev* d, uint64_t vram);
bool hz_decompress(GcnDev* d, uint64_t vram);
bool fc_resolve_state(GcnDev* d, const P::State& st);
bool pipe_clear_hook(FbDev* self, P::State& st, const P::Clear& c);
bool ring_write(GcnDev* d, uint64_t dst, uint64_t pitch, const uint8_t* s, uint32_t row, uint32_t rows);
bool pipe_write_rows_hook(FbDev* self, uint64_t dst, uint64_t pitch, const void* data, uint32_t row, uint32_t rows);
bool pipe_write_hook(FbDev* self, uint64_t dst, const void* data, uint32_t bytes);
bool pipe_copy_hook(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes);
const char* blit_draw_refusal(const P::Surface& ds, const P::Surface& ss, uint32_t& val);
uint32_t zs_band_rows(const GcnDev* d, uint32_t row_bytes, uint32_t h);
uint64_t zs_staging(GcnDev* d, uint32_t bytes, volatile uint32_t** cpu);
bool blit_draw(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const P::Rect& sr,
               abi::PipeFilter filter, bool mirror_x, bool mirror_y);
void hw_vram_free_hook(FbDev* self, uint64_t vram_off, uint64_t bytes);
bool hw_read_rect_hook(FbDev* self, uint64_t vram_off, uint32_t level_off, uint32_t pitch, uint32_t x, uint32_t y,
                       uint32_t w, uint32_t h, uint32_t* dst);
bool col_copy(GcnDev* d, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, uint8_t* data, bool upload);
bool pipe_tex_read_hook(FbDev* self, const P::Texture& tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h, void* data);
bool pipe_tex_write_hook(FbDev* self, const P::Texture& tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, const void* data);
bool pipe_blit_region_hook(FbDev* self, const P::Surface& ds, const P::Surface& ss, const P::Blit& b);
bool pipe_blit_hook(FbDev* self, const P::Surface& dsurf, const P::Rect& dr, const P::Surface& ssurf, const P::Rect& sr,
                    abi::PipeFilter filter, bool mirror_x, bool mirror_y);

} // namespace fb::gcn::pipe_priv
