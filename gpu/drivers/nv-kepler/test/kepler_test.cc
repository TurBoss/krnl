// Host test of the Kepler driver: probe, VRAM and VM layout, PFIFO channels and copy engine 2D on the simulator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "sim.h"
#include "drivers/nv-kepler/kep.h"
#include "drivers/nv-common/vm_gf100.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace fb {
FbDev* probe_nv_kepler_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
}

namespace {

sim::Gpu* g_sim = nullptr;
int g_fail = 0, g_checks = 0;

#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);                                                   \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
        }                                                                                                              \
    } while (0)

// Device info table words as nouveau gk104_top_parse reads them: ENGINE_TYPE, DATA, ENUM, chained by bit 31.
struct TopEngine {
    uint32_t type, addr, engine, runlist, intr, reset;
};
std::vector<uint32_t> top_table(const std::vector<TopEngine>& es) {
    std::vector<uint32_t> t;
    for (const auto& e : es) {
        t.push_back(0x80000000 | e.type << 2 | 3);
        t.push_back(0x80000000 | (e.addr & 0x00fff000) | 1);
        t.push_back(e.engine << 26 | 0x20 | e.runlist << 21 | 0x10 | e.intr << 15 | 0x08 | e.reset << 9 | 0x04 | 2);
    }
    return t;
}

// GR shares runlist 0 with CE2 here; whether the boards do so is open, the driver picks a CE with its own runlist.
std::vector<uint32_t> kepler_top() {
    return top_table({{0, 0x400000, 0, 0, 12, 12}, {1, 0x104000, 1, 1, 5, 6}, {2, 0x105000, 2, 2, 6, 7},
                      {3, 0x106000, 3, 0, 7, 21}});
}

enum class Fw { kFiles, kLegacy, kNone, kTooBig };

struct Case {
    sim::Config cfg;
    uint64_t lower, upper;
    uint32_t ltc_nr;
    Fw fw = Fw::kFiles;
};

std::vector<Case> cases() {
    return {
        {{"gk104", 0x0e4, 4, 1, {64, 64, 64, 64}, 64ull << 20, kepler_top(), 0x7, {2, 2, 2, 2}, 4}, 256ull << 20, 0, 4},
        // mixed density: 128 + 128 + 64 MiB, the uniform 192 MiB low and 128 MiB above 8 GiB
        {{"gk106", 0x0e6, 3, 1, {128, 128, 64}, 64ull << 20, kepler_top(), 0x7, {2, 1, 2}, 3},
         192ull << 20, 128ull << 20, 3},
        {{"gk110", 0x0f0, 2, 2, {64, 64, 64, 64}, 128ull << 20, kepler_top(), 0x7, {3, 3, 2, 3, 3}, 6},
         256ull << 20, 0, 2},
        // one FBPA fused off: FBP 1 has half the memory, so the board is mixed
        {{"gk208", 0x108, 2, 2, {64, 64, 64, 0}, 64ull << 20, kepler_top(), 0x3, {2}, 1}, 128ull << 20, 64ull << 20, 2,
         Fw::kLegacy},
        {{"gk107", 0x0e7, 2, 1, {64, 64}, 64ull << 20, kepler_top(), 0x7, {2}, 2}, 128ull << 20, 0, 2, Fw::kNone},
        {{"gk110b", 0x0f1, 2, 1, {64, 64}, 64ull << 20, kepler_top(), 0x7, {2, 2}, 2}, 128ull << 20, 0, 2,
         Fw::kTooBig},
    };
}

// Synthetic firmware files: register lists in PGRAPH ranges the driver does not program itself.
struct GrFiles {
    std::vector<uint32_t> fecs_code, fecs_data, gpccs_code, gpccs_data;
    std::vector<fb::kep::GrInit> nonctx, ctx, bundle;
    std::vector<std::pair<uint32_t, uint32_t>> method; // av address, value

    explicit GrFiles(const Case& c) {
        std::mt19937 rng(c.cfg.chipset);
        auto words = [&](std::vector<uint32_t>& v, size_t n) {
            for (size_t i = 0; i < n; ++i) v.push_back(rng());
        };
        words(fecs_code, 3000 + c.cfg.chipset), words(fecs_data, 700), words(gpccs_code, 2100), words(gpccs_data, 300);
        for (uint32_t i = 0; i < 64; ++i) nonctx.push_back({0x408a00 + i * 4, uint32_t(rng())});
        for (uint32_t i = 0; i < 96; ++i) ctx.push_back({0x418e00 + i * 4, uint32_t(rng())});
        const uint32_t ids[] = {0x0038, 0x0039, 0x003a, 0x0e100, 0x1000, 0x1001, 0x1e100, 0x02a0};
        for (uint32_t i = 0; i < 40; ++i) bundle.push_back({ids[i % 8] + (i / 8) * 0x10 * (ids[i % 8] < 0x1000), i / 3});
        const uint32_t cls3d = c.cfg.chipset >= 0xf0 ? 0xa197 : 0xa097;
        for (uint32_t i = 0; i < 24; ++i) method.push_back({((0x800 + i * 0x40) >> 2) << 16 | cls3d, i / 4});
        for (uint32_t i = 0; i < 6; ++i) method.push_back({((0x200 + i * 4) >> 2) << 16 | 0x902d, 7});
        g_files.clear();
        if (c.fw == Fw::kNone) return;
        const std::string dir = std::string("nvidia/") + c.cfg.name + "/gr/";
        char legacy[32];
        std::snprintf(legacy, sizeof legacy, "nouveau/nv%02x_", c.cfg.chipset);
        auto ucode = [&](const char* name, const char* old, const std::vector<uint32_t>& v) {
            put(c.fw == Fw::kLegacy ? std::string(legacy) + old : dir + name + ".bin", v);
        };
        ucode("fecs_inst", "fuc409c", fecs_code), ucode("fecs_data", "fuc409d", fecs_data);
        ucode("gpccs_inst", "fuc41ac", gpccs_code), ucode("gpccs_data", "fuc41ad", gpccs_data);
        std::vector<uint32_t> w;
        for (const auto& e : nonctx) w.push_back(e.addr), w.push_back(e.data);
        put(dir + "sw_nonctx.bin", w), w.clear();
        for (uint32_t i = 0; i < ctx.size(); ++i) w.push_back(ctx[i].addr), w.push_back(i), w.push_back(ctx[i].data);
        put(dir + "sw_ctx.bin", w), w.clear();
        for (const auto& e : bundle) w.push_back(e.addr), w.push_back(e.data);
        put(dir + "sw_bundle_init.bin", w), w.clear();
        for (const auto& [a, v] : method) w.push_back(a), w.push_back(v);
        put(dir + "sw_method_init.bin", w);
    }
    static void put(const std::string& name, const std::vector<uint32_t>& v) {
        std::vector<uint8_t>& b = g_files[name];
        for (uint32_t x : v)
            for (int i = 0; i < 4; ++i) b.push_back(uint8_t(x >> (i * 8)));
    }
    static inline std::map<std::string, std::vector<uint8_t>> g_files;
    static bool load(void*, const char* name, fb::kep::FwFile& out, size_t min_bytes, size_t max_bytes) {
        auto it = g_files.find(name);
        if (it == g_files.end() || it->second.size() < min_bytes || it->second.size() > max_bytes) return false;
        out.data = static_cast<uint8_t*>(usr::malloc(it->second.size()));
        std::memcpy(out.data, it->second.data(), it->second.size());
        out.len = it->second.size();
        return true;
    }
};

// Register writes of one list, in order, all in the given model phase.
template <class L> void check_writes(sim::Gpu& g, const L& list, uint32_t phase, const char* what, const Case& c) {
    std::map<uint32_t, bool> addrs;
    for (const auto& e : list) addrs[e.addr] = true;
    size_t i = 0, bad = 0;
    for (const auto& w : g.gr_log) {
        if (!addrs.count(w.reg)) continue;
        if (i >= list.size() || w.reg != list[i].addr || w.val != list[i].data || w.phase != phase) ++bad;
        ++i;
    }
    CHECK(i == list.size() && !bad, "%s %s: %zu of %zu writes, %zu out of order or phase", c.cfg.name, what, i,
          list.size(), bad);
}

void check_gr(sim::Gpu& g, fb::kep::Device& d, const Case& c, const GrFiles& f) {
    auto padded = [](std::vector<uint32_t> v) { v.resize((v.size() + 63) & ~size_t{63}); return v; };
    CHECK(g.fecs.imem == padded(f.fecs_code) && g.fecs.dmem == f.fecs_data, "%s fecs upload", c.cfg.name);
    CHECK(g.gpccs.imem == padded(f.gpccs_code) && g.gpccs.dmem == f.gpccs_data, "%s gpccs upload", c.cfg.name);
    check_writes(g, f.nonctx, 0, "sw_nonctx", c);
    check_writes(g, f.ctx, 2, "sw_ctx", c);
    std::vector<std::pair<uint32_t, uint32_t>> want;
    for (const auto& e : f.bundle) want.emplace_back(e.addr, e.data);
    CHECK(g.bundles == want, "%s bundles: %zu of %zu", c.cfg.name, g.bundles.size(), want.size());
    want.clear();
    for (const auto& [a, v] : f.method) want.emplace_back((a & 0xffff) | ((a >> 16) << 2) << 14, v);
    CHECK(g.methods == want, "%s methods: %zu of %zu", c.cfg.name, g.methods.size(), want.size());
    const std::vector<uint32_t> cmds = {0x21, 0x10, 0x16, 0x25, 0x03, 0x09};
    CHECK(g.fecs_cmds == cmds, "%s fecs methods (%zu)", c.cfg.name, g.fecs_cmds.size());
    CHECK(d.gr.ctx_size == g.ctx_size && d.gr.topo.gpc_nr == c.cfg.tpcs.size(), "%s ctx size / topology", c.cfg.name);

    const auto& gr = d.gr;
    size_t bad = 0;
    for (uint32_t i = 0x100; i < g.ctx_size; i += 4) bad += g.rd32(gr.golden.vram + i) != (0xc0de0000u ^ i);
    CHECK(!bad, "%s golden image copy: %zu words differ", c.cfg.name, bad);
    const uint64_t list = g.rd32(gr.ctx.vram + 0x14) | uint64_t(g.rd32(gr.ctx.vram + 0x18)) << 32;
    const uint64_t inst = d.chans[size_t(gr.chan)].inst.vram;
    const sim::Xlat x = g.walk(inst, list);
    CHECK(g.rd32(gr.ctx.vram + 0x1c) == 1 && g.rd32(gr.ctx.vram + 0x10) == gr.mmio_pairs && x.ok &&
              x.phys == gr.mmio_list.vram,
          "%s context header", c.cfg.name);
    // the mmio list starts with the page pool, whose VA must reach the buffer
    const sim::Xlat pp = g.walk(inst, uint64_t(g.rd32(gr.mmio_list.vram + 4)) << 8);
    CHECK(g.rd32(gr.mmio_list.vram) == 0x40800c && pp.ok && pp.phys == gr.pagepool.vram, "%s mmio list", c.cfg.name);
    uint32_t ppc_writes = 0;
    for (const auto& w : g.gr_log)
        ppc_writes += w.reg >= 0x503000 && (w.reg & 0x7fff) >= 0x3000 && (w.reg & 0x7fff) < 0x3400 &&
                      (w.reg & 0x1ff) == 0xc0 && w.phase == 2;
    uint32_t ppcs = 0;
    for (uint8_t t : c.cfg.tpcs) ppcs += g.ppc_nr() == 2 && t > 1 ? 2 : 1;
    CHECK(ppc_writes == ppcs, "%s attribute buffer per PPC: %u of %u", c.cfg.name, ppc_writes, ppcs);
    const bool pgob = c.cfg.chipset == 0xe4 || c.cfg.chipset == 0xe6;
    CHECK((g.reg(0x020004) == 0x40000000) == pgob, "%s power-gating release", c.cfg.name);
}

void check_parsers() {
    using namespace fb::kep;
    const char* why = nullptr;
    gpu::Vec<GrInit> l;
    const uint8_t av[12] = {0, 0, 0x40, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    CHECK(!parse_av(av, 12, l, why) && parse_av(av, 8, l, why) && l.size() == 1 && l[0].addr == 0x400000,
          "av parser");
    uint32_t bad = 0;
    (void)l.push({0x100000, 0});
    CHECK(!check_regs(l, bad) && bad == 0x100000, "register outside PGRAPH accepted");
    l.clear();
    (void)l.push({0x20000, 0});
    CHECK(!check_bundles(l, bad) && bad == 0x20000, "bundle id 0x20000 accepted");
    const Chip* gk104 = chip_find(0xe4);
    gpu::Vec<GrMthd> m;
    const uint8_t other[8] = {0x34, 0x12, 0x10, 0, 0, 0, 0, 0}, ok[8] = {0x97, 0xa0, 0x10, 0, 5, 0, 0, 0};
    CHECK(!parse_methods(other, 8, *gk104, m, why), "method of a foreign class accepted");
    CHECK(parse_methods(ok, 8, *gk104, m, why) && m.size() == 1 && m[0].mthd == 0x40 && m[0].data == 5,
          "method parser");
}

uint32_t rd_px(const uint8_t* p, uint32_t bytes) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < bytes; ++i) v |= uint32_t(p[i]) << (i * 8);
    return v;
}
void wr_px(uint8_t* p, uint32_t bytes, uint32_t v) {
    for (uint32_t i = 0; i < bytes; ++i) p[i] = uint8_t(v >> (i * 8));
}

void check_vm(sim::Gpu& g, fb::kep::Device& d, const Case& c) {
    using namespace fb::kep;
    const uint64_t inst = d.chans[0].inst.vram;
    struct { uint64_t va, phys; uint32_t kind; } probes[] = {
        {kVmBase, 0, kKindPitch},
        {kVmBase + c.lower - (2ull << 20), c.lower - (2ull << 20), kKindPitch},
        {kVmBlBase + 0x123400, 0x123400, kKindBlColor},
        {kVmZ16Base + d.bar1_size - 4, d.bar1_size - 4, kKindZ16},
        {kVmZ24Base, 0, kKindZ24S8},
        {kVmZ32FBase + 0x20000, 0x20000, kKindZ32F},
        {kVmZ32S8Base + 0x40000, 0x40000, kKindZ32S8},
    };
    for (const auto& p : probes) {
        const sim::Xlat x = g.walk(inst, p.va);
        CHECK(x.ok && x.phys == p.phys && x.kind == p.kind, "%s va 0x%llx: %s phys 0x%llx kind 0x%x", c.cfg.name,
              (unsigned long long)p.va, x.why, (unsigned long long)x.phys, x.kind);
    }
    if (c.upper) {
        const uint64_t ub = g.upper_base, end = ub + c.upper - 4;
        const sim::Xlat x = g.walk(inst, kVmBase + end);
        CHECK(x.ok && x.phys == end, "%s upper vram not mapped: %s", c.cfg.name, x.why);
        uint64_t total = 0, largest = 0;
        uint32_t spans = 0;
        d.gpu_heap.free_stats(total, largest, spans);
        CHECK(spans >= 2 && total > c.upper - (2ull << 20), "%s upper vram not in the heap (%u spans)", c.cfg.name, spans);
    }
    const sim::Xlat beyond = g.walk(inst, kVmBlBase + d.bar1_size);
    CHECK(!beyond.ok, "%s block-linear alias reaches past BAR1", c.cfg.name);
}

void check_fifo(sim::Gpu& g, fb::kep::Device& d, const Case& c) {
    CHECK(g.reg(0x000204) == c.cfg.pbdmas, "%s pbdma mask 0x%x", c.cfg.name, g.reg(0x000204));
    const bool gr = c.fw == Fw::kFiles || c.fw == Fw::kLegacy;
    size_t ce_lists = 0;
    for (const auto& [id, l] : g.runlists) ce_lists += id != 0 && l.size() == 1;
    CHECK(ce_lists == 1 && g.runlists.size() == (gr ? 2u : 1u) && (!gr || g.runlists[0].size() == 1),
          "%s runlists: want the CE channel alone off the GR runlist", c.cfg.name);
    for (uint32_t i = 0; i < 32; ++i) {
        if (!(c.cfg.pbdmas & (1u << i))) continue;
        const uint32_t to = g.reg(0x04012c + i * 0x2000);
        CHECK(to == (c.cfg.chipset >= 0x106 ? 0x000f4240u : 0u), "%s pbdma %u timeout 0x%x", c.cfg.name, i, to);
    }
    CHECK(d.ce_chan == 0 && d.chans.size() == (gr ? 2u : 1u), "%s ce channel", c.cfg.name);
    CHECK(g.mthd_count["NVA06F_SET_OBJECT"] == (gr ? 5u : 1u), "%s SET_OBJECT count", c.cfg.name);
    CHECK(g.mthd_count["NVA06F_SEMAPHORED"] >= 1, "%s no fence", c.cfg.name);
}

void check_ltc(sim::Gpu& g, const Case& c) {
    CHECK(g.reg(0x17e8d8) == c.ltc_nr && g.reg(0x17e000) == c.ltc_nr, "%s ltc count %u/%u", c.cfg.name,
          g.reg(0x17e8d8), g.reg(0x17e000));
    CHECK(g.reg(0x17e8d4) != 0 && (g.reg(0x17e8c0) & 2) && !(g.reg(0x100c80) & 1), "%s ltc tag base / big pages",
          c.cfg.name);
}

// Random fills and copies through the hooks against a CPU reference of the same surface.
void check_2d(sim::Gpu& g, fb::FbDev* fb, const Case& c, uint32_t seed) {
    using fb::Area;
    std::mt19937 rng(seed);
    constexpr uint64_t kOff = 1 << 20;
    constexpr uint32_t kPitch = 4096, kRows = 96;
    uint8_t* vram = g.lower.data() + kOff;
    std::vector<uint8_t> ref(vram, vram + uint64_t{kPitch} * kRows);
    const uint32_t launches = g.launches;
    for (int it = 0; it < 120; ++it) {
        const uint32_t bytes = 1u << (rng() % 3);
        const uint32_t maxw = kPitch / bytes;
        const uint32_t w = 1 + rng() % 200, h = 1 + rng() % 40;
        uint32_t x = rng() % (maxw - w), y = rng() % (kRows - h);
        if (rng() % 2) {
            const uint32_t px = rng() & (bytes == 4 ? ~0u : (1u << (bytes * 8)) - 1);
            CHECK(fb->hw_fill_area(fb, Area{kOff, kPitch, x, y}, w, h, bytes, px), "%s fill refused", c.cfg.name);
            for (uint32_t r = 0; r < h; ++r)
                for (uint32_t i = 0; i < w; ++i) wr_px(&ref[(y + r) * kPitch + (x + i) * bytes], bytes, px);
        } else {
            // overlapping moves in the same surface half of the time
            uint32_t sx = rng() % (maxw - w), sy = rng() % (kRows - h);
            if (rng() % 2) {
                sx = std::min<uint32_t>(maxw - w - 1, x + rng() % 9);
                sy = std::min<uint32_t>(kRows - h - 1, y + rng() % 5);
                if (rng() % 2) std::swap(sx, x), std::swap(sy, y);
            }
            CHECK(fb->hw_copy_area(fb, Area{kOff, kPitch, x, y}, Area{kOff, kPitch, sx, sy}, w, h, bytes),
                  "%s copy refused", c.cfg.name);
            std::vector<uint8_t> tmp(uint64_t{w} * bytes * h);
            for (uint32_t r = 0; r < h; ++r)
                std::memcpy(&tmp[uint64_t{r} * w * bytes], &ref[(sy + r) * kPitch + sx * bytes], w * bytes);
            for (uint32_t r = 0; r < h; ++r)
                std::memcpy(&ref[(y + r) * kPitch + x * bytes], &tmp[uint64_t{r} * w * bytes], w * bytes);
        }
        if (it % 7 == 0) fb->hw_wait_idle(fb);
    }
    fb->hw_wait_idle(fb);
    size_t bad = 0, first = 0;
    for (size_t i = 0; i < ref.size(); ++i)
        if (ref[i] != vram[i] && !bad++) first = i;
    CHECK(!bad, "%s 2d: %zu bytes differ, first at row %zu byte %zu", c.cfg.name, bad, first / kPitch, first % kPitch);
    CHECK(g.launches > launches, "%s no copy launched", c.cfg.name);
    // 32-bit wrappers and rejected rectangles
    CHECK(fb->hw_fill_rect(fb, kOff, kPitch / 4, 3, 4, 5, 6, 0x00a1b2c3), "%s fill_rect", c.cfg.name);
    fb->hw_wait_idle(fb);
    CHECK(rd_px(vram + 4 * kPitch + 12, 4) == 0x00a1b2c3, "%s fill_rect pixel", c.cfg.name);
    CHECK(!fb->hw_fill_area(fb, Area{kOff, kPitch, kPitch / 4 - 2, 0}, 4, 1, 4, 0), "%s fill past the row taken",
          c.cfg.name);
    CHECK(!fb->hw_copy_area(fb, Area{fb->vram_bytes - 64, 4096, 0, 0}, Area{0, 4096, 0, 0}, 64, 2, 4),
          "%s copy past the BO range taken", c.cfg.name);
}

// Pitch -> block-linear -> pitch through the copy engine, the tiled bytes against the envytools formula.
void check_bl(sim::Gpu& g, fb::FbDev* fb, const Case& c, uint32_t seed) {
    using fb::kep::CeSurf;
    auto& d = fb::kep::dev(fb);
    std::mt19937 rng(seed * 7 + c.cfg.chipset);
    constexpr uint64_t kSrc = 4 << 20, kBl = 8 << 20, kDst = 12 << 20;
    size_t bad = 0, rt_bad = 0;
    for (int it = 0; it < 12; ++it) {
        CeSurf bl;
        bl.bh = uint8_t(rng() % 5), bl.bd = uint8_t(rng() % 3);
        bl.width = 64 + rng() % 1200, bl.height = 1 + rng() % 120, bl.depth = 1 + rng() % 5;
        bl.x = rng() % (bl.width / 2), bl.y = rng() % (bl.height / 2 + 1), bl.z = rng() % bl.depth;
        bl.va = fb::kep::kVmBlBase + kBl;
        const uint32_t w = 1 + rng() % (bl.width - bl.x), h = 1 + rng() % (bl.height - bl.y);
        CeSurf src, dst;
        src.va = fb::kep::kVmBase + kSrc, src.pitch = (w + 255) & ~255u;
        dst.va = fb::kep::kVmBase + kDst, dst.pitch = src.pitch;
        for (uint32_t i = 0; i < src.pitch * h; ++i) g.lower[kSrc + i] = uint8_t(rng());
        std::memset(&g.lower[kDst], 0, src.pitch * h);
        CHECK(fb::kep::ce_copy(d, bl, src, w, h) && fb::kep::ce_copy(d, dst, bl, w, h), "%s bl copy refused",
              c.cfg.name);
        fb->hw_wait_idle(fb);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint64_t o = sim::bl_offset(bl.x + x, bl.y + y, bl.z, bl.width, bl.height, bl.bh, bl.bd);
                bad += g.lower[kBl + o] != g.lower[kSrc + y * src.pitch + x];
                rt_bad += g.lower[kDst + y * dst.pitch + x] != g.lower[kSrc + y * src.pitch + x];
            }
    }
    CHECK(!bad && !rt_bad, "%s block-linear: %zu tiled, %zu round-trip bytes differ", c.cfg.name, bad, rt_bad);
    CeSurf over;
    over.va = fb::kep::kVmBlBase, over.width = 64, over.height = 8;
    CHECK(!fb::kep::ce_surf_ok(over, 65, 1) && !fb::kep::ce_surf_ok(over, 64, 9), "%s bl bounds", c.cfg.name);
}

uint32_t g_resets = 0, g_reset_engine = ~0u;

void check_lost(sim::Gpu& g, fb::FbDev* fb, const Case& c) {
    g_resets = 0, g_reset_engine = ~0u;
    fb->gpu_reset = [](fb::FbDev*, const fb::GpuReset& r) {
        ++g_resets;
        g_reset_engine = r.engine;
    };
    g.stalled = true;
    CHECK(fb->hw_fill_area(fb, fb::Area{1 << 20, 4096, 0, 0}, 16, 16, 4, 1), "%s fill before the stall", c.cfg.name);
    fb->hw_wait_idle(fb);
    CHECK(fb->hw_lost && g_resets == 1 && g_reset_engine == 0, "%s lost: hw_lost %d resets %u", c.cfg.name,
          fb->hw_lost, g_resets);
    CHECK(!fb->hw_fill_area && !fb->hw_copy_area && !fb->hw_2d_accel, "%s hooks kept after loss", c.cfg.name);
    CHECK(g.reg(0x800004) & 0x800, "%s channel not disabled", c.cfg.name);
}

void run_case(const Case& c, uint32_t seed) {
    sim::Gpu g(c.cfg);
    g_sim = &g;
    abi::PciDevInfo p{};
    p.vendor = abi::kPciVendNvidia;
    p.bar[0].flags = p.bar[1].flags = abi::kPciBarMapped;
    p.bar[0].size = p.bar[0].map_size = 16u << 20;
    p.bar[0].va = 0x10000;
    p.bar[1].size = p.bar[1].map_size = c.cfg.bar1;
    p.bar[1].va = reinterpret_cast<uintptr_t>(g.lower.data());
    p.fb_boot_bar = 1;
    p.fb_boot_off = 0;
    p.fb_boot_width = 1024, p.fb_boot_height = 768, p.fb_boot_pitch = 4096, p.fb_boot_bpp = 32;
    abi::IoRing ring{};
    GrFiles files(c);
    if (c.fw == Fw::kTooBig) g.uc_caps = 0x10 | 0x10 << 9;
    fb::FbDev* fb = fb::probe_nv_kepler_pci(ring, p);
    const char* want = c.fw == Fw::kNone      ? "gr: no ctxsw microcode (nvidia/<chip>/gr/fecs_inst.bin ...)"
                       : c.fw == Fw::kTooBig ? "gr: ctxsw microcode larger than the falcon memory"
                                             : ", gr";
    CHECK(fb && fb->hw_info && !std::strncmp(fb->hw_info, "ok", 2) && std::strstr(fb->hw_info, want), "%s probe: %s",
          c.cfg.name,
          fb && fb->hw_info ? fb->hw_info : "none");
    if (!fb || !fb->hw_fill_area) return;
    auto& d = fb::kep::dev(fb);
    CHECK(d.vram_size == c.lower, "%s vram 0x%llx", c.cfg.name, (unsigned long long)d.vram_size);
    CHECK(d.chip && d.chip->chipset == c.cfg.chipset, "%s chip", c.cfg.name);
    CHECK(g.bar1_vm && g.bar1_identity, "%s bar1 identity", c.cfg.name);
    CHECK(g.invalidates > 0, "%s no tlb invalidate", c.cfg.name);
    check_ltc(g, c);
    check_vm(g, d, c);
    check_fifo(g, d, c);
    if (c.fw == Fw::kFiles || c.fw == Fw::kLegacy) check_gr(g, d, c, files);
    check_2d(g, fb, c, seed);
    check_bl(g, fb, c, seed);
    for (const auto& e : g.errors) CHECK(false, "%s sim: %s", c.cfg.name, e.c_str());
    g.errors.clear();
    check_lost(g, fb, c);
    std::printf("%-7s vram %4llu MiB + %3llu MiB, %u copy launches, %zu sim errors\n", c.cfg.name,
                (unsigned long long)(c.lower >> 20), (unsigned long long)(c.upper >> 20), g.launches, g.errors.size());
}

void check_class_constants() {
    sim::Config cfg{"hdr", 0x0e4, 1, 1, {64}, 32ull << 20, {}, 1, {1}, 1};
    sim::Gpu g(cfg);
    CHECK(g.copy.value("NVA0B5_LAUNCH_DMA") == 0x300 && g.copy.value("NVA0B5_SET_REMAP_CONST_A") == 0x700 &&
              g.copy.value("NVA0B5_OFFSET_IN_UPPER") == 0x400 && g.copy.value("NVA0B5_LINE_LENGTH_IN") == 0x418,
          "copy engine method offsets differ from cla0b5.h");
    CHECK(g.host.value("NVA06F_SEMAPHOREA") == 0x10 && g.host.value("NVA06F_SET_OBJECT") == 0,
          "host method offsets differ from cla06f.h");
    CHECK(fb::nv::pb_hdr(fb::nv::kPbIncr, 0, 0x10, 4) >> 29 == g.host.value("NVA06F_DMA_SEC_OP_INC_METHOD"),
          "increasing method header");
}

} // namespace

namespace fb::nv {
uint32_t sim_rd(uint32_t reg) { return g_sim->mmio_rd(reg); }
void sim_wr(uint32_t reg, uint32_t v) { g_sim->mmio_wr(reg, v); }
void sim_log(const char* msg, size_t len) {
    if (std::getenv("KEP_LOG")) std::fwrite(msg, 1, len, stderr);
}
} // namespace fb::nv

namespace fb::kep {
bool gr_init_files(Device& d, abi::IoRing&) {
    d.fw_loader = {GrFiles::load, nullptr};
    return gr_init(d);
}
} // namespace fb::kep

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

int main(int argc, char** argv) {
    const uint32_t seed = argc > 1 ? uint32_t(std::strtoul(argv[1], nullptr, 0)) : 1;
    check_class_constants();
    check_parsers();
    for (const Case& c : cases()) run_case(c, seed);
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
