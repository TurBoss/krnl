// SGI VPro (Odyssey): probe, command ports, fences, board memory pool
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-vpro/vpro.h"

#include "common/klog.h"

namespace fb::vpro {

VproDev g_vpro;

namespace {
constexpr uint64_t kHangUs = 15000000; // Linux hang_timeout: a fence not reached for this long stops the board
constexpr uint32_t kChunk = 32;        // words between two FIFO polls
constexpr uint32_t kDescRing = 0x10000, kStageBytes = 0x40000;
constexpr uint64_t kDmaLimit = 1ull << 40; // Linux sets a 40-bit DMA mask

// Waits while cond() is false: spins first, then by milliseconds
template <typename F> bool wait_for(VproDev* d, F cond) {
    for (uint32_t i = 0; i < 2000; ++i)
        if (cond()) return true;
    const uint64_t start = now_us(d);
    while (!cond()) {
        if (d->dead) return false;
        if (now_us(d) - start > kHangUs) return false;
        sleep_us(d, 1000);
    }
    return true;
}
} // namespace

uint64_t now_us(VproDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }
void sleep_us(VproDev* d, uint32_t us) {
    if (d->ring) usr::sleep_ms(*d->ring, (us + 999) / 1000);
}

void fault(VproDev* d, const char* what) {
    if (!d->dead && d->ring) {
        usr::KlogLine(*d->ring).s("[vpro] ").s(what).s(": board stopped, flags ").x(rd(d, kFlags)).s(" status0 ").x(rd(d, kStatus0)).s(" strap ").x(rd(d, kStrap));
    }
    d->dead = true;
    d->base.hw_lost = true;
}

uint8_t* host(VproDev* d, uint64_t off) { return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels)) + off; }

// odsy_poll_dfifo_level: the FIFO level 0
bool poll_level(VproDev* d) {
    if (d->dead) return false;
    if (wait_for(d, [&] { return strap_level(rd(d, kStrap)) == 0; })) return true;
    fault(d, "FIFO level stays up");
    return false;
}

static bool wait_lowater(VproDev* d) {
    if (wait_for(d, [&] { return (rd(d, kStatus0) & kStatus0CfifoLw) != 0; })) return true;
    fault(d, "command FIFO stays above low water");
    return false;
}

// Bursts of 32 words after the level and low water polls, two words per 64-bit store
bool kport_write(VproDev* d, const uint32_t* w, uint32_t n) {
    for (uint32_t i = 0; i < n; i += kChunk) {
        if (!poll_level(d) || !wait_lowater(d)) return false;
        const uint32_t end = n < i + kChunk ? n : i + kChunk;
        uint32_t j = i;
        for (; j + 1 < end; j += 2) w64(d->mmio, kKernelPort, uint64_t{w[j]} << 32 | w[j + 1]);
        if (j < end) w32(d->mmio, kKernelPort, w[j]);
    }
    return true;
}

bool dbe_write(VproDev* d, uint32_t reg, uint32_t v) {
    if (!poll_level(d)) return false;
    w64(d->mmio, kDbePort, uint64_t{dbe_hdr(kDbeWrite, reg, 1)} << 32 | v);
    return true;
}

bool dbe_op7(VproDev* d, uint32_t reg, uint32_t v) {
    if (!poll_level(d)) return false;
    w64(d->mmio, kDbePort, uint64_t{dbe_hdr(kDbeOp7, reg, 1)} << 32 | v);
    return true;
}

// Headers and data as 64-bit stores, n even, the level polled every 16 stores
bool dbe_stream(VproDev* d, const uint32_t* w, uint32_t n) {
    if (n & 1) return false;
    for (uint32_t i = 0; i < n; i += 2) {
        if (!(i % 32) && !poll_level(d)) return false;
        w64(d->mmio, kDbePort, uint64_t{w[i]} << 32 | w[i + 1]);
    }
    return true;
}

uint32_t dbe_read(VproDev* d, uint32_t reg) { return rd(d, dbe_rd(reg)); }

bool submit(VproDev* d) {
    if (d->cmd.empty()) return !d->dead;
    const bool ok = !d->dead && !d->cmd.failed() && kport_write(d, d->cmd.data(), static_cast<uint32_t>(d->cmd.size()));
    if (d->cmd.failed()) fault(d, "out of memory for command words");
    d->cmd.reset();
    return ok;
}

// The 16-bit token the board wrote tells completions apart while fewer than 0x8000 are in flight
static void fence_update(VproDev* d) {
    const uint16_t h = abi::be16_to_cpu(d->hwr[kSlotKernel]);
    const uint64_t c = d->emitted - static_cast<uint16_t>(static_cast<uint16_t>(d->emitted) - h);
    if (c <= d->emitted && c > d->retired) d->retired = c;
}

uint64_t fence(VproDev* d) {
    if (d->emitted + 1 - d->retired >= 0x4000) (void)fence_wait(d, d->emitted - 0x3000);
    const uint64_t seq = d->emitted + 1;
    put(d, kCmdToken, kSlotKernel, seq & 0xffff);
    d->emitted = seq;
    (void)submit(d);
    return seq;
}

bool fence_wait(VproDev* d, uint64_t seq) {
    fence_update(d);
    if (d->retired >= seq) return true;
    // a read pushes the board's posted token write to host memory (libGLcore reads after a token)
    const bool ok = wait_for(d, [&] {
        (void)rd(d, kStatus0);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        fence_update(d);
        return d->retired >= seq;
    });
    if (!ok) fault(d, "fence not reached");
    return ok && !d->dead;
}

bool idle(VproDev* d) { return !d->dead && fence_wait(d, fence(d)); }

// First fit over the free runs, sorted by base
bool board_alloc(VproDev* d, uint32_t units, uint32_t align, uint32_t& base) {
    for (size_t i = 0; i < d->free.size(); ++i) {
        Extent& e = d->free[i];
        const uint32_t a = (e.base + align - 1) & ~(align - 1);
        if (a < e.base || a - e.base + uint64_t{units} > e.units) continue;
        const Extent tail{a + units, e.base + e.units - (a + units)};
        const uint32_t head = a - e.base;
        base = a;
        if (head) {
            e.units = head;
            if (tail.units) {
                if (!d->free.push(tail)) return false;
                for (size_t j = d->free.size() - 1; j > i + 1; --j) d->free[j] = d->free[j - 1];
                d->free[i + 1] = tail;
            }
        } else if (tail.units) {
            e = tail;
        } else {
            for (size_t j = i; j + 1 < d->free.size(); ++j) d->free[j] = d->free[j + 1];
            d->free.pop();
        }
        return true;
    }
    return false;
}

void board_free(VproDev* d, uint32_t base, uint32_t units) {
    size_t i = 0;
    while (i < d->free.size() && d->free[i].base < base) ++i;
    if (!d->free.push({})) return;
    for (size_t j = d->free.size() - 1; j > i; --j) d->free[j] = d->free[j - 1];
    d->free[i] = {base, units};
    if (i + 1 < d->free.size() && d->free[i].base + d->free[i].units == d->free[i + 1].base) {
        d->free[i].units += d->free[i + 1].units;
        for (size_t j = i + 1; j + 1 < d->free.size(); ++j) d->free[j] = d->free[j + 1];
        d->free.pop();
    }
    if (i && d->free[i - 1].base + d->free[i - 1].units == d->free[i].base) {
        d->free[i - 1].units += d->free[i].units;
        for (size_t j = i; j + 1 < d->free.size(); ++j) d->free[j] = d->free[j + 1];
        d->free.pop();
    }
}

void hw_flush_hook(FbDev* self) { (void)submit(dev_of(self)); }

// The board is done and every surface it holds newer is back in host memory
void hw_wait_idle_hook(FbDev* self) {
    VproDev* d = dev_of(self);
    if (d->dead) return;
    (void)idle(d);
    flush_all(d);
}

namespace {

uint64_t hw_fence_hook(FbDev* self) { return fence(dev_of(self)); }
bool hw_fence_passed_hook(FbDev* self, uint64_t token) {
    VproDev* d = dev_of(self);
    if (d->dead) return true;
    (void)rd(d, kStatus0);
    fence_update(d);
    return d->retired >= token;
}

void hw_status_hook(FbDev* self, gpu::Vec<char>& out) {
    const VproDev* d = dev_of(self);
    auto str = [&](const char* s) { out.append(s, __builtin_strlen(s)); };
    auto num = [&](const char* key, uint64_t v) {
        char s[24];
        int n = 0;
        do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        str(" "), str(key), str("=");
        while (n) out.append(&s[--n], 1);
    };
    str(" model="), str(d->model);
    num("buzz", d->buzz_major), num("buzz_minor", d->buzz_minor), num("board_mib", d->mem_bytes >> 20), num("board_rev", d->rev);
    num("direct_dma", d->direct_dma), num("fills", d->fills), num("copies", d->copies), num("monos", d->monos);
    num("uploads", d->uploads), num("up_bytes", d->up_bytes), num("readbacks", d->readbacks), num("rb_bytes", d->rb_bytes);
    num("triangles", d->triangles), num("clears", d->clears), num("fences", d->emitted), num("dead", d->dead);
}

bool hw_set_hook(FbDev* self, const char* key, size_t len, uint32_t value) {
    VproDev* d = dev_of(self);
    if (len == 10 && !__builtin_memcmp(key, "direct_dma", 10)) {
        hw_wait_idle_hook(self);
        d->direct_dma = value != 0;
        return true;
    }
    return false;
}

// odsyGatherInfo: widget ID revision, strap word
bool identify(VproDev* d) {
    static const uint32_t mib[] = {32, 64, 128, 32};
    d->widget_id = rd(d, kWidId);
    if ((d->widget_id >> 12 & 0xffff) != kPartOdyssey) return false;
    d->strap = rd(d, kStrap);
    d->rev = strap_rev(d->strap);
    d->mem_bytes = uint64_t{mib[strap_mem(d->strap)]} << 20;
    const uint32_t n = d->widget_id >> 28;
    d->buzz_major = n >= 9 ? 1 : 0;
    d->buzz_minor = n >= 9 ? n - 8 : n;
    const bool b = d->buzz_major == 1;
    d->model = d->mem_bytes == 32u << 20 ? (b ? "V10" : "V6") : d->mem_bytes == 128u << 20 ? (b ? "V12" : "V8") : (b ? "VPRO+" : "VPRO");
    return true;
}

// The display set the PROM left (odsy_mm_init without ConfigFb): main layer, overlay, the pool behind them
bool mem_init(VproDev* d) {
    d->scan_base = dbe_read(d, kDbeMainBase);
    d->scan_pitch16 = dbe_read(d, kDbePitch);
    d->scan_depth = dbe_read(d, kDbeDepth);
    const uint32_t ovl = dbe_read(d, kDbeOvlBase);
    d->prom_w = dbe_read(d, kDbeWidth), d->prom_h = dbe_read(d, kDbeHeight);
    if (d->scan_base != kFbBase || !d->scan_pitch16 || d->scan_pitch16 > 256) d->scan_base = kFbBase, d->scan_pitch16 = tile_cols(d->prom_w ? d->prom_w : 1280);
    if (d->prom_w < 640 || d->prom_w > d->scan_pitch16 * kTilePx || d->prom_h < 480 || d->prom_h > 2048)
        d->prom_w = 1280 < d->scan_pitch16 * kTilePx ? 1280 : d->scan_pitch16 * kTilePx, d->prom_h = 1024;
    // only the 8-byte set has traced X words for all objects (docs/VPRO.md)
    if (d->scan_depth != 2) return false;
    const uint32_t rows = (d->prom_h + kTilePx - 1) / kTilePx;
    const uint64_t main = uint64_t{d->scan_pitch16} * rows * kTilePx * kTilePx * depth_bytes(d->scan_depth) / kUnit;
    d->ovl_base = ovl ? ovl : static_cast<uint32_t>((d->scan_base + main + 0x7ff) & ~0x7ffull);
    const uint64_t ovl_end = d->ovl_base + uint64_t{d->scan_pitch16} * rows * kTilePx * kTilePx * 2 / kUnit;
    const uint64_t end = (ovl_end + 2047) & ~2047ull, units = d->mem_bytes / kUnit;
    if (end >= units) return false;
    d->pool_base = static_cast<uint32_t>(end), d->pool_end = static_cast<uint32_t>(units);
    d->free.reset();
    if (!d->free.push({d->pool_base, d->pool_end - d->pool_base})) return false;
    d->objs.reset();
    if (!d->objs.resize(1)) return false;
    Obj& m = d->objs[0];
    m.live = m.main = true, m.base = d->scan_base, m.pitch16 = d->scan_pitch16, m.w = d->scan_pitch16 * kTilePx, m.h = d->prom_h;
    d->cur_w = d->prom_w, d->cur_h = d->prom_h;
    return true;
}

bool dma_buf(abi::IoRing& ring, uint32_t bytes, DmaBuf& out) {
    uint64_t pa = 0, va = 0;
    auto q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, 0, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa), q.aux[1] = reinterpret_cast<uintptr_t>(&va), q.aux[2] = kDmaLimit;
    if (usr::ring_call(ring, q) != 0 || !va) return false;
    out.va = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)), out.bus = pa, out.bytes = bytes;
    return true;
}

// Host memory behind FbDev::pixels: pages the board reaches, their bus addresses for the descriptors
bool host_init(abi::IoRing& ring, VproDev* d, uint64_t bytes) {
    auto q = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes), abi::kShmDmaPages, 0);
    q.aux[2] = kDmaLimit;
    const int32_t id = usr::ring_call(ring, q);
    if (id <= 0) return false;
    d->host_shm = static_cast<uint32_t>(id);
    uint64_t va = 0;
    q = usr::make_sqe(abi::OpCode::kShmMap, d->host_shm, 0, 0, 0, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(ring, q) != 0 || !va) return false;
    if (!d->host_bus.resize(bytes / d->page)) return false;
    q = usr::make_sqe(abi::OpCode::kDmaAlloc, d->host_shm, 0, static_cast<uint32_t>(bytes), abi::kDmaShmPages, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(d->host_bus.data());
    if (usr::ring_call(ring, q) != 0) return false;
    d->base.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(va));
    d->base.vram_bytes = bytes;
    return true;
}

} // namespace

bool setup(VproDev* d) {
    if (!identify(d) || !mem_init(d)) return false;
    // host write region: the 64 KiB aligned half of twice its size (odsyInitHwWrRgn)
    d->hwr_bus = (d->hwr_mem.bus + kHwrBytes - 1) & ~uint64_t{kHwrBytes - 1};
    d->hwr = reinterpret_cast<volatile uint16_t*>(d->hwr_mem.va + (d->hwr_bus - d->hwr_mem.bus));
    __builtin_memset(const_cast<uint16_t*>(d->hwr), 0, kHwrBytes);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    wr(d, kHwrHi, static_cast<uint32_t>(d->hwr_bus >> 32));
    wr(d, kHwrLo, static_cast<uint32_t>(d->hwr_bus));
    d->emitted = d->retired = 0;
    FbDev& b = d->base;
    b.name = "sgi-vpro";
    b.hw_present = b.hw_2d_accel = b.hw_3d_accel = true;
    b.width = d->prom_w, b.height = d->prom_h, b.pitch = d->prom_w * 4, b.bpp = 32;
    b.set_depth(32);
    b.depths = kDepth32;
    b.fb_bytes = uint64_t{b.pitch} * b.height;
    b.hw_flush = hw_flush_hook, b.hw_wait_idle = hw_wait_idle_hook;
    b.hw_fence = hw_fence_hook, b.hw_fence_passed = hw_fence_passed_hook;
    b.hw_status = hw_status_hook, b.hw_set = hw_set_hook;
    init_2d(b);
    init_pipe(b);
    default_state(d);
    return display_init(d) && idle(d);
}

} // namespace fb::vpro

namespace fb {
using namespace vpro;

FbDev* probe_sgi_vpro(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformSgiOdyssey || !dev.mmio_va || dev.mmio_size < kMapSize) return nullptr;
    VproDev& d = g_vpro;
    d = VproDev{};
    d.ring = &ring, d.mmio = static_cast<uintptr_t>(dev.mmio_va);
    if (!identify(&d)) return nullptr;
    // the host copy of every surface: as large as board memory
    if (!dma_buf(ring, 2 * kHwrBytes, d.hwr_mem) || !dma_buf(ring, kDescRing, d.desc) || !dma_buf(ring, kStageBytes, d.stage) ||
        !host_init(ring, &d, d.mem_bytes)) {
        usr::KlogLine(ring).s("[vpro] no DMA memory");
        return nullptr;
    }
    if (!setup(&d)) {
        usr::KlogLine(ring).s("[vpro] ").s(d.model).s(": display set not usable (depth code ").u(d.scan_depth).s(")");
        return nullptr;
    }
    usr::KlogLine(ring).s("[vpro] ").s(d.model).s(", Buzz ").s(d.buzz_major ? "B" : "A").s(" minor ").u(d.buzz_minor).s(", ").u(d.mem_bytes >> 20)
        .s(" MiB, ").s(d.rev ? "AMI" : "ICS").s(" PLL, display set ").u(d.prom_w).s("x").u(d.prom_h).s(", pool from unit ").x(d.pool_base);
    return &d.base;
}

} // namespace fb
