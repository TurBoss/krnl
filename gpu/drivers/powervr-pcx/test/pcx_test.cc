// Host test of the PowerVR PCX2 driver: the scenes it sends to a model of the card (cross-checked against the vendor
// simulator) give the pictures the software pipe draws; init order, parameter memory under the TLB, render completion
// by interrupt and polling, the reset after a lost render, the display's hooks it chains, bands of full scenes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/powervr-pcx/mmio.h"
#include "drivers/powervr-pcx/pcx_internal.h"
#include "drivers/powervr-pcx/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include <memory>
#include <new>

extern "C" {
char __user_image_end[16];
}

namespace {

constexpr uintptr_t kRegsToken = 0x5000;
constexpr uint64_t kVramBus = 0xe0000000u, kDisplayBytes = 16u << 20;
constexpr uint64_t kDmaBus = 0x08000000u, kDmaBytes = 24u << 20, kIsaBus = 0x00200000u, kIsaBytes = 12u << 20;

emu::Pcx g_emu;
std::vector<uint8_t> g_display(kDisplayBytes); // the display's memory, which the card renders into
fb::FbDev g_disp;

// DMA memory: blocks at their own bus addresses, far ones (other 16 MiB windows) and ISA ones on request
struct DmaBlock {
    uint64_t bus;
    uint32_t bytes;
    std::unique_ptr<uint8_t[]> mem;
    uint8_t* va;
};
std::vector<DmaBlock> g_blocks;
uint64_t g_dma_next = kDmaBus, g_isa_next = kIsaBus, g_far_next = 0x40000000u;
uint32_t g_far = 0;      // so many allocations go to windows of their own first
bool g_no_big = false;   // allocations above 64 KiB fail
uint64_t g_clock = 0;    // µs
uint32_t g_flushes = 0, g_idles = 0, g_frees = 0;

uint8_t* host_of(uint64_t bus, uint32_t n) {
    if (bus >= kVramBus && bus + n <= kVramBus + kDisplayBytes) return g_display.data() + (bus - kVramBus);
    for (DmaBlock& b : g_blocks)
        if (bus >= b.bus && bus + n <= b.bus + b.bytes) return b.va + (bus - b.bus);
    return nullptr;
}

} // namespace

namespace fb::pcx {
uint32_t rd(uintptr_t regs, uint32_t idx) {
    check(regs == kRegsToken, "register read of %lx", static_cast<unsigned long>(regs));
    return g_emu.read(idx);
}
void wr(uintptr_t regs, uint32_t idx, uint32_t v) {
    check(regs == kRegsToken, "register write of %lx", static_cast<unsigned long>(regs));
    g_emu.write(idx, v);
}
bool dma_alloc(abi::IoRing*, uint32_t bytes, bool isa, uint64_t limit, uint64_t& bus, uint8_t*& va) {
    if (g_no_big && bytes > (64u << 10)) return false;
    uint64_t& next = isa ? g_isa_next : g_far ? g_far_next : g_dma_next;
    const uint64_t at = (next + bytes - 1) & ~uint64_t{bytes - 1};
    if (isa ? at + bytes > kIsaBus + kIsaBytes : !g_far && at + bytes > kDmaBus + kDmaBytes) return false;
    if (at + bytes > limit) return false;
    next = g_far ? at + (16u << 20) : at + bytes;
    if (g_far) --g_far;
    DmaBlock b{at, bytes, std::unique_ptr<uint8_t[]>(new uint8_t[bytes + 4096]()), nullptr};
    b.va = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(b.mem.get()) + 4095) & ~uintptr_t{4095});
    bus = at, va = b.va;
    g_blocks.push_back(std::move(b));
    return true;
}
void dma_free(abi::IoRing*, uint8_t* va, uint32_t bytes) {
    for (size_t i = 0; i < g_blocks.size(); ++i)
        if (g_blocks[i].va == va) {
            check(g_blocks[i].bytes == bytes, "DMA block of %u bytes freed as %u", g_blocks[i].bytes, bytes);
            g_blocks.erase(g_blocks.begin() + static_cast<ptrdiff_t>(i));
            return;
        }
    check(false, "free of a DMA block not allocated");
}
void irq_wait(abi::IoRing*, uint32_t, uint32_t ms) {
    g_emu.complete();
    if (!g_emu.irq()) g_clock += uint64_t{ms} * 1000;
}
uint64_t now_us(abi::IoRing*) { return g_clock += 3; }
void sleep_ms(abi::IoRing*, uint32_t ms) { g_clock += uint64_t{ms} * 1000, g_emu.complete(); }
} // namespace fb::pcx

namespace {

using fb::pcx::g_pcx;
namespace X = fb::pcx;

// The card gone: its memory back, a new device state
void close_card() {
    X::PcxDev* d = &g_pcx;
    if (d->fb) {
        X::param_sets_fini(d);
        X::tex_forget(d, 0, ~uint64_t{0});
        d->sys_space.reset();
    }
    d->~PcxDev();
    new (d) X::PcxDev();
    check(g_blocks.empty(), "%u DMA blocks left after the card closed", static_cast<uint32_t>(g_blocks.size()));
    g_blocks.clear();
}

// The display without 3D, the card behind it
bool open_card(uint32_t rev = 1, bool irq = true) {
    close_card();
    g_emu = emu::Pcx{};
    g_emu.chip = X::chip_lookup(X::kPciPcx2, static_cast<uint8_t>(rev));
    g_emu.reset_reads = X::kResetReads;
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_emu.host = [](uint64_t bus, uint32_t n) { return host_of(bus, n); };
    g_dma_next = kDmaBus, g_isa_next = kIsaBus, g_far_next = 0x40000000u, g_far = 0, g_no_big = false;
    g_flushes = g_idles = g_frees = 0;
    std::fill(g_display.begin(), g_display.end(), 0);
    g_disp = fb::FbDev{};
    g_disp.name = "test display", g_disp.hw_present = true;
    g_disp.pixels = reinterpret_cast<volatile uint32_t*>(g_display.data()), g_disp.vram_bytes = kDisplayBytes, g_disp.vram_bus = kVramBus;
    g_disp.width = kW, g_disp.height = kH, g_disp.pitch = kW * 4, g_disp.bpp = 32, g_disp.fb_bytes = kW * kH * 4;
    g_disp.mode_missing = on_missing, g_disp.sys_limit = 64u << 20;
    g_disp.hw_flush = [](fb::FbDev*) { ++g_flushes; };
    g_disp.hw_wait_idle = [](fb::FbDev*) { ++g_idles; };
    g_disp.hw_vram_free = [](fb::FbDev*, uint64_t, uint64_t) { ++g_frees; };
    g_disp.hw_fence = [](fb::FbDev*) -> uint64_t { return 1; };
    abi::PciDevInfo p{};
    p.present = 1, p.vendor = abi::kPciVendNec, p.device = X::kPciPcx2, p.rev = static_cast<uint8_t>(rev), p.irq = 11;
    const bool ok = X::attach(nullptr, g_disp, p, *g_emu.chip, kRegsToken, reinterpret_cast<volatile uint8_t*>(g_emu.lmem.data()), X::kLmemBytes);
    g_pcx.irq_claimed = ok && irq;
    g_rig.caps = {};
    if (ok) g_disp.pipe_caps(&g_disp, g_rig.caps);
    return ok;
}

uint32_t rig_rev = 1;

void setup_rig() {
    g_rig.name = "PowerVR PCX2", g_rig.dev = &g_disp, g_rig.vram = &g_display, g_rig.units = 1;
    g_rig.lod_clamps = g_rig.lod_bias = g_rig.stipple4 = g_rig.persp_mip = false;
    g_rig.target_alpha = false;  // what PACKMODE 8888 writes to alpha is not known
    g_rig.depth_readable = false; // visibility per tile on chip
    g_rig.edge_neighbours = true; // 20 bit edge planes, no fill rule
    g_rig.flat_hue = true;        // Gouraud of one base colour by an intensity, one translucency per object
    g_rig.fog_bits = 4;           // the vertex fog pass through the ARGB4444 ramp
    g_rig.texel_slack = 0.25f;    // texel addresses through the 14 bit reciprocal of the perspective divide
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal;
    g_rig.color_fmts = {PipeFmt::kB5G6R5Unorm}; // its tolerance holds the 16 bit texels; 8888 targets in the tests of their own
    g_rig.open = [] {
        check(open_card(rig_rev), "card open");
    };
    g_rig.finish = [] {
        g_disp.hw_wait_idle(&g_disp);
        check(!g_pcx.running && !g_pcx.dead && !g_emu.busy, "%s: render still running", g_where.c_str());
    };
    // What the card draws without notes: one filter for both, one level, the blend and alpha classes that are exact,
    // depth writes of opaque depth tested geometry
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        using F = abi::PipeBlendFactor;
        P::Sampler& s = st.tex[1][0].samp;
        s.mip = abi::PipeMipFilter::kNone, s.min = s.mag;
        for (abi::PipeWrap& w : s.wrap) // the coordinates reach far beyond the pads of the clamps
            if (w != abi::PipeWrap::kMirroredRepeat) w = abi::PipeWrap::kRepeat;
        P::Blend& b = st.blend[0];
        const bool factors = g_pcx.chip->blend_factors;
        if (b.enable) {
            static constexpr F kPairs[][2] = {{F::kSrcAlpha, F::kOneMinusSrcAlpha}, {F::kOne, F::kZero}, {F::kOne, F::kOne}, {F::kSrcAlpha, F::kOne}, {F::kOne, F::kOneMinusSrcAlpha}};
            const uint32_t k = factors ? rnd(5) : rnd(2);
            b.src_rgb = b.src_a = kPairs[k][0], b.dst_rgb = b.dst_a = kPairs[k][1], b.eq_rgb = b.eq_a = abi::PipeBlendEq::kAdd;
        }
        // the card's translucency of vertex alpha is one per triangle: alpha blends take the texel's
        const bool tex_alpha = (f.unit[0].flags & abi::kPipeEnvEnable) && f.unit[0].env.op_a == static_cast<uint32_t>(abi::PipeEnvOp::kReplace) &&
                               f.unit[0].env.src_a[0] == static_cast<uint32_t>(abi::PipeEnvSrc::kTexture);
        if (b.enable && !tex_alpha && (b.src_rgb == F::kSrcAlpha || b.dst_rgb == F::kOneMinusSrcAlpha))
            b.src_rgb = b.src_a = F::kOne, b.dst_rgb = b.dst_a = factors && rnd(2) ? F::kOne : F::kZero;
        const bool trans = b.enable && b.dst_rgb != F::kZero;
        if (f.alpha_func != PipeCompare::kAlways && f.alpha_func != PipeCompare::kNever && f.alpha_func != PipeCompare::kGreater &&
            f.alpha_func != PipeCompare::kGreaterEqual)
            f.alpha_func = PipeCompare::kGreater;
        if (trans && !(b.src_rgb == F::kSrcAlpha && b.dst_rgb == F::kOneMinusSrcAlpha)) f.alpha_func = PipeCompare::kAlways;
        abi::PipeTexEnv& e = f.unit[0].env;
        if (e.op_rgb == static_cast<uint32_t>(abi::PipeEnvOp::kInterpolate) && X::fmt_alpha(st.tex[1][0].tex)) // decal over the texel's alpha
            e.op_rgb = static_cast<uint32_t>(abi::PipeEnvOp::kReplace);
        // the card tests the texel's alpha: with REPLACE it is the fragment's
        if (!(f.unit[0].flags & abi::kPipeEnvEnable) || f.unit[0].env.op_a != static_cast<uint32_t>(abi::PipeEnvOp::kReplace) ||
            f.unit[0].env.src_a[0] != static_cast<uint32_t>(abi::PipeEnvSrc::kTexture))
            f.alpha_func = PipeCompare::kAlways;
        if (f.alpha_func != PipeCompare::kAlways && f.alpha_func != PipeCompare::kNever) s.min = s.mag = abi::PipeFilter::kNearest; // texels thresholded before the filter
        // the vertices' depth and w are unrelated here: fog by the vertex factor (the pass), not the table of depths
        if (f.fog != abi::PipeFog::kOff) f.frag_flags |= abi::kPipeFragFogCoord;
        // the pass is inexact over what shows through and over texels the alpha test removes
        if (trans || (f.alpha_func != PipeCompare::kAlways && f.alpha_func != PipeCompare::kNever)) f.fog = abi::PipeFog::kOff;
        // the colour sum goes into the vertex colours (untextured) or the highlight of one hue: neither saturates per pixel
        f.frag_flags &= ~abi::kPipeFragColorSum;
        if (st.ds.depth_func == PipeCompare::kEqual) st.ds.depth_func = PipeCompare::kLessEqual;
        if (st.ds.depth_func == PipeCompare::kNotEqual) st.ds.depth_func = PipeCompare::kLess;
        if (st.ds.depth_test) st.ds.depth_write = true; // translucency without depth writes is drawn sorted back to front
        if (f.alpha_func != PipeCompare::kAlways && f.alpha_func != PipeCompare::kNever) st.ds.depth_test = false; // GL order: painter
    };
    g_rig.counts = [] {
        char s[200];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        const X::DevStats& t = g_pcx.stats;
        snprintf(s, sizeof(s), "%lu renders, %lu tiles, %lu planes, %lu bands, %lu kept tiles, %lu layers, %lu texture builds", n(t.renders), n(g_emu.tiles),
                 n(g_emu.planes), n(t.bands), n(t.keep_tiles), n(t.layers), n(t.tex_builds));
        return std::string(s);
    };
}

// GUIDE 2.2 init: what the card holds after the attach, the reserved local memory
void test_init() {
    for (const uint32_t rev : {1u, 3u}) {
        g_where = "init rev " + std::to_string(rev);
        check(open_card(rev), "%s: attach", g_where.c_str());
        const X::ChipInfo& c = *g_pcx.chip;
        check(g_emu.tmem && g_emu.reg[X::kTmemSetup] == X::kTmem4M && g_emu.reg[X::kIspBase] == X::kIspBaseInit, "%s: TMEM_SETUP, ISP_BASE", g_where.c_str());
        check(g_emu.reg[X::kArbMode] == c.arbmode && g_emu.reg[X::kIeeeFp] == X::kIeeeDefault && g_emu.reg[X::kBilinear] == 3 && g_emu.reg[X::kCamera] == X::kCameraMax,
              "%s: ARBMODE %x IEEEFP %x BILINEAR %x", g_where.c_str(), g_emu.reg[X::kArbMode], g_emu.reg[X::kIeeeFp], g_emu.reg[X::kBilinear]);
        check(g_emu.lmem_read32(X::kWhiteTexelOff) == X::kWhiteTexel, "%s: white texel", g_where.c_str());
        check(g_emu.reg[X::kDividerTable] == X::kReciprocalTable[0] && g_emu.reg[X::kDividerTable + 3] == X::kReciprocalTable[3], "%s: divider table", g_where.c_str());
        check(g_pcx.sets.size() == 2 && g_pcx.sets[0].block_bytes == X::kParamBlock && g_pcx.sets[1].blocks == X::kTlbSpace / X::kParamBlock, "%s: two sets of 1 MiB blocks",
              g_where.c_str());
        check(!g_disp.hw_fence && !g_disp.hw_fence_passed && g_disp.hw_sys_take && g_disp.draw_tris && g_disp.pipe_tex_sys, "%s: hooks", g_where.c_str());
    }
    // blocks in other windows first, then none above 64 KiB: the window search, then the ISA blocks
    close_card();
    g_where = "parameter memory";
    g_emu = emu::Pcx{};
    open_card();
    const uint64_t first = g_pcx.sets[0].bus[0];
    g_far = 5;
    X::param_sets_fini(&g_pcx);
    check(X::param_sets_init(&g_pcx, 2), "sets after blocks in other windows");
    bool one = true;
    for (const X::ParamSet& s : g_pcx.sets)
        for (uint32_t i = 0; i < s.blocks; ++i) one &= s.bus[i] >> 24 == s.bus[0] >> 24;
    check(one && g_blocks.size() == 4 && first, "%s: blocks of a set in one window, the others freed (%u blocks)", g_where.c_str(), static_cast<uint32_t>(g_blocks.size()));
    X::param_sets_fini(&g_pcx);
    g_no_big = true;
    check(X::param_sets_init(&g_pcx, 2) && g_pcx.sets[0].block_bytes == X::kParamBlockIsa && g_pcx.sets[1].bus[0] < (16u << 20), "ISA blocks");
}

P::State* flat_state(P::Fixed& f, PipeFmt fmt) {
    P::State* st = new_state(f);
    st->ncolor = 1, st->color[0] = window(fmt, kColorAt);
    return st;
}

void one_triangle(Triangles& t, const P::State& st, float x0, float y0, float x1, float y1, uint32_t argb) {
    random_triangles(t, 1, 0, st, false, false, true);
    const float at[3][2] = {{x0, y0}, {x1, y0}, {x0, y1}};
    for (uint32_t i = 0; i < 3; ++i) {
        fb::tnl::Vertex& v = *reinterpret_cast<fb::tnl::Vertex*>(&t.data[i * t.b.stride]);
        v.x = at[i][0], v.y = at[i][1], v.z = 0.5f, v.rhw = 1, v.argb = argb, v.spec = 0xff000000u;
    }
}

// Register values of a render: target, stride, format, clip, the TLB of the set
void test_render_regs() {
    for (const PipeFmt fmt : {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm}) {
        open_card();
        g_where = "render registers " + std::to_string(static_cast<uint32_t>(fmt));
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(flat_state(*f, fmt));
        Triangles t;
        one_triangle(t, *st, 10, 10, 100, 80, 0xff20c040u);
        check(dev()->draw_tris(dev(), *st, t.b), "%s: draw", g_where.c_str());
        g_rig.finish();
        const X::ParamSet& s = g_pcx.sets[0];
        check(g_emu.renders == 1 && g_emu.reg[X::kSofAddr] == kVramBus + kColorAt && g_emu.reg[X::kLStride] == st->color[0].pitch, "%s: SOFADDR %x LSTRIDE %u", g_where.c_str(),
              g_emu.reg[X::kSofAddr], g_emu.reg[X::kLStride]);
        const uint32_t pack = g_emu.reg[X::kPackMode];
        check((pack & 0xf) == (fmt == PipeFmt::kB5G6R5Unorm ? X::kFmt565 : X::kFmt8888), "%s: PACKMODE %x", g_where.c_str(), pack);
        check(g_emu.reg[X::kXClip] == (kW % 32 ? X::kXClipRightEn | kW << 16 : 0u), "%s: XCLIP %x", g_where.c_str(), g_emu.reg[X::kXClip]);
        check(g_emu.reg[X::kPageCtrl] == s.page_ctrl && g_emu.reg[X::kTlb + 1] == s.tlb[1] && g_emu.reg[X::kObjectOffset] == (X::kPlaneBytes | X::kObjectTlb),
              "%s: TLB of the first set", g_where.c_str());
        const std::vector<uint32_t> px = pixels(st->color[0], true);
        const uint32_t want = fmt == PipeFmt::kB5G6R5Unorm ? (0x20u >> 3) << 11 | (0xc0u >> 2) << 5 | 0x40u >> 3 : 0x20c040u;
        check((px[20 * kW + 20] & (fmt == PipeFmt::kB5G6R5Unorm ? 0xffffu : 0xffffffu)) == want && !(px[150 * kW + 200] & 0xffffffu), "%s: pixels %x %x", g_where.c_str(),
              px[20 * kW + 20], px[150 * kW + 200]);
    }
}

// End of render by the interrupt, by polling; a lost render is reset after the timeout and the next one works
void test_completion() {
    for (const bool irq : {true, false}) {
        open_card(1, irq);
        g_where = irq ? "interrupt" : "polling";
        g_emu.deferred = true;
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(flat_state(*f, PipeFmt::kB8G8R8A8Unorm));
        Triangles t;
        one_triangle(t, *st, 0, 0, 50, 50, 0xffffffffu);
        dev()->draw_tris(dev(), *st, t.b), g_rig.finish();
        const X::DevStats& s = g_pcx.stats;
        check(s.renders == 1 && (irq ? s.irq_done == 1 && !s.poll_done : s.poll_done == 1) && g_emu.reg[X::kIntMask] == (irq ? X::kIntEor : 0u), "%s: %lu %lu", g_where.c_str(),
              static_cast<unsigned long>(s.irq_done), static_cast<unsigned long>(s.poll_done));
        g_emu.stuck = true;
        one_triangle(t, *st, 0, 0, 60, 60, 0xff0000ffu);
        const uint64_t start = g_clock;
        dev()->draw_tris(dev(), *st, t.b), g_disp.hw_wait_idle(&g_disp);
        check(s.timeouts == 1 && s.resets == 1 && !g_emu.busy && g_clock - start >= X::kTimeoutMs * 1000ull, "%s: reset after the lost render", g_where.c_str());
        g_emu.stuck = false;
        one_triangle(t, *st, 0, 0, 70, 70, 0xff00ff00u);
        dev()->draw_tris(dev(), *st, t.b), g_rig.finish();
        uint32_t v;
        memcpy(&v, &g_display[kColorAt + (5 * kW + 5) * 4], 4);
        check((v & 0xffffff) == 0x00ff00 && g_emu.reg[X::kTmemSetup] == X::kTmem4M, "%s: render after the reset: %x", g_where.c_str(), v);
    }
}

// The display's hooks: flushes and waits chained, freed memory goes out of the texture cache
void test_chain() {
    open_card();
    g_where = "chained hooks";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(flat_state(*f, PipeFmt::kB8G8R8A8Unorm));
    Triangles t;
    one_triangle(t, *st, 0, 0, 40, 40, 0xff808080u);
    dev()->draw_tris(dev(), *st, t.b);
    g_disp.hw_flush(&g_disp);
    check(g_flushes == 1 && g_emu.renders == 1 && g_pcx.scene_open, "%s: a flush renders, the scene stays open", g_where.c_str());
    one_triangle(t, *st, 50, 50, 90, 90, 0xff404040u);
    dev()->draw_tris(dev(), *st, t.b);
    g_disp.hw_wait_idle(&g_disp);
    check(g_idles >= 1 && g_emu.renders == 2 && !g_pcx.scene_open, "%s: a wait renders and closes the scene", g_where.c_str());
    uint32_t a, b;
    memcpy(&a, &g_display[kColorAt + (5 * kW + 5) * 4], 4), memcpy(&b, &g_display[kColorAt + (55 * kW + 55) * 4], 4);
    check((a & 0xffffff) == 0x808080 && (b & 0xffffff) == 0x404040, "%s: both renders kept: %x %x", g_where.c_str(), a, b);
    g_disp.hw_vram_free(&g_disp, kColorAt, 1 << 20);
    check(g_frees == 1 && !g_pcx.target.valid(), "%s: freed target", g_where.c_str());
    uint64_t off = 0;
    uint8_t* cpu = nullptr;
    check(g_disp.hw_sys_take(&g_disp, 65536, off, cpu) && off >= kDisplayBytes && cpu && g_disp.hw_sys_cpu(&g_disp, off + 100, 16) == cpu + 100, "%s: host memory", g_where.c_str());
    g_disp.hw_sys_give(&g_disp, off);
    check(g_pcx.sys.size() == 0 && g_disp.sys_used == 0, "%s: host memory back", g_where.c_str());
}

// More triangles than a set holds. The first frame that overflows renders in two parts (the depth of the first is
// lost), the next frames are recorded and render by tile bands: their picture is the software's. One colour
// triangles in the vendor's shared hue mode (flat blocks), Gouraud colours in the split mode. A 565 target has the
// card's rounding (one step), tiles kept from an earlier render come back as 555 texels (green loses its low bit).
// Pixel centres on an edge go to either triangle on the card (planes sampled at the centre, no fill rule of GL's):
// up to one pixel in eight triangles. Split hues within 24 (the tolerance of the mesa-remeber smooth scenes).
void test_full_scene() {
    for (const bool split : {false, true}) {
        open_card();
        g_where = split ? "full scene, split hues" : "full scene, one colour triangles";
        g_pcx.smooth = split ? X::kSmoothSplit : X::kSmoothShared;
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(flat_state(*f, PipeFmt::kB5G6R5Unorm));
        st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt); // the reference's depth closer to the card's floats
        for (uint32_t frame = 0; frame < 2; ++frame) {
            P::Clear c;
            c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = 1;
            rand4(c.color, 0, 1);
            st->ds = {};
            clear_both(*st, c);
            st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = PipeCompare::kLess;
            const uint64_t bands = g_pcx.stats.bands;
            Triangles t;
            const uint32_t nb = split ? 8 : 12;
            for (uint32_t i = 0; i < nb; ++i) {
                random_triangles(t, 2000, 0, *st, false, false, true);
                if (split) // lit geometry: the vertices of a triangle near one hue
                    for (uint32_t v = 0; v < t.b.verts; ++v) {
                        fb::tnl::Vertex& x = *reinterpret_cast<fb::tnl::Vertex*>(&t.data[size_t{v} * t.b.stride]);
                        for (int k = 0; k < 24; k += 8) {
                            const int c = static_cast<int>(x.argb >> k & 255) + static_cast<int>(rnd(49)) - 24;
                            x.argb = (x.argb & ~(255u << k)) | static_cast<uint32_t>(std::clamp(c, 0, 255)) << k;
                        }
                    }
                check(dev()->draw_tris(dev(), *st, t.b), "%s: draw", g_where.c_str());
                on_reference(*st, nullptr, &t.b);
            }
            g_rig.finish();
            if (!frame) continue;
            const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
            uint32_t differ = 0;
            for (size_t i = 0; i < hw.size(); ++i)
                if (distance(PipeFmt::kB5G6R5Unorm, hw[i], sw[i]) > (split ? 24u : 8u) && !differ++ && g_fail < 12)
                    printf("  first at %zu, %zu: card %08x software %08x\n", i % kW, i / kW, hw[i], sw[i]);
            check(g_pcx.stats.bands > bands && !g_pcx.stats.band_drops && differ <= 12 + kW * kH / 200 + nb * 2000 / 8, "%s: %lu bands (%lu short), %u pixels differ", g_where.c_str(),
                  static_cast<unsigned long>(g_pcx.stats.bands - bands), static_cast<unsigned long>(g_pcx.stats.band_drops), differ);
        }
    }
}

// Texels the card samples are 16 bit (4444 in steps of 17, 5 bit channels as (v << 3) + 4) and the TSP scales by
// 255 / 256: the largest difference of a component from the 8 bit texel
constexpr uint32_t kTexelError = 18;

// A texture written between two draws that have the rest of the state in common
void test_upload_pcx() {
    g_rig.open();
    g_where = g_rig.name + ", upload";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    P::TexBinding& b = st->tex[1][0];
    b.tex = make_texture(PipeTexTarget::k2D, 8, 8, PipeFmt::kB8G8R8A8Unorm, 1, g_rig.tex_at), b.samp.mip = abi::PipeMipFilter::kNone;
    std::vector<float> data;
    const float tc[4][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
    quad(data, 1, 0, kW, kH, 0, ~0u, tc);
    fb::tnl::Batch tri;
    tri.data = data.data(), tri.verts = 6, tri.stride = 10, tri.units = 1;
    for (uint32_t i = 0; i < 4; ++i) {
        const std::vector<uint32_t> px(64, rnd(~0u) | 0xff000000u);
        const bool ok = dev()->pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 8, 8, px.data()) && dev()->draw_tris(dev(), *st, tri);
        g_rig.finish();
        uint32_t bad = 0;
        for (const uint32_t v : pixels(st->color[0], true)) bad += distance(PipeFmt::kB8G8R8A8Unorm, v, px[0]) > kTexelError;
        check(ok && !bad, "%s %u: %u pixels not of the new texels", g_where.c_str(), i, bad);
    }
}

// Every level one to one after all were written, in each format the card samples
void test_levels_pcx() {
    g_rig.open();
    g_where = g_rig.name + ", levels";
    struct Kind {
        PipeTexTarget target;
        uint32_t w, h;
    };
    static constexpr Kind kKinds[] = {{PipeTexTarget::k2D, 128, 32}, {PipeTexTarget::k2D, 16, 64}, {PipeTexTarget::k2D, 1, 8}, {PipeTexTarget::k2D, 128, 128}, {PipeTexTarget::k1D, 64, 1}};
    for (const Kind& k : kKinds)
        for (const PipeFmt fmt : {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm, PipeFmt::kB4G4R4A4Unorm, PipeFmt::kB5G5R5A1Unorm, PipeFmt::kB2G3R3Unorm}) {
            uint32_t levels = 1;
            while (std::max(k.w, k.h) >> levels) ++levels;
            if (!supported(k.target, k.w, k.h, fmt, levels)) continue;
            const P::Texture t = make_texture(k.target, k.w, k.h, fmt, levels, g_rig.tex_at);
            for (uint32_t level = 0; level < levels; ++level) {
                P::TexBinding b;
                b.tex = t, b.tex.base_level = level, b.samp.mip = abi::PipeMipFilter::kNone, b.samp.mag = b.samp.min = abi::PipeFilter::kNearest;
                const uint32_t bad = quad_differs(b, level, 0, static_cast<float>(std::max(k.w >> level, 1u)), static_cast<float>(std::max(k.h >> level, 1u)), kTexelError);
                check(g_notes.empty(), "%s: notes", g_where.c_str());
                if (!check(!bad, "%s: target %u %ux%u format %u level %u: %u pixels differ", g_where.c_str(), static_cast<uint32_t>(k.target), k.w, k.h, static_cast<uint32_t>(fmt),
                           level, bad))
                    return;
            }
        }
}

// Drawing to a level of a texture and sampling it in the next draw, with no wait in between; the depth test of the
// first draw against its depth clear
void test_render_to_texture_pcx(uint32_t rounds) {
    g_rig.open();
    auto f = std::make_unique<P::Fixed>();
    const P::Texture tex[2] = {make_texture(PipeTexTarget::k2D, 128, 64, PipeFmt::kB8G8R8A8Unorm, 8, g_rig.tex_at),
                               make_texture(PipeTexTarget::k2D, 64, 64, PipeFmt::kB5G6R5Unorm, 7, g_rig.tex_at + kTexRoom)};
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = g_rig.name + ", render to texture " + std::to_string(round);
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        const P::Texture& t = tex[rnd(2)];
        const uint32_t level = rnd(2);
        st->ncolor = 1, st->color[0] = level_of(t, level, 0);
        P::Texture z;
        z.fmt = rnd(2) ? PipeFmt::kZ16Unorm : PipeFmt::kZ24UnormS8Uint;
        z.width = st->color[0].width, z.height = st->color[0].height, z.driver_layout = true;
        z.mem = {g_rig.depth_at, dev()->pipe_tex_size(dev(), z)}, st->zs = level_of(z, 0, 0);
        check(z.mem.size, "depth texture");
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = 0.5f;
        uint32_t want[2];
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t bits = 1 + rnd(7);
            float o[4];
            for (int k = 0; k < 4; ++k) o[k] = static_cast<float>(k == 3 ? 1 : bits >> k & 1);
            want[i] = argb(o);
            if (!i) memcpy(c.color, o, sizeof(o));
        }
        const bool ok = dev()->pipe_clear(dev(), *st, c);
        std::vector<float> data;
        const float w = static_cast<float>(st->color[0].width), h = static_cast<float>(st->color[0].height);
        quad(data, 0, 0, w / 2, h, 0.25f, want[1], nullptr), quad(data, 0, w / 2, w, h, 0.75f, want[1], nullptr);
        st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = PipeCompare::kLess;
        fb::tnl::Batch b;
        b.data = data.data(), b.verts = 12, b.stride = 6;
        bool drawn = dev()->draw_tris(dev(), *st, b);
        st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = {}, st->ds = {};
        f->unit[0].flags = abi::kPipeEnvEnable;
        plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
        P::TexBinding& tb = st->tex[1][0];
        tb.tex = t, tb.tex.base_level = level, tb.samp.mip = abi::PipeMipFilter::kNone, tb.samp.mag = tb.samp.min = abi::PipeFilter::kNearest;
        float tc[4][3] = {};
        corners(t, level, 0, tc);
        std::vector<float> show;
        quad(show, 1, 0, w, h, 0, ~0u, tc);
        b.data = show.data(), b.verts = 6, b.stride = 10, b.units = 1;
        drawn &= dev()->draw_tris(dev(), *st, b);
        g_rig.finish();
        const std::vector<uint32_t> px = pixels(st->color[0], true);
        uint32_t bad = 0;
        for (uint32_t y = 0; y < static_cast<uint32_t>(h); ++y)
            for (uint32_t x = 0; x < static_cast<uint32_t>(w); ++x) bad += distance(PipeFmt::kB8G8R8A8Unorm, px[y * kW + x], want[x < static_cast<uint32_t>(w) / 2]) > kTexelError;
        check(ok && drawn && !bad, "%s: level %u, %u wrong pixels", g_where.c_str(), level, bad);
    }
}

// With a largest level of detail of 0, smaller pictures come from level 0 with the filter for magnification
void test_max_lod_pcx() {
    g_rig.open(), g_where = g_rig.name + ", largest level of detail 0";
    P::TexBinding b;
    b.tex = make_texture(PipeTexTarget::k2D, 16, 16, PipeFmt::kB8G8R8A8Unorm, 5, g_rig.tex_at);
    b.samp.max_lod = 0;
    for (uint32_t mip = 0; mip < 3; ++mip) {
        b.samp.mip = static_cast<abi::PipeMipFilter>(mip), b.samp.mag = b.samp.min = abi::PipeFilter::kNearest;
        const uint32_t bad = quad_differs(b, 0, 0, 7.25f, 5.25f, kTexelError);
        check(!bad && g_notes.empty(), "%s: mipmap filter %u: %u pixels differ", g_where.c_str(), mip, bad);
    }
}

// What the hardware has not is named
void test_notes() {
    open_card();
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    // culled ones count: a random triangle may lie outside the window
    auto run = [&](const char* name, bool t, auto&& set) { expect_note(name, t ? &tex : nullptr, [] { return g_pcx.scene.stats().tris + g_pcx.scene.stats().culled; }, set); };
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].enable = true, s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kSubtract; });
    run("stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true; });
    run("polygon stipple", false, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple; });
    run("alpha test function", false, [](P::State&, P::Fixed& f) { f.alpha_func = PipeCompare::kLess; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { classic_env(f.unit[0].env, kAddEnv, 1); });
}

} // namespace

int main(int argc, char** argv) {
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    const std::string only = argc > 3 ? argv[3] : ""; // one test by name
    auto want = [&](const char* name) { return only.empty() || only == name; };
    setup_rig();
    if (want("init")) test_init();
    if (want("regs")) test_render_regs();
    if (want("completion")) test_completion();
    if (want("chain")) test_chain();
    if (want("full")) test_full_scene();
    if (want("notes")) test_notes();
    for (const uint32_t rev : {1u, 3u}) {
        rig_rev = rev;
        g_rig.name = rev == 3 ? "PowerVR PCX2_003" : "PowerVR PCX2_002";
        if (want("upload")) test_upload_pcx();
        if (want("levels")) test_levels_pcx();
        if (want("rtt")) test_render_to_texture_pcx(rounds);
        if (want("pictures")) test_pictures(rounds);
        if (want("maxlod")) test_max_lod_pcx();
    }
    close_card();
    printf("PCX TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
