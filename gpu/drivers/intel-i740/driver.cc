// intel-i740: probe, memory sizing, the blitter FIFO, idle and lockups
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-i740/i740.h"

namespace fb::i740 {

I740Dev g_i740{};

namespace {

constexpr uint64_t kLockupUs = 1000000, kSettleUs = 5000000;
constexpr uint32_t kSpinPolls = 2000, kBlindPolls = 4000000;

uint64_t now_us(I740Dev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }

// Bounded by time with a ring, else by a count of polls (host tests)
template <typename F> bool poll(I740Dev* d, uint64_t timeout_us, F&& done) {
    if (done()) return true;
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; !done(); ++polls) {
        if (polls < kSpinPolls) continue;
        if (d->ring ? now_us(d) - start > timeout_us : polls > kBlindPolls) return false;
        if (d->ring) usr::sleep_ms(*d->ring, 1);
    }
    return true;
}

uint8_t vga_in(void* ctx, uintptr_t a) { return r8(static_cast<I740Dev*>(ctx)->mmio, a); }
void vga_out(void* ctx, uintptr_t a, uint8_t v) { w8(static_cast<I740Dev*>(ctx)->mmio, a, v); }

uint32_t fifo_used(I740Dev* d) { return r8(d->mmio, kRegLpCount); }

// No engine reset is documented (BITBLT_CNTL bit 1 is named CHIP_RESET only): wait for the engine, else give it up
void lockup(I740Dev* d, const char* what) {
    ++d->lockups;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[i740] blitter lockup at ").s(what).s(": FIFO ").u(fifo_used(d)).s(" BITBLT_CNTL ").x(xr(d, kXrBltCntl), 2)
            .s(" BR04 ").x(r32(d->mmio, kRegBr04));
    if (!poll(d, kSettleUs, [&] { return engine_idle(d); })) {
        d->dead = d->base.hw_lost = true;
        if (d->ring) usr::KlogLine(*d->ring).s("[i740] the blitter does not stop, drawing disabled");
    }
    d->fifo_free = 0;
}

void hw_flush(FbDev*) {} // the FIFO runs every packet at once

void hw_stop(FbDev* self) {
    I740Dev* d = dev_of(self);
    hw_wait_idle(self);
    if (d->cursor_ready) (void)hw_cursor_move(self, 0, 0, false);
}

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const I740Dev* d = dev_of(self);
    auto num = [&](const char* key, uint64_t v) {
        char s[24];
        int n = 0;
        do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
        while (n) out.append(&s[--n], 1);
    };
    num("vram_kib", d->vram >> 10), num("sgram", d->sgram), num("fills", d->fills), num("copies", d->copies);
    num("packets", d->packets), num("lockups", d->lockups), num("dot_khz", d->disp.khz);
}

} // namespace

vga::Io vga_of(I740Dev* d) { return vga::Io{d, kRegVga, vga_in, vga_out}; }

// The row boundary of the last populated row in MiB (xf86-video-i740 I740PreInit masks it to 4 bits, i740fb does not);
// SDRAM when RAS timing and precharge are both clear in DRAM_ROW_CNTL_LO
bool size_memory(I740Dev* d) {
    const uint8_t type = xr(d, kXrDramRowType);
    const uint8_t mb = xr(d, (type & kRowMask1) == kRowSdram1 ? kXrRowBndry1 : kXrRowBndry0) & 0x0fu;
    const uint8_t cntl = xr(d, kXrDramRowCntlLo);
    d->sgram = !(cntl & (kRasTiming | kRasPrecharge));
    d->vram = uint32_t{mb} << 20;
    return d->vram >= kVramMin;
}

// Free entries for dwords more: the FIFO holds 16, the X driver waits until at most 15 - n are in use
bool fifo_room(I740Dev* d, uint32_t dwords) {
    if (d->dead) return false;
    if (d->fifo_free >= dwords) return d->fifo_free -= dwords, true;
    if (!poll(d, kLockupUs, [&] {
            const uint32_t used = fifo_used(d);
            d->fifo_free = used < kFifoDepth - 1u ? kFifoDepth - 1u - used : 0u;
            return d->fifo_free >= dwords;
        }))
        return lockup(d, "FIFO"), false;
    d->fifo_free -= dwords;
    return true;
}

// The X driver's sync: BITBLT_CNTL busy clear; also nothing left in the FIFO
bool engine_idle(I740Dev* d) { return !(xr(d, kXrBltCntl) & kBltBusy) && !fifo_used(d); }

void hw_wait_idle(FbDev* self) {
    I740Dev* d = dev_of(self);
    if (d->dead) return;
    if (!poll(d, kLockupUs, [&] { return engine_idle(d); })) lockup(d, "idle");
    d->fifo_free = 0;
}

// The cursor below the 4 MiB its base register reaches; above it the rest of a larger memory
void init_hooks(I740Dev* d) {
    FbDev& b = d->base;
    b.hw_present = b.hw_2d_accel = b.hw_cursor = true;
    b.depths = kDepth8 | kDepth15 | kDepth16 | kDepth24;
    d->cursor_off = (d->vram < kCursorReach ? d->vram : kCursorReach) - kPage;
    b.vram_bytes = d->vram > kCursorReach ? d->vram : d->cursor_off;
    b.vram_low_end = d->vram > kCursorReach ? d->cursor_off : 0;
    b.vram_heap_start = d->vram > kCursorReach ? d->cursor_off + kPage : 0;
    b.scanout_align = kPage;
    b.hw_set_mode = hw_set_mode, b.hw_set_scanout = hw_set_scanout;
    b.hw_wait_idle = hw_wait_idle, b.hw_flush = hw_flush, b.hw_stop = hw_stop, b.hw_status = hw_status;
    b.hw_cursor_set = hw_cursor_set, b.hw_cursor_move = hw_cursor_move;
    d->vga = vga_of(d);
    init_2d(d);
}

} // namespace fb::i740

namespace fb {
using namespace i740;

// BAR0 the local memory, BAR1 the registers (xf86-video-i740 I740PreInit, i740fb_probe)
FbDev* probe_intel_i740_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t fb_va = abi::pci_bar_va(pinfo, 0), mmio = abi::pci_bar_va(pinfo, 1);
    if (!fb_va || !mmio || pinfo.bar[1].map_size < kMmioBytes) return nullptr;
    I740Dev& d = g_i740;
    d = I740Dev{};
    d.ring = &ring, d.mmio = mmio, d.vendor = pinfo.vendor, d.device = pinfo.device;
    d.bus = pinfo.device == 0x7800u ? Bus::kAgp : Bus::kPci;
    d.base.name = d.bus == Bus::kAgp ? "intel-i740" : "intel-i740-pci";
    d.vga = vga_of(&d);
    if (!size_memory(&d)) {
        usr::KlogLine(ring).s("[i740] no local memory reported");
        return nullptr;
    }
    if (pinfo.bar[0].map_size < d.vram) d.vram = static_cast<uint32_t>(pinfo.bar[0].map_size) & ~(kPage - 1u);
    usr::KlogLine(ring).s("[i740] ").s(d.base.name).s(" [").x(pinfo.vendor, 4).s(":").x(pinfo.device, 4).s("], ").u(d.vram >> 10).s(" KiB ")
        .s(d.sgram ? "SGRAM" : "SDRAM");
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(fb_va);
    init_hooks(&d);
    if (read_edid(&d)) d.base.edid_data = d.edid.data(), d.base.edid_len = d.edid.size();
    uint32_t w = 1024, h = 768;
    modes::ModeTiming t;
    if (d.edid_info.valid && modes::mode_preferred(d.edid_info, max_khz(&d, 16), t)) w = t.hdisplay, h = t.vdisplay;
    for (;;) {
        if (hw_set_mode(&d.base, w, h, 16)) return &d.base;
        if (w <= 640u) break;
        w = w > 1024u ? 1024u : w > 800u ? 800u : 640u, h = w * 3u / 4u;
    }
    return hw_set_mode(&d.base, 640, 480, 8) ? &d.base : nullptr;
}

} // namespace fb
