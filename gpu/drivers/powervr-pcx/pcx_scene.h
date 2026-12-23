// PowerVR PCX2 scene core: a frame's triangles as ISP planes, TSP parameter blocks and per tile object lists, and the
// region stream with the support objects the ISP needs; knows nothing of the device, which hands in the parameter memories
// Port of the mesa-remeber pcx scene core (Source/disp.c, pkisp.c, dregion.c, dshade.c, dtex.c of the PowerVR Series 1
// release, Imagination Technologies, MIT)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/vec.h"
#include "drivers/powervr-pcx/pcx_regs.h"

namespace fb::pcx {

inline constexpr uint32_t kTile = 32, kTileShift = 5, kMaxTiles = 32; // per direction: 1024 pixels
inline constexpr uint32_t kTspFirstDword = 16;  // TSP blocks of a scene start here, below the reserved page's tables
inline constexpr uint32_t kDummyPlanes = 8, kDummyPlanesLarge = 32, kTransStartPlanes = 2, kPlaneCache = 1024;
inline constexpr uint32_t kObjPlanesMax = 0x3ff, kIspMaxDwords = kObjAddrMask + 1;
inline constexpr uint32_t kFogColBit24 = 0x01000000u, kCameraScale = 1023;
inline constexpr uint32_t kPmipMShift = 24, kPmipEShift = 18;
inline constexpr float kPlaneMagic = 1024.0f;
inline constexpr float kDepthScale = 0.01f;           // GL window z to ISP depth (larger is nearer)
inline constexpr float kLayerStep = 0.0125f, kLayerMax = 0.4f;
inline constexpr float kDepthFloor = 1.0f / (1u << 26); // just above the background

// Chip decisions of the scene
struct Caps {
    bool float_fix;        // the C erratum (PCX2_002)
    bool blend_factors;    // TSP bits 25 / 27 (PCX2_003)
    bool surface_bilinear; // TSP bit 17 (PCX2_003)
    uint32_t plane_min, plane_lim;
};

// Parameter memories of one render
struct Buffers {
    uint32_t* const* isp_block = nullptr; // plane area (little-endian words) from TLB space 0, in blocks of 2^block_shift dwords
    uint32_t block_shift = 0;
    uint32_t isp_dwords = 0;
    uint32_t region_dwords = 0; // room of the region stream
    uint32_t slot_dwords = 0;   // objects never cross these boundaries (the blocks), 0: contiguous
    uint32_t* tsp = nullptr;    // TSP blocks, host copy
    uint32_t tsp_dwords = 0;
    volatile uint32_t* tsp_dev = nullptr; // the local memory they are copied to at a render
    uint32_t tsp_tag_base = 0;  // tag (8 byte unit of local memory) of tsp[0]
};

// Fixed textures in the reserved page (texture control words with address)
struct SupportTex {
    uint32_t white; // 2 x 2 white 555
    uint32_t ramp;  // 32 x 32 white 4444, alpha 15 - (x >> 1)
};

// Vertex as the core takes it: y down window coordinates, the depth value of the depth mapping (larger is nearer),
// 0xAARRGGBB colours, the fog factor (255 no fog) in the specular alpha
struct Vert {
    float x, y, z, rhw;
    uint32_t color, spec;
    float s, t, q;
};

enum Kind : uint8_t { kFlat, kSmooth, kTex, kTexSmooth };
enum Pass : uint8_t { kPassOpaque, kPassOTrans, kPassTrans };
enum Depth : uint8_t { kDepthTest, kDepthPainter };
enum Alpha : uint8_t { kAlphaConst, kAlphaVertex, kAlphaLum, kAlphaLumA, kAlphaInvLum, kAlphaLumDark, kAlphaUnpremul };
enum Smooth : uint8_t { kSmoothShared, kSmoothFlat, kSmoothSplit }; // shared hue + intensity, vertex average, split hues
inline constexpr uint8_t kCullPos = 1, kCullNeg = 2; // positive y down area: clockwise on the screen

// Per primitive state
struct State {
    uint32_t ctrl = 0; // TSP control bits without colour and exponent
    Kind kind = kFlat;
    Pass pass = kPassOpaque;
    Depth depth = kDepthTest;
    Alpha alpha = kAlphaConst;
    Smooth smooth = kSmoothShared;
    uint8_t cull = 0;
    uint8_t gtrans = 0;      // 0 opaque .. 15 transparent
    bool highlight = false;  // flat highlight word from the specular colour
    bool hl_pass = false;    // smooth highlight by an extra pass
    bool fog_pass = false;   // vertex fog by an extra pass
    bool ramp_bilinear = false; // the pass samples its ramp bilinearly
    bool sortable = false;   // translucent without depth writes: back to front
    bool tie_first = false;  // GL_LESS / GREATER: the earlier object wins equal depths
    bool white = false;      // base colour white (GL_REPLACE)
    bool add_spec = false;   // untextured smooth: colour sum into the vertex colours
    bool mipmap = false;
    bool scissor = false;
    bool const_uv = false;   // untextured through the white texel
    bool proj = false;       // vertex q valid
    bool lod_centroid = true;
    uint8_t rebase_s = 0, rebase_t = 0; // 1: by integers (repeat), 2: even integers (mirror)
    uint32_t texword = 0;
    float tex_size = 32.0f;
    float half_texel = 0.0f;
    float us = 1.0f, vs = 1.0f, uo = 0.0f, vo = 0.0f; // s' = s * us + uo
    int mip_bias = 0;
    float depth_bias = 0.0f;
    float wscale = 0.0f; // depth = rhw * wscale + z (W buffer), 0: z
    uint32_t fog_color = 0;
    int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0; // scissor, y down, exclusive
};

inline constexpr uint32_t kPassHist = 8;

enum class Full : uint8_t { kNone, kPlanes, kRegion, kTsp, kTile, kHost };

struct RenderInfo {
    const uint32_t* region = nullptr; // host order
    uint32_t region_dwords = 0;
    uint32_t isp_used = 0, tsp_used = 0; // dwords
    uint32_t fogamount = 0, fogcol = 0, clip_x1 = 0, camera = 0;
    uint32_t width = 0, height = 0;
    uint32_t tiles = 0, objects = 0, passes = 0, pass_max = 0;
    uint32_t pass_hist[kPassHist]{}; // tiles with geometry by passes incl. extras: 0, 1, 2, 3-4, 5-8, 9-16, 17-32, more
};

struct Stats {
    uint64_t tris = 0, culled = 0, flat_planes = 0, smooth_flat = 0, splits = 0, renders = 0, partial = 0;
};

// Triangle setup shared by the plane and TSP packers, det > 0
struct Setup {
    const Vert* v[3];
    float x[3], y[3]; // offset by -0.5: planes are sampled at integers
    float adj[3][3];  // adjoint of the screen xy matrix
    float inv_det;
    uint32_t color, spec; // provoking vertex
};

class Scene {
public:
    bool init(const Caps& caps, const SupportTex& tex);
    // A render into buf at w x h (at most 1024 x 1024)
    bool begin(const Buffers& buf, uint32_t w, uint32_t h);
    void reset(); // drops the geometry (full clears)
    void set_clear(bool clear, uint32_t rgb);
    void set_fog(uint32_t fogamount, uint32_t rgb);
    void set_bg_depth(float d);
    // A depth clear to d after depth tested geometry (clip: not the far end), optionally of a rectangle: a new layer
    bool layer(float d, bool clip);
    bool layer_rect(int x0, int y0, int x1, int y1, float d, bool clip);
    bool empty() const { return !has_geometry_; }

    // False when a parameter memory or a tile's budget is full: render the scene so far and retry
    bool tri(const State& st, const Vert* v0, const Vert* v1, const Vert* v2);
    bool rect(int x0, int y0, int x1, int y1, float z, uint32_t rgb); // opaque flat, y down, exclusive

    bool finish(RenderInfo& info); // region stream of the render

    // Band renders: the frame's primitives recorded, after an overflow only recorded
    void record(bool on) { rec_ = on; }
    void defer() { deferred_ = true; }
    bool deferred() const { return deferred_; }
    bool recording() const { return rec_; }
    bool replay(const Buffers& buf, uint32_t ty0, uint32_t ty1, bool drop);
    void rec_reset();

    // Keeping the target: listed[tile] for the tiles the render lists without a copy yet; then per tile the texture word
    // of a 32 x 32 16 bit copy of the target tile (0: none) becomes its background
    void keep_tiles(uint8_t* listed) const;
    bool set_keep(const uint32_t* texword, bool bilinear);

    uint32_t xtiles() const { return xtiles_; }
    uint32_t ytiles() const { return ytiles_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    bool clearing() const { return clear_; }
    bool fogged() const { return fog_; }
    void flush_tsp(); // the TSP blocks since the last render into local memory
    Stats& stats_rw() { return stats_; }
    uint32_t layers() const { return layers_; }
    Full full() const { return full_; }
    const Stats& stats() const { return stats_; }
    uint32_t tsp_pos() const { return tsp_pos_; }
    size_t nbins() const { return bins_.size(); }
    float bg_depth() const { return bg_depth_; }

private:
    struct Box {
        int x0, y0, x1, y1; // inclusive
        bool clipped;
    };
    struct Edge {
        float a, b, c; // inside >= 0
    };
    struct Bin {
        uint32_t word;
        uint16_t tile;
        uint8_t list;
        uint8_t tie;
        uint32_t tobj;
    };
    struct TObj {
        int16_t x0, y0, x1, y1;
        float key;
        uint32_t hl_word, fog_word;
        bool sortable, anchored;
        uint16_t nedge;
        uint32_t edge0;
    };
    struct Mark {
        uint32_t isp_pos, tsp_pos, nbins, ntobjs, ntedges, region_est;
        bool has_geometry;
    };
    struct DReg {
        int x0, y0, x1, y1;
        float off, dc;
        bool clip;
    };
    struct RecOp {
        uint8_t type, light;
        uint32_t state, first;
        int32_t x0, y0, x1, y1;
        float z, za, zb;
        uint32_t rgb;
    };
    struct Rs {
        uint32_t* p;
        uint32_t n, cap, planes, passes;
        bool overflow;
    };
    struct DRegIter {
        uint32_t i;
        float off, dc;
        bool clip;
    };

    void wplane(uint32_t pos, float a, float b, float c, uint32_t instr, uint32_t tag);
    void wflat(uint32_t pos, float c, uint32_t instr, uint32_t tag) { wplane(pos, 0.0f, 0.0f, c, instr, tag); }
    uint32_t tag_of(uint32_t tsp_dword) const { return buf_.tsp_tag_base + (tsp_dword >> 1); }
    uint32_t isp_alloc(uint32_t planes);
    uint32_t tsp_alloc(uint32_t dwords);
    void tsp_flat(uint32_t pos, uint32_t ctrl, uint32_t rgb);
    void tsp_transparent(uint32_t pos);
    void support_objects();
    void reset_geometry();
    bool clip_box(const State& st, float minx, float miny, float maxx, float maxy, Box& b, uint32_t& nsc, uint8_t& m) const;
    uint32_t scissor_planes(const State& st, uint32_t pos, uint8_t m);
    bool budget(const Box& b, uint32_t planes);
    bool add_bin(uint32_t tile, uint32_t list, uint32_t word, uint32_t tobj);
    bool bin_object(const State& st, const Box& b, const Edge* e, uint32_t ne, uint32_t word, uint32_t planes, uint32_t hl_word,
                    uint32_t fog_word, uint32_t tobj);
    float painter_depth(const Box& b) const;
    void track_depth(const Box& b, float a, float bb, float c);
    void depth_plane(const Setup& t, const float z[3], float bias, float& pa, float& pb, float& pc);
    bool edges_needed(const Edge*& e, uint32_t& n, const Box& b, uint8_t sc_mask);
    bool emit_object(const State& st, const Setup& t, const float z[3], const Edge* e, uint32_t ne, const Box& b, uint32_t nsc,
                     uint8_t sc);
    void mark(Mark& m) const;
    void restore(const Mark& m);
    bool tri_plane(const State& st, const Vert* v0, const Vert* v1, const Vert* v2, float* out);
    bool tri_core(const State& st, const Vert* v0, const Vert* v1, const Vert* v2, const Vert* pv);
    bool tri_split(const State& st, const Vert* v0, const Vert* v1, const Vert* v2, uint32_t level);
    bool tri_emit(const State& st, const Vert* v0, const Vert* v1, const Vert* v2);
    bool rect_emit(int x0, int y0, int x1, int y1, float z, uint32_t rgb);
    bool dreg_next(DRegIter& it, const State* st, float minx, float miny, float maxx, float maxy, int r[4]);
    void dreg_end(const DRegIter& it);
    bool tri_regions(const State& st, const Vert* v0, const Vert* v1, const Vert* v2);
    bool rect_regions(int x0, int y0, int x1, int y1, float z, uint32_t rgb);
    bool layer_apply(float d, bool clip);
    bool layer_rect_apply(int x0, int y0, int x1, int y1, float d, bool clip);
    RecOp* rec_op(uint8_t type);
    uint32_t keep_object(uint32_t tile, uint32_t texword, bool bilinear);

    // region stream
    void rs_put(Rs& r, uint32_t w);
    void rs_obj(Rs& r, uint32_t w);
    void rs_flush(Rs& r, uint32_t w);
    bool key_less(uint32_t a, uint32_t b) const;
    void sort_run(uint32_t* o, uint32_t n);
    void obj_mask(const TObj& o, const int16_t* bx, int tx0, int ty0, uint32_t* m);
    void pass_mask_build(uint32_t p, uint32_t n, int tx0, int ty0);
    uint32_t assign_passes(uint32_t first, uint32_t count, int tx0, int ty0, uint32_t& nobj);
    void rs_list_pass(Rs& r, uint32_t first, uint32_t count, uint32_t list);
    uint32_t list_planes(uint32_t first, uint32_t count, uint32_t list) const;
    void emit_tile(Rs& r, uint32_t tx, uint32_t ty, uint32_t first, uint32_t count, RenderInfo& info);

    Caps caps_{};
    SupportTex tex_{};
    Buffers buf_{};
    uint32_t width_ = 0, height_ = 0, xtiles_ = 0, ytiles_ = 0;
    uint32_t isp_pos_ = 0, tsp_pos_ = 0, tsp_flushed_ = 0;
    uint32_t bg_clear_ = 0, bg_keep_ = 0, flush_ptr_ = 0, tflush_ptr_ = 0, trans_ptr_ = 0, dummy_ptr_ = 0, dummy_large_ptr_ = 0;
    bool clear_ = false;
    uint32_t clear_color_ = 0;
    float bg_depth_ = 0.0f;
    bool has_geometry_ = false;
    Full full_ = Full::kNone;
    uint32_t region_est_ = 0;
    uint32_t tile_planes_[kMaxTiles * kMaxTiles]{};
    float tile_depth_[kMaxTiles * kMaxTiles]{};
    uint32_t tile_start_[kMaxTiles * kMaxTiles + 1]{}, tile_count_[kMaxTiles * kMaxTiles]{};
    gpu::Vec<Bin> bins_, sorted_;
    gpu::Vec<TObj> tobjs_;
    gpu::Vec<Edge> tedges_, kedges_;
    uint8_t bin_tie_ = 0;
    bool fog_ = false;
    uint32_t fogamount_ = 0, fogcol_ = 0;
    gpu::Vec<uint32_t> region_;
    gpu::Vec<uint32_t> order_, order_tmp_, pass_of_;
    gpu::Vec<int16_t> pass_box_;   // 4 per pass
    gpu::Vec<uint32_t> pass_mask_; // 32 rows per pass
    gpu::Vec<uint8_t> pass_flags_;
    gpu::Vec<uint32_t> omask_;     // 32 rows per object of the tile
    gpu::Vec<uint8_t> omask_ok_;
    gpu::Vec<int64_t> mx_, mdx_;
    gpu::Vec<uint16_t> mzi_;
    gpu::Vec<uint8_t> mleft_;
    bool next_anchored_ = false;
    bool zp_valid_ = false;
    float zp_a_ = 0.0f, zp_b_ = 0.0f, zp_c_ = 0.0f;
    float layer_off_ = 0.0f, layer_dc_ = 0.0f, layer_top_ = 0.0f;
    bool layer_clip_ = false;
    uint32_t layers_ = 0;
    gpu::Vec<DReg> dreg_, dreg_tmp_;
    gpu::Vec<uint32_t> keep_word_;
    uint32_t band_ty0_ = 0, band_ty1_ = 0;
    bool rec_ = false, deferred_ = false;
    gpu::Vec<RecOp> rec_ops_;
    gpu::Vec<Vert> rec_verts_;
    gpu::Vec<State> rec_states_;
    Stats stats_{};
};

// TSP block packing (pcx_tsp.cc)
uint32_t tsp_dwords(const State& st);
void tsp_pack(const State& st, const Setup& t, uint32_t* out);
void tsp_pack_extra(const State& st, const Setup& t, uint32_t texword, uint32_t rgb, const float k[3], uint32_t* out);
uint32_t smooth_get_i(uint32_t c0, uint32_t c1, uint32_t c2, float inv_det, float inten[3]);
bool hue_differs(uint32_t c0, uint32_t c1, uint32_t c2);
bool spec_const(const Setup& t);
uint32_t avg_555_top(uint32_t c0, uint32_t c1, uint32_t c2);

constexpr uint32_t le32(uint32_t v) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(v);
#else
    return v;
#endif
}

} // namespace fb::pcx
