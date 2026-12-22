// Model of the IMPACT geometry engine for host tests: HQ and GE11 microcode download, MgrasCtxsw save and restore,
// the GL tokens of the screen-space path (window, banks, state, clears, triangles) rasterized into the board's frame
// buffers and its Z buffer. It rejects what IRIX, the Linux driver and Mesa never do, and what the model does not know.
// Grades of the rules: [T] traced from IRIX or seen on hardware (hw), [S] IRIX code read, [I] inferred, [M] model only.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

struct Ge {
    std::function<void(const std::string&)> error;
    void fail(const std::string& s) {
        if (error) error("GE: " + s);
    }
    static std::string hex(uint64_t v) {
        char b[24];
        snprintf(b, sizeof(b), "0x%llx", static_cast<unsigned long long>(v));
        return b;
    }
    static float f32(uint32_t u) {
        float f;
        memcpy(&f, &u, 4);
        return f;
    }

    // Board: frame buffers and RSS registers of the Impact model, the Z buffer (depth 23:0, stencil 31:24, rows top down)
    uint32_t W = 0, H = 0;
    std::vector<uint32_t>* fb = nullptr;
    uint32_t* rss = nullptr;
    std::vector<uint32_t> z;
    void reset(uint32_t w, uint32_t h, std::vector<uint32_t>* f, uint32_t* r) {
        W = w, H = h, fb = f, rss = r;
        z.assign(size_t{w} * h, 0);
    }

    // Microcode the test gives the board: the files of the set, for the download checks and the context slots
    std::vector<uint8_t> hq_img, ge_img, u_img;
    uint32_t num_ge = 2, ge_rev = 0;
    static uint32_t be32(const uint8_t* p) { return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3]; }
    uint32_t ctx_base() const { return u_img.size() >= 0x388 ? be32(&u_img[0x380]) : 0; }
    uint32_t ctx_size() const { return u_img.size() >= 0x388 ? be32(&u_img[0x384]) : 0; }

    // HQ microcode (5120 words) and the two GE11 download ports
    std::vector<uint32_t> hq = std::vector<uint32_t>(5120);
    uint32_t hq_written = 0;
    struct Chip {
        uint32_t addr = 0, words = 0, start = 0, x = 0;
        bool bad = false, d0 = false, running = false;
    } chip[2];
    uint32_t cfg0 = 0;
    bool started = false; // GFX_START's 0xff04 / 0x8c04
    uint32_t start_ge = 0, start_rss = ~0u;

    void link_reset() {
        for (Chip& c : chip) c = Chip{};
        hq.assign(5120, 0), hq_written = 0, started = false, cur = ~0u, saved.clear(), intr = 0, ctx_left = 0;
        st = State{}, mid = Mid{}, idle_slot = ~0u, texmode_due = manager_seen = false;
    }
    bool running() const {
        for (uint32_t g = 0; g < num_ge; ++g)
            if (!chip[g].running) return false;
        return num_ge != 0;
    }

    // GE11 ports: 0x58040 + 8g data, 0x58044 + 8g address (MgrasDownloadGE11Ucode, 3D §3.3.2 [T])
    void ge_port(uint32_t g, bool addr, uint32_t v) {
        Chip& c = chip[g];
        if (g >= num_ge) return fail("download port of GE " + std::to_string(g) + " that the board lacks");
        if ((cfg0 >> 4 & 3) != 2 + g || !(cfg0 & 8)) return fail("GE" + std::to_string(g) + " port without the HQ config selecting it [T]");
        if (addr) {
            if (v == 0x200000 && c.words && c.d0) c.start = 1; // the start words
            else if (v == 0x200000) c.words = 0, c.bad = false, c.d0 = false, c.start = 0;
            else if (c.start && (v == 0x40010 || v == 0x40018 || v == 0x40000)) c.start = v;
            else if (v != 0x40038) return fail("GE address " + hex(v) + " IRIX never writes");
            c.addr = v;
            return;
        }
        if (c.addr == 0x200000 && !c.start) {
            if (size_t{c.words} * 4 + 4 > ge_img.size() || be32(&ge_img[size_t{c.words} * 4]) != v) c.bad = true;
            ++c.words;
        } else if (c.addr == 0x200000) {
            if (c.start > 3 || be32(&ge_img[size_t{c.start - 1} * 4]) != v) return fail("GE start words other than instruction 0 [T]");
            ++c.start;
        } else if (c.addr == 0x40038) {
            if (v != 0xd0) return fail("0x40038 = " + hex(v) + " (mgras_noverify: 0xd0 [T])");
            c.d0 = true;
        } else if (c.addr == 0x40010) {
            if (v != 0x100) fail("0x40010 = " + hex(v));
        } else if (c.addr == 0x40018) {
            c.x = v;
        } else if (c.addr == 0x40000 && v == 1) {
            if (c.words * 4 != ge_img.size() || c.bad) return fail("GE" + std::to_string(g) + " started with an image other than ge11*.bin");
            if (!c.d0) return fail("GE start without 0x40038 = 0xd0 [T]");
            if (c.x != (ge_rev >= 3 ? 0x493u : 0x9b61u)) return fail("GE start operand " + hex(c.x) + " [S]");
            if (hq_written < 5120 || memcmp(hq.data(), hq_words().data(), 5120 * 4)) return fail("GE started before the HQ microcode");
            c.running = true;
        }
    }
    std::vector<uint32_t> hq_words() const {
        std::vector<uint32_t> w(5120);
        for (size_t i = 0; i < w.size() && i * 4 + 4 <= hq_img.size(); ++i) w[i] = be32(&hq_img[i * 4]);
        return w;
    }
    void hq_write(uint32_t i, uint32_t v) {
        hq[i] = v;
        hq_written += hq_written < 5120;
    }

    // MgrasCtxsw: the save request (0x130500 = 0x4fc) raises HQ status bit 19, the 63 words of the incoming context
    // bit 28 [T hw]
    uint32_t intr = 0, ctx_left = 0, ctx_w[63] = {};
    bool vectors = false; // HQ interrupt vectors routed to HEART
    void save_request(uint32_t v) {
        if (v != 0x4fc) return fail("context save request " + hex(v));
        if (!vectors) return fail("context save with the HQ interrupts on vector 0 locks the XIO fabric [T hw]");
        if (!running()) return fail("context save without running GEs");
        if (cur != ~0u) saved[cur] = st;
        intr |= 1u << 19, ctx_left = 63;
    }

    // GL state of a context
    struct State {
        bool texspace = false, window = false, unflushed = false, viewport = false, proj = false, mv = false;
        uint32_t win[15] = {}, back = 0, banks = 0, draw = 0, mm = 0x1700;
        bool banks_set = false;
        int32_t vp[4] = {};
        float dr[2] = {0, 1};
        bool depth = false, dmask = true, sten = false, alpha = false, blend = false, logic = false, sc = false, stip = false;
        bool fog = false, light = true, cull = false, poly_fill = true;
        uint32_t dfunc = 1, sfunc = 7, sref = 0, smask = 0xff, sops[3] = {}, swmask = 0xff;
        uint32_t afunc = 7, aref = 0, bsrc = 1, bdst = 0, beq = 0x8006, lop = 3, cmask = 15;
        float bcolor[4] = {};
        uint32_t sbox[4] = {}, pat[32] = {};
        float ccolor[4] = {};
        uint32_t cdepth = 0xffffff, cstencil = 0;
        uint32_t color = 0xffffffff; // Color4ub r 31:24 .. a 7:0
    } st;
    std::map<uint32_t, State> saved; // by ERAM slot address
    uint32_t cur = ~0u, idle_slot = ~0u;
    bool texmode_due = false, manager_seen = false;
    uint32_t screenres = 0;
    uint64_t tris = 0, clears = 0, pixels = 0, switches = 0;

    void ctx_word(uint32_t w) {
        ctx_w[63 - ctx_left] = w;
        if (--ctx_left) return;
        const uint32_t base = ctx_base(), size = ctx_size(), slot = size ? (ctx_w[0] - base) / size : ~0u;
        if (!size || ctx_w[0] < base || (ctx_w[0] - base) % size || base + (slot + 1) * size > 0xc000)
            return fail("context slot address " + hex(ctx_w[0]) + " not of the .u [S]");
        const bool first = !saved.count(ctx_w[0]);
        if (idle_slot == ~0u) {
            if (slot || ctx_w[1]) return fail("MgrasStart's switch is to slot 0 with flag 0 [T]");
            idle_slot = ctx_w[0];
        } else if (first && ctx_w[0] != idle_slot && (ctx_w[1] & 0xc0000000u) != 0xc0000000u) {
            return fail("first switch-in of a context without flag 0xc0000000 [S]");
        }
        st = first ? State{} : saved[ctx_w[0]];
        cur = ctx_w[0];
        // the record words 2..15 hold window state for the RSS (MgrasValidateClip), 16/17 the banks [S, I]
        static const uint16_t kWin[14] = {0x115, 0x14f, 0x17b, 0x14d, 0x14e, 0x14b, 0x14c, 0x149, 0x14a, 0x147, 0x148, 0x16d, 0x115, 0x16d};
        if (ctx_w[1] & 0x20000000u)
            for (uint32_t i = 0; i < 14; ++i) rss[kWin[i]] = ctx_w[2 + i];
        if (ctx_w[1] & 0x04000000u) st.back = ctx_w[16];
        if (first && ctx_w[0] != idle_slot && !manager_seen) texmode_due = manager_seen = true; // MgrasPcxSwap +0x1060 [S]
        intr |= 1u << 28, ++switches;
    }
    bool idle() const { return cur == idle_slot; }

    // Token parser: header, payload, raw blocks after 0x7c08 and 0xfd04
    struct Mid {
        uint32_t hdr = 0, need = 0, raw_for = 0;
        std::vector<uint32_t> pay;
        bool raw = false;
        uint32_t list_n = 0, list_m = 0, var_addr = 0;
        bool var_raw = false, var_fb = false;
    } mid;
    bool busy() const { return ctx_left || mid.need; }
    bool raw_ok() const { return mid.raw_for != 0; }

    void word(uint32_t w) {
        if (ctx_left) return ctx_word(w);
        if (mid.need) {
            mid.pay.push_back(w);
            if (--mid.need) return;
            return mid.raw ? raw_done() : token();
        }
        mid.hdr = w, mid.pay.clear(), mid.raw = false;
        if (w & 0x80000000u) {
            if (!mid.raw_for) return fail("raw block without a token that takes one");
            const uint32_t n = (w & 0x3fffff) / 4;
            mid.raw = true, mid.need = n + (n & 1);
            if (!mid.need) raw_done();
            return;
        }
        mid.need = (w & 0xff) / 4;
        if (!mid.need) token();
    }

    void raw_done() {
        const uint32_t from = mid.raw_for, n = (mid.hdr & 0x3fffff) / 4;
        mid.raw_for = 0;
        if (from == 0x7c08) {
            if (n != mid.list_m || mid.list_m != 3 * mid.list_n + (3 * mid.list_n & 1)) return fail("register list size [T]");
            // (register, value, tag) triples: the RSS registers of the list [I]
            for (uint32_t i = 0; i < mid.list_n; ++i) {
                const uint32_t reg = mid.pay[3 * i], v = mid.pay[3 * i + 1];
                if ((reg & 0x1ff) == 0x111) texmode_due = false;
                if (reg < 0x200) rss[reg] = v;
            }
        } else if (from == 0xfd04) {
            if (n != 2) return fail("variable write raw block of " + std::to_string(n) + " words [T]");
            mid.var_addr = mid.pay[0], mid.var_raw = true;
        }
    }

    void token() {
        const uint32_t h = mid.hdr;
        const std::vector<uint32_t>& p = mid.pay;
        const uint32_t op = h >> 8 & 0xff;
        if (!running()) return fail("GE token " + hex(h) + " without running GEs");
        // in the idle context only MgrasStart's tokens: the next words stay in the FIFO [T hw]
        if (cur == ~0u || idle()) {
            if (h == 0xff04 || h == 0x8c04) {
                if (h == 0xff04 && p[0] != num_ge) fail("0xff04 {" + std::to_string(p[0]) + "}: the number of GEs [T]");
                started = true;
                return;
            }
            if (h == 0xf200 || h == 0xf400) return;
            return fail("GE token " + hex(h) + " in the idle context [T hw]");
        }
        if (h == 0xf200 || h == 0xf400) return;
        if (h == 0x14800204) return void(st.color = p[0]);
        if (h == 0x2000000c) return vertex(f32(p[0]), f32(p[1]), f32(p[2]));
        if (h >> 24) return fail("vertex attribute " + hex(h) + " not modelled");
        if (st.unflushed && op != 0x98 && op != 0x7c && op != 0xe4) return fail("GE command after the window or banks without the glFlush write [T]");
        switch (h) {
        case 0x7c08: mid.list_n = p[0], mid.list_m = p[1], mid.raw_for = 0x7c08; return;
        case 0xfd04: if (p[0] != 2) fail("0xfd04 {" + std::to_string(p[0]) + "}"); mid.raw_for = 0xfd04; return;
        case 0xfb08:
            if (!mid.var_raw || p[1] != 1) return fail("0xfb08 outside a variable write [T]");
            mid.var_fb = true;
            if (p[0] == be32(&u_img[0x49c])) screenres = mid.var_addr;
            return;
        case 0xfa00:
            if (!mid.var_fb) return fail("0xfa00 outside a variable write");
            mid.var_raw = mid.var_fb = false;
            return;
        case 0xe43c: memcpy(st.win, p.data(), sizeof(st.win)), st.window = true, st.unflushed = true, window_rss(); return;
        case 0x9808: st.banks = p[0], st.banks_set = true, st.unflushed = true; if (p[0] != p[1] || p[0] > 1) fail("banks " + hex(p[0]) + " " + hex(p[1])); return;
        case 0xeb04: if (p[0]) fail("texture base slot " + hex(p[0])); st.texspace = true; return;
        case 0xed08: return;
        case 0x490c: st.draw = p[0]; if (!(p[0] == 4 && p[1] == 1 && !p[2]) && !(p[0] == 1 && p[1] == 4 && !p[2])) fail("draw buffer words not modelled"); return;
        case 0x440c: return;
        case 0x2a04: if (p[0] != 0x1700 && p[0] != 0x1701) fail("matrix mode " + hex(p[0])); st.mm = p[0]; return;
        case 0x2c00: (st.mm == 0x1700 ? st.mv : st.proj) = true; return;
        case 0x3310: for (int i = 0; i < 4; ++i) st.vp[i] = static_cast<int32_t>(p[i]); st.viewport = true; return;
        case 0x4808: st.dr[0] = f32(p[0]), st.dr[1] = f32(p[1]); return;
        case 0x3910: memcpy(st.sbox, p.data(), 16); return;
        case 0x6e04: st.sc = p[0]; return;
        case 0x6604: st.depth = p[0]; return;
        case 0x4304: st.dfunc = p[0] & 7; return;
        case 0x3c04: st.dmask = p[0]; return;
        case 0x6f04: st.sten = p[0]; return;
        case 0x410c: st.sfunc = p[0] & 7, st.sref = p[1] & 0xff, st.smask = p[2] & 0xff; return;
        case 0x420c: for (int i = 0; i < 3; ++i) st.sops[i] = p[i] > 5 ? (fail("stencil op code " + hex(p[i])), 0) : p[i]; return;
        case 0x3a04: st.swmask = p[0] & 0xff; return;
        case 0x6404: st.alpha = p[0]; return;
        case 0x3e08: st.afunc = p[0] & 7, st.aref = p[1] & 0xfff; return;
        case 0x6504: st.blend = p[0]; return;
        case 0x3f08: st.bsrc = p[0], st.bdst = p[1]; return;
        case 0x6004: st.beq = p[0]; if (p[0] != 0x8006 && p[0] != 0x8007 && p[0] != 0x8008) fail("blend equation " + hex(p[0]) + " not traced"); return;
        case 0xd910: for (int i = 0; i < 4; ++i) st.bcolor[i] = f32(p[i]); return;
        case 0x6b04: st.logic = p[0]; return;
        case 0x4004: st.lop = p[0] & 15; return;
        case 0x6704: if (p[0]) fail("dither not modelled"); return;
        case 0x3b04: st.cmask = p[0] & 15; return;
        case 0x6d04: st.stip = p[0]; return;
        case 0x4e80: memcpy(st.pat, p.data(), 128); return;
        case 0x0e00: st.light = false; return;
        case 0x6804: st.fog = p[0]; if (p[0]) fail("fog not modelled"); return;
        case 0x4704: if (p[0] != 0x1d01) fail("flat shading not modelled"); return;
        case 0x7300: st.cull = false; return;
        case 0x7200: fail("culling not modelled"); return;
        case 0xe804: if (p[0]) fail("polygon offset not modelled"); return;
        case 0xa808: st.poly_fill = p[0] == 0x408 && p[1] == 0x1b02; if (!st.poly_fill) fail("polygon mode not modelled"); return;
        case 0xba10: for (int i = 0; i < 4; ++i) st.ccolor[i] = f32(p[i]); return;
        case 0xbc04: st.cdepth = p[0] & 0xffffff; return;
        case 0xbe04: st.cstencil = p[0] & 0xff; return;
        case 0x1500: case 0x4a00: case 0x4c00: return clear(h);
        case 0x1a00: return begin();
        case 0x2400: return end();
        }
        fail("GE token " + hex(h) + " not modelled");
    }
    void flush_write() { st.unflushed = false; }

    // MgrasValidateClip's window words go to the RSS window registers [I]
    void window_rss() {
        static const uint16_t kWin[12] = {0x115, 0x14f, 0x17b, 0x14d, 0x14e, 0x14b, 0x14c, 0x149, 0x14a, 0x147, 0x148, 0x16d};
        for (uint32_t i = 0; i < 12; ++i) rss[kWin[i]] = st.win[i];
    }

    bool drawable(const char* what) {
        if (!st.texspace) return fail(std::string(what) + " in a context without texture space (MgrasAddTexSpace) [I]"), false;
        if (!st.window || !st.banks_set) return fail(std::string(what) + " without a window and banks [T]"), false;
        if (!st.draw) return fail(std::string(what) + " without a draw buffer"), false;
        if (st.win[1] != 0x11 || st.win[0] || st.win[11] != st.win[14]) return fail("window words not modelled"), false;
        return true;
    }
    int bank() const { return static_cast<int>(st.draw == 4 ? st.banks : st.banks ^ 1); }
    // window rectangle 0 and the scissor, GL window coordinates (y up)
    bool inside(int32_t x, int32_t gy) const {
        const int32_t x0 = static_cast<int32_t>(st.win[9] >> 16), x1 = static_cast<int32_t>(st.win[9] & 0xffff);
        const int32_t y0 = static_cast<int32_t>(st.win[10] >> 16), y1 = static_cast<int32_t>(st.win[10] & 0xffff);
        if (x < x0 || x > x1 || gy < y0 || gy > y1) return false;
        if (st.sc) {
            const int64_t sx = st.sbox[0], sw = int64_t{st.sbox[1]} + 1, sy = st.sbox[2], sh = int64_t{st.sbox[3]} + 1;
            if (x < sx || x >= sx + sw || gy < sy || gy >= sy + sh) return false;
        }
        return x >= 0 && gy >= 0 && x < static_cast<int32_t>(W) && gy < static_cast<int32_t>(H);
    }

    void clear(uint32_t h) {
        if (!drawable("clear")) return;
        ++clears;
        const int b = bank();
        auto q = [](float f) { return static_cast<uint32_t>(std::lround(std::fmin(std::fmax(f, 0.0f), 1.0f) * 255.0f)); };
        const uint32_t c = q(st.ccolor[0]) | q(st.ccolor[1]) << 8 | q(st.ccolor[2]) << 16;
        const uint32_t m = (st.cmask & 1 ? 0xffu : 0) | (st.cmask & 2 ? 0xff00u : 0) | (st.cmask & 4 ? 0xff0000u : 0);
        for (uint32_t row = 0; row < H; ++row)
            for (uint32_t x = 0; x < W; ++x) {
                if (!inside(static_cast<int32_t>(x), static_cast<int32_t>(H - 1 - row))) continue;
                const size_t i = size_t{row} * W + x;
                if (h == 0x1500) fb[b][i] = (fb[b][i] & ~m) | (c & m);
                if (h == 0x4a00 && st.dmask) z[i] = (z[i] & 0xff000000u) | st.cdepth;
                if (h == 0x4c00) z[i] = (z[i] & ~(st.swmask << 24)) | ((st.cstencil & st.swmask) << 24);
            }
    }

    // Triangles: Begin GL_TRIANGLES, Color4ub and Vertex3f, End; whole triangles only (the GE hangs on fragments [T])
    struct V {
        float x, y, z;
        uint32_t c;
    };
    bool in_begin = false;
    std::vector<V> verts;
    void begin() {
        if (in_begin) return fail("Begin inside Begin");
        if (!drawable("triangles")) return;
        if (!st.viewport || !st.proj || !st.mv) return fail("triangles before the viewport and matrices of this context [M]");
        if (st.light) return fail("lighting not modelled");
        in_begin = true, verts.clear();
    }
    void vertex(float x, float y, float zz) {
        if (!in_begin) return fail("vertex outside Begin / End");
        // identity matrices: normalised device coordinates to the window
        const float wx = static_cast<float>(st.vp[0]) + (x + 1) * 0.5f * static_cast<float>(st.vp[2]);
        const float wy = static_cast<float>(st.vp[1]) + (y + 1) * 0.5f * static_cast<float>(st.vp[3]);
        const float wz = st.dr[0] + (zz + 1) * 0.5f * (st.dr[1] - st.dr[0]);
        verts.push_back({wx, static_cast<float>(H) - wy, wz, st.color});
    }
    void end() {
        if (!in_begin) return fail("End without Begin");
        in_begin = false;
        if (verts.size() % 3) return fail("triangles with " + std::to_string(verts.size()) + " vertices: the GE hangs on fragments [T]");
        for (size_t i = 0; i + 3 <= verts.size(); i += 3) tri(verts[i], verts[i + 1], verts[i + 2]);
    }

    static bool cmp(uint32_t f, uint32_t a, uint32_t b) {
        switch (f) {
        case 0: return false;
        case 1: return a < b;
        case 2: return a == b;
        case 3: return a <= b;
        case 4: return a > b;
        case 5: return a != b;
        case 6: return a >= b;
        default: return true;
        }
    }
    static uint32_t sop(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op) {
        case 1: return 0;
        case 2: return ref;
        case 3: return s < 255 ? s + 1 : 255;
        case 4: return s ? s - 1 : 0;
        case 5: return ~s & 0xff;
        default: return s;
        }
    }
    // a blend factor of one channel k (0..2 colour, 3 alpha); the frame buffer has no alpha: destination alpha 1 [M]
    double factor(uint32_t f, const double* s, const double* d, int k) const {
        switch (f) {
        case 0: return 0;
        case 1: return 1;
        case 0x300: return s[k];
        case 0x301: return 1 - s[k];
        case 0x302: return s[3];
        case 0x303: return 1 - s[3];
        case 0x306: return d[k];
        case 0x307: return 1 - d[k];
        case 0x8001: return st.bcolor[k];
        case 0x8002: return 1 - st.bcolor[k];
        case 0x8003: return st.bcolor[3];
        case 0x8004: return 1 - st.bcolor[3];
        }
        const_cast<Ge*>(this)->fail("blend factor " + hex(f) + " not modelled");
        return 0;
    }
    static uint32_t logic(uint32_t op, uint32_t s, uint32_t d) {
        switch (op) {
        case 0: return 0;
        case 1: return s & d;
        case 2: return s & ~d;
        case 3: return s;
        case 4: return ~s & d;
        case 5: return d;
        case 6: return s ^ d;
        case 7: return s | d;
        case 8: return ~(s | d);
        case 9: return ~(s ^ d);
        case 10: return ~d;
        case 11: return s | ~d;
        case 12: return ~s;
        case 13: return ~s | d;
        case 14: return ~(s & d);
        default: return ~0u;
        }
    }

    // GL rasterization at pixel centres with a top-left rule, colours and depth linear on the screen [M]
    void tri(const V& a, const V& b, const V& c) {
        ++tris;
        const double area = (double(b.x) - a.x) * (double(c.y) - a.y) - (double(b.y) - a.y) * (double(c.x) - a.x);
        if (area == 0) return;
        const V* v[3] = {&a, &b, &c};
        if (area < 0) std::swap(v[1], v[2]);
        const double ar = std::fabs(area);
        double minx = 1e30, maxx = -1e30, miny = 1e30, maxy = -1e30;
        for (const V* p : v) minx = std::fmin(minx, p->x), maxx = std::fmax(maxx, p->x), miny = std::fmin(miny, p->y), maxy = std::fmax(maxy, p->y);
        const int32_t x0 = std::max<int32_t>(0, static_cast<int32_t>(std::floor(minx))), x1 = std::min<int32_t>(static_cast<int32_t>(W) - 1, static_cast<int32_t>(std::ceil(maxx)));
        const int32_t y0 = std::max<int32_t>(0, static_cast<int32_t>(std::floor(miny))), y1 = std::min<int32_t>(static_cast<int32_t>(H) - 1, static_cast<int32_t>(std::ceil(maxy)));
        const int bk = bank();
        for (int32_t py = y0; py <= y1; ++py)
            for (int32_t px = x0; px <= x1; ++px) {
                const double sx = px + 0.5, sy = py + 0.5;
                double w[3];
                bool in = true;
                for (int e = 0; e < 3 && in; ++e) {
                    const V& p = *v[(e + 1) % 3];
                    const V& q = *v[(e + 2) % 3];
                    const double ex = double(q.x) - p.x, ey = double(q.y) - p.y;
                    w[e] = ex * (sy - p.y) - ey * (sx - p.x);
                    // y down, clockwise on the screen: a top edge goes right, a left edge goes up
                    in = w[e] > 0 || (w[e] == 0 && ((ey == 0 && ex > 0) || ey < 0));
                }
                if (in) frag(px, py, w[0] / ar, w[1] / ar, w[2] / ar, v, bk);
            }
    }

    void frag(int32_t px, int32_t py, double l0, double l1, double l2, const V* const* v, int bk) {
        const int32_t gy = static_cast<int32_t>(H) - 1 - py;
        if (!inside(px, gy)) return;
        if (st.stip && !(st.pat[gy & 31] >> (31 - (px & 31)) & 1)) return;
        double s[4];
        for (int k = 0; k < 4; ++k) {
            const int sh = 24 - 8 * k;
            s[k] = std::round(l0 * (v[0]->c >> sh & 255) + l1 * (v[1]->c >> sh & 255) + l2 * (v[2]->c >> sh & 255)) / 255.0;
        }
        const size_t i = size_t(py) * W + size_t(px);
        if (st.alpha) {
            const uint32_t a12 = static_cast<uint32_t>((std::lround(s[3] * 255) * 4095 + 127) / 255);
            if (!cmp(st.afunc, a12, st.aref)) return;
        }
        const double zf = l0 * v[0]->z + l1 * v[1]->z + l2 * v[2]->z;
        const uint32_t zi = static_cast<uint32_t>(std::lround(std::fmin(std::fmax(zf, 0.0), 1.0) * 16777215.0));
        uint32_t sten = z[i] >> 24;
        if (st.sten && !cmp(st.sfunc, st.sref & st.smask, sten & st.smask)) {
            sten = sop(st.sops[0], sten, st.sref);
            z[i] = (z[i] & ~(st.swmask << 24)) | ((sten & st.swmask) << 24);
            return;
        }
        if (st.depth && !cmp(st.dfunc, zi, z[i] & 0xffffff)) {
            if (st.sten) sten = sop(st.sops[1], sten, st.sref), z[i] = (z[i] & ~(st.swmask << 24)) | ((sten & st.swmask) << 24);
            return;
        }
        if (st.sten) sten = sop(st.sops[2], sten, st.sref), z[i] = (z[i] & ~(st.swmask << 24)) | ((sten & st.swmask) << 24);
        if (st.depth && st.dmask) z[i] = (z[i] & 0xff000000u) | zi;
        uint32_t& p = fb[bk][i];
        const double d[4] = {(p & 255) / 255.0, (p >> 8 & 255) / 255.0, (p >> 16 & 255) / 255.0, 1.0};
        auto q = [](double r) { return static_cast<uint32_t>(std::lround(std::fmin(std::fmax(r, 0.0), 1.0) * 255)); };
        uint32_t out = 0;
        for (int k = 0; k < 3; ++k) {
            double r = s[k];
            if (st.blend && !st.logic) {
                if (st.beq == 0x8007) r = std::fmin(s[k], d[k]);
                else if (st.beq == 0x8008) r = std::fmax(s[k], d[k]);
                else r = s[k] * factor(st.bsrc, s, d, k) + d[k] * factor(st.bdst, s, d, k);
            }
            out |= q(r) << (8 * k);
        }
        if (st.logic) out = logic(st.lop, out, p) & 0xffffff;
        const uint32_t m = (st.cmask & 1 ? 0xffu : 0) | (st.cmask & 2 ? 0xff00u : 0) | (st.cmask & 4 ? 0xff0000u : 0);
        p = (p & ~m) | (out & m);
        ++pixels;
    }
};

} // namespace emu
