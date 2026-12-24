// Model of the VMware SVGA II device for host tests: registers, frame buffer, FIFO and its 2D and cursor commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Written from Linux vmwgfx device_include/svga_reg.h (S), vmwgfx_cmd.c (C) and QEMU hw/display/vmware_vga.c (Q),
// not from the driver: numbers are spelled out here again.

#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace svgaemu {

struct Config {
    const char* name = "";
    uint32_t caps = 0, fifo_caps = 0;
    uint32_t mem_regs = 0;            // SVGA_REG_MEM_REGS with SVGA_CAP_EXTENDED_FIFO
    uint32_t vram = 16u << 20, fifo = 2u << 20;
    uint32_t max_w = 2368, max_h = 1770;
    std::vector<uint32_t> bpps{32};   // bits per pixel the host takes; the first is its own
    uint32_t depth16 = 16;            // SVGA_REG_DEPTH at 16 bpp: 15 or 16
    uint32_t pitch_align = 1;         // of SVGA_REG_BYTES_PER_LINE without pitch lock
    uint32_t versions = 2;            // highest SVGA_ID the device accepts
    uint32_t cmds_per_run = 0;        // commands a run reads, 0: all; the host runs on SYNC and when the guest yields
    bool qemu_surface = false;        // Q: rects are checked against a screen that takes a new mode at refresh()
};

struct Rect {
    uint32_t x, y, w, h;
};

struct Device {
    static constexpr uint32_t kMagic = 0x900000u << 8; // S:70-71
    // Capability bits (S:402-426, Q:172)
    static constexpr uint32_t kCapRectFill = 1, kCapRectCopy = 2, kCapCursor = 0x20, kCapCursorBypass2 = 0x80,
                              kCap8Bit = 0x100, kCapAlphaCursor = 0x200, kCapExtFifo = 0x8000, kCapPitchlock = 0x20000;
    static constexpr uint32_t kFifoCapFence = 1, kFifoCapPitchlock = 4, kFifoCapBypass3 = 0x10, kFifoCapReserve = 0x40;

    Config cfg;
    std::vector<uint8_t> vram;
    std::vector<uint32_t> fifo;
    std::function<void(const std::string&)> error = [](const std::string&) {};
    std::function<bool(uint32_t, uint32_t&)> ext_read;   // registers of an attached SVGA3D model
    std::function<bool(uint32_t, uint32_t)> ext_write;

    bool hide = false; // SVGA_REG_ENABLE_HIDE: a screen target shows instead
    uint32_t index = 0, id = kMagic, enable = 0, config_done = 0, width = 640, height = 480, bpp = 32, pitchlock = 0;
    uint32_t palette[768]{};
    bool busy = false;
    // Cursor: position registers, FIFO bypass count seen, and the shape as ARGB with alpha 0 or 255 or the alpha cursor
    int32_t cur_x = 0, cur_y = 0;
    uint32_t cur_on = 0, cur_count = 0, cur_w = 0, cur_h = 0, cur_hx = 0, cur_hy = 0, cur_defs = 0;
    bool cur_alpha = false;
    std::vector<uint32_t> cur_argb;
    // Commands seen
    std::vector<Rect> updates;
    uint32_t fills = 0, copies = 0, fences = 0, syncs = 0, words_read = 0, wraps = 0, dropped = 0;
    uint32_t surf_w = 640, surf_h = 480;
    void refresh() { surf_w = width, surf_h = height; }
    bool on_surface(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        if (!cfg.qemu_surface || (x + w <= surf_w && y + h <= surf_h)) return true;
        ++dropped; // Q:vmsvga_verify_rect, the command goes as an unknown one
        return false;
    }

    void init(const Config& c) {
        *this = Device{};
        cfg = c;
        vram.assign(c.vram, 0);
        fifo.assign(c.fifo / 4, 0);
        bpp = c.bpps[0];
    }
    void fail(const char* what, uint64_t v = 0) {
        char b[160];
        snprintf(b, sizeof(b), "%s: %s (0x%llx)", cfg.name, what, static_cast<unsigned long long>(v));
        error(b);
    }

    uint32_t depth() const { return bpp == 32 ? 24 : bpp == 16 ? cfg.depth16 : bpp; }
    uint32_t pitch() const {
        if (pitchlock) return pitchlock;
        const uint32_t p = width * bpp / 8;
        return (p + cfg.pitch_align - 1) / cfg.pitch_align * cfg.pitch_align;
    }
    void masks(uint32_t& r, uint32_t& g, uint32_t& b) const {
        r = g = b = 0;
        if (depth() >= 24) r = 0xff0000, g = 0xff00, b = 0xff;
        else if (depth() == 16) r = 0xf800, g = 0x7e0, b = 0x1f;
        else if (depth() == 15) r = 0x7c00, g = 0x3e0, b = 0x1f;
    }
    bool running() const { return enable && config_done; }

    // SVGA_REG_* (S:103-215)
    uint32_t reg_read(uint32_t r) {
        uint32_t m[3];
        masks(m[0], m[1], m[2]);
        switch (r) {
        case 0: return id;
        case 1: return enable;
        case 2: return width;
        case 3: return height;
        case 4: return cfg.max_w;
        case 5: return cfg.max_h;
        case 6: return depth();
        case 7: case 28: return bpp;
        case 8: return bpp == 8;
        case 9: case 10: case 11: return m[r - 9];
        case 12: return pitch();
        case 13: return 0xe0000000u;
        case 14: return 0;
        case 15: return cfg.vram;
        case 16: return pitch() * height;
        case 17: if (id < (kMagic | 1)) fail("capabilities read before SVGA_ID_1"); return cfg.caps;
        case 18: return 0xe8000000u;
        case 19: return cfg.fifo;
        case 20: return config_done;
        case 21: case 22: return busy;
        case 30: if (!(cfg.caps & kCapExtFifo)) fail("SVGA_REG_MEM_REGS without extended FIFO"); return cfg.mem_regs;
        case 32: return pitchlock;
        default:
            if (r >= 1024 && r < 1024 + 768) return palette[r - 1024];
            if (uint32_t v = 0; ext_read && ext_read(r, v)) return v;
            fail("read of register", r);
            return 0;
        }
    }
    void reg_write(uint32_t r, uint32_t v) {
        switch (r) {
        case 0:
            if ((v & ~0xffu) == kMagic && (v & 0xff) <= cfg.versions) id = v;
            return;
        case 1: enable = v & 1, hide = (v & 2) != 0; return; // S:41-43
        case 2: if (v > cfg.max_w) fail("width", v); else width = v; return;
        case 3: if (v > cfg.max_h) fail("height", v); else height = v; return;
        case 7: // C: writable with 8-bit emulation only (vmwgfx_kms.c:1218); QEMU drops the configuration otherwise
            if (!(cfg.caps & kCap8Bit)) return fail("bits per pixel written without SVGA_CAP_8BIT_EMULATION", v);
            for (uint32_t b : cfg.bpps)
                if (b == v) bpp = v;
            return;
        case 20:
            if (v) check_fifo_setup();
            config_done = v != 0;
            return;
        case 21: ++syncs; busy = true; run(); return;
        case 25: cur_x = static_cast<int32_t>(v); return;
        case 26: cur_y = static_cast<int32_t>(v); return;
        case 27: cur_on = v; return;
        case 32: if (!(cfg.caps & kCapPitchlock)) fail("pitch lock without the capability"); pitchlock = v; return;
        default:
            if (r >= 1024 && r < 1024 + 768) {
                if (v > 255) fail("palette value", v);
                palette[r - 1024] = v;
                return;
            }
            if (ext_write && ext_write(r, v)) return;
            fail("write of register", r);
        }
    }

    uint32_t fifo_min() const { return fifo[0]; }
    uint32_t fifo_max() const { return fifo[1]; }

    // C:122-138: MIN past the registers the device has, MAX the FIFO size, NEXT_CMD = STOP = MIN
    void check_fifo_setup() {
        const uint32_t min = fifo[0], max = fifo[1], regs = (cfg.caps & kCapExtFifo) ? cfg.mem_regs : 4;
        if ((min | max | fifo[2] | fifo[3]) & 3) fail("FIFO pointers unaligned");
        if (min < regs * 4 || max > cfg.fifo || max < min + 10 * 1024) fail("FIFO bounds", uint64_t{min} << 32 | max);
        if (fifo[2] != min || fifo[3] != min) fail("FIFO not empty at start");
        if (cfg.caps & kCapExtFifo) fifo[4] = cfg.fifo_caps; // SVGA_FIFO_CAPABILITIES
    }

    // Words between STOP and NEXT_CMD; the device reads nothing past NEXT_CMD
    uint32_t avail() const {
        const uint32_t next = fifo[2], stop = fifo[3];
        return (next >= stop ? next - stop : fifo_max() - fifo_min() - (stop - next)) / 4;
    }
    uint32_t peek(uint32_t i) const {
        uint32_t a = fifo[3] + 4 * i;
        if (a >= fifo_max()) a -= fifo_max() - fifo_min();
        return fifo[a / 4];
    }
    void consume(uint32_t n) {
        uint32_t s = fifo[3] + 4 * n;
        if (s >= fifo_max()) s -= fifo_max() - fifo_min(), ++wraps;
        fifo[3] = s;
        words_read += n;
    }

    bool inside(uint32_t x, uint32_t y, uint32_t w, uint32_t h) const {
        return x <= width && w <= width - x && y <= height && h <= height - y;
    }
    uint8_t* pixel(uint32_t x, uint32_t y) { return &vram[size_t{y} * pitch() + size_t{x} * bpp / 8]; }

    // Reads complete commands (S:635-866, Q:612-790); a command not yet complete waits for more words
    void run() {
        if (!running()) {
            busy = false;
            return;
        }
        if (fifo[3] < fifo_min() || fifo[3] >= fifo_max() || fifo[2] < fifo_min() || fifo[2] >= fifo_max())
            return fail("FIFO pointers out of range", uint64_t{fifo[2]} << 32 | fifo[3]);
        uint32_t done = 0;
        while (avail() && (!cfg.cmds_per_run || done < cfg.cmds_per_run)) {
            const uint32_t n = avail();
            std::vector<uint32_t> w(std::min(n, 8u));
            for (uint32_t i = 0; i < w.size(); ++i) w[i] = peek(i);
            const uint32_t len = length(w.data(), static_cast<uint32_t>(w.size()));
            if (len == ~0u) { fifo[3] = fifo[2]; return; }
            if (!len || n < len) break; // the rest is not published yet
            w.resize(len);
            for (uint32_t i = 0; i < len; ++i) w[i] = peek(i);
            exec(w.data());
            consume(len);
            ++done;
        }
        busy = avail() != 0;
    }

    // Words of the command at w, of which n are there: 0 while incomplete, ~0u for an unknown one
    uint32_t length(const uint32_t* w, uint32_t n) {
        switch (w[0]) {
        case 1: return 5;
        case 2: return 6;
        case 3: return 7;
        case 19: return n < 8 ? 0 : 8 + (w[4] + 31) / 32 * w[5] + (w[4] * w[7] + 31) / 32 * w[5];
        case 22: return n < 6 ? 0 : 6 + w[4] * w[5];
        case 30: return 2;
        default: fail("unknown command", w[0]); return ~0u;
        }
    }
    // A FIFO command inside a command buffer: its words, 0 if refused
    uint32_t command(const uint32_t* w, uint32_t n) {
        const uint32_t len = length(w, n);
        if (!len || len == ~0u || len > n) return 0;
        exec(w);
        return len;
    }

    void exec(const uint32_t* w) {
        auto peek = [w](uint32_t i) { return w[i]; };
        const uint32_t cmd = w[0];
        const uint32_t bytes = bpp / 8;
        switch (cmd) {
        case 1: { // SVGA_CMD_UPDATE
            const Rect r{peek(1), peek(2), peek(3), peek(4)};
            if (!inside(r.x, r.y, r.w, r.h)) fail("update outside the screen");
            updates.push_back(r);
            return;
        }
        case 2: { // SVGA_CMD_RECT_FILL: pixel, x, y, w, h
            if (!(cfg.caps & kCapRectFill)) return fail("rect fill without the capability");
            const uint32_t c = peek(1), x = peek(2), y = peek(3), w = peek(4), h = peek(5);
            if (!inside(x, y, w, h)) return fail("fill outside the screen");
            if (!on_surface(x, y, w, h)) return;
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i)
                    for (uint32_t b = 0; b < bytes; ++b) pixel(x + i, y + j)[b] = static_cast<uint8_t>(c >> (8 * b));
            ++fills;
            return;
        }
        case 3: { // SVGA_CMD_RECT_COPY: src x, src y, dst x, dst y, w, h; overlap as if through a copy
            if (!(cfg.caps & kCapRectCopy)) return fail("rect copy without the capability");
            const uint32_t sx = peek(1), sy = peek(2), dx = peek(3), dy = peek(4), w = peek(5), h = peek(6);
            if (!inside(sx, sy, w, h) || !inside(dx, dy, w, h)) return fail("copy outside the screen");
            if (!on_surface(sx, sy, w, h) || !on_surface(dx, dy, w, h)) return;
            std::vector<uint8_t> tmp(size_t{w} * h * bytes);
            for (uint32_t j = 0; j < h; ++j) memcpy(&tmp[size_t{j} * w * bytes], pixel(sx, sy + j), size_t{w} * bytes);
            for (uint32_t j = 0; j < h; ++j) memcpy(pixel(dx, dy + j), &tmp[size_t{j} * w * bytes], size_t{w} * bytes);
            ++copies;
            return;
        }
        case 19: { // SVGA_CMD_DEFINE_CURSOR: AND mask rows and XOR rows padded to 32 bits, bytes leftmost pixel first
            if (!(cfg.caps & kCapCursor)) return fail("cursor without the capability");
            const uint32_t w = peek(4), h = peek(5), ad = peek(6), xd = peek(7);
            if (ad != 1 || xd != bpp) return fail("cursor depths", uint64_t{ad} << 32 | xd);
            cur_hx = peek(2), cur_hy = peek(3), cur_w = w, cur_h = h, cur_alpha = false, ++cur_defs;
            cur_argb.assign(size_t{w} * h, 0);
            const uint32_t aw = (w + 31) / 32, xw = (w * xd + 31) / 32;
            auto byte_at = [&](uint32_t word0, uint32_t byte) { return static_cast<uint8_t>(peek(word0 + byte / 4) >> (8 * (byte % 4))); };
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const bool clear = byte_at(8 + y * aw, x / 8) >> (7 - x % 8) & 1;
                    uint32_t v = 0;
                    for (uint32_t b = 0; b < bytes; ++b) v |= uint32_t{byte_at(8 + aw * h + y * xw, x * bytes + b)} << (8 * b);
                    if (clear && v) fail("cursor XOR pixel under a set AND bit");
                    cur_argb[size_t{y} * w + x] = clear ? 0 : 0xff000000u | expand(v);
                }
            return;
        }
        case 22: { // SVGA_CMD_DEFINE_ALPHA_CURSOR
            if (!(cfg.caps & kCapAlphaCursor)) return fail("alpha cursor without the capability");
            const uint32_t w = peek(4), h = peek(5);
            cur_hx = peek(2), cur_hy = peek(3), cur_w = w, cur_h = h, cur_alpha = true, ++cur_defs;
            cur_argb.assign(size_t{w} * h, 0);
            for (uint32_t i = 0; i < w * h; ++i) cur_argb[i] = peek(6 + i);
            return;
        }
        case 30: // SVGA_CMD_FENCE
            if (!(cfg.fifo_caps & kFifoCapFence)) return fail("fence without the capability");
            fifo[6] = peek(1);
            ++fences;
            return;
        }
    }

    // A pixel of the screen as 0xRRGGBB, the palette at 8 bpp
    uint32_t expand(uint32_t v) const {
        auto rep = [](uint32_t c, uint32_t bits) { return (c << (8 - bits) | c >> (2 * bits - 8)) & 0xff; };
        if (bpp == 8) return palette[3 * v] << 16 | palette[3 * v + 1] << 8 | palette[3 * v + 2];
        if (depth() == 16) return rep(v >> 11, 5) << 16 | rep(v >> 5 & 63, 6) << 8 | rep(v & 31, 5);
        if (depth() == 15) return rep(v >> 10 & 31, 5) << 16 | rep(v >> 5 & 31, 5) << 8 | rep(v & 31, 5);
        return v & 0xffffff;
    }
    // SVGA_FIFO_CURSOR_* with SVGA_FIFO_CAP_CURSOR_BYPASS_3, latched when the count changes
    void poll_cursor() {
        if (!(cfg.fifo_caps & kFifoCapBypass3) || fifo[12] == cur_count) return;
        cur_count = fifo[12];
        cur_on = fifo[9], cur_x = static_cast<int32_t>(fifo[10]), cur_y = static_cast<int32_t>(fifo[11]);
    }
};

} // namespace svgaemu
