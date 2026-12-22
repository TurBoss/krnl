// sis-300: probe, engine setup, the command queue, idle, fences and lockups of the SiS 6326 and 300 series
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sis-300/sis300.h"

#include "common/klog.h"
#include "common/pci_client.h"

namespace fb::sis300 {

SisDev g_sis;

namespace {

constexpr uint64_t kLockupUs = 2000000; // as the DRM driver: no progress of the queue for 2 s
constexpr uint32_t kSpinPolls = 2000;

uint64_t now_us(SisDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

// Free entries of the command queue, with the margin the DRI1 driver kept
int32_t queue_len(SisDev* d) {
    if (is6326(d)) return static_cast<int32_t>(r32(d->mmio, k6Status3d) >> 16 & 0xfffu) - kQueueMargin;
    return static_cast<int32_t>(r32(d->mmio, kQueue) & kQueueLenMask) - kQueueMargin;
}
uint32_t queue_status(SisDev* d) { return r32(d->mmio, is6326(d) ? k6Status3d : kQueue); }

bool idle_once(SisDev* d) {
    if (is6326(d)) return !(r32(d->mmio, k6Status) & k6Busy) && (r32(d->mmio, k6Status3d) & k6Idle3d);
    return (r32(d->mmio, kQueue) & kEngIdle) == kEngIdle;
}

// No reset sequence is known: a locked up engine keeps its work and the driver draws no more
void lockup(SisDev* d, const char* what) {
    if (d->hung) return;
    d->hung = true, d->base.hw_lost = true, d->queue_free = 0;
    ++d->lockups;
    if (d->ring) usr::KlogLine(*d->ring).s("[sis] ").s(what).s(", status ").x(queue_status(d)).s(": drawing disabled");
    if (d->base.gpu_reset) {
        GpuReset r;
        r.ok = false;
        d->base.gpu_reset(&d->base, r);
    }
}

} // namespace

// Waits until entries register writes fit into the command queue; the timeout restarts while it drains
bool sis_queue_wait(SisDev* d, int32_t entries) {
    if (d->queue_free >= entries) return d->queue_free -= entries, true;
    if (d->hung) return false;
    d->queue_free = queue_len(d);
    if (d->queue_free >= entries) return d->queue_free -= entries, true;
    int32_t last = d->queue_free;
    uint64_t start = now_us(d);
    for (uint32_t polls = 0;; ++polls) {
        d->queue_free = queue_len(d);
        if (d->queue_free >= entries) break;
        if (d->queue_free != last) {
            last = d->queue_free, start = now_us(d), polls = 0;
            continue;
        }
        if (polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > kLockupUs) return lockup(d, "command queue stalled"), false;
        usr::sleep_ms(*d->ring, 1);
    }
    d->queue_free -= entries;
    return true;
}

void sis_out(SisDev* d, uint32_t reg, uint32_t v) {
    if (d->queue_free > 0) --d->queue_free;
    else if (!sis_queue_wait(d, 1)) return;
    w32(d->mmio, reg, v);
    d->work = true;
}
void sis_out16(SisDev* d, uint32_t reg, uint16_t v) {
    if (d->queue_free > 0) --d->queue_free;
    else if (!sis_queue_wait(d, 1)) return;
    w16(d->mmio, reg, v);
    d->work = true;
}
void sis_out8(SisDev* d, uint32_t reg, uint8_t v) {
    if (d->queue_free > 0) --d->queue_free;
    else if (!sis_queue_wait(d, 1)) return;
    w8(d->mmio, reg, v);
    d->work = true;
}

// The X driver checks three times: the 2D engine reports idle too early
bool sis_idle(SisDev* d) {
    for (uint32_t i = 0; i < 3; ++i)
        if (!idle_once(d)) return false;
    return true;
}

bool sis_wait_engine(SisDev* d) {
    if (d->hung) return false;
    if (!d->work) return true;
    sis_mb();
    const uint64_t start = now_us(d);
    uint32_t last = queue_status(d);
    for (uint32_t polls = 0; !sis_idle(d); ++polls) {
        if (const uint32_t s = queue_status(d); s != last) last = s, polls = 0;
        if (polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > kLockupUs) return lockup(d, "engine lockup"), false;
        usr::sleep_ms(*d->ring, 1);
    }
    d->work = false, d->queue_free = 0, d->done = d->seq;
    return true;
}

void sis_wait_idle(FbDev* self) { sis_wait_engine(sis(self)); }

// The 3D block reads all ones and ignores writes while SR39 D2 is clear; BIOS mode sets clear it and the queue split
void sis_enable_3d_6326(SisDev* d) {
    if (!(d->io.sr(0x39) & 0x04)) d->io.sr_rmw(0x39, 0xff, 0x04);
    if ((d->io.sr(0x3c) & 0x03) != 0x03) d->io.sr_rmw(0x3c, 0xff, 0x03);
}

namespace {

void sis_flush(FbDev* self) { sis_mb(), (void)self; }

// Tokens are the number of the last work sent; the engine has no completion counter, an idle engine has done all
uint64_t sis_fence(FbDev* self) {
    SisDev* d = sis(self);
    if (d->work) ++d->seq, d->work = false, d->pending = true;
    return d->seq;
}
bool sis_fence_passed(FbDev* self, uint64_t token) {
    SisDev* d = sis(self);
    if (token <= d->done) return true;
    if (d->hung || !sis_idle(d)) return false;
    d->done = d->seq, d->pending = false;
    return token <= d->done;
}

void put_num(gpu::Vec<char>& out, const char* key, uint64_t v) {
    char s[24];
    int n = 0;
    do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
    while (v);
    out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
    while (n) out.append(&s[--n], 1);
}

void sis_status(FbDev* self, gpu::Vec<char>& out) {
    const SisDev* d = sis(self);
    put_num(out, "vram_kb", d->vram_real >> 10), put_num(out, "engine_kb", d->engine_end >> 10);
    put_num(out, "triangles", d->triangles), put_num(out, "fills", d->fills), put_num(out, "blits", d->blits);
    put_num(out, "lockups", d->lockups), put_num(out, "fog_table", d->fog_table);
    if (d->mode_clock) put_num(out, "pixel_khz", d->mode_clock);
}

bool sis_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    SisDev* d = sis(self);
    if (len == 9 && !__builtin_memcmp(key, "fog_table", 9) && !is6326(d)) return d->fog_table = value != 0, true;
    return false;
}

void sis_stop(FbDev* self) { sis_wait_engine(sis(self)); }

uint32_t vram_6326(const vga::Io& io) {
    static constexpr uint8_t kMb[8] = {1, 2, 4, 0, 0, 2, 4, 8};
    const uint8_t cfg = io.sr(0x0c);
    return uint32_t{kMb[((cfg & 0x10) >> 2) | ((cfg & 0x06) >> 1)]} << 20;
}

// 540/630/730: the shared memory area in the host bridge (sis300Setup), else SR14 like the 300
uint32_t vram_300(SisDev* d) {
    if (d->gen == Gen::k630 && d->ring) {
        uint32_t c60 = 0, c64 = 0;
        if (usr::pci_cfg_read32(*d->ring, 0, 0x60, &c60) && usr::pci_cfg_read32(*d->ring, 0, 0x64, &c64) && (c60 >> 24 & 0x80)) {
            uint32_t size = 1u << (((c60 >> 24 & 0x70) >> 4) + 21);
            if ((c64 & 0x30) == 0x30) size <<= 1;
            return size;
        }
    }
    return ((d->io.sr(0x14) & 0x3fu) + 1u) << 20;
}

// Linear aperture, relocated I/O, MMIO and both engines on (sis_hw_init); the turbo queue like SiSEnableTurboQueue
bool init_300(SisDev* d, uint64_t bar0) {
    const vga::Io& io = d->io;
    const uint8_t sr20 = io.sr(0x20);
    if ((sr20 & 0x81) != 0x81) io.sr(0x20, sr20 | 0x80 | 0x20 | 0x01);
    const uint8_t sr1e = io.sr(0x1e);
    if ((sr1e & 0x5a) != 0x5a) io.sr(0x1e, sr1e | 0x42 | 0x18);
    d->vram_real = vram_300(d);
    if (d->vram_real > bar0) d->vram_real = static_cast<uint32_t>(bar0);
    if (d->vram_real < 4u << 20) return false;
    // 512 KB queue below the top megabyte's cursor area, the DRM driver keeps the whole megabyte
    uint32_t tq = d->vram_real - kTopReserve300 / 2;
    if ((io.sr(0x27) & 0xf0) == 0xf0) {
        tq = ((uint32_t{io.sr(0x27)} & 3u) << 8 | io.sr(0x26)) << 16;
    } else {
        const uint32_t units = (d->vram_real >> 16) - 8;
        io.sr(0x26, static_cast<uint8_t>(units));
        io.sr(0x27, static_cast<uint8_t>((io.sr(0x27) & 0xfc) | 0xf0 | ((units >> 8) & 3)));
    }
    d->engine_end = fm::min(tq, d->vram_real - kTopReserve300);
    return true;
}

// MMIO at BAR 1, the aperture at BAR 0, engine registers, the turbo queue and the 3D engine (sis6326_hw_init, SISInit)
bool init_6326(SisDev* d, uint64_t bar0, uint64_t bar0_bus) {
    const vga::Io& io = d->io;
    if ((io.sr(0x0b) & 0x64) != 0x64) io.sr_rmw(0x0b, 0xff, 0x64);
    if (io.sr(0x20) != ((bar0_bus & 0x07f80000) >> 19) || (io.sr(0x21) & 0x1f) != ((bar0_bus & 0xf8000000) >> 27)) {
        io.sr(0x20, static_cast<uint8_t>((bar0_bus & 0x07f80000) >> 19));
        io.sr(0x21, static_cast<uint8_t>(((bar0_bus & 0xf8000000) >> 27) | 0x60));
    }
    d->vram_real = vram_6326(io);
    if (d->vram_real > bar0) d->vram_real = static_cast<uint32_t>(bar0);
    if (d->vram_real < 2u << 20) return false;
    // The engines address the first 4 MB: the queue goes to the top of that, the cursor above it
    const uint32_t reach = fm::min(d->vram_real, k6326EngineVram);
    io.sr(0x2c, static_cast<uint8_t>(((reach >> 10) - 64) / 32));
    // 30 KB queue on these revisions (SISInit)
    static constexpr uint8_t kQueue30k[] = {0xd0, 0xd1, 0xd2, 0x92, 0x0a, 0x1a, 0x2a, 0x0b, 0x1b, 0x2b};
    for (const uint8_t r : kQueue30k)
        if (d->rev == r) io.sr_rmw(0x3d, 0x7f, 0);
    io.sr_rmw(0x27, 0xff, 0xc0);
    sis_enable_3d_6326(d);
    d->engine_end = reach - kTopReserve6326;
    return true;
}

const char* gen_name(Gen g) { return g == Gen::k6326 ? "6326" : g == Gen::k300 ? "300/305" : "540/630/730"; }

} // namespace

void sis_invalidate(SisDev* d) {
    d->ctx_valid = d->clip_valid = false;
    d->tex_valid[0] = d->tex_valid[1] = false;
    d->primset = 0;
}

void sis_init_hooks(SisDev* d) {
    FbDev& b = d->base;
    b.hw_present = b.hw_2d_accel = b.hw_3d_accel = true;
    b.hw_status = sis_status, b.hw_set = sis_set;
    b.hw_flush = sis_flush, b.hw_wait_idle = sis_wait_idle, b.hw_stop = sis_stop;
    b.hw_fence = sis_fence, b.hw_fence_passed = sis_fence_passed;
    b.scanout_align = 4096;
    // What the DRI1 driver sent: viewport clipped vertices, wide points and lines up to their size beyond (docs/SIS.md)
    b.tnl_coord_min = -kMaxPointSize, b.tnl_coord_max = static_cast<float>(kMaxDim) + kMaxPointSize;
    sis_init_2d(d);
    sis_init_pipe(d);
}

} // namespace fb::sis300

namespace fb {
using namespace sis300;

// SiS 6326 (1039:6326), 300/305 (1039:0300), 540 (1039:5300), 630/730 (1039:6300): BAR 0 video memory, BAR 1
// registers, BAR 2 the relocated VGA ports, which only x86 reaches here
FbDev* probe_sis_300_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    const uintptr_t fb_va = abi::pci_bar_va(p, 0), mmio = abi::pci_bar_va(p, 1);
    const uint16_t port = abi::pci_bar_port(p, 2);
    if (!fb_va || !mmio || !port || p.bar[1].map_size < 0x10000) return nullptr;
    SisDev& d = g_sis;
    d = SisDev{};
    d.ring = &ring, d.mmio = mmio, d.device = p.device, d.rev = p.rev, d.bdf = abi::pci_encode_bdf(p.bus, p.slot, p.func);
    d.gen = p.device == 0x6326 ? Gen::k6326 : p.device == 0x0300 ? Gen::k300 : Gen::k630;
    d.io = sis::relocated_io(port);
    d.base.name = "sis-300";
    if (!sis::unlock(d.io)) {
        usr::KlogLine(ring).s("[sis] relocated I/O ports at ").x(port).s(" not usable");
        return nullptr;
    }
    const bool ok = is6326(&d) ? init_6326(&d, p.bar[0].map_size, p.bar[0].addr) : init_300(&d, p.bar[0].map_size);
    if (!ok) return nullptr;
    usr::KlogLine(ring).s("[sis] SiS ").s(gen_name(d.gen)).s(" rev ").x(d.rev, 2).s(", ").u(d.vram_real >> 20).s(" MB, engines reach ")
        .u(d.engine_end >> 10).s(" KB");
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(fb_va);
    d.base.vram_bytes = d.engine_end;
    sis_init_hooks(&d);
    if (!sis_display_init(&d)) return nullptr;
    return &d.base;
}

} // namespace fb
