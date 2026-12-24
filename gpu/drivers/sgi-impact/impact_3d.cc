// SGI IMPACT fixed-function 3D: screen-space triangles of the shared T&L layer through the geometry engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The GE takes GL commands (3D command reference §4, Mesa impact_state.c / impact_render.c [T]). Batches come
// transformed and lit by drivers/common/tnl: the GE gets identity matrices, the screen as viewport and the vertices
// in normalised device coordinates with w = 1, so colours and depth interpolate linearly on the screen as tnl wants.
// The window is the whole screen (y up, GL window coordinates); colour targets are the frame buffer slots, the depth
// target the board's one Z buffer.

#include "drivers/common/fixed_util.h"
#include "drivers/sgi-impact/impact_ge.h"

namespace fb::impact {

namespace {

using abi::PipeBlendEq;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeStencilOp;

// The 2D hooks of init_2d: they run in the X role
struct Hooks2d {
    bool (*fill)(FbDev*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    bool (*blit)(FbDev*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    bool (*mono)(FbDev*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const uint8_t*, size_t);
    bool (*scanout)(FbDev*, uint32_t, bool);
    bool (*write)(FbDev*, uint64_t, const void*, uint32_t);
    bool (*write_rows)(FbDev*, uint64_t, uint64_t, const void*, uint32_t, uint32_t);
    bool (*copy)(FbDev*, uint64_t, uint64_t, uint64_t);
    void (*cpu_wrote)(FbDev*, uint64_t, uint64_t);
    bool (*show)(FbDev*, const ColorSurf&, bool);
    bool (*cpu_begin)(FbDev*, const ColorSurf&, const pipe::Rect&, bool, CpuRows&);
    void (*cpu_end)(FbDev*, const ColorSurf&, const pipe::Rect&, bool);
    bool (*op_2d)(FbDev*, const ColorOp&);
    void (*wait_idle)(FbDev*);
    bool (*set_mode)(FbDev*, uint32_t, uint32_t, uint32_t);
    void (*vram_free)(FbDev*, uint64_t, uint64_t);
};
Hooks2d g_2d;

bool x_role(FbDev* self) { return ge_x_ctx(dev_of(self)); }

bool fill_x(FbDev* s, uint32_t o, uint32_t p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) { return x_role(s) && g_2d.fill(s, o, p, x, y, w, h, c); }
bool blit_x(FbDev* s, uint32_t d, uint32_t o, uint32_t p, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    return x_role(s) && g_2d.blit(s, d, o, p, dx, dy, sx, sy, w, h);
}
bool mono_x(FbDev* s, uint32_t o, uint32_t p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* b, size_t n) {
    return x_role(s) && g_2d.mono(s, o, p, x, y, w, h, fg, bg, b, n);
}
bool scanout_x(FbDev* s, uint32_t o, bool v) { return x_role(s) && g_2d.scanout(s, o, v); }
bool write_x(FbDev* s, uint64_t d, const void* p, uint32_t n) { return x_role(s) && g_2d.write(s, d, p, n); }
bool write_rows_x(FbDev* s, uint64_t d, uint64_t p, const void* src, uint32_t r, uint32_t n) { return x_role(s) && g_2d.write_rows(s, d, p, src, r, n); }
bool copy_x(FbDev* s, uint64_t d, uint64_t o, uint64_t n) { return x_role(s) && g_2d.copy(s, d, o, n); }
void cpu_wrote_x(FbDev* s, uint64_t o, uint64_t n) {
    if (x_role(s)) g_2d.cpu_wrote(s, o, n);
}
bool show_x(FbDev* s, const ColorSurf& c, bool v) { return x_role(s) && g_2d.show(s, c, v); }
bool cpu_begin_x(FbDev* s, const ColorSurf& c, const pipe::Rect& r, bool k, CpuRows& o) { return x_role(s) && g_2d.cpu_begin(s, c, r, k, o); }
void cpu_end_x(FbDev* s, const ColorSurf& c, const pipe::Rect& r, bool w) {
    if (x_role(s)) g_2d.cpu_end(s, c, r, w);
}
bool op_2d_x(FbDev* s, const ColorOp& op) { return x_role(s) && g_2d.op_2d(s, op); }
void wait_idle_x(FbDev* s) {
    if (x_role(s)) g_2d.wait_idle(s);
}
bool set_mode_x(FbDev* s, uint32_t w, uint32_t h, uint32_t d) { return x_role(s) && g_2d.set_mode(s, w, h, d); }
void vram_free_x(FbDev* s, uint64_t o, uint64_t n) {
    tex_forget(dev_of(s), o, n);
    if (g_2d.vram_free && x_role(s)) g_2d.vram_free(s, o, n);
}

uint32_t fui(float f) {
    uint32_t u;
    __builtin_memcpy(&u, &f, 4);
    return u;
}

using Stream = GeStream;

constexpr uint32_t kGlZero = 0, kGlOne = 1, kGlSrcColor = 0x300, kGlOneMinusSrcColor = 0x301, kGlSrcAlpha = 0x302,
                   kGlOneMinusSrcAlpha = 0x303, kGlDstColor = 0x306, kGlOneMinusDstColor = 0x307,
                   kGlConstColor = 0x8001, kGlOneMinusConstColor = 0x8002, kGlConstAlpha = 0x8003, kGlOneMinusConstAlpha = 0x8004;
constexpr uint32_t kGlFuncAdd = 0x8006, kGlMin = 0x8007, kGlMax = 0x8008;

template <typename E> constexpr uint32_t bit(E e) { return 1u << static_cast<uint32_t>(e); }
// Blend factors of the GE: no SRC_COLOR source and DST_COLOR destination (NV_blend_square: the board drew them black
// [T]); no destination alpha, the frame buffer stores none (and SRC_ALPHA_SATURATE needs it)
constexpr uint32_t kSrcFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kDstColor) |
                                 bit(PipeBlendFactor::kOneMinusDstColor) | bit(PipeBlendFactor::kSrcAlpha) |
                                 bit(PipeBlendFactor::kOneMinusSrcAlpha) | bit(PipeBlendFactor::kConstColor) |
                                 bit(PipeBlendFactor::kOneMinusConstColor) | bit(PipeBlendFactor::kConstAlpha) |
                                 bit(PipeBlendFactor::kOneMinusConstAlpha);
constexpr uint32_t kDstFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcColor) |
                                 bit(PipeBlendFactor::kOneMinusSrcColor) | bit(PipeBlendFactor::kSrcAlpha) |
                                 bit(PipeBlendFactor::kOneMinusSrcAlpha) | bit(PipeBlendFactor::kConstColor) |
                                 bit(PipeBlendFactor::kOneMinusConstColor) | bit(PipeBlendFactor::kConstAlpha) |
                                 bit(PipeBlendFactor::kOneMinusConstAlpha);
// EXT_blend_minmax of the vendor's list; the subtract equations are not traced
constexpr uint32_t kBlendEqs = bit(PipeBlendEq::kAdd) | bit(PipeBlendEq::kMin) | bit(PipeBlendEq::kMax);
// StencilOp codes KEEP 0, ZERO 1, REPLACE 2, INCR 3, DECR 4, INVERT 5; no wrapping ops [T, S]
constexpr uint32_t kStencilOps = bit(PipeStencilOp::kKeep) | bit(PipeStencilOp::kZero) | bit(PipeStencilOp::kReplace) |
                                 bit(PipeStencilOp::kIncrSat) | bit(PipeStencilOp::kDecrSat) | bit(PipeStencilOp::kInvert);

uint32_t gl_factor(PipeBlendFactor f) {
    switch (f) {
    case PipeBlendFactor::kZero: return kGlZero;
    case PipeBlendFactor::kOne: return kGlOne;
    case PipeBlendFactor::kSrcColor: return kGlSrcColor;
    case PipeBlendFactor::kOneMinusSrcColor: return kGlOneMinusSrcColor;
    case PipeBlendFactor::kDstColor: return kGlDstColor;
    case PipeBlendFactor::kOneMinusDstColor: return kGlOneMinusDstColor;
    case PipeBlendFactor::kSrcAlpha: return kGlSrcAlpha;
    case PipeBlendFactor::kOneMinusSrcAlpha: return kGlOneMinusSrcAlpha;
    case PipeBlendFactor::kConstColor: return kGlConstColor;
    case PipeBlendFactor::kOneMinusConstColor: return kGlOneMinusConstColor;
    case PipeBlendFactor::kConstAlpha: return kGlConstAlpha;
    case PipeBlendFactor::kOneMinusConstAlpha: return kGlOneMinusConstAlpha;
    default: return ~0u;
    }
}

uint32_t stencil_code(PipeStencilOp op) {
    switch (op) {
    case PipeStencilOp::kZero: return 1;
    case PipeStencilOp::kReplace: return 2;
    case PipeStencilOp::kIncrSat: case PipeStencilOp::kIncrWrap: return 3;
    case PipeStencilOp::kDecrSat: case PipeStencilOp::kDecrWrap: return 4;
    case PipeStencilOp::kInvert: return 5;
    default: return 0;
    }
}

bool color_fmt(PipeFmt f) {
    return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB8G8R8A8Srgb || f == PipeFmt::kR8G8B8A8Srgb;
}

// Where a draw goes: the colour target's slot and the part of the screen it covers
struct Target {
    uint32_t slot = 0, w = 0, h = 0;
    pipe::Rect clip; // scissor within the target, y down
    bool depth = false, stencil = false;
};

int32_t find_slot(ImpactDev* d, const pipe::Surface& s, bool claim) {
    return slot_of(d, s.mem.vram, s.pitch, s.fmt, claim, true, s.width, s.height);
}

bool tiles_valid(const ImpactDev* d, uint32_t i, const pipe::Rect& r) {
    const Slot& s = d->slot[i];
    for (uint32_t ty = r.y / kTileH; ty <= (r.y + r.h - 1) / kTileH; ++ty)
        for (uint32_t tx = r.x / kTileW; tx <= (r.x + r.w - 1) / kTileW; ++tx)
            if (!(s.tile[size_t{ty} * s.tx + tx] & kTileValid)) return false;
    return true;
}

// The slot of the colour target with the board's pixels of r current; transfers in the X role
bool target_slot(ImpactDev* d, const pipe::Surface& s, const pipe::Rect& r, bool overwrite, uint32_t& slot) {
    int32_t i = find_slot(d, s, false);
    if (i < 0 || !tiles_valid(d, static_cast<uint32_t>(i), r)) {
        if (!ge_x_ctx(d)) return false;
        i = find_slot(d, s, true);
        if (i < 0 || !slot_need(d, static_cast<uint32_t>(i), r.x, r.y, r.w, r.h, overwrite)) return false;
    }
    slot = static_cast<uint32_t>(i);
    return true;
}

// Without DB32 the screen is the only colour buffer: other targets have no slot
bool slot_decline(FbDev* self, const ImpactDev* d) {
    return pipe_decline(*self, d->hung ? "impact: board hung" : "impact: colour target has no frame buffer slot (single-buffered layout)");
}

// The board Z buffer belongs to one depth surface; its contents are lost when another takes it
bool depth_owner(ImpactDev* d, const pipe::Surface& z, bool cleared) {
    Ge& g = *ge_of(d);
    if (z.mem.vram == g.z_off && z.width == g.z_w && z.height == g.z_h) return true;
    if (g.z_off != ~0ull && !cleared) fixed::note(&d->base, "depth contents of a second depth surface (one board Z buffer)");
    g.z_off = z.mem.vram, g.z_w = z.width, g.z_h = z.height;
    return true;
}

// The GL window of the whole screen (MakeCurrent's register list, MgrasValidateClip 0xe43c, Linux impact_ge_window
// [T]) and the bank drawn and read (MgrasValidateBanks 0x9808 [S]), each followed by the glFlush write
void window(ImpactDev* d, Stream& s, uint32_t bank) {
    Ge& g = *ge_of(d);
    const uint32_t w = d->width, h = d->height;
    if (g.win_w != w || g.win_h != h) {
        const uint32_t* sym = g.sym.data();
        const uint32_t list[15] = {kGeRegList, 4, 12, kRawBlock | 48,
                                   kRssConfig, 4, sym[sym_index(0x30)],
                                   kRssWinSizeX, w - 1, sym[sym_index(0x34)],
                                   kRssWinSizeY, h - 1, sym[sym_index(0x38)],
                                   0x0c000161, 0x0c002203};
        s.opv(list[0], list + 1, 14).op(sym[sym_index(0x184)]);
        uint32_t win[15] = {};
        win[1] = 0x11;                                  // WINMODE: one including rectangle
        win[9] = w - 1, win[10] = h - 1;                // rectangle 0: the screen (impact_did_clip_words)
        win[11] = win[14] = d->drb_draw;
        s.opv(kGeWindow, win, 15);
        if (!s.flush()) return;
        ge_flush(d);
        // the context's record of its window (impact_ge_record_window)
        GeCtx& c = g.gl;
        for (uint32_t i = 0; i < 12; ++i) c.rec[i] = win[i];
        c.rec[12] = win[13], c.rec[13] = win[14];
        c.flag |= kRecWindow;
        g.win_w = w, g.win_h = h;
        // the static state of this path: identity matrices, the screen as viewport, no lighting, fog or culling
        const uint32_t vp[4] = {0, 0, w, h}, dr[2] = {fui(0.0f), fui(1.0f)};
        s.opv(ge_cmd(kOpViewport, 16), vp, 4).opv(ge_cmd(kOpDepthRange, 8), dr, 2);
        s.op(ge_cmd(kOpMatrixMode, 4), kGlMatProjection).op(ge_cmd(kOpLoadIdentity, 0));
        s.op(ge_cmd(kOpMatrixMode, 4), kGlMatModelview).op(ge_cmd(kOpLoadIdentity, 0));
        s.op(ge_cmd(kOpLightingOff, 0)).op(ge_cmd(kOpFogEnable, 4), 0).op(ge_cmd(kOpShadeModel, 4), kGlSmooth);
        s.op(ge_cmd(kOpCullOff, 0)).op(ge_cmd(kOpPolyOffsetEnable, 4), 0).op(ge_cmd(kOpDitherEnable, 4), 0);
        const uint32_t pm[2] = {kGlFrontAndBack, kGlFill};
        s.opv(ge_cmd(kOpPolygonMode, 8), pm, 2);
        g.bank = ~0u;
    }
    if (g.bank != bank) {
        const uint32_t banks[2] = {bank, bank};
        s.opv(kGeBanks, banks, 2);
        if (!s.flush()) return;
        ge_flush(d);
        g.gl.rec[14] = g.gl.rec[15] = bank;
        g.gl.flag |= kRecBanks;
        // the bank of 0x9808 as the back buffer, drawn and read: DB32 back {4, 1, 0}, read {2, 0, BACK} [T]
        const uint32_t dsel[2] = {g.sym[152], kGlBack}, dw[3] = {4, 1, 0};
        const uint32_t rsel[2] = {g.sym[28], kGlBack}, rw[3] = {2, 0, kGlBack};
        s.opv(ge_cmd(kOpBufferSel, 8), dsel, 2).opv(ge_cmd(kOpDrawBuffer, 12), dw, 3);
        s.opv(ge_cmd(kOpBufferSel, 8), rsel, 2).opv(ge_cmd(kOpReadBuffer, 12), rw, 3);
        g.bank = bank;
    }
}

// Scissor in GL window coordinates (x, w - 1, y, h - 1 [T]), always on: the target ends inside the screen
void scissor(ImpactDev* d, Stream& s, const pipe::Rect& r) {
    const uint32_t box[4] = {r.x, r.w - 1, d->height - (r.y + r.h), r.h - 1};
    s.opv(ge_cmd(kOpScissor, 16), box, 4).op(ge_cmd(kOpScissorEnable, 4), 1);
}

void depth_state(Stream& s, const pipe::State& st, const Target& t) {
    const pipe::DepthStencil& ds = st.ds;
    s.op(ge_cmd(kOpDepthEnable, 4), t.depth && ds.depth_test);
    s.op(ge_cmd(kOpDepthFunc, 4), static_cast<uint32_t>(ds.depth_func));
    s.op(ge_cmd(kOpDepthMask, 4), t.depth && ds.depth_write);
    const pipe::Stencil& f = ds.front;
    const uint32_t func[3] = {static_cast<uint32_t>(f.func), f.ref, f.mask};
    const uint32_t ops[3] = {stencil_code(f.fail), stencil_code(f.zfail), stencil_code(f.zpass)};
    s.op(ge_cmd(kOpStencilEnable, 4), t.stencil && ds.stencil);
    s.opv(ge_cmd(kOpStencilFunc, 12), func, 3).opv(ge_cmd(kOpStencilOp, 12), ops, 3);
    s.op(ge_cmd(kOpStencilMask, 4), f.writemask);
}

// The GL blend factors and equation of b, closest modes noted
void blend_words(const FbDev* self, const pipe::Blend& b, uint32_t (&bf)[2], uint32_t& eq) {
    uint32_t src = gl_factor(b.src_rgb), dst = gl_factor(b.dst_rgb);
    if (b.enable) {
        if (!(kSrcFactors & bit(b.src_rgb)) || src == ~0u) fixed::note(self, "blend source factor"), src = kGlOne;
        if (!(kDstFactors & bit(b.dst_rgb)) || dst == ~0u) fixed::note(self, "blend destination factor"), dst = kGlZero;
        if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb || b.eq_a != b.eq_rgb) fixed::note(self, "separate alpha blending");
    }
    eq = kGlFuncAdd;
    if (b.eq_rgb == PipeBlendEq::kMin) eq = kGlMin;
    else if (b.eq_rgb == PipeBlendEq::kMax) eq = kGlMax;
    else if (b.enable && b.eq_rgb != PipeBlendEq::kAdd) fixed::note(self, "blend equation subtract");
    bf[0] = src, bf[1] = dst;
}

void color_state(ImpactDev* d, Stream& s, const pipe::State& st) {
    const pipe::Blend& b = st.blend[0];
    const pipe::Fixed* ff = st.ff;
    const uint32_t af[2] = {static_cast<uint32_t>(ff ? ff->alpha_func : PipeCompare::kAlways),
                            static_cast<uint32_t>(static_cast<int32_t>(gpu::fmath::clamp(ff ? ff->alpha_ref : 0.0f, 0.0f, 1.0f) * 4095.0f + 0.5f))};
    s.op(ge_cmd(kOpAlphaEnable, 4), ff && ff->alpha_func != PipeCompare::kAlways).opv(ge_cmd(kOpAlphaFunc, 8), af, 2);
    uint32_t bf[2], eq;
    blend_words(&d->base, b, bf, eq);
    const uint32_t bc[4] = {fui(st.blend_color[0]), fui(st.blend_color[1]), fui(st.blend_color[2]), fui(st.blend_color[3])};
    s.op(ge_cmd(kOpBlendEnable, 4), b.enable).opv(ge_cmd(kOpBlendFunc, 8), bf, 2);
    s.op(ge_cmd(kOpBlendEquation, 4), eq).opv(ge_cmd(kOpBlendColor, 16), bc, 4);
    s.op(ge_cmd(kOpLogicOpEnable, 4), b.logic).op(ge_cmd(kOpLogicOp, 4), static_cast<uint32_t>(b.logic_op));
    s.op(ge_cmd(kOpColorMask, 4), b.color_mask & 0xfu);
}

// The pattern rows of target row y go to GL window row height - 1 - y (bit 31: x 0, as the GE takes them [T])
void stipple(ImpactDev* d, Stream& s, const pipe::State& st, const Target& t, bool fill) {
    const bool on = fill && (st.rs.flags & abi::kPipeRsPolyStipple);
    s.op(ge_cmd(kOpPolyStippleEnable, 4), on);
    if (!on) return;
    uint32_t p[32];
    const bool up = st.rs.flags & abi::kPipeRsFragCoordLowerLeft;
    for (uint32_t y = 0; y < 32; ++y) p[(d->height - 1 - y) & 31] = st.rs.poly_stipple[(up ? t.h - 1 - y : y) & 31];
    s.opv(ge_cmd(kOpPolyStipple, 128), p, 32);
}

bool usable(ImpactDev* d) {
    Ge* g = ge_of(d);
    return g && g->up && !d->hung;
}

enum class Fit : uint8_t { kDraw, kEmpty, kDecline };

Fit make_target(ImpactDev* d, const pipe::State& st, Target& t, pipe::Rect& clip) {
    FbDev* self = &d->base;
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*self, "impact: no colour target"), Fit::kDecline;
    const pipe::Surface& cs = st.color[0];
    if (cs.tiling != 1 || !color_fmt(cs.fmt) || cs.samples > 1 || cs.layer || cs.level)
        return pipe_decline(*self, "impact: colour target outside the frame buffer slots", static_cast<uint32_t>(cs.fmt)), Fit::kDecline;
    if (cs.width > d->width || cs.height > d->height)
        return pipe_decline(*self, "impact: colour target larger than the screen"), Fit::kDecline;
    t.w = cs.width, t.h = cs.height;
    const pipe::Surface& z = st.zs;
    if (z.valid()) {
        if (!z.driver_zs || z.fmt != PipeFmt::kZ24UnormS8Uint)
            return pipe_decline(*self, "impact: depth target not the board Z buffer", static_cast<uint32_t>(z.fmt)), Fit::kDecline;
        if (z.width < t.w || z.height < t.h)
            return pipe_decline(*self, "impact: depth target smaller than the colour target"), Fit::kDecline;
        t.depth = t.stencil = true;
    }
    return fixed::clip_rect(st, t.w, t.h, clip) ? Fit::kDraw : Fit::kEmpty;
}

// Closest modes of the fragment state outside the texture unit and the blender
void draw_notes(const FbDev* self, const pipe::State& st) {
    if (st.ff && st.ff->fog != abi::PipeFog::kOff) fixed::note(self, "fog");
    if (st.ff && pipe::color_sum(*st.ff)) fixed::note(self, "secondary colour per pixel (added per vertex)");
    if (st.ds.stencil && (st.ds.back.func != st.ds.front.func || st.ds.back.ref != st.ds.front.ref ||
                          st.ds.back.fail != st.ds.front.fail || st.ds.back.zfail != st.ds.front.zfail ||
                          st.ds.back.zpass != st.ds.front.zpass))
        fixed::note(self, "two-sided stencil");
    if (st.ds.stencil) {
        const pipe::Stencil& f = st.ds.front;
        if (f.fail >= PipeStencilOp::kIncrWrap || f.zfail >= PipeStencilOp::kIncrWrap || f.zpass >= PipeStencilOp::kIncrWrap)
            fixed::note(self, "stencil operation");
    }
}

// FbDev::fixed_exact. The board Z buffer has no CPU path and textures live in TRAM: draws with either keep their
// closest modes, as software cannot reach them
bool fixed_exact(FbDev* self, const pipe::State& st) {
    if (st.zs.valid() || (st.ff && tnl::tex_units(st))) return true;
    return fixed_exact_by_notes(*self, [&] {
        uint32_t bf[2], eq;
        draw_notes(self, st), blend_words(self, st.blend[0], bf, eq);
    });
}

// Vertices: Color4ub {r << 24 | g << 16 | b << 8 | a} when it changed, Vertex3f in normalised device coordinates. With
// a texture: its coordinates before each vertex, TexCoord2f, or TexCoord4f {s, t, 0, q} when a q is not 1; Vertex4f
// {x w, y w, z w, w} with w = 1 / rhw when the batch has perspective, so the GE interpolates them with it [S]
bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    ImpactDev* d = dev_of(self);
    if (!usable(d)) return pipe_decline(*self, "impact: no geometry engine");
    Target t;
    pipe::Rect clip;
    if (const Fit f = make_target(d, st, t, clip); f != Fit::kDraw) return f == Fit::kEmpty;
    if (!target_slot(d, st.color[0], clip, false, t.slot)) return slot_decline(self, d);
    if (t.depth) depth_owner(d, st.zs, false);
    draw_notes(self, st);
    if (!ge_gl_ctx(d)) return false;
    TexDraw td;
    if (!tex_prepare(d, st, td)) return false;
    const bool tex = td.on && b.units;
    bool proj = false, persp = false;
    for (uint32_t i = 0; tex && i < b.verts; ++i) proj |= b.tex(i, 0)[3] != 1.0f, persp |= b.vertex(i).rhw != 1.0f;

    Stream s(d);
    window(d, s, t.slot);
    scissor(d, s, clip);
    depth_state(s, st, t);
    color_state(d, s, st);
    stipple(d, s, st, t, b.fill);
    tex_state(d, s, td);

    const float sx = 2.0f / static_cast<float>(d->width), sy = 2.0f / static_cast<float>(d->height);
    const uint32_t per = 2 + 5 + (tex ? 5 : 0);
    uint32_t last = 0;
    bool have = false;
    for (uint32_t v0 = 0; v0 + 3 <= b.verts;) {
        // one Begin / End per stream buffer, whole triangles (the GE hangs on fragments [T])
        s.room(2 + 3 * per + 1);
        s.op(ge_cmd(kOpBegin + 4, 0)); // GL_TRIANGLES 0x1a00
        while (v0 + 3 <= b.verts && s.n + 3 * per + 1 <= sizeof(s.w) / sizeof(s.w[0])) {
            for (uint32_t k = 0; k < 3; ++k) {
                const tnl::Vertex& v = b.vertex(v0 + k);
                const uint32_t c = tnl::color_with_spec(v);
                const uint32_t ub = ((c >> 16 & 255) << 24 | (c >> 8 & 255) << 16 | (c & 255) << 8 | c >> 24) | (tex ? td.white : 0);
                if (!have || ub != last) s.w[s.n++] = kColor4ub, s.w[s.n++] = ub, last = ub, have = true;
                if (tex) {
                    const float* tc = b.tex(v0 + k, 0);
                    if (proj) {
                        s.w[s.n++] = kTexCoord4f, s.w[s.n++] = fui(tc[0]), s.w[s.n++] = fui(tc[1]), s.w[s.n++] = 0, s.w[s.n++] = fui(tc[3]);
                    } else {
                        s.w[s.n++] = kTexCoord2f, s.w[s.n++] = fui(tc[0]), s.w[s.n++] = fui(tc[1]);
                    }
                }
                const float x = v.x * sx - 1.0f, y = 1.0f - v.y * sy, z = v.z * 2.0f - 1.0f;
                if (persp) {
                    const float w = 1.0f / v.rhw;
                    s.w[s.n++] = kVertex4f, s.w[s.n++] = fui(x * w), s.w[s.n++] = fui(y * w), s.w[s.n++] = fui(z * w), s.w[s.n++] = fui(w);
                } else {
                    s.w[s.n++] = kVertex3f, s.w[s.n++] = fui(x), s.w[s.n++] = fui(y), s.w[s.n++] = fui(z);
                }
            }
            v0 += 3;
        }
        s.op(ge_cmd(kOpEnd + 4, 0)); // 0x2400
        if (!s.flush()) return false;
    }
    if (!s.flush()) return false;
    d->triangles += b.verts / 3;
    slot_touch(d, t.slot, clip.x, clip.y, clip.w, clip.h);
    return !d->hung;
}

// Colour, depth and stencil clears of the GE (0xba10 / 0xbc04 / 0xbe04, then 0x1500 / 0x4a00 / 0x4c00 [T]) within
// the scissor and the masks
bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    ImpactDev* d = dev_of(self);
    if (!usable(d)) return pipe_decline(*self, "impact: no geometry engine");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    const bool color = (clr.mask & abi::kPipeClearColor) && st.ncolor && st.color[0].valid();
    const bool depth = (clr.mask & abi::kPipeClearDepth) && st.zs.valid() && (all || st.ds.depth_write);
    const bool stencil = (clr.mask & abi::kPipeClearStencil) && st.zs.valid();
    if (!color && !depth && !stencil) return true;
    Target t;
    pipe::Rect clip;
    if (const Fit f = make_target(d, st, t, clip); f != Fit::kDraw) return f == Fit::kEmpty;
    const uint8_t mask = all ? 15 : st.blend[0].color_mask;
    if (!target_slot(d, st.color[0], clip, color && (mask & 7) == 7, t.slot)) return slot_decline(self, d);
    if (t.depth) depth_owner(d, st.zs, depth && clip.x == 0 && clip.y == 0 && clip.w == st.zs.width && clip.h == st.zs.height);
    if (!ge_gl_ctx(d)) return false;
    Stream s(d);
    window(d, s, t.slot);
    scissor(d, s, clip);
    s.op(ge_cmd(kOpColorMask, 4), mask);
    s.op(ge_cmd(kOpDepthMask, 4), 1).op(ge_cmd(kOpStencilMask, 4), all ? 0xff : st.ds.front.writemask);
    if (color) {
        const uint32_t c[4] = {fui(clr.color[0]), fui(clr.color[1]), fui(clr.color[2]), fui(clr.color[3])};
        s.opv(ge_cmd(kOpClearColor, 16), c, 4).op(ge_cmd(kOpClearColorBuf, 0));
    }
    if (depth) {
        // the GE's depth d * 2^24, 1.0 as 0xffffff, not libGLcore's d * 0xffffff (Mesa impact_render.c:2057, traced 0.75)
        const double z = gpu::fmath::clamp(clr.depth, 0.0f, 1.0f) * 16777216.0;
        s.op(ge_cmd(kOpClearDepth, 4), z < 16777215.0 ? static_cast<uint32_t>(z) : 0xffffffu).op(ge_cmd(kOpClearDepthBuf, 0));
    }
    if (stencil) s.op(ge_cmd(kOpClearStencil, 4), clr.stencil).op(ge_cmd(kOpClearStencilBuf, 0));
    if (!s.flush()) return false;
    if (color) slot_touch(d, t.slot, clip.x, clip.y, clip.w, clip.h);
    return !d->hung;
}

// Depth BOs of up to the screen's size are the board Z buffer (24-bit depth, 8-bit stencil)
uint64_t pipe_zs_size(FbDev* self, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t pitch) {
    ImpactDev* d = dev_of(self);
    if (!usable(d) || fmt != PipeFmt::kZ24UnormS8Uint || w > d->width || h > d->height) return 0;
    return uint64_t{pitch} * h;
}

// Textures in the driver's layout (impact_tex.cc); depth stays in the board Z buffer: its readback and upload need the
// GE's ReadPixels / DrawPixels path of depth, not built
uint64_t pipe_tex_size(FbDev* self, const pipe::Texture& t) { return tex_size(dev_of(self), t); }

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    if (t.driver_zs) return pipe_decline(*self, "impact: depth readback needs the GE depth pixel path");
    return (!layer && tex_read(dev_of(self), t, level, x, y, w, h, data)) || pipe_decline(*self, "impact: texture readback", static_cast<uint32_t>(t.fmt));
}
bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    if (t.driver_zs) return pipe_decline(*self, "impact: depth upload needs the GE depth pixel path");
    return (!layer && tex_write(dev_of(self), t, level, x, y, w, h, data)) || pipe_decline(*self, "impact: texture upload", static_cast<uint32_t>(t.fmt));
}

// One texture unit of RGBA8 with TRAM (Mesa: MaxTextureUnits 1); environments
// MODULATE, DECAL and BLEND with REPLACE by white vertex colours, no ADD [T]; wraps REPEAT, CLAMP, CLAMP_TO_BORDER [T]
// and CLAMP_TO_EDGE as GL_CLAMP's word [I]
void pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const bool tex = tex_ready(dev_of(self));
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.hw_level = c.level;
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = tex ? 1u << kTexMaxLog2 : 0, c.max_fs_units = tex ? 1 : 0, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = fui(1.0f), c.max_line_width = fui(1.0f);
    c.env_ops = tex ? 1u << static_cast<uint32_t>(abi::PipeEnvOp::kReplace) | 1u << static_cast<uint32_t>(abi::PipeEnvOp::kModulate) |
                          1u << static_cast<uint32_t>(abi::PipeEnvOp::kInterpolate)
                    : 0;
    c.blend_src = kSrcFactors, c.blend_dst = kDstFactors, c.blend_eqs = kBlendEqs;
    c.stencil_ops = kStencilOps;
    c.tex_wraps = tex ? 1u << static_cast<uint32_t>(abi::PipeWrap::kRepeat) | 1u << static_cast<uint32_t>(abi::PipeWrap::kClamp) |
                            1u << static_cast<uint32_t>(abi::PipeWrap::kClampToEdge) | 1u << static_cast<uint32_t>(abi::PipeWrap::kClampToBorder)
                      : 0;
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedPolyStipple | abi::kPipeFixedColorMask;
}

uint32_t pipe_fmt_caps(FbDev* self, PipeFmt f) {
    const bool tex = tex_ready(dev_of(self)) && (f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm);
    const uint32_t t = tex ? abi::kFmtCapFilter | abi::kFmtCapTexture : 0;
    if (color_fmt(f)) return abi::kFmtCapRender | abi::kFmtCapBlend | t;
    if (f == PipeFmt::kZ24UnormS8Uint) return abi::kFmtCapRender;
    return t;
}

} // namespace

void init_3d(FbDev& b) {
    ImpactDev* d = dev_of(&b);
    if (!usable(d)) return;
    g_2d = {b.hw_fill_rect, b.hw_blit_2d, b.hw_blit_mono1bpp, b.hw_set_scanout, b.pipe_write, b.pipe_write_rows,
            b.pipe_copy, b.pipe_cpu_wrote, b.color_show, b.color_cpu_begin, b.color_cpu_end, b.color_2d,
            b.hw_wait_idle, b.hw_set_mode, b.hw_vram_free};
    b.hw_fill_rect = g_2d.fill ? fill_x : nullptr;
    b.hw_blit_2d = g_2d.blit ? blit_x : nullptr;
    b.hw_blit_mono1bpp = g_2d.mono ? mono_x : nullptr;
    b.hw_set_scanout = g_2d.scanout ? scanout_x : nullptr;
    b.pipe_write = g_2d.write ? write_x : nullptr;
    b.pipe_write_rows = g_2d.write_rows ? write_rows_x : nullptr;
    b.pipe_copy = g_2d.copy ? copy_x : nullptr;
    b.pipe_cpu_wrote = g_2d.cpu_wrote ? cpu_wrote_x : nullptr;
    b.color_show = g_2d.show ? show_x : nullptr;
    b.color_cpu_begin = g_2d.cpu_begin ? cpu_begin_x : nullptr;
    b.color_cpu_end = g_2d.cpu_end ? cpu_end_x : nullptr;
    b.color_2d = g_2d.op_2d ? op_2d_x : nullptr;
    b.hw_wait_idle = g_2d.wait_idle ? wait_idle_x : nullptr;
    b.hw_set_mode = g_2d.set_mode ? set_mode_x : nullptr;
    b.hw_vram_free = vram_free_x;
    b.pipe_caps = pipe_caps;
    b.pipe_fmt_caps = pipe_fmt_caps;
    b.draw_tris = draw_tris, b.fixed_exact = fixed_exact;
    b.pipe_clear = pipe_clear;
    b.pipe_zs_size = pipe_zs_size;
    b.pipe_tex_size = pipe_tex_size;
    b.pipe_tex_read = pipe_tex_read;
    b.pipe_tex_write = pipe_tex_write;
    b.pipe_native_only = true;
    init_sys(b), b.pipe_tex_sys = true; // textures in system pages load straight from them
}

} // namespace fb::impact
