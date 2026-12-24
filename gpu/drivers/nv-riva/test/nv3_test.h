// Host test of the RIVA 128 / 128ZX (NV03) path of nv-riva, included by riva_test.cc: the card, mode setting, notes, the
// vertex slot results of mesa-remeber tools/nv03-3dtest, texture DMA targets, uploads and levels in 15 bit windows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

namespace N3 = fb::riva::nv3;

constexpr uint32_t kVram3 = 8u << 20;
uint32_t g_tex_bus = 0; // textures through the bus window of the aperture

void open_nv3() {
    g_emu3 = emu::Nv3Card{};
    emu::Nv3Card& e = g_emu3;
    e.vga.chipset = 0x03, e.vga.ddc = &g_ddc;
    e.vram.assign(kVram3, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    e.error = e.vga.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    if (const char* v = getenv("RIVA_DBG")) { // scene,x,y
        static std::string scene;
        static int dx, dy;
        char buf[64];
        if (sscanf(v, "%63[^,],%d,%d", buf, &dx, &dy) == 3) scene = std::string("scene ") + buf;
        e.dbg = [](int x, int y) { return x == dx && y == dy && g_where.size() >= scene.size() && g_where.compare(g_where.size() - scene.size(), scene.size(), scene) == 0; };
    }
    // a 128ZX with 8 MB SDRAM at 101 MHz, 13.5 MHz crystal
    e.reg[R::kPmcBoot0 / 4] = 0x00030122, e.reg[N3::kPfbBoot0 / 4] = 0x20, e.reg[R::kPextdevBoot0 / 4] = 0;
    e.reg[R::kPramdacMpll / 4] = 1u << 16 | 180u << 8 | 12;
    R::RivaDev& d = g_riva;
    d = R::RivaDev{}, N3::g_nv3 = N3::Nv3{};
    d.regs = R::kRegs, d.chipset = 0x03, d.vram = N3::nv3_vram_bytes(e.reg[N3::kPfbBoot0 / 4], e.reg[R::kPmcBoot0 / 4]), d.crystal = 13500, d.has_3d = true;
    d.scratch_off = d.cursor_off = d.vram - N3::kRaminReserve - N3::kTexAlign;
    d.base.name = "nv-riva", d.base.pixels = reinterpret_cast<volatile uint32_t*>(e.vram.data());
    d.base.mode_missing = on_missing;
    N3::g_nv3.pramin = R::kRegs + emu::Nv3Card::kBar1 + N3::kPraminBar1, N3::g_nv3.tex_bus = g_tex_bus;
    e.bar1_bus = 0xe0000000;
    N3::nv3_init_card(&d);
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.set_depth(32);
    g_rig.name = card_name(), g_rig.dev = &d.base, g_rig.vram = &e.vram, g_rig.units = 1;
    g_rig.lod_clamps = g_rig.lod_bias = true, g_rig.bias_below = g_rig.bias_above = 16;
    g_rig.mixed_clamps = true, g_rig.stipple4 = false, g_rig.one_env_color = false, g_rig.persp_mip = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal;
    g_rig.color_fmts = {PipeFmt::kB5G5R5A1Unorm};
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    g_rig.second_at = 6 << 20;
    // what the engine has not: bilinear filters of levels it holds stretched (not square, below 4x4), filters between
    // levels, a weighted source over a destination not weighted by its complement, secondary colours, GL_DECAL of textures
    // with alpha
    // One scene in four leaves secondary colours, blend factors and GL_DECAL to the software draws.
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        using F = abi::PipeBlendFactor;
        const bool hw = !one_in(4);
        if (hw) f.frag_flags &= ~abi::kPipeFragColorSum;
        P::Blend& b = st.blend[0];
        if (hw && (b.dst_rgb == F::kOne || b.dst_rgb == b.src_rgb) && (b.src_rgb == F::kSrcAlpha || b.src_rgb == F::kOneMinusSrcAlpha)) b.dst_rgb = b.dst_a = F::kZero;
        P::TexBinding& tb = st.tex[1][0];
        P::Sampler& s = tb.samp;
        if (s.mip == abi::PipeMipFilter::kLinear) s.mip = abi::PipeMipFilter::kNearest;
        bool linear = s.mag == abi::PipeFilter::kLinear || fb::tnl::min_filter(s) == abi::PipeFilter::kLinear;
        const uint32_t top = fb::fixed::log2_floor(std::max(tb.tex.width, 1u));
        if (linear && (tb.tex.width != tb.tex.height || tb.tex.base_level + 2 > top)) s.min = s.mag = abi::PipeFilter::kNearest, linear = false;
        if (linear) tb.tex.max_level = std::min(tb.tex.max_level, top - 2);
        for (abi::PipeWrap& w : s.wrap)
            if (w == abi::PipeWrap::kClamp && linear) w = abi::PipeWrap::kClampToEdge;
        if (hw && f.unit[0].env.op_rgb == static_cast<uint32_t>(PipeEnvOp::kInterpolate) && tb.tex.fmt != PipeFmt::kB5G6R5Unorm) classic_env(f.unit[0].env, kReplaceEnv, 1);
    };
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [] { open_card(); };
    g_rig.finish = [] {
        N3::nv3_wait_idle(dev());
        check(!g_emu3.busy && !g_riva.dead, "%s: engine not idle", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[200];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu PIO words, %lu fills, %lu blits", n(g_emu3.triangles), n(g_emu3.words), n(g_emu3.fills), n(g_emu3.blits));
        return std::string(s);
    };
}

// The VPLL for every clock within 0.5 %, inside the NV03 limits
void test_pll_nv3() {
    uint32_t bad = 0, worst = 0;
    for (const uint32_t crystal : {13500u, 14318u})
        for (uint32_t khz = 20000; khz <= 256000; khz += 250) {
            uint32_t pll = 0;
            const uint32_t got = N3::nv3_vpll(khz, crystal, pll), m = pll & 0xff, n = pll >> 8 & 0xff, p = pll >> 16;
            const uint32_t vco = m ? crystal * n / m : 0, low = crystal == 13500 ? 7 : 8;
            worst = std::max(worst, static_cast<uint32_t>(std::abs(static_cast<int>(got) - static_cast<int>(khz)) * 10000ull / khz));
            bad += !got || vco < 128000 || vco > 256000 || p > 3 || m < low || m > low + 5 || (vco >> p) != got;
        }
    check(!bad && worst <= 50, "NV03 VPLL: %u bad settings, largest error %u/10000", bad, worst);
    check(N3::nv3_vram_bytes(0x20, 0x00030122) == 8u << 20 && N3::nv3_vram_bytes(0x22, 0x00030122) == 4u << 20 && N3::nv3_vram_bytes(0x21, 0x00030122) == 2u << 20 &&
              N3::nv3_vram_bytes(0x22, 0x00030110) == 8u << 20 && N3::nv3_vram_bytes(0x00, 0x00030110) == 8u << 20 && N3::nv3_vram_bytes(0x02, 0x00030110) == 4u << 20 &&
              N3::nv3_vram_bytes(0x01, 0x00030110) == 2u << 20,
          "NV03 memory sizes");
}

// EDID, the extended CRTC registers behind SR06, PFB_CONFIG_0, the PLL and FIFO settings, flips by the CRTC start
void test_display_nv3() {
    open_card();
    g_where = "RIVA 128ZX, display";
    g_ddc = emu::DdcSlave{}, g_ddc.edid = edid_1024x768();
    check(N3::nv3_display_init(&g_riva), "display init");
    fb::FbDev& b = g_riva.base;
    const uint8_t* cr = g_emu3.vga.cr;
    check(b.edid_len == 128 && !memcmp(b.edid_data, g_ddc.edid.data(), 128), "EDID through DDC: %u bytes", static_cast<uint32_t>(b.edid_len));
    check(b.width == 1024 && b.height == 768 && b.depth() == 15, "preferred mode %ux%u depth %u", b.width, b.height, b.depth());
    for (const uint32_t depth : {8u, 15u, 32u}) {
        check(N3::nv3_set_mode(&b, 1024, 768, depth), "mode at depth %u", depth);
        const uint32_t cpp = fb::depth_bpp(depth) / 8, pitch = 1024 * cpp;
        check(b.depth() == depth && b.pitch == pitch && b.fb_bytes == pitch * 768 && g_emu3.vga.sr[6] == 0x57, "depth %u: screen format", depth);
        check(cr[0x13] == (pitch / 8 & 0xff) && cr[0x19] == (pitch / 8 & 0x700) >> 3 && cr[0x28] == (cpp == 4 ? 3 : cpp) && cr[0x1a] == 6, "depth %u: pitch and pixel registers", depth);
        check(cr[0x00] == (1344 / 8 - 5) && cr[0x01] == 1024 / 8 - 1 && cr[0x06] == ((806 - 2) & 0xff) && cr[0x12] == ((768 - 1) & 0xff), "depth %u: CRTC timing", depth);
        check(cr[0x25] == 0 && cr[0x2d] == 0 && cr[0x31] == 0x78, "depth %u: overflow and cursor registers", depth);
        check(g_emu3.reg[N3::kPfbConfig0 / 4] == (32u | std::min(cpp, 3u) << 8 | 0x1000u), "depth %u: PFB_CONFIG_0 %x", depth, g_emu3.reg[N3::kPfbConfig0 / 4]);
        check(g_emu3.reg[R::kPramdacGeneral / 4] == 0x00100100, "depth %u: DAC general %x", depth, g_emu3.reg[R::kPramdacGeneral / 4]);
        uint32_t pll = 0, burst = 0, lwm = 0;
        const uint32_t vclk = N3::nv3_vpll(65000, 13500, pll);
        check(g_emu3.reg[R::kPramdacVpll / 4] == pll && g_emu3.reg[R::kPramdacPllSel / 4] == 0x10010100, "depth %u: VPLL %x", depth, g_emu3.reg[R::kPramdacVpll / 4]);
        const bool arb = N3::nv3_arbitration(vclk, 101250, cpp * 8, burst, lwm);
        check(arb && cr[0x1b] == burst && cr[0x20] == lwm && burst <= 4 && lwm * 8 < 320, "depth %u: FIFO burst %u low water mark %u", depth, cr[0x1b] | cr[0x20] << 8);
        uint32_t pal_bad = 0;
        for (uint32_t i = 0; i < 256; ++i) pal_bad += g_emu3.vga.palette[i] != (depth == 8 ? fb::rgb332_palette(i) : i * 0x010101u);
        check(!pal_bad, "depth %u: %u palette entries", depth, pal_bad);
        if (depth == 8) {
            check(!b.hw_fill_rect(&b, 4096, 1024, 3, 2, 5, 4, 0x5a), "no 8 bit fills");
            continue;
        }
        const uint32_t px = depth == 32 ? 0x123456 : 0x7bcd, want = depth == 32 ? px : px | 0x8000;
        check(b.hw_fill_rect(&b, 4096, 1024, 3, 2, 5, 4, px), "depth %u: fill", depth);
        N3::nv3_wait_idle(&b);
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 12; ++x) {
                uint32_t v = 0;
                memcpy(&v, &g_emu3.vram[4096 + (y * 1024 + x) * cpp], cpp);
                wrong += v != (x >= 3 && x < 8 && y >= 2 && y < 6 ? want : 0u);
            }
        check(!wrong, "depth %u: %u pixels of a fill", depth, wrong);
        std::fill(g_emu3.vram.begin(), g_emu3.vram.begin() + (1 << 20), 0);
    }
    check(!N3::nv3_set_mode(&b, 1024, 768, 16) && !N3::nv3_set_mode(&b, 1024, 768, 24) && b.depth() == 32, "RGB555 only, no packed 24 bit pixels");
    const uint32_t w = 0x123450 >> 2;
    check(N3::nv3_set_scanout(&b, 0x123450, false) && cr[0x0d] == (w & 0xff) && cr[0x0c] == (w >> 8 & 0xff) && (cr[0x19] & 0x1f) == (w >> 16 & 0x1f) &&
              (cr[0x2d] & 0x60) == (w >> 16 & 0x60) && (cr[0x19] & 0xe0) == ((4096 / 8 & 0x700) >> 3) && !N3::nv3_set_scanout(&b, 0x123452, false) && !N3::nv3_set_scanout(&b, 0x600000, false),
          "scanout address");
}

// One triangle into a X1R5G5B5 window: the note and the triangle
void note_nv3(const char* name, const P::Texture* tex, const std::function<void(P::State&, P::Fixed&)>& set) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G5R5A1Unorm, kColorAt), st->zs = window(PipeFmt::kZ16Unorm, g_rig.depth_at);
    plain_env(f->unit[0].env), st->blend[0].enable = true;
    if (tex) {
        f->unit[0].flags = abi::kPipeEnvEnable, st->tex[1][0].tex = *tex;
        P::Sampler& m = st->tex[1][0].samp;
        m.mip = abi::PipeMipFilter::kNone, m.min = m.mag = abi::PipeFilter::kNearest;
    }
    set(*st, *f);
    Triangles tri;
    random_triangles(tri, 1, tex ? 1 : 0, *st, false, false, false);
    g_notes.clear(), g_where = name;
    const uint64_t before = g_emu3.triangles;
    const bool ok = dev()->draw_tris(dev(), *st, tri.b);
    g_rig.finish();
    check(ok && g_notes.size() == 1 && g_notes.count(name) && g_emu3.triangles >= before + 1, "note \"%s\"", name);
    note_in_software(name, *st, tri);
}

void test_notes_nv3() {
    open_card();
    using F = abi::PipeBlendFactor;
    const P::Texture sq = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB5G6R5Unorm, 6, g_rig.tex_at);
    const P::Texture tall = make_texture(PipeTexTarget::k2D, 32, 64, PipeFmt::kB4G4R4A4Unorm, 1, g_rig.tex_at + kTexRoom);
    note_nv3("blend factor", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = F::kSrcAlpha, s.blend[0].dst_rgb = s.blend[0].dst_a = F::kOne; });
    note_nv3("blend equation", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kSubtract; });
    note_nv3("separate alpha blending", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].src_a = F::kZero; });
    note_nv3("logic operation", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].logic = true, s.blend[0].logic_op = abi::PipeLogicOp::kXor; });
    note_nv3("polygon stipple", nullptr, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple; });
    note_nv3("secondary colour", nullptr, [](P::State&, P::Fixed& f) { f.frag_flags = abi::kPipeFragColorSum; });
    note_nv3("stencil", nullptr, [](P::State& s, P::Fixed&) { s.ds.stencil = true; });
    note_nv3("colour mask", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].color_mask = 3; });
    note_nv3("depth buffer of another size than the colour pixels", nullptr, [](P::State& s, P::Fixed&) { s.zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt), s.ds.depth_test = true; });
    note_nv3("texture environment", &sq, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kSubtract); });
    note_nv3("texture environment", &tall, [](P::State&, P::Fixed& f) { classic_env(f.unit[0].env, kDecal, 1); });
    note_nv3("texture border colour", &sq, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToBorder; });
    note_nv3("mirrored repeat", &sq, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kMirroredRepeat; });
    note_nv3("GL_CLAMP with a linear filter", &sq, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClamp, s.tex[1][0].samp.mag = abi::PipeFilter::kLinear; });
    note_nv3("linear filter between levels", &sq, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kLinear; });
    note_nv3("linear filter of a texture that is not square", &tall, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mag = s.tex[1][0].samp.min = abi::PipeFilter::kLinear; });
    printf("notes: %u states drawn in software\n", g_note_software);
}

// --- the probe of tools/nv03-3dtest: a 64x64 X1R5G5B5 target cleared blue, the D3D state of the vendor, records ---
constexpr uint32_t kProbePitch = 128, kRed = 0x7c00, kBlue = 0x001f;
struct Probe {
    uint32_t red = 0, upper = 0, lower = 0, other = 0;
};
void probe_open() {
    open_card();
    N3::nv3_wait_idle(dev());
    for (uint32_t i = 0; i < 64 * 64; ++i) g_emu3.vram[kColorAt + 2 * i] = kBlue & 0xff, g_emu3.vram[kColorAt + 2 * i + 1] = kBlue >> 8;
    R::RivaDev* d = &g_riva;
    N3::nv3_slot(d, N3::kSlotColor, kColorAt, kProbePitch, N3::Nv3Surf::k16);
    N3::nv3_set_clip(d, 0, 0, 64, 64);
    const uint32_t state[6] = {d->scratch_off, 0x22100000, N3::kD3dFilterDefault, 0xffffffff, 0x04081cf0, N3::kAlphaOff};
    for (uint32_t i = 0; i < 6; ++i) N3::nv3_mthd(d, N3::kScD3d, N3::kD3dTexOffset + 4 * i, state[i]);
    N3::g_nv3.d3d_valid = false;
}
// "addr:word[:x,y]": the corners (8,8), (56,8), (8,56) by the record's place in the list
void record(uint32_t at, uint32_t word, uint32_t i, float x = -1, float y = -1, uint32_t color = 0xffff0000) {
    static constexpr float kCorner[3][2] = {{8, 8}, {56, 8}, {8, 56}};
    if (x < 0) x = kCorner[i % 3][0], y = kCorner[i % 3][1];
    const uint32_t r[8] = {word, color, gpu::fmath::bits(x), gpu::fmath::bits(y), gpu::fmath::bits(0.5f), gpu::fmath::bits(1.0f), 0, 0};
    for (uint32_t k = 0; k < 8; ++k) N3::nv3_mthd(&g_riva, N3::kScD3d, N3::d3d_vertex(at) + 4 * k, r[k]);
}
Probe probe_count() {
    g_rig.finish();
    Probe p;
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
            const uint32_t v = g_emu3.vram[kColorAt + y * kProbePitch + 2 * x] | g_emu3.vram[kColorAt + y * kProbePitch + 2 * x + 1] << 8;
            if ((v & 0x7fff) == kRed) ++p.red, p.upper += x > y, p.lower += x < y;
            else if ((v & 0x7fff) != kBlue) ++p.other;
        }
    return p;
}
uint16_t pixel(uint32_t x, uint32_t y) { return static_cast<uint16_t>(g_emu3.vram[kColorAt + y * kProbePitch + 2 * x] | g_emu3.vram[kColorAt + y * kProbePitch + 2 * x + 1] << 8); }

// The records of the vendor burst draw one triangle: 1128 pixel centres of the 48 pixel legs, 552 on each side of the
// diagonal (the model's prediction with pixel centres and top-left edges; nv03-3dtest prints these counts on hardware)
void test_probe_nv3() {
    g_where = "RIVA 128ZX, nv03-3dtest";
    probe_open();
    record(0, 0x000, 0), record(1, 0x001, 1), record(2, 0x102, 2);
    Probe p = probe_count();
    check(p.red == 1128 && p.upper == 552 && p.lower == 552 && !p.other, "%s: vendor burst: %u red, %u above, %u below the diagonal, %u other", g_where.c_str(), p.red,
          p.upper | p.lower << 16, p.other);
    // the slot is the word's, not the address's
    probe_open();
    record(2, 0x000, 0), record(0, 0x001, 1), record(1, 0x102, 2);
    p = probe_count();
    check(p.red == 1128 && !p.other, "%s: slots from the words: %u red", g_where.c_str(), p.red);
    // words that name a slot twice only store
    probe_open();
    record(0, 0x000, 0), record(1, 0x011, 1), record(2, 0x222, 2), record(3, 0x110, 0);
    p = probe_count();
    check(!p.red && !p.other && g_emu3.triangles == 0, "%s: degenerate words draw %u pixels", g_where.c_str(), p.red + p.other);
    // records from 0x10a0 on are dropped; the slots keep what they had across a draw
    probe_open();
    record(0, 0x000, 0), record(1, 0x001, 1), record(2, 0x102, 2);
    probe_count();
    for (uint32_t i = 0; i < 64 * 64; ++i) g_emu3.vram[kColorAt + 2 * i] = kBlue & 0xff, g_emu3.vram[kColorAt + 2 * i + 1] = 0;
    record(5, 0x102, 0, 60, 60), record(6, 0x102, 0, 60, 60);
    p = probe_count();
    check(!p.red && g_emu3.dropped == 16 && g_emu3.slot[2][2] == gpu::fmath::bits(8.0f), "%s: records at 0x10a0 and 0x10c0: %u pixels, %lu words dropped", g_where.c_str(), p.red,
          static_cast<uint32_t>(g_emu3.dropped));
    record(2, 0x102, 2);
    p = probe_count();
    check(p.red == 1128, "%s: slots 0 and 1 kept: %u red", g_where.c_str(), p.red);
    // fog byte: 0 none, 0xff the fog colour, 0x80 half way
    for (const uint32_t fog : {0x00u, 0x80u, 0xffu}) {
        probe_open();
        N3::nv3_mthd(&g_riva, N3::kScD3d, N3::kD3dFogColor, 0xff00ff00);
        record(0, fog << 24 | 0x000, 0), record(1, fog << 24 | 0x001, 1), record(2, fog << 24 | 0x102, 2);
        probe_count();
        const uint32_t v = pixel(12, 12) & 0x7fff, want = fog == 0 ? kRed : fog == 0xff ? 0x03e0u : 15u << 10 | 16u << 5;
        check(v == want, "%s: fog byte %x: pixel %x", g_where.c_str(), fog, v);
    }
    // a triangle without area traps in PGRAPH
    probe_open();
    g_emu3.expect_trap = true;
    record(0, 0x000, 0, 8, 8), record(1, 0x001, 0, 20, 20), record(2, 0x102, 0, 40, 40);
    p = probe_count();
    check(g_emu3.traps == 1 && (g_emu3.reg[N3::kGrIntr / 4] & 1) && !p.red, "%s: zero area trap", g_where.c_str());
    g_emu3.expect_trap = false;
}

// Textures through DMA target 0 with video memory offsets, through target 2 with the bus addresses of the aperture,
// and target 2 with video memory offsets, which reads system memory (cont13 on hardware)
void test_dma_nv3() {
    g_where = "RIVA 128ZX, texture DMA";
    for (const uint32_t bus : {0u, 0xe0000000u}) {
        g_tex_bus = bus;
        probe_open();
        record(0, 0x000, 0), record(1, 0x001, 1), record(2, 0x102, 2);
        const Probe p = probe_count();
        check(p.red == 1128 && !g_emu3.sys_fetches, "%s: target %u: %u red, %lu reads of system memory", g_where.c_str(), bus ? 2 : 0, p.red, static_cast<uint32_t>(g_emu3.sys_fetches));
    }
    g_tex_bus = 0;
    probe_open();
    N3::nv3_inst_w(&g_riva, N3::kDmaVram, N3::kDmaPciDw0);
    record(0, 0x000, 0), record(1, 0x001, 1), record(2, 0x102, 2);
    const Probe p = probe_count();
    check(!p.red && g_emu3.sys_fetches && (pixel(12, 12) & 0x7fff) == 0, "%s: target 2 with offsets: %u red, %lu reads of system memory", g_where.c_str(), p.red,
          static_cast<uint32_t>(g_emu3.sys_fetches));
}

// --- textures in 15 bit windows ---
void test_upload_nv3() {
    g_rig.open();
    g_where = g_rig.name + ", upload";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G5R5A1Unorm, kColorAt);
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    P::TexBinding& b = st->tex[1][0];
    b.tex = make_texture(PipeTexTarget::k2D, 8, 8, PipeFmt::kB5G5R5A1Unorm, 1, g_rig.tex_at), b.samp.mip = abi::PipeMipFilter::kNone;
    Triangles tri;
    random_triangles(tri, 1, 1, *st, false, false, false);
    const float at[3][2] = {{-1, -1}, {3 * kW, -1}, {-1, 3 * kH}};
    for (uint32_t i = 0; i < 3; ++i) memcpy(&tri.data[i * tri.b.stride], at[i], 8);
    for (uint32_t i = 0; i < 4; ++i) {
        const std::vector<uint16_t> px(64, static_cast<uint16_t>(rnd(0x10000)));
        const bool ok = dev()->pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 8, 8, px.data()) && dev()->draw_tris(dev(), *st, tri.b);
        g_rig.finish();
        uint32_t bad = 0;
        for (const uint32_t v : pixels(st->color[0], true)) bad += (v & 0x7fff) != (px[0] & 0x7fffu);
        check(ok && !bad, "%s %u: %u pixels", g_where.c_str(), i, bad);
    }
}

uint32_t level_differs_nv3(const P::TexBinding& b, uint32_t level, float w, float h, uint32_t tolerance) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    *f = {};
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G5R5A1Unorm, kColorAt), st->tex[1][0] = b;
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    float tc[4][3] = {};
    corners(b.tex, level, 0, tc);
    std::vector<float> data;
    quad(data, 1, 0, w, h, 0, ~0u, tc);
    fb::tnl::Batch tri;
    tri.data = data.data(), tri.verts = 6, tri.stride = 10, tri.units = 1;
    g_notes.clear();
    check(dev()->draw_tris(dev(), *st, tri), "%s: draw", g_where.c_str());
    on_reference(*st, nullptr, &tri);
    g_rig.finish();
    check(g_notes.empty(), "%s: notes", g_where.c_str());
    const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < static_cast<uint32_t>(h); ++y)
        for (uint32_t x = 0; x < static_cast<uint32_t>(w); ++x) bad += distance(PipeFmt::kB5G5R5A1Unorm, hw[y * kW + x], sw[y * kW + x]) > tolerance;
    return bad;
}

// Every level one to one: in its square, the shorter side's texels repeated, levels below 4x4 too
void test_levels_nv3() {
    g_rig.open();
    struct Kind {
        PipeTexTarget target;
        uint32_t w, h;
    };
    static constexpr Kind kKinds[] = {{PipeTexTarget::k2D, 128, 32}, {PipeTexTarget::k2D, 16, 64}, {PipeTexTarget::k2D, 1, 8}, {PipeTexTarget::k2D, 64, 64}, {PipeTexTarget::k1D, 64, 1}};
    for (const Kind& k : kKinds)
        for (const PipeFmt fmt : {PipeFmt::kB5G6R5Unorm, PipeFmt::kB5G5R5A1Unorm, PipeFmt::kB4G4R4A4Unorm})
            for (const abi::PipeWrap wrap : {abi::PipeWrap::kRepeat, abi::PipeWrap::kClampToEdge}) {
                uint32_t levels = 1;
                while (std::max(k.w, k.h) >> levels) ++levels;
                const P::Texture t = make_texture(k.target, k.w, k.h, fmt, levels, g_rig.tex_at);
                for (uint32_t level = 0; level < t.levels; ++level) {
                    P::TexBinding b;
                    b.tex = t, b.tex.base_level = level, b.samp.mip = abi::PipeMipFilter::kNone, b.samp.mag = b.samp.min = abi::PipeFilter::kNearest;
                    b.samp.wrap[0] = b.samp.wrap[1] = wrap;
                    g_where = g_rig.name + ", levels";
                    const uint32_t bad = level_differs_nv3(b, level, static_cast<float>(std::max(k.w >> level, 1u)), static_cast<float>(std::max(k.h >> level, 1u)), 9);
                    if (!check(!bad, "%s: target %u %ux%u format %u wrap %u level %u: %u pixels differ", g_rig.name.c_str(), static_cast<uint32_t>(k.target), k.w, k.h,
                               static_cast<uint32_t>(fmt), static_cast<uint32_t>(wrap), level, bad))
                        return;
                }
            }
}

// With a level of detail of 0 at most, smaller pictures come from level 0 with the filter for magnification
void test_max_lod_nv3() {
    g_rig.open(), g_where = g_rig.name + ", largest level of detail 0";
    P::TexBinding b;
    b.tex = make_texture(PipeTexTarget::k2D, 16, 16, PipeFmt::kB5G6R5Unorm, 5, g_rig.tex_at);
    b.samp.max_lod = 0;
    for (uint32_t mip = 0; mip < 2; ++mip)
        for (const bool linear : {false, true}) {
            b.samp.mip = static_cast<abi::PipeMipFilter>(mip);
            b.samp.mag = linear ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest, b.samp.min = linear ? abi::PipeFilter::kNearest : abi::PipeFilter::kLinear;
            const uint32_t bad = level_differs_nv3(b, 0, 7.25f, 5.25f, 9);
            check(!bad && g_notes.empty(), "%s: mipmap filter %u, linear %d: %u pixels differ", g_where.c_str(), mip, linear, bad);
        }
}
