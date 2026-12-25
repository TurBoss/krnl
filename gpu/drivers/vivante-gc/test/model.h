// Model of a Vivante GC core for host tests: bus memory, host registers, front end, MMU, resolve engine and tile status
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// Written from the rnndb headers and the etnaviv documentation, not from the driver's encoders: register numbers
// are spelled out here once more.
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "drivers/vivante-gc/test/gc_sim.h"

namespace gcm {

constexpr uint32_t kPg = 4096;

// Shader cores and pipe of the modelled chip, set by the test from the identity it gives the driver
struct Core3d {
    gcsim::Config sh;              // instruction set of the shader cores
    int halti = -1;
    uint32_t streams = 1;          // vertex streams
    uint32_t instructions = 256;   // above 256: unified instruction states (0xc000) with VS/PS ranges
    bool icache = false;           // INSTRUCTION_CACHE cores: NEWRANGE states
    bool pipe_addr = true;         // PE_PIPE_COLOR/DEPTH_ADDR (HALTI0 and later), else PE_COLOR/DEPTH_ADDR
    uint32_t ps_units = 8, vs_units = 4, vs_unit_base = 8; // TE units of the stages
    bool npot = true, dxt = false, tex_halign = false, super_tex = false; // NON_POWER_OF_TWO, DXT, TEXTURE_HALIGN, SUPERTILED_TEXTURE
    bool wide_line = false, line_loop = false; // WIDE_LINE without WIDELINE_TRIANGLE_EMU, LINE_LOOP
    bool seamless = false;         // SEAMLESS_CUBE_MAP
    uint32_t rts = 1;              // render targets: 4 (PE_RT_*_4 states) or 8 (PE_RT_*_8 states)
};
namespace m3 {
// Registers of a TE unit (M state_3d.xml TE_SAMPLER / NTE_SAMPLER)
struct TeRegs {
    uint32_t config0, size, log_size, lod, config3d, config1, linear_stride, baselod;
    uint32_t addr[14];
};
struct Vert {
    float pos[4] = {};    // clip position
    float var[16][4] = {}; // varyings
    float psize = 1.0f;    // VS point size output, with PA_CONFIG POINT_SIZE_ENABLE
};
} // namespace m3

// Bus memory of the SoC in pages, created on first touch, little-endian words; host buffers can be attached at a bus
// address, so that the driver's CPU view and the model share them
struct Memory {
    std::map<uint64_t, std::vector<uint8_t>> pages;
    std::map<uint64_t, std::pair<uint8_t*, uint64_t>> ext; // bus address -> host bytes, size
    void attach(uint64_t bus, uint8_t* host, uint64_t n) { ext[bus] = {host, n}; }
    void detach(uint64_t bus) { ext.erase(bus); }
    uint8_t* at(uint64_t bus) {
        if (auto it = ext.upper_bound(bus); it != ext.begin() && bus - (--it)->first < it->second.second)
            return it->second.first + (bus - it->first);
        auto& p = pages[bus / kPg];
        if (p.empty()) p.assign(kPg, 0);
        return p.data() + bus % kPg;
    }
    uint32_t rd32(uint64_t bus) {
        const uint8_t* p = at(bus);
        return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24;
    }
    void wr32(uint64_t bus, uint32_t v) {
        uint8_t* p = at(bus);
        p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24;
    }
    // Host memory the test hands to the driver as "DMA" memory: its address is its bus address
    void place(uint64_t bus, const void* src, size_t n) {
        for (size_t i = 0; i < n; ++i) *at(bus + i) = static_cast<const uint8_t*>(src)[i];
    }
};

// Pixel address in the four layouts (etna_viv doc/hardware.md: supertile address bits interleave x and y)
struct Layout {
    bool tiled = false, super = false, multi = false;
    uint32_t stride = 0, cpp = 4; // bytes of one pixel row
    uint64_t base0 = 0, base1 = 0;
    uint64_t addr(uint32_t x, uint32_t y) const {
        uint64_t base = base0;
        if (multi) {
            // Tile rows alternate between the two halves (UNVERIFIED on hardware)
            if (y & 4u) base = base1;
            y = (y >> 3) * 4 + (y & 3u);
        }
        if (!tiled) return base + uint64_t{y} * stride + uint64_t{x} * cpp;
        if (!super) return base + uint64_t{y / 4} * stride * 4 + (uint64_t{x / 4} * 16 + (y % 4) * 4 + x % 4) * cpp;
        const uint32_t lx = x % 64, ly = y % 64;
        const uint32_t bits = (lx & 3u) | (ly & 3u) << 2 | (lx >> 2 & 1u) << 4 | (ly >> 2 & 3u) << 5 | (lx >> 3 & 7u) << 7 |
                              (ly >> 4 & 3u) << 10;
        return base + uint64_t{y / 64} * stride * 64 + uint64_t{x / 64} * 4096 * cpp + uint64_t{bits} * cpp;
    }
};

struct Gpu {
    Memory mem;
    // Identity registers the core reports
    std::map<uint32_t, uint32_t> id_regs;
    uint32_t mmu_version = 1, pixel_pipes = 1, ts_bits = 2;
    bool single_buffer = false;

    // Host registers and states (the state space is written by LOAD_STATE, index = address / 4)
    std::map<uint32_t, uint32_t> regs;
    std::vector<uint32_t> state = std::vector<uint32_t>(0x10000, 0);
    uint32_t intr = 0;     // pending interrupt bits, cleared by reading INTR_ACKNOWLEDGE
    bool fe_on = false;
    uint64_t fe_pc = 0;    // GPU address of the next command
    bool mmu2_on = false;
    uint32_t mtlb = 0, safe = 0;
    uint32_t tlb_flushes = 0, rs_runs = 0, events = 0;
    std::vector<std::string> errors;
    uint64_t steps = 0;

    void error(const std::string& e) {
        if (errors.size() < 16) errors.push_back(e);
    }

    // MMIO of the driver
    uint32_t rd(uint32_t r) {
        if (auto it = id_regs.find(r); it != id_regs.end()) return it->second;
        if (r == 0x0010) { const uint32_t v = intr; intr = 0; return v; }
        if (r == 0x0004) return fe_on && !idle() ? 0x7ffffffeu : 0x7fffffffu;
        if (r == 0x0000) return (regs[0] & ~0x30000u) | 0x30000u; // 3D and 2D idle
        if (r == 0x018c) return mmu2_on ? 1u : 0u;
        if (r == 0x0664) return static_cast<uint32_t>(fe_pc);
        auto it = regs.find(r);
        return it == regs.end() ? 0 : it->second;
    }
    void wr(uint32_t r, uint32_t v) {
        regs[r] = v;
        if (r == 0x0658 && (v & 0x10000u)) fe_on = true, fe_pc = regs[0x0654], waiting = false, run();
        if (r == 0x018c && (v & 1u)) mmu2_on = true;
    }

    // GPU address to bus address, false on a fault
    bool translate(uint64_t va, uint64_t& bus, bool write) {
        if (mmu_version == 1) {
            if (va < 0x80000000u) return bus = va + regs[0x041c], true; // linear window (FE base)
            const uint64_t i = (va - 0x80000000u) / kPg;
            bus = mem.rd32(regs[0x0400] + i * 4) + va % kPg;
            return true;
        }
        if (!mmu2_on) return bus = va, true;
        const uint32_t m = mem.rd32(mtlb + (va >> 22) * 4);
        if (!(m & 1u)) return error("MMU: no slave table for " + hex(va)), false;
        const uint32_t e = mem.rd32((m & ~0xfffu) + (va >> 12 & 1023u) * 4);
        if (!(e & 1u)) return error("MMU: page not present " + hex(va)), false;
        if (write && !(e & 4u)) return error("MMU: write to read-only " + hex(va)), false;
        bus = (e & 0xfffff000u) | uint64_t{e >> 4 & 0xffu} << 32 | va % kPg;
        return true;
    }
    uint32_t vrd32(uint64_t va) {
        uint64_t b = 0;
        return translate(va, b, false) ? mem.rd32(b) : 0;
    }
    void vwr32(uint64_t va, uint32_t v) {
        uint64_t b = 0;
        if (translate(va, b, true)) mem.wr32(b, v);
    }
    void vrd(uint64_t va, uint8_t* p, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
            uint64_t b = 0;
            p[i] = translate(va + i, b, false) ? *mem.at(b) : 0;
        }
    }
    void vwr(uint64_t va, const uint8_t* p, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
            uint64_t b = 0;
            if (translate(va + i, b, true)) *mem.at(b) = p[i];
        }
    }

    // The FE runs until it loops idle on a WAIT/LINK pair, ends, or has run too long
    bool waiting = false;
    uint64_t wait_at = 0;
    bool idle() const { return !fe_on || waiting; }
    void run(uint32_t limit = 1000000) {
        uint32_t n = 0;
        waiting = false;
        while (fe_on && n++ < limit) {
            const uint64_t pc = fe_pc;
            if (pc & 7u) return error("FE: command not on a 64-bit word at " + hex(pc));
            const uint32_t h = vrd32(pc), op = h >> 27;
            ++steps;
            switch (op) {
            case 1: { // LOAD_STATE
                uint32_t count = h >> 16 & 0x3ffu;
                if (!count) count = 1024;
                const uint32_t idx = h & 0xffffu;
                for (uint32_t i = 0; i < count; ++i) load(idx + i, vrd32(pc + 4 + i * 4));
                fe_pc = pc + ((1 + count + 1) & ~1u) * 4;
                break;
            }
            case 2: // END
                if (h & 0x100u) raise(h & 0x1fu);
                fe_on = false;
                return;
            case 3: fe_pc = pc + 8; break;
            case 5: case 6: draw(pc, op == 6); fe_pc = pc + (op == 6 ? 24 : 16); break;
            case 12: draw_instanced(pc); fe_pc = pc + 16; break;
            case 7: // WAIT: an idle loop when the LINK behind jumps back here
                if ((vrd32(pc + 8) >> 27) == 8 && vrd32(pc + 12) == pc) {
                    waiting = true, wait_at = pc;
                    return;
                }
                fe_pc = pc + 8;
                break;
            case 8: fe_pc = vrd32(pc + 4); break;
            case 9: { // STALL: all work is done in order here; the token has to match the semaphore
                const uint32_t tok = vrd32(pc + 4);
                if (tok != state[0x3808 / 4]) error("FE: STALL token " + hex(tok) + " without its semaphore");
                fe_pc = pc + 8;
                break;
            }
            default: error("FE: unknown opcode " + std::to_string(op) + " at " + hex(pc)), fe_on = false; return;
            }
        }
        if (n >= limit) error("FE: runaway command stream");
    }
    // A submit patched the WAIT the FE loops on
    void kick() {
        if (waiting) fe_pc = wait_at, run();
    }

    void raise(uint32_t ev) { intr |= 1u << ev, ++events; }

    void load(uint32_t idx, uint32_t v) {
        const uint32_t reg = idx * 4;
        masked_load(reg, v);
        switch (reg) {
        case 0x3804: // GL_EVENT from the PE: everything before is done in this model
            if (!(v & 0x60u)) error("event without a source");
            raise(v & 0x1fu);
            break;
        case 0x3810: ++tlb_flushes; break;
        case 0x3824: case 0x3830: error("occlusion query state " + hex(reg) + " is not modelled"); break;
        case 0x380c:
            if (v & 4u) tex_flushed_ps = true;
            if (v & 16u) tex_flushed_vs = true;
            break;
        case 0x0184: // MMUv2 configuration: master table address, or a flush with the mode mask
            if (v & 0x10u) ++tlb_flushes;
            if (!(v & 0x8u)) mtlb = v & 0xfffffc00u;
            else if ((v & 0xfffffc00u) && (v & 0xfffffc00u) != mtlb) error("MMUv2 flush with another master table");
            break;
        case 0x0180: safe = v; break;
        case 0x1600: if (v == 0xbeebbeebu) resolve(); else error("RS kicker value " + hex(v)); break;
        default: break;
        }
    }
    uint32_t st(uint32_t reg) const { return state[reg / 4]; }

    // Resolve engine (Mesa state_3d.xml.h RS_*): copies and clears between layouts, through the source's tile status
    Layout rs_layout(bool source, uint32_t pipe_base0, uint32_t pipe_base1) const {
        const uint32_t cfg = st(0x1604), stride = st(source ? 0x160c : 0x1614);
        Layout l;
        l.tiled = cfg & (source ? 0x80u : 0x4000u);
        l.super = stride & 0x80000000u, l.multi = stride & 0x40000000u;
        l.stride = (stride & 0x3ffffu) >> (l.tiled ? 2 : 0);
        l.base0 = pipe_base0, l.base1 = pipe_base1;
        return l;
    }
    static uint32_t rs_cpp(uint32_t fmt) { return fmt <= 0x04 || fmt == 0x07 || fmt == 0x18 ? 2 : fmt == 0x15 ? 8 : 4; }
    void resolve() {
        ++rs_runs;
        const uint32_t cfg = st(0x1604), win = st(0x1620);
        const uint32_t w = win & 0xffffu, h = win >> 16;
        const uint32_t sfmt = cfg & 0x1fu, dfmt = cfg >> 8 & 0x1fu;
        if (w % 16 || h % 4 || !w || !h) error("RS window " + std::to_string(w) + "x" + std::to_string(h));
        const bool pipes = pixel_pipes > 1 || new_baseaddr;
        const uint32_t clear = st(0x163c) >> 16 & 3u;
        // DOWNSAMPLE_X / _Y: each destination pixel the average of 2x1 or 2x2 source pixels (rounding UNVERIFIED)
        const uint32_t dx = cfg & 0x20u ? 2 : 1, dy = cfg & 0x40u ? 2 : 1;
        if (dx * dy > 1 && (clear || sfmt != dfmt || w % (16 * dx) || h % (4 * dy))) error("RS downsampling of this copy");
        Layout s = rs_layout(true, pipes ? st(0x16c0) : st(0x1608), st(0x16c4));
        Layout d = rs_layout(false, pipes ? st(0x16e0) : st(0x1610), st(0x16e4));
        s.cpp = rs_cpp(sfmt), d.cpp = rs_cpp(dfmt);
        if (!clear && s.cpp != d.cpp) error("RS formats of other sizes");
        if (w / dx > d.stride / d.cpp || (!clear && w > s.stride / s.cpp)) error("RS window wider than a row");
        const bool ts_on = !clear && (st(0x1654) & 2u);
        // Byte lanes of a clear: bit (address & 15) of the mask (UNVERIFIED; Mesa clears D24S8 depth with 0xeeee)
        const uint32_t lanes = st(0x163c) & 0xffffu;
        const uint64_t fill = st(0x1640) | uint64_t{st(0x1644)} << 32;
        const uint32_t npipes = pixel_pipes > 1 && !single_buffer ? 2 : 1;
        for (uint32_t p = 0; p < npipes; ++p) {
            const uint32_t off = pipes ? st(0x1700 + 4 * p) : 0, ox = off & 0xffffu, oy = off >> 16;
            if (p && !off) continue; // one window for both pipes
            if (dx * dy > 1) {
                for (uint32_t y = 0; y < h / dy; ++y)
                    for (uint32_t x = 0; x < w / dx; ++x) {
                        uint8_t pix[4][8] = {};
                        for (uint32_t k = 0; k < dx * dy; ++k) {
                            const uint32_t px = (x + ox / dx) * dx + k % dx, py = (y + oy / dy) * dy + k / dx;
                            vrd(s.addr(px, py), pix[k], s.cpp);
                            if (ts_on) ts_read(s.addr(px, py), pix[k], s.cpp);
                        }
                        uint8_t out[8] = {};
                        rs_average(sfmt, pix, dx * dy, out);
                        vwr(d.addr(x + ox / dx, y + oy / dy), out, d.cpp);
                    }
                continue;
            }
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const uint32_t px = x + ox, py = y + oy;
                    uint8_t pix[8] = {};
                    if (clear) {
                        for (uint32_t b = 0; b < d.cpp; ++b) pix[b] = fill >> (8 * (b % 8)) & 0xffu;
                    } else {
                        vrd(s.addr(px, py), pix, s.cpp);
                        if (ts_on) ts_read(s.addr(px, py), pix, s.cpp);
                        if (cfg & 0x20000000u) error("RS swap is not modelled");
                    }
                    const uint64_t at = d.addr(px, py);
                    for (uint32_t b = 0; b < d.cpp; ++b)
                        if (!clear || (lanes >> ((at + b) & 15u) & 1u)) vwr(at + b, pix + b, 1);
                }
        }
    }
    // Components of the RS colour formats (state_3d.xml RS_FORMAT), averaged with rounding to nearest
    void rs_average(uint32_t fmt, const uint8_t (*pix)[8], uint32_t n, uint8_t* out) {
        static const uint8_t k16[5][4] = {{4, 4, 4, 4}, {4, 4, 4, 4}, {5, 5, 5, 1}, {5, 5, 5, 1}, {5, 6, 5, 0}};
        const bool wide = fmt == 0x05 || fmt == 0x06;
        if (!wide && fmt > 0x04) return error("RS downsampling of format " + std::to_string(fmt));
        const uint8_t* bits = wide ? nullptr : k16[fmt];
        uint32_t res = 0;
        for (uint32_t c = 0, sh = 0; c < 4; sh += wide ? 8 : bits[c], ++c) {
            const uint32_t nb = wide ? 8 : bits[c], mx = (1u << nb) - 1u;
            uint32_t sum = 0;
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t v = wide ? pix[i][0] | pix[i][1] << 8 | pix[i][2] << 16 | uint32_t{pix[i][3]} << 24 : pix[i][0] | pix[i][1] << 8;
                sum += v >> sh & mx;
            }
            res |= ((sum + n / 2) / n & mx) << sh;
        }
        for (uint32_t b = 0; b < (wide ? 4u : 2u); ++b) out[b] = static_cast<uint8_t>(res >> (8 * b));
    }
    bool new_baseaddr = false;
    // Tile status of 64-byte tiles: the cleared state reads the clear value, any other state the memory (UNVERIFIED
    // which other states exist; 2 bits: 01 cleared, 4 bits: 0001 cleared, as Mesa's clear values say)
    void ts_read(uint64_t addr, uint8_t* pix, uint32_t cpp) {
        const uint64_t off = addr - st(0x165c), tile = off / 64;
        const uint32_t per = 8 / ts_bits;
        const uint32_t byte = vrd8(st(0x1658) + tile / per), s = byte >> (tile % per * ts_bits) & ((1u << ts_bits) - 1u);
        if (s != 1u) return;
        const uint64_t v = st(0x1660) | uint64_t{st(0x16bc)} << 32;
        for (uint32_t b = 0; b < cpp; ++b) pix[b] = v >> (8 * ((addr + b) % (cpp == 8 ? 8 : 4))) & 0xffu;
    }
    uint32_t vrd8(uint64_t va) {
        uint8_t b = 0;
        vrd(va, &b, 1);
        return b;
    }

    // 3D pipe (model3d.h)
    Core3d core;
    uint32_t draws = 0, instanced = 0, instances = 0, triangles = 0, lines = 0, points = 0, fragments = 0;
    struct Frag {
        int32_t x = 0, y = 0;
        float x_c = 0, y_c = 0, z = 0;
        double zd = 0; // depth for the PE; summed in double, so it does not depend on the vertex rotation
        double bary[3] = {};
        uint32_t smask = 0;  // multisampling: the covered samples
        double szd[4] = {};  // and their depth
    };
    uint32_t ms_samples = 1; // of the primitive being drawn
    uint32_t ps_clobbered = 0; // PS_INPUT_COUNT and PS_TEMP_REGISTER_CONTROL to write again
    void masked_load(uint32_t reg, uint32_t v);
    bool fetch(uint32_t vertex, float in[16][4]);
    void shader_code(bool ps, std::vector<uint32_t>& code, std::vector<uint32_t>& uni, uint32_t& temps);
    Layout pe_layout(bool depth, uint32_t cpp, uint32_t rt = 0) const;
    void pe_ts_touch(bool depth, uint64_t addr, bool write);
    void draw(uint64_t pc, bool indexed);
    void draw_instanced(uint64_t pc);
    void draw_prims(uint32_t prim, uint32_t start, uint32_t count, uint32_t offset, bool indexed, uint32_t ninst);
    uint32_t instance = 0; // of the draw, for streams with a divisor
    bool te_regs(uint32_t unit, m3::TeRegs& r) const;
    void texture(const gcsim::TexReq& q, uint32_t out[4][gcsim::kLanes], bool ps);
    // LOAD of the shaders: a dword through the MMU
    bool shader_load(uint32_t va, uint32_t& out) {
        uint64_t b;
        if (!translate(va, b, false)) return false;
        out = mem.rd32(b);
        return true;
    }
    // Texture caches flushed since the last draw (flushed), and so before this one (ok)
    bool tex_flushed_ps = false, tex_flushed_vs = false, tex_ok_ps = false, tex_ok_vs = false;
    uint64_t texels = 0;
    void triangle(const m3::Vert& a, const m3::Vert& b, const m3::Vert& c, const m3::Vert& prov);
    void setup(const m3::Vert& a, const m3::Vert& b, const m3::Vert& c, const m3::Vert& prov);
    void line(const m3::Vert& a, const m3::Vert& b, const m3::Vert& prov);
    void point(const m3::Vert& v);
    enum class Kind : uint8_t { kTri, kLine, kPoint };
    // Edge functions on 1/16 pixel positions; lines and points are not culled and count as front (CW) faces
    void raster(const m3::Vert* const* v, const int64_t* X, const int64_t* Y, const float* wz, const float* iw,
                const m3::Vert& prov, Kind kind, int64_t sx = 0, int64_t sy = 0);
    bool window(const m3::Vert& v, float& wx, float& wy, float& wz, float& iw) const;
    float pt_x = 0, pt_y = 0, pt_size = 0; // the point being drawn, for POINTCOORD varying components
    Kind kind = Kind::kTri;
    void quad(Frag* f, uint32_t cover, const m3::Vert* const* v, const float* iw, const m3::Vert& prov, bool cw);
    void pe(const Frag& f, const float (*col)[4], uint32_t nrt, const bool* sat, bool cw);
    std::vector<uint32_t> ps_code, ps_uni;
    uint32_t ps_temps = 0, ps_cache_draw = ~0u;

    static std::string hex(uint64_t v) {
        char b[24];
        snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
        return b;
    }
};

} // namespace gcm

#include "drivers/vivante-gc/test/model3d.h"
#include "drivers/vivante-gc/test/model_tex.h"
