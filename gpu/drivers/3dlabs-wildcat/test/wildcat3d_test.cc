// Host test of the Wildcat II 3D hooks: the GA stream and rasteriser packets the driver sends to the card model give the
// picture the software pipe draws from the same state and triangles; the clear packets and the GA context against the
// vendor's (tools/wildcat2/wcgl3d.py traces of wcgdd.dll and the ICD)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/3dlabs-wildcat/wildcat_hw.cc"
#include "drivers/3dlabs-wildcat/wildcat_engine.cc"
#include "drivers/3dlabs-wildcat/wildcat_3d.cc"
#include "drivers/3dlabs-wildcat/driver.cc"
#include "drivers/3dlabs-wildcat/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include <fstream>
#include <sstream>

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Wildcat g_wc;
static std::vector<uint8_t> g_aperture;

namespace fb::wildcat {
uint8_t r8(uintptr_t, uintptr_t off) { return g_wc.read8(static_cast<uint32_t>(off)); }
uint32_t r32(uintptr_t, uintptr_t off) { return g_wc.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_wc.write(static_cast<uint32_t>(off), v); }

namespace {
uint32_t m_rd(Hw&, uint32_t off) { return g_wc.read(off); }
void m_wr(Hw&, uint32_t off, uint32_t v) { g_wc.write(off, v); }
uint8_t m_rd8(Hw&, uint32_t off) { return g_wc.read8(off); }
void m_udelay(Hw&, uint32_t) {}
void m_cfg_wr(Hw&, uint32_t, uint32_t) {}
void m_log(Hw&, const char* msg, uint32_t a, uint32_t b) { fprintf(stderr, "wildcat: %s %x %x\n", msg, a, b); }
constexpr HwOps kModelOps = {m_rd, m_wr, m_rd8, m_udelay, m_cfg_wr, m_log};
} // namespace

void hw_bind(Dev& d) {
    d.hw.ops = &kModelOps;
    d.hw.priv = &d;
}
void udelay(Dev&, uint32_t) {}
void note(Dev&, const char* msg, uint32_t v) { fprintf(stderr, "wildcat: %s %u\n", msg, v); }
} // namespace fb::wildcat

namespace {

using fb::wildcat::Dev;

Dev g_d;
constexpr uint32_t kTexBytes = 16u << 20, kScreenW = 640, kScreenH = 400;
std::string g_traces;

// A TCAT image with a resident segment of n 256 bit words
std::vector<uint8_t> tcat(uint32_t n) {
    std::vector<uint8_t> v(16 + 16 + size_t{n} * 32);
    auto put = [&](size_t at, uint32_t x) { memcpy(v.data() + at, &x, 4); };
    memcpy(v.data(), "TCAT", 4);
    put(12, 1 << 8 | 1);
    put(16, 0), put(24, 0x100), put(28, n);
    for (uint32_t i = 0; i < 8 * n; ++i) put(32 + 4 * i, i * 0x01010101u);
    return v;
}

// A monitor with the one detailed timing 640x400 at 85 Hz (DMT, 31.5 MHz): small screens keep the reference's
// depth window below the textures at kTexAt
std::vector<uint8_t> edid_640x400() {
    std::vector<uint8_t> e(128, 0);
    const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(e.data(), hdr, 8);
    e[18] = 1, e[19] = 3, e[20] = 0x0e, e[24] = 0x0a;
    const uint32_t clk = 3150, ha = 640, hb = 192, va = 400, vb = 45, hso = 32, hsw = 64, vso = 1, vsw = 3;
    uint8_t* d = e.data() + 54;
    d[0] = clk & 0xff, d[1] = clk >> 8, d[2] = ha & 0xff, d[3] = hb & 0xff, d[4] = (ha >> 8) << 4 | hb >> 8;
    d[5] = va & 0xff, d[6] = vb & 0xff, d[7] = (va >> 8) << 4 | vb >> 8, d[8] = hso, d[9] = hsw, d[10] = vso << 4 | vsw;
    d[17] = 0x1a;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum += e[i];
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}
emu::DdcSlave g_mon;

// A running board of one unit, 128 planes, 32 MiB frame buffer and 16 MiB texture memory with the W2K microcode build
void open_card(uint32_t ucode_words = fb::wildcat::kUcodeW2k0505) {
    g_aperture.assign(size_t{32} << 20, 0);
    g_wc = emu::Wildcat{};
    g_wc.aperture = &g_aperture;
    g_wc.texmem.assign(kTexBytes / 4, 0x5a5a5a5a);
    g_wc.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    uint8_t* b = g_wc.cfg;
    b[0x04] = 0x11, b[0x05] = 1, b[0x06] = 66, b[0x07] = 100, b[0x12] = 100, b[0x13] = 100, b[0x18] = 50, b[0x21] = 0x08;
    b[0x37] = 5 << 3, b[0x30] = 2;
    g_mon = {}, g_mon.edid = edid_640x400(), g_wc.ddc = &g_mon;
    g_wc.unit_reg[0][fb::wildcat::kDispSync] = 1;
    g_wc.unit_reg[0][fb::wildcat::kDispCfg] = 0x1a0a0099;
    std::fill(g_vram.begin(), g_vram.end(), 0);

    Dev& d = g_d;
    d = Dev{};
    d.regs = 0x10000000, d.vram = g_aperture.data(), d.vram_size = g_aperture.size(), d.vram_bus = g_wc.bus;
    d.base.name = "3dlabs-wildcat2", d.base.mode_missing = on_missing;
    fb::wildcat::hw_bind(d);
    d.fw_running = fb::wildcat::hw_running(d.hw);
    check(d.fw_running && fb::wildcat::cfg_decode(d.hw) && d.hw.cfg.memsize == kTexBytes, "board configuration");
    const std::vector<uint8_t> img = tcat(ucode_words);
    check(fb::wildcat::ucode_load(d, img.data(), img.size()), "microcode");
    d.ucode = fb::wildcat::engine_init(d);
    fb::wildcat::init_display(d);
    check(fb::wildcat::start_display(d) && d.edid.valid, "EDID");
    check(d.base.hw_set_mode(&d.base, kScreenW, kScreenH, 32), "mode %ux%u", kScreenW, kScreenH);
    // texture memory where make_texture puts textures, as gpu-srv's GPU-only heap does at 4 GiB
    if (d.base.high_write) d.base.high_start = kTexAt, d.base.high_end = kTexAt + kTexBytes;

    g_rig.name = "Wildcat II", g_rig.dev = &d.base, g_rig.vram = &g_aperture, g_rig.units = 1;
    g_rig.caps = {};
    if (d.base.pipe_caps) d.base.pipe_caps(&d.base, g_rig.caps);
    g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm};
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ24UnormS8Uint; };
    g_rig.bias_below = g_rig.bias_above = 16;
    g_rig.mixed_clamps = true;
    // RGB, RGBA and alpha textures with MODULATE, REPLACE, DECAL and BLEND
    g_rig.classics = 0;
    for (uint32_t c = 0; c < kClassics; ++c) {
        abi::PipeTexEnv e{};
        classic_env(e, static_cast<Classic>(c), 1);
        uint32_t f = 0;
        g_rig.classics |= (fb::wildcat::env_word(e, f) != 0) << c;
    }
    // the screen windows of the layout: colour in screen B (back), depth in the depth window
    g_rig.place = [](P::Surface& s) {
        const Dev& d = g_d;
        s.pitch = d.layout.pitch * 4;
        if (P::fmt_info(s.fmt).kind == P::kDepth) {
            s.mem = {2 * uint64_t{d.window}, uint64_t{s.pitch} * s.height};
            s.driver_zs = d.base.pipe_zs_size && d.base.pipe_zs_size(dev(), s.fmt, s.width, s.height, s.pitch);
        } else {
            s.mem = {d.window, uint64_t{s.pitch} * s.height};
        }
    };
    // what the card draws without notes: no fog, no colour sum, one-sided stencil (wrapping operations saturate, noted)
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        f.fog = abi::PipeFog::kOff, f.frag_flags = 0;
        st.ds.back = st.ds.front;
        P::Blend& b = st.blend[0];
        b.eq_a = b.eq_rgb;
    };
    g_rig.open = [] { open_card(); };
    g_rig.finish = [] { g_d.base.hw_wait_idle(&g_d.base); };
    g_rig.counts = [] {
        char s[160];
        snprintf(s, sizeof(s), "%lu triangles, %lu pixels, %lu uploads, %lu texture reads, %lu binds, %u fills", static_cast<unsigned long>(g_wc.triangles),
                 static_cast<unsigned long>(g_wc.pixels), static_cast<unsigned long>(g_wc.uploads), static_cast<unsigned long>(g_wc.tex_reads),
                 static_cast<unsigned long>(g_wc.binds), g_wc.fills);
        return std::string(s);
    };
}

// --- against the vendor ---

// "nnn: w w w w w w w w" rows of a dump, words in order
std::vector<uint32_t> dump_words(const std::string& path) {
    std::vector<uint32_t> v;
    std::ifstream f(path);
    for (std::string l; std::getline(f, l);) {
        const size_t c = l.find(": ");
        if (c == std::string::npos || c > 4) continue;
        std::istringstream in(l.substr(c + 2));
        for (std::string w; in >> w;) v.push_back(static_cast<uint32_t>(std::stoul(w, nullptr, 16)));
    }
    return v;
}

// The GA context the driver loads before every buffer: the ICD's at CreateContext (gl3d/gactx.txt XP, gs/gactx-w2k.txt)
void test_ga_context() {
    for (const bool w2k : {false, true}) {
        g_where = w2k ? "GA context W2K" : "GA context XP";
        const std::vector<uint32_t> ref = dump_words(g_traces + (w2k ? "/gs/gactx-w2k.txt" : "/gl3d/gactx.txt"));
        if (ref.size() < fb::wildcat::kGaCtxWords) {
            check(false, "vendor dump missing (%zu words)", ref.size());
            continue;
        }
        open_card(w2k ? fb::wildcat::kUcodeW2k0505 : fb::wildcat::kUcodeXp0604);
        Dev& d = g_d;
        check(d.ga && d.base.draw_tris, "3D on");
        P::Fixed f;
        std::unique_ptr<P::State> st(new_state(f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
        Triangles tri;
        random_triangles(tri, 1, 0, *st, false, false, false);
        check(d.base.draw_tris(&d.base, *st, tri.b), "draw");
        d.base.hw_wait_idle(&d.base);
        uint32_t bad = 0, first = 0;
        for (uint32_t i = 0; i < fb::wildcat::kGaCtxWords; ++i)
            if (i >= g_wc.ga_ctx.size() || g_wc.ga_ctx[i] != ref[i]) first = bad++ ? first : i;
        check(!bad && g_wc.ga_ctx.size() == fb::wildcat::kGaCtxWords, "%u words differ, first %u: %08x, the ICD's %08x", bad, first,
              first < g_wc.ga_ctx.size() ? g_wc.ga_ctx[first] : 0, ref[first]);
    }
    // a build without a known table: display and 2D only
    g_where = "unknown microcode build";
    open_card(16);
    check(!g_d.ga && !g_d.base.draw_tris && !g_d.base.pipe_clear && g_d.base.hw_fill_rect, "3D off, 2D on");
}

// The words of the clear blocks of gl3d/clear.log (wcgl3d.py sc_clear: colour 0x11223344, depth 1, 320x240 at 100, 100)
std::vector<std::vector<uint32_t>> vendor_clears(const std::string& path) {
    std::vector<std::vector<uint32_t>> v;
    std::ifstream f(path);
    std::vector<uint32_t> cur;
    bool in = false;
    for (std::string l; std::getline(f, l);) {
        if (l.find("scatter VA") != std::string::npos) {
            if (in && !cur.empty() && cur[0] == 0x00400016) v.push_back(cur);
            cur.clear(), in = true;
            continue;
        }
        const size_t c = l.find(": ");
        if (!in || c == std::string::npos || l.find_first_not_of(' ') + 4 != c) {
            if (in && !cur.empty() && cur[0] == 0x00400016) v.push_back(cur);
            if (in) cur.clear(), in = l.find_first_not_of(' ') + 4 == c;
            continue;
        }
        std::istringstream s(l.substr(c + 2));
        for (std::string w; s >> w;) cur.push_back(static_cast<uint32_t>(std::stoul(w, nullptr, 16)));
    }
    return v;
}

std::vector<uint32_t> g_fifo; // the words of one clear

void test_vendor_clears() {
    g_where = "clears against wcgdd";
    const std::vector<std::vector<uint32_t>> ref = vendor_clears(g_traces + "/gl3d/clear.log");
    if (ref.size() < 6) return (void)check(false, "gl3d/clear.log: %zu clear blocks", ref.size());
    open_card();
    Dev& d = g_d;
    // colour, colour + depth, colour + depth + stencil, depth, stencil 0x5a under 0x0f, front colour
    struct Case {
        uint32_t mask;
        bool front;
        uint8_t stencil, smask;
    } const kCases[] = {{abi::kPipeClearColor, false, 0, 0xff},
                        {abi::kPipeClearColor | abi::kPipeClearDepth, false, 0, 0xff},
                        {abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil, false, 0, 0xff},
                        {abi::kPipeClearDepth, false, 0, 0xff},
                        {abi::kPipeClearStencil, false, 0x5a, 0x0f},
                        {abi::kPipeClearColor, true, 0, 0xff}};
    for (uint32_t i = 0; i < 6; ++i) {
        P::Fixed f;
        std::unique_ptr<P::State> st(new_state(f));
        P::Surface c = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), z = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        c.width = z.width = kScreenW, c.height = z.height = kScreenH;
        if (kCases[i].front) c.mem.vram = 0;
        st->ncolor = 1, st->color[0] = c, st->zs = z;
        st->ds.depth_write = true, st->ds.front.writemask = kCases[i].smask;
        st->scissor_en = true, st->scissor = {100, 100, 320, 240};
        P::Clear cl;
        cl.mask = kCases[i].mask, cl.color[0] = 0x44 / 255.0f, cl.color[1] = 0x33 / 255.0f, cl.color[2] = 0x22 / 255.0f, cl.color[3] = 0x11 / 255.0f;
        cl.depth = 1, cl.stencil = kCases[i].stencil;
        g_wc.fifo_log = &g_fifo, g_fifo.clear();
        check(d.base.pipe_clear(&d.base, *st, cl), "clear %u", i);
        g_wc.fifo_log = nullptr;
        const std::vector<uint32_t>& want = ref[i];
        const bool same = g_fifo.size() >= want.size() && std::equal(want.begin(), want.end(), g_fifo.end() - static_cast<ptrdiff_t>(want.size()));
        if (!check(same, "clear %u: words differ from wcgdd's", i))
            for (size_t k = 0; k < want.size(); ++k)
                fprintf(stderr, "  %2zu ours %08x wcgdd %08x\n", k, g_fifo.size() >= want.size() ? g_fifo[g_fifo.size() - want.size() + k] : 0, want[k]);
    }
    d.base.hw_wait_idle(&d.base);
}

// Textures: whole and partial writes, read back, levels in their own pages, a swizzle change, memory that is new again
void test_textures() {
    g_where = "texture memory";
    open_card();
    Dev& d = g_d;
    fb::FbDev& b = d.base;
    check(b.high_start == kTexAt && b.high_end == kTexAt + kTexBytes && b.high_write && b.high_read, "GPU-only heap");
    P::Texture t;
    t.fmt = PipeFmt::kB8G8R8A8Unorm, t.target = PipeTexTarget::k2D, t.width = 64, t.height = 16, t.levels = 7, t.driver_layout = true;
    const uint64_t size = b.pipe_tex_size(&b, t);
    // 64x16: 4 pages, then 2, 1, 1, 1, 1, 1 of 2 KiB
    check(size == 11 * 2048, "size %lu", static_cast<unsigned long>(size));
    t.mem = {kTexAt + kTexBytes / 2, size}; // bank 1
    check(b.high_write(&b, t.mem.vram, nullptr, static_cast<uint32_t>(size)), "allocation");
    std::vector<uint32_t> back(64 * 16, 1);
    check(b.pipe_tex_read(&b, t, 2, 0, 0, 0, 16, 4, back.data()) && back[0] == 0, "unwritten level reads 0");
    std::vector<uint32_t> px(64 * 16);
    for (uint32_t l = 0; l < 7; ++l) {
        const uint32_t w = std::max(64u >> l, 1u), h = std::max(16u >> l, 1u);
        for (uint32_t i = 0; i < w * h; ++i) px[i] = 0x01000000u * l + i * 0x10203u;
        check(b.pipe_tex_write(&b, t, l, 0, 0, 0, w, h, px.data()), "level %u", l);
    }
    // a partial write merges with what the level holds
    const uint32_t part[4] = {0xff112233, 0xff445566, 0xff778899, 0xffaabbcc};
    check(b.pipe_tex_write(&b, t, 0, 0, 5, 3, 2, 2, part), "partial");
    for (uint32_t l = 0; l < 7; ++l) {
        const uint32_t w = std::max(64u >> l, 1u), h = std::max(16u >> l, 1u);
        check(b.pipe_tex_read(&b, t, l, 0, 0, 0, w, h, back.data()), "read %u", l);
        bool same = true;
        for (uint32_t i = 0; i < w * h; ++i) {
            uint32_t want = 0x01000000u * l + i * 0x10203u;
            if (!l && i / 64 >= 3 && i / 64 < 5 && i % 64 >= 5 && i % 64 < 7) want = part[(i / 64 - 3) * 2 + i % 64 - 5];
            same &= back[i] == want;
        }
        check(same, "level %u read back", l);
    }
    // a 16-bit format through its words
    P::Texture t16 = t;
    t16.fmt = PipeFmt::kB5G6R5Unorm, t16.levels = 1, t16.mem.vram = kTexAt;
    const uint16_t c565[2] = {0xf800, 0x07e0};
    std::vector<uint16_t> r565(2);
    check(b.high_write(&b, t16.mem.vram, nullptr, 8192) && b.pipe_tex_write(&b, t16, 0, 0, 0, 0, 2, 1, c565) &&
              b.pipe_tex_read(&b, t16, 0, 0, 0, 0, 2, 1, r565.data()) && r565[0] == 0xf800 && r565[1] == 0x07e0,
          "B5G6R5 texels");
    // packed B, G, R bytes in RGBA8 words with alpha one, sampled where the caps say so
    constexpr uint32_t kTexCaps = abi::kFmtCapTexture | abi::kFmtCapFilter;
    check((b.pipe_fmt_caps(&b, PipeFmt::kB8G8R8Unorm) & kTexCaps) == kTexCaps, "B8G8R8 sampled");
    P::Texture t24 = t16;
    t24.fmt = PipeFmt::kB8G8R8Unorm;
    const uint8_t c888[6] = {0x11, 0x22, 0x33, 0xc4, 0xb5, 0xa6};
    uint8_t r888[6] = {};
    check(b.high_write(&b, t24.mem.vram, nullptr, 8192) && b.pipe_tex_write(&b, t24, 0, 0, 0, 0, 2, 1, c888) &&
              b.pipe_tex_read(&b, t24, 0, 0, 0, 0, 2, 1, r888) && !std::memcmp(c888, r888, 6),
          "B8G8R8 texels");
    // 3-3-2 bytes the same way: every value reads back unchanged
    check((b.pipe_fmt_caps(&b, PipeFmt::kB2G3R3Unorm) & kTexCaps) == kTexCaps, "B2G3R3 sampled");
    P::Texture t8 = t16;
    t8.fmt = PipeFmt::kB2G3R3Unorm;
    uint8_t c332[256], r332[256] = {};
    for (uint32_t i = 0; i < 256; ++i) c332[i] = static_cast<uint8_t>(i);
    check(b.high_write(&b, t8.mem.vram, nullptr, 8192) && b.pipe_tex_write(&b, t8, 0, 0, 0, 0, 64, 4, c332) &&
              b.pipe_tex_read(&b, t8, 0, 0, 0, 0, 64, 4, r332) && !std::memcmp(c332, r332, 256),
          "B2G3R3 texels");
    // new memory: no level written
    check(b.high_write(&b, t.mem.vram, nullptr, static_cast<uint32_t>(size)) && b.pipe_tex_read(&b, t, 0, 0, 0, 0, 64, 16, back.data()) && back[5] == 0,
          "memory allocated again is unwritten");
    check(!b.high_write(&b, t.mem.vram, px.data(), 16) && !b.high_read(&b, t.mem.vram, px.data(), 16), "no CPU view of texture memory");
    // sizes the card refuses
    P::Texture big = t;
    big.width = big.height = 2048, big.levels = 1;
    check(!b.pipe_tex_size(&b, big), "2048 x 2048 refused");
    big.width = 48;
    check(!b.pipe_tex_size(&b, big), "not a power of two refused");
    d.base.hw_wait_idle(&d.base);
    check(g_wc.tex_reads && g_wc.uploads, "uploads and reads on the card");
}

// The depth window through pipe_tex_read and pipe_tex_write: Z24S8 in, Z in bits 8..31 on the card
void test_depth_window() {
    g_where = "depth window";
    open_card();
    Dev& d = g_d;
    fb::FbDev& b = d.base;
    P::Surface z = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
    check(z.driver_zs && z.mem.vram == 2 * uint64_t{d.window}, "depth in the depth window");
    P::Texture t;
    t.fmt = z.fmt, t.width = z.width, t.height = z.height, t.mem = z.mem, t.pitch = z.pitch, t.driver_zs = true;
    const uint32_t v[2] = {0x5a123456, 0xa5654321};
    uint32_t r[2] = {};
    check(b.pipe_tex_write(&b, t, 0, 0, 3, 4, 2, 1, v) && b.pipe_tex_read(&b, t, 0, 0, 3, 4, 2, 1, r) && r[0] == v[0] && r[1] == v[1], "round trip");
    uint32_t card;
    memcpy(&card, g_aperture.data() + 2 * uint64_t{d.window} + 4 * uint64_t{z.pitch} + 12, 4);
    check(card == 0x1234565a, "card word %08x", card);
    P::Clear cl;
    cl.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks, cl.depth = 0.5f, cl.stencil = 0x33;
    P::Fixed f;
    std::unique_ptr<P::State> st(new_state(f));
    st->zs = z;
    check(b.pipe_clear(&b, *st, cl) && b.pipe_tex_read(&b, t, 0, 0, 3, 4, 1, 1, r), "clear");
    check(r[0] == (0x33000000u | (static_cast<uint32_t>(0.5 * 4294967040.0) >> 8)), "cleared to %08x", r[0]);
}

// Draws without the microcode or into buffers that are not the layout's are declined, never drawn elsewhere
void test_declines() {
    g_where = "declines";
    open_card();
    Dev& d = g_d;
    P::Fixed f;
    std::unique_ptr<P::State> st(new_state(f));
    Triangles tri;
    random_triangles(tri, 1, 0, *st, false, false, false);
    P::Surface c = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
    st->ncolor = 1, st->color[0] = c;
    st->color[0].mem.vram = 12345 * 4;
    check(!d.base.draw_tris(&d.base, *st, tri.b), "colour outside the screens");
    st->color[0] = c, st->color[0].pitch = kW * 4;
    check(!d.base.draw_tris(&d.base, *st, tri.b), "other pitch");
    st->color[0] = c, st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt), st->zs.mem.vram = 0;
    check(!d.base.draw_tris(&d.base, *st, tri.b), "depth outside the depth window");
    st->zs = {};
    check(d.base.draw_tris(&d.base, *st, tri.b), "the layout's buffers drawn");
    d.base.hw_wait_idle(&d.base);
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    const char* home = getenv("HOME");
    g_traces = getenv("WILDCAT_TRACES") ? getenv("WILDCAT_TRACES") : std::string(home ? home : ".") + "/src/mesa-remeber/tmp/wildcat2";
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    open_card();
    if (g_fail) return 1;
    test_ga_context();
    test_vendor_clears();
    test_textures();
    test_depth_window();
    test_declines();
    test_upload(), test_levels(), test_pictures(rounds), test_max_lod();
    printf("WILDCAT 3D TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the shader cache of card_draw stays
}
