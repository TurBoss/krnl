// Host test of the Kepler gpu::pipe backend on the simulator: object defaults, texture handles, TIC/TSC and QMDs
// against NVIDIA's headers, uploads, draws, clears, blits, queries, dispatches and copy engine / GR ordering
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "sim.h"
#include "check.h"
#include "drivers/nv-kepler/pipe.h"

#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace {

namespace P = gpu::pipe;
namespace ir = gpu::shader;
using fb::kep::Device;

// TEXHEAD / TEXSAMP fields of cla097tex.h (cla197tex.h on GK110), their value names from the same file
struct TexHdrs {
    QmdHdr tic1, tic, tsc; // TEXHEAD, TEXHEADV2 (USE_TEXTURE_HEADER_VERSION2), TEXSAMP
    ClassHdr names;
    std::string pre;
    explicit TexHdrs(bool b) : pre(b ? "NVA197_" : "NVA097_") {
        const std::string path = class_path("3d", b ? "cla197tex.h" : "cla097tex.h");
        if (!tic1.load_words(path, pre + "TEXHEAD") || !tic.load_words(path, pre + "TEXHEADV2_") || !tsc.load_words(path, pre + "TEXSAMP") || (names.load(path), names.values.empty())) {
            std::fprintf(stderr, "%s not found (set KEP_CLASS_DIR)\n", b ? "cla197tex.h" : "cla097tex.h");
            std::exit(2);
        }
    }
    uint32_t v(const std::string& n) const { return names.value(pre + n); }
};

std::vector<uint32_t> words(sim::Gpu& g, uint64_t phys, uint32_t n) {
    std::vector<uint32_t> w(n);
    for (uint32_t i = 0; i < n; ++i) w[i] = g.rd32(phys + 4 * i);
    return w;
}

// Vertex program: position from attribute 0, generic 0 from attribute 1
void vs_ir(ir::Module& m) {
    m.stage = ir::Stage::kVertex;
    const uint32_t p = m.input(ir::Sem::kGeneric, 0), t = m.input(ir::Sem::kGeneric, 1);
    const uint32_t op = m.output(ir::Sem::kPosition), ot = m.output(ir::Sem::kGeneric, 0);
    m.emit(ir::Op::kMov, ir::odst(op), ir::isrc(p));
    m.emit(ir::Op::kMov, ir::odst(ot), ir::isrc(t));
}

// Fragment program: texture unit `unit` at generic 0
void fs_ir(ir::Module& m, uint8_t unit) {
    m.stage = ir::Stage::kFragment;
    m.sampler(unit, ir::TexTarget::k2D);
    const uint32_t uv = m.input(ir::Sem::kGeneric, 0), o = m.output(ir::Sem::kColor, 0), t = m.temp();
    ir::Inst& tx = m.emit(ir::Op::kTex, ir::rdst(t), ir::isrc(uv));
    tx.unit = unit, tx.target = ir::TexTarget::k2D;
    m.emit(ir::Op::kMov, ir::odst(o), ir::rsrc(t));
}

P::Texture tex2d(abi::PipeFmt f, uint32_t w, uint32_t h, uint32_t levels, uint64_t at) {
    P::Texture t;
    t.fmt = f, t.width = w, t.height = h, t.levels = levels, t.driver_layout = true;
    t.mem = {at, fb::nv::gf100::tex_size(t)};
    return t;
}

// Write a region, read it back and find every byte of it at the envytools block-linear offset.
void tex_round_trip(sim::Gpu& g, fb::FbDev* fb, const char* name, const P::Texture& t, uint32_t level, uint32_t x,
                    uint32_t y, uint32_t w, uint32_t h, uint32_t seed) {
    Device& d = fb::kep::dev(fb);
    fb::nv::gf100::Level lv;
    const fb::nv::gf100::Layout ly = fb::nv::gf100::tex_layout(t, level, &lv);
    const uint32_t cpp = ly.cpp, row = w * cpp;
    std::vector<uint8_t> src(uint64_t{row} * h), back(src.size());
    std::mt19937 rng(seed);
    for (uint8_t& b : src) b = uint8_t(rng());
    CHECK(fb->pipe_tex_write(fb, t, level, 0, x, y, w, h, src.data()), "%s tex_write %ux%u at %u,%u", name, w, h, x, y);
    CHECK(fb->pipe_tex_read(fb, t, level, 0, x, y, w, h, back.data()), "%s tex_read", name);
    CHECK(back == src, "%s texture round trip %ux%u at %u,%u", name, w, h, x, y);
    size_t bad = 0;
    const uint64_t base = d.scanout_vram + t.mem.vram + lv.off;
    for (uint32_t r = 0; r < h; ++r)
        for (uint32_t i = 0; i < row; ++i) {
            const uint64_t o = sim::bl_offset(uint64_t{x} * cpp + i, y + r, 0, lv.nbx * cpp, lv.nby, lv.tile >> 4 & 0xf, lv.tile >> 8 & 0xf);
            const uint8_t* p = g.at(base + o, 1);
            bad += !p || *p != src[uint64_t{r} * row + i];
        }
    CHECK(!bad, "%s texture: %zu bytes off their block-linear place", name, bad);
}

uint32_t count(sim::Gpu& g, const std::string& prefix) {
    uint32_t n = 0;
    for (const auto& [k, v] : g.mthd_count)
        if (!k.compare(0, prefix.size(), prefix)) n += v;
    return n;
}

} // namespace

void check_pipe(sim::Gpu& g, fb::FbDev* fb, const char* name) {
    Device& d = fb::kep::dev(fb);
    CHECK(d.pipe && fb->pipe_draw && fb->pipe_dispatch && fb->pipe_tex_write, "%s pipe hooks", name);
    if (!d.pipe || !fb->pipe_draw) return;
    fb::kep::PipeCtx& c = fb::kep::ctx(d);
    const bool b = d.chip->chipset >= 0xf0;
    const std::string p3 = b ? "NVA197_" : "NVA097_", pc = b ? "NVA1C0_" : "NVA0C0_";
    const TexHdrs th(b);
    fb->hw_wait_idle(fb);

    // object defaults: bindless textures on 3D and compute, the shared pools, no BIND_GROUP_RESERVED
    const uint32_t grc = uint32_t(d.chans[size_t(d.gr.chan)].id);
    auto sub = [&](uint32_t s, uint32_t mthd) { return g.state(grc, s, mthd); };
    CHECK(g.mthd_count[p3 + "SET_BINDLESS_TEXTURE"] == 1 && g.mthd_count[pc + "SET_BINDLESS_TEXTURE"] == 1 &&
              sub(0, 0x2608) == 0 && sub(1, 0x2608) == 0, "%s bindless texture", name);
    const uint64_t tic = c.txc.va(), tsc = tic + 0x10000;
    CHECK(sub(0, 0x1574) == fb::nv::gf100::hi(tic) && sub(0, 0x1578) == fb::nv::gf100::lo(tic) && sub(0, 0x157c) == 2047 &&
              sub(0, 0x155c) == fb::nv::gf100::hi(tsc) && sub(1, 0x1578) == fb::nv::gf100::lo(tic) &&
              sub(1, 0x1560) == fb::nv::gf100::lo(tsc), "%s texture pools", name);
    CHECK(!g.mthd_count[p3 + "BIND_GROUP_RESERVED_A"] && !g.mthd_count[p3 + "BIND_GROUP_RESERVED_B"], "%s bind tic/tsc", name);
    CHECK(g.mthd_count[pc + "SET_CWD_REF_COUNTER"] == (b ? 64u : 0u), "%s cwd ref counters", name);
    CHECK(sub(1, 0x0310) == (b ? 0x400u : 0x300u) && sub(0, 0x1608) == fb::nv::gf100::hi(c.code.va()) &&
              sub(1, 0x160c) == fb::nv::gf100::lo(c.code.va()), "%s spa version, program region", name);

    // uploads: inline-to-memory for small writes, the copy engine for large ones; linear copies
    constexpr uint64_t kBuf = 16u << 20;
    CHECK(fb->vram_bytes >= (40u << 20), "%s vram for the pipe test", name);
    std::vector<uint8_t> data(100000);
    std::mt19937 rng(d.chip->chipset);
    for (uint8_t& x : data) x = uint8_t(rng());
    const uint32_t i2m0 = g.i2m_launches, ce0 = g.launches;
    CHECK(fb->pipe_write(fb, kBuf, data.data(), 301), "%s small write", name);
    CHECK(fb->pipe_write(fb, kBuf + 4096, data.data(), uint32_t(data.size())), "%s large write", name);
    CHECK(fb->pipe_copy(fb, kBuf + 0x40000, kBuf + 4096, 70001), "%s copy", name);
    fb->hw_wait_idle(fb);
    CHECK(g.i2m_launches > i2m0 && g.launches > ce0, "%s upload paths: %u inline, %u copies", name, g.i2m_launches - i2m0,
          g.launches - ce0);
    const uint8_t* vb = g.at(d.scanout_vram + kBuf, 0x60000);
    CHECK(vb && !std::memcmp(vb, data.data(), 301) && !std::memcmp(vb + 4096, data.data(), data.size()) &&
              !std::memcmp(vb + 0x40000, data.data(), 70001), "%s uploaded bytes", name);

    // block-linear textures through the copy engine: mip level, and rows wider than one copy line with an origin
    // past ORIGIN X's 16 bits
    const P::Texture ta = tex2d(abi::PipeFmt::kR8G8B8A8Unorm, 100, 60, 3, 20u << 20);
    tex_round_trip(g, fb, name, ta, 1, 3, 2, 40, 20, 1);
    tex_round_trip(g, fb, name, ta, 0, 0, 0, 100, 60, 2);
    const P::Texture tw = tex2d(abi::PipeFmt::kR32G32B32A32Float, 16384, 2, 1, 22u << 20);
    tex_round_trip(g, fb, name, tw, 0, 16000, 0, 300, 2, 3);
    tex_round_trip(g, fb, name, tw, 0, 0, 1, 16384, 1, 4);

    // a textured draw
    ir::Module vm, fm;
    vs_ir(vm);
    fs_ir(fm, 5);
    P::Shader* hv = fb->pipe_shader_create(fb, vm);
    P::Shader* hf = fb->pipe_shader_create(fb, fm);
    CHECK(hv && hf, "%s shader create: %s", name, d.status);
    if (!hv || !hf) return;
    const fb::kep::Program &pv = *fb::kep::prog(hv), &pf = *fb::kep::prog(hf);
    CHECK(pv.off % 0x80 == 0x30 && pf.off % 0x80 == 0x30 && pf.tex_mask == 1u << 5, "%s program placement", name);
    P::State st;
    st.ncolor = 1;
    P::Surface& c0 = st.color[0];
    c0.fmt = abi::PipeFmt::kR8G8B8A8Unorm, c0.width = c0.height = c0.tex_width = c0.tex_height = 128;
    c0.mem = {24u << 20, fb::nv::gf100::tex_size(tex2d(c0.fmt, 128, 128, 1, 0))};
    st.vp = {0, 0, 128, 128, 0, 1};
    st.vs = hv, st.fs = hf, st.vs_ir = &vm, st.fs_ir = &fm;
    st.vb[0] = {{kBuf, 4096}, 24, 0, 0};
    st.nattrib = 2;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0};
    st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32Float, 16};
    P::TexBinding& tb = st.tex[1][5];
    tb.tex = ta;
    tb.samp.wrap[0] = abi::PipeWrap::kClampToEdge, tb.samp.wrap[1] = abi::PipeWrap::kRepeat;
    tb.samp.min = tb.samp.mag = abi::PipeFilter::kLinear;
    P::Draw dr;
    dr.count = 3, dr.instances = 2;
    const size_t draws0 = g.draws.size();
    CHECK(fb->pipe_draw(fb, st, dr), "%s draw: %s", name, d.status);
    fb->hw_wait_idle(fb);
    CHECK(g.draws.size() == draws0 + 2, "%s draws executed: %zu", name, g.draws.size() - draws0);
    if (g.draws.size() > draws0) {
        auto& m = g.draws.back();
        CHECK(m[0x2044] == pv.off && m[0x2144] == pf.off && m[0x2040] == 0x11 && m[0x2140] == 0x51, "%s pipeline", name);
        CHECK(m[0x2490] == 1 && m[0x2410] == 1, "%s c[0] bound in both stages", name);
        CHECK(m[0x0d74] == 0 && m[0x0d78] == 3, "%s vertex range", name);
    }
    // c[0] of the fragment stage carries the handle at its unit: TIC and TSC of one pool entry
    const uint32_t h = g.rd32(c.aux.vram + fb::kep::kAuxBytes + fb::kep::kKepTexHandles + 5 * 4);
    const uint32_t ti = h & 0xfffff, si = h >> 20;
    CHECK(ti == si && ti < fb::kep::kTexEntries, "%s handle 0x%x", name, h);
    const std::vector<uint32_t> tw8 = words(g, c.txc.vram + ti * 32, 8), sw8 = words(g, c.txc.vram + 0x10000 + si * 32, 8);
    CHECK(th.tic1.get(tw8, "USE_TEXTURE_HEADER_VERSION2") == 1, "%s TIC header version", name);
    for (uint32_t bit : th.tic.stray(tw8)) CHECK(false, "%s TIC bit %u outside cla097tex.h fields", name, bit);
    for (uint32_t bit : th.tsc.stray(sw8)) CHECK(false, "%s TSC bit %u outside cla097tex.h fields", name, bit);
    const uint64_t tva = th.tic.get(tw8, "OFFSET_LOWER") | th.tic.get(tw8, "OFFSET_UPPER") << 32;
    CHECK(tva == fb::nv::gf100::gpu_va(d, fb::nv::gf100::bl_base(ta.fmt), ta.mem), "%s TIC address 0x%llx", name,
          (unsigned long long)tva);
    CHECK(th.tic.get(tw8, "TEXTURE_TYPE") == th.v("TEXHEAD2_TEXTURE_TYPE_TWO_D") &&
              th.tic.get(tw8, "MEMORY_LAYOUT") == th.v("TEXHEAD2_MEMORY_LAYOUT_BLOCKLINEAR") &&
              th.tic.get(tw8, "WIDTH") == 100 && th.tic.get(tw8, "HEIGHT") == 60 && th.tic.get(tw8, "MAX_MIP_LEVEL") == 2 &&
              th.tic.get(tw8, "COMPONENT_SIZES") == th.v("TEXHEAD0_COMPONENT_SIZES_A8B8G8R8") &&
              th.tic.get(tw8, "R_DATA_TYPE") == th.v("TEXHEAD0_R_DATA_TYPE_NUM_UNORM"),
          "%s TIC fields: type %llu layout %llu %llux%llu mips %llu sizes 0x%llx r %llu", name,
          (unsigned long long)th.tic.get(tw8, "TEXTURE_TYPE"), (unsigned long long)th.tic.get(tw8, "MEMORY_LAYOUT"),
          (unsigned long long)th.tic.get(tw8, "WIDTH"), (unsigned long long)th.tic.get(tw8, "HEIGHT"),
          (unsigned long long)th.tic.get(tw8, "MAX_MIP_LEVEL"), (unsigned long long)th.tic.get(tw8, "COMPONENT_SIZES"),
          (unsigned long long)th.tic.get(tw8, "R_DATA_TYPE"));
    CHECK(th.tsc.get(sw8, "ADDRESS_U") == th.v("TEXSAMP0_ADDRESS_U_CLAMP_TO_EDGE") &&
              th.tsc.get(sw8, "ADDRESS_V") == th.v("TEXSAMP0_ADDRESS_V_WRAP") &&
              th.tsc.get(sw8, "MAG_FILTER") == th.v("TEXSAMP1_MAG_FILTER_MAG_LINEAR") &&
              th.tsc.get(sw8, "MIN_FILTER") == th.v("TEXSAMP1_MIN_FILTER_MIN_LINEAR") &&
              th.tsc.get(sw8, "CUBEMAP_INTERFACE_FILTERING") == th.v("TEXSAMP1_CUBEMAP_INTERFACE_FILTERING_AUTO_SPAN_SEAM") &&
              th.tsc.get(sw8, "FLOAT_COORD_NORMALIZATION") == th.v("TEXSAMP1_FLOAT_COORD_NORMALIZATION_USE_HEADER_SETTING"),
          "%s TSC fields", name);
    // the same binding keeps its entry; a changed sampler gets a new one with the header caches invalidated
    const uint32_t inv0 = g.mthd_count[p3 + "INVALIDATE_TEXTURE_HEADER_CACHE"];
    CHECK(fb->pipe_draw(fb, st, dr), "%s draw again", name);
    fb->hw_wait_idle(fb);
    CHECK(g.mthd_count[p3 + "INVALIDATE_TEXTURE_HEADER_CACHE"] == inv0, "%s unchanged texture invalidated", name);
    tb.samp.unnormalized = true;
    CHECK(fb->pipe_draw(fb, st, dr), "%s draw, new sampler", name);
    fb->hw_wait_idle(fb);
    CHECK(g.mthd_count[p3 + "INVALIDATE_TEXTURE_HEADER_CACHE"] == inv0 + 1, "%s new entry invalidated", name);
    // primitive restart only with a restart index the index type can hold (GL 4.6 section 10.3.6)
    {
        const uint8_t zero[12] = {};
        CHECK(fb->pipe_write(fb, kBuf + 0x58000, zero, sizeof(zero)), "%s index write", name);
        P::State si = st;
        P::Draw di = dr;
        di.indexed = true, si.ib.mem = {kBuf + 0x58000, sizeof(zero)}, si.ib.restart = true;
        const struct { uint32_t bytes, index, on; } rs[] = {{2, 0x10007, 0}, {2, 0xffff, 1}, {1, 0x107, 0}, {4, 0x10007, 1}};
        for (const auto& r : rs) {
            si.ib.index_bytes = r.bytes, si.ib.restart_index = r.index;
            CHECK(fb->pipe_draw(fb, si, di), "%s indexed draw: %s", name, d.status);
            fb->hw_wait_idle(fb);
            CHECK(sub(0, 0x1644) == r.on && (!r.on || sub(0, 0x1648) == r.index), "%s restart %u-byte indices, index 0x%x: %u",
                  name, r.bytes, r.index, sub(0, 0x1644));
        }
    }
    const uint32_t h2 = g.rd32(c.aux.vram + fb::kep::kAuxBytes + fb::kep::kKepTexHandles + 5 * 4);
    const std::vector<uint32_t> sw2 = words(g, c.txc.vram + 0x10000 + (h2 >> 20) * 32, 8);
    CHECK(h2 != h && th.tsc.get(sw2, "FLOAT_COORD_NORMALIZATION") == th.v("TEXSAMP1_FLOAT_COORD_NORMALIZATION_FORCE_UNNORMALIZED_COORDS"),
          "%s unnormalized sampler", name);
    tb.samp.unnormalized = false;
    // the screen format X8B8G8R8: A8B8G8R8 with red from IN_A, green IN_B, blue IN_G and alpha one
    CHECK(fb::nv::gf100::fmt_caps(abi::PipeFmt::kX8B8G8R8Unorm) & abi::kFmtCapTexture, "%s X8B8G8R8 caps", name);
    CHECK(!(fb::nv::gf100::fmt_caps(abi::PipeFmt::kB8G8R8Unorm) & abi::kFmtCapTexture) && !(fb::nv::gf100::fmt_caps(abi::PipeFmt::kB2G3R3Unorm) & abi::kFmtCapTexture),
          "%s other screen formats", name);
    {
        P::State sx = st;
        sx.tex[1][5].tex = tex2d(abi::PipeFmt::kX8B8G8R8Unorm, 64, 32, 1, 24u << 20);
        CHECK(fb->pipe_draw(fb, sx, dr), "%s X8B8G8R8 draw: %s", name, d.status);
        fb->hw_wait_idle(fb);
        const uint32_t hx = g.rd32(c.aux.vram + fb::kep::kAuxBytes + fb::kep::kKepTexHandles + 5 * 4);
        const std::vector<uint32_t> tx = words(g, c.txc.vram + (hx & 0xfffff) * 32, 8);
        CHECK(th.tic.get(tx, "COMPONENT_SIZES") == th.v("TEXHEAD0_COMPONENT_SIZES_A8B8G8R8") && th.tic.get(tx, "X_SOURCE") == th.v("TEXHEAD0_X_SOURCE_IN_A") &&
                  th.tic.get(tx, "Y_SOURCE") == th.v("TEXHEAD0_Y_SOURCE_IN_B") && th.tic.get(tx, "Z_SOURCE") == th.v("TEXHEAD0_Z_SOURCE_IN_G") &&
                  th.tic.get(tx, "W_SOURCE") == th.v("TEXHEAD0_W_SOURCE_IN_ONE_FLOAT"),
              "%s X8B8G8R8 TIC sources %llu %llu %llu %llu", name, (unsigned long long)th.tic.get(tx, "X_SOURCE"), (unsigned long long)th.tic.get(tx, "Y_SOURCE"),
              (unsigned long long)th.tic.get(tx, "Z_SOURCE"), (unsigned long long)th.tic.get(tx, "W_SOURCE"));
    }

    // clears, 2D blits, occlusion queries
    P::Clear cl;
    cl.mask = abi::kPipeClearColor, cl.color[0] = 0.5f;
    const uint32_t clears = g.mthd_count[p3 + "CLEAR_SURFACE"];
    CHECK(fb->pipe_clear(fb, st, cl), "%s clear: %s", name, d.status);
    fb->hw_wait_idle(fb);
    CHECK(g.mthd_count[p3 + "CLEAR_SURFACE"] == clears + 1, "%s clear surface", name);
    P::Surface s1 = c0;
    s1.mem.vram = 26u << 20;
    const uint32_t blits = count(g, "NV902D_");
    CHECK(fb->pipe_blit(fb, s1, {0, 0, 64, 64}, c0, {0, 0, 128, 128}, abi::PipeFilter::kLinear, false, false), "%s blit: %s",
          name, d.status);
    fb->hw_wait_idle(fb);
    CHECK(count(g, "NV902D_") > blits, "%s 2D methods", name);
    P::Query* q = fb->pipe_query_create(fb, abi::PipeQueryType::kSamplesPassed, 0);
    CHECK(q && fb->pipe_query_begin(fb, q), "%s query begin", name);
    st.count_samples = true;
    CHECK(fb->pipe_draw(fb, st, dr), "%s counted draw", name);
    st.count_samples = false;
    CHECK(q && fb->pipe_query_end(fb, q), "%s query end", name);
    uint64_t samples = 0;
    CHECK(q && fb->pipe_query_result(fb, q, true, samples) == fb::QueryState::kReady && samples == 2,
          "%s occlusion result %llu", name, (unsigned long long)samples);
    if (q) fb->pipe_query_destroy(fb, q);

    // copy engine and GR ordering: a texture write after a draw that sampled it waits for GR, the next draw waits
    // for the copy; both through host semaphore acquires. The copy engine is held back until GR has to wait for it.
    const uint32_t cec = uint32_t(d.chans[size_t(d.ce_chan)].id), acq0 = g.acquires, waits0 = g.acquire_waits;
    const size_t draws1 = g.draws.size();
    g.held.insert(cec);
    CHECK(fb->pipe_draw(fb, st, dr), "%s draw before the copy", name);
    std::vector<uint8_t> texel(40 * 4, 0x5a);
    CHECK(fb->pipe_tex_write(fb, ta, 0, 0, 0, 0, 40, 1, texel.data()), "%s tex write between draws", name);
    CHECK(fb->pipe_draw(fb, st, dr), "%s draw after the copy", name);
    fb::kep::push_kick(c.gr);
    for (int i = 0; i < 4; ++i) g.pump();
    CHECK(g.draws.size() == draws1 + 2 && g.acquire_waits > waits0, "%s GR ran %zu draws past the copy (%u waits)", name,
          g.draws.size() - draws1, g.acquire_waits - waits0);
    g.held.erase(cec);
    fb->hw_wait_idle(fb);
    CHECK(g.draws.size() == draws1 + 4 && g.acquires >= acq0 + 2, "%s cross-channel order: %zu draws, %u acquires", name,
          g.draws.size() - draws1, g.acquires - acq0);
    const uint8_t* t0 = g.at(d.scanout_vram + ta.mem.vram, 4);
    CHECK(t0 && t0[0] == 0x5a, "%s texel after the ordered copy", name);
    CHECK(g.mthd_count[p3 + "INVALIDATE_TEXTURE_DATA_CACHE"] > 0, "%s texture data cache", name);

    // compute: QMD fields against the header, c[0] with the storage buffer table and handle, user constants in QMD
    // constant buffer 1
    ir::Module cm;
    cm.stage = ir::Stage::kCompute;
    cm.local_size[0] = 8, cm.local_size[1] = 4;
    cm.sbuf(0, true);
    cm.cbuf(0, 1);
    cm.sampler(2, ir::TexTarget::k2D);
    {
        const uint32_t z = cm.imm_u(0, 0, 0, 0), t = cm.temp(), zf = cm.imm_f(0, 0, 0, 0);
        ir::Inst& tx = cm.emit(ir::Op::kTxl, ir::rdst(t), ir::msrc(zf), ir::msrc(zf));
        tx.unit = 2, tx.target = ir::TexTarget::k2D;
        cm.emit(ir::Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::csrc(0, 0));
        ir::Inst& sg = cm.emit(ir::Op::kStG, ir::Dst{ir::File::kNone, 0xf, false, 0, 0, ir::kNoRel}, ir::msrc(z), ir::rsrc(t));
        sg.unit = 0;
    }
    const char* err = nullptr;
    CHECK(ir::validate(cm, &err), "%s compute IR: %s", name, err ? err : "");
    P::Shader* hc = fb->pipe_shader_create(fb, cm);
    CHECK(hc, "%s compute create: %s", name, d.status);
    if (!hc) return;
    const fb::kep::Program& pcp = *fb::kep::prog(hc);
    P::State sc;
    sc.cs = hc, sc.cs_ir = &cm;
    sc.sbuf[0] = {kBuf + 0x50000, 256};
    uint8_t consts[16] = {1, 2, 3, 4, 5, 6, 7, 8};
    sc.cb[fb::kep::kStageCs][0] = {consts, {}, sizeof consts};
    sc.tex[fb::kep::kStageCs][2].tex = ta;
    P::Dispatch dp;
    dp.groups[0] = 3, dp.groups[1] = 2;
    const size_t grids0 = g.grids.size();
    CHECK(fb->pipe_dispatch(fb, sc, dp), "%s dispatch: %s", name, d.status);
    fb->hw_wait_idle(fb);
    CHECK(g.grids.size() == grids0 + 1, "%s grids launched %zu", name, g.grids.size() - grids0);
    if (g.grids.size() == grids0 + 1) {
        const sim::Gpu::Grid& gl = g.grids.back();
        auto f = [&](const char* n) { return g.qmd.get(gl.qmd, n); };
        CHECK(f("CTA_RASTER_WIDTH") == 3 && f("CTA_RASTER_HEIGHT") == 2 && f("CTA_RASTER_DEPTH") == 1 &&
                  f("CTA_THREAD_DIMENSION0") == 8 && f("CTA_THREAD_DIMENSION1") == 4 && f("CTA_THREAD_DIMENSION2") == 1,
              "%s QMD grid", name);
        CHECK(f("PROGRAM_OFFSET") == pcp.off && f("REGISTER_COUNT") == pcp.gprs && f("QMD_VERSION") == (b ? 7u : 6u) &&
                  f("QMD_MAJOR_VERSION") == (b ? 1u : 0u) && f("SASS_VERSION") == 0x30 &&
                  f("SHADER_LOCAL_MEMORY_CRS_SIZE") == 0x800 && f("L1_CONFIGURATION") == 1,
              "%s QMD program", name);
        CHECK(f("INVALIDATE_TEXTURE_HEADER_CACHE") && f("INVALIDATE_TEXTURE_SAMPLER_CACHE") &&
                  f("INVALIDATE_TEXTURE_DATA_CACHE") && f("INVALIDATE_SHADER_DATA_CACHE") &&
                  f("INVALIDATE_INSTRUCTION_CACHE") && f("INVALIDATE_SHADER_CONSTANT_CACHE"),
              "%s QMD invalidates", name);
        CHECK(f("CONSTANT_BUFFER_VALID(0)") && f("CONSTANT_BUFFER_VALID(1)") && !f("CONSTANT_BUFFER_VALID(2)"),
              "%s QMD constant buffers", name);
        const auto& c1 = gl.cbs.count(1) ? gl.cbs.at(1) : std::vector<uint8_t>();
        CHECK(c1.size() >= sizeof consts && !std::memcmp(c1.data(), consts, sizeof consts), "%s user constants", name);
        const auto& c0b = gl.cbs.count(0) ? gl.cbs.at(0) : std::vector<uint8_t>();
        CHECK(c0b.size() == fb::kep::kAuxBytes, "%s c[0] size", name);
        if (c0b.size() == fb::kep::kAuxBytes) {
            auto w = [&](uint32_t o) { uint32_t v; std::memcpy(&v, &c0b[o], 4); return v; };
            const uint64_t sva = fb::nv::gf100::gpu_va(d, fb::kep::kVmBase, sc.sbuf[0]);
            CHECK(w(fb::kep::kKepBufInfo) == fb::nv::gf100::lo(sva) && w(fb::kep::kKepBufInfo + 4) == fb::nv::gf100::hi(sva),
                  "%s storage buffer table 0x%x", name, w(fb::kep::kKepBufInfo));
            const uint32_t ch = w(fb::kep::kKepTexHandles + 2 * 4);
            CHECK((ch & 0xfffff) == ch >> 20 && (ch & 0xfffff) < fb::kep::kTexEntries, "%s compute handle 0x%x", name, ch);
        }
    }
    // empty grids launch nothing
    dp.groups[1] = 0;
    CHECK(fb->pipe_dispatch(fb, sc, dp), "%s empty grid", name);
    fb->hw_wait_idle(fb);
    CHECK(g.grids.size() == grids0 + 1, "%s empty grid launched", name);

    fb->pipe_shader_destroy(fb, hc);
    fb->pipe_shader_destroy(fb, hf);
    fb->pipe_shader_destroy(fb, hv);
}
