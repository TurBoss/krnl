// NVIDIA GF100 2D/3D acceleration: FbDev hooks on the 3D (0x9097), M2MF (0x9039) and 2D (0x902D) classes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "accel.h"
#include "sm20.h"
#include "cg/sm20_cg.h"
#include "core/mem.h"

#include "usr/usr.h"

namespace fb::nvf {

namespace {

// gpu-srv VRAM offsets are relative to the scanout base; the driver pool above them is off limits.
bool to_vram(const Device& d, uint32_t off, uint64_t bytes, uint64_t& vram) {
    vram = d.scanout_vram + off;
    return bytes && vram + bytes <= d.bar1_size - kCpuPoolSize;
}

constexpr uint32_t kMaxDim = 8192;

// Rect inside a pitch_px x kMaxDim surface, computed without 32-bit wrap.
bool rect_ok(uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return pitch_px && pitch_px <= kMaxDim && w && h && uint64_t{x} + w <= pitch_px && uint64_t{y} + h <= kMaxDim;
}

// Hand the 3D object back from the pipe path before the 3D-class fill.
void take_3d(Device& d, Pb& pb) {
    if (d.accel->pipe_state) pipe_leave(d, pb);
}

void m2mf_upload(Device& d, uint64_t vram, const uint32_t* src, uint32_t words) {
    while (words) {
        const uint32_t n = words < kM2mfChunk ? words : kM2mfChunk;
        Pb pb(d, 8 + n);
        if (!pb.ok()) return;
        const uint64_t va = kVmBase + vram;
        pb.sq(kM2mf, 0x0238, hi(va), lo(va));
        pb.sq(kM2mf, 0x031c, n * 4, 1);
        pb.sq(kM2mf, 0x0300, 0x100111);
        pb.ni(kM2mf, 0x0304, n);
        for (uint32_t i = 0; i < n; ++i) pb.word(src[i]);
        src += n;
        vram += n * 4ull;
        words -= n;
    }
}

} // namespace

// Inline M2MF upload of arbitrary bytes, ordered with the channel; the last word may be partial.
void m2mf_push(Device& d, uint64_t vram, const void* src, uint32_t bytes) {
    const auto* p = static_cast<const uint8_t*>(src);
    while (bytes) {
        const uint32_t n = bytes < kM2mfChunk * 4 ? bytes : kM2mfChunk * 4, words = (n + 3) / 4;
        Pb pb(d, 8 + words);
        if (!pb.ok()) return;
        const uint64_t va = kVmBase + vram;
        pb.sq(kM2mf, 0x0238, hi(va), lo(va));
        pb.sq(kM2mf, 0x031c, n, 1);
        pb.sq(kM2mf, 0x0300, 0x100111);
        pb.ni(kM2mf, 0x0304, words);
        for (uint32_t i = 0; i < words; ++i) {
            uint32_t w = 0;
            __builtin_memcpy(&w, p + i * 4, i * 4 + 4 <= n ? 4 : n - i * 4);
            pb.word(abi::le32_to_cpu(w));
        }
        p += n;
        vram += n;
        bytes -= n;
    }
}

namespace {

void rt_pitch(Pb& pb, uint64_t vram, uint32_t pitch_bytes, uint32_t height) {
    const uint64_t va = kVmBase + vram;
    pb.sq(k3d, 0x0800, hi(va), lo(va), pitch_bytes, height, 0xcf, 0x1000, 1, 0, 0);
    pb.sq(k3d, 0x121c, 0x0fac6881);
}

// ---- 2D ----

bool hw_fill_rect(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                  uint32_t rgb) {
    Device& d = dev(self);
    uint64_t vram;
    const uint32_t pitch = pitch_px * 4;
    if (!rect_ok(pitch_px, x, y, w, h) || !to_vram(d, dst, uint64_t{y + h} * pitch, vram)) return false;
    Pb pb(d, 40 + kPipeLeaveWords);
    if (!pb.ok()) return false;
    take_3d(d, pb);
    auto ch = [&](uint32_t s) { return fu(static_cast<float>((rgb >> s) & 0xff) / 255.0f); };
    pb.sq(k3d, 0x0d80, ch(16), ch(8), ch(0), ch(24));
    rt_pitch(pb, vram, pitch, y + h);
    pb.imm(k3d, 0x1538, 0);
    pb.sq(k3d, 0x0ff4, w << 16 | x, h << 16 | y);
    pb.sq(k3d, 0x19d0, 0x3c);
    return true;
}

void blit_once(Pb& pb, uint64_t dst, uint64_t src, uint32_t pitch, uint32_t rows, uint32_t pitch_px, uint32_t dx,
               uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint64_t dva = kVmBase + dst, sva = kVmBase + src;
    pb.sq(k2d, 0x0200, 0xcf, 1);
    pb.sq(k2d, 0x0214, pitch, pitch_px, rows, hi(dva), lo(dva));
    pb.sq(k2d, 0x0230, 0xcf, 1);
    pb.sq(k2d, 0x0244, pitch, pitch_px, rows, hi(sva), lo(sva));
    pb.imm(k2d, 0x088c, 0);
    pb.sq(k2d, 0x08b0, dx, dy, w, h);
    pb.sq(k2d, 0x08c0, 0, 1, 0, 1);
    pb.sq(k2d, 0x08d0, 0, sx, 0, sy);
}

// Overlapping copies inside one surface are split into non-overlapping bands with an idle in between.
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx,
                uint32_t sy, uint32_t w, uint32_t h) {
    Device& d = dev(self);
    if (!rect_ok(pitch_px, dx, dy, w, h) || !rect_ok(pitch_px, sx, sy, w, h)) return false;
    const uint32_t pitch = pitch_px * 4;
    const uint32_t rows = (dy > sy ? dy : sy) + h;
    uint64_t dv, sv;
    if (!to_vram(d, dst, uint64_t{rows} * pitch, dv) || !to_vram(d, src, uint64_t{rows} * pitch, sv)) return false;
    const bool same = dv == sv;
    const bool overlap = same && dx < sx + w && sx < dx + w && dy < sy + h && sy < dy + h && (dx != sx || dy != sy);
    if (!overlap) {
        Pb pb(d, 32);
        if (!pb.ok()) return false;
        blit_once(pb, dv, sv, pitch, rows, pitch_px, dx, dy, sx, sy, w, h);
        return true;
    }
    if (dy != sy) {
        const uint32_t band = dy > sy ? dy - sy : sy - dy;
        for (uint32_t done = 0; done < h; done += band) {
            const uint32_t n = h - done < band ? h - done : band;
            const uint32_t off = dy > sy ? h - done - n : done;
            Pb pb(d, 34);
            if (!pb.ok()) return false;
            blit_once(pb, dv, sv, pitch, rows, pitch_px, dx, dy + off, sx, sy + off, w, n);
            pb.imm(k2d, 0x0110, 0);
        }
    } else {
        const uint32_t band = dx > sx ? dx - sx : sx - dx;
        for (uint32_t done = 0; done < w; done += band) {
            const uint32_t n = w - done < band ? w - done : band;
            const uint32_t off = dx > sx ? w - done - n : done;
            Pb pb(d, 34);
            if (!pb.ok()) return false;
            blit_once(pb, dv, sv, pitch, rows, pitch_px, dx + off, dy, sx + off, sy, n, h);
            pb.imm(k2d, 0x0110, 0);
        }
    }
    return true;
}

// Expand MSB-first rows (byte padded) on the CPU and stream them through M2MF to keep stream order.
bool hw_blit_mono1bpp(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      uint32_t fg, uint32_t bg, const uint8_t* bits, size_t bits_len) {
    Device& d = dev(self);
    const uint32_t stride = (w + 7) / 8;
    uint64_t vram;
    if (!rect_ok(pitch_px, x, y, w, h) || uint64_t{stride} * h > bits_len ||
        !to_vram(d, dst, uint64_t{y + h} * pitch_px * 4, vram))
        return false;
    auto* row = static_cast<uint32_t*>(usr::malloc(w * 4));
    if (!row) return false;
    for (uint32_t r = 0; r < h; ++r) {
        const uint8_t* b = bits + static_cast<size_t>(r) * stride;
        for (uint32_t c = 0; c < w; ++c) row[c] = ((b[c >> 3] & (0x80 >> (c & 7))) ? fg : bg) & 0x00ffffff;
        m2mf_upload(d, vram + (static_cast<uint64_t>(y + r) * pitch_px + x) * 4, row, w);
    }
    usr::free(row);
    return true;
}

void hw_wait_idle(FbDev* self) {
    Device& d = dev(self);
    (void)fence_wait(d, fence_emit(d));
}

// One-time object binding and 3D defaults (Mesa nvc0_screen_create order, macros replaced by direct methods).
bool init_classes(Device& d) {
    Accel& a = *d.accel;
    const uint64_t code = a.code.va(), runout = a.runout.va(), tls = a.tls.va(), vab = a.vab.va();
    const uint64_t tic = a.txc.va(), tsc = tic + 0x10000, cbva = a.cb.va();
    {
        Pb pb(d, 64);
        if (!pb.ok()) return false;
        pb.sq(k3d, 0x0000, 0x9097);
        pb.sq(kM2mf, 0x0000, 0x9039);
        pb.sq(k2d, 0x0000, 0x902d);
        nv::gf100::emit_2d_defaults(pb);
    }
    {
        Pb pb(d, nv::gf100::kDefaultsWords);
        if (!pb.ok()) return false;
        nv::gf100::emit_3d_defaults(pb, {code, runout, tls, a.tls.size, vab, tic, tsc, kTexEntries}, false);
    }
    {
        Pb pb(d, kCpSetupWords);
        if (!pb.ok()) return false;
        cp_setup(d, pb);
    }
    {
        Pb pb(d, 160);
        if (!pb.ok()) return false;
        emit_fixed_defaults(pb);
        pb.sq(k3d, 0x2380, cb::kSize, hi(cbva), lo(cbva));
        pb.imm(k3d, 0x2410, 1);
        pb.imm(k3d, 0x2490, 1);
        pb.imm(k3d, 0x0110, 0);
    }
    return fence_wait(d, fence_emit(d));
}

} // namespace

void emit_fixed_defaults(Pb& pb) { nv::gf100::emit_fixed_defaults(pb); }

namespace {
uint64_t tls_bytes(const Device& d, uint32_t thread) { return nv::gf100::tls_bytes(thread, 48, d.gr.topo.tpc_total); }
} // namespace

// Draws in flight use the old area: it is released once the GPU is idle, TEMP_ADDRESS / TEMP_SIZE follow.
bool tls_reserve(Device& d, uint32_t bytes) {
    Accel& a = *d.accel;
    if (bytes <= a.tls_thread) return true;
    if (bytes > kSm20LocalMax) return false;
    if (!fence_wait(d, fence_emit(d))) return false;
    const uint64_t old = a.tls.size;
    d.gpu_heap.release(a.tls.vram, old);
    Mem m = d.alloc(d.gpu_heap, tls_bytes(d, bytes), 0x20000);
    const bool grown = static_cast<bool>(m);
    if (!grown) m = d.alloc(d.gpu_heap, old, 0x20000);
    if (!m) return d.fail("accel: TLS area lost");
    a.tls = m;
    if (grown) a.tls_thread = bytes;
    Pb pb(d, 12);
    if (!pb.ok()) return false;
    pb.sq(k3d, 0x0790, hi(m.va()), lo(m.va()), static_cast<uint32_t>(m.size >> 32), static_cast<uint32_t>(m.size));
    pb.sq(kCp, 0x0790, hi(m.va()), lo(m.va()), static_cast<uint32_t>(m.size >> 32), static_cast<uint32_t>(m.size));
    if (grown) d.log("accel: TLS area grown to ", bytes, " bytes per thread");
    return grown;
}

// Mesa nvc0_screen_resize_text_area doubles the text area up to 8 MiB; programs keep no CPU copy here, so
// the code moves along at the same offsets once the GPU is idle.
bool code_grow(Device& d, uint64_t bytes) {
    Accel& a = *d.accel;
    const Mem old = a.code;
    const uint64_t used = old.size - kCodePad;
    uint64_t size = used;
    while (size < used + bytes) size <<= 1;
    if (size > kCodeMax) return false;
    Mem m = d.alloc(d.cpu_heap, size + kCodePad, 0x1000);
    if (!m) m = d.alloc(d.gpu_heap, size + kCodePad, 0x1000);
    if (!m || !fence_wait(d, fence_emit(d))) return false;
    for (uint64_t i = 0; i < used; i += 4) d.vwr32(m.vram + i, d.vrd32(old.vram + i));
    if (d.cpu_visible(old.vram, old.size)) d.cpu_heap.release(old.vram, old.size);
    else d.gpu_heap.release(old.vram, old.size);
    a.code = m;
    a.code_heap.release(used, size - used);
    Pb pb(d, 6);
    if (!pb.ok()) return false;
    pb.sq(k3d, 0x1608, hi(m.va()), lo(m.va()));
    pb.sq(kCp, 0x1608, hi(m.va()), lo(m.va()));
    a.code_dirty = true;
    d.log("accel: code segment grown to ", size, " bytes");
    return true;
}

bool accel_init(Device& d) {
    auto* a = gpu::make<Accel>();
    if (!a) return d.fail("accel: no memory");
    d.accel = a;
    a->code = d.alloc(d.cpu_heap, kCodeSize + kCodePad, 0x1000);
    a->txc = d.alloc(d.cpu_heap, 0x20000, 0x1000);
    a->cb = d.alloc(d.cpu_heap, cb::kSize, 0x100);
    a->runout = d.alloc(d.cpu_heap, 0x100, 0x100);
    a->tls = d.alloc(d.gpu_heap, tls_bytes(d, a->tls_thread), 0x20000);
    a->vab = d.alloc(d.gpu_heap, 1ull << 20, 0x20000);
    if (!a->code || !a->txc || !a->cb || !a->runout || !a->tls || !a->vab)
        return d.fail("accel: no vram");
    d.vfill(a->txc);
    d.vfill(a->runout);
    d.vfill(a->cb);
    d.vwr32(a->txc.vram + 0x10000, 0x00002000); // TSC 0 stays valid for unlinked sampling
    if (!init_classes(d)) return d.fail("accel: 3d init failed");
    return pipe_init(d);
}

void accel_hook(Device& d) {
    FbDev& b = d.base;
    b.hw_2d_accel = true;
    b.hw_3d_accel = true;
    b.hw_stencil = true;
    b.hw_fill_rect = hw_fill_rect;
    b.hw_blit_2d = hw_blit_2d;
    b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_wait_idle = hw_wait_idle;
    b.hw_work = hw_work;
    pipe_hook(d);
}

} // namespace fb::nvf
