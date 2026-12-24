// VMware SVGA II: probe, modes, command FIFO, fences, cursor and 2D
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vmware-svga/svga.h"

namespace fb::svga {
namespace {

SvgaDev g_svga{};

// FbDev depths and the device modes that show them; 8 bpp is pseudocolour through the palette registers
constexpr DepthMode kDepthModes[] = {
    {32, 32, 24, 0xff0000u, 0x00ff00u, 0x0000ffu}, {24, 24, 24, 0xff0000u, 0x00ff00u, 0x0000ffu},
    {16, 16, 16, 0xf800u, 0x07e0u, 0x001fu},       {15, 16, 15, 0x7c00u, 0x03e0u, 0x001fu},
    {8, 8, 8, 0, 0, 0},
};

const DepthMode* depth_mode(uint32_t depth) {
    for (const DepthMode& m : kDepthModes)
        if (m.depth == depth) return &m;
    return nullptr;
}

bool shows(const SvgaDev& d, const DepthMode& m) {
    if (d.rd(kRegBitsPerPixel) != m.bpp || d.rd(kRegDepth) != m.svga_depth) return false;
    if (m.depth == 8) return d.rd(kRegPseudocolor) != 0;
    return d.rd(kRegRedMask) == m.red && d.rd(kRegGreenMask) == m.green && d.rd(kRegBlueMask) == m.blue;
}

// The host's own depth; with 8-bit emulation every one it takes (vmwgfx_kms.c:1218: only then is the bpp writable)
uint32_t probe_depths(SvgaDev& d) {
    uint32_t depths = 0;
    for (const DepthMode& m : kDepthModes) {
        if (d.caps & kCap8BitEmulation) d.wr(kRegBitsPerPixel, m.bpp);
        if (shows(d, m)) depths |= depth_bit(m.depth);
    }
    return depths;
}

uint32_t fifo_free(SvgaDev& d) {
    const uint32_t ring = d.fifo_bytes - d.fifo_min, stop = d.fifo_rd(kFifoStop);
    if (stop < d.fifo_min || stop >= d.fifo_bytes || (stop & 3u)) {
        d.lost = true;
        return 0;
    }
    const uint32_t used = d.next >= stop ? d.next - stop : ring - (stop - d.next);
    return ring - used - 4u; // NEXT_CMD never reaches STOP: that would read as empty
}

bool fifo_room(SvgaDev& d, uint32_t bytes) {
    if (fifo_free(d) >= bytes) return true;
    fifo_ping(d, kSyncFifoFull);
    if (!d.lost && d.wait_for([&] { return fifo_free(d) >= bytes || d.lost; }) && !d.lost) return true;
    d.lost = true; // the device stopped reading its FIFO
    return false;
}

void fifo_put(SvgaDev& d, uint32_t w) {
    d.fifo[d.next / 4u] = abi::cpu_to_le32(w);
    d.next += 4u;
    if (d.next == d.fifo_bytes) d.next = d.fifo_min;
}

bool update(SvgaDev& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    d.begin(kCmdUpdate);
    d.put(x), d.put(y), d.put(w), d.put(h);
    return fifo_commit(d);
}

void palette_rgb332(SvgaDev& d) {
    for (uint32_t i = 0; i < 256; ++i) { // vmwgfx_kms.c:1330: 8 bits a channel
        const uint32_t rgb = rgb332_palette(i);
        d.wr(kRegPaletteBase + i * 3u, rgb >> 16 & 0xffu);
        d.wr(kRegPaletteBase + i * 3u + 1u, rgb >> 8 & 0xffu);
        d.wr(kRegPaletteBase + i * 3u + 2u, rgb & 0xffu);
    }
}

// SVGA_CMD_DEFINE_ALPHA_CURSOR, else the AND mask and an XOR image at the depth of the screen
bool define_cursor(SvgaDev& d) {
    constexpr uint32_t kDim = 64;
    const uint32_t* argb = d.cursor.data();
    if (d.caps & kCapAlphaCursor) {
        d.begin(kCmdDefineAlphaCursor);
        d.put(0), d.put(d.cursor_hx), d.put(d.cursor_hy), d.put(kDim), d.put(kDim);
        for (uint32_t i = 0; i < kDim * kDim; ++i) d.put(argb[i]);
        return fifo_commit(d);
    }
    const uint32_t bpp = d.base.bpp, and_words = bitmap_words(kDim, 1, 1), xor_words = bitmap_words(kDim, 1, bpp);
    d.begin(kCmdDefineCursor);
    d.put(0), d.put(d.cursor_hx), d.put(d.cursor_hy), d.put(kDim), d.put(kDim), d.put(1), d.put(bpp);
    gpu::Vec<uint8_t> row;
    if (!row.resize(xor_words * 4u)) return false;
    auto put_row = [&](uint32_t words) {
        for (uint32_t i = 0; i < words; ++i) d.put(abi::rd_le32(&row[i * 4u]));
    };
    // Rows of bytes, leftmost pixel in bit 7 (QEMU vmware_vga.c cursor_set_mono), set where the screen shows through
    for (uint32_t y = 0; y < kDim; ++y) {
        for (uint32_t i = 0; i < and_words * 4u; ++i) row[i] = 0;
        for (uint32_t x = 0; x < kDim; ++x)
            if ((argb[y * kDim + x] >> 24) < 0x80u) row[x / 8u] |= static_cast<uint8_t>(0x80u >> (x & 7u));
        put_row(and_words);
    }
    const uint32_t bytes = bpp / 8u;
    for (uint32_t y = 0; y < kDim; ++y) {
        for (uint32_t i = 0; i < xor_words * 4u; ++i) row[i] = 0;
        for (uint32_t x = 0; x < kDim; ++x) {
            const uint32_t px = argb[y * kDim + x];
            const uint32_t v = (px >> 24) < 0x80u ? 0 : gpu::fmt2d_pack_rgb(d.base.fmt, px & 0xffffffu);
            for (uint32_t b = 0; b < bytes; ++b) row[x * bytes + b] = static_cast<uint8_t>(v >> (8u * b));
        }
        put_row(xor_words);
    }
    return fifo_commit(d);
}

bool set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    SvgaDev& d = dev(self);
    const DepthMode* m = depth_mode(depth);
    if (!m || !(self->depths & depth_bit(depth)) || !w || !h || w > d.max_w || h > d.max_h) return false;
    const uint32_t pitch = (w * m->bpp / 8u + 3u) & ~3u;
    if (uint64_t{pitch} * h > d.vram_size) return false;
    display_legacy(d);
    if (!d.lost) (void)sync_idle(d);
    if (d.caps & kCapPitchlock) d.wr(kRegPitchlock, pitch); // vmwgfx_kms.c:1212
    else if (d.fifo_caps & kFifoCapPitchlock) d.fifo_wr(kFifoPitchlock, pitch);
    d.wr(kRegWidth, w), d.wr(kRegHeight, h);
    if (d.caps & kCap8BitEmulation) d.wr(kRegBitsPerPixel, m->bpp);
    d.wr(kRegEnable, kEnable);
    if (d.rd(kRegWidth) != w || d.rd(kRegHeight) != h || !shows(d, *m)) return false;
    const uint32_t bpl = d.rd(kRegBytesPerLine);
    if (d.rd(kRegFbOffset) != 0 || bpl < w * m->bpp / 8u || uint64_t{bpl} * h > d.vram_size) return false;
    if (depth == 8) palette_rgb332(d);
    self->width = w, self->height = h, self->pitch = bpl, self->fb_bytes = size_t{bpl} * h;
    d.rects_ok = !(d.caps & kCapRectFill), d.probe_after_us = 0;
    if (!self->set_depth(depth)) return false;
    if (!d.cursor.empty() && !(d.caps & kCapAlphaCursor)) (void)define_cursor(d);
    return update(d, 0, 0, w, h);
}

void hw_flush(FbDev* self) {
    SvgaDev& d = dev(self);
    if (!d.lost && !d.gb.st_on) (void)update(d, 0, 0, self->width, self->height);
    if (d.gb.px) mem_submit_end(d);
    if (d.gb.cb) (void)cb_flush(d);
}

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const SvgaDev& d = dev(self);
    (void)out.fmt(" svga_caps=0x%x fifo_caps=0x%x rects=%u%s", d.caps, d.fifo_caps, d.rects, d.lost ? " lost=1" : "");
    if (d.gb.cb)
        (void)out.fmt(" cb=%llu cb_err=%u cb_err_cmd=%u cb_full=%u%s", static_cast<unsigned long long>(d.gb.seq_last),
                      d.gb.errors, d.gb.error_cmd, d.gb.queue_full, d.gb.lost ? " cb_lost=1" : "");
    if (d.gb.dx) (void)out.fmt(" cap2=0x%x dx=1 dx3d=%u", d.gb.cap2, d.gb.ready);
}

void hw_wait_idle(FbDev* self) {
    SvgaDev& d = dev(self);
    if (d.gb.px) (void)mem_read_all(d); // what the device drew goes back into the pages
    (void)sync_idle(d);
}

uint64_t hw_fence(FbDev* self) {
    SvgaDev& d = dev(self);
    if (d.gb.cb) return cb_fence(d);
    if (d.lost) return 0;
    uint64_t t = ++d.fence_seq;
    if (!static_cast<uint32_t>(t)) t = ++d.fence_seq;
    if (d.fifo_caps & kFifoCapFence) {
        d.begin(kCmdFence);
        d.put(static_cast<uint32_t>(t));
        if (!fifo_commit(d)) return 0;
    }
    return t;
}

// SVGA_FIFO_FENCE holds the last fence the device passed; without it a sync that finds the device idle passes all
bool hw_fence_passed(FbDev* self, uint64_t t) {
    SvgaDev& d = dev(self);
    if (d.gb.cb) return cb_passed(d, t);
    if (t <= d.fence_done || d.lost) return true;
    if (d.fifo_caps & kFifoCapFence) {
        if (static_cast<int32_t>(d.fifo_rd(kFifoFence) - static_cast<uint32_t>(t)) < 0) return false;
        d.fence_done = t;
        return true;
    }
    const uint64_t seq = d.fence_seq;
    d.wr(kRegSync, kSyncGeneric);
    if (d.rd(kRegBusy)) return false;
    d.fence_done = seq;
    return true;
}

// The device's 2D commands work on the visible frame buffer only
bool on_screen(const SvgaDev& d, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const FbDev& b = d.base;
    return !d.lost && off == 0 && pitch_px * (b.bpp / 8u) == b.pitch && w && h && x < b.width && w <= b.width - x &&
           y < b.height && h <= b.height - y;
}

// QEMU checks rect commands against its screen, which takes a new mode only at its next refresh, and drops what lies
// outside (vmware_vga.c vmsvga_verify_rect, vmsvga_check_size). After a mode set a fill of the last pixel tells when
// rects arrive; until then the CPU draws.
bool rects_arrive(SvgaDev& d) {
    if (d.rects_ok) return true;
    const uint64_t now = d.sys.now_us();
    if (now < d.probe_after_us || !sync_idle(d)) return false;
    const uint32_t bytes = d.base.bpp / 8u, x = d.base.width - 1u, y = d.base.height - 1u;
    volatile uint8_t* p = reinterpret_cast<volatile uint8_t*>(d.base.pixels) + size_t{y} * d.base.pitch + size_t{x} * bytes;
    uint32_t old = 0;
    for (uint32_t b = 0; b < bytes; ++b) old |= uint32_t{p[b]} << (8u * b);
    const uint32_t probe = old ^ 0xffu;
    d.begin(kCmdRectFill);
    d.put(probe), d.put(x), d.put(y), d.put(1), d.put(1);
    bool ok = fifo_commit(d) && sync_idle(d);
    for (uint32_t b = 0; b < bytes; ++b) {
        ok = ok && p[b] == static_cast<uint8_t>(probe >> (8u * b));
        p[b] = static_cast<uint8_t>(old >> (8u * b));
    }
    d.rects_ok = ok;
    if (!ok) d.probe_after_us = now + 50000u;
    return ok;
}

bool hw_fill_rect(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    SvgaDev& d = dev(self);
    if (!on_screen(d, dst, pitch_px, x, y, w, h)) return false;
    if (!rects_arrive(d)) return false;
    ++d.rects;
    d.begin(kCmdRectFill);
    d.put(px), d.put(x), d.put(y), d.put(w), d.put(h);
    return fifo_commit(d);
}

bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h) {
    SvgaDev& d = dev(self);
    if (src != 0 || !on_screen(d, dst, pitch_px, dx, dy, w, h) || !on_screen(d, src, pitch_px, sx, sy, w, h) || !rects_arrive(d))
        return false;
    ++d.rects;
    d.begin(kCmdRectCopy);
    d.put(sx), d.put(sy), d.put(dx), d.put(dy), d.put(w), d.put(h);
    return fifo_commit(d);
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hx, uint32_t hy) {
    SvgaDev& d = dev(self);
    if (d.lost || !argb || !d.cursor.resize(64u * 64u)) return false;
    for (uint32_t i = 0; i < 64u * 64u; ++i) d.cursor[i] = argb[i];
    d.cursor_hx = hx < 64u ? hx : 0, d.cursor_hy = hy < 64u ? hy : 0;
    return define_cursor(d);
}

// Position of the hot spot: FIFO registers with SVGA_FIFO_CAP_CURSOR_BYPASS_3, else the cursor registers
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    SvgaDev& d = dev(self);
    if (d.cursor.empty()) return false;
    if (d.fifo_caps & kFifoCapCursorBypass3) {
        d.fifo_wr(kFifoCursorOn, visible ? kCursorShow : kCursorHide);
        d.fifo_wr(kFifoCursorX, static_cast<uint32_t>(x)), d.fifo_wr(kFifoCursorY, static_cast<uint32_t>(y));
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        d.fifo_wr(kFifoCursorCount, d.fifo_rd(kFifoCursorCount) + 1u);
        return true;
    }
    d.wr(kRegCursorX, static_cast<uint32_t>(x)), d.wr(kRegCursorY, static_cast<uint32_t>(y));
    d.wr(kRegCursorOn, visible ? kCursorShow : kCursorHide);
    return true;
}

bool init(SvgaDev& d, uint64_t vram_map, uint64_t fifo_map) {
    d.wr(kRegId, kId2);
    if (d.rd(kRegId) != kId2) return false;
    d.caps = d.rd(kRegCapabilities);
    const uint64_t vram = d.rd(kRegVramSize), fifo = d.rd(kRegMemSize);
    d.vram_size = vram_map && vram_map < vram ? vram_map : vram;
    d.fifo_bytes = static_cast<uint32_t>(fifo_map && fifo_map < fifo ? fifo_map : fifo) & ~3u;
    d.max_w = d.rd(kRegMaxWidth), d.max_h = d.rd(kRegMaxHeight);
    FbDev& b = d.base;
    b.depths = probe_depths(d);
    if (!b.depths || !fifo_init(d)) return false;
    if (gb_probe(d) || (d.caps & kCapCommandBuffers)) (void)cb_init(d);
    b.name = "vmware-svga";
    b.hw_present = true;
    b.hw_info = "vmware-svga: SVGA II, 2D";
    b.pixels = reinterpret_cast<volatile uint32_t*>(d.vram);
    b.vram_bytes = static_cast<size_t>(d.vram_size);
    b.hw_set_mode = set_mode;
    b.hw_flush = hw_flush;
    b.hw_status = hw_status;
    b.hw_wait_idle = hw_wait_idle;
    b.hw_fence = hw_fence, b.hw_fence_passed = hw_fence_passed;
    if (d.caps & kCapRectFill) b.hw_fill_rect = hw_fill_rect;
    if (d.caps & kCapRectCopy) b.hw_blit_2d = hw_blit_2d;
    b.hw_2d_accel = (d.caps & (kCapRectFill | kCapRectCopy)) != 0;
    b.hw_cursor = (d.caps & kCapCursor) && ((d.caps & kCapCursorBypass2) || (d.fifo_caps & kFifoCapCursorBypass3));
    if (b.hw_cursor) b.hw_cursor_set = hw_cursor_set, b.hw_cursor_move = hw_cursor_move;
    if (d.gb.dx && gb_init(d)) {
        pipe_hooks(b);
        if (d.gb.px) b.hw_info = "vmware-svga: SVGA II, DX 3D", b.hw_3d_accel = true;
    }
    const uint32_t depth = b.depths & kDepth32 ? 32 : b.depths & kDepth24 ? 24 : b.depths & kDepth16 ? 16 : b.depths & kDepth15 ? 15 : 8;
    const bool big = d.max_w >= 1024 && d.max_h >= 768 && uint64_t{1024} * 768 * depth_bpp(depth) / 8 <= d.vram_size;
    return big ? set_mode(&b, 1024, 768, depth) : set_mode(&b, 640, 480, depth);
}

} // namespace

// MIN past the FIFO registers, at least a page (vmwgfx_cmd.c:122-138), then SVGA_REG_CONFIG_DONE starts the FIFO
bool fifo_init(SvgaDev& d) {
    const uint32_t regs = (d.caps & kCapExtendedFifo) ? d.rd(kRegMemRegs) : 4u;
    const uint32_t min = regs * 4u > 4096u ? regs * 4u : 4096u;
    if (regs > d.fifo_bytes / 4u || min + 10u * 1024u > d.fifo_bytes) return false;
    d.fifo_min = min, d.next = min;
    d.fifo_wr(kFifoMin, min), d.fifo_wr(kFifoMax, d.fifo_bytes);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    d.fifo_wr(kFifoNextCmd, min), d.fifo_wr(kFifoStop, min);
    if (d.fifo_has(kFifoBusy)) d.fifo_wr(kFifoBusy, 0);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    d.wr(kRegConfigDone, 1);
    d.fifo_caps = (d.caps & kCapExtendedFifo) && d.fifo_has(kFifoCapabilities) ? d.fifo_rd(kFifoCapabilities) : 0;
    return d.fifo_rd(kFifoMin) == min && d.fifo_rd(kFifoMax) == d.fifo_bytes;
}

// Asks the device to read the FIFO; SVGA_FIFO_BUSY tells whether it is reading already (vmwgfx_cmd.c:159-164)
void fifo_ping(SvgaDev& d, uint32_t reason) {
    if (d.fifo_has(kFifoBusy)) {
        uint32_t idle = 0;
        if (!__atomic_compare_exchange_n(&d.fifo[kFifoBusy], &idle, abi::cpu_to_le32(1u), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            return;
    }
    d.wr(kRegSync, reason);
}

// With SVGA_FIFO_CAP_RESERVE a command is written in place and published at once, else word by word with
// SVGA_FIFO_NEXT_CMD after each (vmwgfx_cmd.c:395-466)
bool fifo_commit(SvgaDev& d) {
    const uint32_t n = static_cast<uint32_t>(d.cmd.size()), bytes = n * 4u;
    const uint32_t* w = d.cmd.data();
    if (d.gb.cb) { // with command buffers every command goes through them (vmwgfx_cmd.c vmw_cmd_reserve)
        uint32_t* to = d.cmd.failed() || !n ? nullptr : cmd_space(d, false, n);
        for (uint32_t i = 0; to && i < n; ++i) to[i] = abi::cpu_to_le32(w[i]);
        return to != nullptr;
    }
    if (d.lost || d.cmd.failed() || !n || bytes + 4u > d.fifo_bytes - d.fifo_min) return false;
    if (d.fifo_caps & kFifoCapReserve) {
        if (!fifo_room(d, bytes)) return false;
        d.fifo_wr(kFifoReserved, bytes);
        for (uint32_t i = 0; i < n; ++i) fifo_put(d, w[i]);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        d.fifo_wr(kFifoNextCmd, d.next);
        d.fifo_wr(kFifoReserved, 0);
    } else {
        for (uint32_t i = 0; i < n; ++i) {
            if (!fifo_room(d, 4u)) return false;
            fifo_put(d, w[i]);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            d.fifo_wr(kFifoNextCmd, d.next);
        }
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    fifo_ping(d, kSyncGeneric);
    return true;
}

// Legacy sync: the device reads the whole FIFO, then SVGA_REG_BUSY clears (vmwgfx_drv.c:455-457)
bool sync_idle(SvgaDev& d) {
    if (d.gb.cb) return cb_idle(d);
    if (d.lost) return false;
    d.wr(kRegSync, kSyncGeneric);
    if (d.wait_for([&] { return d.rd(kRegBusy) == 0; })) return true;
    d.lost = true;
    return false;
}

} // namespace fb::svga

namespace fb {

// BAR 0: index and value ports, BAR 1: frame buffer, BAR 2: FIFO memory
FbDev* probe_vmware_svga_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uint16_t port = abi::pci_bar_port(pinfo, 0);
    const uintptr_t vram = abi::pci_bar_va(pinfo, 1), fifo = abi::pci_bar_va(pinfo, 2);
    if (!port || !vram || !fifo) return nullptr;
    svga::SvgaDev& d = svga::g_svga;
    d = svga::SvgaDev{};
    d.sys.ring = &ring;
    d.port = port, d.vram = vram, d.fifo = reinterpret_cast<volatile uint32_t*>(fifo);
    return svga::init(d, pinfo.bar[1].map_size, pinfo.bar[2].map_size) ? &d.base : nullptr;
}

} // namespace fb
