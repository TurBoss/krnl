// PowerVR PCX2 scene core: triangles as ISP objects (a depth plane, one perpendicular plane per edge, scissor planes,
// duplicated depth planes for extra passes), binned per 32 x 32 tile, and the region stream with the background, padding
// and flush objects and the translucent passes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/powervr-pcx/pcx_scene.h"

#include "core/shader/fmath.h"

namespace fb::pcx {

namespace fm = gpu::fmath;

namespace {

constexpr uint32_t kTileReserve = 64;      // per tile planes kept for padding, flushes and pass starts
constexpr uint32_t kRegionTileWords = 48;  // region words reserved per tile
constexpr uint32_t kBlkClear = kTspFirstDword, kBlkFlush = kBlkClear + 2, kBlkTrans = kBlkFlush + 2, kBlkFixedEnd = kBlkTrans + 8;
constexpr bool kVignetteFix = true;        // pad the opaque pass over the plane cache
constexpr float kSplitMinDet = 64.0f;
constexpr uint32_t kSplitDepth = 2;
constexpr uint32_t kMagicFloatFixBits = 0x31000000u; // 2^-29

enum List : uint8_t { kListOpaque, kListOpaqueHl, kListOpaqueFog, kListOTrans, kListOTransHl, kListOTransFog, kListTrans };
enum RecType : uint8_t { kRecTri, kRecRect, kRecLayer, kRecZPlane };
constexpr uint8_t kPassAnchored = 1, kPassMaskOk = 2;

inline float minf(float a, float b) { return a < b ? a : b; }
inline float maxf(float a, float b) { return a > b ? a : b; }
inline int mini(int a, int b) { return a < b ? a : b; }
inline int maxi(int a, int b) { return a > b ? a : b; }
inline int ceili(float x) { return -fm::ifloor(-x); }
inline uint32_t pcount(uint32_t w) { return w >> kObjPlanesShift & kObjPlanesMax; }

template <class T> bool need(gpu::Vec<T>& v, size_t n) { return v.size() >= n || v.resize(n); }

inline double clampd(double v, double m) { return v > m ? m : v < -m ? -m : v; }
// Integral double below 2^62 to int64 through two 32 bit halves: 32 bit targets lack the int64 conversion helpers
inline int64_t i64_of(double v) {
    const double h = fm::floor_d(v * 0x1p-32);
    return static_cast<int64_t>(static_cast<int32_t>(h)) * 4294967296 + static_cast<int64_t>(static_cast<uint32_t>(v - h * 0x1p32));
}

uint32_t avg_color(uint32_t a, uint32_t b) { return ((a >> 1) & 0x7f7f7f7fu) + ((b >> 1) & 0x7f7f7f7fu) + (a & b & 0x01010101u); }

// Screen space midpoint, texture coordinates perspective correct
void midpoint(Vert& m, const Vert* a, const Vert* b) {
    const float wa = a->rhw, wb = b->rhw, iw = 1.0f / (wa + wb);
    m.x = 0.5f * (a->x + b->x), m.y = 0.5f * (a->y + b->y), m.z = 0.5f * (a->z + b->z), m.rhw = 0.5f * (wa + wb);
    m.color = avg_color(a->color, b->color), m.spec = avg_color(a->spec, b->spec);
    m.s = (a->s * wa + b->s * wb) * iw, m.t = (a->t * wa + b->t * wb) * iw, m.q = (a->q * wa + b->q * wb) * iw;
}

float vert_depth(const State& st, const Vert* v) { return st.wscale != 0.0f ? v->rhw * st.wscale + v->z : v->z; }
float depth_value(const State& st, const Vert* v, float painter) { return st.depth == kDepthPainter ? painter : vert_depth(st, v); }

void fog_factors(const Setup& t, float k[3]) {
    for (uint32_t i = 0; i < 3; ++i) k[i] = 1.0f - static_cast<float>(t.v[i]->spec >> 24) * (1.0f / 255.0f);
}

uint32_t highlight_color(const Setup& t, float k[3]) {
    uint32_t r = 0, g = 0, b = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t c = t.v[i]->spec, cr = c >> 16 & 0xff, cg = c >> 8 & 0xff, cb = c & 0xff;
        const uint32_t cm = cr > cg ? (cr > cb ? cr : cb) : (cg > cb ? cg : cb);
        r += cr, g += cg, b += cb;
        k[i] = static_cast<float>(cm) * (1.0f / 255.0f);
    }
    const uint32_t m = r > g ? (r > b ? r : b) : (g > b ? g : b);
    if (!m) return 0;
    return (r * 255 / m) << 16 | (g * 255 / m) << 8 | (b * 255 / m);
}

void setup_adjoint(Setup& t) {
    t.adj[0][0] = t.y[1] - t.y[2], t.adj[0][1] = t.y[2] - t.y[0], t.adj[0][2] = t.y[0] - t.y[1];
    t.adj[1][0] = t.x[2] - t.x[1], t.adj[1][1] = t.x[0] - t.x[2], t.adj[1][2] = t.x[1] - t.x[0];
    t.adj[2][0] = t.x[1] * t.y[2] - t.x[2] * t.y[1], t.adj[2][1] = t.x[2] * t.y[0] - t.x[0] * t.y[2];
    t.adj[2][2] = t.x[0] * t.y[1] - t.x[1] * t.y[0];
}

} // namespace

// One IEEE plane, little-endian
void Scene::wplane(uint32_t pos, float a, float b, float c, uint32_t instr, uint32_t tag) {
    uint32_t* p = buf_.isp_block[pos >> buf_.block_shift] + (pos & ((1u << buf_.block_shift) - 1));
    const uint32_t ci = fm::bits(c);
    p[0] = le32(fm::bits(a)), p[1] = le32(fm::bits(b));
    p[2] = caps_.float_fix && (ci & 0x7fffffffu) <= kMagicFloatFixBits ? 0 : le32(ci); // NaN stays above
    p[3] = le32(instr | tag << kTagShift);
}

// Objects never cross a TLB slot (GetStartOfObject)
uint32_t Scene::isp_alloc(uint32_t planes) {
    const uint32_t n = planes * 4;
    uint32_t pos = isp_pos_;
    if (buf_.slot_dwords && pos / buf_.slot_dwords != (pos + n - 1) / buf_.slot_dwords) pos = (pos / buf_.slot_dwords + 1) * buf_.slot_dwords;
    if (pos + n > kIspMaxDwords || pos + n > buf_.isp_dwords || region_est_ > buf_.region_dwords) {
        full_ = region_est_ > buf_.region_dwords ? Full::kRegion : Full::kPlanes;
        return ~0u;
    }
    isp_pos_ = pos + n;
    return pos;
}

// TSP blocks start at even dwords
uint32_t Scene::tsp_alloc(uint32_t dwords) {
    const uint32_t pos = tsp_pos_;
    dwords = (dwords + 1) & ~1u;
    if (pos + dwords > buf_.tsp_dwords || tag_of(pos + dwords) >= (1u << 18)) {
        full_ = Full::kTsp;
        return ~0u;
    }
    tsp_pos_ = pos + dwords;
    return pos;
}

void Scene::tsp_flat(uint32_t pos, uint32_t ctrl, uint32_t rgb) {
    if (pos < tsp_flushed_) tsp_flushed_ = pos;
    buf_.tsp[pos] = le32(ctrl | (rgb >> 16 & 0xff));
    buf_.tsp[pos + 1] = le32(rgb << 16);
}

// The 2 x 2 white texel at global translucency 15 (PackTexasTransparent)
void Scene::tsp_transparent(uint32_t pos) {
    uint32_t* t = buf_.tsp + pos;
    if (pos < tsp_flushed_) tsp_flushed_ = pos;
    t[0] = le32(kTspTexture | kTspTrans | kTspDisableFog | 0xfu << kTspGTransShift);
    t[1] = 0, t[2] = le32(1), t[3] = 0;
    t[4] = le32(tex_.white << 16), t[5] = 0;
    t[6] = le32(tex_.white & 0xffff0000u), t[7] = 0;
}

bool Scene::init(const Caps& caps, const SupportTex& tex) {
    caps_ = caps, tex_ = tex;
    return caps.plane_lim >= 2 * kPlaneCache;
}

// Support objects (AddDummyPlanesL): background C = depth, flush C = -1, translucent flush, begin translucent
// (begin_trans + rev_invis), the 8 and 32 plane padding dummies
void Scene::support_objects() {
    const uint32_t clear = tag_of(kBlkClear), flush = tag_of(kBlkFlush), trans = tag_of(kBlkTrans);
    uint32_t pos = 0;
    bg_clear_ = obj_pointer(1, pos), wflat(pos, bg_depth_, kForwVisibFp, clear), pos += 4;
    bg_keep_ = obj_pointer(1, pos), wflat(pos, bg_depth_, kForwVisibFp, trans), pos += 4;
    flush_ptr_ = obj_pointer(1, pos), wflat(pos, -1.0f, kForwVisibFp, flush), pos += 4;
    tflush_ptr_ = obj_pointer(1, pos), wflat(pos, -1.0f, kForwVisibFp, trans), pos += 4;
    trans_ptr_ = obj_pointer(kTransStartPlanes, pos);
    wflat(pos, -1.0f, kBeginTrans, trans), wflat(pos + 4, -1.0f, kRevInvis, trans);
    pos += kTransStartPlanes * 4;
    dummy_ptr_ = obj_pointer(kDummyPlanes, pos);
    wflat(pos, -1.0f, kForwVisibFp, flush);
    for (uint32_t i = 1; i < kDummyPlanes; ++i) wflat(pos + i * 4, -1.0f, kRevInvis, flush);
    pos += kDummyPlanes * 4;
    dummy_large_ptr_ = obj_pointer(kDummyPlanesLarge, pos);
    wflat(pos, -1.0f, kForwVisibFp, flush);
    for (uint32_t i = 1; i < kDummyPlanesLarge; ++i) wflat(pos + i * 4, -1.0f, kRevInvis, flush);
    pos += kDummyPlanesLarge * 4;
    isp_pos_ = pos;
    for (uint32_t i = 0; i < kBlkFixedEnd; ++i) buf_.tsp[i] = 0;
    tsp_flushed_ = 0;
    tsp_flat(kBlkClear, kTspDisableFog, clear_color_);
    tsp_flat(kBlkFlush, kTspDisableFog, 0);
    tsp_transparent(kBlkTrans);
    tsp_pos_ = kBlkFixedEnd;
}

void Scene::reset_geometry() {
    for (size_t i = 0; i < keep_word_.size(); ++i) keep_word_[i] = 0;
    layer_off_ = layer_dc_ = layer_top_ = 0.0f;
    layer_clip_ = false;
    layers_ = 0;
    dreg_.clear(), bins_.clear(), tobjs_.clear(), tedges_.clear();
    has_geometry_ = false;
    full_ = Full::kNone;
    region_est_ = xtiles_ * ytiles_ * kRegionTileWords + 4;
    for (uint32_t i = 0; i < xtiles_ * ytiles_; ++i) tile_planes_[i] = 0, tile_depth_[i] = bg_depth_;
    support_objects();
}

void Scene::set_bg_depth(float d) {
    if (d == bg_depth_) return;
    bg_depth_ = d;
    wflat(0, d, kForwVisibFp, tag_of(kBlkClear));
    wflat(4, d, kForwVisibFp, tag_of(kBlkTrans));
    for (uint32_t i = 0; i < xtiles_ * ytiles_; ++i) tile_depth_[i] = maxf(tile_depth_[i], d);
}

void Scene::reset() {
    reset_geometry();
    rec_reset();
}

bool Scene::begin(const Buffers& buf, uint32_t w, uint32_t h) {
    if (!w || !h || w > kMaxDim || h > kMaxDim) return false;
    buf_ = buf;
    if (buf_.tsp_dwords < kBlkFixedEnd + 64 || buf_.isp_dwords < 4096 || buf_.region_dwords < 4096) return false;
    width_ = w, height_ = h;
    xtiles_ = (w + kTile - 1) >> kTileShift, ytiles_ = (h + kTile - 1) >> kTileShift;
    clear_ = fog_ = false;
    bg_depth_ = 0.0f;
    band_ty0_ = 0, band_ty1_ = ytiles_;
    reset();
    return true;
}

void Scene::set_clear(bool clear, uint32_t rgb) {
    clear_ = clear, clear_color_ = rgb & 0xffffff;
    tsp_flat(kBlkClear, kTspDisableFog, clear_color_);
}

void Scene::set_fog(uint32_t fogamount, uint32_t rgb) {
    fog_ = true, fogamount_ = fogamount, fogcol_ = kFogColBit24 | (rgb & 0xffffff);
}

// Pixel box of the planes' integer sample points, clipped; false: empty
bool Scene::clip_box(const State& st, float minx, float miny, float maxx, float maxy, Box& b, uint32_t& nsc, uint8_t& sc) const {
    const int x0 = ceili(maxf(minx, -65536.0f)), y0 = ceili(maxf(miny, -65536.0f));
    const int x1 = fm::ifloor(minf(maxx, 65536.0f)), y1 = fm::ifloor(minf(maxy, 65536.0f));
    int cx0 = 0, cy0 = static_cast<int>(band_ty0_ << kTileShift), cx1 = static_cast<int>(width_) - 1;
    int cy1 = mini(static_cast<int>(band_ty1_ << kTileShift), static_cast<int>(height_)) - 1;
    uint8_t m = 0;
    if (st.scissor) {
        if (x0 < st.sx0 && (st.sx0 & (kTile - 1))) m |= 1;
        if (x1 >= st.sx1 && (st.sx1 & (kTile - 1)) && st.sx1 < static_cast<int>(width_)) m |= 2;
        if (y0 < st.sy0 && (st.sy0 & (kTile - 1))) m |= 4;
        if (y1 >= st.sy1 && (st.sy1 & (kTile - 1)) && st.sy1 < static_cast<int>(height_)) m |= 8;
        cx0 = maxi(cx0, st.sx0), cy0 = maxi(cy0, st.sy0), cx1 = mini(cx1, st.sx1 - 1), cy1 = mini(cy1, st.sy1 - 1);
    }
    b.x0 = maxi(x0, cx0), b.y0 = maxi(y0, cy0), b.x1 = mini(x1, cx1), b.y1 = mini(y1, cy1);
    if (b.x0 > b.x1 || b.y0 > b.y1) return false;
    b.clipped = b.x0 != x0 || b.y0 != y0 || b.x1 != x1 || b.y1 != y1;
    sc = m, nsc = static_cast<uint32_t>(__builtin_popcount(m));
    return true;
}

// Scissor edges as perpendicular planes, inside >= 0 at integer samples
uint32_t Scene::scissor_planes(const State& st, uint32_t pos, uint8_t m) {
    if (m & 1) wplane(pos, 1.0f, 0.0f, 0.5f - static_cast<float>(st.sx0), kForwPerp, 0), pos += 4;
    if (m & 2) wplane(pos, -1.0f, 0.0f, static_cast<float>(st.sx1) - 0.5f, kForwPerp, 0), pos += 4;
    if (m & 4) wplane(pos, 0.0f, 1.0f, 0.5f - static_cast<float>(st.sy0), kForwPerp, 0), pos += 4;
    if (m & 8) wplane(pos, 0.0f, -1.0f, static_cast<float>(st.sy1) - 0.5f, kForwPerp, 0), pos += 4;
    return pos;
}

bool Scene::budget(const Box& b, uint32_t planes) {
    const uint32_t lim = caps_.plane_lim - kTileReserve - (kVignetteFix ? kPlaneCache : 0);
    for (int ty = b.y0 >> kTileShift; ty <= b.y1 >> kTileShift; ++ty)
        for (int tx = b.x0 >> kTileShift; tx <= b.x1 >> kTileShift; ++tx)
            if (tile_planes_[static_cast<uint32_t>(ty) * xtiles_ + static_cast<uint32_t>(tx)] + planes > lim) {
                full_ = Full::kTile;
                return false;
            }
    return true;
}

bool Scene::add_bin(uint32_t tile, uint32_t list, uint32_t word, uint32_t tobj) {
    if (!bins_.push({word, static_cast<uint16_t>(tile), static_cast<uint8_t>(list), bin_tie_, tobj})) {
        full_ = Full::kHost;
        return false;
    }
    return true;
}

// One object into the tiles of its box the edges reach; extras of opaque objects into the highlight and fog lists
bool Scene::bin_object(const State& st, const Box& b, const Edge* e, uint32_t ne, uint32_t word, uint32_t planes,
                       uint32_t hl_word, uint32_t fog_word, uint32_t tobj) {
    const int tx0 = b.x0 >> kTileShift, tx1 = b.x1 >> kTileShift, ty0 = b.y0 >> kTileShift, ty1 = b.y1 >> kTileShift;
    const bool test = e && (tx1 - tx0 > 1 || ty1 - ty0 > 1);
    const uint32_t list = st.pass == kPassOpaque ? kListOpaque : st.pass == kPassOTrans ? kListOTrans : kListTrans;
    const uint32_t cost = planes + (list == kListTrans ? kTransStartPlanes + 1 : 0);
    uint32_t words = list == kListTrans ? 3 : 1;
    if (list != kListTrans) words += !!hl_word + !!fog_word;
    bin_tie_ = st.tie_first;
    for (int ty = ty0; ty <= ty1; ++ty)
        for (int tx = tx0; tx <= tx1; ++tx) {
            const uint32_t tile = static_cast<uint32_t>(ty) * xtiles_ + static_cast<uint32_t>(tx);
            if (test) {
                const float px0 = static_cast<float>(tx << kTileShift), py0 = static_cast<float>(ty << kTileShift);
                const float px1 = px0 + kTile - 1, py1 = py0 + kTile - 1;
                bool out = false;
                for (uint32_t i = 0; i < ne && !out; ++i)
                    out = e[i].a * (e[i].a > 0.0f ? px1 : px0) + e[i].b * (e[i].b > 0.0f ? py1 : py0) + e[i].c < 0.0f;
                if (out) continue;
            }
            if (!add_bin(tile, list, word, tobj)) return false;
            if (list != kListTrans) {
                if (hl_word && !add_bin(tile, list + 1, hl_word, 0)) return false;
                if (fog_word && !add_bin(tile, list + 2, fog_word, 0)) return false;
            }
            tile_planes_[tile] += cost + (hl_word ? 4 : 0) + (fog_word ? 4 : 0);
            region_est_ += words;
        }
    has_geometry_ = true;
    return true;
}

// Z_BUFFER_SIM: painter objects in front of all before in their tiles, so later depth tested geometry nearer than the
// earlier geometry of those tiles still covers them, as GL writes no depth without the test
float Scene::painter_depth(const Box& b) const {
    float m = 0.0f;
    for (int ty = b.y0 >> kTileShift; ty <= b.y1 >> kTileShift; ++ty)
        for (int tx = b.x0 >> kTileShift; tx <= b.x1 >> kTileShift; ++tx)
            m = maxf(m, tile_depth_[static_cast<uint32_t>(ty) * xtiles_ + static_cast<uint32_t>(tx)]);
    const float f = m + 1.0f / 2147483648.0f;
    return f > m ? f : fm::from_bits(fm::bits(m) + 1);
}

// Nearest depth of the plane a x + b y + c per tile of the box
void Scene::track_depth(const Box& b, float a, float bb, float c) {
    for (int ty = b.y0 >> kTileShift; ty <= b.y1 >> kTileShift; ++ty) {
        const int p0 = ty << kTileShift, p1 = p0 + kTile - 1;
        const float y0 = static_cast<float>(maxi(b.y0, p0)), y1 = static_cast<float>(mini(b.y1, p1));
        const float dy = maxf(bb * y0, bb * y1);
        for (int tx = b.x0 >> kTileShift; tx <= b.x1 >> kTileShift; ++tx) {
            const int q0 = tx << kTileShift, q1 = q0 + kTile - 1;
            const float x0 = static_cast<float>(maxi(b.x0, q0)), x1 = static_cast<float>(mini(b.x1, q1));
            float& td = tile_depth_[static_cast<uint32_t>(ty) * xtiles_ + static_cast<uint32_t>(tx)];
            td = maxf(td, c + dy + maxf(a * x0, a * x1));
        }
    }
}

// Depth plane over a setup (PackISPCore), flat when A / B would overflow the plane precision
void Scene::depth_plane(const Setup& t, const float z[3], float bias, float& pa, float& pb, float& pc) {
    const float z0 = (z[0] - z[2]) * t.inv_det, z1 = (z[1] - z[2]) * t.inv_det;
    const float a = z0 * t.adj[0][0] + z1 * t.adj[0][1];
    const float b = z0 * t.adj[1][0] + z1 * t.adj[1][1];
    const float c = z0 * t.adj[2][0] + z1 * t.adj[2][1] + z[2] + bias;
    auto fits = [](float pa, float pb, float pc) { return fm::fabs(pa + pb + pc * (1.0f / kPlaneMagic)) + fm::fabs(pa) + fm::fabs(pb) <= 1.0f / kPlaneMagic; };
    if (!fits(a, b, c)) {
        // the 20 bit A / B overflow: a flatter plane through the centroid keeps the inside within the vertices' depths
        // (vendor and Mesa: flat at z[2], which puts thin triangles in front of what hides most of them)
        const float xc = (t.x[0] + t.x[1] + t.x[2]) * (1.0f / 3.0f), yc = (t.y[0] + t.y[1] + t.y[2]) * (1.0f / 3.0f);
        const float zc = (z[0] + z[1] + z[2]) * (1.0f / 3.0f) + bias;
        float s = 1.0f;
        do s *= 0.5f, pa = a * s, pb = b * s, pc = zc - pa * xc - pb * yc;
        while (!fits(pa, pb, pc) && s > 1e-6f);
        if (!fits(pa, pb, pc)) pa = pb = 0.0f, pc = zc;
        ++stats_.flat_planes;
        return;
    }
    pa = a, pb = b, pc = c;
}

// Edges that hold over every sample the object can reach (its box, out to the tile edges where no scissor plane bounds
// it) need no plane; false: one excludes all of them
bool Scene::edges_needed(const Edge*& e, uint32_t& ne, const Box& b, uint8_t sc_mask) {
    if (!b.clipped) return true; // every edge passes through a vertex inside an unclipped box
    const float x0 = static_cast<float>(sc_mask & 1 ? b.x0 : b.x0 & ~static_cast<int>(kTile - 1));
    const float x1 = static_cast<float>(sc_mask & 2 ? b.x1 : b.x1 | static_cast<int>(kTile - 1));
    const float y0 = static_cast<float>(sc_mask & 4 ? b.y0 : b.y0 & ~static_cast<int>(kTile - 1));
    const float y1 = static_cast<float>(sc_mask & 8 ? b.y1 : b.y1 | static_cast<int>(kTile - 1));
    auto lo = [&](const Edge& g) { return g.c + g.a * (g.a > 0.0f ? x0 : x1) + g.b * (g.b > 0.0f ? y0 : y1); };
    uint32_t n = 0;
    for (uint32_t i = 0; i < ne; ++i) {
        const Edge& g = e[i];
        const float hi = g.c + g.a * (g.a > 0.0f ? x1 : x0) + g.b * (g.b > 0.0f ? y1 : y0);
        const float m = (fm::fabs(g.a) + fm::fabs(g.b)) * (1.0f / 32.0f); // 1/32 pixel: the plane precision decides nothing
        if (hi < -m) return false;
        if (lo(g) < m) ++n;
    }
    if (n == ne || !need(kedges_, n)) return true;
    n = 0;
    for (uint32_t i = 0; i < ne; ++i)
        if (lo(e[i]) < (fm::fabs(e[i].a) + fm::fabs(e[i].b)) * (1.0f / 32.0f)) kedges_[n++] = e[i];
    e = kedges_.data(), ne = n;
    return true;
}

// The object behind a setup: planes [depth, edges.., layer clip, scissor.., highlight extra, fog extra], the TSP block
// and its extras, the bins
bool Scene::emit_object(const State& st, const Setup& t, const float z[3], const Edge* e, uint32_t ne, const Box& b, uint32_t nsc,
                        uint8_t sc) {
    if (!edges_needed(e, ne, b, sc)) return ++stats_.culled, true;
    const bool clip = layer_clip_ && st.depth == kDepthTest;
    const uint32_t base = 1 + ne + clip + nsc;
    const bool hl = st.hl_pass && !(st.highlight && spec_const(t)), fg = st.fog_pass; // one flat highlight word serves
    const uint32_t planes = base + hl + fg;
    const uint32_t tdw = (tsp_dwords(st) + 1) & ~1u;
    const uint32_t isp_save = isp_pos_, tsp_save = tsp_pos_, est_save = region_est_;
    const size_t nbins_save = bins_.size(), nedges_save = tedges_.size();
    uint32_t hl_word = 0, fog_word = 0, tobj = 0;
    if (!budget(b, planes + 8)) return false;
    const uint32_t pos = isp_alloc(planes);
    if (pos == ~0u) return false;
    uint32_t tpos = tsp_alloc(tdw + (hl ? 8 : 0) + (fg ? 8 : 0));
    if (tpos == ~0u) return isp_pos_ = isp_save, false;
    const uint32_t tag = tag_of(tpos);
    float a, bb, c;
    if (zp_valid_) {
        a = zp_a_, bb = zp_b_, c = zp_c_ + layer_off_;
    } else {
        depth_plane(t, z, st.depth_bias, a, bb, c);
        if (st.depth != kDepthPainter) c += layer_off_;
    }
    wplane(pos, a, bb, c, kForwVisibFp, tag);
    uint32_t p = pos + 4;
    for (uint32_t i = 0; i < ne; ++i, p += 4) wplane(p, e[i].a, e[i].b, e[i].c, kForwPerp, 0);
    if (clip) { // nearer than the layer's cleared depth: D - (off + dc) >= 0, scaled to pixel units
        const float c1 = c - (layer_off_ + layer_dc_);
        const float k = fm::fabs(a) + fm::fabs(bb) > 0.0f ? 1.0f / (fm::fabs(a) + fm::fabs(bb)) : 1.0f / maxf(fm::fabs(c1), 1e-30f);
        // C within the reach of the coordinates: the ISP scales perpendicular planes by an approximate reciprocal of
        // |C| + 2048 (|A| + |B|), and a far plane's C would overflow its fixed point
        wplane(p, a * k, bb * k, fm::clamp(c1 * k, -2048.0f, 2048.0f), kForwPerp, 0);
        p += 4;
    }
    p = scissor_planes(st, p, sc);
    tsp_pack(st, t, buf_.tsp + tpos);
    if (tpos < tsp_flushed_) tsp_flushed_ = tpos;
    tpos += tdw;
    if (hl) {
        float k[3];
        const uint32_t rgb = highlight_color(t, k);
        tsp_pack_extra(st, t, tex_.ramp, rgb, k, buf_.tsp + tpos);
        wplane(p, a, bb, c, kForwVisib, tag_of(tpos));
        p += 4, tpos += 8;
        hl_word = obj_pointer(base + 1, pos);
    }
    if (fg) {
        float k[3];
        fog_factors(t, k);
        tsp_pack_extra(st, t, tex_.ramp, st.fog_color, k, buf_.tsp + tpos);
        wplane(p, a, bb, c, kForwVisib, tag_of(tpos));
        fog_word = obj_pointer(planes, pos);
    }
    const uint32_t word = obj_pointer(base, pos);
    bool ok = true;
    if (st.pass == kPassTrans) {
        tobj = static_cast<uint32_t>(tobjs_.size());
        const TObj o{static_cast<int16_t>(b.x0), static_cast<int16_t>(b.y0), static_cast<int16_t>(b.x1), static_cast<int16_t>(b.y1),
                     (z[0] + z[1] + z[2]) * (1.0f / 3.0f), hl_word, fog_word, st.sortable, next_anchored_,
                     static_cast<uint16_t>(ne), static_cast<uint32_t>(tedges_.size())};
        ok = tobjs_.push(o) && tedges_.append(e, ne);
        if (!ok) full_ = Full::kHost;
    }
    if (ok && bin_object(st, b, e, ne, word, planes, hl_word, fog_word, tobj)) {
        track_depth(b, a, bb, c);
        return true;
    }
    isp_pos_ = isp_save, tsp_pos_ = tsp_save, region_est_ = est_save;
    bins_.resize(nbins_save);
    if (st.pass == kPassTrans && tobjs_.size() > tobj) tobjs_.resize(tobj), tedges_.resize(nedges_save);
    return false;
}

void Scene::mark(Mark& m) const {
    m = {isp_pos_, tsp_pos_, static_cast<uint32_t>(bins_.size()), static_cast<uint32_t>(tobjs_.size()),
         static_cast<uint32_t>(tedges_.size()), region_est_, has_geometry_};
}

void Scene::restore(const Mark& m) {
    isp_pos_ = m.isp_pos, tsp_pos_ = m.tsp_pos, region_est_ = m.region_est, has_geometry_ = m.has_geometry;
    bins_.resize(m.nbins), tobjs_.resize(m.ntobjs), tedges_.resize(m.ntedges);
}

// The depth plane tri_core gives this triangle (same setup arithmetic)
bool Scene::tri_plane(const State& st, const Vert* v0, const Vert* v1, const Vert* v2, float* out) {
    Setup t;
    t.v[0] = v0, t.v[1] = v1, t.v[2] = v2;
    for (uint32_t i = 0; i < 3; ++i) t.x[i] = t.v[i]->x - 0.5f, t.y[i] = t.v[i]->y - 0.5f;
    setup_adjoint(t);
    float det = t.adj[2][0] + t.adj[2][1] + t.adj[2][2];
    if (fm::fabs(det) < 0.0625f || !(det == det)) return false;
    if (det < 0.0f) {
        const Vert* v = t.v[0];
        t.v[0] = t.v[2], t.v[2] = v;
        for (uint32_t i = 0; i < 3; ++i) t.x[i] = t.v[i]->x - 0.5f, t.y[i] = t.v[i]->y - 0.5f;
        setup_adjoint(t);
        det = t.adj[2][0] + t.adj[2][1] + t.adj[2][2];
    }
    t.inv_det = 1.0f / det;
    const float z[3] = {vert_depth(st, t.v[0]), vert_depth(st, t.v[1]), vert_depth(st, t.v[2])};
    depth_plane(t, z, st.depth_bias, out[0], out[1], out[2]);
    return true;
}

bool Scene::tri_core(const State& st, const Vert* v0, const Vert* v1, const Vert* v2, const Vert* pv) {
    Setup t;
    t.v[0] = v0, t.v[1] = v1, t.v[2] = v2;
    for (uint32_t i = 0; i < 3; ++i) t.x[i] = t.v[i]->x - 0.5f, t.y[i] = t.v[i]->y - 0.5f;
    setup_adjoint(t);
    float det = t.adj[2][0] + t.adj[2][1] + t.adj[2][2];
    if ((det > 0.0f ? st.cull & kCullPos : st.cull & kCullNeg) || fm::fabs(det) < 0.0625f || !(det == det)) return ++stats_.culled, true;
    if (det < 0.0f) {
        const Vert* v = t.v[0];
        t.v[0] = t.v[2], t.v[2] = v;
        for (uint32_t i = 0; i < 3; ++i) t.x[i] = t.v[i]->x - 0.5f, t.y[i] = t.v[i]->y - 0.5f;
        setup_adjoint(t);
        det = t.adj[2][0] + t.adj[2][1] + t.adj[2][2];
    }
    Box b;
    uint32_t nsc;
    uint8_t sc;
    if (!clip_box(st, minf(t.x[0], minf(t.x[1], t.x[2])), minf(t.y[0], minf(t.y[1], t.y[2])), maxf(t.x[0], maxf(t.x[1], t.x[2])),
                  maxf(t.y[0], maxf(t.y[1], t.y[2])), b, nsc, sc))
        return ++stats_.culled, true;
    t.inv_det = 1.0f / det;
    t.color = pv->color, t.spec = pv->spec;
    // edge planes in the order of PackISPCore: columns 2, 0, 1
    const Edge e[3] = {{t.adj[0][2], t.adj[1][2], t.adj[2][2]}, {t.adj[0][0], t.adj[1][0], t.adj[2][0]}, {t.adj[0][1], t.adj[1][1], t.adj[2][1]}};
    const float pz = st.depth == kDepthPainter ? painter_depth(b) : 0.0f;
    const float z[3] = {depth_value(st, t.v[0], pz), depth_value(st, t.v[1], pz), depth_value(st, t.v[2], pz)};
    ++stats_.tris;
    return emit_object(st, t, z, e, 3, b, nsc, sc);
}

bool Scene::tri_split(const State& st, const Vert* v0, const Vert* v1, const Vert* v2, uint32_t level) {
    const float det = (v1->x - v0->x) * (v2->y - v0->y) - (v2->x - v0->x) * (v1->y - v0->y);
    if (!level || fm::fabs(det) < kSplitMinDet || !hue_differs(v0->color, v1->color, v2->color)) return tri_core(st, v0, v1, v2, v2);
    ++stats_.splits;
    Vert m[3];
    midpoint(m[0], v0, v1), midpoint(m[1], v1, v2), midpoint(m[2], v2, v0);
    return tri_split(st, v0, &m[0], &m[2], level - 1) && tri_split(st, &m[0], v1, &m[1], level - 1) &&
           tri_split(st, &m[2], &m[1], v2, level - 1) && tri_split(st, &m[0], &m[1], &m[2], level - 1);
}

// Smooth triangles of differing hues as sub-triangles on the plane of the whole triangle
bool Scene::tri_emit(const State& st, const Vert* v0, const Vert* v1, const Vert* v2) {
    if (st.smooth != kSmoothSplit || (st.kind != kSmooth && st.kind != kTexSmooth)) return tri_core(st, v0, v1, v2, v2);
    float p[3];
    const bool own = !zp_valid_ && st.depth != kDepthPainter && tri_plane(st, v0, v1, v2, p);
    if (own) zp_a_ = p[0], zp_b_ = p[1], zp_c_ = p[2], zp_valid_ = true;
    Mark m;
    mark(m);
    const bool ok = tri_split(st, v0, v1, v2, kSplitDepth);
    if (!ok) restore(m);
    if (own) zp_valid_ = false;
    return ok;
}

bool Scene::rect_emit(int x0, int y0, int x1, int y1, float z, uint32_t rgb) {
    x0 = maxi(x0, 0), y0 = maxi(y0, static_cast<int>(band_ty0_ << kTileShift));
    x1 = mini(x1, static_cast<int>(width_)), y1 = mini(y1, mini(static_cast<int>(height_), static_cast<int>(band_ty1_ << kTileShift)));
    if (x0 >= x1 || y0 >= y1) return true;
    const Box b{x0, y0, x1 - 1, y1 - 1, false};
    State st;
    st.sx0 = x0, st.sy0 = y0, st.sx1 = x1, st.sy1 = y1;
    if (!budget(b, 5 + 8)) return false;
    const uint32_t pos = isp_alloc(5);
    if (pos == ~0u) return false;
    const uint32_t tpos = tsp_alloc(2);
    if (tpos == ~0u) return isp_pos_ = pos, false;
    tsp_flat(tpos, kTspDisableFog, rgb);
    wflat(pos, z + layer_off_, kForwVisibFp, tag_of(tpos));
    scissor_planes(st, pos + 4, 0xf);
    if (!bin_object(st, b, nullptr, 0, obj_pointer(5, pos), 5, 0, 0, 0)) return false;
    track_depth(b, 0.0f, 0.0f, z + layer_off_); // later painter objects in front of the rectangle
    return true;
}

// Depth regions: a primitive goes to each region its box reaches, in the region's layer and scissored to it
bool Scene::dreg_next(DRegIter& it, const State* st, float minx, float miny, float maxx, float maxy, int r[4]) {
    while (it.i < dreg_.size()) {
        const DReg& d = dreg_[it.i++];
        int x0 = d.x0, y0 = d.y0, x1 = d.x1, y1 = d.y1;
        if (st && st->scissor) x0 = maxi(x0, st->sx0), y0 = maxi(y0, st->sy0), x1 = mini(x1, st->sx1), y1 = mini(y1, st->sy1);
        if (x0 >= x1 || y0 >= y1 || maxx < static_cast<float>(x0) || minx > static_cast<float>(x1) || maxy < static_cast<float>(y0) ||
            miny > static_cast<float>(y1))
            continue;
        r[0] = x0, r[1] = y0, r[2] = x1, r[3] = y1;
        layer_off_ = d.off, layer_dc_ = d.dc, layer_clip_ = d.clip;
        return true;
    }
    dreg_end(it);
    return false;
}

void Scene::dreg_end(const DRegIter& it) { layer_off_ = it.off, layer_dc_ = it.dc, layer_clip_ = it.clip; }

bool Scene::tri_regions(const State& st, const Vert* v0, const Vert* v1, const Vert* v2) {
    if (dreg_.empty()) return tri_emit(st, v0, v1, v2);
    const float bx0 = minf(v0->x, minf(v1->x, v2->x)), by0 = minf(v0->y, minf(v1->y, v2->y));
    const float bx1 = maxf(v0->x, maxf(v1->x, v2->x)), by1 = maxf(v0->y, maxf(v1->y, v2->y));
    Mark m;
    mark(m);
    DRegIter it{0, layer_off_, layer_dc_, layer_clip_};
    int r[4];
    while (dreg_next(it, &st, bx0, by0, bx1, by1, r)) {
        State rst = st;
        rst.sx0 = r[0], rst.sy0 = r[1], rst.sx1 = r[2], rst.sy1 = r[3];
        rst.scissor = r[0] > 0 || r[1] > 0 || r[2] < static_cast<int>(width_) || r[3] < static_cast<int>(height_);
        if (!tri_emit(rst, v0, v1, v2)) return dreg_end(it), restore(m), false;
    }
    return true;
}

bool Scene::rect_regions(int x0, int y0, int x1, int y1, float z, uint32_t rgb) {
    if (dreg_.empty()) return rect_emit(x0, y0, x1, y1, z, rgb);
    Mark m;
    mark(m);
    DRegIter it{0, layer_off_, layer_dc_, layer_clip_};
    int r[4];
    while (dreg_next(it, nullptr, static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x1 - 1), static_cast<float>(y1 - 1), r))
        if (!rect_emit(maxi(x0, r[0]), maxi(y0, r[1]), mini(x1, r[2]), mini(y1, r[3]), z, rgb)) return dreg_end(it), restore(m), false;
    return true;
}

Scene::RecOp* Scene::rec_op(uint8_t type) {
    if (!rec_ops_.push(RecOp{})) return nullptr;
    RecOp& op = rec_ops_.back();
    op.type = type;
    return &op;
}

bool Scene::tri(const State& st, const Vert* v0, const Vert* v1, const Vert* v2) {
    const size_t ops = rec_ops_.size(), verts = rec_verts_.size(), states = rec_states_.size();
    auto undo = [&] { rec_ops_.resize(ops), rec_verts_.resize(verts), rec_states_.resize(states); };
    if (rec_) {
        if (rec_states_.empty() || __builtin_memcmp(&rec_states_.back(), &st, sizeof(st))) {
            if (!rec_states_.push(st)) return undo(), full_ = Full::kHost, false;
        }
        RecOp* op = rec_op(kRecTri);
        if (!op) return undo(), full_ = Full::kHost, false;
        op->state = static_cast<uint32_t>(rec_states_.size() - 1), op->first = static_cast<uint32_t>(rec_verts_.size());
        if (!rec_verts_.push(*v0) || !rec_verts_.push(*v1) || !rec_verts_.push(*v2)) return undo(), full_ = Full::kHost, false;
    }
    if (deferred_) return has_geometry_ = true, true;
    if (tri_regions(st, v0, v1, v2)) return true;
    undo();
    return false;
}

bool Scene::rect(int x0, int y0, int x1, int y1, float z, uint32_t rgb) {
    const size_t ops = rec_ops_.size();
    if (rec_) {
        RecOp* op = rec_op(kRecRect);
        if (!op) return full_ = Full::kHost, false;
        op->x0 = x0, op->y0 = y0, op->x1 = x1, op->y1 = y1, op->z = z, op->rgb = rgb;
    }
    if (deferred_) return has_geometry_ = true, true;
    if (rect_regions(x0, y0, x1, y1, z, rgb)) return true;
    rec_ops_.resize(ops);
    return false;
}

bool Scene::layer_apply(float d, bool clip) {
    if (layer_top_ + 2.0f * kLayerStep > kLayerMax) return false;
    layer_top_ += kLayerStep;
    layer_off_ = layer_top_, layer_dc_ = d, layer_clip_ = clip;
    ++layers_;
    dreg_.clear();
    return true;
}

bool Scene::layer_rect_apply(int x0, int y0, int x1, int y1, float d, bool clip) {
    x0 = maxi(x0, 0), y0 = maxi(y0, 0), x1 = mini(x1, static_cast<int>(width_)), y1 = mini(y1, static_cast<int>(height_));
    if (x0 >= x1 || y0 >= y1) return true;
    if (!x0 && !y0 && x1 == static_cast<int>(width_) && y1 == static_cast<int>(height_)) return layer_apply(d, clip);
    if (layer_top_ + 2.0f * kLayerStep > kLayerMax) return false;
    if (dreg_.empty() && !dreg_.push({0, 0, static_cast<int>(width_), static_cast<int>(height_), layer_off_, layer_dc_, layer_clip_})) return false;
    dreg_tmp_.clear();
    if (!dreg_tmp_.reserve(4 * dreg_.size() + 1)) return false;
    for (size_t i = 0; i < dreg_.size(); ++i) { // the region outside the rectangle, in up to 4 parts
        const DReg& r = dreg_[i];
        if (x1 <= r.x0 || x0 >= r.x1 || y1 <= r.y0 || y0 >= r.y1) {
            (void)dreg_tmp_.push(r);
            continue;
        }
        DReg p = r;
        if (r.y0 < y0) p = r, p.y1 = y0, (void)dreg_tmp_.push(p);
        if (y1 < r.y1) p = r, p.y0 = y1, (void)dreg_tmp_.push(p);
        const int cy0 = maxi(y0, r.y0), cy1 = mini(y1, r.y1);
        if (r.x0 < x0) p = r, p.y0 = cy0, p.y1 = cy1, p.x1 = x0, (void)dreg_tmp_.push(p);
        if (x1 < r.x1) p = r, p.y0 = cy0, p.y1 = cy1, p.x0 = x1, (void)dreg_tmp_.push(p);
    }
    layer_top_ += kLayerStep;
    (void)dreg_tmp_.push({x0, y0, x1, y1, layer_top_, d, clip});
    dreg_.swap(dreg_tmp_);
    ++layers_;
    return true;
}

bool Scene::layer_rect(int x0, int y0, int x1, int y1, float d, bool clip) {
    if (layer_top_ + 2.0f * kLayerStep > kLayerMax) return false;
    if (rec_) {
        RecOp* op = rec_op(kRecLayer);
        if (!op) return false;
        op->light = 1, op->x0 = x0, op->y0 = y0, op->x1 = x1, op->y1 = y1, op->z = d, op->rgb = clip;
    }
    if (!layer_rect_apply(x0, y0, x1, y1, d, clip)) {
        if (rec_) rec_ops_.pop();
        return false;
    }
    return true;
}

bool Scene::layer(float d, bool clip) {
    if (layer_top_ + 2.0f * kLayerStep > kLayerMax) return false;
    if (rec_) {
        RecOp* op = rec_op(kRecLayer);
        if (!op) return false;
        op->z = d, op->rgb = clip;
    }
    return layer_apply(d, clip);
}

void Scene::rec_reset() {
    rec_ops_.clear(), rec_verts_.clear(), rec_states_.clear();
    deferred_ = false;
}

bool Scene::replay(const Buffers& buf, uint32_t ty0, uint32_t ty1, bool drop) {
    buf_ = buf, band_ty0_ = ty0, band_ty1_ = ty1;
    reset_geometry();
    zp_valid_ = false;
    for (size_t i = 0; i < rec_ops_.size(); ++i) {
        const RecOp& op = rec_ops_[i];
        bool ok = true;
        switch (op.type) {
        case kRecTri: {
            const Vert* v = rec_verts_.data() + op.first;
            ok = tri_regions(rec_states_[op.state], &v[0], &v[1], &v[2]);
            break;
        }
        case kRecRect: ok = rect_regions(op.x0, op.y0, op.x1, op.y1, op.z, op.rgb); break;
        case kRecLayer:
            if (op.light) layer_rect_apply(op.x0, op.y0, op.x1, op.y1, op.z, op.rgb);
            else layer_apply(op.z, op.rgb);
            break;
        default: break;
        }
        if (!ok && !drop) return false;
    }
    return true;
}

void Scene::keep_tiles(uint8_t* listed) const {
    const uint32_t n = xtiles_ * ytiles_;
    for (uint32_t i = 0; i < n; ++i) listed[i] = 0;
    for (size_t i = 0; i < bins_.size(); ++i) listed[bins_[i].tile] = 1;
    for (uint32_t i = 0; i < n && i < keep_word_.size(); ++i) // tiles with a copy from an earlier render keep it
        if (keep_word_[i]) listed[i] = 0;
}

// A flat object at the background depth textured 1:1 with the tile copy
uint32_t Scene::keep_object(uint32_t tile, uint32_t texword, bool bilinear) {
    const float x0 = static_cast<float>((tile % xtiles_) << kTileShift), y0 = static_cast<float>((tile / xtiles_) << kTileShift);
    State st;
    st.kind = kTex, st.ctrl = kTspDisableFog, st.white = true, st.texword = texword;
    st.tex_size = static_cast<float>(kTile), st.half_texel = bilinear ? 0.5f : 0.0f;
    const uint32_t pos = isp_alloc(1);
    if (pos == ~0u) return 0;
    const uint32_t tpos = tsp_alloc((tsp_dwords(st) + 1) & ~1u);
    if (tpos == ~0u) return 0;
    Vert v[3]{};
    Setup t;
    for (uint32_t i = 0; i < 3; ++i) {
        v[i].x = x0 + (i == 1 ? kTile : 0), v[i].y = y0 + (i == 2 ? kTile : 0), v[i].rhw = v[i].q = 1.0f;
        v[i].s = i == 1 ? 1.0f : 0.0f, v[i].t = i == 2 ? 1.0f : 0.0f, v[i].color = 0xffffffffu, v[i].spec = 0xff000000u;
        t.v[i] = &v[i], t.x[i] = v[i].x - 0.5f, t.y[i] = v[i].y - 0.5f;
    }
    setup_adjoint(t);
    t.inv_det = 1.0f / (t.adj[2][0] + t.adj[2][1] + t.adj[2][2]);
    t.color = 0xffffffffu, t.spec = 0xff000000u;
    tsp_pack(st, t, buf_.tsp + tpos);
    if (tpos < tsp_flushed_) tsp_flushed_ = tpos;
    wflat(pos, bg_depth_, kForwVisibFp, tag_of(tpos));
    return obj_pointer(1, pos);
}

bool Scene::set_keep(const uint32_t* texword, bool bilinear) {
    const uint32_t n = xtiles_ * ytiles_;
    if (!need(keep_word_, n)) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (texword[i] && !(keep_word_[i] = keep_object(i, texword[i], bilinear))) return false;
    return true;
}

// Region stream

void Scene::rs_put(Rs& r, uint32_t w) {
    if (r.n >= r.cap) return void(r.overflow = true);
    r.p[r.n++] = w;
}

void Scene::rs_obj(Rs& r, uint32_t w) {
    rs_put(r, w);
    r.planes += pcount(w);
}

// OutputFlushingPlanes: a flush at 512 / 513 planes is lost, flush thrice
void Scene::rs_flush(Rs& r, uint32_t w) {
    rs_obj(r, w);
    if (r.planes == 0x200 || r.planes == 0x201) rs_obj(r, w), rs_obj(r, w);
}

bool Scene::key_less(uint32_t a, uint32_t b) const { return tobjs_[sorted_[a].tobj].key < tobjs_[sorted_[b].tobj].key; }

// Stable sort of n bin indices by depth key, farthest first
void Scene::sort_run(uint32_t* o, uint32_t n) {
    if (n < 2) return;
    if (n <= 16) {
        for (uint32_t i = 1; i < n; ++i) {
            const uint32_t x = o[i];
            uint32_t j = i;
            for (; j > 0 && key_less(x, o[j - 1]); --j) o[j] = o[j - 1];
            o[j] = x;
        }
        return;
    }
    if (!need(order_tmp_, n)) return;
    uint32_t *src = o, *dst = order_tmp_.data();
    for (uint32_t w = 1; w < n; w *= 2) {
        for (uint32_t i = 0; i < n; i += 2 * w) {
            uint32_t a = i, am = i + w < n ? i + w : n, b = am, k = i;
            const uint32_t bm = i + 2 * w < n ? i + 2 * w : n;
            while (a < am && b < bm) dst[k++] = key_less(src[b], src[a]) ? src[b++] : src[a++];
            while (a < am) dst[k++] = src[a++];
            while (b < bm) dst[k++] = src[b++];
        }
        uint32_t* t = src;
        src = dst, dst = t;
    }
    if (src != o) __builtin_memcpy(o, src, n * sizeof(*o));
}

// Pixels of a translucent object in its tile box bx: centres inside every edge plane, edges widened by 1/64 pixel so
// pixels on a shared edge count for both objects; x crossings per row in 16.16, stepped by an add per row
void Scene::obj_mask(const TObj& o, const int16_t* bx, int tx0, int ty0, uint32_t* m) {
    const Edge* e = tedges_.data() + o.edge0;
    const int64_t lo = int64_t{bx[0]} << 16, hi = int64_t{bx[2]} << 16;
    uint32_t n = 0, nz = 0;
    for (uint32_t y = 0; y < kTile; ++y) m[y] = 0;
    if (!need(mx_, o.nedge) || !need(mdx_, o.nedge) || !need(mzi_, o.nedge) || !need(mleft_, o.nedge)) return;
    for (uint32_t i = 0; i < o.nedge; ++i) {
        const float a = e[i].a, b = e[i].b, c = e[i].c + (1.0f / 64.0f) * (fm::fabs(a) + fm::fabs(b));
        if (a == 0.0f) {
            mzi_[nz++] = static_cast<uint16_t>(i);
            continue;
        }
        const double x0 = -(static_cast<double>(b) * bx[1] + c) / a, d = -static_cast<double>(b) / a;
        mleft_[n] = a > 0.0f;
        // crossings beyond 2^40 pixels pass no tile row: clamped so 32 steps stay in range
        const double xf = clampd(x0 * 65536.0, 0x1p56), df = clampd(d * 65536.0, 0x1p50);
        mx_[n] = i64_of(mleft_[n] ? fm::floor_d(xf) : fm::ceil_d(xf));
        mdx_[n] = i64_of(fm::trunc_d(df));
        ++n;
    }
    for (int y = bx[1]; y <= bx[3]; ++y) {
        int64_t xl = lo, xr = hi;
        bool in = true;
        for (uint32_t k = 0; k < nz && in; ++k) {
            const Edge& z = e[mzi_[k]];
            in = z.b * static_cast<float>(y) + z.c + (1.0f / 64.0f) * fm::fabs(z.b) >= 0.0f;
        }
        for (uint32_t k = 0; k < n; ++k) {
            if (mleft_[k]) xl = mx_[k] > xl ? mx_[k] : xl;
            else xr = mx_[k] < xr ? mx_[k] : xr;
            mx_[k] += mdx_[k];
        }
        if (!in || xl > xr) continue;
        int l = static_cast<int>((xl + 0xffff) >> 16), r = static_cast<int>(xr >> 16);
        if (l > r) continue;
        l -= tx0, r -= tx0;
        m[y - ty0] = (r >= 31 ? ~0u : (1u << (r + 1)) - 1) & ~((1u << l) - 1);
    }
}

// Pass p's mask from its members among the first n objects
void Scene::pass_mask_build(uint32_t p, uint32_t n, int tx0, int ty0) {
    uint32_t* pm = &pass_mask_[p * kTile];
    for (uint32_t y = 0; y < kTile; ++y) pm[y] = 0;
    for (uint32_t j = 0; j < n; ++j) {
        if (pass_of_[j] != p) continue;
        const TObj& o = tobjs_[sorted_[order_[j]].tobj];
        const int16_t bx[4] = {static_cast<int16_t>(maxi(o.x0, tx0)), static_cast<int16_t>(maxi(o.y0, ty0)),
                               static_cast<int16_t>(mini(o.x1, tx0 + kTile - 1)), static_cast<int16_t>(mini(o.y1, ty0 + kTile - 1))};
        if (!omask_ok_[j]) obj_mask(o, bx, tx0, ty0, &omask_[j * kTile]), omask_ok_[j] = 1;
        for (int y = bx[1] - ty0; y <= bx[3] - ty0; ++y) pm[y] |= omask_[j * kTile + y];
    }
    pass_flags_[p] |= kPassMaskOk;
}

// Translucent passes of one tile: objects in submission order, runs of objects without depth writes back to front; each
// object one pass above the highest pass it overlaps, so overlapping objects keep their order and objects of one pass
// never overlap; returns the pass count
uint32_t Scene::assign_passes(uint32_t first, uint32_t count, int tx0, int ty0, uint32_t& nobj) {
    uint32_t n = 0, npass = 0;
    for (uint32_t i = 0; i < count; ++i) n += sorted_[first + i].list == kListTrans;
    nobj = n;
    if (!n) return 0;
    if (!need(order_, n) || !need(pass_of_, n) || !need(pass_box_, 4 * n) || !need(pass_mask_, kTile * n) || !need(pass_flags_, n) ||
        !need(omask_, kTile * n) || !need(omask_ok_, n))
        return nobj = 0, 0;
    for (uint32_t i = 0, j = 0; i < count; ++i)
        if (sorted_[first + i].list == kListTrans) order_[j++] = first + i;
    for (uint32_t i = 0; i < n;) {
        if (!tobjs_[sorted_[order_[i]].tobj].sortable) {
            ++i;
            continue;
        }
        uint32_t j = i;
        while (j < n && tobjs_[sorted_[order_[j]].tobj].sortable) ++j;
        sort_run(&order_[i], j - i);
        i = j;
    }
    for (uint32_t i = 0; i < n; ++i) omask_ok_[i] = 0;
    // objects anchored to a coplanar opaque surface share passes regardless of overlap; masks only where a test needs them
    for (uint32_t i = 0; i < n; ++i) {
        const TObj& o = tobjs_[sorted_[order_[i]].tobj];
        const int16_t bx[4] = {static_cast<int16_t>(maxi(o.x0, tx0)), static_cast<int16_t>(maxi(o.y0, ty0)),
                               static_cast<int16_t>(mini(o.x1, tx0 + kTile - 1)), static_cast<int16_t>(mini(o.y1, ty0 + kTile - 1))};
        uint32_t* om = &omask_[i * kTile];
        bool have = false;
        int p = static_cast<int>(npass) - 1;
        for (; p >= 0; --p) {
            const int16_t* pb = &pass_box_[static_cast<uint32_t>(p) * 4];
            if (!(bx[0] <= pb[2] && pb[0] <= bx[2] && bx[1] <= pb[3] && pb[1] <= bx[3])) continue;
            if (o.anchored && (pass_flags_[static_cast<uint32_t>(p)] & kPassAnchored)) continue;
            if (!have) obj_mask(o, bx, tx0, ty0, om), omask_ok_[i] = 1, have = true;
            if (!(pass_flags_[static_cast<uint32_t>(p)] & kPassMaskOk)) pass_mask_build(static_cast<uint32_t>(p), i, tx0, ty0);
            const uint32_t* pm = &pass_mask_[static_cast<uint32_t>(p) * kTile];
            bool hit = false;
            for (int y = bx[1] - ty0; y <= bx[3] - ty0 && !hit; ++y) hit = om[y] & pm[y];
            if (hit) break;
        }
        const uint32_t q = static_cast<uint32_t>(p + 1);
        if (q == npass) {
            for (uint32_t k = 0; k < 4; ++k) pass_box_[q * 4 + k] = bx[k];
            pass_flags_[q] = o.anchored ? kPassAnchored : 0;
            ++npass;
        } else {
            if (!o.anchored) pass_flags_[q] &= static_cast<uint8_t>(~kPassAnchored);
            int16_t* u = &pass_box_[q * 4];
            u[0] = bx[0] < u[0] ? bx[0] : u[0], u[1] = bx[1] < u[1] ? bx[1] : u[1];
            u[2] = bx[2] > u[2] ? bx[2] : u[2], u[3] = bx[3] > u[3] ? bx[3] : u[3];
        }
        pass_of_[i] = q;
        if (pass_flags_[q] & kPassMaskOk) {
            if (!have) obj_mask(o, bx, tx0, ty0, om), omask_ok_[i] = 1;
            uint32_t* pm = &pass_mask_[q * kTile];
            for (int y = bx[1] - ty0; y <= bx[3] - ty0; ++y) pm[y] |= om[y];
        }
    }
    return npass;
}

// One extra or opaque translucent list of a tile as a translucent pass
void Scene::rs_list_pass(Rs& r, uint32_t first, uint32_t count, uint32_t list) {
    bool open = false;
    for (uint32_t i = 0; i < count; ++i) {
        const Bin& bn = sorted_[first + i];
        if (bn.list != list) continue;
        if (!open) rs_obj(r, trans_ptr_), ++r.passes, open = true;
        rs_obj(r, bn.word);
    }
    if (open) rs_flush(r, tflush_ptr_);
}

uint32_t Scene::list_planes(uint32_t first, uint32_t count, uint32_t list) const {
    uint32_t p = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (sorted_[first + i].list == list) p += pcount(sorted_[first + i].word);
    return p ? p + kTransStartPlanes + 1 : 0;
}

// Per tile (GenerateObjectPtrLite)
void Scene::emit_tile(Rs& r, uint32_t tx, uint32_t ty, uint32_t first, uint32_t count, RenderInfo& info) {
    const uint32_t y = ty << kTileShift, h = height_ - y < kTile ? height_ - y : kTile;
    if (!count && !clear_) return;
    rs_put(r, region_header(tx, y, 1, h));
    r.planes = r.passes = 0;
    const uint32_t tile = ty * xtiles_ + tx;
    rs_obj(r, clear_ ? bg_clear_ : tile < keep_word_.size() && keep_word_[tile] ? keep_word_[tile] : bg_keep_);
    // equal depths: the later object in the list wins, so GL_LESS objects go in reverse
    for (uint32_t i = count; i-- > 0;)
        if (sorted_[first + i].list == kListOpaque && sorted_[first + i].tie) rs_obj(r, sorted_[first + i].word);
    for (uint32_t i = 0; i < count; ++i)
        if (sorted_[first + i].list == kListOpaque && !sorted_[first + i].tie) rs_obj(r, sorted_[first + i].word);
    while (r.planes < caps_.plane_min) rs_obj(r, dummy_ptr_);
    uint32_t nobj;
    const uint32_t npass = assign_passes(first, count, static_cast<int>(tx << kTileShift), static_cast<int>(y), nobj);
    if (kVignetteFix && r.planes < kPlaneCache) {
        uint32_t trans_planes = 0;
        for (uint32_t i = kListOpaqueHl; i <= kListOTransFog; ++i) trans_planes += list_planes(first, count, i);
        for (uint32_t i = 0; i < nobj; ++i) {
            const Bin& bn = sorted_[order_[i]];
            const TObj& o = tobjs_[bn.tobj];
            trans_planes += pcount(bn.word) + (o.hl_word ? pcount(o.hl_word) : 0) + (o.fog_word ? pcount(o.fog_word) : 0);
        }
        trans_planes += npass * 3 * (kTransStartPlanes + 1);
        if (r.planes + trans_planes > kPlaneCache) // a translucent pass crossing the plane cache boundary vignettes
            while (r.planes < kPlaneCache) rs_obj(r, dummy_large_ptr_);
    }
    rs_flush(r, flush_ptr_);
    for (uint32_t i = kListOpaqueHl; i <= kListOTransFog; ++i) rs_list_pass(r, first, count, i);
    for (uint32_t p = 0; p < npass; ++p) {
        bool hl = false, fog = false;
        rs_obj(r, trans_ptr_), ++r.passes;
        for (uint32_t i = 0; i < nobj; ++i) {
            if (pass_of_[i] != p) continue;
            const Bin& bn = sorted_[order_[i]];
            const TObj& o = tobjs_[bn.tobj];
            rs_obj(r, bn.word);
            hl |= o.hl_word != 0, fog |= o.fog_word != 0;
        }
        rs_flush(r, tflush_ptr_);
        for (uint32_t e = 0; e < 2; ++e) { // the pass's highlight and fog extras right after it
            if (!(e ? fog : hl)) continue;
            rs_obj(r, trans_ptr_), ++r.passes;
            for (uint32_t i = 0; i < nobj; ++i) {
                const TObj& o = tobjs_[sorted_[order_[i]].tobj];
                const uint32_t w = e ? o.fog_word : o.hl_word;
                if (pass_of_[i] == p && w) rs_obj(r, w);
            }
            rs_flush(r, tflush_ptr_);
        }
    }
    info.passes += npass, ++info.tiles, info.objects += count;
    if (!count) return;
    uint32_t b = 0;
    if (r.passes)
        for (b = 1; b < kPassHist - 1 && (1u << (b - 1)) < r.passes; ++b) {}
    ++info.pass_hist[b];
    if (r.passes > info.pass_max) info.pass_max = r.passes;
}

bool Scene::finish(RenderInfo& info) {
    const uint32_t ntiles = xtiles_ * ytiles_;
    info = {};
    if (!need(sorted_, bins_.size() + 1) || !need(region_, buf_.region_dwords)) return false;
    // stable counting sort of the bins by tile
    for (uint32_t i = 0; i < ntiles; ++i) tile_count_[i] = 0;
    for (size_t i = 0; i < bins_.size(); ++i) ++tile_count_[bins_[i].tile];
    for (uint32_t i = 0, pos = 0; i < ntiles; ++i) tile_start_[i] = pos, pos += tile_count_[i];
    for (size_t i = 0; i < bins_.size(); ++i) sorted_[tile_start_[bins_[i].tile]++] = bins_[i];
    for (uint32_t i = 0; i < ntiles; ++i) tile_start_[i] -= tile_count_[i];
    Rs r{region_.data(), 0, buf_.region_dwords, 0, 0, false};
    for (uint32_t ty = band_ty0_; ty < band_ty1_; ++ty)
        for (uint32_t tx = 0; tx < xtiles_; ++tx) {
            const uint32_t t = ty * xtiles_ + tx;
            emit_tile(r, tx, ty, tile_start_[t], tile_count_[t], info);
        }
    if (r.overflow || !r.n) return false;
    r.p[r.n - 1] |= kRegLast;
    info.region = region_.data(), info.region_dwords = r.n;
    info.isp_used = isp_pos_, info.tsp_used = tsp_pos_;
    info.fogamount = fog_ ? fogamount_ : 0, info.fogcol = fog_ ? fogcol_ : kFogColBit24;
    info.clip_x1 = width_, info.camera = kCameraScale, info.width = width_, info.height = height_;
    ++stats_.renders;
    return true;
}

// One streaming copy over PCI instead of a stalled partial write per object
void Scene::flush_tsp() {
    if (tsp_flushed_ > tsp_pos_) tsp_flushed_ = 0;
    if (!buf_.tsp_dev || tsp_flushed_ >= tsp_pos_) return;
    volatile uint32_t* d = buf_.tsp_dev + tsp_flushed_;
    const uint32_t* src = buf_.tsp + tsp_flushed_;
    for (uint32_t i = 0, n = tsp_pos_ - tsp_flushed_; i < n; ++i) d[i] = src[i];
    tsp_flushed_ = tsp_pos_;
}

} // namespace fb::pcx
