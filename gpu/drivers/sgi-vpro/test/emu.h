// SGI VPro (Odyssey) card model of the host test: widget registers, kernel port commands, DBE port, pixel DMA from
// host pages, fences into the host write region, DBE I2C with the DDC EEPROM and the pixel PLL
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Rejects what the IRIX traces never show (command headers, DBE writes, widget registers), DMA outside the host pages
// or across 16 KiB blocks, descriptor groups without the flags clear, DMA while drawing is not seen done, kernel port
// words past the low water mark and DBE stores without a level poll. DMA runs at the next token (the board fetches
// late), a token reaches host memory with the next register read (posted write). emu_gl.h has the GL paths.

#pragma once

#include "drivers/sgi-vpro/test/odsy_tab.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace emu {

using namespace fb::vpro;

// Words of Linux (from IRIX kernel and libGLcore code) that the traces do not have
constexpr uint32_t kLinuxCmds[] = {0x27008000};
constexpr uint32_t kLinuxMmioR[] = {kStatus0, kFlags};

struct I2cDev {
    uint8_t addr = 0;
    std::vector<uint8_t> mem;
    uint32_t ptr = 0, writes = 0;
    bool have_ptr = false;
};

struct I2cPort {
    std::vector<I2cDev*> devs;
    I2cDev* cur = nullptr;
    uint32_t ctl = 0, st = kI2cIdle;
    bool active = false, rd = false, rx = false, rx_nack = false, rx_done = false, held = false;
};

struct Quad {
    int32_t x0, y0, x1, y1;
};

// The state a descriptor group runs with: the board reads it at the token, after the words that followed
struct Snap {
    uint32_t sel_d = 0, sel_r = 0, sel_m = 0, buf[4] = {}, section = 0, pixmode = 0, pixfmt = 0, enables = 0, enables2 = 0, masks = 0;
    uint32_t depthfunc = 0, stencil = 0, scissor[2] = {};
    bool rmw = false; // inside the pixel rectangle primitive of a read-modify-write strip
    float rect[4] = {};
};
struct Dma {
    uint64_t p;
    Snap s;
    bool tex;
};

struct GlVert {
    float x, y, z, q, c[4], t[4];
};

struct Card {
    std::function<void(const std::string&)> error;
    // Board
    uint32_t widget_id = 0x9c013000u | 1, strap = 0x40000000u | 1u << 24;
    uint64_t mem_bytes = 64u << 20;
    std::vector<uint32_t> color, zs; // per 8-byte pixel of board memory
    std::vector<uint32_t> dbe = std::vector<uint32_t>(0x3000);
    // Host pages and buffers the board reaches
    std::unordered_map<uint64_t, uint8_t*> pages;
    static constexpr uint64_t kPage = 4096;
    // FIFOs
    uint32_t fifo = 0, kport_since_lw = 0, dbe_since_level = 0;
    // Host write region and posted tokens
    uint32_t hwr_hi = 0, hwr_lo = 0;
    std::vector<std::pair<uint32_t, uint32_t>> posted;
    uint64_t draw_gen = 0, posted_gen = 0, seen_gen = 0;
    // Command decoder
    std::vector<uint32_t> cmd;
    uint32_t need = 0, last_hdr = 0, prev_hdr = 0;
    uint32_t dbe_op = 0, dbe_reg = 0, dbe_left = 0;
    std::vector<uint32_t> dbe_words;
    // Raster state
    uint32_t sel_m = 0, sel_d = 0, sel_r = 0;
    uint32_t buf[4] = {}, enables = 0, enables2 = 0, alu = 3, pmask[4] = {0x00ff0ff0, 0x00ff0ff0, 0, 0xff}, blend[3] = {};
    uint32_t slots[8] = {0, 0xffffff, 0, 0, 0, 0, 0, 0}, stip_ctl = 0, stip[32] = {};
    uint32_t src_color = 0xff000000u, cindex = 0;
    bool selected = false, have_buf = false, in_prim = false;
    uint32_t prim = 0;
    std::vector<int32_t> verts;
    bool flags_clr = false, unit_sel = false;
    std::vector<Dma> dma_queue;
    // GE: program list, SetProgram, the section the next primitives run, matrices (emu_gl.h)
    uint32_t ge_index = 0, ge_list[3] = {}, ge_section = 0, ge_sel = 0, ge_half = 0, ge_step = 0;
    bool ge_set = false;
    float comb[16] = {}, v1df[4] = {}, texmat[16] = {};
    // GL raster, pixel and texture state
    uint32_t depthfunc = 0, stencil = 0x0e00ff00, alpha = 0, masks = 0, scissor[2] = {0xfff, 0xfff}, height = 0, polymode = 0;
    uint32_t pixmode = 0, pixfmt = 0, texenv[5] = {}, texsetup[7] = {}, tex13[4] = {}, level[kTexLevels][3] = {};
    float cur_col[4] = {1, 1, 1, 1}, cur_tc[4] = {0, 0, 0, 1}, clear_rect[10] = {}, pix_rect[10] = {};
    bool have_clear = false, rmw_frame = false;
    uint32_t tex_pending = 0;
    std::vector<GlVert> gl_verts;
    uint64_t triangles = 0, clears = 0, fragments = 0, zs_descs = 0, tex_descs = 0;
    // DBE I2C
    I2cPort i2c[2];
    I2cDev ddc, ami, ics;
    // Counters
    uint64_t words = 0, quads = 0, stipples = 0, copies = 0, descs = 0, dma_bytes = 0, tokens = 0, ovl_px = 0, dbe_stores = 0;
    uint32_t ovl_did = ~0u;
    std::vector<Quad> ovl_quads;

    bool buzz_a1() const { return widget_id >> 28 == 1; }

    void fail(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        char s[256];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(s, sizeof(s), fmt, ap);
        va_end(ap);
        if (error) error(s);
    }

    void reset_board(uint32_t prom_w, uint32_t prom_h) {
        color.assign(mem_bytes / 8, 0), zs.assign(mem_bytes / 8, 0);
        std::fill(dbe.begin(), dbe.end(), 0);
        dbe[kDbeMainBase] = kFbBase, dbe[kDbePitch] = tile_cols(prom_w), dbe[kDbeDepth] = 2;
        dbe[kDbeWidth] = prom_w, dbe[kDbeHeight] = prom_h, dbe[kDbeControl] = 0x6d3e0;
        ddc.addr = kDdcAddr, ami.addr = kPllAmi, ics.addr = kPllIcs;
        ami.mem.assign(256, 0), ics.mem.assign(256, 0);
        if (ddc.mem.empty()) ddc.mem.assign(256, 0xff);
        i2c[0] = I2cPort{}, i2c[1] = I2cPort{};
        i2c[0].devs = {&ddc}, i2c[1].devs = {&ami, &ics};
    }

    void map(uint64_t bus, uint8_t* va, uint64_t bytes) {
        for (uint64_t o = 0; o < bytes; o += kPage) pages[(bus + o) / kPage] = va + o;
    }
    uint8_t* host_at(uint64_t bus) {
        const auto it = pages.find(bus / kPage);
        if (it == pages.end()) return nullptr;
        return it->second + bus % kPage;
    }

    // Board memory: 16x16 tiles of 8-byte pixels from 16-byte unit base, pitch16 tile columns
    size_t px(uint32_t base, uint32_t pitch16, uint32_t x, uint32_t y) {
        if (x >= pitch16 * kTilePx) fail("pixel %u,%u right of the object at %x of %u tile columns", x, y, base, pitch16);
        const uint64_t a = uint64_t{base} * kUnit + (uint64_t{y / kTilePx} * pitch16 + x / kTilePx) * 2048 + ((y % kTilePx) * kTilePx + x % kTilePx) * 8;
        if (a + 8 > mem_bytes) {
            fail("pixel %u,%u of the object at %x beyond board memory", x, y, base);
            return 0;
        }
        return a / 8;
    }

    // Widget registers
    uint32_t r32(uint32_t off) {
        flush_posted();
        if (off >= 0x220000 && off < 0x220000 + 0x3000 * 8) return dbe_read(off);
        if (!std::count(std::begin(kTracedMmioR), std::end(kTracedMmioR), off) && !std::count(std::begin(kLinuxMmioR), std::end(kLinuxMmioR), off))
            fail("read of widget register %x", off);
        if (off == kWidId) return widget_id;
        if (off == kStrap) {
            const uint32_t level = std::min(fifo, 0x7fu);
            fifo /= 2;
            if (!level) dbe_since_level = 0;
            return (strap & ~0x7fu) | level;
        }
        if (off == kStatus0) {
            if (fifo >= 64) {
                fifo /= 2;
                return 0;
            }
            kport_since_lw = 0;
            return kStatus0CfifoLw;
        }
        return 0;
    }

    void w32(uint32_t off, uint32_t v) {
        if (off == kKernelPort) return kport(v);
        if (off == kDbePort) return fail("32-bit store to the DBE port");
        if (!std::count(std::begin(kTracedMmioW), std::end(kTracedMmioW), off)) return fail("write of widget register %x", off);
        if (off == kFlagsClr && v == 0x800) flags_clr = true;
        else if (off == kHwrHi) hwr_hi = v;
        else if (off == kHwrLo) {
            hwr_lo = v;
            if (v & (kHwrBytes - 1)) fail("host write region %x not 64 KiB aligned", v);
        }
    }

    void w64(uint32_t off, uint64_t v) {
        if (off == kKernelPort) {
            kport(static_cast<uint32_t>(v >> 32));
            return kport(static_cast<uint32_t>(v));
        }
        if (off != kDbePort) return fail("64-bit store to %x", off);
        ++dbe_stores;
        if (++dbe_since_level > 16) fail("DBE store without a level poll");
        dbe_word(static_cast<uint32_t>(v >> 32));
        dbe_word(static_cast<uint32_t>(v));
    }

    void flush_posted() {
        const uint64_t hwr = uint64_t{hwr_hi} << 32 | hwr_lo;
        for (const auto& [slot, val] : posted) {
            uint8_t* p = host_at(hwr + 2 * slot);
            if (!p) {
                fail("token write outside the host pages");
                continue;
            }
            p[0] = static_cast<uint8_t>(val >> 8), p[1] = static_cast<uint8_t>(val);
        }
        if (!posted.empty()) seen_gen = posted_gen;
        posted.clear();
    }

    // DBE port: header op << 28 | reg << 14 | count, then the words to reg, reg + 1, ...
    void dbe_word(uint32_t w) {
        if (!dbe_left) {
            dbe_op = w >> 28, dbe_reg = w >> 14 & 0x3fff, dbe_left = w & 0x3fff;
            const bool linux_i2c = dbe_op == kDbeWrite && dbe_reg == kDbeI2c0 && dbe_left == 1;
            bool known = linux_i2c;
            for (const DbeWrite& t : kTracedDbe) known |= t.op == dbe_op && t.reg == dbe_reg && dbe_left <= t.max;
            if (!known) fail("DBE op %u register %x count %u", dbe_op, dbe_reg, dbe_left);
            return;
        }
        --dbe_left;
        dbe_apply(dbe_reg++, w);
    }

    void dbe_apply(uint32_t reg, uint32_t v) {
        if (reg >= dbe.size()) return fail("DBE register %x", reg);
        dbe[reg] = v;
        if (reg == kDbeI2c0 || reg == kDbeI2c1) i2c_ctl(i2c[reg == kDbeI2c1], v);
    }

    uint32_t dbe_read(uint32_t off) {
        const uint32_t reg = (off - 0x220000) / 8;
        if (off & 4) return dbe[reg];
        for (uint32_t p = 0; p < 2; ++p) {
            const uint32_t r = p ? kDbeI2c1 : kDbeI2c0;
            if (reg == r) return i2c[p].ctl;
            if (reg == r + 1) return i2c_status(i2c[p]);
        }
        fail("DBE high word read of %x", reg);
        return 0;
    }

    // Control words of odsy_i2c_*: 0x4000 clear, 0x8000 SCL pulses, 0x2000 stop, 0x800 stop after a byte, 0x1300 start
    // with the address byte, 0x1200 a byte out, bit 12 clear a byte in (0x400: no acknowledge)
    void i2c_ctl(I2cPort& p, uint32_t v) {
        p.ctl = v;
        if (v & 0x4000) {
            p.active = p.rx = false, p.st = kI2cIdle, p.held = true;
        } else if (p.held) {
            p.held = false; // the release word after the clear
        } else if (v & 0x2000 || v & 0x800) {
            p.active = p.rx = false, p.st = kI2cDone | kI2cIdle;
        } else if ((v & 0x1300) == 0x1300) {
            p.cur = nullptr;
            for (I2cDev* d : p.devs)
                if (d->addr == (v >> 1 & 0x7f)) p.cur = d;
            p.rd = v & 1, p.active = p.cur, p.rx = p.rx_done = false;
            if (p.cur && !p.rd) p.cur->have_ptr = false;
            p.st = kI2cDone | kI2cIdle | (p.cur ? 0 : kI2cNack);
        } else if ((v & 0x1200) == 0x1200) {
            if (!p.active || p.rd) return fail("I2C byte out without a write start");
            I2cDev& d = *p.cur;
            if (!d.have_ptr) d.ptr = v & 0xff, d.have_ptr = true;
            else d.mem[d.ptr++ % d.mem.size()] = static_cast<uint8_t>(v), ++d.writes;
            p.st = kI2cDone | kI2cIdle;
        } else if (!(v & 0x1000) && p.active && p.rd) {
            p.rx = true, p.rx_nack = v & 0x400;
        }
    }

    uint32_t i2c_status(I2cPort& p) {
        if (!p.rx || !p.active || p.rx_done) return p.st;
        I2cDev& d = *p.cur;
        const uint32_t b = d.mem[d.ptr++ % d.mem.size()];
        if (p.rx_nack) p.rx_done = true;
        return kI2cDone | kI2cIdle | b;
    }

    // Kernel port: command headers with register 9..0 and payload count 13..10
    void kport(uint32_t w) {
        ++words, ++fifo;
        if (++kport_since_lw > 32) fail("kernel port word past the low water mark");
        if (!need) {
            if (ge_record(w)) return;
            if (!std::count(std::begin(kTracedCmds), std::end(kTracedCmds), w) && !std::count(std::begin(kLinuxCmds), std::end(kLinuxCmds), w))
                return fail("command header %08x", w);
            cmd.assign(1, w);
            need = cmd_count(w);
            if (!need) execute();
            return;
        }
        cmd.push_back(w);
        if (!--need) execute();
    }

    void execute() {
        const uint32_t h = cmd[0];
        const uint32_t* a = cmd.data() + 1;
        prev_hdr = last_hdr, last_hdr = h;
        if (h != kCmdDmaAddr && h != kCmdUnitSel) unit_sel = false;
        if (gl_execute(h, a)) return;
        switch (h) {
        case kCmdUnitSel: unit_sel = a[0] == 0x00120000; break;
        case kCmdToken: token(a[0], a[1]); break;
        case kCmdDmaAddr: dma_addr(a); break;
        case kCmdSelect: sel_m = a[0]; break;
        case kCmdDrawBase: sel_d = a[0], selected = true; break;
        case kCmdReadBase: sel_r = a[0]; break;
        case kCmdBuffer: std::copy(a, a + 4, buf), have_buf = true; break;
        case kCmdEnables: enables = a[0]; break;
        case kCmdEnables2: enables2 = a[0]; break;
        case kCmdAlu: alu = a[0] & 15; break;
        case kCmdPlaneMask: std::copy(a, a + 4, pmask); break;
        case kCmdBlend: std::copy(a, a + 3, blend); break;
        case kCmdBounds: std::copy(a, a + 8, slots); break;
        case kCmdStippleCtl: stip_ctl = a[0]; break;
        case kCmdStipple0: std::copy(a, a + 16, stip); break;
        case kCmdStipple1: std::copy(a, a + 16, stip + 16); break;
        case kCmdColor4ub: src_color = (a[3] & 0xff) << 24 | (a[2] & 0xff) << 16 | (a[1] & 0xff) << 8 | (a[0] & 0xff); break;
        case kCmdColor3ub: src_color = 0xff000000u | (a[2] & 0xff) << 16 | (a[1] & 0xff) << 8 | (a[0] & 0xff); break;
        case 0xc580c406: cindex = a[0]; break;
        case kCmdBegin:
            if (in_prim) fail("Begin inside a primitive");
            in_prim = true, prim = a[0], verts.clear();
            break;
        case kCmdVertex2i:
            if (!in_prim) fail("vertex outside Begin/End");
            verts.push_back(static_cast<int32_t>(a[0])), verts.push_back(static_cast<int32_t>(a[1]));
            break;
        case kCmdEnd:
            if (!in_prim) fail("End without Begin");
            in_prim = false;
            if (prim == kPrimTris) gl_triangles();
            else if (prim == kPrimQuads && have_clear) gl_clear();
            else if (prim == kPrimRect) rmw_frame = false;
            else end_prim();
            break;
        case kCmdCopy: copy(a); break;
        default: break;
        }
    }

    void token(uint32_t slot, uint32_t val) {
        ++tokens;
        if (slot != kSlotKernel) fail("token into slot %u", slot);
        for (const Dma& q : dma_queue) run_desc(q);
        dma_queue.clear();
        posted.emplace_back(slot, val & 0xffff), posted_gen = draw_gen;
    }

    void dma_addr(const uint32_t* a) {
        // read-modify-write strips: unit select, pixel rectangle, Begin 0xa and Vertex2i before the descriptors
        const bool rmw = in_prim && prim == kPrimRect && rmw_frame;
        if (prev_hdr != kCmdDmaAddr) {
            if (!flags_clr) fail("descriptor group without the flags clear 0x800");
            if ((prev_hdr != kCmdUnitSel || !unit_sel) && !(rmw && prev_hdr == kCmdVertex2i)) fail("descriptor group without the unit select 0x120000");
            if (seen_gen != draw_gen) fail("DMA while drawing before it is not seen done");
            flags_clr = false;
        }
        unit_sel = true;
        auto unpack = [](uint32_t w) { return uint64_t{w & 0x1ffff} | uint64_t{w >> 23 & 0x1ff} << 17; };
        if (a[2]) fail("third word of a descriptor address %x", a[2]);
        Dma q{unpack(a[0]) << 24 | unpack(a[1]), snap(rmw), false};
        const uint8_t* f = host_at(q.p + 16);
        q.tex = f && (uint32_t{f[0]} << 24 | f[1] << 16 | f[2] << 8 | f[3]) == kTexFmt;
        tex_pending += q.tex;
        dma_queue.push_back(q);
    }

    // One descriptor: board rectangle, host rows from page entries in 16 KiB blocks, the board skipping the host gap
    // after each row within an entry
    void run_desc(const Dma& q) {
        ++descs;
        uint32_t w[kDescBytes / 4];
        for (uint32_t i = 0; i < kDescBytes / 4; ++i) {
            const uint8_t* b = host_at(q.p + 4 * i);
            if (!b) return fail("descriptor at %llx outside the host pages", static_cast<unsigned long long>(q.p));
            w[i] = uint32_t{b[0]} << 24 | b[1] << 16 | b[2] << 8 | b[3];
        }
        const uint32_t base = w[0], x = w[1] & 0xffff, y = w[1] >> 16, pitch16 = w[2], cols = w[3] & 0xffff, rows = w[3] >> 16;
        const uint32_t fmt = w[4], gap = w[5], rowbytes = w[6], dir = w[7];
        const uint32_t cls = dir >> 24;
        if (q.tex) --tex_pending;
        // pixel(c, r, host bytes) of each pixel in host order
        std::function<void(uint32_t, uint32_t, uint8_t* const*)> pixel;
        uint32_t cpp = 4;
        if (base == kGlDrawBuf || base == kGlReadBuf) {
            if (!gl_desc(q.s, base, x, y, pitch16, cols, rows, fmt, dir, cpp, pixel)) return;
        } else if (fmt == kTexFmt && cls == 0x32) {
            if (!tex_desc(q.s, base, x, y, pitch16, cols, rows, dir, pixel)) return;
        } else {
            int order = -1; // 0 X, B, G, R; 1 R, G, B, A; 2 B, G, R, A
            if (cls == 0x32 && fmt == kXimgFmt8) order = (dir & 0xff) == 0x4c ? 0 : (dir & 0xff) == 0x4b ? 1 : (dir & 0xff) == 0x51 ? 2 : -1;
            else if (cls == 0x33 && (fmt & ~0xffffu) == (kXimgFmt8 & ~0xffffu))
                order = fmt == kXimgFmt8 && dir == kXimgToHost ? 0 : (fmt & 0xffff) == kRdRgba && (dir & 0xff) == 0x4b ? 1 : (fmt & 0xffff) == kRdBgra && (dir & 0xff) == 0x51 ? 2 : -1;
            if (order < 0 || (dir & 0x00ff0000) != 0x00010000 || (base >> 28) || q.s.rmw)
                return fail("descriptor words %x fmt %x dir %x row bytes %u width %u", base, fmt, dir, rowbytes, cols);
            pixel = [this, base, pitch16, x, y, cls, order](uint32_t c, uint32_t r, uint8_t* const* hb) {
                const size_t i = px(base, pitch16, x + c, y + r);
                if (cls == 0x32) {
                    const uint8_t p0 = *hb[0], p1 = *hb[1], p2 = *hb[2], p3 = *hb[3];
                    color[i] = order == 0 ? uint32_t{p0} << 24 | p1 << 16 | p2 << 8 | p3
                             : order == 1 ? uint32_t{p3} << 24 | p2 << 16 | p1 << 8 | p0
                                          : uint32_t{p3} << 24 | p0 << 16 | p1 << 8 | p2;
                    return;
                }
                const uint32_t v = color[i], R = v & 0xff, G = v >> 8 & 0xff, B = v >> 16 & 0xff, A = v >> 24;
                const uint32_t o[4] = {order == 0 ? A : order == 1 ? R : B, order == 0 ? B : G, order == 0 ? G : order == 1 ? B : R, order == 0 ? R : A};
                for (uint32_t k = 0; k < 4; ++k) *hb[k] = static_cast<uint8_t>(o[k]);
            };
        }
        if (rowbytes != cols * cpp || !rows || !cols) return fail("descriptor of %u bytes per row for %u pixels of %u bytes", rowbytes, cols, cpp);
        uint32_t e = 0, left = 0, block = 0;
        uint64_t a = 0;
        auto next_entry = [&]() {
            if (e == kDescPages) return false;
            const uint32_t hi = w[8 + 2 * e], lo = w[9 + 2 * e];
            a = uint64_t{hi} << 16 | lo >> 16, left = lo & 0xffff, block = static_cast<uint32_t>(a / kSpanMax);
            ++e;
            return left != 0;
        };
        if (!next_entry()) return fail("descriptor without page entries");
        uint8_t* hb[16];
        for (uint32_t r = 0; r < rows; ++r) {
            for (uint32_t c = 0; c < cols; ++c) {
                for (uint32_t k = 0; k < cpp; ++k) {
                    if (!left && !next_entry()) return fail("page entries shorter than the rows");
                    if (a / kSpanMax != block) return fail("page entry across a 16 KiB block");
                    hb[k] = host_at(a);
                    if (!hb[k]) return fail("DMA at %llx outside the host pages", static_cast<unsigned long long>(a));
                    ++a, --left;
                }
                pixel(c, r, hb);
            }
            if (left) a += gap;
        }
        if (left || (e < kDescPages && (w[9 + 2 * e] & 0xffff))) fail("page entries longer than the rows");
        dma_bytes += uint64_t{rows} * rowbytes;
    }

    Snap snap(bool rmw) const {
        Snap n;
        n.sel_d = sel_d, n.sel_r = sel_r, n.sel_m = sel_m, n.section = ge_section, n.pixmode = pixmode, n.pixfmt = pixfmt, n.enables = enables;
        n.enables2 = enables2, n.masks = masks, n.depthfunc = depthfunc, n.stencil = stencil, n.rmw = rmw;
        std::copy(buf, buf + 4, n.buf), std::copy(scissor, scissor + 2, n.scissor);
        n.rect[0] = pix_rect[4], n.rect[1] = pix_rect[5], n.rect[2] = pix_rect[7], n.rect[3] = pix_rect[8];
        return n;
    }

    // emu_gl.h
    bool ge_record(uint32_t w);
    bool gl_execute(uint32_t h, const uint32_t* a);
    bool gl_desc(const Snap& s, uint32_t code, uint32_t x, uint32_t y, uint32_t pitch16, uint32_t cols, uint32_t rows, uint32_t fmt, uint32_t dir, uint32_t& cpp,
                 std::function<void(uint32_t, uint32_t, uint8_t* const*)>& pixel);
    bool tex_desc(const Snap& s, uint32_t base, uint32_t x, uint32_t y, uint32_t pitch16, uint32_t cols, uint32_t rows, uint32_t dir,
                  std::function<void(uint32_t, uint32_t, uint8_t* const*)>& pixel);
    void gl_triangles();
    void gl_clear();
    uint32_t& tex_word(uint64_t byte);

    bool in_clip(int32_t x, int32_t y) const {
        for (uint32_t s = 0; s < 4; ++s) {
            const uint32_t a = slots[2 * s], b = slots[2 * s + 1];
            if (x >= static_cast<int32_t>(a >> 12) && x <= static_cast<int32_t>(b >> 12) && y >= static_cast<int32_t>(a & 0xfff) && y <= static_cast<int32_t>(b & 0xfff)) return true;
        }
        return false;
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

    // 12-bit channel masks of 0x11023 as 8-bit masks of the colour word
    uint32_t write_mask() const {
        auto m8 = [](uint32_t v12) { return v12 >> 4 & 0xff; };
        return m8(pmask[0] >> 12) | m8(pmask[0] & 0xfff) << 8 | m8(pmask[1] >> 12) << 16 | m8(pmask[1] & 0xfff) << 24;
    }

    bool stipple_bit(uint32_t c, uint32_t r) const {
        switch (stip_ctl & 3) {
        case 0: return stip[r % 32] >> (31 - c % 32) & 1;
        case 1: return stip[2 * (r % 16) + c % 64 / 32] >> (31 - c % 32) & 1;
        default: return stip[r % 64 >> 1] >> ((r & 1 ? 15 : 31) - c % 16) & 1;
        }
    }

    // X rectangles: QUADS of four Vertex2i in the traced corner order
    void end_prim() {
        if (prim != kPrimQuads || verts.size() != 8) return fail("primitive %u with %zu vertices", prim, verts.size() / 2);
        const int32_t* v = verts.data();
        if (v[0] != v[2] || v[3] != v[5] || v[4] != v[6] || v[7] != v[1]) return fail("QUADS vertices not in the traced rectangle order");
        const Quad q{std::min(v[0], v[4]), std::min(v[1], v[3]), std::max(v[0], v[4]), std::max(v[1], v[3])};
        if (!selected || !have_buf) return fail("rectangle without select and drawable");
        ++quads;
        const uint32_t w2 = buf[2];
        if ((w2 & 0xffff) == 0x0080) { // the overlay layer of the DID clear
            ovl_did = cindex >> 3, ovl_px += uint64_t(q.x1 - q.x0) * (q.y1 - q.y0), ovl_quads.push_back(q);
            return;
        }
        if ((w2 & ~kBufNoDstRead) != kBufFmt8) return fail("drawable word %x", w2);
        const bool stipple = enables & 0x10, opaque = stipple && (stip_ctl & 0x10) && (enables & 0x20000);
        const bool reads = (alu != 0 && alu != 3 && alu != 12 && alu != 15) || (enables & 0x20000) || stipple;
        if ((w2 & kBufNoDstRead) && reads) return fail("drawable without destination reads for logic op %u, enables %x", alu, enables);
        if (stipple) ++stipples;
        const uint32_t mask = write_mask();
        auto c8 = [](uint32_t v12) { return v12 >> 4 & 0xff; };
        const uint32_t bg = c8(blend[1] >> 12) | c8(blend[1] & 0xfff) << 8 | c8(blend[2] >> 12) << 16 | c8(blend[2] & 0xfff) << 24;
        const int32_t ox = stip_ctl & 4 ? q.x0 : 0, oy = stip_ctl & 4 ? q.y0 : 0;
        for (int32_t y = q.y0; y < q.y1; ++y)
            for (int32_t x = q.x0; x < q.x1; ++x) {
                if (x < 0 || y < 0 || !in_clip(x, y)) continue;
                uint32_t s = src_color;
                if (stipple && !stipple_bit(static_cast<uint32_t>(x - ox), static_cast<uint32_t>(y - oy))) {
                    if (!opaque) continue;
                    s = bg;
                }
                uint32_t& d = color[px(buf[0], buf[1], static_cast<uint32_t>(x), static_cast<uint32_t>(y))];
                d = (logic(alu, s, d) & mask) | (d & ~mask);
            }
        ++draw_gen;
    }

    // 0x2031: src base, sy << 16 | sx, w2 | dst pitch16 << 16 | src pitch16, h << 16 | w, w4, dst base, dy << 16 | dx,
    // w7 | direction; copied in the order the direction bits give
    void copy(const uint32_t* a) {
        const uint32_t sb = a[0], sx = a[1] & 0xffff, sy = a[1] >> 16, sp = a[2] & 0x1fff, dp = a[2] >> 16 & 0x1fff;
        const uint32_t w = a[3] & 0xffff, h = a[3] >> 16, db = a[5], dx = a[6] & 0xffff, dy = a[6] >> 16, dir = a[7];
        if ((a[2] & 0xe000e000u) != kCopyW2 || a[4] != kCopyFmt8 || (dir & ~(kCopyRightLeft | kCopyBottomUp)) != kCopyDir8 || !w || !h)
            return fail("copy words %x %x %x", a[2], a[4], dir);
        if ((dir & (kCopyRightLeft | kCopyBottomUp)) && sb != db) fail("copy direction between two objects");
        if (buzz_a1() && h > ((dx & 63) + w < 64 ? 6u : 3u)) fail("copy of %u rows on Buzz A minor 1", h);
        ++copies;
        const bool bu = dir & kCopyBottomUp, rl = dir & kCopyRightLeft;
        for (uint32_t j = 0; j < h; ++j) {
            const uint32_t r = bu ? h - 1 - j : j;
            for (uint32_t k = 0; k < w; ++k) {
                const uint32_t c = rl ? w - 1 - k : k;
                color[px(db, dp, dx + c, dy + r)] = color[px(sb, sp, sx + c, sy + r)];
            }
        }
        ++draw_gen;
    }

    uint32_t pixel(uint32_t base, uint32_t pitch16, uint32_t x, uint32_t y) { return color[px(base, pitch16, x, y)]; }
};

} // namespace emu

#include "drivers/sgi-vpro/test/emu_gl.h"
