// Intel Sandy Bridge and Haswell display: the pipe the firmware has set up, page flips and the cursor
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/render.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kCursorBytes = 64 * 64 * 4, kFrameUs = 100000;

uint32_t rd(const Device& d, uint32_t r) { return d.rd(d.disp.pipe + r); }
void wr(const Device& d, uint32_t r, uint32_t v) { d.wr(d.disp.pipe + r, v); }

bool set_scanout_hook(FbDev* self, uint32_t off, bool vsync) {
    Device& d = dev(self);
    if (off & (kPage - 1) || uint64_t{off} + uint64_t{d.pitch} * d.height > d.vram_bytes) return false;
    if (d.r3d && !before_gpu_read(d, {off, uint64_t{d.pitch} * d.height})) return false;
    (void)gpu_idle(d); // the image is complete
    const uint32_t at = d.pool + off;
    d.shown = off;
    wr(d, reg::kDspSurf, at); // taken up at the next vertical blank
    if (vsync) (void)d.wait_for([&] { return rd(d, reg::kDspSurfLive) == at; }, kFrameUs);
    return true;
}

// The cursor fetches 4 cache lines per row; the firmware leaves no watermark for a cursor it does not show.
void cursor_watermark(Device& d) {
    constexpr uint32_t kMask = 0xff, kLines = 16;
    const uint32_t n = d.disp.pipe / reg::kPipeStride, r = n == 0 ? reg::kWm0A : n == 1 ? reg::kWm0B : reg::kWm0C;
    if ((d.rd(r) & kMask) < kLines) d.rmw(r, kMask, kLines);
    for (uint32_t i = 0; i < 3; ++i) d.rmw(reg::kWmLp1 + 4 * i, reg::kWmLpEnable, 0);
}

bool cursor_set_hook(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    Device& d = dev(self);
    auto* p = reinterpret_cast<volatile uint32_t*>(d.aperture + d.disp.cursor);
    for (uint32_t i = 0; i < 64 * 64; ++i) p[i] = abi::cpu_to_le32(argb[i]);
    wmb();
    d.disp.hot_x = hot_x < 64 ? hot_x : 63;
    d.disp.hot_y = hot_y < 64 ? hot_y : 63;
    return true;
}

bool cursor_move_hook(FbDev* self, int32_t x, int32_t y, bool visible) {
    Device& d = dev(self);
    Display& s = d.disp;
    x -= static_cast<int32_t>(s.hot_x);
    y -= static_cast<int32_t>(s.hot_y);
    const bool on = visible && x > -64 && y > -64 && x < static_cast<int32_t>(d.width) && y < static_cast<int32_t>(d.height);
    if (on != s.cursor_on) {
        if (on) cursor_watermark(d);
        // The cursor takes the plane's way through gamma and colour conversion.
        const uint32_t plane = rd(d, reg::kDspCntr);
        wr(d, reg::kCurFbc, 0);
        wr(d, reg::kCurCntr, !on ? 0u : reg::kCurMode64Argb | (plane & reg::kDspGamma ? reg::kCurGamma : 0u) |
                                        (plane & reg::kDspCsc ? reg::kCurCsc : 0u));
        s.cursor_on = on;
    }
    const auto coord = [](int32_t v) { return v < 0 ? 1u << 15 | static_cast<uint32_t>(-v) : static_cast<uint32_t>(v); };
    wr(d, reg::kCurPos, coord(y) << 16 | coord(x));
    wr(d, reg::kCurBase, on ? d.pool + s.cursor : 0u);
    return true;
}

// The link keeps its timing: the fitter scales any smaller image to the panel and keeps its shape.
bool show_size(Device& d, uint32_t w, uint32_t h) {
    Display& s = d.disp;
    const uint32_t pitch = (w * 4 + 63) & ~63u, fitter = s.pipe / reg::kPipeStride * reg::kPfStride;
    if (w < 64 || h < 64 || w > s.width || h > s.height || uint64_t{pitch} * h > d.vram_bytes) return false;
    const bool native = w == s.width && h == s.height;
    if (!native && !s.can_scale) return false;
    (void)gpu_idle(d);
    uint32_t fw = s.width, fh = s.height;
    if (w * s.height > h * s.width) fh = (h * s.width / w) & ~1u;
    else fw = (w * s.height / h) & ~1u;

    for (uint32_t i = 0; i < 3; ++i) d.rmw(reg::kWmLp1 + 4 * i, reg::kWmLpEnable, 0); // computed for the old size
    d.rmw(reg::kIpsCtl, reg::kIpsEnable, 0); // only allowed with a plane on
    (void)d.wait(reg::kIpsCtl, reg::kIpsEnable, 0, kFrameUs);
    const uint32_t frame = rd(d, reg::kFrameCount);
    wr(d, reg::kDspCntr, rd(d, reg::kDspCntr) & ~reg::kDspEnable);
    wr(d, reg::kDspSurf, d.pool);
    (void)d.wait_for([&] { return rd(d, reg::kFrameCount) - frame >= 2; }, kFrameUs);
    wr(d, reg::kPipeSrc, (w - 1) << 16 | (h - 1));
    if (!native) d.wr(reg::kPfCtl + fitter, reg::kPfEnable | reg::kPfMedium | s.pipe / reg::kPipeStride << 29);
    else if (d.rd(reg::kPfCtl + fitter) & reg::kPfEnable) d.wr(reg::kPfCtl + fitter, 0);
    d.wr(reg::kPfWinPos + fitter, native ? 0 : (s.width - fw) / 2 << 16 | (s.height - fh) / 2);
    d.wr(reg::kPfWinSize + fitter, native ? 0 : fw << 16 | fh); // arms all three
    wr(d, reg::kDspStride, pitch);
    wr(d, reg::kDspOffset, 0);
    for (uint64_t i = 0; i < uint64_t{pitch} / 4 * h; ++i) reinterpret_cast<volatile uint32_t*>(d.aperture)[i] = 0;
    wmb();
    wr(d, reg::kDspCntr, rd(d, reg::kDspCntr) | reg::kDspEnable);
    wr(d, reg::kDspSurf, d.pool);
    d.width = w, d.height = h, d.pitch = pitch;
    d.fb_bytes = size_t{pitch} * h;
    return true;
}

bool set_mode_hook(FbDev* self, uint32_t w, uint32_t h, uint32_t bpp) { return bpp == 32 && show_size(dev(self), w, h); }

void get_modes_hook(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    static constexpr uint16_t kSizes[][2] = {{1920, 1440}, {1920, 1200}, {1920, 1080}, {1600, 1200}, {1600, 900}, {1440, 960},
                                             {1280, 1024}, {1280, 960}, {1280, 800}, {1280, 720}, {1080, 720}, {1024, 768}, {800, 600}, {640, 480}};
    const Display& s = dev(self).disp;
    abi::DrmModeInfo m{};
    m.width = s.width, m.height = s.height, m.refresh_hz = s.refresh;
    m.flags = abi::kDrmModeFlagPreferred;
    (void)out.push(m);
    m.flags = 0;
    for (const auto& z : kSizes) {
        if (!s.can_scale || z[0] > s.width || z[1] > s.height || (z[0] == s.width && z[1] == s.height)) continue;
        m.width = z[0], m.height = z[1];
        (void)out.push(m);
    }
}

// Pixel clock from the link clock and its M/N ratio; only the panel's port has a fixed one.
uint32_t refresh_rate(const Device& d) {
    static constexpr uint32_t kLinkKhz[] = {540000, 270000, 162000};
    const uint32_t t = d.disp.trans, sel = d.rd(reg::kPortClkSelA) >> 29, n = d.rd(t + reg::kLinkN1) & 0xffffff;
    const uint32_t total = ((d.rd(t + reg::kHtotal) >> 16) + 1) * ((d.rd(t + reg::kVtotal) >> 16) + 1);
    if (t != reg::kTransEdp || sel > 2 || !n) return 60;
    const uint64_t khz = abi::divmod_u64_u32(uint64_t{kLinkKhz[sel]} * (d.rd(t + reg::kLinkM1) & 0xffffff), n);
    return static_cast<uint32_t>(abi::divmod_u64_u32(khz * 1000 + total / 2, total));
}

// Pipe behind the panel transcoder or else the first one a digital port uses.
bool find_pipe(Device& d) {
    const uint32_t edp = d.rd(reg::kDdiFuncCtlEdp);
    d.log("display: power wells ", d.rd(reg::kPowerWellBios), " ", d.rd(reg::kPowerWellDriver));
    if (edp >> 31) {
        const uint32_t in = edp >> 12 & 7;
        d.disp.pipe = (in == 5 ? 1u : in == 6 ? 2u : 0u) * reg::kPipeStride;
        d.disp.trans = reg::kTransEdp;
        d.disp.can_scale = in != 0; // input 0 bypasses the power well the fitter sits in
        d.log("display: panel transcoder ", edp, " pipe ", d.disp.pipe / reg::kPipeStride);
        return true;
    }
    for (uint32_t n = 0; n < 3; ++n) {
        if (!(d.rd(reg::kDdiFuncCtl + n * reg::kPipeStride) >> 31)) continue;
        d.disp.pipe = d.disp.trans = n * reg::kPipeStride;
        d.disp.can_scale = true;
        return true;
    }
    return d.fail("display: no active pipe");
}

uint32_t fence_count(const Device& d) { return d.gen7() ? 32 : 16; }

// Whether an X-tiled fence shows the surface at `fb` linear to the CPU.
bool fenced(const Device& d, uint32_t fb) {
    const uint64_t end = uint64_t{fb} + uint64_t{d.pitch} * d.height;
    for (uint32_t i = 0; i < fence_count(d); ++i) {
        const uint32_t lo = d.rd(reg::kFenceLo + i * 8), hi = d.rd(reg::kFenceHi + i * 8);
        if ((lo & (reg::kFenceValid | reg::kFenceTileY)) == reg::kFenceValid && (lo & ~0xfffu) == fb &&
            uint64_t{hi & ~0xfffu} + kPage >= end && ((hi & 0xfff) + 1) * 128 == d.pitch) return true;
    }
    return false;
}

void snb_status(FbDev* self, gpu::Vec<char>& out) {
    const Device& d = dev(self);
    char buf[96];
    size_t n = usr::append_str(buf, 0, d.disp.pipe ? " pipe=B" : " pipe=A");
    n = usr::append_str(buf, n, " scanline=");
    n = usr::append_uint(buf, n, rd(d, reg::kScanline) & 0x1fff);
    n = usr::append_str(buf, n, " bcs_seqno=");
    n = usr::append_uint(buf, n, d.bcs->seqno);
    n = usr::append_str(buf, n, d.bcs->ok ? " bcs=up" : " bcs=down");
    (void)out.append(buf, n);
}

} // namespace

// Sandy Bridge has two fixed plane/pipe pairs and a separate linear offset.
// Keep firmware timings and accept only a verified XRGB8888 scanout that the CPU sees linear.
bool snb_display_init(Device& d, uint32_t fb) {
    constexpr uint32_t kFormat = 0xfu << 26, kXrgb = 6u << 26, kRotate = 1u << 15;
    if (!d.width || !d.height || d.width > d.pitch / 4 || d.height > 4096 || d.width > 8192 ||
        d.pitch > 32767 || d.pte_base < 0x200000) return d.fail("display: invalid Sandy Bridge layout");
    if (((d.rd(reg::kCurCntr) | d.rd(reg::kSnbCurBCntr)) & reg::kCurMode) ||
        ((d.rd(reg::kDvsCntr) | d.rd(reg::kDvsCntr + reg::kPipeStride)) & reg::kDspEnable))
        return d.fail("display: active cursor or sprite");
    for (uint32_t i = 0; i < 2; ++i) {
        d.disp.pipe = i * reg::kPipeStride;
        if (!(rd(d, reg::kPipeConf) & (1u << 31))) continue;
        const uint32_t ctl = rd(d, reg::kDspCntr);
        d.log("display: plane ", ctl, " stride ", rd(d, reg::kDspStride));
        d.log("display: surface ", rd(d, reg::kDspSurf) + uint64_t{rd(d, reg::kDspLinOff)}, " source size ", rd(d, reg::kPipeSrc));
        if ((ctl & (reg::kDspEnable | kFormat | kRotate)) != (reg::kDspEnable | kXrgb)) continue;
        if (d.rd(reg::kDspCntr + (1 - i) * reg::kPipeStride) & reg::kDspEnable) continue;
        const uint32_t src = rd(d, reg::kPipeSrc);
        if (((src >> 16) & 0x1fff) + 1 != d.width || (src & 0xfff) + 1 != d.height ||
            (rd(d, reg::kDspStride) & ~63u) != d.pitch) continue;
        const uint64_t surface = rd(d, reg::kDspSurf) & ~(kPage - 1);
        const bool tiled = ctl & reg::kDspTiled;
        if (surface + (tiled ? 0 : rd(d, reg::kDspLinOff)) != fb) continue;
        if (tiled && (rd(d, reg::kDspOffset) || !fenced(d, fb))) return d.fail("display: tiled surface without a matching fence");
        d.hw_status = snb_status;
        return true;
    }
    return d.fail("display: no matching Sandy Bridge plane");
}

// Apple's firmware shows an X-tiled surface behind a fence; the pool, the blitter and page flips are linear.
bool display_make_linear(Device& d, uint32_t fb) {
    const uint32_t ctl = rd(d, reg::kDspCntr), words = d.pitch / 4 * d.height;
    const bool tiled = ctl & reg::kDspTiled;
    gpu::Vec<uint32_t> image;
    if (tiled) {
        if (!image.resize(words)) return d.fail("display: no memory for the firmware image");
        for (uint32_t i = 0; i < words; ++i) image[i] = d.pixels[i];
        for (uint32_t i = 0; i < 2; ++i) d.rmw(reg::kDpfcCtl + i * reg::kDpfcStride, reg::kDpfcEnable, 0);
    }
    for (uint32_t i = 0; i < fence_count(d); ++i) d.wr(reg::kFenceLo + i * 8, 0);
    (void)d.rd(reg::kFenceLo);
    if (!tiled) return true;
    for (uint32_t i = 0; i < words; ++i) d.pixels[i] = image[i];
    wmb();
    wr(d, reg::kDspLinOff, 0);
    wr(d, reg::kDspCntr, ctl & ~reg::kDspTiled);
    wr(d, reg::kDspSurf, fb);
    d.log("display: firmware surface made linear, plane ", rd(d, reg::kDspCntr));
    return true;
}

// An earlier instance of the driver may have left another surface and the cursor on, in memory that is gone.
bool display_take(Device& d, uint32_t fb) {
    if (!d.hsw()) return d.fail("display: needs a Haswell display engine");
    if (!find_pipe(d)) return false;
    wr(d, reg::kCurCntr, 0);
    wr(d, reg::kCurBase, 0);
    if ((rd(d, reg::kDspSurf) & ~(kPage - 1)) == fb || rd(d, reg::kDspOffset) || rd(d, reg::kDspCntr) & reg::kDspTiled) return true;
    wr(d, reg::kDspSurf, fb);
    (void)d.wait_for([&] { return rd(d, reg::kDspSurfLive) == fb; }, kFrameUs);
    return true;
}

// What planes, sprites and cursors of all pipes read. The sprites of Sandy Bridge can scale, but none may be on there.
bool display_used(const Device& d, gpu::Vec<GttRange>& used) {
    bool ok = true;
    const auto add = [&](uint64_t at, uint64_t bytes) {
        ok = used.push({at & ~uint64_t{kPage - 1}, (at + bytes + kPage - 1) & ~uint64_t{kPage - 1}}) && ok;
    };
    const auto plane = [&](uint32_t r, uint32_t rows) {
        const uint32_t ctl = d.rd(r), pitch = d.rd(r + reg::kPlaneStride) & ~63u, y = d.rd(r + reg::kPlaneOffset) >> 16;
        const bool tiled = ctl & reg::kDspTiled;
        if (!(ctl & reg::kDspEnable)) return;
        const uint64_t skip = tiled ? 0 : d.hsw() ? uint64_t{y} * pitch : d.rd(r + reg::kPlaneLinOff);
        if (tiled) rows = (rows + y + 7) & ~7u;
        add((d.rd(r + reg::kPlaneSurf) & ~(kPage - 1)) + skip, uint64_t{pitch} * rows);
        add((d.rd(r + reg::kPlaneLive) & ~(kPage - 1)) + skip, uint64_t{pitch} * rows);
    };
    // On Haswell only pipe A works without the power well.
    const bool well = (d.rd(reg::kPowerWellBios) | d.rd(reg::kPowerWellDriver)) & reg::kPowerWellOn;
    const uint32_t pipes = d.snb() ? 2 : d.hsw() && !well ? 1 : 3;
    for (uint32_t i = 0; i < pipes; ++i) {
        const uint32_t at = i * reg::kPipeStride, sprite = at + (d.snb() ? reg::kDvsCntr : reg::kSprCntr);
        const uint32_t cur = d.snb() && i ? reg::kSnbCurBCntr : at + reg::kCurCntr, mode = d.rd(cur) & reg::kCurMode;
        plane(at + reg::kDspCntr, (d.rd(at + reg::kPipeSrc) & 0xfff) + 1);
        plane(sprite, (d.rd(sprite + reg::kSpriteSize) >> 16 & 0xfff) + 1);
        const uint32_t size = (mode & 7) == 2 ? 128 : (mode & 7) == 3 ? 256 : 64;
        if (mode) add(d.rd(cur + reg::kCurBase - reg::kCurCntr) & ~(kPage - 1), size * size * 4);
    }
    return ok;
}

bool display_init(Device& d) {
    Display& s = d.disp;
    const uint32_t ht = d.rd(s.trans + reg::kHtotal), vt = d.rd(s.trans + reg::kVtotal);
    s.width = (ht & 0xffff) + 1, s.height = (vt & 0xffff) + 1;
    s.refresh = refresh_rate(d);
    d.log("display: panel ", s.width, " x ", s.height);
    d.log("display: refresh ", s.refresh, " LP watermark ", d.rd(reg::kWmLp1));
    const uint32_t cntr = rd(d, reg::kDspCntr), surf = rd(d, reg::kDspSurf), src = rd(d, reg::kPipeSrc);
    d.log("display: plane ", cntr, " stride ", rd(d, reg::kDspStride));
    d.log("display: surface ", surf, " source size ", src);
    d.log("display: fitter ", d.rd(reg::kPfCtl + d.disp.pipe / reg::kPipeStride * reg::kPfStride), " watermark ", d.rd(reg::kWm0A));
    if (cntr & reg::kDspTiled) return d.fail("display: the plane shows a tiled surface");
    d.vram_bytes -= kCursorBytes; // page aligned, as the pool
    d.disp.cursor = static_cast<uint32_t>(d.vram_bytes);
    if (!show_size(d, s.width, s.height) && !show_size(d, d.width, d.height)) return d.fail("display: no mode fits");
    d.hw_set_scanout = set_scanout_hook;
    d.hw_set_mode = set_mode_hook;
    d.hw_get_modes = get_modes_hook;
    d.hw_cursor = true;
    d.hw_cursor_set = cursor_set_hook;
    d.hw_cursor_move = cursor_move_hook;
    return true;
}

} // namespace fb::gen6
