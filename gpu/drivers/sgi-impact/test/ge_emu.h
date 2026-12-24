// Model of the IMPACT geometry engine for host tests: HQ and GE11 microcode download, MgrasCtxsw save and restore,
// the GL tokens of the screen-space path (window, banks, state, clears, triangles) rasterized into the board's frame
// buffers and its Z buffer, texture loads through the pixel path into TRAM and the sampling of one texture. It rejects
// what IRIX, the Linux driver and Mesa never do, and what the model does not know.
// Grades of the rules: [T] traced from IRIX or seen on hardware (hw), [S] IRIX code read, [I] inferred, [M] model only.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <algorithm>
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
    uint32_t sym(uint32_t i) const { return u_img.size() >= 0x2c + 4 * (i + 1) ? be32(&u_img[0x2c + 4 * i]) : 0; } // SYMBOL_LOCATION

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
        tram.clear(), load = Load{}, fence = fence_read = rss_saved = false;
        for (int g = 0; g < 2; ++g) eram[g].clear(), cram[g].clear();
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
        float tc[4] = {0, 0, 0, 1};  // TexCoord s, t, r, q
        bool tex = false;            // 0x0b00 / 0x0c00
        // 0xec10 slot words of the levels from 0x190's on: level slots (0x191) and last units (0x193)
        uint32_t slot[16] = {}, w4[16] = {}, slot_set = 0, w4_set = 0, slot_next = 0, w4_next = 0;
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
                const uint32_t reg = mid.pay[3 * i], v = mid.pay[3 * i + 1], tag = mid.pay[3 * i + 2];
                if ((reg & 0x1ff) == 0x111) texmode_due = false;
                if (const int t = tex_tag(reg); t >= 0 && tag != sym(static_cast<uint32_t>(t)))
                    return fail("register " + hex(reg) + " with tag " + hex(tag) + ", not the .u's (mgrTM_* [T])");
                if (reg < 0x200) rss[reg] = v;
                if (reg == 0x190) st.slot_next = st.w4_next = v; // the GE's level counter of 0xec10 [I]
                if (reg == 0x1a1 || reg == 0x1a2) load.regs |= reg == 0x1a1 ? 1 : 2;
            }
        } else if (from == 0x7f08) {
            if (n != 2 * mid.list_n || mid.list_m != n) return fail("0x7f08 list size [T]");
            for (uint32_t i = 0; i < mid.list_n; ++i) {
                const uint32_t reg = mid.pay[2 * i];
                if (reg != 0x159 && reg != 0x156) return fail("0x7f08 of register " + hex(reg) + " (libGLcore: 0x159, 0x156 [T])");
                rss[reg] = mid.pay[2 * i + 1];
            }
        } else if (from == 0xcd00 || from == 0x8000) {
            if (4 * n < 0x100) return fail("GE memory write of " + std::to_string(4 * n) + " bytes in a raw block (from 256 bytes on [T])");
            gemem(from == 0x8000, mid.pay.data(), n);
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
        // the CPU fence of a texture load holds while only load words follow (kboard.c [T])
        if (fence && !load_op(h)) fence = fence_read = false;
        if (h == 0x14800204) return void(st.color = p[0]);
        if (h == 0x2000000c) return vertex(f32(p[0]), f32(p[1]), f32(p[2]), 1.0f);
        if (h == 0x40000808) return void((st.tc[0] = f32(p[0]), st.tc[1] = f32(p[1]), st.tc[2] = 0, st.tc[3] = 1));
        if (h >> 24) return fail("vertex attribute " + hex(h) + " not modelled");
        if (load.on && op != 0x7f && op != 0x80 && op != 0xcd && op != 0x8d && op != 0x9c)
            return fail("GE token " + hex(h) + " inside a texture load (mgrTM_DoTexLoad [T])");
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
        case 0x0010: return vertex(f32(p[0]), f32(p[1]), f32(p[2]), f32(p[3]));
        case 0x0810: for (int i = 0; i < 4; ++i) st.tc[i] = f32(p[i]); return;
        case 0x0b00: st.tex = true; return;
        case 0x0c00: st.tex = false, st.slot_set = st.w4_set = 0; return; // slots go again after texturing off [M]
        case 0x5f04: if (p[0]) fail("0x5f04 {" + hex(p[0]) + "} [T: 0]"); return;
        case 0xe910: if (p[0] != 1 || p[1] || p[2] || p[3]) fail("0xe910 words of __glMgrSaveTexmode [T]"); return;
        case 0xec10: return slot_word(p.data());
        case 0xa20c: return ge_fence(p.data());
        case 0xd214:
            if (p[0] != 0xffffffff || p[1] != 0x01400000 || p[2] || p[3] || p[4] != 3) return fail("0xd214 words of a texture load [T]");
            rss_saved = true;
            return;
        case 0xd300:
            if (!rss_saved || load.on) return fail("0xd300 without its 0xd214 or inside the load [T]");
            rss_saved = false;
            return;
        case 0x9b00: return load_begin();
        case 0x9c00: return load_end();
        case 0x8d20: return pixel_xfer(p.data());
        case 0x7f08: mid.list_n = p[0], mid.list_m = p[1], mid.raw_for = 0x7f08; return;
        case 0xcd00: mid.raw_for = 0xcd00; return;
        case 0x8000: mid.raw_for = 0x8000; return;
        }
        if (op == 0xcd || op == 0x80) return gemem(op == 0x80, p.data(), static_cast<uint32_t>(p.size()));
        fail("GE token " + hex(h) + " not modelled");
    }
    void flush_write() { st.unflushed = false; }

    // --- Textures ---
    // TRAM of the RSS: 16 KiB units with 2 MiB and more (C = 2, 64x64 RGBA8 texels), at most 256 (3D §4.6.1 [T]); levels
    // as loads left them, by slot word and level. Their texels as unit storage is not known: a level holds the units
    // [unit, unit + max(w5, 1)) and a load over them drops it; levels below one unit share theirs [M].
    uint32_t* flags = nullptr; // the HQ flags: bit 17 the GE's answer to 0xa20c
    uint32_t tram_units = 0;
    struct Level {
        uint32_t slot = 0, level = 0, w4 = 0, w5 = 0, w = 0, h = 0;
        std::vector<uint32_t> texels; // 0xAABBGGRR
    };
    std::vector<Level> tram;
    std::map<uint32_t, uint32_t> eram[2], cram[2]; // GE memory words written, of GE 0 and GE 1
    bool fence = false, fence_read = false, rss_saved = false;
    struct Load {
        bool on = false, armed = false, stages = false;
        uint32_t regs = 0; // 0x1a1 (1) and 0x1a2 (2) since the last load
        Level lv;
        std::vector<uint8_t> have;
        uint32_t x0 = 0, tw = 0, rows = 0, strip_w = 0;
    } load;
    uint64_t tex_loads = 0, tex_strips = 0, tex_pixels = 0, tex_frags = 0;

    // Tags of the texture registers in 0x7c08 lists: their SYMBOL_LOCATION words (Mesa impact_hqsym.h [T])
    static int tex_tag(uint32_t reg) {
        switch (reg) {
        case 0x111: return 53;
        case 0x142: return 7;
        case 0x143: return 8;
        case 0x180: return 54;
        case 0x181: return 55;
        case 0x183: return 57;
        case 0x184: return 58;
        case 0x185: return 59;
        case 0x18b: return 65;
        case 0x18c: return 66;
        case 0x190: return 67;
        case 0x1a0: return 72;
        case 0x1a1: return 73;
        case 0x1a2: return 74;
        default: return -1;
        }
    }
    // GE words of a texture load after its fence (kboard.c: 0x0c 0x5f 0x7c 0x7f 0x80 0x81 0x8d 0x9b 0x9c 0xa2 0xcd 0xd2 0xd3)
    static bool load_op(uint32_t h) {
        switch (h >> 8 & 0xff) {
        case 0x0c: case 0x5f: case 0x7c: case 0x7f: case 0x80: case 0x81: case 0x8d: case 0x9b: case 0x9c: case 0xa2: case 0xcd: case 0xd2: case 0xd3:
            return !(h >> 24);
        default: return false;
        }
    }

    // ERAM 0xcd / CRAM 0x80: {na / div, na % div, 4 na, address, 0, empty lists, na, A, nb, B}, B the second GE's
    // (__glMgrInitPixelStateERAM/CRAM [S], 2 GE [T])
    void gemem(bool cr, const uint32_t* p, uint32_t n) {
        const uint32_t div = cr ? 5 : 4;
        if (n < 8 || p[6] + 8 > n) return fail("GE memory packet of " + std::to_string(n) + " words");
        const uint32_t na = p[6], nb = p[7 + na];
        if (na + nb + 8 != n) return fail("GE memory packet size against its lists [S]");
        if (p[0] != na / div || p[1] != na % div || p[2] != 4 * na || p[4] || p[5] != ((na == 0) | (nb == 0) << 1))
            return fail("GE memory packet words [S]");
        if (nb != (num_ge > 1 ? na : 0)) return fail("GE memory list B of " + std::to_string(nb) + " words on " + std::to_string(num_ge) + " GEs [T]");
        for (uint32_t i = 0; i < na; ++i) (cr ? cram : eram)[0][p[3] + i] = p[7 + i], (cr ? cram : eram)[1][p[3] + i] = nb ? p[8 + na + i] : p[7 + i];
    }
    bool mem_is(bool cr, int g, uint32_t addr, const uint32_t* w, uint32_t n) const {
        const std::map<uint32_t, uint32_t>& m = (cr ? cram : eram)[g];
        for (uint32_t i = 0; i < n; ++i) {
            const auto it = m.find(addr + i);
            if (it == m.end() || it->second != w[i]) return false;
        }
        return true;
    }

    void slot_word(const uint32_t* p) {
        if (p[0] != sym(67)) return fail("0xec10 word 0 " + hex(p[0]) + ", not slot_sel [T]");
        if (p[1] == sym(68) && p[2] == 0x191) {
            if (st.slot_next >= 16) return fail("0xec10 level past 15");
            st.slot[st.slot_next] = p[3], st.slot_set |= 1u << st.slot_next++;
        } else if (p[1] == sym(70) && p[2] == 0x193) {
            if (st.w4_next >= 16) return fail("0xec10 level past 15");
            st.w4[st.w4_next] = p[3], st.w4_set |= 1u << st.w4_next++;
        } else {
            fail("0xec10 words " + hex(p[1]) + " " + hex(p[2]) + " not of mgrTM_DrawSetup [T]");
        }
    }

    // 0xa20c {3, 0, 0}: the answer raises HQ flag bit 17, cleared by the CPU before (Linux impact_ge_fence [T])
    void ge_fence(const uint32_t* p) {
        if (p[0] != 3 || p[1] || p[2]) return fail("0xa20c words other than {3, 0, 0} [T]");
        if (!flags || (*flags & 0x20000)) return fail("0xa20c with the last answer's flag not cleared [T]");
        *flags |= 0x20000, fence = true, fence_read = false;
    }
    void flags_read(uint32_t f) {
        if (fence && (f & 0x20000)) fence_read = true;
    }

    // Units of a level: 64x64 tiles, none for levels below 32 wide and at most 32 rows (RGBA8 with C = 2 [T])
    static uint32_t level_w5(uint32_t w, uint32_t h) { return w < 32 && h <= 32 ? 0 : (w + 63) / 64 * ((h + 63) / 64); }
    static uint32_t log2u(uint32_t v) { return 31 - static_cast<uint32_t>(__builtin_clz(v | 1)); }

    // 0x9b00 after the fence, 0x1a1 / 0x1a2 and the tex_load ERAM words (mgrTM_DoTexLoad, kboard.c [T])
    void load_begin() {
        if (load.on) return fail("0x9b00 inside a texture load");
        if (!st.texspace) return fail("texture load in a context without texture space (0xeb04) [T]");
        if (!fence || !fence_read) return fail("texture load without the CPU fence read back since (kboard.c [T])");
        if (load.regs != 3 || !rss_saved) return fail("texture load without 0x1a1, 0x1a2 and 0xd214 before it [T]");
        if (!tram_units) return fail("texture load on a board without 2 MiB of TRAM per RSS (C = 0 classes not modelled)");
        const uint32_t r111 = rss[0x111], r1a1 = rss[0x1a1], r1a2 = rss[0x1a2];
        if ((r111 & ~6u) != 0x40858 || (r111 & 6) == 6) return fail("0x111 = " + hex(r111) + " of a load: class not modelled (RGBA8 C = 2: 0x40858 | env [T])");
        if ((r1a1 & ~0xe00u) != 0x34026 || ((r1a1 & 0xe00) && (r1a1 & 0xe00) != 0xe00)) return fail("0x1a1 = " + hex(r1a1) + " of a load [T]");
        const uint32_t ad = sym(296) + 9;
        uint32_t e[6];
        for (uint32_t i = 0; i < 6; ++i) {
            const auto it = eram[0].find(ad + i);
            if (it == eram[0].end()) return fail("texture load without its tex_load ERAM words [S]");
            e[i] = it->second;
        }
        Level& lv = load.lv;
        lv = Level{};
        lv.w = 1u << (r1a2 >> 4 & 15), lv.h = 1u << (r1a2 >> 8 & 15), lv.level = r1a2 & 15;
        if ((r1a2 & ~0xfffu) || lv.w > 512 || lv.h > 512) return fail("0x1a2 = " + hex(r1a2) + " [T]");
        if (e[0] != lv.w || e[1] || e[2] != lv.level) return fail("tex_load width or level against 0x1a2 (another size locked the GE [T])");
        lv.slot = e[3], lv.w4 = e[4], lv.w5 = e[5];
        if (lv.w5 != level_w5(lv.w, lv.h)) return fail("tex_load units " + std::to_string(lv.w5) + " of a " + std::to_string(lv.w) + "x" + std::to_string(lv.h) + " level (kboard.c unit rule [T])");
        const uint32_t unit = lv.slot & 0xff, n = std::max(lv.w5, 1u);
        if ((lv.slot & ~0x1ffu) || unit + n > tram_units) return fail("tex_load slot " + hex(lv.slot) + " outside TRAM [T]");
        if (lv.w4 != lv.slot - 1 && (lv.w4 < unit || lv.w4 >= tram_units)) return fail("tex_load last unit " + hex(lv.w4) + " [T, I]");
        lv.texels.assign(size_t{lv.w} * lv.h, 0), load.have.assign(lv.texels.size(), 0);
        load.on = true, load.strip_w = 0, fence = fence_read = false;
    }

    // Texels of the first GE in a strip row, 0: one GE (irixemu subtex2 / subtex3 [T])
    static uint32_t ge_split(bool two, uint32_t n, bool contig) {
        if (!two || n < 32) return 0;
        uint32_t a = n / 2 / 2 * 2;
        if (contig && n - a > 64) a = (n - 64 + 1) & ~1u;
        return a;
    }
    // RGBA-ub stage words of GE lines of wpl words (3D §6b, §6c [T])
    struct Stages {
        uint32_t i2f[6], cmat[5], clamp[17], cleanup[7];
    };
    Stages stage_words(uint32_t wpl, uint32_t w6) const {
        const uint32_t t = (0x7ce - sym(196)) / 3, pw = 4 * (t - !(t & 1)), comps = 4 * wpl;
        Stages o{{4 * (wpl | 1), 0x4064, pw, comps / 24, comps % 24, 0x3b808081}, {comps / 8, comps % 8, 0, pw, pw}, {pw, 0x1a000, pw, comps / 24, comps % 24}, {comps % 8 ? 0x42000000u : 0u, 0x42010000, 4 * (wpl | 1), 1, 0x34000, 0, w6}};
        for (int i = 5; i < 17; ++i) o.clamp[i] = 0x437f0000;
        return o;
    }
    static void zero_words(uint32_t* w, uint32_t n, uint32_t mask) {
        for (uint32_t i = 0; i < n; ++i)
            if (mask >> i & 1) w[i] = 0;
    }

    // 0x8d20 of a strip: the strip width of the GEs, lines of whole rows within 64 words per GE, merged only for strips
    // of the whole row, the stage blocks of these lines on each GE, 0x159, the rectangle (Mesa upload_strip [T])
    void pixel_xfer(const uint32_t* p) {
        if (!load.on || load.armed) return fail("0x8d20 outside a texture load or with a transfer pending");
        const Level& lv = load.lv;
        const uint32_t r[5] = {eram[0][sym(296)], eram[0][sym(296) + 1], eram[0][sym(296) + 2], eram[0][sym(296) + 3], eram[0][sym(296) + 4]};
        const uint32_t x0 = r[0], tw = r[2], h = r[3], g = num_ge > 1 ? 128 : 64, want_tw = std::min(lv.w, g);
        if (r[1] || h != lv.h || r[4] != (h << 16 | tw) || tw != want_tw || x0 % tw || x0 + tw > lv.w)
            return fail("strip rectangle {" + std::to_string(x0) + ", " + std::to_string(r[1]) + ", " + std::to_string(tw) + ", " + std::to_string(h) + "} of a " + std::to_string(lv.w) + "x" + std::to_string(lv.h) + " level [T]");
        const uint32_t send[6] = {0, 0, 0, 0, 1, 0};
        if (!mem_is(false, 0, sym(301), send, 6)) return fail("pp_send words of a texture strip [T]");
        const uint32_t chain[8] = {sym(229), 0, sym(223), sym(184), sym(222), sym(119), sym(234), sym(193)}, zero[1] = {0}, mode[1] = {0x152};
        for (int g = 0; g < (num_ge > 1 ? 2 : 1); ++g)
            if (!mem_is(true, g, sym(103), chain, 8) || !mem_is(true, g, sym(242), zero, 1) || !mem_is(false, g, sym(243), mode, 1))
                return fail("texture strip without the pixel chain of __glMgrSendPixels [T]");
        const bool contig = tw == lv.w, two = num_ge > 1;
        const uint32_t a = ge_split(two, tw, contig), ra = a ? a : tw, rb = a ? tw - a : 0;
        uint32_t d = 1;
        if (contig && !(tw & 1))
            for (uint32_t k = 2; k <= h && k * std::max(ra, rb) <= 64; ++k)
                if (!(h % k)) d = k;
        const uint32_t wpl = d * ra, wpl_b = d * rb, lines = h / d, w6 = d > 1 ? d : (contig && tw == 64 * (a ? 2u : 1u) ? h : 1);
        const uint32_t flags_w = 0x08 | (wpl & 1) | (wpl_b & 1) << 1 | (!wpl) << 2 | (!wpl_b) << 4 | 0x80;
        if (p[0] != wpl || p[1] != wpl_b || p[2] || p[3] != lines % 3 || p[4] != lines / 3 || p[5] != 1 || p[6] != sym(298) || p[7] != flags_w)
            return fail("0x8d20 {" + std::to_string(p[0]) + ", " + std::to_string(p[1]) + ", .., " + hex(p[7]) + "} of a strip of " + std::to_string(tw) + "x" + std::to_string(h) + " texels: lines of " + std::to_string(wpl) + " + " + std::to_string(wpl_b) + " words [T]");
        // stage blocks: the second GE's own line, or with its line words cleared when it gets none [T: 2 GE]
        Stages sa = stage_words(wpl, w6), sb = stage_words(wpl_b ? wpl_b : wpl, w6);
        if (two && !a) zero_words(sb.i2f, 6, 0x1d), zero_words(sb.cmat, 5, 0x1b), zero_words(sb.clamp, 17, 0x1d), zero_words(sb.cleanup, 7, 0x05);
        for (int gi = 0; gi < (two ? 2 : 1); ++gi) {
            const Stages& w = gi ? sb : sa;
            if (!mem_is(false, gi, sym(184), w.i2f, 6) || !mem_is(true, gi, sym(119), w.cmat, 5) || !mem_is(false, gi, sym(193), w.clamp, 17) || !mem_is(true, gi, sym(105), w.cleanup, 7))
                return fail("pixel stages of GE " + std::to_string(gi) + " not those of lines of " + std::to_string(gi ? wpl_b : wpl) + " words (3D §6b [T])");
        }
        const uint32_t pack[8] = {0x83800, 0x83000, 0x82800, 0x82000, 0x81800, 0x81000, 0x80800, 0x40080000}, store[1] = {sym(234)};
        if (!mem_is(true, 0, sym(106), pack, 8) || !mem_is(true, 0, sym(258), store, 1)) return fail("RGBA pack and store stages [T]");
        const uint32_t ow = wpl_b ? wpl_b : wpl;
        if (rss[0x159] != (0x00c00080 | (ow & 1) << 16)) return fail("0x159 = " + hex(rss[0x159]) + " of the strip [T]");
        load.armed = true, load.x0 = x0, load.tw = tw, load.rows = h;
    }

    // The host->GE DMA of an armed strip: rows of rowbytes at pitch; whole-width rows of 8-byte multiples come as one row
    // below 1 MiB (__glMgr_WriteDMAHQSetup [S, T])
    void tex_dma(const std::vector<uint8_t>& b, uint32_t rows, uint32_t rowbytes, uint32_t pitch) {
        if (!load.armed) return fail("host->GE DMA without a pixel transfer [T]");
        load.armed = false;
        const uint32_t tw = load.tw, h = load.rows, bytes = tw * h * 4;
        const bool contig = tw == load.lv.w && !(tw * 4 % 8);
        const bool ok = contig ? (bytes < (1u << 20) ? rows == 1 && rowbytes == bytes && pitch == bytes : uint64_t{rows} * rowbytes == bytes && pitch == rowbytes)
                               : rows == h && rowbytes == tw * 4 && pitch >= rowbytes;
        if (!ok || b.size() != bytes) return fail("DMA of " + std::to_string(rows) + " rows of " + std::to_string(rowbytes) + " bytes, pitch " + std::to_string(pitch) + " for a strip of " + std::to_string(tw) + "x" + std::to_string(h) + " texels [T]");
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t i = 0; i < tw; ++i) {
                const uint8_t* q = &b[(size_t{y} * tw + i) * 4];
                const size_t at = size_t{y} * load.lv.w + load.x0 + i;
                load.lv.texels[at] = uint32_t{q[0]} | uint32_t{q[1]} << 8 | uint32_t{q[2]} << 16 | uint32_t{q[3]} << 24;
                load.have[at] = 1;
            }
        ++tex_strips, tex_pixels += uint64_t{tw} * h;
    }

    void load_end() {
        if (!load.on || load.armed) return fail("0x9c00 without a load or with a strip pending");
        load.on = false, load.regs = 0;
        if (std::find(load.have.begin(), load.have.end(), 0) != load.have.end()) return fail("texture load ended with texels of the level not sent [M]");
        Level& lv = load.lv;
        const uint32_t unit = lv.slot & 0xff, n = std::max(lv.w5, 1u);
        for (size_t i = 0; i < tram.size();) {
            const Level& o = tram[i];
            const uint32_t ou = o.slot & 0xff, on = std::max(o.w5, 1u);
            const bool over = unit < ou + on && ou < unit + n && (o.w5 || lv.w5 || o.level == lv.level);
            if (over) tram.erase(tram.begin() + static_cast<ptrdiff_t>(i));
            else ++i;
        }
        tram.push_back(std::move(lv));
        ++tex_loads;
    }

    // Sampling state of a draw (mgrTM_DrawSetup words [T]): 0x111 RGBA8 C = 2 | env | 1, 0x180 filters and wraps,
    // 0x181 / 0x18c the size, 0x183 the minimum level of detail and last level, 0x190 the first, 0x184 / 0x185 the border,
    // 0x142 / 0x143 the BLEND colour; each level's slot (and with mipmaps its last unit) as TRAM holds it
    struct Use {
        bool on = false, mip = false, mip_lin = false, min_lin = false, mag_lin = false;
        int wrap[2] = {};          // 0 repeat, 1 GL_CLAMP, 2 clamp to the border
        uint32_t env = 0, first = 0, last = 0;
        double w0 = 1, h0 = 1, minlod = 0, border[4] = {}, envc[3] = {};
        const Level* lv[16] = {};
    } use;
    static double c12(uint32_t v) { return static_cast<double>(v & 0xfff) / 4096.0; }
    void tex_setup() {
        use.on = false;
        Use u;
        const uint32_t r111 = rss[0x111], r180 = rss[0x180], r181 = rss[0x181], r183 = rss[0x183], r18c = rss[0x18c];
        if ((r111 & ~6u) != 0x40859 || (r111 & 6) == 6) return fail("0x111 = " + hex(r111) + " of a textured draw: class or environment not modelled [T]");
        if (r180 & ~0x959e4u || (r180 & 0x10004) != 0x10004) return fail("0x180 = " + hex(r180) + ": bits not traced (3D §4.6 [T])");
        if (!(r180 & 0x20) != !(r180 & 0x80000) || ((r180 & 0x40) && !(r180 & 0x20))) return fail("0x180 = " + hex(r180) + ": mipmap bits apart [T]");
        if ((r180 & 0x4000) && !(r180 & 0x1800)) return fail("0x180 clamp bit without an axis [T]");
        const uint32_t w = r18c >> 13, h = r18c & 0x1fff;
        if (!w || !h || (w & (w - 1)) || (h & (h - 1)) || w > 512 || h > 512 || r181 != (log2u(h) << 12 | log2u(w) << 8 | log2u(h) << 4 | log2u(w)))
            return fail("0x18c = " + hex(r18c) + " / 0x181 = " + hex(r181) + " [T]");
        u.on = true, u.mip = r180 & 0x20, u.mip_lin = r180 & 0x40, u.mag_lin = r180 & 0x80, u.min_lin = r180 & 0x100;
        for (int k = 0; k < 2; ++k) u.wrap[k] = r180 & (0x800u << k) ? (r180 & 0x4000 ? 1 : 2) : 0;
        u.env = r111 >> 1 & 3, u.w0 = w, u.h0 = h, u.first = rss[0x190];
        u.last = u.mip ? r183 & 0xffff : u.first;
        u.minlod = static_cast<double>(r183 >> 16) / 64.0;
        if (!u.mip && r183 != 1) return fail("0x183 = " + hex(r183) + " without mipmaps [T: 1]");
        if (u.last >= 16 || u.first > u.last || (!u.mip && u.first)) return fail("levels " + std::to_string(u.first) + " to " + std::to_string(u.last) + " [T]");
        const uint32_t b0 = rss[0x184], b1 = rss[0x185];
        u.border[0] = c12(b0), u.border[1] = c12(b0 >> 12), u.border[2] = c12(b1), u.border[3] = c12(b1 >> 12);
        u.envc[0] = c12(rss[0x142]), u.envc[1] = c12(rss[0x142] >> 12), u.envc[2] = c12(rss[0x143]);
        for (uint32_t l = u.first; l <= u.last; ++l) {
            if (!(st.slot_set >> l & 1)) return fail("textured draw without the slot of level " + std::to_string(l) + " [T]");
            const Level* f = nullptr;
            for (const Level& t : tram)
                if (t.slot == st.slot[l] && t.level == l) f = &t;
            if (!f) return fail("level " + std::to_string(l) + " at slot " + hex(st.slot[l]) + " not in TRAM (not loaded or overwritten)");
            if (f->w != std::max(w >> l, 1u) || f->h != std::max(h >> l, 1u)) return fail("level " + std::to_string(l) + " in TRAM of another size than 0x18c says");
            if (u.mip && (!(st.w4_set >> l & 1) || st.w4[l] != f->w4)) return fail("last unit of level " + std::to_string(l) + " against its load [T]");
            u.lv[l] = f;
        }
        use = u;
    }

    // Texel of a level with the wraps; outside a clamped level the border (GL 1.1 §3.8 [I])
    void texel(uint32_t l, int64_t x, int64_t y, double* o) const {
        const Level& lv = *use.lv[l];
        auto wrap = [](int64_t& i, int64_t n, int m, bool linear) {
            if (m == 0) return i &= n - 1, true;
            if (m == 1 && !linear) return i = std::clamp<int64_t>(i, 0, n - 1), true;
            return i >= 0 && i < n;
        };
        if (!wrap(x, lv.w, use.wrap[0], cur_linear) || !wrap(y, lv.h, use.wrap[1], cur_linear)) {
            for (int k = 0; k < 4; ++k) o[k] = use.border[k] * 255.0;
            return;
        }
        const uint32_t t = lv.texels[size_t(y) * lv.w + size_t(x)];
        for (int k = 0; k < 4; ++k) o[k] = t >> (8 * k) & 255;
    }
    bool cur_linear = false;
    void filter(uint32_t l, double s, double t, bool linear, double* o) {
        const Level& lv = *use.lv[l];
        double x = s * lv.w, y = t * lv.h;
        if (use.wrap[0] == 1) x = std::clamp(x, 0.0, double(lv.w));
        if (use.wrap[1] == 1) y = std::clamp(y, 0.0, double(lv.h));
        cur_linear = linear;
        if (!linear) return texel(l, static_cast<int64_t>(std::floor(x)), static_cast<int64_t>(std::floor(y)), o);
        x -= 0.5, y -= 0.5;
        const double fx = x - std::floor(x), fy = y - std::floor(y);
        const int64_t i = static_cast<int64_t>(std::floor(x)), j = static_cast<int64_t>(std::floor(y));
        double a[4], b[4], c[4], d[4];
        texel(l, i, j, a), texel(l, i + 1, j, b), texel(l, i, j + 1, c), texel(l, i + 1, j + 1, d);
        for (int k = 0; k < 4; ++k) o[k] = (a[k] + (b[k] - a[k]) * fx) * (1 - fy) + (c[k] + (d[k] - c[k]) * fx) * fy;
    }
    // Level of detail as GL: clamped by the minimum, at most 0 magnifies; nearest level by rounding, linear between the
    // two around it (the board's own formula is not known [M])
    void sample(double s, double t, double lambda, double* o) {
        const double cl = std::max(lambda, use.minlod);
        if (cl <= 0 || !use.mip) {
            filter(use.first, s, t, cl <= 0 ? use.mag_lin : use.min_lin, o);
        } else if (!use.mip_lin) {
            const uint32_t l = std::min(static_cast<uint32_t>(std::floor(cl + 0.5)), use.last);
            filter(std::max(l, use.first), s, t, use.min_lin, o);
        } else {
            const uint32_t l0 = std::min(static_cast<uint32_t>(std::floor(cl)), use.last), l1 = std::min(l0 + 1, use.last);
            const double f = l0 == use.last ? 0 : cl - std::floor(cl);
            double a[4], b[4];
            filter(std::max(l0, use.first), s, t, use.min_lin, a), filter(std::max(l1, use.first), s, t, use.min_lin, b);
            for (int k = 0; k < 4; ++k) o[k] = a[k] + (b[k] - a[k]) * f;
        }
        for (int k = 0; k < 4; ++k) o[k] /= 255.0; // the board's rounding of filtered texels is not known [M]
        ++tex_frags;
    }
    // 0x111 environments of RGBA texels: MODULATE, DECAL, BLEND (GL 1.1 table 3.11 [I])
    void environment(double* c, const double* t) const {
        switch (use.env) {
        case 0: for (int k = 0; k < 4; ++k) c[k] *= t[k]; break;
        case 1: for (int k = 0; k < 3; ++k) c[k] = c[k] * (1 - t[3]) + t[k] * t[3]; break;
        default:
            for (int k = 0; k < 3; ++k) c[k] = c[k] * (1 - t[k]) + use.envc[k] * t[k];
            c[3] *= t[3];
        }
    }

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
        float w, tc[4];
    };
    bool in_begin = false;
    std::vector<V> verts;
    void begin() {
        if (in_begin) return fail("Begin inside Begin");
        if (!drawable("triangles")) return;
        if (!st.viewport || !st.proj || !st.mv) return fail("triangles before the viewport and matrices of this context [M]");
        if (st.light) return fail("lighting not modelled");
        in_begin = true, verts.clear();
        if (st.tex && (rss[0x111] & 1)) tex_setup();
        else use.on = false;
    }
    void vertex(float x, float y, float zz, float w) {
        if (!in_begin) return fail("vertex outside Begin / End");
        if (!(w > 0)) return fail("vertex with w " + std::to_string(w) + ": clipping not modelled");
        x /= w, y /= w, zz /= w;
        // identity matrices: normalised device coordinates to the window
        const float wx = static_cast<float>(st.vp[0]) + (x + 1) * 0.5f * static_cast<float>(st.vp[2]);
        const float wy = static_cast<float>(st.vp[1]) + (y + 1) * 0.5f * static_cast<float>(st.vp[3]);
        const float wz = st.dr[0] + (zz + 1) * 0.5f * (st.dr[1] - st.dr[0]);
        verts.push_back({wx, static_cast<float>(H) - wy, wz, st.color, w, {st.tc[0], st.tc[1], st.tc[2], st.tc[3]}});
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
        auto weights = [&](double sx, double sy, double* w) {
            for (int e = 0; e < 3; ++e) {
                const V& p = *v[(e + 1) % 3];
                const V& q = *v[(e + 2) % 3];
                w[e] = (double(q.x) - p.x) * (sy - p.y) - (double(q.y) - p.y) * (sx - p.x);
            }
        };
        // texture coordinates with perspective: s / w, t / w and q / w linear on the screen, divided per pixel [I]
        auto st_at = [&](double sx, double sy, double& s, double& t) {
            double w[3], ns = 0, nt = 0, nq = 0;
            weights(sx, sy, w);
            for (int i = 0; i < 3; ++i) {
                const double k = w[i] / v[i]->w;
                ns += k * v[i]->tc[0], nt += k * v[i]->tc[1], nq += k * v[i]->tc[3];
            }
            s = ns / nq, t = nt / nq;
        };
        for (int32_t py = y0; py <= y1; ++py)
            for (int32_t px = x0; px <= x1; ++px) {
                const double sx = px + 0.5, sy = py + 0.5;
                double w[3];
                weights(sx, sy, w);
                bool in = true;
                for (int e = 0; e < 3 && in; ++e) {
                    const V& p = *v[(e + 1) % 3];
                    const V& q = *v[(e + 2) % 3];
                    const double ex = double(q.x) - p.x, ey = double(q.y) - p.y;
                    // y down, clockwise on the screen: a top edge goes right, a left edge goes up
                    in = w[e] > 0 || (w[e] == 0 && ((ey == 0 && ex > 0) || ey < 0));
                }
                if (!in) continue;
                double tex[4] = {};
                if (use.on) {
                    // one level of detail per 2x2 pixels from their first row and column, as the software pipe [M]
                    double s, t, s0, t0, s1, t1, s2, t2;
                    const double qx = (px & ~1) + 0.5, qy = (py & ~1) + 0.5;
                    st_at(sx, sy, s, t), st_at(qx, qy, s0, t0), st_at(qx + 1, qy, s1, t1), st_at(qx, qy + 1, s2, t2);
                    const double r2 = std::max(std::pow((s1 - s0) * use.w0, 2) + std::pow((t1 - t0) * use.h0, 2), std::pow((s2 - s0) * use.w0, 2) + std::pow((t2 - t0) * use.h0, 2));
                    sample(s, t, r2 > 0 ? 0.5 * std::log2(r2) : -128.0, tex);
                }
                frag(px, py, w[0] / ar, w[1] / ar, w[2] / ar, v, bk, use.on ? tex : nullptr);
            }
    }

    void frag(int32_t px, int32_t py, double l0, double l1, double l2, const V* const* v, int bk, const double* tex) {
        const int32_t gy = static_cast<int32_t>(H) - 1 - py;
        if (!inside(px, gy)) return;
        if (st.stip && !(st.pat[gy & 31] >> (31 - (px & 31)) & 1)) return;
        double s[4];
        for (int k = 0; k < 4; ++k) {
            const int sh = 24 - 8 * k;
            s[k] = std::round(l0 * (v[0]->c >> sh & 255) + l1 * (v[1]->c >> sh & 255) + l2 * (v[2]->c >> sh & 255)) / 255.0;
        }
        if (tex) environment(s, tex);
        const size_t i = size_t(py) * W + size_t(px);
        if (st.alpha) {
            const uint32_t a12 = static_cast<uint32_t>((std::lround(s[3] * 255) * 4095 + 127) / 255);
            if (!cmp(st.afunc, a12, st.aref)) return;
        }
        const double zf = l0 * v[0]->z + l1 * v[1]->z + l2 * v[2]->z;
        // d * 2^24, 1.0 as 0xffffff: a quad at 0.75 stores 0xc00000 (Mesa impact_render.c:2058, traced; rounding inferred)
        const uint32_t zi = static_cast<uint32_t>(std::min(std::lround(std::fmin(std::fmax(zf, 0.0), 1.0) * 16777216.0), 0xffffffl));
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
