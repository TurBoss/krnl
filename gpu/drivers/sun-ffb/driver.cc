// Sun Creator/Creator3D (FFB1, FFB2, FFB2+) and Elite3D (AFB M3/M6) on UPA: probe from the OF tree
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "common/pci_client.h"
#include "common/read_all.h"
#include "drivers/sun-ffb/ffb_internal.h"
#include "usr/usr.h"

namespace fb::ffb {

namespace {

FfbDev g_ffb; // one board per gpu-srv

bool str_starts(const char* s, const char* p) {
    while (*p)
        if (*s++ != *p++) return false;
    return true;
}

// path is NUL-terminated; appends "/" and n characters of s
void append(gpu::Vec<char>& path, const char* s, size_t n) {
    if (path.size()) path.pop();
    (void)path.push('/');
    for (size_t i = 0; i < n; ++i) (void)path.push(s[i]);
    (void)path.push('\0');
}

// Depth-first search of /dev/dt for the nth node named compat or compat@unit; path becomes its directory
bool find_node(abi::IoRing& ring, gpu::Vec<char>& path, const char* compat, uint32_t& n) {
    gpu::Vec<char> dir;
    if (!usr::read_all(ring, path.data(), dir)) return false;
    const size_t base = path.size(), clen = __builtin_strlen(compat);
    for (size_t i = 0; i < dir.size();) {
        const char* e = dir.data() + i;
        size_t len = 0;
        while (i + len < dir.size() && e[len]) ++len;
        i += len + 1;
        if (!len || e[len - 1] != '/') continue; // a property
        const bool match = len > clen && str_starts(e, compat) && (e[clen] == '@' || e[clen] == '/');
        append(path, e, len - 1);
        if (match && n-- == 0) return true;
        if (!match && find_node(ring, path, compat, n)) return true;
        (void)path.resize(base);
        path[base - 1] = '\0';
    }
    return false;
}

bool prop_u32(abi::IoRing& ring, const gpu::Vec<char>& node, const char* name, uint32_t& v) {
    gpu::Vec<char> p, data;
    for (char c : node) (void)p.push(c);
    append(p, name, __builtin_strlen(name));
    if (!usr::read_all(ring, p.data(), data) || data.size() < 5) return false;
    const auto* b = reinterpret_cast<const uint8_t*>(data.data());
    v = uint32_t{b[0]} << 24 | uint32_t{b[1]} << 16 | uint32_t{b[2]} << 8 | b[3];
    return true;
}

// The Linux DRM driver's board detection: the strapping byte has to be read twice
void detect_board(FfbDev& d, bool afb_node) {
    d.fbcfg0 = fbc_rd(d, kRegFbcfg0);
    const bool std_res = (d.fbcfg0 & kFbcfg0ResMask) == kFbcfg0ResStd;
    if (afb_node) {
        d.kind = Board::kAfb;
        d.caps = kCapDouble | kCapZ | kCapStencil | kCapPick | (std_res ? kCapFastFill : 0u);
        return;
    }
    (void)rd8(d.board + kOffExp);
    d.strap = rd8(d.board + kOffExp);
    switch (d.strap & 0x78) {
    case 0x00: case 0x08: case 0x18: d.kind = Board::kFfb1; break;
    case 0x30: d.kind = Board::kFfb2Plus; break;
    default: d.kind = Board::kFfb2; break; // FFB2+/horizontal like the old drivers
    }
    d.caps = (d.strap & 2u ? kCapZ : 0u) | (std_res ? kCapFastFill : 0u);
    // in the high resolution the two buffers form one large frame buffer
    if ((d.strap & 1u) && (d.fbcfg0 & kFbcfg0ResMask) != kFbcfg0ResHigh) d.caps |= kCapDouble;
}

// Raster state the Elite3D float pipeline expects (the DRI context defaults)
bool afb_state(FfbDev& d) {
    if (!afb_restore(d) || !fifo_reserve(d, 1)) return false;
    put(d, kRegAfbRaster, 0x04000016u);
    return wait_idle(d);
}

// The X planes of the screen with its window ID, in both buffers
bool paint_wid(FfbDev& d) {
    const uint32_t fbcv = kFbcWbA | ((d.caps & kCapDouble) ? kFbcWbB : 0u) | kFbcRbA | kFbcWeForceOn | kFbcWmCombined | kFbcSbBoth |
                          kFbcXeOn | kFbcRgbeOff | kFbcZeOff | kFbcYeOff;
    if (!wait_idle(d) || !fifo_reserve(d, 16)) return false;
    put(d, kRegPpc, kPpcRaw | kPpcZsConst | kPpcCsConst);
    put(d, kRegFbc, fbcv);
    put(d, kRegWid, d.wid);
    put(d, kRegXpmask, 0xff);
    put(d, kRegCmp, kCmpAllAlways);
    put(d, kRegRop, kRopAllNew);
    put(d, kRegPmask, 0xffffffffu);
    put(d, kRegDrawOp, kDrawRectangle);
    put(d, kRegXclip, 0);
    put(d, kRegVclipMin, 0);
    put(d, kRegVclipMax, 0x7fff7fffu);
    put(d, kRegBy, 0), put(d, kRegBx, 0), put(d, kRegBh, d.base.height), put(d, kRegBw, d.base.width);
    if (!fifo_reserve(d, 1)) return false;
    put(d, kRegXpmask, 0);
    return wait_idle(d);
}

bool hw_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    FfbDev& d = dev_of(self);
    auto is = [&](const char* k) { return __builtin_strlen(k) == len && !__builtin_memcmp(k, key, len); };
    if (is("fastfill")) {
        const bool can = (d.fbcfg0 & kFbcfg0ResMask) == kFbcfg0ResStd;
        d.caps = value && can ? d.caps | kCapFastFill : d.caps & ~kCapFastFill;
        return true;
    }
    return false;
}

// Plane B for a colour buffer of the screen's pitch that fits it, one at a time; depth comes from plane C (zs_high), the
// rest gets system memory: the engine renders only into A, B and C
bool bo_place(FbDev* self, const BoPlace& q, uint64_t& off) {
    FfbDev& d = dev_of(self);
    const bool fits = !q.color && q.pitch == kPitch && q.width <= d.base.width && q.height <= d.base.height &&
                      q.bytes <= d.base.fb_bytes;
    if (q.kind != BoKind::kColor || !fits || !accel(d) || !(d.caps & kCapDouble) || d.placed_b) return false;
    return off = kVramB, d.placed_b = true;
}

void bo_unplace(FbDev* self, uint64_t off, uint64_t) {
    if (off == kVramB) dev_of(self).placed_b = false;
}

const char* board_name(Board b) {
    switch (b) {
    case Board::kFfb1: return "Sun Creator FFB1";
    case Board::kFfb2: return "Sun Creator FFB2";
    case Board::kFfb2Plus: return "Sun Creator FFB2+";
    case Board::kAfb: return "Sun Elite3D";
    }
    return "Sun FFB";
}

} // namespace

FbDev* attach(abi::IoRing& ring, uintptr_t board, bool afb_node, uint32_t width, uint32_t height, uint32_t board_type) {
    FfbDev* d = &g_ffb;
    *d = FfbDev{};
    d->ring = &ring, d->board = board, d->board_type = board_type;
    FbDev& b = d->base;
    b.width = width, b.height = height;
    detect_board(*d, afb_node);
    wr(fbc(*d) + kRegUcsr, kUcsrAllErrors);
    d->wid = rd8(d->board + kOffDfb8x); // the window ID the boot PROM painted

    // Elite3D raster operations lock the machine up on the boot microcode
    bool accel_ok = true;
    if (afb(*d)) {
        accel_ok = !afb_ucode_missing(*d) || afb_load_ucode(*d);
        if (accel_ok) d->caps |= kCapFloats;
    }
    if (accel_ok) d->caps |= kCapAccel;
    if (accel(*d) && afb(*d) && !afb_state(*d)) d->caps &= ~(kCapAccel | kCapFloats);
    (void)dac_init(*d);
    if (accel(*d) && !paint_wid(*d)) d->caps &= ~kCapAccel;

    b.name = "sun-ffb";
    b.hw_present = true;
    b.hw_info = board_name(d->kind);
    b.pitch = kPitch;
    (void)b.set_depth(32);
    (void)b.set_format(abi::Fmt2d::kRgbx8888);
    b.depths = kDepth32;
    b.tnl_coord_min = -30000.0f, b.tnl_coord_max = 30000.0f; // 16.16 vertex registers, targets up to 2048 pixels in
    b.pixels = reinterpret_cast<volatile uint32_t*>(d->board + kOffDfb24);
    b.fb_bytes = size_t{kPitch} * height;
    b.vram_bytes = d->caps & kCapDouble ? kVramB + b.fb_bytes : b.fb_bytes; // the offsets of A and B, bo_place decides
    b.hw_bo_place = bo_place, b.hw_bo_unplace = bo_unplace;
    b.hw_set = hw_set;
    init_display(b);
    if (accel(*d)) {
        init_2d(b);
        init_pipe(b);
    }
    usr::KlogLine(ring).s("sun-ffb: ").s(b.hw_info).s(" ").u(width).s("x").u(height).s(d->caps & kCapDouble ? " double buffered" : "")
        .s(d->caps & kCapZ ? " Z" : "").s(d->caps & kCapStencil ? " stencil" : "").s(d->caps & kCapFastFill ? " fastfill" : "")
        .s(accel(*d) ? "" : " unaccelerated").s(" wid=").u(d->wid).s(d->pac2 ? " PAC2" : " PAC1").s(" strap=0x").x(d->strap, 2);
    return &b;
}

} // namespace fb::ffb

namespace fb {

FbDev* probe_sun_ffb(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    using namespace ffb;
    if (dev.kind != abi::kPlatformSunFfb || !dev.mmio_va || dev.mmio_size < kApertureBytes) return nullptr;
    const bool afb_node = usr::dt_compat_is(dev, "SUNW,afb");
    // the nth board of this name in the platform devices is the nth node in the OF tree
    uint32_t nth = 0;
    bool seen = false;
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& o) {
        if (o.mmio_va == dev.mmio_va) return !(seen = true);
        if (usr::dt_compat_is(o, dev.compat)) ++nth;
        return true;
    }, abi::kPlatformSunFfb);
    gpu::Vec<char> node;
    for (const char* c = "/dev/dt"; *c; ++c) (void)node.push(*c);
    (void)node.push('\0');
    uint32_t width = 0, height = 0, board_type = 0;
    if (!seen || !find_node(ring, node, dev.compat, nth) || !prop_u32(ring, node, "width", width) ||
        !prop_u32(ring, node, "height", height) || !width || !height || width > kMaxDim || height > kMaxDim) {
        usr::KlogLine(ring).s("sun-ffb: ").s(dev.compat).s(": no width/height in the OF node");
        return nullptr;
    }
    (void)prop_u32(ring, node, "board_type", board_type);

    return attach(ring, static_cast<uintptr_t>(dev.mmio_va), afb_node, width, height, board_type);
}

} // namespace fb
