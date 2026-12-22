// Host test: screens of 8, 15, 16, 24 and 32 bits per pixel through mode setting, 2D, the 2D hooks, the pipe and present
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "mock_kernel.h"
#include "core/fmt2d.h"
#include "core/shader/fmath.h"
#include "drivers/fb_drv.h"
#include "gpu-srv/draw2d.h"
#include <random>

using abi::Fmt2d;
using abi::GpuCmdOp;

namespace {

int g_checks, g_failed;
void check(bool ok, const char* what, uint32_t depth) {
    ++g_checks;
    if (!ok) ++g_failed, printf("FAIL %s at depth %u\n", what, depth);
}

constexpr size_t kVram = 32u << 20;
std::vector<uint32_t> g_vram(kVram / 4);
uint8_t* vram() { return reinterpret_cast<uint8_t*>(g_vram.data()); }
fb::FbDev g_card;
bool g_hooks;                         // the 2D hooks of the card take part
int g_fills, g_blits, g_monos, g_shows; // calls of the hooks that drew
uint32_t g_shown_at;
Fmt2d g_fmt32 = Fmt2d::kXrgb8888; // of the display at 32 bpp

uint32_t px_bytes() { return g_card.bpp / 8; }
uint32_t load(const uint8_t* p, uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v |= uint32_t{p[i]} << 8 * i;
    return v;
}
void store(uint8_t* p, uint32_t n, uint32_t v) {
    for (uint32_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(v >> 8 * i);
}
uint32_t screen_px(uint32_t x, uint32_t y) { return load(vram() + g_shown_at + size_t{y} * g_card.pitch + x * px_bytes(), px_bytes()); }

bool card_mode(fb::FbDev* d, uint32_t w, uint32_t h, uint32_t depth) {
    if (!(d->depths & fb::depth_bit(depth)) || w > 1024 || h > 768) return false;
    const uint32_t b = fb::depth_bpp(depth) / 8;
    d->width = w, d->height = h, d->pitch = (w * b + 63) & ~63u, d->fb_bytes = size_t{d->pitch} * h; // rows wider than w
    return d->set_depth(depth) && (depth != 32 || d->set_format(g_fmt32));
}

// What a 2D engine set up for the screen's depth does: pixels of the screen's size and pixel values of its format
bool fill(fb::FbDev*, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    if (!g_hooks) return false;
    for (uint32_t r = 0; r < h; ++r)
        for (uint32_t c = 0; c < w; ++c) store(vram() + off + (size_t{y + r} * pitch_px + x + c) * px_bytes(), px_bytes(), px);
    return ++g_fills, true;
}
bool blit(fb::FbDev*, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
          uint32_t h) {
    if (!g_hooks) return false;
    const size_t pitch = size_t{pitch_px} * px_bytes();
    for (uint32_t i = 0; i < h; ++i) {
        const uint32_t r = dy > sy && dst == src ? h - 1 - i : i;
        memmove(vram() + dst + (dy + r) * pitch + dx * px_bytes(), vram() + src + (sy + r) * pitch + sx * px_bytes(), w * px_bytes());
    }
    return ++g_blits, true;
}
bool mono(fb::FbDev*, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
          const uint8_t* bits, size_t len) {
    if (!g_hooks || size_t{w / 8} * h > len) return false;
    for (uint32_t r = 0; r < h; ++r)
        for (uint32_t c = 0; c < w; ++c)
            store(vram() + off + (size_t{y + r} * pitch_px + x + c) * px_bytes(), px_bytes(),
                  bits[r * (w / 8) + c / 8] >> (7 - c % 8) & 1 ? fg : bg);
    return ++g_monos, true;
}

struct Client {
    uint32_t pid, shm;
    std::vector<uint32_t> cs;
    explicit Client(uint32_t p) : pid(p), shm(100 + p) { mock::g_kernel.shm[shm].resize(4u << 20); }
    uint8_t* mem() { return mock::g_kernel.shm[shm].data(); }
    int32_t call(const abi::DrmReq& q, abi::DrmResp* resp = nullptr) {
        memcpy(mem(), &q, sizeof(q));
        mock::Request r;
        mock::g_kernel.post(r, pid, abi::OpCode::kWrite, shm, sizeof(q));
        const int32_t rc = mock::g_kernel.wait(r);
        if (resp) {
            mock::Request a;
            mock::g_kernel.post(a, pid, abi::OpCode::kRead, shm, sizeof(*resp));
            mock::g_kernel.wait(a);
            memcpy(resp, mem(), sizeof(*resp));
        }
        return rc;
    }
    abi::DrmResp create(abi::DrmReq r) {
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
        abi::DrmResp a{};
        return call(r, &a) < 0 ? abi::DrmResp{} : a;
    }
    void close(uint32_t h) {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemClose), r.handle = h;
        call(r);
    }
    void cmd(GpuCmdOp op, std::initializer_list<uint32_t> args) {
        cs.push_back(static_cast<uint32_t>(op) | static_cast<uint32_t>(args.size() + 1) << 16);
        cs.insert(cs.end(), args);
    }
    int32_t submit() {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit), r.cs_bytes = static_cast<uint32_t>(cs.size() * 4);
        r.cs_shm_id = shm, r.cs_shm_off = 4096;
        memcpy(mem() + 4096, cs.data(), cs.size() * 4);
        cs.clear();
        return call(r);
    }
    uint32_t read_argb(uint32_t handle, uint32_t x, uint32_t y) {
        abi::DrmReq q{};
        q.op = static_cast<uint32_t>(abi::DrmOp::kReadPixels), q.handle = handle;
        q.x = x, q.y = y, q.width = 1, q.height = 1, q.cs_shm_id = shm, q.cs_shm_off = 4096;
        return call(q) < 0 ? 0xdeadbeefu : abi::rd_le32(mem() + 4096);
    }
};

uint32_t f32(float v) { return gpu::fmath::bits(v); }

// The pixel value a colour has in the screen's format, and the colour it shows
uint32_t packed(uint32_t rgb) { return gpu::fmt2d_pack_rgb(g_card.fmt, rgb); }
uint32_t shown(uint32_t rgb) { return gpu::fmt2d_expand_rgb(g_card.fmt, packed(rgb)) & 0xffffffu; }
uint32_t colour_bits(uint32_t px) { return px & packed(0xffffff); } // without X bits a renderer may set

void mode(Client& c, uint32_t depth) {
    abi::DrmReq q{};
    q.op = static_cast<uint32_t>(abi::DrmOp::kModeSetCrtc), q.width = 300, q.height = 200, q.bpp = depth;
    abi::DrmResp r{};
    check(c.call(q, &r) >= 0 && r.status == 0, "mode set", depth);
    const Fmt2d want = depth == 32 ? g_fmt32 : gpu::depth_fmt(depth);
    check(g_card.depth() == depth && g_card.fmt == want && r.shm_id == static_cast<uint32_t>(g_card.fmt) &&
              r.bpp == g_card.bpp && r.pitch == g_card.pitch, "screen format after the mode set", depth);
    q = {};
    q.op = static_cast<uint32_t>(abi::DrmOp::kGetResources);
    check(c.call(q, &r) >= 0 && r.shm_id == static_cast<uint32_t>(g_card.fmt), "kGetResources reports the format", depth);
    g_shown_at = 0;
}

// Fills, copies and mono expansion on the screen, with the CPU and with the hooks; both give the same pixels
void screen_2d(Client& c, uint32_t depth, std::mt19937& rng) {
    std::vector<uint8_t> by_cpu;
    for (const bool hooks : {false, true}) {
        g_hooks = hooks;
        const int fills = g_fills, blits = g_blits, monos = g_monos;
        std::mt19937 r = rng;
        const uint32_t colour = r() & 0xffffff, other = r() & 0xffffff;
        c.cmd(GpuCmdOp::kFillRect, {0, 0, 0, 300, 200, other});
        c.cmd(GpuCmdOp::kFillRect, {0, 10, 20, 50, 30, colour});
        check(c.submit() >= 0, "fill of the screen", depth);
        const uint8_t* const b = vram() + 20 * g_card.pitch + 10 * px_bytes();
        const uint32_t want = packed(colour);
        bool bytes_ok = true; // the display reads pixel words with the low byte first, whatever the host
        for (uint32_t i = 0; i < px_bytes(); ++i) bytes_ok &= b[i] == (want >> 8 * i & 0xff);
        check(bytes_ok, "pixels in memory in little-endian order", depth);
        check(screen_px(10, 20) == packed(colour) && screen_px(59, 49) == packed(colour) && screen_px(60, 20) == packed(other),
              "filled pixels in the screen format", depth);
        const uint32_t rb = c.read_argb(0, 10, 20);
        check((rb & 0xffffff) == shown(colour) && (depth == 32 || rb >> 24 == 0xff), "screen read back as ARGB", depth);
        c.cmd(GpuCmdOp::kBlit2d, {0, 0, 100, 100, 10, 20, 50, 30});
        check(c.submit() >= 0 && screen_px(100, 100) == packed(colour) && screen_px(149, 129) == packed(colour), "copy on the screen", depth);
        std::vector<uint32_t> mono_cmd = {0, 200, 50, 16, 4, colour, other};
        for (int i = 0; i < 2; ++i) mono_cmd.push_back(r());
        c.cs.push_back(static_cast<uint32_t>(GpuCmdOp::kBlitMono1bpp) | static_cast<uint32_t>(mono_cmd.size() + 1) << 16);
        c.cs.insert(c.cs.end(), mono_cmd.begin(), mono_cmd.end());
        check(c.submit() >= 0, "mono expansion", depth);
        std::vector<uint8_t> rows(size_t{g_card.pitch} * 200);
        memcpy(rows.data(), vram(), rows.size());
        if (!hooks) by_cpu = rows;
        else check(rows == by_cpu, "the hooks draw what the CPU draws", depth);
        if (hooks) check(g_fills > fills && g_blits > blits && g_monos > monos, "the hooks of the screen's pixel size drew", depth);
    }
    g_hooks = false;
    rng.discard(8);
}

// A 2D surface in another format converts when it is copied to the screen
void surface_2d(Client& c, uint32_t depth) {
    abi::DrmReq q{};
    q.flags = abi::kGemFlag2d, q.width = 64, q.height = 32, q.fmt = static_cast<uint32_t>(Fmt2d::kArgb8888);
    const abi::DrmResp s = c.create(q);
    check(s.handle != 0, "2D surface", depth);
    c.cmd(GpuCmdOp::kFillRect, {s.handle, 0, 0, 64, 32, 0x00c08040});
    c.cmd(GpuCmdOp::kBlit2d, {0, s.handle, 5, 6, 0, 0, 64, 32});
    check(c.submit() >= 0 && screen_px(5, 6) == packed(0xc08040) && screen_px(68, 37) == packed(0xc08040), "converting copy to the screen",
          depth);
    c.close(s.handle);
}

// Window buffers of the screen's format: the software pipe renders them, present flips them; 32-bit ones convert
void window(Client& c, uint32_t depth) {
    abi::DrmReq caps{};
    caps.op = static_cast<uint32_t>(abi::DrmOp::kPipeCaps), caps.cs_shm_id = c.shm, caps.cs_shm_off = 4096;
    check(c.call(caps) >= 0, "pipe caps", depth);
    for (const bool same : {true, false}) {
        if (same && gpu::fmt2d_color(g_card.fmt) == abi::PipeFmt::kNone) { // 2D only: the console's buffer
            abi::DrmReq q{};
            q.flags = abi::kGemFlagVram | abi::kGemFlagScanout, q.width = 300, q.height = 200, q.bpp = 32;
            q.fmt = static_cast<uint32_t>(g_card.fmt);
            const abi::DrmResp b = c.create(q);
            c.cmd(GpuCmdOp::kFillRect, {b.handle, 0, 0, 300, 200, 0x00405060});
            abi::DrmReq ms{};
            ms.op = static_cast<uint32_t>(abi::DrmOp::kModeSetCrtc), ms.handle = b.handle, ms.width = 300, ms.height = 200;
            check(b.handle && c.submit() >= 0 && c.call(ms) >= 0 && g_shown_at == b.vram_off && screen_px(7, 7) == packed(0x405060),
                  "a buffer of a 2D-only screen format is shown", depth);
            g_shown_at = 0;
            c.close(b.handle);
            continue;
        }
        abi::DrmReq q{};
        q.flags = abi::kGemFlagVram, q.width = 300, q.height = 200, q.x = abi::kTexUseTarget;
        if (same && g_card.fmt != Fmt2d::kXrgb8888) q.fmt = static_cast<uint32_t>(g_card.fmt);
        else q.bpp = 32;
        if (!same && depth == 32) q.fmt = static_cast<uint32_t>(Fmt2d::kRgb565), q.bpp = 0;
        const abi::DrmResp b = c.create(q);
        check(b.handle != 0, "window colour buffer", depth);
        c.cmd(GpuCmdOp::kPipeSetTargets, {1, abi::kPipeNone, 0, 0, b.handle, 0, 0});
        c.cmd(GpuCmdOp::kPipeClear, {abi::kPipeClearColor, f32(1.0f), f32(0.5f), f32(0.25f), f32(1.0f), f32(1.0f), 0});
        const int flips = g_shows;
        c.cmd(GpuCmdOp::kPresent, {b.handle, 0, 0, 0, 0});
        check(c.submit() >= 0, "clear and present", depth);
        // 0.5 and 0.25 of the window format, then in the screen's
        const uint32_t want = same ? packed(0xff8040) : 0;
        if (same) {
            check(g_shows > flips && g_shown_at == b.vram_off, "a window of the screen's format flips", depth);
            const uint32_t px = colour_bits(screen_px(0, 0));
            check(px == want || px == packed(0xff7f40) || px == packed(0xff803f) || px == packed(0xff7f3f),
                  "rendered pixel in the screen format", depth);
        } else {
            check(g_shows == flips && g_shown_at == 0, "another format is copied", depth);
            const uint32_t argb = c.read_argb(b.handle, 3, 3) & 0xffffff;
            check(screen_px(3, 3) == packed(argb), "converted copy of the window", depth);
            if (g_card.fmt == Fmt2d::kRgbx8888) check(!vram()[3 * g_card.pitch + 3 * 4], "the window's alpha leaves X alone", depth);
        }
        g_shown_at = 0;
        c.close(b.handle);
    }
}

} // namespace

fb::FbDev* fb::probe_fb(abi::IoRing&) {
    fb::FbDev& d = g_card;
    d.name = "mock", d.pixels = g_vram.data(), d.hw_present = true, d.vram_bytes = kVram;
    d.depths = fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth24 | fb::kDepth32;
    d.hw_set_mode = card_mode, d.hw_fill_rect = fill, d.hw_blit_2d = blit, d.hw_blit_mono1bpp = mono;
    d.hw_set_scanout = [](fb::FbDev*, uint32_t off, bool) { return g_shown_at = off, ++g_shows, true; };
    (void)card_mode(&d, 300, 200, 32);
    return &d;
}

int main() {
    std::thread(server_main, 0).detach();
    std::mt19937 rng(1);
    Client c(10);
    // the last two of 32 bpp keep red in the low byte and the high one of the pixel word
    for (const uint32_t m : {32u, 24u, 16u, 15u, 8u, 0x120u, 16u, 0x220u, 8u, 32u}) {
        const uint32_t depth = m & 0xff;
        g_fmt32 = m >> 8 == 1 ? Fmt2d::kXbgr8888 : m >> 8 == 2 ? Fmt2d::kRgbx8888 : Fmt2d::kXrgb8888;
        mode(c, depth);
        screen_2d(c, depth, rng);
        surface_2d(c, depth);
        window(c, depth);
    }
    // a console's buffer on the screen itself does not keep a mode of more bytes out
    g_fmt32 = Fmt2d::kXrgb8888;
    mode(c, 8);
    abi::DrmReq q{};
    q.flags = abi::kGemFlagVram | abi::kGemFlagScanout, q.width = 300, q.height = 200, q.bpp = 32;
    q.fmt = static_cast<uint32_t>(g_card.fmt);
    const abi::DrmResp con = c.create(q);
    check(con.handle && con.vram_off == 0, "a console buffer aliases the screen", 8);
    mode(c, 32);
    c.close(con.handle);
    q = {};
    q.op = static_cast<uint32_t>(abi::DrmOp::kModeSetCrtc), q.width = 300, q.height = 200, q.bpp = 12;
    abi::DrmResp r{};
    const int32_t rc = c.call(q, &r);
    check((rc < 0 || r.status != 0) && g_card.depth() == 32, "an unknown depth is refused", 12);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t p = fb::rgb332_palette(i);
        check(gpu::fmt2d_expand_rgb(Fmt2d::kRgb332, i) == (p | 0xff000000u) || (gpu::fmt2d_expand_rgb(Fmt2d::kRgb332, i) & 0xffffff) == p,
              "the 8 bpp palette is the TrueColor ramp", 8);
    }
    printf("depth_test: %d checks, %d failed, %d fills, %d copies, %d monos, %d flips by the card\n", g_checks, g_failed, g_fills, g_blits,
           g_monos, g_shows);
    fflush(stdout);
    _Exit(g_failed != 0);
}
