// NVIDIA GF100 programmable pipeline: gpu::pipe draws, clears, block-linear textures and transfers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "pipe_int.h"
#include "sm20.h"
#include "cg/sm20_cg.h"

#include "core/mem.h"
#include "core/vec.h"
#include "../nv-common/g80_state.h"

// Method encodings follow Mesa src/gallium/drivers/nouveau/nvc0 (nvc0_state_validate.c, nvc0_state.c,
// nvc0_vbo.c, nvc0_tex.c, nvc0_miptree.c, nvc0_transfer.c) as summarized in docs/nv-fermi-3d.md.
namespace fb::nvf {

using abi::PipeFmt;

namespace {

constexpr uint32_t kHwStage[P::kGfxStages] = {0, 4}; // VP, FP bind groups
constexpr uint32_t kTexPipe = kTexEntries - kTexAccel;
constexpr uint32_t kStagingShift = 18, kStagingSegs = 8; // 8 x 256 KiB: one maximum texture row per segment

// SAMPLECNT_ENABLE: draws count samples only with count_samples (FbDev::pipe_query_*); clears and the 2D fill never
void samplecnt(Pb& pb, PipeCtx& c, bool on) {
    if (c.samplecnt == on) return;
    pb.imm(k3d, 0x1514, on ? 1u : 0u);
    c.samplecnt = on;
}
bool prims_report(Device& d, PipeCtx& c, const P::State& st, QSlot (&pq)[kCounters][2], uint32_t e);
bool slot_alloc(Device& d, PipeCtx& c, QSlot& s);
bool report_done(Device& d, const QSlot& s, uint32_t& count);

using nv::ev;
using nv::no;
using nv::g80::make_tsc;
using nv::g80::tex_fmt;
using nv::g80::TexFmt;
using nv::gf100::bl_base;
using nv::gf100::buf_fmt;
using nv::gf100::kConstAttr;
using nv::gf100::make_tic;
using nv::gf100::vtx_fmt;

} // namespace

// Pipe-owned TIC/TSC pair for (stage, unit); rewritten only when its contents change. May wait.
bool tex_entry(Device& d, uint32_t stage, uint32_t unit, const P::TexBinding& tb, uint32_t& idx, bool& written) {
    PipeCtx& c = ctx(d);
    Accel& a = *d.accel;
    uint32_t w[16];
    const P::Texture& t = tb.tex;
    if (t.target == abi::PipeTexTarget::kBuffer && !nv::gf100::buf_tex_ok(d, t)) return no(d, "buffer texture size, format or alignment");
    make_tic(d, tb.tex, w);
    if (tb.samp.unnormalized) w[2] &= ~0x80000000u; // NORMALIZED_COORDS
    make_tsc(tb.samp, tb.tex, w + 8);
    PipeCtx::TexCache& tc = c.tex[stage][unit];
    const uint16_t owner = static_cast<uint16_t>(stage * P::kMaxUnits + unit + 1);
    idx = nv::tex_cache_update(d, a.txc.vram, kTexAccel, kTexPipe, tc, c.tex_seq, c.tex_owner, c.tex_next, owner, w,
                               written, [&](uint32_t seq) { wait_seq(d, seq); });
    c.tex_seq[tc.idx] = next_seq(d);
    return true;
}

bool cube_vote(const P::TexBinding& tb, int& seamless) {
    using T = abi::PipeTexTarget;
    if ((tb.tex.target != T::kCube && tb.tex.target != T::kCubeArray) || P::fmt_is_integer(tb.tex.fmt)) return true;
    if (tb.samp.min != abi::PipeFilter::kLinear && tb.samp.mag != abi::PipeFilter::kLinear) return true; // no edge crossing
    const int v = tb.samp.cube_faces ? 0 : 1;
    if (seamless >= 0 && seamless != v) return false;
    seamless = v;
    return true;
}

bool seam_plan(Device& d, const P::TexBinding* const* tex, const Program** progs, const gpu::shader::Module* const* irs,
               uint32_t n, int& misc) {
    misc = -1;
    bool seam[kCbStages] = {}, mixed = false, arr = false;
    for (uint32_t s = 0; s < n; ++s)
        for (uint32_t u = 0; u < kHwUnits; ++u) {
            if (!(progs[s]->tex_mask >> u & 1)) continue;
            const P::TexBinding& tb = tex[s][progs[s]->unit_src[u]];
            int one = -1;
            if (!tb.bound() || (cube_vote(tb, one), one < 0)) continue;
            seam[s] |= one == 1, arr |= one == 1 && tb.tex.target == abi::PipeTexTarget::kCubeArray;
            mixed |= !cube_vote(tb, misc);
        }
    if (!mixed) return true;
    // the TSC has no seamless bit before GK104: faces apart in hardware, the seamless ones in the shader
    if (arr) return no(d, "seamless cube map array filtering mixed with per-face filtering");
    misc = 0;
    for (uint32_t s = 0; s < n; ++s) {
        if (!seam[s]) continue;
        if (!irs[s]) return no(d, "shader IR for seamless cube maps");
        if (!(progs[s] = program_seam(d, *const_cast<Program*>(progs[s]), *irs[s]))) return false;
    }
    return true;
}

const P::TexBinding& unit_binding(const P::TexBinding* tex, const Program& p, uint32_t u, P::TexBinding& tmp) {
    if (!(p.seam_mask >> u & 1)) return tex[p.unit_src[u]];
    const P::TexBinding& src = tex[p.seam_src[u]];
    tmp.tex = P::seam_texture(src.tex, p.seam_shadow >> u & 1), tmp.samp = P::seam_sampler(src.samp);
    return tmp;
}

void seam_params(Device& d, uint32_t s, const Program& p, const P::TexBinding* tex, uint64_t& va, uint32_t& size) {
    constexpr uint32_t kWords = gpu::shader::kLodqVec4sPerUnit * 4;
    static_assert(kSeamCbBytes == 32 * kWords * 4);
    uint32_t w[kSeamCbBytes / 4] = {};
    const uint32_t units = p.lodq_units < 32 ? p.lodq_units : 32;
    for (uint32_t u = 0; u < units; ++u)
        if (tex[u].bound()) P::lodq_params(tex[u], reinterpret_cast<float*>(w + u * kWords), true);
    va = ctx(d).seam_cb.va() + uint64_t{s} * kSeamCbBytes, size = kSeamCbBytes;
    cb_data(d, s == kStageCs ? kCp : k3d, va, size, 0, w, units * kWords);
}

namespace {

using nv::gf100::aux_words;
using nv::gf100::emit_ds;
using nv::gf100::emit_fb;
using nv::gf100::emit_ms;
using nv::gf100::emit_raster;
using nv::gf100::emit_viewport;
using nv::gf100::Fb;
using nv::gf100::int_target;

} // namespace

namespace {

void cb_bind(Pb& pb, PipeCtx& c, uint32_t s, uint32_t slot, uint64_t va, uint32_t size) {
    PipeCtx::Slot& sl = c.slot[s][slot];
    if (c.valid && sl.va == va && sl.size == size) return;
    pb.sq(k3d, 0x2380, size, hi(va), lo(va));
    pb.imm(k3d, 0x2410 + kHwStage[s] * 0x20, slot << 4 | 1);
    sl = {va, size};
}

} // namespace

// Stage s uploads its user constants on its own subchannel: compute into its ucb range on the COMPUTE object
bool cb_source(Device& d, uint32_t s, uint32_t b, const P::CBuf& cb, uint64_t& va, uint32_t& size) {
    PipeCtx& c = ctx(d);
    if (cb.mem.size) return nv::gf100::cb_bo(d, cb, kCbMax, va, size);
    va = c.ucb.va() + (uint64_t{s} * P::kMaxCbufs + b) * kCbMax;
    gpu::Vec<uint32_t>& sh = c.cb_shadow[s][b];
    return nv::gf100::cb_shadow_update(d, cb, kCbMax, sh, s != kStageCs && !c.valid, size, [&](uint32_t first, uint32_t n) {
        cb_data(d, s == kStageCs ? kCp : k3d, va, size, first * 4, sh.data() + first, n);
    });
}

namespace {

// c[0] of each stage: the driver words, then the storage buffer table and image info of its program
bool emit_cbufs(Device& d, const P::State& st, const Fb& fb, const Program* const* progs, const ImgSlot (*img)[kSm20MaxImages],
                const uint32_t* nimg) {
    PipeCtx& c = ctx(d);
    for (uint32_t s = 0; s < P::kGfxStages; ++s) {
        const Program* p = progs[s];
        if (!p) continue;
        uint32_t aux[kAuxBytes / 4] = {};
        aux_words(st, fb, aux);
        uint32_t n = 8;
        if (p->sbuf_mask || nimg[s]) {
            if (!storage_aux(d, *p, st.gfx_sbuf[s], P::kMaxGfxStorageBufs, img[s], nimg[s], aux)) return false;
            n = storage_aux_words(nimg[s]);
        }
        const uint64_t aux_va = c.aux.va() + s * kAuxBytes;
        if (!c.valid || n > c.aux_shadow_n[s] || __builtin_memcmp(aux, c.aux_shadow[s], n * 4) != 0) {
            cb_data(d, k3d, aux_va, kAuxBytes, 0, aux, n);
            __builtin_memcpy(c.aux_shadow[s], aux, n * 4);
            c.aux_shadow_n[s] = n;
        }
        {
            Pb pb(d, 8);
            if (!pb.ok()) return no(d, "push buffer");
            cb_bind(pb, c, s, 0, aux_va, kAuxBytes);
        }
        for (uint32_t b = 0; b < P::kMaxCbufs; ++b) {
            if (!(p->cbuf_mask & (1u << b))) continue;
            if (b >= kCbUser) return no(d, "constant buffer slot", b + 1);
            uint64_t va;
            uint32_t size;
            if (b + 1 == p->lodq_cb) seam_params(d, s, *p, st.tex[s], va, size);
            else if (!cb_source(d, s, b, st.cb[s][b], va, size)) return false;
            Pb pb(d, 8);
            if (!pb.ok()) return no(d, "push buffer");
            cb_bind(pb, c, s, b + 1, va, size);
        }
    }
    return true;
}

// Ranges a draw renders into; sampling them later needs a texture cache barrier.
void note_written(PipeCtx& c, const P::State& st) {
    c.cp_tex_dirty = true;
    for (uint32_t i = 0; i < st.ncolor; ++i)
        if (st.color[i].valid() && !c.rt_written.push(st.color[i].mem)) c.rt_written.clear();
    if (st.zs.valid() && !c.rt_written.push(st.zs.mem)) c.rt_written.clear();
}

} // namespace

void serialize_if_busy(Device& d) {
    PipeCtx& c = ctx(d);
    if (!c.gr_busy) return;
    Pb pb(d, 2);
    if (!pb.ok()) return;
    pb.imm(k3d, 0x0110, 0);
    c.gr_busy = false;
}

namespace {

bool same(const void* a, const void* b, size_t n) { return __builtin_memcmp(a, b, n) == 0; }

// ---- stream output ----

using nv::gf100::kQueryGetSoOffset;
using nv::gf100::kSoComps;
using nv::gf100::kSoWords;
using nv::gf100::SoSetup;

// Buffers of a draw that records: every draw starts at its ranges, one that appends where the last draw into the
// range ended (its position report, read back once it landed)
bool so_prepare(Device& d, PipeCtx& c, const P::State& st, const Program& vs, const P::Draw& dr, SoSetup& s) {
    const P::StreamOut& so = st.so;
    s.n = so.nbuf;
    if (!s.n) return true;
    if (dr.prim >= abi::PipePrim::kQuads) return no(d, "stream output primitive", ev(dr.prim));
    for (uint32_t b = 0; b < s.n; ++b) {
        SoSetup::Buf& sb = s.buf[b];
        if (!nv::gf100::so_buffer(d, so, vs.out_words, b, sb)) return false;
        if (!so.append) continue;
        PipeCtx::SoPos* at = nullptr;
        for (PipeCtx::SoPos& p : c.so_pos)
            if (p.va == sb.va) at = &p;
        if (!at) return no(d, "stream output appended to nothing");
        uint32_t off = 0;
        if (!report_done(d, at->q, off) && (!fence_wait(d, fence_emit(d)) || !report_done(d, at->q, off)))
            return no(d, "stream output position");
        sb.offset = off < sb.size ? off : sb.size;
    }
    return true;
}

// After the draw: recording off and the write positions reported for draws that append
bool so_finish(Device& d, PipeCtx& c, const SoSetup& s) {
    for (uint32_t b = 0; b < s.n; ++b) {
        const SoSetup::Buf& sb = s.buf[b];
        for (size_t k = c.so_pos.size(); k-- > 0;) // ranges recorded over lose their positions
            if (c.so_pos[k].va < sb.va + sb.size && sb.va < c.so_pos[k].va + c.so_pos[k].size) {
                if (!c.qorphans.push(c.so_pos[k].q)) return no(d, "out of memory");
                c.so_pos[k] = c.so_pos.back(), c.so_pos.pop();
            }
        PipeCtx::SoPos p{sb.va, sb.size, {}};
        if (!c.so_pos.reserve(c.so_pos.size() + 1) || !slot_alloc(d, c, p.q)) return no(d, "stream output position");
        (void)c.so_pos.push(p);
    }
    Pb pb(d, 2 + 5 * abi::kPipeMaxStreamBuffers);
    if (!pb.ok()) return no(d, "push buffer");
    pb.imm(k3d, 0x0744, 0);
    for (uint32_t b = 0; b < s.n; ++b)
        for (const PipeCtx::SoPos& p : c.so_pos)
            if (p.va == s.buf[b].va) pb.sq(k3d, 0x1b00, hi(kVmBase + p.q.vram), lo(kVmBase + p.q.vram), p.q.seq, kQueryGetSoOffset | b << 5);
    return true;
}

// ---- hooks ----

bool pipe_draw(FbDev* self, P::State& st, const P::Draw& dr) {
    Device& d = dev(self);
    Accel& a = *d.accel;
    PipeCtx& c = ctx(d);
    if (!st.fs && !c.null_fs) {
        gpu::shader::Module m;
        m.stage = gpu::shader::Stage::kFragment;
        m.emit(gpu::shader::Op::kRet);
        if (m.failed() || !(c.null_fs = program_create(d, m))) return no(d, "null fragment program");
    }
    const Program* progs[P::kGfxStages] = {st.vs ? prog(st.vs) : nullptr, st.fs ? prog(st.fs) : c.null_fs};
    if (!progs[0] || !progs[1] || progs[0]->stage != 0 || progs[1]->stage != 1) return no(d, "program pair");
    // images: the variants for the bound formats with their slots (fragment: the 3D IMAGE slots)
    const gpu::shader::Module* irs[P::kGfxStages] = {st.vs_ir, st.fs ? st.fs_ir : nullptr};
    ImgSlot img[P::kGfxStages][kSm20MaxImages];
    uint32_t nimg[P::kGfxStages]{};
    for (uint32_t s = 0; s < P::kGfxStages; ++s) {
        if (!progs[s]->img_shell) continue;
        if (!irs[s]) return no(d, "shader IR for images");
        if (!(progs[s] = image_program(d, progs[s], *irs[s], st.gfx_img[s], P::kMaxGfxImages, img[s], nimg[s]))) return false;
    }
    if (!dr.count) return no(d, "empty draw");
    if (dr.indexed && (!st.ib.index_bytes || st.ib.index_bytes > 4 || st.ib.index_bytes == 3))
        return no(d, "index size", st.ib.index_bytes);
    if (!a.pipe_state) c.valid = false;

    // Texture entries and barriers first: allocation may wait on fences.
    uint32_t tic[P::kGfxStages][kHwUnits]{};
    uint32_t tex_mask[P::kGfxStages]{};
    bool tex_written = false, tex_barrier = c.tex_dirty;
    int seamless = -1;
    {
        const P::TexBinding* texs[P::kGfxStages] = {st.tex[0], st.tex[1]};
        if (!seam_plan(d, texs, progs, irs, P::kGfxStages, seamless)) return false;
    }
    for (uint32_t s = 0; s < P::kGfxStages; ++s)
        for (uint32_t u = 0; u < P::kMaxUnits; ++u) {
            if (!(progs[s]->tex_mask & (1u << u))) continue;
            if (u >= kHwUnits) return no(d, "texture unit", u);
            P::TexBinding tmp;
            const P::TexBinding& tb = unit_binding(st.tex[s], *progs[s], u, tmp);
            if (!tb.bound()) return no(d, "unbound texture unit", u);
            if (!tex_entry(d, s, u, tb, tic[s][u], tex_written)) return false;
            tex_mask[s] |= 1u << u;
            for (const P::Mem& m : c.rt_written)
                if (overlaps(m, tb.tex.mem)) tex_barrier = true;
        }

    // storage buffers and images rendered into earlier are read after the rendering is done
    for (uint32_t s = 0; s < P::kGfxStages && !tex_barrier; ++s) {
        for (uint32_t b = 0; b < P::kMaxGfxStorageBufs; ++b)
            if (progs[s]->sbuf_mask >> b & 1)
                for (const P::Mem& m : c.rt_written) tex_barrier |= overlaps(m, st.gfx_sbuf[s][b]);
        for (uint32_t u = 0; u < P::kMaxGfxImages; ++u)
            if ((progs[s]->img_units >> u & 1) && st.gfx_img[s][u].bound())
                for (const P::Mem& m : c.rt_written) tex_barrier |= overlaps(m, st.gfx_img[s][u].tex.mem);
    }

    SoSetup so; // may wait for the position of a draw it appends to
    if (!so_prepare(d, c, st, *progs[0], dr, so)) return false;

    Fb fb;
    {
        Pb pb(d, 160 + kPipeLeaveWords);
        if (!pb.ok()) return no(d, "push buffer");
        if (tex_barrier) { // SERIALIZE first: the cache invalidations below then see the finished writes
            pb.imm(k3d, 0x0110, 0);
            pb.imm(k3d, 0x1338, 0);
            c.rt_written.clear();
            c.tex_dirty = false;
        }
        if (a.code_dirty || c.mem_dirty) pb.sq(k3d, 0x021c, 0x1011);
        a.code_dirty = false;
        if (!emit_fb(d, pb, st, fb)) return false;
    }
    a.pipe_state = true;
    {
        Pb pb(d, 200);
        if (!pb.ok()) return no(d, "push buffer");
        const P::State& l = c.last;
        if (!c.valid || !same(&l.vp, &st.vp, sizeof(st.vp)) || l.scissor_en != st.scissor_en ||
            !same(&l.scissor, &st.scissor, sizeof(st.scissor)) || (l.rs.flags ^ st.rs.flags) & abi::kPipeRsClipHalfZ)
            emit_viewport(pb, st);
        if (!c.valid || !same(&l.rs, &st.rs, sizeof(st.rs))) emit_raster(pb, st.rs);
        emit_ms(pb, st, fb.samples);
        if (!c.valid || l.rs.clip_mask != st.rs.clip_mask || c.last_prog[0] != progs[0])
            pb.sq(k3d, 0x1510, st.rs.clip_mask & progs[0]->clip_mask);
        bool ints_same = true; // integer targets turn blending off
        for (uint32_t i = 0; i < P::kMaxTargets; ++i) ints_same &= int_target(l.color[i]) == int_target(st.color[i]);
        if (!c.valid || l.ncolor != st.ncolor || !same(l.blend, st.blend, sizeof(st.blend)) || !ints_same ||
            !same(l.blend_color, st.blend_color, sizeof(st.blend_color)) || (st.blend[0].dual_source() && l.fs != st.fs))
            nv::gf100::emit_blend(pb, st, st.fs && prog(st.fs)->dual_source);
        if (!c.valid || !same(&l.ds, &st.ds, sizeof(st.ds)) || l.zs.fmt != st.zs.fmt || l.zs.valid() != st.zs.valid())
            emit_ds(pb, st);
        if (!c.valid || c.last_prog[0] != progs[0] || c.last_prog[1] != progs[1]) {
            const Program &vp = *progs[0], &fp = *progs[1];
            pb.sq(k3d, 0x2040, 0x11, static_cast<uint32_t>(vp.off));
            pb.sq(k3d, 0x204c, vp.gprs);
            pb.sq(k3d, 0x2140, 0x51, static_cast<uint32_t>(fp.off));
            pb.sq(k3d, 0x214c, fp.gprs);
            pb.sq(k3d, 0x0360, 0x20164010, 0x20);
            pb.sq(k3d, 0x196c, fp.writes_depth ? 0x11 : 0);
            pb.sq(k3d, 0x0210, fp.early_z ? 1 : 0);
        }
    }
    if (!emit_cbufs(d, st, fb, progs, img, nimg)) return false;
    if (nimg[1]) { // fragment images in the 3D IMAGE slots, the others unbound (Mesa nvc0_validate_suf)
        uint32_t w[kSm20MaxImages][6];
        for (uint32_t k = 0; k < kSm20MaxImages; ++k)
            for (uint32_t i = 0; i < 6; ++i) w[k][i] = k < nimg[1] ? img[1][k].words[i] : i == 4 ? 0x14000u : 0u;
        if (!c.valid || !c.img3d_set || !same(w, c.img3d, sizeof(w))) {
            Pb pb(d, 7 * kSm20MaxImages);
            if (!pb.ok()) return no(d, "push buffer");
            for (uint32_t k = 0; k < kSm20MaxImages; ++k) pb.sq(k3d, kImageSlots + 0x20 * k, w[k][0], w[k][1], w[k][2], w[k][3], w[k][4], w[k][5]);
            __builtin_memcpy(c.img3d, w, sizeof(w));
            c.img3d_set = true;
        }
    }
    {
        Pb pb(d, 9 + 2 * (2 + 2 * kHwUnits));
        if (!pb.ok()) return no(d, "push buffer");
        if (tex_written) {
            pb.imm(k3d, 0x1334, 0);
            pb.imm(k3d, 0x1330, 0);
        }
        if (seamless >= 0 && (!c.valid || seamless != c.tex_misc)) {
            pb.imm(k3d, 0x1664, seamless ? 4 : 0); // TEX_MISC.SEAMLESS_CUBE_MAP (envytools gf100_3d.xml)
            c.tex_misc = static_cast<int8_t>(seamless);
        }
        for (uint32_t s = 0; s < P::kGfxStages; ++s) {
            if (!tex_mask[s]) continue;
            const uint32_t hs = kHwStage[s];
            uint32_t n = 0;
            for (uint32_t u = 0; u < kHwUnits; ++u) n += (tex_mask[s] >> u) & 1;
            pb.ni(k3d, 0x2400 + hs * 0x20, n);
            for (uint32_t u = 0; u < kHwUnits; ++u)
                if (tex_mask[s] & (1u << u)) pb.word(tic[s][u] << 12 | u << 4 | 1);
            pb.ni(k3d, 0x2404 + hs * 0x20, n);
            for (uint32_t u = 0; u < kHwUnits; ++u)
                if (tex_mask[s] & (1u << u)) pb.word(tic[s][u] << 9 | u << 1 | 1);
        }
    }
    {
        Pb pb(d, 16 * 6 + 20 + 32 * 9 + 24);
        if (!pb.ok()) return no(d, "push buffer");
        if (!nv::gf100::emit_vertex(d, pb, st, progs[0]->input_mask)) return false;
        if (c.mem_dirty) pb.imm(k3d, 0x142c, 0);
        const uint32_t bias = dr.indexed ? static_cast<uint32_t>(dr.base_vertex) : 0;
        if (!c.valid || bias != c.index_bias) {
            pb.sq(k3d, 0x1434, bias);
            pb.sq(k3d, 0x1118, bias);
            c.index_bias = bias;
        }
        pb.sq(k3d, 0x1438, dr.base_instance);
        const uint32_t restart = dr.indexed && st.ib.restart_fits() ? 1u : 0u; // a wider restart index never matches
        if (!c.valid || restart != c.restart || (restart && st.ib.restart_index != c.restart_index)) {
            pb.sq(k3d, 0x1644, restart, st.ib.restart_index);
            c.restart = restart, c.restart_index = st.ib.restart_index;
        }
        if (dr.indexed) {
            const uint64_t va = gpu_va(d, kVmBase, st.ib.mem), end = va + st.ib.mem.size - 1;
            pb.sq(k3d, 0x17c8, hi(va), lo(va), hi(end), lo(end), st.ib.index_bytes >> 1);
        }
    }
    c.mem_dirty = false;

    {
        Pb pb(d, 2 + (so.n ? kSoWords : 0));
        if (!pb.ok()) return no(d, "push buffer");
        samplecnt(pb, c, st.count_samples);
        if (so.n) nv::gf100::emit_so(pb, so);
    }
    QSlot pq[kCounters][2]{};
    if (!prims_report(d, c, st, pq, 0)) return false;
    const uint32_t prim = static_cast<uint32_t>(dr.prim);
    constexpr uint32_t kBatch = 4096;
    for (uint32_t done = 0; done < dr.instances;) {
        const uint32_t n = dr.instances - done < kBatch ? dr.instances - done : kBatch;
        Pb pb(d, n * 7 + 4);
        if (!pb.ok()) return false;
        for (uint32_t i = 0; i < n; ++i, ++done) {
            pb.imm(k3d, 0x1618, prim | (done ? 0x04000000u : 0u));
            pb.sq(k3d, dr.indexed ? 0x17dc : 0x0d74, dr.first, dr.count);
            pb.imm(k3d, 0x1614, 0);
        }
    }
    if (!prims_report(d, c, st, pq, 1)) return false;
    if (so.n && !so_finish(d, c, so)) return false;
    note_written(c, st);
    // shader stores and stream output reach later draws, dispatches and copies after a SERIALIZE and the cache barriers
    if (progs[0]->stores || progs[1]->stores || so.n) c.mem_dirty = c.tex_dirty = c.cp_tex_dirty = true;
    __builtin_memcpy(&c.last, &st, sizeof(st));
    c.last_prog[0] = progs[0], c.last_prog[1] = progs[1];
    c.valid = c.gr_busy = true;
    return true;
}

bool pipe_clear(FbDev* self, P::State& st, const P::Clear& cl) {
    Device& d = dev(self);
    Accel& a = *d.accel;
    PipeCtx& c = ctx(d);
    if (!a.pipe_state) c.valid = false;
    Pb pb(d, 142 + 17 * P::kMaxTargets + kPipeLeaveWords);
    if (!pb.ok()) return no(d, "push buffer");
    samplecnt(pb, c, false); // clears add no samples
    Fb fb;
    if (!emit_fb(d, pb, st, fb)) return false;
    a.pipe_state = true;
    c.valid = false; // RT/zeta changed outside the draw diff
    nv::gf100::emit_clear(pb, st, cl, fb);
    note_written(c, st);
    c.gr_busy = true;
    return true;
}

bool pipe_write(FbDev* self, uint64_t dst, const void* data, uint32_t bytes) {
    Device& d = dev(self);
    serialize_if_busy(d);
    m2mf_push(d, d.scanout_vram + dst, data, bytes);
    ctx(d).mem_dirty = ctx(d).tex_dirty = ctx(d).cp_tex_dirty = true;
    return true;
}

// Linear copy in 128 KiB lines (nvc0_m2mf_copy_linear).
bool pipe_copy(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes) {
    Device& d = dev(self);
    serialize_if_busy(d);
    uint64_t dva = kVmBase + d.scanout_vram + dst, sva = kVmBase + d.scanout_vram + src;
    while (bytes) {
        const uint32_t n = bytes < (1u << 17) ? static_cast<uint32_t>(bytes) : 1u << 17;
        Pb pb(d, 10);
        if (!pb.ok()) return false;
        pb.sq(kM2mf, 0x0238, hi(dva), lo(dva));
        pb.sq(kM2mf, 0x030c, hi(sva), lo(sva));
        pb.sq(kM2mf, 0x031c, n, 1);
        pb.sq(kM2mf, 0x0300, 0x100110);
        dva += n, sva += n, bytes -= n;
    }
    ctx(d).mem_dirty = ctx(d).tex_dirty = ctx(d).cp_tex_dirty = true;
    return true;
}

uint64_t pipe_tex_size(FbDev*, const P::Texture& t) { return nv::gf100::tex_size(t); }

// Rows staged linearly in the CPU pool, then M2MF into the block-linear level (nvc0_m2mf_transfer_rect).
bool pipe_tex_write(FbDev* self, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                    uint32_t w, uint32_t h, const void* data) {
    Device& d = dev(self);
    PipeCtx& c = ctx(d);
    Level lv;
    const Layout ly = tex_layout(t, level, &lv);
    if (level >= t.levels || ly.size > t.mem.size || !w || !h) return false;
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    const uint32_t bx = fi.compressed ? x / 4 : x, by = fi.compressed ? y / 4 : y;
    const uint32_t nbx = fi.compressed ? (w + 3) / 4 : w, nby = fi.compressed ? (h + 3) / 4 : h;
    const uint32_t slices = ly.l3d ? lv.depth : ly.layers;
    if (layer >= slices || uint64_t{bx} + nbx > lv.nbx || uint64_t{by} + nby > lv.nby) return false;
    const uint32_t row = nbx * ly.cpp;
    const uint32_t rows_per = static_cast<uint32_t>(c.staging.seg_bytes()) / row; // segments are 256 KiB
    if (!rows_per) return false;
    serialize_if_busy(d);
    const uint64_t base = gpu_va(d, bl_base(t.fmt), t.mem) + lv.off + (ly.l3d ? 0 : uint64_t{layer} * ly.layer_stride);
    const auto* src = static_cast<const uint8_t*>(data);
    for (uint32_t done = 0; done < nby;) {
        const uint32_t n = nby - done < rows_per ? nby - done : rows_per;
        const uint32_t lines = n < 2047 ? n : 2047;
        uint64_t stage;
        if (!c.staging.alloc(d, uint64_t{row} * lines, 256, stage)) return false;
        for (uint64_t i = 0; i < uint64_t{row} * lines; i += 4) {
            uint32_t v = 0;
            __builtin_memcpy(&v, src + i, i + 4 <= uint64_t{row} * lines ? 4 : row * lines - i);
            d.vwr32(stage + i, abi::le32_to_cpu(v));
        }
        const uint64_t sva = kVmBase + stage;
        Pb pb(d, 24);
        if (!pb.ok()) return false;
        pb.sq(kM2mf, 0x0314, row);
        pb.sq(kM2mf, 0x0220, lv.tile, lv.nbx * ly.cpp, lv.nby, lv.depth, ly.l3d ? layer : 0);
        pb.sq(kM2mf, 0x030c, hi(sva), lo(sva));
        pb.sq(kM2mf, 0x0238, hi(base), lo(base));
        pb.sq(kM2mf, 0x034c, bx * ly.cpp, by + done);
        pb.sq(kM2mf, 0x031c, row, lines);
        pb.sq(kM2mf, 0x0300, 0x100010);
        src += uint64_t{row} * lines;
        done += lines;
    }
    c.tex_dirty = c.cp_tex_dirty = true;
    return true;
}

// M2MF from the block-linear level into the CPU pool, then CPU reads once the fence passed.
bool pipe_tex_read(FbDev* self, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                   uint32_t w, uint32_t h, void* data) {
    Device& d = dev(self);
    PipeCtx& c = ctx(d);
    Level lv;
    const Layout ly = tex_layout(t, level, &lv);
    if (level >= t.levels || ly.size > t.mem.size || !w || !h) return false;
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    const uint32_t bx = fi.compressed ? x / 4 : x, by = fi.compressed ? y / 4 : y;
    const uint32_t nbx = fi.compressed ? (w + 3) / 4 : w, nby = fi.compressed ? (h + 3) / 4 : h;
    const uint32_t slices = ly.l3d ? lv.depth : ly.layers;
    if (layer >= slices || uint64_t{bx} + nbx > lv.nbx || uint64_t{by} + nby > lv.nby) return false;
    const uint32_t row = nbx * ly.cpp;
    const uint32_t rows_per = static_cast<uint32_t>(c.staging.seg_bytes()) / row;
    if (!rows_per) return false;
    serialize_if_busy(d);
    const uint64_t base = gpu_va(d, bl_base(t.fmt), t.mem) + lv.off + (ly.l3d ? 0 : uint64_t{layer} * ly.layer_stride);
    auto* dst = static_cast<uint8_t*>(data);
    for (uint32_t done = 0; done < nby;) {
        const uint32_t n = nby - done < rows_per ? nby - done : rows_per;
        const uint32_t lines = n < 2047 ? n : 2047;
        const uint64_t bytes = uint64_t{row} * lines;
        uint64_t stage;
        if (!c.staging.alloc(d, bytes, 256, stage)) return false;
        const uint64_t dva = kVmBase + stage;
        {
            Pb pb(d, 24);
            if (!pb.ok()) return false;
            pb.sq(kM2mf, 0x0204, lv.tile, lv.nbx * ly.cpp, lv.nby, lv.depth, ly.l3d ? layer : 0);
            pb.sq(kM2mf, 0x0318, row);
            pb.sq(kM2mf, 0x030c, hi(base), lo(base));
            pb.sq(kM2mf, 0x0238, hi(dva), lo(dva));
            pb.sq(kM2mf, 0x0344, bx * ly.cpp, by + done);
            pb.sq(kM2mf, 0x031c, row, lines);
            pb.sq(kM2mf, 0x0300, 0x100100);
        }
        if (!fence_wait(d, fence_emit(d))) return false;
        for (uint64_t i = 0; i < bytes; i += 4) {
            const uint32_t v = abi::cpu_to_le32(d.vrd32(stage + i));
            __builtin_memcpy(dst + i, &v, i + 4 <= bytes ? 4 : bytes - i);
        }
        dst += bytes;
        done += lines;
    }
    return true;
}

// Mirrored blits are not verified on Fermi hardware yet; gpu-srv splits or emulates them.
bool pipe_blit(FbDev* self, const P::Surface& dst, const P::Rect& dr, const P::Surface& src, const P::Rect& sr,
               abi::PipeFilter filter, bool mirror_x, bool mirror_y) {
    Device& d = dev(self);
    PipeCtx& c = ctx(d);
    uint32_t df, sf;
    if (!dr.w || !dr.h || !sr.w || !sr.h) return true;
    if (mirror_x || mirror_y) return no(d, "mirrored blit");
    if (!nv::gf100::blit_fmts(dst.fmt, src.fmt, df, sf)) return no(d, "blit formats dst<<8|src", ev(dst.fmt) << 8 | ev(src.fmt));
    if (dr.w > 16384 || dr.h > 16384) return no(d, "blit size");
    serialize_if_busy(d);
    Pb pb(d, nv::gf100::kBlitWords);
    if (!pb.ok()) return no(d, "push buffer");
    if (!nv::gf100::emit_blit(d, pb, dst, dr, src, sr, filter, df, sf)) return false;
    if (!c.rt_written.push(dst.mem)) c.rt_written.clear();
    c.tex_dirty = c.gr_busy = true;
    return true;
}

// ---- multisampled blits (kPipeBlitRegion, nv::gf100::ms_blit_plan) ----

bool ms_blit_2d(Device& d, const P::Surface& dst, const P::Surface& src, const nv::gf100::MsBlit& m) {
    PipeCtx& c = ctx(d);
    serialize_if_busy(d);
    Pb pb(d, nv::gf100::kBlitWords);
    if (!pb.ok()) return no(d, "push buffer");
    if (!nv::gf100::emit_ms_blit(d, pb, dst, src, m.df, m.sf, m.x0, m.y0, m.w, m.h, m.ox, m.oy)) return false;
    if (!c.rt_written.push(dst.mem)) c.rt_written.clear();
    c.tex_dirty = c.gr_busy = true;
    return true;
}

Program* blit_vs(Device& d) {
    PipeCtx& c = ctx(d);
    if (c.blit_vs) return c.blit_vs;
    gpu::shader::Module m;
    if (nv::gf100::blit_vs_ir(m)) c.blit_vs = program_create(d, m);
    return c.blit_vs;
}

Program* resolve_fs(Device& d, uint32_t n) {
    Program*& p = ctx(d).resolve_fs[__builtin_ctz(n) - 1];
    if (p) return p;
    gpu::shader::Module m;
    if (nv::gf100::resolve_fs_ir(m, n)) p = program_create(d, m);
    return p;
}

bool ms_resolve(Device& d, const P::Surface& dst, const P::Surface& src, const nv::gf100::MsBlit& mb) {
    Program *vs = blit_vs(d), *fs = resolve_fs(d, src.samples);
    if (!vs || !fs) return no(d, "resolve programs");
    P::State st;
    st.vs = handle(vs), st.fs = handle(fs);
    uint32_t cb[4];
    nv::gf100::resolve_state(dst, src, mb, st, cb);
    P::Draw dr;
    dr.count = 3;
    return pipe_draw(&d.base, st, dr);
}

bool pipe_blit_region(FbDev* self, const P::Surface& dst, const P::Surface& src, const P::Blit& b) {
    Device& d = dev(self);
    if (dst.samples <= 1 && src.samples <= 1) return false; // pipe_blit and the 2D engine
    nv::gf100::MsBlit m;
    if (!nv::gf100::ms_blit_plan(d, dst, src, b, m)) return false;
    if (m.kind == nv::gf100::MsBlit::kResolve) return ms_resolve(d, dst, src, m);
    return m.kind == nv::gf100::MsBlit::kNothing || ms_blit_2d(d, dst, src, m);
}

using nv::gf100::kQueryGetCounter;
using nv::gf100::kQueryGetSamples;


bool query_get(Device& d, const QSlot& s, uint32_t get) {
    Pb pb(d, 5);
    if (!pb.ok()) return false;
    const uint64_t va = kVmBase + s.vram;
    pb.sq(k3d, 0x1b00, hi(va), lo(va), s.seq, get);
    return true;
}

bool report_done(Device& d, const QSlot& s, uint32_t& count) { return nv::q_report_done(d, s, count, fence_done); }
bool slot_alloc(Device& d, PipeCtx& c, QSlot& s) { return nv::q_slot_alloc(d, c, s, fence_done); }

// Report e (0 before, 1 after the draw) of each open counter interval; the pair joins it with the draw's fence
bool prims_report(Device& d, PipeCtx& c, const P::State& st, QSlot (&pq)[kCounters][2], uint32_t e) {
    return nv::q_prims_report(
        d, c, st, kQueryGetCounter, 1, pq, e, query_get, next_seq,
        [](Device& dd, const char* msg) { return no(dd, msg); }, fence_done);
}

P::Query* query_create(FbDev*, abi::PipeQueryType type, uint32_t stream) {
    return nv::q_create(type, stream, kCounterType, false, false, false);
}

void query_destroy(FbDev* self, P::Query* q) {
    Device& d = dev(self);
    PipeCtx* c = d.accel ? d.accel->pipe : nullptr;
    nv::q_destroy(d, c, q, c ? &c->cs_inv : nullptr);
}

bool query_begin(FbDev* self, P::Query* q) {
    Device& d = dev(self);
    PipeCtx& c = ctx(d);
    return nv::q_begin(
        d, c, q, c.cs_inv, fence_done, [](Device&) {}, [](Device&, const QSlot&) { return false; },
        [](Device& dd) {
            Pb pb(dd, 2);
            if (!pb.ok()) return false;
            pb.imm(k3d, 0x1530, 1); // COUNTER_RESET_SAMPLECNT
            return true;
        },
        [](Device& dd, const char* msg) { return no(dd, msg); });
}

bool query_end(FbDev* self, P::Query* q) {
    Device& d = dev(self);
    PipeCtx& c = ctx(d);
    return nv::q_end(
        d, c, q, c.cs_inv, fence_done, fence_emit, [](Device&) {}, [](Device&, const QSlot&) { return false; },
        [](Device& dd, PipeCtx& cc, const QSlot& open) {
            Pb pb(dd, 7);
            if (!pb.ok()) return false;
            const uint64_t va = kVmBase + open.vram;
            pb.sq(k3d, 0x1b00, hi(va), lo(va), open.seq, kQueryGetSamples);
            samplecnt(pb, cc, false);
            return true;
        });
}

QueryState query_result(FbDev* self, P::Query* q, bool wait, uint64_t& value) {
    Device& d = dev(self);
    return nv::q_result(
        d, ctx(d), q, wait, value, fence_done, fence_emit,
        [](Device& dd, uint32_t seq) { return fence_wait(dd, seq); }, push_kick);
}

} // namespace

void pipe_cs_invocations(Device& d, uint64_t n) {
    if (ctx(d).cs_inv) ctx(d).cs_inv->total += n;
}

bool pipe_init(Device& d) {
    auto* c = gpu::make<PipeCtx>();
    if (!c) return d.fail("pipe: no memory");
    d.accel->pipe = c;
    c->aux = d.alloc(d.gpu_heap, kAuxBytes * P::kGfxStages, 0x100);
    c->ucb = d.alloc(d.gpu_heap, uint64_t{kCbMax} * kCbStages * P::kMaxCbufs, 0x100);
    c->cp_aux = d.alloc(d.gpu_heap, kCpAuxBytes, 0x100);
    c->seam_cb = d.alloc(d.gpu_heap, uint64_t{kSeamCbBytes} * kCbStages, 0x100);
    if (!d.accel->code_heap.init(kCodeAccel, kCodeSize - kCodeAccel)) return d.fail("pipe: no memory");
    if (!c->aux || !c->ucb || !c->cp_aux || !c->seam_cb || !c->staging.init(d, d.cpu_heap, kStagingShift, kStagingSegs))
        return d.fail("pipe: no vram");
    return true;
}

// Restores what the 3D-class fill (hw_fill_rect) expects after the pipe path programmed the 3D object.
void pipe_leave(Device& d, Pb& pb) {
    Accel& a = *d.accel;
    PipeCtx& c = ctx(d);
    emit_fixed_defaults(pb);
    pb.sq(k3d, 0x0c08, fu(0.0f), fu(1.0f));
    pb.sq(k3d, 0x193c, 0x2);
    pb.sq(k3d, 0x0dac, 0x1b02);
    pb.sq(k3d, 0x0db0, 0x1b02);
    pb.sq(k3d, 0x02ec, 0x60);
    pb.sq(k3d, 0x1510, 0);
    pb.sq(k3d, 0x1604, 0);
    pb.sq(k3d, 0x0210, 0);
    pb.sq(k3d, 0x037c, 1);
    for (uint32_t i = 1; i < 32; ++i) pb.sq(k3d, 0x1c00 + i * 0x10, 0);
    const uint64_t cbva = a.cb.va();
    pb.sq(k3d, 0x2380, cb::kSize, hi(cbva), lo(cbva));
    pb.imm(k3d, 0x2410, 1);
    pb.imm(k3d, 0x2490, 1);
    samplecnt(pb, c, false);
    a.pipe_state = false;
    c.valid = false;
}

void pipe_forget(Device& d, const Program* p) {
    PipeCtx& c = ctx(d);
    // A new program may reuse the address, so a pointer match must not skip SP_START_ID.
    if (c.last.vs == handle(const_cast<Program*>(p)) || c.last.fs == handle(const_cast<Program*>(p)) || c.last_prog[0] == p ||
        c.last_prog[1] == p)
        c.valid = false;
}

// GF100 limits as Mesa's nvc0_screen reports them; units are bounded by TEX_LIMITS (16 per stage).
// Images: through the 3D IMAGE slots in fragment shaders and through global memory in vertex shaders.
void pipe_caps(FbDev*, abi::PipeCaps& c) { nv::gf100::caps(c, kHwUnits); }

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) { return nv::gf100::fmt_caps(f); }


void pipe_hook(Device& d) {
    FbDev& b = d.base;
    b.pipe_caps = pipe_caps;
    b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_shader_create = [](FbDev* self, const gpu::shader::Module& ir) {
        return handle(program_create(dev(self), ir));
    };
    b.pipe_shader_destroy = [](FbDev* self, P::Shader* sh) { program_destroy(dev(self), prog(sh)); };
    b.pipe_draw = pipe_draw;
    b.pipe_clear = pipe_clear;
    b.pipe_write = pipe_write;
    b.pipe_copy = pipe_copy;
    b.pipe_blit = pipe_blit;
    b.pipe_blit_region = pipe_blit_region;
    b.pipe_tex_size = pipe_tex_size;
    b.pipe_tex_write = pipe_tex_write;
    b.pipe_2d_pitch = 128;
    b.pipe_tex_views = true;
    b.pipe_tex_read = pipe_tex_read;
    b.pipe_query_create = query_create;
    b.pipe_query_destroy = query_destroy;
    b.pipe_query_begin = query_begin;
    b.pipe_query_end = query_end;
    b.pipe_query_result = query_result;
    b.pipe_dispatch = pipe_dispatch;
}

} // namespace fb::nvf
