// PS3 RSX display under LV1: ps3av modes, scanout flips of both heads with flip/vblank interrupts, hardware cursor
// Display part of René's ps3rsx DRM driver (ps3rsx_kms.c), on the PS3 HAL's platform device and calls.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "abi/sony_rsx.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/fb_drv.h"
#include "drivers/sony-rsx/modes.h"

namespace fb {
namespace {

namespace av = hw::ps3av;

constexpr uint64_t kAttrFlip = 0x102, kAttrCursor = 0x10b, kAttrCursorEnable = 0x10c;
constexpr uint64_t kCursorInit = 1, kCursorOffset = 2, kCursorPos = 3, kCursorOn = 1, kCursorOff = 2;
constexpr uint32_t kCursorDim = 64, kHeads = 2;
constexpr uint64_t kCursorBytes = kCursorDim * kCursorDim * 4u, kCursorReserve = 64u << 10;

// driver_info layout and interrupt bits [ps3rsx_drv.h:65-104]; ps3rsx watches head 1
constexpr uint32_t kDiSize = 128u << 10, kDiHead = 0x10b8, kDiHeadStride = 0x40, kDiHeadVblank = 0x30, kDiIrqMask = 0x12c0;
constexpr uint32_t kIrqHead = 1;
constexpr uint32_t kIrqVsync = 1u << kIrqHead, kIrqGraphError = 1u << 2, kIrqFlip = 1u << (3 + kIrqHead);
constexpr uint32_t kFlipWaitMs = 100; // five frames at 50 Hz
constexpr uint32_t kRegionDriverInfo = 1; // kDevMapPlatform aux[2] of the HAL's regions 1-4

struct RsxDev {
    FbDev base{};
    abi::IoRing* ring = nullptr;
    uint32_t index = 0;
    uintptr_t vram = 0;
    uint64_t vram_size = 0;
    uint32_t mode_id = 0;
    uint64_t cursor_off = 0;
    uint32_t cursor_image[kCursorDim * kCursorDim]{};
    uint32_t hot_x = 0, hot_y = 0;
    int32_t shift_x = -1, shift_y = -1; // of the image now in local memory
    bool cursor_on = false;
    char info[96]{};
    volatile uint8_t* di = nullptr; // driver_info, big-endian
    uint32_t irq = 0;               // claimed line, 0: polled
    uint32_t irq_mask = 0;
    bool flip_pending = false;
    uint32_t flip_off = 0;
    uint64_t flip_vblank = 0;
    uint64_t vblanks = 0, flips = 0, flips_irq = 0, flips_vblank = 0, flips_timeout = 0, graph_errors = 0;
};

RsxDev g_rsx;

int32_t rsx_call(RsxDev& d, abi::PlatformCall& pc) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&pc), sizeof(pc),
                               abi::kDevMapPlatformCall, 100);
    q.aux[0] = d.index;
    return usr::ring_call(*d.ring, q);
}

bool attribute(RsxDev& d, uint64_t attr, uint64_t a, uint64_t b, uint64_t c = 0, uint64_t e = 0) {
    abi::PlatformCall pc{};
    pc.op = abi::kRsxAttribute;
    pc.arg[0] = attr, pc.arg[1] = a, pc.arg[2] = b, pc.arg[3] = c, pc.arg[4] = e;
    return rsx_call(d, pc) == abi::kErrOk;
}

constexpr uint32_t be32(uint32_t v) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return __builtin_bswap32(v);
#else
    return v;
#endif
}

uint32_t di_read32(const RsxDev& d, uint32_t off) { return be32(*reinterpret_cast<const volatile uint32_t*>(d.di + off)); }

uint64_t head_vblank(const RsxDev& d) {
    const uint32_t at = kDiHead + kIrqHead * kDiHeadStride + kDiHeadVblank;
    return uint64_t{di_read32(d, at)} << 32 | di_read32(d, at + 4);
}

// LV1 raises the context outlet only for bits set in driver_info's mask
void irq_mask_set(RsxDev& d, uint32_t mask) {
    if (!d.di || mask == d.irq_mask) return;
    *reinterpret_cast<volatile uint32_t*>(d.di + kDiIrqMask) = be32(mask);
    usr::io_mb();
    d.irq_mask = mask;
}

// Reads and clears the context's interrupt status; a flip is done on its interrupt or a later vblank (ps3rsx_kms_irq)
void service(RsxDev& d) {
    abi::PlatformCall pc{};
    pc.op = abi::kRsxIntr;
    const uint32_t status = rsx_call(d, pc) == abi::kErrOk ? static_cast<uint32_t>(pc.ret[0]) : 0u;
    if (status & kIrqVsync) ++d.vblanks;
    if (status & kIrqGraphError) ++d.graph_errors;
    if (!d.flip_pending) return;
    if (status & kIrqFlip) ++d.flips_irq;
    else if (d.di && head_vblank(d) > d.flip_vblank) ++d.flips_vblank;
    else return;
    d.flip_pending = false;
    irq_mask_set(d, d.irq_mask & ~kIrqVsync);
}

void rsx_irq(FbDev* self) { service(*reinterpret_cast<RsxDev*>(self)); }

bool wait_flip(RsxDev& d) {
    for (uint32_t waited = 0; d.flip_pending; ++waited) {
        service(d);
        if (!d.flip_pending) break;
        if (waited >= kFlipWaitMs) {
            ++d.flips_timeout, d.flip_pending = false;
            irq_mask_set(d, d.irq_mask & ~kIrqVsync);
            return false;
        }
        usr::sleep_ms(*d.ring, 1);
    }
    return true;
}

// The flip latches at the next vblank of each head (display sync mode 2 of the HAL)
bool flip(RsxDev& d, uint32_t vram_off) {
    if (d.flip_pending) (void)wait_flip(d);
    usr::io_mb();
    irq_mask_set(d, d.irq_mask | kIrqVsync);
    d.flip_vblank = d.di ? head_vblank(d) : 0;
    bool ok = true;
    for (uint32_t head = 0; head < kHeads; ++head) ok &= attribute(d, kAttrFlip, head, vram_off);
    d.flip_pending = ok, d.flip_off = vram_off;
    if (ok) ++d.flips;
    else irq_mask_set(d, d.irq_mask & ~kIrqVsync);
    return ok;
}

// The AV manager's port through the HAL, whose calls do not wait: retries with a sleep here
struct AvPort {
    RsxDev* d = nullptr;
    bool write(const uint8_t* p, size_t n) {
        size_t done = 0;
        for (uint32_t idle = 0; done < n && idle < 1000;) {
            abi::PlatformCall pc{};
            pc.op = abi::kRsxAvWrite;
            pc.data = reinterpret_cast<uintptr_t>(p);
            pc.data_len = static_cast<uint32_t>(n);
            pc.arg[0] = done; // the HAL checks the whole packet each time
            if (rsx_call(*d, pc) != abi::kErrOk) return false;
            done += pc.ret[0];
            if (pc.ret[0]) idle = 0;
            else ++idle, usr::sleep_ms(*d->ring, 1);
        }
        return done == n;
    }
    size_t read(uint8_t* p, size_t n, uint32_t timeout_ms) {
        size_t done = 0;
        for (uint32_t waited = 0; done < n;) {
            abi::PlatformCall pc{};
            pc.op = abi::kRsxAvRead;
            pc.data = reinterpret_cast<uintptr_t>(p + done);
            pc.data_len = static_cast<uint32_t>(n - done);
            if (rsx_call(*d, pc) != abi::kErrOk) break;
            done += pc.ret[0];
            if (pc.ret[0]) continue;
            if (waited++ >= timeout_ms) break;
            usr::sleep_ms(*d->ring, 1);
        }
        return done;
    }
    void sleep_ms(uint32_t ms) { usr::sleep_ms(*d->ring, ms); }
};

AvPort g_av_port;
av::Manager<AvPort> g_av{g_av_port};

void apply_mode(RsxDev& d, const av::Mode& m) {
    d.base.width = m.width;
    d.base.height = m.height;
    d.base.pitch = m.width * 4u; // ps3av sets pitch = width * 4, a flip has no stride
    (void)d.base.set_depth(32);
    d.base.fb_bytes = size_t{d.base.pitch} * m.height;
}

// Retires a queued flip of the same offset, else flips; with vsync it returns once the image is shown
bool rsx_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    RsxDev& d = *reinterpret_cast<RsxDev*>(self);
    if (d.flip_pending && d.flip_off == vram_off) return wait_flip(d), true;
    if (!flip(d, vram_off)) return false;
    if (vsync) (void)wait_flip(d);
    return true;
}

bool rsx_queue_scanout(FbDev* self, uint32_t vram_off) { return flip(*reinterpret_cast<RsxDev*>(self), vram_off); }

bool rsx_scanout_pending(FbDev* self) {
    RsxDev& d = *reinterpret_cast<RsxDev*>(self);
    if (d.flip_pending) service(d);
    return d.flip_pending;
}

void rsx_stop(FbDev* self) {
    RsxDev& d = *reinterpret_cast<RsxDev*>(self);
    if (d.flip_pending) (void)wait_flip(d);
    irq_mask_set(d, 0);
}

void rsx_status(FbDev* self, gpu::Vec<char>& out) {
    const RsxDev& d = *reinterpret_cast<const RsxDev*>(self);
    auto s = [&](const char* t) { (void)out.append(t, usr::cstr_len(t)); };
    auto u = [&](uint64_t v) {
        char b[24];
        (void)out.append(b, usr::append_uint(b, 0, v));
    };
    s(" mode="), u(d.mode_id & av::kModeMask), s(" irq="), s(d.irq ? "plug" : "poll"), s(" flips="), u(d.flips);
    s(" flips_irq="), u(d.flips_irq), s(" flips_vblank="), u(d.flips_vblank), s(" flips_timeout="), u(d.flips_timeout);
    s(" vblanks="), u(d.vblanks), s(" graph_errors="), u(d.graph_errors);
}

// Broadcast modes are always driven at their native resolution (ps3rsx_kms.c atomic_enable)
bool rsx_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    RsxDev& d = *reinterpret_cast<RsxDev*>(self);
    if (depth != 32) return false;
    const uint32_t id = rsx::pick(width, height, d.mode_id);
    const av::Mode* m = av::mode(id);
    if (!m || uint64_t{width} * height * 4u > d.base.vram_bytes) return false;
    if (id != (d.mode_id & av::kModeMask)) {
        const uint32_t full = id <= 10 ? av::kModeFull : 0u;
        const uint32_t with = id | full | (d.mode_id & (av::kModeDvi | av::kModeRgb | av::kModeHdcpOff));
        if (!g_av.hw.hdmi && !g_av.hw.avmulti && !g_av.hw_conf()) return false;
        if (!g_av.set_mode(with)) return false;
        d.mode_id = with;
    }
    apply_mode(d, *m);
    return true;
}

void rsx_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    const RsxDev& d = *reinterpret_cast<const RsxDev*>(self);
    rsx::modes(d.mode_id, d.base.vram_bytes, [&](const abi::DrmModeInfo& m) { (void)out.push(m); });
}

// The visible part at the image origin, the hardware takes unsigned positions (ps3rsx_kms.c cursor update)
void cursor_upload(RsxDev& d, uint32_t sx, uint32_t sy) {
    volatile uint32_t* dst = reinterpret_cast<volatile uint32_t*>(d.vram + d.cursor_off);
    for (uint32_t y = 0; y < kCursorDim; ++y)
        for (uint32_t x = 0; x < kCursorDim; ++x)
            dst[y * kCursorDim + x] = x + sx < kCursorDim && y + sy < kCursorDim ? d.cursor_image[(y + sy) * kCursorDim + x + sx] : 0u;
    usr::io_mb();
    for (uint32_t head = 0; head < kHeads; ++head) attribute(d, kAttrCursor, head, kCursorOffset, d.cursor_off);
    d.shift_x = static_cast<int32_t>(sx), d.shift_y = static_cast<int32_t>(sy);
}

bool rsx_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    RsxDev& d = *reinterpret_cast<RsxDev*>(self);
    for (uint32_t i = 0; i < kCursorDim * kCursorDim; ++i) d.cursor_image[i] = argb[i];
    d.hot_x = hot_x, d.hot_y = hot_y;
    d.shift_x = d.shift_y = -1;
    return true;
}

bool rsx_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    RsxDev& d = *reinterpret_cast<RsxDev*>(self);
    if (!visible) {
        if (d.cursor_on)
            for (uint32_t head = 0; head < kHeads; ++head) attribute(d, kAttrCursorEnable, head, kCursorOff);
        d.cursor_on = false;
        return true;
    }
    const int32_t px = x - static_cast<int32_t>(d.hot_x), py = y - static_cast<int32_t>(d.hot_y);
    const uint32_t sx = px < 0 ? static_cast<uint32_t>(-px < int32_t{kCursorDim} ? -px : kCursorDim) : 0u;
    const uint32_t sy = py < 0 ? static_cast<uint32_t>(-py < int32_t{kCursorDim} ? -py : kCursorDim) : 0u;
    if (static_cast<int32_t>(sx) != d.shift_x || static_cast<int32_t>(sy) != d.shift_y) cursor_upload(d, sx, sy);
    for (uint32_t head = 0; head < kHeads; ++head)
        attribute(d, kAttrCursor, head, kCursorPos, static_cast<uint64_t>(px < 0 ? 0 : px), static_cast<uint64_t>(py < 0 ? 0 : py));
    if (!d.cursor_on)
        for (uint32_t head = 0; head < kHeads; ++head) attribute(d, kAttrCursorEnable, head, kCursorOn);
    d.cursor_on = true;
    return true;
}

void put_info(RsxDev& d, const av::Mode& m, bool tiles) {
    usr::KlogLine(*d.ring).s("sony-rsx: ").u(static_cast<uint32_t>(d.vram_size >> 20)).s(" MiB local memory, ps3av mode ")
        .u(d.mode_id & av::kModeMask).s(" ").u(m.width).s("x").u(m.height).s(tiles ? ", tile/ZCULL areas" : "");
    const char* text = "Sony RSX (PS3, LV1)";
    size_t i = 0;
    for (; text[i] && i + 1 < sizeof(d.info); ++i) d.info[i] = text[i];
    d.info[i] = '\0';
    d.base.hw_info = d.info;
}

} // namespace

FbDev* probe_sony_rsx(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformSonyRsx || !dev.mmio_va || dev.mmio_size <= kCursorReserve) return nullptr;
    RsxDev& d = g_rsx;
    d = RsxDev{};
    d.ring = &ring;
    bool found = false;
    usr::for_each_platform_dev(ring, [&](uint32_t idx, const abi::PlatformDevInfo& o) {
        if (o.mmio_va != dev.mmio_va) return true;
        d.index = idx, found = true;
        return false;
    }, abi::kPlatformSonyRsx);
    if (!found) return nullptr;
    d.vram = static_cast<uintptr_t>(dev.mmio_va);
    d.vram_size = dev.mmio_size;
    g_av_port.d = &d;

    abi::PlatformCall pc{};
    pc.op = abi::kRsxInfo;
    if (rsx_call(d, pc) != abi::kErrOk) return nullptr;
    d.mode_id = static_cast<uint32_t>(pc.ret[0]);
    const uint64_t boot_offset = pc.ret[1];
    const bool tiles = pc.ret[3] & 1u;

    FbDev& b = d.base;
    b.name = "sony-rsx";
    b.hw_present = true;
    b.depths = kDepth32;
    b.pixels = reinterpret_cast<volatile uint32_t*>(d.vram);
    d.cursor_off = (d.vram_size - kCursorReserve) & ~uint64_t{0xFFFF};
    b.vram_bytes = static_cast<size_t>(d.cursor_off);
    b.hw_set_mode = rsx_set_mode;
    b.hw_get_modes = rsx_get_modes;
    b.hw_set_scanout = rsx_set_scanout;
    b.hw_queue_scanout = rsx_queue_scanout;
    b.hw_scanout_pending = rsx_scanout_pending;
    b.hw_stop = rsx_stop;
    b.hw_status = rsx_status;

    abi::PlatformDevInfo di{};
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&di), sizeof(di), abi::kDevMapPlatform, 101);
    q.aux[0] = d.index, q.aux[1] = abi::kPlatformSonyRsx, q.aux[2] = kRegionDriverInfo;
    if (usr::ring_call(ring, q) == 0 && di.mmio_va && di.mmio_size >= kDiSize) d.di = reinterpret_cast<volatile uint8_t*>(di.mmio_va);
    if (d.di && dev.irq && usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, dev.irq, 0, 0, 0, 102)) == 0)
        d.irq = dev.irq, b.wake_irq = dev.irq, b.hw_irq = rsx_irq;
    irq_mask_set(d, kIrqFlip | kIrqGraphError);

    // Without a boot mode (no console in the HAL) the AV manager picks one as at boot, 60 Hz region
    const av::Mode* m = av::mode(d.mode_id);
    if (!m) {
        if (!g_av.hw_conf()) return nullptr;
        const uint32_t id = g_av.auto_mode(av::kRegion60);
        if (!g_av.set_mode(id)) return nullptr;
        d.mode_id = id;
        m = av::mode(id);
    }
    apply_mode(d, *m);
    if (!rsx_set_scanout(&b, static_cast<uint32_t>(boot_offset), true)) return nullptr;

    for (uint32_t head = 0; head < kHeads; ++head) attribute(d, kAttrCursor, head, kCursorInit, 0);
    for (uint64_t i = 0; i < kCursorBytes / 4; ++i) reinterpret_cast<volatile uint32_t*>(d.vram + d.cursor_off)[i] = 0;
    b.hw_cursor = true;
    b.hw_cursor_set = rsx_cursor_set;
    b.hw_cursor_move = rsx_cursor_move;

    put_info(d, *m, tiles);
    return &b;
}

} // namespace fb
