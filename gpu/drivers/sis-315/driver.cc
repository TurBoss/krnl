// SiS 315 / 315H / 315PRO: probe, video memory command queue, fences, mode setting and the 2D engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Queue, packets and engine setup from mesa-remeber linux/drivers/gpu/drm/sis315 (sis315_queue.c, sis315_chip.c,
// sis315_parse.c) and docs/sis315/QUEUE-NOTES.md; CRT1, DDC and the 2D register lists are sis-common.

#include "common/klog.h"
#include "drivers/common/edid.h"
#include "drivers/sis-315/sis315_internal.h"

namespace fb::sis315 {

Sis315Dev g_sis315;

namespace {

// --- Queue ---

uint32_t nil(const Sis315Dev& d) { return d.has_3d ? kNil3d : kNil2d; }

// Read pointer, read three times until the values move forward (vendor FILLCMDLIST)
bool read_rp(const Sis315Dev& d, uint32_t& rp) {
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t r1 = r32(d.mmio, kQReadPtr) & d.qmask, r2 = r32(d.mmio, kQReadPtr) & d.qmask;
        const uint32_t r3 = r32(d.mmio, kQReadPtr) & d.qmask;
        if (((r2 - r1) & d.qmask) <= ((r3 - r1) & d.qmask) && ((r3 - r1) & d.qmask) <= ((d.wp - r1) & d.qmask)) {
            rp = r1;
            return true;
        }
    }
    return false;
}

uint32_t space(const Sis315Dev& d, uint32_t rp) {
    uint32_t a = (rp - d.pos) & d.qmask;
    if (!a) a = d.qsize;
    return a > kQueueGap ? a - kQueueGap : 0;
}

bool all_idle(const Sis315Dev& d) {
    for (uint32_t i = 0; i < 3; ++i)
        if (!(r32(d.mmio, kQStatus) & kQsIdle)) return false;
    uint32_t rp;
    return read_rp(d, rp) && rp == d.wp;
}

void mark_hung(Sis315Dev& d, const char* what) {
    if (d.hung) return;
    d.hung = true;
    if (d.ring)
        usr::KlogLine(*d.ring).s("[sis-315] ").s(what).s(": queue stopped, rp ").x(r32(d.mmio, kQReadPtr)).s(" wp ").x(d.wp)
            .s(" status ").x(r32(d.mmio, kQStatus)).s("; no more GPU work until a reboot");
}

// Polls until done holds; the limit restarts whenever the read pointer moves
template <typename F> bool poll(Sis315Dev& d, const char* what, F&& done) {
    uint32_t last = r32(d.mmio, kQReadPtr), n = 0;
    while (!d.hung) {
        if (done()) return true;
        const uint32_t rp = r32(d.mmio, kQReadPtr);
        if (rp != last) last = rp, n = 0;
        else if (++n > kStallPolls) mark_hung(d, what);
    }
    return false;
}

} // namespace

void q_put(Sis315Dev& d, uint32_t v) {
    d.base.pixels[(d.qbase + d.pos) >> 2] = abi::cpu_to_le32(v);
    d.pos = (d.pos + 4u) & d.qmask, d.avail -= 4u;
}

void q_even(Sis315Dev& d) {
    if (d.pos & 4u) q_put(d, nil(d));
}

void q_reg(Sis315Dev& d, uint32_t reg, uint32_t val) {
    q_even(d);
    q_put(d, kReg3d | reg), q_put(d, val);
}

void q_publish(Sis315Dev& d) {
    if (!d.queue_on || d.pos == d.wp) return;
    while (d.pos & 15u) q_put(d, nil(d));
    sis_mb();
    (void)d.base.pixels[(d.qbase + ((d.pos - 4u) & d.qmask)) >> 2]; // posted writes reach video memory first
    d.wp = d.pos;
    w32(d.mmio, kQWritePtr, d.wp);
}

// Room for dwords and a pad to 16 bytes; unpublished work starts once it is large
bool q_room(Sis315Dev& d, uint32_t dwords) {
    if (!d.queue_on || d.hung) return false;
    const uint32_t need = 4u * dwords + 16u;
    if (need > d.qsize / 4u) return false;
    if (((d.pos - d.wp) & d.qmask) + need > kPublishAt) q_publish(d);
    if (d.avail >= need) return true;
    q_publish(d);
    return poll(d, "emit", [&] {
        uint32_t rp;
        if (read_rp(d, rp)) d.avail = space(d, rp);
        return d.avail >= need;
    });
}

void q_end_list(Sis315Dev& d) {
    for (uint32_t i = 0; i < kEndListCount; ++i) q_reg(d, kEndList, 2);
    q_reg(d, kEnable1, d.en1 | kCc8b04), q_reg(d, kEnable1, d.en1);
    for (uint32_t i = 0; i < kCc8b00Count; ++i) q_reg(d, kEnable0, d.en0 | kCc8b00);
    q_reg(d, kEnable0, d.en0);
    d.after_2d = false;
}

bool q_wait_idle(Sis315Dev& d) {
    if (!d.queue_on) return true;
    q_publish(d);
    return poll(d, "wait", [&] { return all_idle(d); });
}

void sis315_wait_idle(FbDev* self) { (void)q_wait_idle(dev_of(self)); }

namespace {

// --- Engine setup (SiSEnableTurboQueue order, sis315_queue_setup) ---

struct RegVal {
    uint16_t reg;
    uint32_t val;
};
// Init310HW3D of family 0x400 as traced
constexpr RegVal kInit[] = {
    {0x8a84, 0x04000000}, {0x8b00, 0x001000a0}, {0x8b04, 0x00592140}, {0x8b64, 0x60000000}, {0x8b08, 0xf0030000},
    {0x8b0c, 0xffffffff}, {0x8b24, 0xffffffff}, {0x8b18, 0x07000000}, {0x8b20, 0x0c000000}, {0x8b38, 0x00008000},
    {0x8b3c, 0x04000000}, {0x8b5c, 0x00010001}, {0x8b60, 0x00000000}, {0x8d30, 0x00000000}, {0x8ba0, 0x00030004},
    {0x8ba4, 0x00000000}, {0x8ba8, 0x00000000}, {0x8d34, 0x60510500}, {0x8d44, 0x18c6a000}, {0x8c00, 0x00030000},
    {0x8c04, 0x00000000}, {0x8c08, 0x00000000}, {0x8d38, 0x14515400}, {0x8d48, 0x18c6a000}, {0x8c60, 0x00030000},
    {0x8c64, 0x00000000}, {0x8c68, 0x00000000}, {0x8d3c, 0x14515400}, {0x8d4c, 0x18c6a000}, {0x8cc0, 0x00030000},
    {0x8cc4, 0x00000000}, {0x8cc8, 0x00000000}, {0x8d40, 0x14515400}, {0x8d50, 0x18c6a000}, {0x9400, 0x00000000},
    {0x9404, 0x0002a808}, {0x9a00, 0x00004000}, {0x9a04, 0xfffff000}, {0x8b90, 0x00f0f0f0}, {0x8b94, 0x0000f0f0},
    {0x8b98, 0xf1111f1f},
};

// Queue writes need the linear BAR0 of an extended mode
bool linear(const Sis315Dev& d) { return d.io.sr(0x06) & kSr06Extended; }

bool emit_init(Sis315Dev& d) {
    if (!d.has_3d) return true;
    if (!q_room(d, 2u * (sizeof(kInit) / sizeof(kInit[0]) + 3u + kEndListCount + kCc8b00Count + 4u))) return false;
    for (const RegVal& r : kInit) q_reg(d, r.reg, r.val);
    for (uint32_t i = 0; i < 3; ++i) q_reg(d, kFence + 4u * i, i ? 0u : static_cast<uint32_t>(d.seq));
    d.en0 = d.en1 = 0; // the cache clear starts from 0 like the vendor's shadow
    q_end_list(d);
    q_publish(d);
    return true;
}

bool queue_setup(Sis315Dev& d) {
    if (d.queue_on) return true;
    if (!linear(d)) return false;
    const vga::Io& io = d.io;
    io.sr_rmw(0x20, 0xff, kSr20Enable);
    io.sr_rmw(0x1e, 0xff, kSr1eEnable);
    io.sr(0x27, kSr27Threshold);
    const uint8_t cr55 = io.cr(0x55);
    io.cr(0x55, cr55 & kCr55Keep);
    io.sr(0x26, kSr26Reset);
    w32(d.mmio, kQWritePtr, 0);
    const uint8_t sr26 = static_cast<uint8_t>(kSr26Vram | sr26_size(d.qsize));
    io.sr(0x26, sr26 | kSr26Reset);
    io.sr(0x26, sr26);
    const uint32_t rp = r32(d.mmio, kQReadPtr) & d.qmask & ~15u;
    w32(d.mmio, kQWritePtr, rp);
    w32(d.mmio, kQBase, d.qbase);
    io.cr(0x55, cr55);
    d.wp = d.pos = rp, d.avail = d.qsize - kQueueGap, d.hung = false, d.queue_on = true;
    d.pipe_valid = false;
    return emit_init(d);
}

// --- Fences: 0x8b70 through the queue; work with 2D also needs the 2D engine drained ---

bool drained_2d(const Sis315Dev& d) {
    for (uint32_t i = 0; i < 3; ++i)
        if ((r32(d.mmio, kQStatus) & (kQs2dIdle | kQs2dEmpty)) != (kQs2dIdle | kQs2dEmpty)) return false;
    return true;
}

uint64_t sis315_fence(FbDev* self) {
    Sis315Dev& d = dev_of(self);
    if (!d.queue_on || d.hung || !q_room(d, 4)) return 0;
    if (d.has_3d) {
        while (d.pos & 15u) q_put(d, kNil3d);
        q_put(d, kReg3d | kFence), q_put(d, static_cast<uint32_t>(++d.seq)), q_put(d, kNil3d), q_put(d, kNil3d);
    } else {
        ++d.seq;
    }
    if (d.after_2d || d.pending_2d) {
        if (!d.drain_from) d.drain_from = d.seq;
        d.pending_2d = false;
    }
    q_publish(d);
    return d.seq;
}

bool sis315_fence_passed(FbDev* self, uint64_t token) {
    Sis315Dev& d = dev_of(self);
    if (token <= d.retired || !d.queue_on) return true;
    if (d.has_3d && !d.hung) {
        const uint32_t hw = r32(d.mmio, kFence);
        if (static_cast<int32_t>(hw - static_cast<uint32_t>(token)) >= 0) {
            if (!d.drain_from || token < d.drain_from) return d.retired = token, true;
            if (drained_2d(d)) return d.drain_from = 0, d.retired = token, true;
        }
    }
    if (d.hung || all_idle(d)) {
        d.retired = d.seq, d.drain_from = 0;
        return true;
    }
    return false;
}

// --- 2D engine: sis-common register lists as REG2D writes, each started 16 byte aligned ---

// The base must be 16 byte aligned: the rest moves into x
bool surf(uint64_t off, uint32_t pitch, uint32_t cpp, uint32_t& x, sis::Surf2d& s) {
    const uint32_t mis = static_cast<uint32_t>(off & 15u);
    if (!cpp || mis % cpp || off + mis > 0xffffffffu) return false;
    s = {static_cast<uint32_t>(off) - mis, pitch, cpp}, x += mis / cpp;
    return true;
}

bool emit_2d(Sis315Dev& d, const gpu::Vec<sis::Op2d>& ops) {
    for (const sis::Op2d& o : ops) {
        if (!q_room(d, 2u * o.n + 4u)) return false;
        while (d.pos & 15u) q_put(d, kNil2d);
        for (uint32_t i = 0; i < o.n; ++i) q_put(d, kReg2d | o.reg[i]), q_put(d, o.val[i]);
    }
    d.after_2d = d.pending_2d = true;
    return true;
}

bool fill(Sis315Dev& d, uint64_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    sis::Surf2d s;
    if (!d.queue_on || !surf(off, pitch, cpp, x, s)) return false;
    if (cpp < 4) color &= (1u << 8 * cpp) - 1u;
    gpu::Vec<sis::Op2d> ops;
    for (uint32_t done = 0; done < h;) {
        const uint32_t rows = h - done < sis::k2dMaxRows ? h - done : sis::k2dMaxRows;
        if (!ops.resize(ops.size() + 1) || !sis::op2d_fill(sis::Gen::k315, s, x, y + done, w, rows, color, ops[ops.size() - 1])) return false;
        done += rows;
    }
    if (!emit_2d(d, ops)) return false;
    ++d.fills;
    return true;
}

bool copy(Sis315Dev& d, uint64_t doff, uint32_t dpitch, uint32_t dx, uint32_t dy, uint64_t soff, uint32_t spitch, uint32_t sx, uint32_t sy,
          uint32_t w, uint32_t h, uint32_t cpp) {
    sis::Surf2d ds, ss;
    if (!d.queue_on || !surf(doff, dpitch, cpp, dx, ds) || !surf(soff, spitch, cpp, sx, ss)) return false;
    const bool same = ds.addr == ss.addr && ds.pitch == ss.pitch;
    if (!same) { // separate surfaces may not share memory
        const uint64_t d0 = ds.addr + uint64_t{dy} * dpitch, d1 = ds.addr + uint64_t{dy + h} * dpitch;
        const uint64_t s0 = ss.addr + uint64_t{sy} * spitch, s1 = ss.addr + uint64_t{sy + h} * spitch;
        if (d0 < s1 && s0 < d1) return false;
    }
    gpu::Vec<sis::Op2d> ops;
    for (uint32_t done = 0; done < h;) {
        const uint32_t rows = h - done < sis::k2dMaxRows ? h - done : sis::k2dMaxRows;
        if (same && rows != h) return false; // overlapping parts would run in the wrong order
        if (!ops.resize(ops.size() + 1) ||
            !sis::op2d_copy(sis::Gen::k315, ss, sx, sy + done, ds, dx, dy + done, w, rows, ops[ops.size() - 1]))
            return false;
        done += rows;
    }
    if (!emit_2d(d, ops)) return false;
    ++d.copies;
    return true;
}

uint32_t screen_cpp(const FbDev* f) { return (f->bpp + 7u) / 8u; }

bool sis315_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = screen_cpp(self);
    return fill(dev_of(self), off, pitch_px * cpp, cpp, x, y, w, h, rgb);
}

bool sis315_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
                    uint32_t h) {
    const uint32_t cpp = screen_cpp(self);
    return copy(dev_of(self), dst, pitch_px * cpp, dx, dy, src, pitch_px * cpp, sx, sy, w, h, cpp);
}

bool sis315_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return fill(dev_of(self), a.off, a.pitch, bytes, a.x, a.y, w, h, pixel);
}

bool sis315_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    return copy(dev_of(self), dst.off, dst.pitch, dst.x, dst.y, src.off, src.pitch, src.x, src.y, w, h, bytes);
}

// Zeroes as rows of 4096 bytes and a shorter last one
bool sis315_vram_clear(FbDev* self, uint64_t off, uint64_t bytes) {
    Sis315Dev& d = dev_of(self);
    constexpr uint32_t kRow = 4096;
    if ((off | bytes) & 3u || off + bytes > d.base.vram_bytes) return false;
    const uint64_t rows = bytes / kRow;
    for (uint64_t r = 0; r < rows;) {
        const uint32_t n = rows - r < sis::k2dMaxRows ? static_cast<uint32_t>(rows - r) : sis::k2dMaxRows;
        if (!fill(d, off + r * kRow, kRow, 4, 0, 0, kRow / 4, n, 0)) return false;
        r += n;
    }
    const uint32_t tail = static_cast<uint32_t>(bytes % kRow);
    return !tail || fill(d, off + rows * kRow, kRow, 4, 0, 0, tail / 4, 1, 0);
}

void sis315_flush(FbDev* self) { q_publish(dev_of(self)); }

void sis315_stop(FbDev* self) { (void)q_wait_idle(dev_of(self)); }

// --- Display ---

uint8_t sr06_mode(uint32_t depth) { return sis::sr06_depth(sis::Gen::k315, depth); }

uint32_t screen_pitch(uint32_t w, uint32_t depth) { return align_to(w * depth_bpp(depth) / 8u, 16u); }

bool set_mode(Sis315Dev& d, const modes::ModeTiming& m, uint32_t depth) {
    const uint32_t pitch = screen_pitch(m.hdisplay, depth);
    if (!sr06_mode(depth) || uint64_t{pitch} * m.vdisplay > d.base.vram_bytes || pitch / 4u > 0xfffu) return false;
    (void)q_wait_idle(d);
    if (!sis::crt1_set_mode(d.io, sis::Gen::k315, m, depth, pitch)) return false;
    sis::crt1_set_start(d.io, sis::Gen::k315, 0);
    d.scanout = 0;
    FbDev& b = d.base;
    b.width = m.hdisplay, b.height = m.vdisplay, b.pitch = pitch, b.fb_bytes = size_t{pitch} * m.vdisplay;
    (void)b.set_depth(depth);
    (void)queue_setup(d); // without linear memory the mode stays and the engines are off
    return true;
}

bool sis315_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    Sis315Dev& d = dev_of(self);
    if (!(self->depths & depth_bit(depth))) return false;
    modes::ModeTiming m;
    if (!modes::mode_pick(d.edid.valid ? &d.edid : nullptr, width, height, sis::kVclkMax, m) || m.hdisplay != width || m.vdisplay != height)
        return false;
    return set_mode(d, m, depth);
}

bool sis315_set_scanout(FbDev* self, uint32_t off, bool vsync) {
    Sis315Dev& d = dev_of(self);
    if (off & 15u || off + self->fb_bytes > self->vram_bytes) return false;
    (void)q_wait_idle(d);
    if (vsync) d.io.wait_vretrace();
    sis::crt1_set_start(d.io, sis::Gen::k315, off);
    d.scanout = off;
    return true;
}

void sis315_status(FbDev* self, gpu::Vec<char>& out) {
    const Sis315Dev& d = dev_of(self);
    auto put = [&out](const char* s) { while (*s) (void)out.push(*s++); };
    auto num = [&out](uint64_t v) {
        char b[24];
        int n = 0;
        do b[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        while (n) (void)out.push(b[--n]);
    };
    put(" queue="), put(d.queue_on ? (d.hung ? "stopped" : "on") : "off"), put(" fence="), num(d.seq);
    put(" triangles="), num(d.triangles), put(" fills="), num(d.fills), put(" copies="), num(d.copies);
}

// SR14: 1 MiB << [7:4], [3:2] = 1 or 3 doubles it, 2 adds half (sis315_drv.c SIS315_VRAM_SR14_315)
uint32_t vram_size(const vga::Io& io) {
    const uint8_t r = io.sr(0x14);
    uint64_t size = uint64_t{1} << (20 + ((r & 0xf0) >> 4));
    const uint32_t k = (r >> 2) & 3u;
    if (k == 1 || k == 3) size <<= 1;
    else if (k == 2) size += size / 2;
    return size > 0x80000000u ? 0x80000000u : static_cast<uint32_t>(size);
}

// Depth of an extended mode from SR06 [4:2]
uint32_t mode_depth(const vga::Io& io) {
    const uint8_t sr06 = io.sr(0x06);
    constexpr uint32_t kDepths[] = {8, 15, 16, 32};
    for (const uint32_t depth : kDepths)
        if ((sr06 & 0x1e) == (sr06_mode(depth) & 0x1e) && (sr06 & kSr06Extended)) return depth;
    return 0;
}

void read_edid(Sis315Dev& d) {
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &sis::kDdcOps, const_cast<vga::Io*>(&d.io), "sis-315 DDC");
    gpu::Vec<uint8_t> raw;
    if (!edid_read_all(ddc.ad, raw) || !modes::edid_parse(raw.data(), raw.size(), d.edid) || !d.edid.valid) return;
    d.base.edid_data = d.edid.raw.data(), d.base.edid_len = d.edid.raw.size();
}

} // namespace
} // namespace fb::sis315

namespace fb {
using namespace sis315;

FbDev* probe_sis_315_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    const uint16_t ports = abi::pci_bar_port(p, 2);
    const uintptr_t vram_va = abi::pci_bar_va(p, 0), mmio = abi::pci_bar_va(p, 1);
    vga::Io io = sis::relocated_io(ports);
    if (!ports || !vram_va || !mmio || !io.ok()) {
        usr::KlogLine(ring).s("[sis-315] no relocated I/O ports or BARs on this platform, not used");
        return nullptr;
    }
    if (!sis::unlock(io)) {
        usr::KlogLine(ring).s("[sis-315] extended registers stay locked, not used");
        return nullptr;
    }
    Sis315Dev& d = g_sis315;
    d = Sis315Dev{};
    d.ring = &ring, d.mmio = mmio, d.io = io, d.device = p.device;
    d.has_3d = p.device == 0x0325; // the vendor ICD has no render path on the 310 and 315
    d.vram = vram_size(io);
    if (p.bar[0].map_size && p.bar[0].map_size < d.vram) d.vram = static_cast<uint32_t>(p.bar[0].map_size);
    if (d.vram < 4u * kQueueBytes) return nullptr;
    d.qsize = kQueueBytes, d.qmask = kQueueBytes - 1u, d.qbase = d.vram - kQueueBytes, d.scratch = d.qbase - kScratchBytes;

    FbDev& b = d.base;
    b.name = p.device == 0x0310 ? "sis-315h" : p.device == 0x0315 ? "sis-315" : "sis-315pro";
    b.hw_present = true;
    b.pixels = reinterpret_cast<volatile uint32_t*>(vram_va);
    b.vram_bytes = d.scratch;
    b.depths = kDepth8 | kDepth15 | kDepth16 | kDepth32;
    b.scanout_align = 4096;
    b.hw_set_mode = sis315_set_mode, b.hw_set_scanout = sis315_set_scanout, b.hw_status = sis315_status;
    b.hw_wait_idle = sis315_wait_idle, b.hw_flush = sis315_flush, b.hw_stop = sis315_stop;
    b.hw_fence = sis315_fence, b.hw_fence_passed = sis315_fence_passed;
    b.hw_fill_rect = sis315_fill_rect, b.hw_blit_2d = sis315_blit_2d, b.hw_fill_area = sis315_fill_area, b.hw_copy_area = sis315_copy_area;
    b.hw_vram_clear = sis315_vram_clear;
    b.hw_2d_accel = true;
    read_edid(d);

    abi::FbBootInfo boot{};
    const bool have_boot = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&boot), sizeof(boot), 6, 111)) == 0 &&
                           boot.present && boot.width && boot.height;
    const uint32_t depth = mode_depth(io);
    if (have_boot && depth && boot.bpp == depth_bpp(depth) && !(boot.pitch & 15u) && uint64_t{boot.pitch} * boot.height <= b.vram_bytes) {
        b.width = boot.width, b.height = boot.height, b.pitch = boot.pitch, b.fb_bytes = size_t{boot.pitch} * boot.height;
        (void)b.set_depth(depth);
        sis::crt1_set_start(io, sis::Gen::k315, 0);
        (void)queue_setup(d);
    } else {
        // Text mode: a mode of the monitor, 32 bpp while front, back and depth buffer fit in half the memory
        modes::ModeTiming m;
        if ((!d.edid.valid || !modes::mode_preferred(d.edid, sis::kVclkMax, m) || m.hdisplay > 2048 || m.vdisplay > 2048) &&
            !modes::mode_pick(nullptr, 1024, 768, sis::kVclkMax, m))
            return nullptr;
        const uint32_t want = 3ull * screen_pitch(m.hdisplay, 32) * m.vdisplay <= b.vram_bytes / 2 ? 32u : 16u;
        if (!set_mode(d, m, want)) return nullptr;
    }
    if (!d.queue_on) usr::KlogLine(ring).s("[sis-315] no linear video memory, the engines stay off");
    if (d.queue_on && d.has_3d) sis315_init_pipe(b);
    b.hw_3d_accel = d.queue_on && d.has_3d;
    usr::KlogLine(ring).s("[sis-315] ").s(b.name).s(", video memory ").u(d.vram >> 10).s(" KiB, ").u(b.width).s("x").u(b.height).s(" depth ")
        .u(b.depth()).s(d.has_3d ? ", 3D" : ", 2D only (no 3D facts for this chip)");
    return &b;
}

} // namespace fb
