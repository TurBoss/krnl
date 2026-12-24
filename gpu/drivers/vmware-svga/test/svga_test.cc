// Host test of the VMware SVGA II driver against a model of the device: id and depth negotiation, modes, the FIFO with
// wrap-around and a slow host, fences, 2D commands against a reference image, the cursor in both forms; SVGA3D command
// buffers, object tables, MOBs, surfaces and DX render target views
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <sys/mman.h>
#include <unistd.h>

#include "drivers/vmware-svga/driver.cc"
#include "drivers/vmware-svga/gb.cc"
#include "drivers/vmware-svga/cmdbuf.cc"
#include "drivers/vmware-svga/test/emu.h"
#include "drivers/vmware-svga/test/emu3d.h"

namespace {

svgaemu::Device g_dev;
svgaemu::Gb3d g_gb;
std::string g_where;
uint32_t g_checks = 0, g_failed = 0;
constexpr uint16_t kPort = 0x1070;

void check(bool ok, const char* fmt, ...) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL [%s] ", g_where.c_str());
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

} // namespace

namespace usr { // the allocator of gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace fb::svga {
uint32_t port_in32(uint16_t p) {
    if (p == kPort + kValuePort) return g_dev.reg_read(g_dev.index);
    check(false, "read of port 0x%x", p);
    return 0;
}
void port_out32(uint16_t p, uint32_t v) {
    if (p == kPort + kIndexPort) g_dev.index = v;
    else if (p == kPort + kValuePort) g_dev.reg_write(g_dev.index, v);
    else check(false, "write of port 0x%x", p);
}
void host_yield() {
    g_dev.run();
    g_dev.poll_cursor();
    g_gb.poll();
}
uint64_t host_clock() {
    static uint64_t t = 0;
    return t += 10000; // 10 ms a call
}

// A memfd mapped in order for the CPU and page by page for the device, reversed and between inaccessible pages
struct HostMem {
    int fd;
    uint8_t *cpu, *dev;
    size_t bytes, dev_bytes;
};
std::map<uint32_t, HostMem> g_mem;
uint32_t g_shm = 0;

bool host_mem_alloc(uint32_t bytes, bool contiguous, DevMem& m) {
    bytes = (bytes + 4095u) & ~4095u;
    const uint32_t n = bytes / 4096u;
    const int fd = memfd_create("svga", 0);
    if (!n || fd < 0 || ftruncate(fd, bytes) != 0 || !m.bus.resize(n)) return false;
    HostMem h{fd, static_cast<uint8_t*>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)), nullptr, bytes, 0};
    if (h.cpu == MAP_FAILED) return false;
    if (contiguous) {
        for (uint32_t i = 0; i < n; ++i) m.bus[i] = reinterpret_cast<uintptr_t>(h.cpu) + uint64_t{i} * 4096u;
    } else {
        h.dev_bytes = size_t{2} * n * 4096u;
        h.dev = static_cast<uint8_t*>(mmap(nullptr, h.dev_bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        for (uint32_t i = 0; i < n; ++i) {
            void* p = mmap(h.dev + size_t{2} * (n - 1 - i) * 4096u, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd,
                           off_t{i} * 4096);
            m.bus[i] = reinterpret_cast<uintptr_t>(p);
        }
    }
    m.shm = ++g_shm, m.cpu = h.cpu, m.bytes = bytes;
    g_mem[m.shm] = h;
    return true;
}

void host_mem_free(DevMem& m) {
    auto it = g_mem.find(m.shm);
    if (it != g_mem.end()) {
        munmap(it->second.cpu, it->second.bytes);
        if (it->second.dev) munmap(it->second.dev, it->second.dev_bytes);
        close(it->second.fd);
        g_mem.erase(it);
    }
    m.shm = 0, m.bytes = 0, m.cpu = nullptr;
    m.bus.clear();
}
} // namespace fb::svga

namespace {

using svgaemu::Config;
using svgaemu::Device;
namespace S = fb::svga;

struct Case {
    Config cfg;
    uint32_t depths; // FbDev depths the driver should find
};

std::vector<Case> all_cases() {
    std::vector<Case> v;
    Config q; // QEMU -vga vmware: 32 bpp only, rect fill and copy, cursor through registers, no extended FIFO
    q.name = "qemu", q.qemu_surface = true, q.caps = Device::kCapRectFill | Device::kCapRectCopy | Device::kCapCursor | 0x40 | Device::kCapCursorBypass2;
    v.push_back({q, fb::kDepth32});
    Config w; // a Workstation-like host: 8-bit emulation, alpha cursor, extended FIFO with fences, reservations, bypass 3
    w.name = "workstation";
    w.caps = Device::kCapRectCopy | Device::kCapCursor | 0x40 | Device::kCapCursorBypass2 | Device::kCap8Bit |
             Device::kCapAlphaCursor | Device::kCapExtFifo | Device::kCapPitchlock;
    w.fifo_caps = Device::kFifoCapFence | Device::kFifoCapReserve | Device::kFifoCapBypass3 | Device::kFifoCapPitchlock;
    w.mem_regs = 291, w.bpps = {32, 16, 8}, w.pitch_align = 64, w.cmds_per_run = 1, w.fifo = 4096 + 20 * 1024;
    v.push_back({w, fb::kDepth32 | fb::kDepth16 | fb::kDepth8});
    Config o; // an old host: depth 15 at 16 bpp, packed 24, padded pitch, a minimal FIFO read slowly
    o.name = "small-fifo";
    o.caps = Device::kCapRectFill | Device::kCapRectCopy | Device::kCapCursor | Device::kCapCursorBypass2 | Device::kCap8Bit;
    o.bpps = {32, 24, 16, 8}, o.depth16 = 15, o.pitch_align = 16, o.cmds_per_run = 3, o.fifo = 4096 + 12 * 1024;
    o.vram = 8u << 20;
    v.push_back({o, fb::kDepth32 | fb::kDepth24 | fb::kDepth15 | fb::kDepth8});
    return v;
}

fb::FbDev* open(const Config& c) {
    g_dev.init(c);
    g_dev.error = [](const std::string& s) { check(false, "device: %s", s.c_str()); };
    if (c.caps & (1u << 27)) { // SVGA_CAP_GBOBJECTS: the SVGA3D model answers its registers
        g_dev.ext_read = [](uint32_t r, uint32_t& v) { return g_gb.reg_read(r, v); };
        g_dev.ext_write = [](uint32_t r, uint32_t v) { return g_gb.reg_write(r, v); };
        g_gb.legacy = [](const uint32_t* w, uint32_t n) { return g_dev.command(w, n); };
    }
    abi::PciDevInfo p{};
    p.vendor = 0x15ad, p.device = 0x0405;
    p.bar[0].flags = abi::kPciBarIo, p.bar[0].addr = kPort, p.bar[0].size = 16;
    p.bar[1].flags = abi::kPciBarMapped, p.bar[1].va = reinterpret_cast<uintptr_t>(g_dev.vram.data());
    p.bar[1].size = p.bar[1].map_size = g_dev.vram.size();
    p.bar[2].flags = abi::kPciBarMapped, p.bar[2].va = reinterpret_cast<uintptr_t>(g_dev.fifo.data());
    p.bar[2].size = p.bar[2].map_size = g_dev.fifo.size() * 4;
    static abi::IoRing ring;
    return fb::probe_vmware_svga_pci(ring, p);
}

uint32_t pack(const fb::FbDev& b, uint32_t rgb) { return gpu::fmt2d_pack_rgb(b.fmt, rgb); }

// Random fills, copies and CPU writes against a reference of the frame buffer
void test_2d(fb::FbDev* b, std::mt19937& rng, uint32_t ops) {
    const uint32_t bytes = b->bpp / 8, pitch = b->pitch;
    std::vector<uint8_t> ref(g_dev.vram.begin(), g_dev.vram.begin() + size_t{pitch} * b->height);
    auto px = [&](std::vector<uint8_t>& m, uint32_t x, uint32_t y) { return &m[size_t{y} * pitch + size_t{x} * bytes]; };
    auto rect = [&](uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) {
        w = 1 + rng() % std::min(b->width, 200u), h = 1 + rng() % std::min(b->height, 120u);
        x = rng() % (b->width - w + 1), y = rng() % (b->height - h + 1);
    };
    uint32_t hw = 0;
    if (pitch % bytes) { // the hooks count the pitch in pixels
        check(!b->hw_fill_rect || !b->hw_fill_rect(b, 0, pitch / bytes, 0, 0, 1, 1, 0), "fill at pitch %u taken", pitch);
        check(!b->hw_blit_2d || !b->hw_blit_2d(b, 0, 0, pitch / bytes, 0, 0, 1, 0, 1, 1), "copy at pitch %u taken", pitch);
        return;
    }
    for (uint32_t n = 0; n < ops; ++n) {
        uint32_t x, y, w, h;
        rect(x, y, w, h);
        const uint32_t kind = rng() % 3, v = rng() & (bytes == 4 ? 0xffffffu : (1u << b->bpp) - 1);
        if (n == ops / 4) g_dev.refresh(); // QEMU's screen takes the mode
        if (kind == 0 && b->hw_fill_rect && b->hw_fill_rect(b, 0, pitch / bytes, x, y, w, h, v)) {
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i)
                    for (uint32_t k = 0; k < bytes; ++k) px(ref, x + i, y + j)[k] = static_cast<uint8_t>(v >> (8 * k));
            ++hw;
        } else if (const uint32_t sx = rng() % (b->width - w + 1), sy = rng() % (b->height - h + 1);
                   kind == 1 && b->hw_blit_2d && b->hw_blit_2d(b, 0, 0, pitch / bytes, x, y, sx, sy, w, h)) {
            std::vector<uint8_t> t;
            for (uint32_t j = 0; j < h; ++j) t.insert(t.end(), px(ref, sx, sy + j), px(ref, sx, sy + j) + size_t{w} * bytes);
            for (uint32_t j = 0; j < h; ++j) memcpy(px(ref, x, y + j), &t[size_t{j} * w * bytes], size_t{w} * bytes);
            ++hw;
        } else { // the CPU draws after the device is idle, as gpu-srv does
            b->hw_wait_idle(b);
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) {
                    const uint8_t c = static_cast<uint8_t>(rng());
                    for (uint32_t k = 0; k < bytes; ++k) px(ref, x + i, y + j)[k] = px(g_dev.vram, x + i, y + j)[k] = c;
                }
        }
    }
    b->hw_wait_idle(b);
    size_t bad = 0;
    for (uint32_t y = 0; y < b->height; ++y) bad += memcmp(px(ref, 0, y), px(g_dev.vram, 0, y), size_t{b->width} * bytes) != 0;
    check(bad == 0, "%zu rows differ after %u ops (%u on the device)", bad, ops, hw);
    check(hw > ops / 4 || (!b->hw_fill_rect && !b->hw_blit_2d), "only %u of %u ops on the device", hw, ops);
    // The hooks leave what the device cannot do to others
    if (b->hw_fill_rect) {
        check(!b->hw_fill_rect(b, 4096, pitch / bytes, 0, 0, 1, 1, 0), "fill offscreen taken");
        check(!b->hw_fill_rect(b, 0, pitch / bytes + 1, 0, 0, 1, 1, 0), "fill of another pitch taken");
        check(!b->hw_fill_rect(b, 0, pitch / bytes, b->width - 1, 0, 2, 1, 0), "fill past the edge taken");
    }
    if (b->hw_blit_2d) check(!b->hw_blit_2d(b, 0, 8192, pitch / bytes, 0, 0, 0, 0, 1, 1), "copy from offscreen taken");
}

void test_cursor(fb::FbDev* b, std::mt19937& rng) {
    if (!b->hw_cursor) return;
    std::vector<uint32_t> img(64 * 64);
    for (uint32_t& p : img) p = (rng() & 1) ? 0xff000000u | (rng() & 0xffffff) : 0;
    const uint32_t defs = g_dev.cur_defs;
    // A command has to fit into the FIFO: the device reads only whole ones
    const bool alpha = g_dev.cfg.caps & Device::kCapAlphaCursor;
    const uint32_t words = alpha ? 6 + 64 * 64 : 8 + 2 * 64 + 64 * 64 * b->bpp / 32;
    if (words * 4 + 4 > g_dev.fifo_max() - g_dev.fifo_min()) {
        check(!b->hw_cursor_set(b, img.data(), 5, 7), "cursor of %u words taken", words);
        return;
    }
    check(b->hw_cursor_set(b, img.data(), 5, 7), "cursor set");
    b->hw_wait_idle(b);
    check(g_dev.cur_defs == defs + 1 && g_dev.cur_w == 64 && g_dev.cur_h == 64 && g_dev.cur_hx == 5 && g_dev.cur_hy == 7,
          "cursor defined %ux%u hot %u,%u", g_dev.cur_w, g_dev.cur_h, g_dev.cur_hx, g_dev.cur_hy);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 64 * 64 && g_dev.cur_argb.size() == 64 * 64; ++i) {
        const uint32_t want = g_dev.cur_alpha || !img[i] ? img[i] : 0xff000000u | g_dev.expand(pack(*b, img[i] & 0xffffff));
        bad += g_dev.cur_argb[i] != want;
    }
    check(bad == 0, "%u cursor pixels differ (alpha %d)", bad, g_dev.cur_alpha);
    check(b->hw_cursor_move(b, 100, -5, true), "cursor move");
    fb::svga::host_yield();
    check(g_dev.cur_x == 100 && g_dev.cur_y == -5 && g_dev.cur_on == 1, "cursor at %d,%d on %u", g_dev.cur_x, g_dev.cur_y, g_dev.cur_on);
    check(b->hw_cursor_move(b, 3, 4, false), "cursor hide");
    fb::svga::host_yield();
    check(g_dev.cur_x == 3 && g_dev.cur_y == 4 && g_dev.cur_on == 0, "cursor hidden at %d,%d on %u", g_dev.cur_x, g_dev.cur_y, g_dev.cur_on);
}

void test_fence(fb::FbDev* b) {
    const uint64_t t = b->hw_fence(b);
    check(t != 0, "fence token");
    uint32_t polls = 0;
    while (!b->hw_fence_passed(b, t) && polls < 100000) fb::svga::host_yield(), ++polls;
    check(b->hw_fence_passed(b, t), "fence %llu never passed", static_cast<unsigned long long>(t));
    if (g_dev.cfg.fifo_caps & Device::kFifoCapFence) check(g_dev.fences > 0 && g_dev.fifo[6] == static_cast<uint32_t>(t), "fence command");
}

void run_case(const Case& c, uint32_t ops, uint32_t seed) {
    std::mt19937 rng(seed);
    g_where = c.cfg.name;
    fb::FbDev* b = open(c.cfg);
    check(b != nullptr, "probe");
    if (!b) return;
    check(b->depths == c.depths, "depths 0x%x, expected 0x%x", b->depths, c.depths);
    check(g_dev.running() && b->width == 1024 && b->height == 768 && b->depth() == 32, "first mode %ux%u depth %u", b->width,
          b->height, b->depth());
    check(b->pitch == g_dev.pitch() && b->pixels == reinterpret_cast<volatile uint32_t*>(g_dev.vram.data()), "pitch %u", b->pitch);
    b->hw_wait_idle(b);
    check(!g_dev.updates.empty() && g_dev.updates.back().w == 1024 && g_dev.updates.back().h == 768, "update of the first mode");
    check(b->hw_fill_rect == nullptr || (g_dev.cfg.caps & Device::kCapRectFill), "fill hook without the capability");
    for (uint32_t depth : gpu::kDepths)
        if (!(c.depths & fb::depth_bit(depth))) check(!b->hw_set_mode(b, 800, 600, depth), "depth %u the device lacks", depth);
    test_fence(b);
    for (uint32_t depth : gpu::kDepths) {
        if (!(c.depths & fb::depth_bit(depth))) continue;
        g_where = std::string(c.cfg.name) + "/" + std::to_string(depth);
        const uint32_t w = 800 + (rng() % 8) * 3, h = 600;
        check(b->hw_set_mode(b, w, h, depth), "set mode %ux%u", w, h);
        check(b->width == w && b->height == h && b->depth() == depth && g_dev.width == w && g_dev.height == h &&
                  b->pitch == g_dev.pitch(), "mode %ux%u/%u, device %ux%u bpp %u", b->width, b->height, b->depth(), g_dev.width,
              g_dev.height, g_dev.bpp);
        if (depth == 8) {
            uint32_t bad = 0;
            for (uint32_t i = 0; i < 256; ++i) bad += g_dev.expand(i) != fb::rgb332_palette(i);
            check(bad == 0, "%u palette entries differ", bad);
        }
        test_2d(b, rng, ops);
        test_cursor(b, rng);
        b->hw_wait_idle(b);
        g_dev.updates.clear();
        b->hw_flush(b);
        b->hw_wait_idle(b);
        check(g_dev.updates.size() == 1 && g_dev.updates[0].w == w && g_dev.updates[0].h == h, "flush updates the screen");
    }
    check(!b->hw_set_mode(b, c.cfg.max_w + 1, 600, 32), "width past the maximum");
    if (c.cfg.fifo < 64 * 1024) check(g_dev.wraps > 0, "FIFO never wrapped");
    printf("%-12s %u depths, %u words, %u wraps, %u fills, %u copies, %u dropped, %u syncs\n", c.cfg.name,
           __builtin_popcount(c.depths), g_dev.words_read, g_dev.wraps, g_dev.fills, g_dev.copies, g_dev.dropped, g_dev.syncs);
}

constexpr uint32_t kGbCaps = 1u << 24 | 1u << 27 | 1u << 28 | 1u << 31; // command buffers, GB objects, DX, CAP2 (S:419-426)

Config dx_config() {
    Config c;
    c.name = "dx";
    c.caps = Device::kCapRectCopy | Device::kCapCursor | Device::kCapCursorBypass2 | Device::kCapExtFifo | kGbCaps;
    c.fifo_caps = Device::kFifoCapFence | Device::kFifoCapReserve;
    c.mem_regs = 291;
    return c;
}

std::string status_of(fb::FbDev* b) {
    gpu::Vec<char> out;
    b->hw_status(b, out);
    return std::string(out.data(), out.size());
}

// A surface's image after a readback, row by row as the device wrote it
bool image_is(const S::GbSurface& s, const std::vector<uint8_t>& want) {
    return memcmp(s.mob.data.cpu, want.data(), want.size()) == 0;
}

void test_3d(uint32_t seed) {
    std::mt19937 rng(seed);
    g_where = "dx";
    svgaemu::Gb3dConfig gc;
    gc.queue_depth = 3;
    g_gb.init(gc);
    g_gb.error = [](const std::string& s) { check(false, "%s", s.c_str()); };
    fb::FbDev* b = open(dx_config());
    check(b != nullptr, "probe");
    if (!b) return;
    S::SvgaDev& d = S::dev(b);
    check(d.gb.dx && !d.gb.ready && status_of(b).find(" dx=1 dx3d=0") != std::string::npos, "DX found: %s", status_of(b).c_str());
    check(S::gb_init(d), "set up");
    check(g_gb.running[0] && g_gb.contexts.size() == 1 && g_gb.contexts.begin()->second.mob != svgaemu::Gb3d::kInvalid &&
              g_gb.contexts.begin()->second.cot_bytes[0] == 4096, "queue, context and view table");
    for (uint32_t t = 0; t < 6; ++t) check(g_gb.ot[t].depth != svgaemu::Gb3d::kInvalid, "object table %u", t);

    // One page, one table page, two levels; 16-bit too
    struct Shape { uint32_t fmt, w, h; };
    const Shape shapes[] = {{S::kFmtB8G8R8A8Unorm, 32, 32}, {S::kFmtR8G8B8A8Unorm, 300, 200}, {S::kFmtB8G8R8X8Unorm, 1024, 600},
                            {S::kFmtR5G6B5, 64, 48}, {S::kFmtR32Float, 17, 9}};
    std::vector<S::GbSurface> surf(std::size(shapes));
    for (size_t i = 0; i < surf.size(); ++i) {
        const Shape& sh = shapes[i];
        check(S::surface_create(d, sh.fmt, sh.w, sh.h, S::kSurfBindRenderTarget | S::kSurfBindShaderResource, surf[i]),
              "surface %ux%u format %u", sh.w, sh.h, sh.fmt);
        S::GbSurface& s = surf[i];
        if (s.sid == S::kInvalidId) continue;
        const size_t bytes = size_t{s.w} * s.h * s.cpp;
        std::vector<uint8_t> want(bytes);
        for (uint8_t& v : want) v = static_cast<uint8_t>(rng());
        memcpy(s.mob.data.cpu, want.data(), bytes);
        check(S::surface_update(d, s, 0, 0, s.w, s.h) && S::cb_idle(d), "update");
        memset(s.mob.data.cpu, 0, bytes);
        check(S::surface_readback(d, s) && image_is(s, want), "round trip of %ux%u", s.w, s.h);
        const uint32_t bx = rng() % s.w, by = rng() % s.h, bw = 1 + rng() % (s.w - bx), bh = 1 + rng() % (s.h - by);
        for (uint32_t y = by; y < by + bh; ++y)
            for (uint32_t x = bx * s.cpp; x < (bx + bw) * s.cpp; ++x)
                s.mob.data.cpu[size_t{y} * s.w * s.cpp + x] = want[size_t{y} * s.w * s.cpp + x] = static_cast<uint8_t>(rng());
        check(S::surface_update(d, s, bx, by, bw, bh) && S::cb_idle(d), "update of a box");
        memset(s.mob.data.cpu, 0, bytes);
        check(S::surface_readback(d, s) && image_is(s, want), "box %u,%u %ux%u of %ux%u", bx, by, bw, bh, s.w, s.h);
    }
    check(!S::surface_update(d, surf[0], 1, 0, surf[0].w, 1), "update past the edge taken");
    check(g_gb.depth_seen[0] && g_gb.depth_seen[1] && g_gb.depth_seen[2], "page tables of depth 0, 1 and 2 (%u %u %u)",
          g_gb.depth_seen[0], g_gb.depth_seen[1], g_gb.depth_seen[2]);

    // More views than one page of the table holds: it grows twice and keeps the older ones
    std::vector<uint32_t> views, of;
    for (uint32_t i = 0; i < 300; ++i) {
        const uint32_t k = i % static_cast<uint32_t>(surf.size());
        const uint32_t v = S::rt_view_create(d, surf[k]);
        check(v != S::kInvalidId, "view %u", i);
        views.push_back(v), of.push_back(k);
    }
    check(S::cb_idle(d), "views sent");
    auto& rt = g_gb.contexts.begin()->second.rt;
    uint32_t bad = 0;
    for (size_t i = 0; i < views.size(); ++i) bad += !rt.count(views[i]) || rt[views[i]].sid != surf[of[i]].sid;
    check(rt.size() == views.size() && bad == 0 && g_gb.contexts.begin()->second.cot_bytes[0] == 16384,
          "%zu views, %u wrong, table of %u bytes", rt.size(), bad, g_gb.contexts.begin()->second.cot_bytes[0]);
    for (size_t i : {size_t{0}, size_t{3}, size_t{4}, size_t{151}, size_t{297}}) {
        const S::GbSurface& s = surf[of[i]];
        float c[4] = {static_cast<float>(rng() % 256) / 255.0f, 0.5f, static_cast<float>(rng() % 1000) / 999.0f, 1.0f};
        check(S::rt_view_clear(d, views[i], c) && S::surface_readback(d, s), "clear of view %u", views[i]);
        uint8_t px[4];
        svgaemu::Gb3d::encode(s.fmt, c, px);
        uint32_t wrong = 0;
        for (size_t p = 0; p < size_t{s.w} * s.h; ++p) wrong += memcmp(s.mob.data.cpu + p * s.cpp, px, s.cpp) != 0;
        check(wrong == 0, "%u pixels wrong after the clear of format %u", wrong, s.fmt);
    }

    // Fences: a token passes once the device has run its buffer, buffers stay in flight meanwhile
    const uint64_t t0 = b->hw_fence(b);
    for (uint32_t i = 0; i < 6; ++i) {
        const float c[4] = {0.25f * static_cast<float>(i % 4), 0, 0, 1};
        S::rt_view_clear(d, views[i], c);
        S::cb_flush(d);
    }
    const uint64_t t1 = b->hw_fence(b);
    check(t1 > t0 && !b->hw_fence_passed(b, t1), "fence %llu passed before the device ran it", static_cast<unsigned long long>(t1));
    b->hw_wait_idle(b);
    check(b->hw_fence_passed(b, t0) && b->hw_fence_passed(b, t1) && g_gb.max_queued > 1 && g_gb.queue_full > 0,
          "fences after idle; %u buffers queued at most, %u full", g_gb.max_queued, g_gb.queue_full);

    // A command the device refuses: it is skipped, the rest of its buffer and the buffers queued after it run
    uint32_t refused = 0;
    g_gb.error = [&](const std::string&) { ++refused; };
    float cc[3][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}};
    S::rt_view_clear(d, views[0], cc[0]);
    S::rt_view_clear(d, 4000, cc[0]);
    S::rt_view_clear(d, views[1], cc[1]);
    S::cb_flush(d);
    S::rt_view_clear(d, views[2], cc[2]);
    S::cb_flush(d);
    const uint32_t pre = g_gb.preempted;
    check(S::cb_idle(d) && refused == 1 && d.gb.errors == 1 && d.gb.error_cmd == S::kCmdDxClearRenderTargetView &&
              g_gb.preempted > pre, "refused clear: %u refused, %u errors, cmd %u, %u preempted", refused, d.gb.errors,
          d.gb.error_cmd, g_gb.preempted - pre);
    g_gb.error = [](const std::string& s) { check(false, "%s", s.c_str()); };
    for (uint32_t k = 0; k < 3; ++k) {
        const S::GbSurface& s = surf[of[k]];
        uint8_t px[4];
        svgaemu::Gb3d::encode(s.fmt, cc[k], px);
        check(S::surface_readback(d, s) && memcmp(s.mob.data.cpu, px, s.cpp) == 0, "clear %u around the refused one", k);
    }

    for (uint32_t v : views) S::rt_view_destroy(d, v);
    for (S::GbSurface& s : surf) S::surface_destroy(d, s);
    S::cb_idle(d);
    check(rt.empty() && g_gb.surfaces.empty() && g_gb.live_mobs() == 2, "%zu views, %zu surfaces, %zu MOBs left", rt.size(),
          g_gb.surfaces.size(), g_gb.live_mobs());
    S::gb_fini(d);
    S::cb_fini(d);
    bool tables = false;
    for (auto& t : g_gb.ot) tables |= t.depth != svgaemu::Gb3d::kInvalid;
    check(!tables && g_gb.contexts.empty() && !g_gb.running[0] && fb::svga::g_mem.empty(), "teardown: %zu allocations left",
          fb::svga::g_mem.size());
    check(g_gb.queue_full > 0 && g_gb.cmd_errors == 1 && g_gb.legacy_cmds > 0, "%u full queues, %u refused, %u FIFO commands",
          g_gb.queue_full, g_gb.cmd_errors, g_gb.legacy_cmds);
    printf("%-12s %u buffers, %u commands, %u updates, %u readbacks, %u clears, %u tables set, %u full\n", "dx", g_gb.buffers,
           g_gb.commands, g_gb.updates, g_gb.readbacks, g_gb.clears, g_gb.cotables, g_gb.queue_full);

    // Without the DXCONTEXT devcap nothing is set up
    g_where = "dx-none";
    g_gb.init(gc);
    g_gb.devcaps[95] = 0;
    b = open(dx_config());
    check(b && !S::dev(b).gb.dx && !S::gb_init(S::dev(b)) && S::dev(b).gb.cb && g_gb.contexts.empty() &&
              g_gb.ot[0].depth == svgaemu::Gb3d::kInvalid, "no DX context offered");
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t ops = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 400;
    const uint32_t seed = argc > 2 ? static_cast<uint32_t>(atoi(argv[2])) : 1;
    for (const Case& c : all_cases()) run_case(c, ops, seed);
    g_where = "svga-id-1";
    Config old;
    old.name = "svga-id-1", old.versions = 1;
    check(open(old) == nullptr, "a device without SVGA_ID_2 taken");
    test_3d(seed);
    printf("[svga] SUMMARY: %u checks, %u failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
