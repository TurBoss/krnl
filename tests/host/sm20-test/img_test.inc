// ---- storage images: SM20 code on the simulator (block-linear slots) against the interpreter on gpu::sw ----
// linear images. The slots and c[0] info come from the driver's img_slot(); the test lays textures out with
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// its own envytools block-linear formula (3D blocks included), so the shader's 3D retiling is checked by it.
// SUST.P conversions are emulated with the gpu::sw pack of the slot's rt format.

namespace imgt {

using abi::PipeFmt;
using PT = abi::PipeTexTarget;
namespace P = gpu::pipe;
namespace sw = gpu::sw;

template <PipeFmt F> sw::FmtOps ops_of() {
    sw::FmtOps o;
    o.bytes = sw::Px<F>::kBytes;
    if constexpr (sw::px_int<F>()) o.unpack_i = sw::Px<F>::unpack_i, o.pack_i = sw::Px<F>::pack_i;
    else o.unpack = sw::Px<F>::unpack, o.pack = sw::Px<F>::pack;
    return o;
}
static bool fmt_ops(PipeFmt f, sw::FmtOps& o) {
    switch (f) {
#define IMGT_FMT(n)                                                                                                    \
    case PipeFmt::n: o = ops_of<PipeFmt::n>(); return true;
        SW_COLOR_FORMATS(IMGT_FMT)
#undef IMGT_FMT
    default: return false;
    }
}

static PipeFmt g_rt[256]; // rt format -> a PipeFmt with it
static void rt_table() {
    for (uint32_t f = 1; f < uint32_t(PipeFmt::kCount); ++f) {
        const uint8_t r = fb::nv::g80::rt_fmt(PipeFmt(f));
        if (r && g_rt[r] == PipeFmt::kNone) g_rt[r] = PipeFmt(f);
    }
    // the slot raw formats of load-only images
    for (uint8_t r : {0xf6, 0xf1, 0xe4, 0xcd, 0xc2}) CHECK(g_rt[r] != PipeFmt::kNone, "rt %02x without a format", r);
}
static unsigned rt_bytes(uint32_t rt) { return g_rt[rt & 0xff] == PipeFmt::kNone ? 0 : P::fmt_info(g_rt[rt & 0xff]).bytes; }
static void rt_pack(uint32_t rt, const uint32_t v[4], uint8_t* p) {
    sw::FmtOps o;
    if (!fmt_ops(g_rt[rt & 0xff], o)) return;
    if (o.pack_i) return o.pack_i(v, p);
    float f[4];
    for (int c = 0; c < 4; ++c) f[c] = F(v[c]);
    o.pack(f, p);
}

struct Tex {
    PipeFmt fmt;
    PT target;
    uint32_t w, h, d, levels;
};
struct View {
    TexTarget tt;
    uint32_t level = 0, first_layer = 0, layers = 0;
    bool slice = false;
};

static P::Texture texture(const Tex& t, const View& v, uint64_t vram, uint64_t size) {
    P::Texture x;
    x.fmt = t.fmt, x.target = t.target, x.width = t.w, x.height = t.h, x.depth = t.d, x.levels = t.levels;
    x.first_layer = v.first_layer, x.layers = v.layers, x.mem = {vram, size};
    return x;
}

// Coordinate extents of a view (texels, rows, layers / slices) and which coordinate the layer is
struct Ext {
    uint32_t n[3];
    bool y, z;
};
static Ext extents(const Tex& t, const View& v) {
    const uint32_t w = fb::nvf::mip(t.w, v.level), h = fb::nvf::mip(t.h, v.level);
    const uint32_t l = t.target == PT::k3D ? (v.slice ? 1 : fb::nvf::mip(t.d, v.level)) : v.layers ? v.layers : t.d - v.first_layer;
    switch (v.tt) {
    case TexTarget::k1D: case TexTarget::kBuffer: return {{w, 1, 1}, false, false};
    case TexTarget::k1DArray: return {{w, 1, l}, false, true};
    case TexTarget::k2D: case TexTarget::kRect: return {{w, h, 1}, true, false};
    default: return {{w, h, l}, true, true};
    }
}

// Byte offset of texel (x, y, layer) in the gpu::sw linear layout (sw_compute init_image / texel)
static uint64_t lin_off(const P::Texture& t, const View& v, uint32_t x, uint32_t y, uint32_t z) {
    if (t.target == PT::kBuffer) return uint64_t(x) * P::fmt_info(t.fmt).bytes;
    const bool is3d = t.target == PT::k3D;
    const uint32_t bytes = P::fmt_info(t.fmt).bytes, w = fb::nvf::mip(t.width, v.level);
    return P::linear_offset(t, v.level, is3d && !v.slice ? 0 : t.first_layer) + z * P::level_bytes(t.fmt, t.width, t.height, v.level) +
           uint64_t(y) * w * bytes + uint64_t(x) * bytes;
}

// Byte offset in the block-linear texture (envytools g80-surface pseudocode, GF100 GOB 64 x 8)
static uint64_t bl_off(const P::Texture& t, const View& v, uint32_t x, uint32_t y, uint32_t z) {
    if (t.target == PT::kBuffer) return uint64_t(x) * P::fmt_info(t.fmt).bytes; // buffers stay linear
    fb::nvf::Level lv;
    const fb::nvf::Layout ly = fb::nvf::tex_layout(t, v.level, &lv);
    uint64_t base = lv.off;
    uint32_t zs = 0;
    if (ly.l3d) zs = v.slice ? t.first_layer : z;
    else base += uint64_t(t.first_layer + z) * ly.layer_stride;
    const uint32_t ty = (lv.tile >> 4) & 0xf, tz = (lv.tile >> 8) & 0xf, bh = 8u << ty, bd = 1u << tz;
    const uint64_t xb = uint64_t(x) * ly.cpp, bx = lv.pitch / 64, by = (lv.nby + bh - 1) / bh;
    const uint64_t block = xb / 64 + (y / bh) * bx + (zs / bd) * bx * by;
    const uint64_t gob = (y % bh) / 8 + (zs % bd) * (bh / 8);
    return base + block * (512ull << (ty + tz)) + gob * 512 + xb % 64 + (y % 8) * 64;
}

enum class Mode { kCopy, kLoad, kStore, kAtom };

// One thread per coordinate in [-1, size] on every axis, four lanes striding: copy loads image 0, stores it to
// image 1 and writes the loaded vec4 to buffer 0; store writes values made from the index; atomics on image 1
static Module module(TexTarget tt, const Ext& e, Mode mode, ir::TexRet ret, ir::AtomOp aop, const float* tie) {
    Module m;
    m.stage = Stage::kCompute;
    m.local_size[0] = 4;
    m.sbuf(0, true);
    if (mode == Mode::kCopy || mode == Mode::kLoad) m.image(0, tt, ret, false);
    if (mode != Mode::kLoad) m.image(1, tt, ret, true);
    const uint32_t li = m.input(Sem::kLocalIndex, 0, Interp::kSmooth, 1);
    const uint32_t i = m.temp(), c = m.temp(), t = m.temp(), v = m.temp(), a = m.temp();
    const uint32_t nx = e.n[0] + 2, ny = e.y ? e.n[1] + 2 : 1, nz = e.z ? e.n[2] + 2 : 1;
    auto K = [&](uint32_t x) { return ir::msrc(m.imm_u(x, 0, 0, 0), ir::swz_rep(0)); };
    auto R = [&](uint32_t r, uint8_t comp) { return ir::rsrc(r, ir::swz_rep(comp)); };
    m.emit(Op::kMov, ir::rdst(i, 1), ir::isrc(li, ir::swz_rep(0)));
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t, 1), R(i, 0), K(nx * ny * nz));
    m.emit(Op::kIf, {}, R(t, 0));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kUMod, ir::rdst(c, 1), R(i, 0), K(nx));
    m.emit(Op::kUDiv, ir::rdst(t, 2), R(i, 0), K(nx));
    m.emit(Op::kUMod, ir::rdst(c, 2), R(t, 1), K(ny));
    m.emit(Op::kUDiv, ir::rdst(c, 4), R(t, 1), K(ny));
    m.emit(Op::kISub, ir::rdst(c, 0x7), ir::rsrc(c), K(1)); // from -1
    if (mode == Mode::kAtom) m.emit(Op::kUShr, ir::rdst(c, 1), R(c, 0), K(1)); // pairs of threads share a texel
    const ir::Src crd = ir::rsrc(c, tt == TexTarget::k1DArray ? ir::swz(0, 2, 2, 2) : ir::kSwzId);
    m.emit(Op::kShl, ir::rdst(a, 1), R(i, 0), K(4));
    if (mode == Mode::kCopy || mode == Mode::kLoad) {
        ir::Inst& ld = m.emit(Op::kLdImg, ir::rdst(v), crd);
        ld.unit = 0, ld.target = tt;
    } else if (tie) { // (i + 0.5) * tie + tie[4..7]: next to the rounding ties of unorm / snorm stores
        m.emit(Op::kU2F, ir::rdst(v), R(i, 0));
        m.emit(Op::kAdd, ir::rdst(v), ir::rsrc(v), ir::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
        m.emit(Op::kMul, ir::rdst(v), ir::rsrc(v), ir::msrc(m.imm_f(tie[0], tie[1], tie[2], tie[3])));
        m.emit(Op::kAdd, ir::rdst(v), ir::rsrc(v), ir::msrc(m.imm_f(tie[4], tie[5], tie[6], tie[7])));
    } else if (ret == ir::TexRet::kFloat) { // about -1.5 .. 2.5, exact products and sums (FMA or not)
        m.emit(Op::kU2F, ir::rdst(v), R(i, 0));
        m.emit(Op::kMad, ir::rdst(v), ir::rsrc(v), ir::msrc(m.imm_f(0.015625f, 0.0234375f, -0.01953125f, 0.0078125f)),
               ir::msrc(m.imm_f(-1.5f, -0.75f, 2.5f, 0.125f)));
    } else { // wrapping and negative integers
        m.emit(Op::kIMul, ir::rdst(v), R(i, 0), ir::msrc(m.imm_u(37, 4099, 0x10001, 0x7fff0001)));
        m.emit(Op::kISub, ir::rdst(v), ir::rsrc(v), ir::msrc(m.imm_u(300, 70000, 5, 9)));
    }
    if (mode == Mode::kAtom) {
        ir::Inst& at = m.emit(Op::kAtomImg, ir::rdst(t, 1), crd, R(v, 0), K(0x1234));
        at.unit = 1, at.target = tt, at.atom = aop;
        m.emit(Op::kMov, ir::rdst(v, 1), R(t, 0));
    }
    if (mode != Mode::kLoad && mode != Mode::kAtom) {
        ir::Dst d;
        d.mask = 0xf;
        ir::Inst& st = m.emit(Op::kStImg, d, crd, ir::rsrc(v));
        st.unit = 1, st.target = tt;
    }
    if (mode != Mode::kStore) {
        ir::Dst d;
        d.mask = mode == Mode::kAtom ? 1 : 0xf;
        ir::Inst& sg = m.emit(Op::kStG, d, R(a, 0), ir::rsrc(v));
        sg.unit = 0;
    }
    m.emit(Op::kIAdd, ir::rdst(i, 1), R(i, 0), K(4));
    m.emit(Op::kEndLoop);
    return m;
}

// Image 0 texel data: random bytes, float formats packed from random finite values
static void fill(Rng& r, PipeFmt f, uint8_t* p, uint64_t n) {
    const fb::nv::ImgFmt d = fb::nv::img_fmt(f);
    sw::FmtOps o;
    const uint32_t b = P::fmt_info(f).bytes;
    for (uint64_t k = 0; k + b <= n; k += b) {
        if (d.kind == fb::nv::kImgFloat && fmt_ops(f, o) && o.pack) {
            float v[4];
            for (float& x : v) x = float(int32_t(r.next() % 4001) - 2000) / 997.0f;
            o.pack(v, p + k);
        } else {
            for (uint32_t q = 0; q < b; ++q) p[k + q] = uint8_t(r.next());
        }
    }
}

struct Case {
    const char* name;
    Tex tex;
    View view;
    Mode mode = Mode::kCopy;
    ir::AtomOp aop = ir::AtomOp::kAdd;
    bool unbound = false; // image 0 / 1 not bound
    float tie[8] = {};    // stores: scale and offset per component of the tie values
};

// global: the shader addresses and converts the texels itself (Sm20Options::img_global) instead of the slots
static void run_path(const Case& kc, bool global) {
    char nm[96];
    std::snprintf(nm, sizeof(nm), "%s%s", kc.name, global ? "_g" : "");
    Case k = kc;
    k.name = nm;
    const fb::nv::ImgFmt id = fb::nv::img_fmt(k.tex.fmt);
    const ir::TexRet ret = id.kind == fb::nv::kImgUint ? ir::TexRet::kUint : id.kind == fb::nv::kImgSint ? ir::TexRet::kInt : ir::TexRet::kFloat;
    P::Texture probe = texture(k.tex, k.view, 0, 0);
    const Ext e = extents(k.tex, k.view);
    const Module m = module(k.view.tt, e, k.mode, ret, k.aop, k.tie[0] != 0.0f ? k.tie : nullptr);
    const char* err = nullptr;
    if (!ir::validate(m, &err)) {
        CHECK(false, "%s: invalid module: %s", k.name, err);
        return;
    }
    const uint32_t nthreads = (e.n[0] + 2) * (e.y ? e.n[1] + 2 : 1) * (e.z ? e.n[2] + 2 : 1);
    const uint64_t buf_bytes = uint64_t(nthreads) * 16;

    // IR side: buffer 0, then texture 0 and 1 in the linear layout
    const bool tbuf = k.tex.target == PT::kBuffer;
    const uint64_t lsize = tbuf ? uint64_t(k.tex.w) * P::fmt_info(k.tex.fmt).bytes
                                : P::linear_size(k.tex.fmt, k.tex.target, k.tex.w, k.tex.h, k.tex.d, k.tex.levels, 1);
    std::vector<uint8_t> vram(buf_bytes + 2 * lsize, 0);
    P::Image img[2];
    for (int u = 0; u < 2; ++u) {
        img[u].tex = texture(k.tex, k.view, buf_bytes + u * lsize, lsize);
        img[u].level = k.view.level, img[u].slice = k.view.slice;
        if (k.unbound) img[u].tex.fmt = PipeFmt::kNone;
    }
    // HW side: buffer, then the two block-linear textures, 4 KiB aligned with canary space between
    const uint64_t bsize = tbuf ? lsize : fb::nvf::tex_layout(probe).size;
    const uint64_t va0 = 0x340000000ull, vbuf = va0;
    uint64_t vt[2];
    vt[0] = fb::nvf::align_up(vbuf + buf_bytes + 64, 0x1000), vt[1] = fb::nvf::align_up(vt[0] + bsize + 64, 0x1000);
    sim::Machine sm;
    sm.compute = true, sm.rt_bytes = rt_bytes, sm.rt_pack = rt_pack;
    sm.global_base = va0;
    sm.global.assign(vt[1] + bsize + 0x1000 - va0, 0xa5);

    Rng rng{0x51ed270b2a6f4c3dull ^ uint64_t(std::strlen(k.name)) * 0x9e3779b97f4a7c15ull};
    std::vector<uint8_t> t0(lsize);
    fill(rng, k.tex.fmt, t0.data(), lsize);
    std::memcpy(&vram[buf_bytes], t0.data(), lsize);
    std::memset(&vram[buf_bytes + lsize], 0x5a, lsize);
    std::memset(&sm.global[vbuf - va0], 0, buf_bytes);
    std::memset(&sm.global[vt[0] - va0], 0x5a, bsize);
    std::memset(&sm.global[vt[1] - va0], 0x5a, bsize);
    const uint32_t bytes = P::fmt_info(k.tex.fmt).bytes;
    // texels of image 0 into the block-linear copy, every level texel of the view
    P::Texture lt = img[0].tex, bt = texture(k.tex, k.view, 0, bsize);
    bt.fmt = lt.fmt = k.tex.fmt;
    auto each = [&](auto fn) {
        for (uint32_t z = 0; z < e.n[2]; ++z)
            for (uint32_t y = 0; y < e.n[1]; ++y)
                for (uint32_t x = 0; x < e.n[0]; ++x) fn(x, y, z);
    };
    each([&](uint32_t x, uint32_t y, uint32_t z) {
        std::memcpy(&sm.global[vt[0] - va0 + bl_off(bt, k.view, x, y, z)], &t0[lin_off(lt, k.view, x, y, z)], bytes);
    });

    // compile for the slots the driver derives
    Sm20Image key[32];
    sm.cbuf[0].assign(kSm20ImgInfo + kSm20ImgInfoStride * kSm20MaxImages, 0);
    const uint32_t cb0[3] = {uint32_t(vbuf), uint32_t(vbuf >> 32), uint32_t(buf_bytes)};
    std::memcpy(&sm.cbuf[0][kSm20BufInfo], cb0, sizeof(cb0));
    uint32_t k_slot = 0;
    for (uint32_t u = 0; u < 2; ++u) {
        bool used = false;
        for (const ir::Image& im : m.images) used |= im.unit == u;
        if (!used) continue;
        fb::nvf::ImgSlot s;
        if (!k.unbound) {
            P::Image bi = img[u];
            bi.tex.mem = {0, bsize};
            CHECK(fb::nvf::img_slot(bi, vt[u], s), "%s: img_slot %u", k.name, u);
            key[u] = s.key;
            sm.surf[k_slot] = {uint64_t(s.words[0]) << 32 | s.words[1], s.words[2], s.words[3], s.words[4], s.words[5]};
            std::memcpy(&sm.cbuf[0][kSm20ImgInfo + kSm20ImgInfoStride * k_slot], s.info, sizeof(s.info));
        }
        ++k_slot;
    }
    Sm20Options o;
    o.images = key, o.img_global = global;
    Sm20Program prog;
    if (!sm20_compile(m, o, prog, &err)) {
        CHECK(false, "%s: compile failed: %s", k.name, err);
        return;
    }
    if (const char* dir = getenv("SM20_DUMP")) {
        char path[512];
        snprintf(path, sizeof(path), "%s/img_%s.bin", dir, k.name);
        if (FILE* f = fopen(path, "wb")) fwrite(prog.code.data(), 4, prog.code.size(), f), fclose(f);
    }
    sm.local_bytes = prog.local_bytes;
    for (unsigned l = 0; l < 4; ++l) sm.tid[l][0] = l;
    sm.ntid[0] = 4;
    const bool ran = sm.run(prog.code.data(), prog.code.size(), 0xf, 1u << 24);
    CHECK(ran, "%s: sim: %s (pc %u, %016llx)", k.name, sm.error ? sm.error : "?", sm.last_pc, (unsigned long long)sm.last);
    if (!ran) return;

    ir::interp::Program* ip = ir::interp::create(m);
    ir::interp::Machine im;
    CHECK(ip && im.bind(ip), "%s: interp bind", k.name);
    if (!ip) return;
    sw::StageMem mem;
    const P::Mem sb = {0, buf_bytes};
    sw::stage_mem_init(mem, im, vram.data(), vram.size(), &sb, 1, img, 2);
    for (unsigned l = 0; l < 4; ++l) im.in(0)->v[0][l] = l;
    im.run(0xf, false);
    ir::interp::destroy(ip);

    // buffer 0: loaded texels / atomic results
    const bool flt = ret == ir::TexRet::kFloat;
    const float rel = id.srgb ? 2e-3f : 4e-7f;
    unsigned bad = 0;
    if (k.mode != Mode::kStore)
        for (uint64_t w = 0; w < buf_bytes / 4; ++w) {
            uint32_t a, b;
            std::memcpy(&a, &vram[4 * w], 4);
            std::memcpy(&b, &sm.global[vbuf - va0 + 4 * w], 4);
            if (!close_bits(a, b, rel, !flt || k.mode == Mode::kAtom) && bad++ < 6)
                std::printf("  %s: buffer word %llu (thread %llu .%c): ir %08x hw %08x\n", k.name, (unsigned long long)w,
                            (unsigned long long)(w / 4), "xyzw"[w % 4], a, b);
        }
    // image 1: every texel of the view; the rest of its memory untouched
    std::vector<uint8_t> hit(bsize, 0);
    if (k.mode != Mode::kLoad && !k.unbound)
        each([&](uint32_t x, uint32_t y, uint32_t z) {
            const uint64_t bo = bl_off(bt, k.view, x, y, z);
            for (uint32_t q = 0; q < bytes; ++q) {
                hit[bo + q] = 1;
                const int a = vram[buf_bytes + lsize + lin_off(lt, k.view, x, y, z) + q], b = sm.global[vt[1] - va0 + bo + q];
                if ((id.srgb ? std::abs(a - b) > 1 : a != b) && bad++ < 6)
                    std::printf("  %s: texel (%u, %u, %u) byte %u: ir %02x hw %02x\n", k.name, x, y, z, q, a, b);
            }
        });
    for (uint64_t q = 0; q < bsize; ++q)
        if (!hit[q] && sm.global[vt[1] - va0 + q] != 0x5a && bad++ < 6)
            std::printf("  %s: image 1 byte %llu outside the view changed\n", k.name, (unsigned long long)q);
    for (uint64_t q = 0; q < sm.global.size(); ++q) {
        const uint64_t a = va0 + q;
        const bool in = (a >= vbuf && a < vbuf + buf_bytes) || (a >= vt[0] && a < vt[0] + bsize) || (a >= vt[1] && a < vt[1] + bsize);
        if (!in && sm.global[q] != 0xa5 && bad++ < 6) std::printf("  %s: canary at %llx\n", k.name, (unsigned long long)a);
    }
    CHECK(!bad, "%s: %u mismatches", k.name, bad);
    std::printf("  img %-28s insns %4u gprs %2u su %6u\n", k.name, prog.insns, prog.gprs, sm.su_ops);
}

static void run(const Case& k) { run_path(k, false), run_path(k, true); }

} // namespace imgt

// Graphics stages: SPH DoesLoadOrStore (bit 26) / DoesGlobalStore (bit 16) of word 0; early tests drop the depth output
static void gfx_storage_sph() {
    auto vs = [](bool store, bool load) {
        Module m;
        m.stage = Stage::kVertex;
        const uint32_t in = m.input(Sem::kGeneric, 0), out = m.output(Sem::kPosition), t = m.temp(), z = m.imm_u(0, 0, 0, 0);
        m.emit(Op::kMov, ir::odst(out), ir::isrc(in));
        if (store || load) m.sbuf(0, store);
        if (load) m.emit(Op::kLdG, ir::rdst(t, 1), ir::msrc(z)).unit = 0;
        if (store) {
            ir::Dst d;
            d.mask = 1;
            m.emit(Op::kStG, d, ir::msrc(z), ir::isrc(in)).unit = 0;
        }
        return m;
    };
    const struct {
        bool st, ld;
        uint32_t want;
    } cases[] = {{false, false, 0}, {false, true, 1u << 26}, {true, false, 1u << 26 | 1u << 16}, {true, true, 1u << 26 | 1u << 16}};
    for (const auto& c : cases) {
        const Module m = vs(c.st, c.ld);
        Sm20Program p;
        const char* err = nullptr;
        CHECK(ir::validate(m, &err) && sm20_compile(m, Sm20Options{}, p, &err), "sph vs: %s", err ? err : "");
        CHECK(!p.code.empty() && (p.code[0] & (1u << 26 | 1u << 16)) == c.want && p.stores == c.st, "sph vs %d %d: %08x", c.st, c.ld,
              p.code.empty() ? 0u : p.code[0]);
    }
    for (bool early : {false, true}) {
        Module m;
        m.stage = Stage::kFragment;
        m.early_depth = early;
        const uint32_t oc = m.output(Sem::kColor, 0), od = m.output(Sem::kDepth), k = m.imm_f(0.25f, 0.5f, 0.75f, 1.0f);
        m.emit(Op::kMov, ir::odst(oc), ir::msrc(k));
        m.emit(Op::kMov, ir::odst(od, 1), ir::msrc(k));
        Sm20Program p;
        const char* err = nullptr;
        CHECK(ir::validate(m, &err) && sm20_compile(m, Sm20Options{}, p, &err), "sph fs: %s", err ? err : "");
        CHECK(p.early_depth == early && p.writes_depth == !early && !!(p.code[19] & 2) == !early, "fs early %d: depth %d", early,
              p.writes_depth);
    }
}

static void cs_images() {
    gfx_storage_sph();
    using imgt::Case;
    using imgt::Mode;
    using PF = abi::PipeFmt;
    using PT = abi::PipeTexTarget;
    imgt::rt_table();
    std::printf("storage images:\n");
    // formats through a 2D level with 32-row blocks: copy (load conversion, SUST.P store) and computed stores
    const struct {
        const char* n;
        PF f;
    } fmts[] = {{"rgba8", PF::kR8G8B8A8Unorm},   {"bgra8", PF::kB8G8R8A8Unorm},    {"rgba8_snorm", PF::kR8G8B8A8Snorm},
                {"rgba8ui", PF::kR8G8B8A8Uint},   {"rgba8i", PF::kR8G8B8A8Sint},    {"r8", PF::kR8Unorm},
                {"rg8_snorm", PF::kR8G8Snorm},    {"r8i", PF::kR8Sint},             {"r16f", PF::kR16Float},
                {"rg16f", PF::kR16G16Float},      {"rgba16f", PF::kR16G16B16A16Float}, {"r32f", PF::kR32Float},
                {"rg32f", PF::kR32G32Float},      {"rgba32f", PF::kR32G32B32A32Float}, {"r32ui", PF::kR32Uint},
                {"rg32i", PF::kR32G32Sint},       {"rgba32ui", PF::kR32G32B32A32Uint}, {"rgba16", PF::kR16G16B16A16Unorm},
                {"rgba16_snorm", PF::kR16G16B16A16Snorm}, {"rg16i", PF::kR16G16Sint}, {"r16ui", PF::kR16Uint},
                {"r11g11b10f", PF::kR11G11B10Float}, {"rgb10a2", PF::kR10G10B10A2Unorm}, {"rgb10a2ui", PF::kR10G10B10A2Uint},
                {"b5g6r5", PF::kB5G6R5Unorm},     {"b5g5r5a1", PF::kB5G5R5A1Unorm}, {"srgba8", PF::kR8G8B8A8Srgb},
                {"sbgra8", PF::kB8G8R8A8Srgb}};
    char name[64];
    for (const auto& f : fmts) {
        std::snprintf(name, sizeof(name), "copy_%s", f.n);
        imgt::run(Case{name, {f.f, PT::k2D, 75, 42, 1, 3}, {TexTarget::k2D, 1}});
        std::snprintf(name, sizeof(name), "store_%s", f.n);
        imgt::run(Case{name, {f.f, PT::k2D, 37, 21, 1, 1}, {TexTarget::k2D}, Mode::kStore});
    }
    // no rt format: loads only
    imgt::run(Case{"load_b4g4r4a4", {PF::kB4G4R4A4Unorm, PT::k2D, 37, 21, 1, 1}, {TexTarget::k2D}, Mode::kLoad});
    // stores next to the rounding ties of normalized formats (scale 1 / max, snorm from -1)
    {
        struct T {
            const char* n;
            PF f;
            float s[4], o;
        } ties[] = {{"tie_rgba8", PF::kR8G8B8A8Unorm, {1 / 255.f, 1 / 255.f, 1 / 255.f, 1 / 255.f}, 0},
                    {"tie_rgb10a2", PF::kR10G10B10A2Unorm, {1 / 1023.f, 1 / 1023.f, 1 / 1023.f, 1 / 3.f}, 0},
                    {"tie_rgba16", PF::kR16G16B16A16Unorm, {1 / 65535.f, 1 / 65535.f, 1 / 65535.f, 1 / 65535.f}, 0},
                    {"tie_b5g6r5", PF::kB5G6R5Unorm, {1 / 31.f, 1 / 63.f, 1 / 31.f, 1.f}, 0},
                    {"tie_b5g5r5a1", PF::kB5G5R5A1Unorm, {1 / 31.f, 1 / 31.f, 1 / 31.f, 1.f}, 0},
                    {"tie_rgba8_snorm", PF::kR8G8B8A8Snorm, {1 / 127.f, 1 / 127.f, 1 / 127.f, 1 / 127.f}, -1},
                    {"tie_rgba16_snorm", PF::kR16G16B16A16Snorm, {1 / 32767.f, 1 / 32767.f, 1 / 32767.f, 1 / 32767.f}, -1},
                    {"tie_srgba8", PF::kR8G8B8A8Srgb, {1 / 255.f, 1 / 255.f, 1 / 255.f, 1 / 255.f}, 0}};
        for (const T& t : ties) {
            Case c{t.n, {t.f, PT::k2D, 37, 21, 1, 1}, {TexTarget::k2D}, Mode::kStore};
            for (int i = 0; i < 4; ++i) c.tie[i] = t.s[i], c.tie[4 + i] = t.o;
            imgt::run(c);
        }
    }
    // the global path packs formats the slots cannot store
    imgt::run_path(Case{"store_b4g4r4a4", {PF::kB4G4R4A4Unorm, PT::k2D, 37, 21, 1, 1}, {TexTarget::k2D}, Mode::kStore}, true);
    // buffer images: always the global path with linear addresses, any format
    imgt::run_path(Case{"buf_copy_rgba8", {PF::kR8G8B8A8Unorm, PT::kBuffer, 77, 1, 1, 1}, {TexTarget::kBuffer}, Mode::kCopy}, false);
    imgt::run_path(Case{"buf_copy_rgba32f", {PF::kR32G32B32A32Float, PT::kBuffer, 19, 1, 1, 1}, {TexTarget::kBuffer}, Mode::kCopy}, false);
    imgt::run_path(Case{"buf_copy_rg16i", {PF::kR16G16Sint, PT::kBuffer, 33, 1, 1, 1}, {TexTarget::kBuffer}, Mode::kCopy}, false);
    imgt::run_path(Case{"buf_load_r8", {PF::kR8Unorm, PT::kBuffer, 41, 1, 1, 1}, {TexTarget::kBuffer}, Mode::kLoad}, false);
    imgt::run_path(Case{"buf_store_b4g4r4a4", {PF::kB4G4R4A4Unorm, PT::kBuffer, 29, 1, 1, 1}, {TexTarget::kBuffer}, Mode::kStore}, false);
    imgt::run_path(Case{"buf_store_r16f", {PF::kR16Float, PT::kBuffer, 29, 1, 1, 1}, {TexTarget::kBuffer}, Mode::kStore}, false);
    imgt::run_path(Case{"buf_atom_r32ui", {PF::kR32Uint, PT::kBuffer, 13, 1, 1, 1}, {TexTarget::kBuffer}, Mode::kAtom, ir::AtomOp::kAdd}, false);
    imgt::run_path(Case{"buf_atom_r32i_cas", {PF::kR32Sint, PT::kBuffer, 13, 1, 1, 1}, {TexTarget::kBuffer}, Mode::kAtom, ir::AtomOp::kCmpXchg}, false);
    imgt::run_path(Case{"copy_b4g4r4a4", {PF::kB4G4R4A4Unorm, PT::k2D, 37, 21, 1, 1}, {TexTarget::k2D}}, true);
    // targets (the IR addresses cube maps as 2D arrays): 1D, 1D array, 2D array from layer 1, cube, cube array view,
    // 3D (Z blocks) at levels 0 and 1, a 2D slice of a 3D texture, rect
    imgt::run(Case{"tgt_1d", {PF::kR32Uint, PT::k1D, 70, 1, 1, 1}, {TexTarget::k1D}});
    imgt::run(Case{"tgt_1d_array", {PF::kR16G16B16A16Float, PT::k1DArray, 33, 1, 4, 1}, {TexTarget::k1DArray, 0, 1, 3}});
    imgt::run(Case{"tgt_2d_array", {PF::kR8G8B8A8Unorm, PT::k2DArray, 19, 11, 5, 2}, {TexTarget::k2DArray, 0, 1, 3}});
    imgt::run(Case{"tgt_2d_array_l1", {PF::kR32G32Float, PT::k2DArray, 19, 70, 3, 3}, {TexTarget::k2DArray, 1}});
    imgt::run(Case{"tgt_cube", {PF::kR32Float, PT::kCube, 8, 8, 6, 1}, {TexTarget::k2DArray}}); // faces as layers
    imgt::run(Case{"tgt_cube_array", {PF::kR8G8B8A8Uint, PT::kCubeArray, 5, 5, 12, 1}, {TexTarget::k2DArray, 0, 6, 6}});
    imgt::run(Case{"tgt_3d", {PF::kR8G8B8A8Unorm, PT::k3D, 13, 17, 5, 1}, {TexTarget::k3D}});
    imgt::run(Case{"tgt_3d_wide", {PF::kR8G8B8A8Unorm, PT::k3D, 45, 9, 6, 1}, {TexTarget::k3D}}); // three GOBs per row
    imgt::run(Case{"tgt_3d_wide_store", {PF::kR16G16Float, PT::k3D, 45, 9, 6, 1}, {TexTarget::k3D}, Mode::kStore});
    imgt::run(Case{"tgt_3d_wide_slice", {PF::kR32Float, PT::k3D, 37, 20, 7, 1}, {TexTarget::k2D, 0, 5, 0, true}});
    imgt::run(Case{"tgt_3d_deep", {PF::kR32Float, PT::k3D, 9, 5, 19, 1}, {TexTarget::k3D}});
    imgt::run(Case{"tgt_3d_l1", {PF::kR16G16B16A16Float, PT::k3D, 26, 34, 11, 2}, {TexTarget::k3D, 1}});
    imgt::run(Case{"tgt_3d_slice", {PF::kR16Float, PT::k3D, 13, 17, 9, 1}, {TexTarget::k2D, 0, 6, 0, true}});
    imgt::run(Case{"tgt_3d_store", {PF::kR10G10B10A2Unorm, PT::k3D, 13, 17, 5, 1}, {TexTarget::k3D}, Mode::kStore});
    imgt::run(Case{"tgt_rect", {PF::kR8Unorm, PT::kRect, 130, 9, 1, 1}, {TexTarget::k2D}});
    // atomics: every op on r32ui / r32i with pairs of threads on one texel, exchange on r32f, others give 0
    using ir::AtomOp;
    const AtomOp ops[] = {AtomOp::kAdd, AtomOp::kIMin, AtomOp::kIMax, AtomOp::kUMin, AtomOp::kUMax,
                          AtomOp::kAnd, AtomOp::kOr, AtomOp::kXor, AtomOp::kXchg, AtomOp::kCmpXchg};
    for (AtomOp op : ops) {
        std::snprintf(name, sizeof(name), "atom_r32ui_%u", unsigned(op));
        imgt::run(Case{name, {PF::kR32Uint, PT::k2D, 11, 7, 1, 1}, {TexTarget::k2D}, Mode::kAtom, op});
        std::snprintf(name, sizeof(name), "atom_r32i_arr_%u", unsigned(op));
        imgt::run(Case{name, {PF::kR32Sint, PT::k2DArray, 6, 5, 3, 1}, {TexTarget::k2DArray}, Mode::kAtom, op});
    }
    imgt::run(Case{"atom_3d_add", {PF::kR32Uint, PT::k3D, 37, 5, 7, 1}, {TexTarget::k3D}, Mode::kAtom, AtomOp::kAdd});
    imgt::run(Case{"atom_r32f_xchg", {PF::kR32Float, PT::k2D, 11, 7, 1, 1}, {TexTarget::k2D}, Mode::kAtom, AtomOp::kXchg});
    imgt::run(Case{"atom_r32f_add", {PF::kR32Float, PT::k2D, 11, 7, 1, 1}, {TexTarget::k2D}, Mode::kAtom, AtomOp::kAdd});
    imgt::run(Case{"atom_rgba8_add", {PF::kR8G8B8A8Uint, PT::k2D, 11, 7, 1, 1}, {TexTarget::k2D}, Mode::kAtom, AtomOp::kAdd});
    // unbound images: loads 0, stores and atomics dropped
    imgt::run(Case{"unbound_copy", {PF::kR8G8B8A8Unorm, PT::k2D, 9, 5, 1, 1}, {TexTarget::k2D}, Mode::kCopy, AtomOp::kAdd, true});
    imgt::run(Case{"unbound_atom", {PF::kR32Uint, PT::k2D, 9, 5, 1, 1}, {TexTarget::k2D}, Mode::kAtom, AtomOp::kAdd, true});
}
