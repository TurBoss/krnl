// Trident 3DImage 9750 / 9850: probe, the MMIO window, engine writes through the FIFO, idle, fences and lockups
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/trident-3dimage/trident.h"

#include "common/klog.h"
#include "common/ring_client.h"

namespace fb::trident {

TrDev g_tr;

namespace {

constexpr uint64_t kFifoTimeoutUs = 100000; // the vendor's FIFO wait
constexpr uint64_t kIdleTimeoutUs = 1000000;
constexpr uint32_t kSpinPolls = 2000;
constexpr uint32_t kIdleReads = 6; // busy bits clear in a row before the CPU touches video memory (vendor HAL)

bool room(TrDev* d) {
    const bool bit = status(d) & kStatusFifo;
    return d->device == kDev9750 ? bit : !bit; // room on the 9750, full on the 9850
}

void lockup(TrDev* d, const char* what);

// Polls, first spinning, then sleeping; false after the timeout
template <typename F> bool poll(TrDev* d, uint64_t timeout_us, F&& done) {
    if (done()) return true;
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; !done(); ++polls) {
        if (polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > timeout_us) return false;
        sleep_ms(d, 1);
    }
    return true;
}

bool idle_now(TrDev* d) {
    for (uint32_t i = 0; i < kIdleReads; ++i)
        if (status(d) & kStatusBusy) return false;
    return true;
}

// The vendor's engine reset of its command DMA path: CR3A bit 2 pulsed, CR36 restored (unverified on the 9750)
void engine_reset(TrDev* d) {
    const vga::Io& io = d->io;
    const uint8_t cr36 = io.cr(kCrGraphEng), cr3a = io.cr(kCrDramCtl);
    io.cr(kCrDramCtl, cr3a | 0x04);
    io.cr(kCrDramCtl, cr3a);
    io.cr(kCrGraphEng, cr36);
    if (r32(d->mmio, kStatus) == ~0u) enable_mmio(d);
    d->fifo_n = 0, d->state_3d = true;
}

void lockup(TrDev* d, const char* what) {
    if (d->dead) return;
    ++d->lockups;
    if (d->ring) usr::KlogLine(*d->ring).s("[trident] ").s(what).s(", status ").x(r32(d->mmio, kStatus));
    engine_reset(d);
    ++d->resets;
    GpuReset r;
    r.ok = poll(d, kIdleTimeoutUs / 10, [d] { return idle_now(d); });
    if (!r.ok) {
        d->dead = d->base.hw_lost = true;
        if (d->ring) usr::KlogLine(*d->ring).s("[trident] engine still busy after the reset: drawing disabled");
    }
    d->work = false, d->done = d->seq;
    if (d->base.gpu_reset) d->base.gpu_reset(&d->base, r);
}

} // namespace

void sleep_ms(TrDev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}
uint64_t now_us(TrDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

// Read twice and combined, as the vendor does
uint32_t status(TrDev* d) { return r32(d->mmio, kStatus) | r32(d->mmio, kStatus); }

// Before every 8th engine write the FIFO has room (vendor counter 0xB0108964)
void out(TrDev* d, uint32_t reg, uint32_t v) {
    if (d->dead) return;
    if (!(d->fifo_n++ & 7u)) {
        ++d->fifo_waits;
        if (!poll(d, kFifoTimeoutUs, [d] { return room(d); })) {
            lockup(d, "command FIFO stalled");
            if (d->dead) return;
            d->fifo_n = 1;
        }
    }
    w32(d->mmio, reg, v);
    d->work = true, ++d->writes;
}

bool wait_idle(TrDev* d) {
    if (d->dead) return false;
    if (!d->work) return true;
    mb();
    if (!poll(d, kIdleTimeoutUs, [d] { return idle_now(d); })) {
        lockup(d, "engine lockup");
        return !d->dead;
    }
    d->work = false, d->done = d->seq, d->fifo_n = 0;
    return true;
}

void tr_wait_idle(FbDev* self) { wait_idle(dev_of(self)); }

// MMIO window and the linear aperture through the legacy ports, as tridentfb's enable_mmio() and the X driver
bool enable_mmio(TrDev* d) {
    const vga::Io io = vga::port_io();
    if (!io.ok()) return r32(d->mmio, kStatus) != ~0u;
    (void)io.sr(kSrOldNew); // reading selects the new register mode
    io.sr(kSrNewMode1, 0x80);
    io.sr(kSrProtection, 0x92);
    io.cr(kCrPci, io.cr(kCrPci) | 0x01);
    io.cr(kCrLinear, 0x20);
    io.cr(kCrDramCtl, io.cr(kCrDramCtl) | 0x10);
    return r32(d->mmio, kStatus) != ~0u;
}

// CR1F, decoded like tridentfb
uint32_t vram_size(const vga::Io& io) {
    switch (io.cr(kCrSpr) & 0x0f) {
    case 0x01: return 512u << 10;
    case 0x03: return 1u << 20;
    case 0x04: return 8u << 20;
    case 0x07: return 2u << 20;
    case 0x0f: return 4u << 20;
    default: return 1u << 20;
    }
}

namespace {

void tr_flush(FbDev*) { mb(); }

// Tokens count the work sent; the engine has no completion counter, an idle engine has done all of it
uint64_t tr_fence(FbDev* self) {
    TrDev* d = dev_of(self);
    if (d->work && d->seq == d->done) ++d->seq;
    return d->seq;
}
bool tr_fence_passed(FbDev* self, uint64_t token) {
    TrDev* d = dev_of(self);
    if (token <= d->done) return true;
    if (d->dead || !idle_now(d)) return false;
    d->work = false, d->done = d->seq, d->fifo_n = 0;
    return token <= d->done;
}

void tr_stop(FbDev* self) { wait_idle(dev_of(self)); }

void put_num(gpu::Vec<char>& out, const char* key, uint64_t v) {
    char s[24];
    int n = 0;
    do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
    while (v);
    out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
    while (n) out.append(&s[--n], 1);
}

void tr_status(FbDev* self, gpu::Vec<char>& out) {
    const TrDev* d = dev_of(self);
    put_num(out, "clock_khz", d->mode_clock), put_num(out, "writes", d->writes), put_num(out, "fifo_waits", d->fifo_waits);
    put_num(out, "fills", d->fills), put_num(out, "copies", d->copies), put_num(out, "triangles", d->triangles);
    put_num(out, "lockups", d->lockups), put_num(out, "resets", d->resets);
}

} // namespace

} // namespace fb::trident

namespace fb {
using namespace trident;

// Trident 3DImage 9750 (1023:9750) and 9850 (1023:9850): BAR 0 video memory, BAR 1 registers
FbDev* probe_trident_3dimage_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    const uintptr_t fb_va = abi::pci_bar_va(p, 0), mmio = abi::pci_bar_va(p, 1);
    if (!fb_va || !mmio || p.bar[1].map_size < kMmioSize) return nullptr;
    TrDev& d = g_tr;
    d = TrDev{};
    d.ring = &ring, d.mmio = mmio, d.device = p.device, d.base.name = "trident-3dimage";
    if (r32(mmio, kStatus) == ~0u && !enable_mmio(&d)) {
        usr::KlogLine(ring).s("[trident] the register window reads all ones and cannot be enabled");
        return nullptr;
    }
    d.io = vga::mmio_io(mmio + kVgaBase);
    d.io.sr(kSrProtection, 0x92);
    d.vram = vram_size(d.io);
    if (d.vram > p.bar[0].map_size) d.vram = static_cast<uint32_t>(p.bar[0].map_size);
    if (d.vram < (1u << 20)) return nullptr;
    usr::KlogLine(ring).s("[trident] 3DImage ").x(p.device, 4).s(" rev ").x(p.rev, 2).s(", ").u(d.vram >> 10).s(" KB");
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(fb_va);
    d.base.vram_bytes = d.vram;
    FbDev& b = d.base;
    b.hw_present = b.hw_2d_accel = true;
    b.hw_status = tr_status;
    b.hw_flush = tr_flush, b.hw_wait_idle = tr_wait_idle, b.hw_stop = tr_stop;
    b.hw_fence = tr_fence, b.hw_fence_passed = tr_fence_passed;
    init_display(b);
    init_2d(b), init_pipe(b);
    if (!display_init(&d)) return nullptr;
    return &d.base;
}

} // namespace fb
