// The ingenic-sgx driver on the register model: its kernel requests answered by a mock ring, attached to a display that,
// like ingenic-lcdc, only flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "abi/syscall.h"
#include "scenes.h"

namespace fb { void attach_ingenic_sgx(abi::IoRing& ring, FbDev& display); }

namespace rig {
namespace {

// The kernel's side of the ring
struct Kernel {
    model::Sgx* m = nullptr;
    bool gpu = true, map_wc = true;
    struct Shm { uint32_t pages, handle; std::vector<uint32_t> pas; };
    std::map<uint32_t, Shm> shm;
    uint32_t next = 1, flushes = 0;
    std::string log;

    static constexpr uint64_t kBelow = uint64_t{1} << 32;
    int32_t call(const abi::Sqe& q);
} g_kernel;

int32_t Kernel::call(const abi::Sqe& q) {
    const auto out = [](uint64_t at, uint64_t v) { *reinterpret_cast<uint64_t*>(at) = v; };
    switch (static_cast<abi::OpCode>(q.opcode)) {
    case abi::OpCode::kDevMap: {
        if (q.op_flags != abi::kDevMapPlatform || q.aux[0] || !gpu) return abi::kErrNoEnt;
        abi::PlatformDevInfo d{};
        d.mmio_va = m->mmio(), d.mmio_size = static_cast<uint32_t>(m->mmio_size()), d.irq = 63, d.kind = abi::kPlatformPvrSgx;
        std::strcpy(d.compat, "ingenic,jz4780-sgx540");
        std::memcpy(reinterpret_cast<void*>(q.addr), &d, sizeof d);
        return 0;
    }
    case abi::OpCode::kDmaAlloc:
        check(q.aux[2] == kBelow, "DMA memory without the 4 GiB limit");
        if (q.op_flags == abi::kDmaShmPages) {
            const auto s = shm.find(q.handle);
            const uint64_t first = q.offset / 4096, n = q.len / 4096;
            if (s == shm.end() || n > abi::kDmaAllocMaxPages || first + n > s->second.pages) return abi::kErrInval;
            for (uint64_t i = 0; i < n; ++i) reinterpret_cast<uint64_t*>(q.aux[0])[i] = s->second.pas[first + i];
            return 0;
        } else {
            uint32_t pa = 0;
            uintptr_t va = 0;
            check(q.op_flags == abi::kDmaWc && q.len == 4096, "page mapped %x", q.op_flags);
            if (!m->alloc_page(pa, va)) return abi::kErrNoMem;
            out(q.aux[0], pa), out(q.aux[1], va);
            return 0;
        }
    case abi::OpCode::kUnmap: return m->free_page(q.addr), 0;
    case abi::OpCode::kShmCreate:
        check(q.op_flags == abi::kShmDmaPages && q.aux[2] == kBelow, "shared memory %x below %lx", q.op_flags, static_cast<unsigned long>(q.aux[2]));
        shm[next] = {static_cast<uint32_t>(q.len / 4096), 0, std::vector<uint32_t>(q.len / 4096)};
        return static_cast<int32_t>(next++);
    case abi::OpCode::kShmMap: {
        Shm& s = shm.at(q.handle);
        uintptr_t va = 0;
        if (!m->alloc_buf(s.pages, s.pas.data(), va, s.handle, q.op_flags & abi::kMapWc)) return abi::kErrNoMem;
        out(q.aux[0], va);
        return 0;
    }
    case abi::OpCode::kShmUnmap: m->free_buf(shm.at(q.handle).handle), shm.erase(q.handle); return 0;
    case abi::OpCode::kAdvise:
        check(q.op_flags == abi::kAdvCacheFlush, "advice %x", q.op_flags);
        m->cache_sync(reinterpret_cast<const void*>(q.addr), q.len), ++flushes;
        return 0;
    case abi::OpCode::kClock: {
        const uint64_t us = m->now_us();
        const abi::ClockTime t{us / 1000000, static_cast<uint32_t>(us % 1000000 * 1000), 0};
        std::memcpy(reinterpret_cast<void*>(q.addr), &t, sizeof t);
        return 0;
    }
    case abi::OpCode::kSleep: m->delay_us(q.op_flags * 1000); return 0;
    case abi::OpCode::kWrite: log.append(reinterpret_cast<const char*>(q.addr), q.len); return static_cast<int32_t>(q.len);
    default: return 1;
    }
}

// A display with ingenic-lcdc's hooks. A flip shows what memory holds at that moment.
struct Display {
    fb::FbDev fb;
    std::vector<std::string> calls;
    uint32_t shown = 0, at = 0;
} g_display;

uint32_t g_scanout_pa;
bool flip(uint32_t off, const char* how) {
    Display& d = g_display;
    d.at = off;
    g_kernel.m->drain();
    d.shown = g_kernel.m->gpu_read32(0x04000000u + off + (d.fb.width - 1) * 4); // the surface window: what the DMA reads
    d.calls.push_back(how);
    return true;
}
void mode(fb::FbDev& f, uint32_t w, uint32_t h) {
    f.width = w, f.height = h, f.pitch = (w * 4 + 127) & ~127u, f.fb_bytes = (size_t{f.pitch} * h + 4095) & ~size_t{4095};
}

void attached(uint32_t w, uint32_t h) {
    Display& d = g_display;
    d = {};
    model::Sgx m(540, 0x00010300);
    g_kernel = {}, g_kernel.m = &m;
    constexpr uint32_t kVram = 32u << 20;
    uintptr_t va = 0;
    g_scanout_pa = m.add_contiguous(kVram / 4096, va);
    fb::FbDev& f = d.fb;
    f.pixels = reinterpret_cast<volatile uint32_t*>(va), f.vram_bytes = kVram, f.fb_dma = f.vram_bus = g_scanout_pa;
    mode(f, w, h);
    f.hw_set_scanout = [](fb::FbDev*, uint32_t off, bool) { return flip(off, "set"); };
    f.hw_queue_scanout = [](fb::FbDev*, uint32_t off) { return flip(off, "queue"); };
    f.hw_set_mode = [](fb::FbDev* b, uint32_t mw, uint32_t mh, uint32_t) { return g_display.calls.push_back("mode"), mode(*b, mw, mh), true; };
    f.hw_status = [](fb::FbDev*, gpu::Vec<char>& o) { (void)o.fmt(" lcdc"); };
    f.hw_stop = [](fb::FbDev*) { g_display.calls.push_back("stop"); };

    abi::IoRing ring{};
    ring.mask = abi::kRingCapacity - 1;
    fb::attach_ingenic_sgx(ring, f);
    check(f.pipe_raster && f.pipe_raster_present && f.hw_wait_idle && !std::strcmp(f.hw_info, "ingenic-sgx540"), "attach: %s", g_kernel.log.c_str());
    check(g_kernel.log.find("SGX540 id 0x01140000 rev 0x00010300, 3D:") != std::string::npos && g_kernel.log.find("display memory 32 MiB") != std::string::npos,
          "log: %s", g_kernel.log.c_str());
    if (!f.pipe_raster) return;

    const Program& p = program("void main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; gl_FrontColor = gl_Color; }",
                               "void main() { gl_FragColor = gl_Color; }");
    const auto frame = [&](uint32_t off, uint32_t color) {
        P::State st;
        P::Surface s;
        s.mem = {reinterpret_cast<uintptr_t>(f.pixels) + off, uint64_t{f.pitch} * f.height};
        s.fmt = F::kB8G8R8A8Unorm, s.width = f.width, s.height = f.height, s.pitch = f.pitch;
        st.color[0] = s, st.ncolor = 1, st.vp = {0, 0, static_cast<float>(f.width), static_cast<float>(f.height), 0, 1};
        clear_on(f, st, abi::kPipeClearColor, color);
        check(draw_on(f, st, p, quad(-1, -1, 0, 0, 0, 0xff0000ffu)) == fb::FbDev::RasterResult::kSubmitted, "draw declined");
        return s;
    };
    const uint32_t back = static_cast<uint32_t>(f.fb_bytes), third = back * 2;
    // gpu-srv leaves the frame to hw_set_scanout; a queued flip comes after pipe_resolve_host
    frame(back, 0xff000011u);
    check(f.hw_set_scanout(&f, back, true) && d.at == back && d.shown == 0xff000011u, "%ux%u: flip shows %08x", w, h, d.shown);
    const P::Surface s = frame(third, 0xff000022u);
    check(f.pipe_resolve_host(&f, s.mem.vram, s.mem.size) && f.hw_queue_scanout(&f, third) && d.at == third && d.shown == 0xff000022u,
          "%ux%u: queued flip shows %08x", w, h, d.shown);
    check(f.pixels[third / 4 + w - 1] == 0xff000022u, "%ux%u: the CPU reads %08x", w, h, f.pixels[third / 4 + w - 1]);
    // A copy to the framebuffer, then the CPU's own view of it
    const P::Surface c = frame(back, 0xff000033u);
    check(f.pipe_raster_present(&f, c.mem.vram, c.pitch, {0, 0, w, h}) == fb::FbDev::RasterResult::kSubmitted, "%ux%u: present", w, h);
    f.hw_wait_idle(&f);
    check(f.pixels[w - 1] == 0xff000033u, "%ux%u: presented %08x", w, h, f.pixels[w - 1]);

    frame(back, 0xff000044u);
    check(f.hw_set_mode(&f, 640, 480, 32) && f.width == 640 && f.pitch == 2560 && d.calls.back() == "mode", "mode");
    frame(static_cast<uint32_t>(f.fb_bytes), 0xff000055u);
    check(f.hw_set_scanout(&f, static_cast<uint32_t>(f.fb_bytes), false) && d.shown == 0xff000055u, "after the mode set: %08x", d.shown);

    gpu::Vec<char> text;
    f.hw_status(&f, text);
    const std::string status(text.data(), text.size());
    check(status.find(" lcdc sgx=SGX540 rev=0x00010300 twod=0 threed=1") == 0 && status.find(" faults=0") != std::string::npos, "status:%s", status.c_str());
    check(g_kernel.flushes > 0, "no cache maintenance");
    f.hw_stop(&f);
    check(d.calls.back() == "stop" && m.live_allocs() == 1 && g_kernel.shm.empty(), "stop: %u allocations left", m.live_allocs() - 1);
    for (const auto& e : m.errors) check(false, "%ux%u: %s", w, h, e.c_str());
}

// Without the device, or with a core that does not answer, the display keeps its hooks
void not_there() {
    for (const bool gpu : {false, true}) {
        model::Sgx m(gpu ? 535 : 540, 0x00010201);
        g_kernel = {}, g_kernel.m = &m, g_kernel.gpu = gpu;
        fb::FbDev f;
        abi::IoRing ring{};
        ring.mask = abi::kRingCapacity - 1;
        fb::attach_ingenic_sgx(ring, f);
        check(!f.pipe_raster && !f.hw_wait_idle && !m.live_allocs(), "attached to no SGX540");
        check(gpu == (g_kernel.log.find("no core") != std::string::npos), "log: %s", g_kernel.log.c_str());
    }
}

} // namespace

void attach540() {
    attached(1280, 720);
    attached(1920, 1080);
    not_there();
}

} // namespace rig

intptr_t abi::sys_ring_enter(IoRing* ring, uintptr_t) {
    for (; ring->sq_head != ring->sq_tail; ++ring->sq_head) {
        const Sqe q = ring->sq[ring->sq_head & ring->mask];
        Cqe& c = ring->cq[ring->cq_tail & ring->mask];
        c = {}, c.user_data = q.user_data, c.result = rig::g_kernel.call(q);
        ++ring->cq_tail;
    }
    return 0;
}
