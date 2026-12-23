// SGI IMPACT textures: TRAM placement, loads through the GE pixel path and the draw words of the one texture unit
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From the Mesa DRI driver of mesa-remeber (impact_tex.c, impact_cmd.c: mgrTM_DoTexLoad and mgrTM_DrawSetup as
// libGLcore sends them), the Linux drm/impact GE fence and DMA waits and the 3D command reference §4.6, §5.3, §6b,
// §6c of ~/src/sgi/docs; grades as in regs.h. Texels stay in their BO in host memory, in the driver's layout: the
// RGBA bytes of the host path libGLcore DMAs, level after level in tight rows. TRAM caches the levels draws sample;
// nothing renders into textures, so the BO keeps the texels and pipe_tex_read reads them there.

#include "drivers/common/fixed_util.h"
#include "drivers/sgi-impact/impact_ge.h"

namespace fb::impact {

namespace {

using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFilter;
using abi::PipeMipFilter;
using abi::PipeTexTarget;
using abi::PipeWrap;

constexpr uint32_t kSelTex = 3; // libGLcore loads every texture through selector 3 (DMACTRL 0xa7) [T]
// RGBA, 8-bit components, TRAM configuration C = 2 (3D §4.6.1 rules 1-5, first-rgba8: 0x40859, 0x10084, 0x34026 [T])
constexpr uint32_t kR111 = 0x40858, kR180Size = 0x4, kR1a1 = 0x34026, kR159 = 0x80;
constexpr uint32_t kR1a1Mip = 0xe00;                    // 0x1a1 bits 11:9 of a mipmapped texture [T]
constexpr uint32_t kR180Always = 0x10000, kR180Mip = 0x20 | 0x80000, kR180MipLinear = 0x40, kR180MagLinear = 0x80,
                   kR180MinLinear = 0x100, kR180WrapS = 0x800, kR180WrapT = 0x1000, kR180Clamp = 0x4000; // [T]
constexpr uint32_t kEnvModulate = 0, kEnvDecal = 1 << 1, kEnvBlend = 2 << 1; // 0x111 bits 2:1 [T]
constexpr uint32_t kI2f255 = 0x3b808081, kClamp255 = 0x437f0000; // 1/255, 255.0
constexpr uint32_t kPixModeTex = 0x152;                          // ERAM pix_mode of __glMgrSendPixels [T]
constexpr uint32_t kPackRgba[8] = {0x83800, 0x83000, 0x82800, 0x82000, 0x81800, 0x81000, 0x80800, 0x40080000}; // [T]
// Words of a stage block that describe a GE's line, zero for a GE without data (2-GE captures [T])
constexpr uint32_t kZeroI2f = 0x1d, kZeroCmat = 0x1b, kZeroCleanup = 0x05;

// .u words (SYMBOL_LOCATION indices, Mesa impact_hqsym.h [T, S])
enum Sym : uint32_t {
    kTag142 = 7, kTag143 = 8, kTag111 = 53, kTag180 = 54, kTag181 = 55, kTag183 = 57, kTag184 = 58, kTag185 = 59,
    kTag18b = 65, kTag18c = 66, kTag190 = 67, kSlotSel = 67, kSlotLevel = 68, kSlotMip = 70, kTag1a0 = 72,
    kTag1a1 = 73, kTag1a2 = 74, kPpChain = 103, kPpCleanup = 105, kPpPack = 106, kPpCmat = 119, kPpI2f = 184,
    kPpClamp = 193, kPpSplit = 196, kEnt222 = 222, kEnt223 = 223, kEnt229 = 229, kEnt234 = 234, kPpChainEnd = 242,
    kPixMode = 243, kPpStore = 258, kPpRect = 296, kXferTex = 298, kPpSend = 301,
};
constexpr uint32_t kTexLoadAdd = 9; // ERAM tex_load = pp_rect's word + 9 (mgrTM_DoTexLoad [S])

uint32_t sym(const Ge& g, Sym s) { return g.sym[s]; }

bool tex_fmt(PipeFmt f) { return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm; }
uint32_t lsize(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }
uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// Level sizes of a texture as the board takes it: 1D textures are one row high
uint32_t tex_h(const pipe::Texture& t) { return t.target == PipeTexTarget::k1D ? 1u : t.height; }
uint64_t level_off(const pipe::Texture& t, uint32_t level) {
    uint64_t off = 0;
    for (uint32_t l = 0; l < level; ++l) off += uint64_t{lsize(t.width, l)} * lsize(tex_h(t), l) * 4;
    return off;
}

// Units of a level (tex_load word 5): 64x64-texel tiles, none for levels below 32 wide and at most 32 rows (irixemu
// deepshape, Mesa level_w5 [T])
uint32_t level_w5(uint32_t w, uint32_t h) { return w < 32 && h <= 32 ? 0 : div_up(w, 64) * div_up(h, 64); }

// Slot words from unit start on, returns the units used (mgrTM_DoTexLoad, Mesa layout_slots): a single level takes
// max(w5, 1) units and word 4 the unit before; in a chain levels from 64 texels wide take one unit more when they take
// several or the next level takes one, word 4 is the level's last unit, levels below one unit share one at the end, odd
// levels sit in the second bank (bit 8) [T values, rules I]
uint32_t layout(TexRes& r, uint32_t start) {
    for (uint32_t l = 0; l < r.levels; ++l) r.level[l].w5 = level_w5(lsize(r.w, l), lsize(r.h, l));
    if (r.levels == 1) {
        r.level[0].slot = start, r.level[0].w4 = start - 1; // 0xffffffff at unit 0 [T]
        return r.level[0].w5 ? r.level[0].w5 : 1;
    }
    uint32_t cur = start;
    bool small = false;
    for (uint32_t l = 0; l < r.levels; ++l) {
        const uint32_t w5 = r.level[l].w5;
        if (!w5) continue;
        const uint32_t n = lsize(r.w, l) < 64 ? w5 : w5 + (w5 > 1 || (l + 1 < r.levels && r.level[l + 1].w5));
        r.level[l].slot = cur | (l & 1 ? 0x100u : 0u), r.level[l].w4 = cur + n - 1;
        cur += n;
    }
    for (uint32_t l = 0; l < r.levels; ++l)
        if (!r.level[l].w5) r.level[l].slot = cur | (l & 1 ? 0x100u : 0u), r.level[l].w4 = cur, small = true;
    return cur - start + small;
}

// Register list 0x7c08 {n, 3n + 1 rounded down to even} with its raw block of (index, value, tag) triples [T]
void reglist(GeStream& s, const uint32_t (*t)[3], uint32_t n) {
    const uint32_t m = (3 * n + 1) & ~1u;
    s.room(4 + m);
    s.w[s.n++] = kGeRegList, s.w[s.n++] = n, s.w[s.n++] = m, s.w[s.n++] = kRawBlock | 4 * m;
    for (uint32_t i = 0; i < n; ++i) s.w[s.n++] = t[i][0], s.w[s.n++] = t[i][1], s.w[s.n++] = t[i][2];
    if (n & 1) s.w[s.n++] = 0;
}
void reg1(GeStream& s, uint32_t idx, uint32_t v, uint32_t tag) {
    const uint32_t t[1][3] = {{idx, v, tag}};
    reglist(s, t, 1);
}
// 0x7f08 {1, 2} with one (index, value) pair [T]
void reglist_b(GeStream& s, uint32_t idx, uint32_t v) {
    const uint32_t w[5] = {1, 2, kRawBlock | 8, idx, v};
    s.opv(ge_cmd(kOpRegListB, 8), w, 5);
}

// GE memory write, ERAM 0xcd / CRAM 0x80 (__glMgrInitPixelStateERAM/CRAM [S layout, T values]): list b is the second
// GE's, on one GE none
void gemem(ImpactDev* d, GeStream& s, bool cram, uint32_t addr, const uint32_t* a, uint32_t na, const uint32_t* b = nullptr) {
    const uint32_t div = cram ? 5 : 4, nb = d->num_ge > 1 ? na : 0, bytes = 4 * (na + nb) + 0x20, words = bytes / 4;
    if (!b) b = a;
    const uint32_t op = cram ? kOpCram : kOpEram;
    s.room(2 + words + 1);
    if (bytes >= 0x100) {
        s.w[s.n++] = ge_cmd(op, 0), s.w[s.n++] = kRawBlock | bytes;
    } else {
        s.w[s.n++] = ge_cmd(op, bytes);
    }
    s.w[s.n++] = na / div, s.w[s.n++] = na % div, s.w[s.n++] = 4 * na, s.w[s.n++] = addr, s.w[s.n++] = 0;
    s.w[s.n++] = (na == 0) | (nb == 0) << 1, s.w[s.n++] = na;
    for (uint32_t i = 0; i < na; ++i) s.w[s.n++] = a[i];
    s.w[s.n++] = nb;
    for (uint32_t i = 0; i < nb; ++i) s.w[s.n++] = b[i];
    if (bytes >= 0x100 && (words & 1)) s.w[s.n++] = 0;
}

// A stage block: the second GE's own words when its line differs, else a copy with the line words cleared for a GE
// that gets no data (Mesa pp_block, impact_gemem_pp [T: 2 GE])
void pp_block(ImpactDev* d, GeStream& s, bool cram, uint32_t addr, const uint32_t* a, const uint32_t* b, uint32_t n, uint32_t zero, bool idle) {
    uint32_t z[17];
    bool same = true;
    for (uint32_t i = 0; i < n; ++i) same &= a[i] == b[i];
    if (same && idle && d->num_ge > 1) {
        for (uint32_t i = 0; i < n; ++i) z[i] = zero >> i & 1 ? 0 : a[i];
        return gemem(d, s, cram, addr, a, n, z);
    }
    gemem(d, s, cram, addr, a, n, same ? a : b);
}

// RGBA-ub stages for GE lines of wpl words (3D §6b, §6c, Mesa rgba_ub_words [T])
struct Stages {
    uint32_t i2f[6], cmat[5], clamp[17], cleanup[7];
};
void stage_words(const Ge& g, uint32_t wpl, uint32_t w6, Stages& o) {
    const uint32_t pw = g.pp_word, comps = 4 * wpl;
    const uint32_t i2f[6] = {4 * (wpl | 1), g.i2f_rgba, pw, comps / 24, comps % 24, kI2f255};
    const uint32_t cmat[5] = {comps / 8, comps % 8, 0, pw, pw};
    const uint32_t cleanup[7] = {comps % 8 ? 0x42000000u : 0u, 0x42010000, 4 * (wpl | 1), 1, 0x34000, 0, w6};
    for (uint32_t i = 0; i < 6; ++i) o.i2f[i] = i2f[i];
    for (uint32_t i = 0; i < 5; ++i) o.cmat[i] = cmat[i];
    for (uint32_t i = 0; i < 7; ++i) o.cleanup[i] = cleanup[i];
    o.clamp[0] = pw, o.clamp[1] = 0x1a000, o.clamp[2] = pw, o.clamp[3] = comps / 24, o.clamp[4] = comps % 24;
    for (uint32_t i = 5; i < 17; ++i) o.clamp[i] = kClamp255;
}

// Texels of a strip row the first of two GEs takes, 0: one GE (Mesa ge_split; irixemu subtex2 / subtex3 [T])
uint32_t ge_split(bool two, uint32_t n, bool contig) {
    if (!two || n < 32) return 0;
    uint32_t a = n / 2 / 2 * 2;
    if (contig && n - a > 64) a = (n - 64 + 1) & ~1u;
    return a;
}

// One strip of tw texels from column x0 of a W x H level at offset at of selector 3, rows W * 4 bytes apart:
// GE lines of d rows within 64 words on either GE, whole rows merged only for strips of the whole row (Mesa
// upload_strip / rgba_lines [T])
struct Strip {
    uint32_t wpl, wpl_b, lines, w6;
};
bool strip(ImpactDev* d, GeStream& s, uint32_t W, uint32_t H, uint32_t at, uint32_t x0, uint32_t tw, Stages* last, bool& have) {
    const Ge& g = *ge_of(d);
    const bool two = d->num_ge > 1, contig = tw == W;
    const uint32_t a = ge_split(two, tw, contig), ra = a ? a : tw, rb = a ? tw - a : 0;
    uint32_t k = 1;
    if (contig && !(tw & 1))
        for (uint32_t i = 2; i <= H && i * (ra > rb ? ra : rb) <= 64; ++i)
            if (!(H % i)) k = i;
    const Strip st = {k * ra, k * rb, H / k, k > 1 ? k : contig && tw == 64 * (a ? 2u : 1u) ? H : 1};
    Stages sa, sb;
    stage_words(g, st.wpl, st.w6, sa);
    stage_words(g, st.wpl_b ? st.wpl_b : st.wpl, st.w6, sb);
    // the stage blocks go again when they differ from the last strip's (libGLcore's stage cache [T: subtex])
    bool same = have;
    for (uint32_t i = 0; same && i < 6; ++i) same = sa.i2f[i] == last[0].i2f[i] && sb.i2f[i] == last[1].i2f[i];
    for (uint32_t i = 0; same && i < 7; ++i) same = sa.cleanup[i] == last[0].cleanup[i] && sb.cleanup[i] == last[1].cleanup[i];
    if (!same) {
        const bool idle = two && !a;
        pp_block(d, s, false, sym(g, kPpI2f), sa.i2f, sb.i2f, 6, kZeroI2f, idle);
        pp_block(d, s, true, sym(g, kPpCmat), sa.cmat, sb.cmat, 5, kZeroCmat, idle);
        pp_block(d, s, false, sym(g, kPpClamp), sa.clamp, sb.clamp, 17, kZeroI2f, idle);
        pp_block(d, s, true, sym(g, kPpCleanup), sa.cleanup, sb.cleanup, 7, kZeroCleanup, idle);
        const uint32_t store[1] = {sym(g, kEnt234)};
        gemem(d, s, true, sym(g, kPpStore), store, 1);
        gemem(d, s, true, sym(g, kPpPack), kPackRgba, 8);
        last[0] = sa, last[1] = sb, have = true;
    }
    // 0x159: RGBA, word parity of the (second GE's) line [T]
    const uint32_t ow = st.wpl_b ? st.wpl_b : st.wpl;
    reglist_b(s, kRssXfrMode, 0x00c00000 | kR159 | (ow & 1) << 16);
    const uint32_t rect[5] = {x0, 0, tw, H, H << 16 | tw}, send[6] = {0, 0, 0, 0, 1, 0};
    gemem(d, s, false, sym(g, kPpRect), rect, 5);
    gemem(d, s, false, sym(g, kPpSend), send, 6);
    // 0x8d20 {words per line of GE 0, of GE 1, 0, lines % 3, lines / 3, depth, entry, flags} [S, T]
    const uint32_t flags = 0x08 | (st.wpl & 1) | (st.wpl_b & 1) << 1 | (!st.wpl) << 2 | (!st.wpl_b) << 4 | 0x80;
    const uint32_t xw[8] = {st.wpl, st.wpl_b, 0, st.lines % 3, st.lines / 3, 1, sym(g, kXferTex), flags};
    s.opv(ge_cmd(kOpPixelXfer, 32), xw, 8);
    // host->GE DMA: rows of whole-width strips of 8-byte multiples go as one row (__glMgr_WriteDMAHQSetup [S, T])
    const uint32_t rowbytes = tw * 4;
    uint32_t pitch = W * 4, off = at + x0 * 4, rows = H, bytes = rowbytes;
    if (contig && !(rowbytes % 8)) {
        if (uint64_t{rows} * bytes < (1u << 20)) {
            bytes *= rows, rows = 1;
        } else {
            while (bytes < (512u << 10) && !(rows & 1)) bytes *= 2, rows /= 2;
        }
        pitch = bytes;
    }
    const uint32_t dma[12] = {kHqPgList0, 0x80000000, kHqPgWidth, pitch, kHqPgOffset, 0, kHqPgStartAddr, off, kHqPgLineCnt, rows, kHqPgWidthA, bytes};
    s.room(12);
    for (uint32_t w : dma) s.w[s.n++] = w;
    if (!s.flush() || !dma_to_ge(d, kSelTex)) return false;
    reglist_b(s, kRssXfrMaskLo, 0xffffffff);
    return true;
}

// The CPU-side GE fence of each glTexImage2D: flag bit 17 cleared, 0xa20c {3, 0, 0}, bit 17 set by the GE, then its
// answer read (Linux impact_ge_fence [T])
bool ge_fence(ImpactDev* d) {
    wr(d, d->chip->flags_clr, 0x20000);
    const uint32_t f[4] = {ge_cmd(kOpGeFence, 12), 3, 0, 0};
    if (!ge_stream(d, f, 4) || !poll(d, d->chip->flags, 0x20000, 0x20000, 100000, "GE fence")) return false;
    (void)rd(d, kHq4GeDiag1);
    return true;
}

// One level of W x H texels at offset at of selector 3 into its TRAM units (mgrTM_SendTexmode1 / mgrTM_DoTexLoad,
// Mesa emit_level_upload, irixemu texstrip [T])
bool load_level(ImpactDev* d, const TexRes& r, uint32_t l, uint32_t env, uint32_t at) {
    const Ge& g = *ge_of(d);
    const uint32_t W = lsize(r.w, l), H = lsize(r.h, l);
    GeStream s(d);
    s.op(ge_cmd(kOpTexDisable, 0));
    const uint32_t pre[3][3] = {{0x1a0, 0, sym(g, kTag1a0)}, {0x18b, 0, sym(g, kTag18b)}, {kRssTexMode1, kR111 | env, sym(g, kTag111)}};
    reglist(s, pre, 3);
    s.op(ge_cmd(kOpTexDraw5f, 4), 0);
    if (!s.flush() || !ge_fence(d)) return false;
    reg1(s, 0x1a1, kR1a1 | (r.mip ? kR1a1Mip : 0), sym(g, kTag1a1));
    // 0x1a2: the level's log2 height, log2 width and index (t-mip-* [T]; another size hung the GE)
    reg1(s, 0x1a2, fixed::log2_floor(H) << 8 | fixed::log2_floor(W) << 4 | l, sym(g, kTag1a2));
    const uint32_t save[5] = {0xffffffff, 0x01400000, 0, 0, 3};
    s.opv(ge_cmd(kOpRssSave, 20), save, 5);
    const TexLevel& lv = r.level[l];
    const uint32_t e3d[6] = {W, 0, l, lv.slot, lv.w4, lv.w5};
    gemem(d, s, false, sym(g, kPpRect) + kTexLoadAdd, e3d, 6);
    s.op(ge_cmd(kOpTexLoadBegin, 0));
    const uint32_t chain[8] = {sym(g, kEnt229), 0, sym(g, kEnt223), sym(g, kPpI2f), sym(g, kEnt222), sym(g, kPpCmat), sym(g, kEnt234), sym(g, kPpClamp)};
    const uint32_t zero[1] = {0}, mode[1] = {kPixModeTex};
    gemem(d, s, true, sym(g, kPpChain), chain, 8);
    gemem(d, s, true, sym(g, kPpChainEnd), zero, 1);
    gemem(d, s, false, sym(g, kPixMode), mode, 1);
    const uint32_t tw = W < (d->num_ge > 1 ? 128u : 64u) ? W : d->num_ge > 1 ? 128u : 64u;
    Stages last[2];
    bool have = false;
    for (uint32_t x = 0; x < W; x += tw)
        if (!strip(d, s, W, H, at, x, tw, last, have)) return false;
    s.op(ge_cmd(kOpTexLoadEnd, 0)).op(ge_cmd(kOpRssRestore, 0));
    reg1(s, 0x181, 0, sym(g, kTag181));
    return s.flush();
}

// The levels of r from the BO into TRAM on selector 3: straight from its system pages, else through the staging pool
bool load(ImpactDev* d, TexRes& r, const pipe::Texture& t, uint32_t env) {
    Ge& g = *ge_of(d);
    const SysMem* m = sys_at(d, t.mem.vram);
    const bool direct = m && t.mem.vram - m->off + level_off(t, t.levels) <= ~uint32_t{0};
    if (!(direct ? sys_table(d, kSelTex, *m) : table_install(d, kSelTex, &d->pool.pa, 1, d->pool.bytes, kOwnerPool, false))) return false;
    for (uint32_t l = 0; l < r.levels; ++l) {
        const uint32_t W = lsize(r.w, l), H = lsize(r.h, l), bytes = W * H * 4;
        const uint64_t src = t.mem.vram + level_off(t, r.base + l);
        if (direct) {
            ++d->tex_direct;
        } else {
            if (bytes > d->pool.bytes || !wait_dma_done(d)) return false;
            __builtin_memcpy(d->pool.va, host(d, src), bytes);
            ++d->tex_staged;
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (!load_level(d, r, l, env, direct ? static_cast<uint32_t>(src - m->off) : 0)) return false;
    }
    g.tex_on = false; // the loads leave texturing off
    r.loaded = true;
    return !d->hung;
}

// TRAM units [start, start + n) for r: the lowest free range, else the textures used least recently give theirs up
bool place(Ge& g, TexRes& r) {
    const uint32_t n = layout(r, 0);
    if (n > g.tram_units) return false;
    for (;;) {
        uint32_t at = 0;
        for (bool moved = true; moved;) {
            moved = false;
            for (const TexRes& o : g.tex)
                if (o.units && at < o.start + o.units && o.start < at + n) at = o.start + o.units, moved = true;
        }
        if (at + n <= g.tram_units) {
            r.start = at, r.units = n;
            layout(r, at);
            return true;
        }
        size_t lru = g.tex.size();
        for (size_t i = 0; i < g.tex.size(); ++i)
            if (lru == g.tex.size() || g.tex[i].last_use < g.tex[lru].last_use) lru = i;
        if (lru == g.tex.size()) return false;
        g.tex[lru] = g.tex.back();
        g.tex.pop();
    }
}

bool is_tex(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kTexture) || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0); }
bool is_prev(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kPrevious) || s == static_cast<uint32_t>(PipeEnvSrc::kPrimary); }
constexpr uint32_t kColor = static_cast<uint32_t>(PipeEnvOperand::kColor), kAlpha = static_cast<uint32_t>(PipeEnvOperand::kAlpha);

// Halves of the texture environment the board has
enum class Rgb : uint8_t { kPrev, kTex, kModulate, kDecal, kBlend, kOther };
enum class Alpha : uint8_t { kPrev, kTex, kModulate, kOther };
Rgb rgb_half(const abi::PipeTexEnv& e) {
    const uint32_t* s = e.src_rgb;
    const uint32_t* o = e.operand_rgb;
    const auto op = static_cast<PipeEnvOp>(e.op_rgb);
    if (op == PipeEnvOp::kReplace && o[0] == kColor) return is_prev(s[0]) ? Rgb::kPrev : is_tex(s[0]) ? Rgb::kTex : Rgb::kOther;
    if (op == PipeEnvOp::kModulate && o[0] == kColor && o[1] == kColor && ((is_tex(s[0]) && is_prev(s[1])) || (is_prev(s[0]) && is_tex(s[1]))))
        return Rgb::kModulate;
    if (op == PipeEnvOp::kInterpolate && is_prev(s[1]) && is_tex(s[2]) && o[0] == kColor && o[1] == kColor) {
        if (is_tex(s[0]) && o[2] == kAlpha) return Rgb::kDecal;
        if (s[0] == static_cast<uint32_t>(PipeEnvSrc::kConstant) && o[2] == kColor) return Rgb::kBlend;
    }
    return Rgb::kOther;
}
Alpha alpha_half(const abi::PipeTexEnv& e) {
    const uint32_t* s = e.src_a;
    const uint32_t* o = e.operand_a;
    const auto op = static_cast<PipeEnvOp>(e.op_a);
    if (op == PipeEnvOp::kReplace && o[0] == kAlpha) return is_prev(s[0]) ? Alpha::kPrev : is_tex(s[0]) ? Alpha::kTex : Alpha::kOther;
    if (op == PipeEnvOp::kModulate && o[0] == kAlpha && o[1] == kAlpha && ((is_tex(s[0]) && is_prev(s[1])) || (is_prev(s[0]) && is_tex(s[1]))))
        return Alpha::kModulate;
    return Alpha::kOther;
}

// The board's environments of RGBA texels (0x111 bits 2:1 [T]): MODULATE Cf Ct / Af At, which takes REPLACE with
// white vertex colours (Mesa impact_render.c [T]); DECAL Cf (1 - At) + Ct At / Af; BLEND Cf (1 - Ct) + Cc Ct / Af At
// (GL 1.1 table 3.11 [I]). A half that keeps the fragment's value needs the texel's 1 there: libGL stores RGB and
// luminance texels with alpha 1 and alpha texels with white colour, the only ones it pairs with such a half.
// false: the texel is not seen.
bool env_map(FbDev* self, const abi::PipeTexEnv& e, uint32_t& env, uint32_t& white) {
    const Rgb c = rgb_half(e);
    const Alpha a = alpha_half(e);
    env = kEnvModulate, white = 0;
    bool exact = !e.shift_rgb && !e.shift_a;
    if (c == Rgb::kPrev && a == Alpha::kPrev && exact) return false;
    if (c == Rgb::kDecal) {
        env = kEnvDecal, exact &= a == Alpha::kPrev;
    } else if (c == Rgb::kBlend) {
        env = kEnvBlend, exact &= a != Alpha::kOther;
        if (a == Alpha::kTex) white = 0xff;
    } else if (c != Rgb::kOther && a != Alpha::kOther) {
        white = (c == Rgb::kTex ? 0xffffff00u : 0u) | (a == Alpha::kTex ? 0xffu : 0u);
    } else {
        exact = false;
    }
    if (!exact) fixed::note(self, "texture environment");
    return true;
}

// 12-bit colour fractions, truncated: libGLcore trunc(c * 4096) (irixemu texfmt env colour 0.9 -> 3686 [T]), 1.0 held
// at the maximum [I]
uint32_t color12(float c) {
    const float v = c > 0.0f ? (c < 1.0f ? c : 1.0f) : 0.0f;
    const auto u = static_cast<uint32_t>(v * 4096.0f);
    return u < 4095 ? u : 4095;
}

uint32_t wrap_bits(FbDev* self, PipeWrap w, uint32_t axis, bool linear) {
    switch (w) {
    case PipeWrap::kRepeat: return 0;
    case PipeWrap::kClamp: return axis | kR180Clamp;
    case PipeWrap::kClampToBorder: return axis;
    case PipeWrap::kClampToEdge:
        // the vendor sends REPEAT's word for CLAMP_TO_EDGE_SGIS [T]; GL_CLAMP's is the same for nearest texels
        if (linear) fixed::note(self, "texture clamp to the edge (GL_CLAMP)");
        return axis | kR180Clamp;
    case PipeWrap::kMirroredRepeat: fixed::note(self, "mirrored texture wrap"); return 0;
    default: fixed::note(self, "mirrored texture wrap"); return axis | kR180Clamp;
    }
}

} // namespace

void tex_init(ImpactDev* d) {
    Ge& g = *ge_of(d);
    g.tex.clear(), g.tram_units = 0, g.tex_on = false;
    // __glMgrMakeTiles of the .u's pixel split (3D command reference §9.2, Mesa impact_hq_tiles [S, T values])
    const uint32_t split = g.sym.size() > kPpSplit ? g.sym[kPpSplit] : ~0u, t = split < 0x7ce ? (0x7ce - split) / 3 : 0;
    if (t < 9) return;
    g.pp_word = 4 * (t - !(t & 1)), g.i2f_rgba = 0x80c8 >> 1;
    // 1 MiB per RSS (C = 0, GIO boards without the GE here) stores RGBA texels 4-bit: only C = 2 is taken
    if (d->tram_mb >= 2) {
        const uint32_t units = (d->tram_mb << 20) / kTramUnitBytes;
        g.tram_units = units < kTramMaxUnits ? units : kTramMaxUnits;
    }
}

bool tex_ready(const ImpactDev* d) {
    const Ge* g = d->ge;
    return g && g->up && g->tram_units && !d->hung;
}

// 2D and 1D textures of RGBA8, power-of-two sides up to 512 whose levels fit TRAM and the staging pool
uint64_t tex_size(ImpactDev* d, const pipe::Texture& t) {
    if (!tex_ready(d) || !tex_fmt(t.fmt) || t.samples > 1 || t.depth != 1 || t.driver_zs) return 0;
    if (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) return 0;
    const uint32_t h = tex_h(t), max = 1u << kTexMaxLog2;
    if (!t.width || !fixed::pow2(t.width) || !fixed::pow2(h) || t.width > max || h > max || !t.levels) return 0;
    const uint32_t top = fixed::log2_floor(t.width > h ? t.width : h) + 1;
    if (t.levels > top || uint64_t{t.width} * h * 4 > d->pool.bytes) return 0;
    TexRes r;
    r.w = t.width, r.h = h, r.levels = t.levels;
    if (layout(r, 0) > ge_of(d)->tram_units) return 0;
    return level_off(t, t.levels);
}

// Texels to the BO as R, G, B, A bytes; the texture loads into TRAM again at its next draw
bool tex_write(ImpactDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    if (!tex_size(d, t) || level >= t.levels) return false;
    const uint32_t lw = lsize(t.width, level), lh = lsize(tex_h(t), level);
    if (x + w > lw || y + h > lh || host_room(d, t.mem.vram) < level_off(t, t.levels)) return false;
    const bool bgra = t.fmt == PipeFmt::kB8G8R8A8Unorm;
    const auto* src = static_cast<const uint8_t*>(data);
    for (uint32_t r = 0; r < h; ++r) {
        uint8_t* o = host(d, t.mem.vram + level_off(t, level) + (uint64_t{y + r} * lw + x) * 4);
        const uint8_t* p = src + size_t{r} * w * 4;
        for (uint32_t i = 0; i < w; ++i, o += 4, p += 4) o[0] = p[bgra ? 2 : 0], o[1] = p[1], o[2] = p[bgra ? 0 : 2], o[3] = p[3];
    }
    for (TexRes& e : ge_of(d)->tex)
        if (e.vram == t.mem.vram) e.loaded = false;
    return true;
}

bool tex_read(ImpactDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    if (!tex_size(d, t) || level >= t.levels) return false;
    const uint32_t lw = lsize(t.width, level), lh = lsize(tex_h(t), level);
    if (x + w > lw || y + h > lh || host_room(d, t.mem.vram) < level_off(t, t.levels)) return false;
    const bool bgra = t.fmt == PipeFmt::kB8G8R8A8Unorm;
    auto* dst = static_cast<uint8_t*>(data);
    for (uint32_t r = 0; r < h; ++r) {
        const uint8_t* p = host(d, t.mem.vram + level_off(t, level) + (uint64_t{y + r} * lw + x) * 4);
        uint8_t* o = dst + size_t{r} * w * 4;
        for (uint32_t i = 0; i < w; ++i, o += 4, p += 4) o[0] = p[bgra ? 2 : 0], o[1] = p[1], o[2] = p[bgra ? 0 : 2], o[3] = p[3];
    }
    return true;
}

void tex_forget(ImpactDev* d, uint64_t off, uint64_t bytes) {
    Ge* g = d->ge;
    if (!g) return;
    for (size_t i = 0; i < g->tex.size();)
        if (g->tex[i].vram >= off && g->tex[i].vram < off + bytes) g->tex[i] = g->tex.back(), g->tex.pop();
        else ++i;
}

bool tex_prepare(ImpactDev* d, const pipe::State& st, TexDraw& td) {
    FbDev* self = &d->base;
    td = TexDraw{};
    const uint32_t units = st.ff ? tnl::tex_units(st) : 0;
    if (units & ~1u) fixed::note(self, "texture units");
    if (!(units & 1u)) return true;
    const pipe::TexBinding& tb = st.tex[1][0];
    const pipe::Texture& t = tb.tex;
    const pipe::Sampler& sm = tb.samp;
    uint32_t env, white;
    if (!env_map(self, st.ff->unit[0].env, env, white)) return true;
    if (!t.driver_layout || !tex_size(d, t)) return pipe_decline(*self, "impact: texture", static_cast<uint32_t>(t.fmt));
    Ge& g = *ge_of(d);
    const uint32_t base = t.base_level < t.levels ? t.base_level : t.levels - 1;
    const uint32_t top = t.max_level < t.levels ? t.max_level : t.levels - 1;
    const uint32_t avail = top >= base ? top - base + 1 : 1;
    const bool mipf = sm.mip != PipeMipFilter::kNone;
    // mipmap filters place the chain (0x1a1 0xe00), the others the base level alone (Mesa tex_levels [T])
    TexRes want;
    want.vram = t.mem.vram, want.serial = t.serial, want.base = base, want.levels = mipf ? avail : 1, want.mip = mipf;
    want.w = lsize(t.width, base), want.h = lsize(tex_h(t), base);
    TexRes* r = nullptr;
    for (size_t i = 0; i < g.tex.size(); ++i) {
        TexRes& e = g.tex[i];
        if (e.vram != want.vram) continue;
        if (e.serial == want.serial && e.base == want.base && e.levels == want.levels && e.mip == want.mip && e.w == want.w && e.h == want.h) {
            r = &e;
            break;
        }
        g.tex[i] = g.tex.back(), g.tex.pop();
        break;
    }
    if (!r) {
        if (!place(g, want) || !g.tex.push(want)) return pipe_decline(*self, "impact: no texture memory");
        r = &g.tex.back();
    }
    r->last_use = ++g.tex_clock;
    if (!r->loaded && !load(d, *r, t, env)) return false;

    // level of detail (Mesa tex_lod_range, irixemu lodsweep [T]): levels first .. last of the chain, 0x183 = minimum
    // level of detail in 64ths << 16 | last (at least 1), no fraction of the largest one
    const PipeFilter minf = tnl::min_filter(sm);
    uint32_t r180 = kR180Always | kR180Size;
    float lo = 0.0f;
    td.first = td.last = 0;
    td.r183 = 1;
    if (mipf) {
        const float n1 = static_cast<float>(r->levels - 1), hi = sm.max_lod;
        lo = sm.min_lod > 0.0f ? (sm.min_lod < n1 ? sm.min_lod : n1) : 0.0f;
        td.first = static_cast<uint32_t>(lo);
        if (hi < lo || hi >= n1) {
            td.last = r->levels - 1;
        } else {
            td.last = static_cast<uint32_t>(hi);
            if (static_cast<float>(td.last) != hi) fixed::note(self, "fraction of the largest texture level of detail"), ++td.last;
        }
        td.r183 = static_cast<uint32_t>(lo * 64.0f) << 16 | (td.last > 1 ? td.last : 1);
        if (td.last) r180 |= kR180Mip | (sm.mip == PipeMipFilter::kLinear ? kR180MipLinear : 0);
    }
    // a level of detail that never falls below 0 minifies everywhere, one that never exceeds it magnifies everywhere
    const PipeFilter magf = lo > 0.0f || (!mipf && sm.min_lod > 0.0f) ? sm.min : sm.mag;
    if (minf == PipeFilter::kLinear) r180 |= kR180MinLinear;
    if (magf == PipeFilter::kLinear) r180 |= kR180MagLinear;
    if (sm.lod_bias != 0.0f) fixed::note(self, "texture level of detail bias");
    const bool linear = minf == PipeFilter::kLinear || magf == PipeFilter::kLinear;
    const PipeWrap ws = sm.wrap[0], wt = t.target == PipeTexTarget::k1D ? PipeWrap::kRepeat : sm.wrap[1]; // one row: t is not seen
    const uint32_t wb = wrap_bits(self, ws, kR180WrapS, linear) | wrap_bits(self, wt, kR180WrapT, linear);
    // one clamp bit for both axes: GL_CLAMP and clamp to the border do not mix [T: 0x5800 / 0x1800]
    if ((wb & kR180Clamp) && (ws == PipeWrap::kClampToBorder || wt == PipeWrap::kClampToBorder))
        fixed::note(self, "GL_CLAMP and clamp to the border in one texture");
    r180 |= wb;

    const uint32_t lw = fixed::log2_floor(r->w), lh = fixed::log2_floor(r->h);
    td.on = true, td.res = r, td.mip = mipf, td.white = white, td.blend_env = env == kEnvBlend;
    td.r111 = kR111 | env | 1, td.r180 = r180;
    td.r181 = lh << 12 | lw << 8 | lh << 4 | lw, td.r18c = r->w << 13 | r->h; // width from bit 13 [T: t-size-*]
    td.border[0] = color12(sm.border[1]) << 12 | color12(sm.border[0]), td.border[1] = color12(sm.border[3]) << 12 | color12(sm.border[2]);
    const float* cc = st.ff->unit[0].env.constant;
    td.env_color[0] = color12(cc[1]) << 12 | color12(cc[0]), td.env_color[1] = color12(cc[2]);
    return true;
}

// The draw setup at glBegin (mgrTM_DrawSetup, t-base-16, t-mip-64-lml [T]); with texturing off __glMgrSaveTexmode's words
void tex_state(ImpactDev* d, GeStream& s, const TexDraw& td) {
    Ge& g = *ge_of(d);
    if (!td.on) {
        if (!g.tex_on) return;
        const uint32_t off[4] = {1, 0, 0, 0};
        s.opv(ge_cmd(kOpTexmodeSave, 16), off, 4).op(ge_cmd(kOpTexDraw5f, 4), 0).op(ge_cmd(kOpTexDisable, 0));
        g.tex_on = false;
        return;
    }
    if (td.blend_env) {
        const uint32_t ec[2][3] = {{0x142, td.env_color[0], sym(g, kTag142)}, {0x143, td.env_color[1], sym(g, kTag143)}};
        reglist(s, ec, 2);
    }
    reg1(s, 0x180, td.r180, sym(g, kTag180));
    s.op(ge_cmd(kOpTexEnable, 0));
    reg1(s, kRssTexMode1, td.r111, sym(g, kTag111));
    s.op(ge_cmd(kOpTexDraw5f, 4), 0);
    const uint32_t r184[3][3] = {{0x184, td.border[0], sym(g, kTag184)}, {0x185, td.border[1], sym(g, kTag185)}, {0x190, td.first, sym(g, kTag190)}};
    reglist(s, r184, 3);
    const TexRes& r = *td.res;
    for (uint32_t l = td.first; l <= td.last; ++l) {
        const uint32_t w[4] = {sym(g, kSlotSel), sym(g, kSlotLevel), 0x191, r.level[l].slot};
        s.opv(ge_cmd(kOpTexSlot, 16), w, 4);
    }
    // with every mipmap filter, also of one level (lsw-maxlod-0 [T])
    if (td.mip) {
        reg1(s, 0x190, td.first, sym(g, kTag190));
        for (uint32_t l = td.first; l <= td.last; ++l) {
            const uint32_t w[4] = {sym(g, kSlotSel), sym(g, kSlotMip), 0x193, r.level[l].w4};
            s.opv(ge_cmd(kOpTexSlot, 16), w, 4);
        }
    }
    const uint32_t dims[3][3] = {{0x181, td.r181, sym(g, kTag181)}, {0x183, td.r183, sym(g, kTag183)}, {0x18c, td.r18c, sym(g, kTag18c)}};
    reglist(s, dims, 3);
    g.tex_on = true;
}

} // namespace fb::impact
