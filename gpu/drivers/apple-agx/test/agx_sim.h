// Apple AGX (G13) instruction interpreter for host tests, written from the applegpu pseudocode
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// Decodes the encodings of github.com/dougallj/applegpu (applegpu.py, docs.html "Instructions", "Operands")
// independently of the driver's encoder. Fixed-function parts are models the test supplies: interpolation
// (iter / ldcf return the per-lane values in cf), texturing (a callback) and the tile buffer (raw words).
// Behaviour the documents leave open is chosen here and marked UNVERIFIED.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace agxsim {

constexpr uint32_t kMaxLanes = 32;

inline float f(uint32_t u) { float x; std::memcpy(&x, &u, 4); return x; }
inline uint32_t u(float x) { uint32_t v; std::memcpy(&v, &x, 4); return v; }

inline float ftz(float x) { return std::fpclassify(x) == FP_SUBNORMAL ? std::copysign(0.0f, x) : x; }

inline float half_to_float(uint16_t h) {
    const uint32_t s = h >> 15, e = (h >> 10) & 31u, m = h & 1023u;
    float v;
    if (e == 0) v = std::ldexp(static_cast<float>(m), -24);
    else if (e == 31) v = m ? NAN : INFINITY;
    else v = std::ldexp(static_cast<float>(m | 1024u), static_cast<int>(e) - 25);
    return s ? -v : v;
}

// Round to nearest even
inline uint16_t float_to_half(float x) {
    const uint32_t b = u(x), s = (b >> 16) & 0x8000u;
    if (std::isnan(x)) return static_cast<uint16_t>(s | 0x7e00u);
    const float a = std::fabs(x);
    if (a >= 65520.0f) return static_cast<uint16_t>(s | 0x7c00u);
    if (a < std::ldexp(1.0f, -14)) {
        const float q = std::nearbyint(a * std::ldexp(1.0f, 24));
        return static_cast<uint16_t>(s | static_cast<uint32_t>(q));
    }
    int e;
    const float fr = std::frexp(a, &e); // a = fr * 2^e, fr in [0.5, 1)
    uint32_t m = static_cast<uint32_t>(std::nearbyint(fr * 2048.0f)); // 11 bits
    if (m == 2048) m = 1024, ++e;
    const uint32_t he = static_cast<uint32_t>(e + 14);
    if (he >= 31) return static_cast<uint16_t>(s | 0x7c00u);
    return static_cast<uint16_t>(s | he << 10 | (m & 1023u));
}

// docs.html "Helper Pseudocode": decode_float_immediate
inline float decode_float_imm(uint32_t v) {
    const uint32_t e = (v >> 4) & 7u, fr = v & 15u;
    const double r = e == 0 ? fr / 64.0 : (16.0 + fr) * std::ldexp(1.0, static_cast<int>(e) - 7);
    return static_cast<float>(v & 0x80u ? -r : r);
}

struct TexCall {
    bool load = false;
    uint32_t dim = 0, texture = 0, sampler = 0, lod_mode = 0, mask = 0;
    uint32_t lane = 0;
    uint32_t coord[4] = {}; // 32-bit words; arrays: the layer is a 16-bit integer in coord[comps]
    uint32_t comps = 0;     // coordinate words before the layer
    bool array = false;
    float lod = 0;          // 16-bit float register of the register LOD forms
    uint16_t lod_raw = 0;   // the same register as an integer (texture_load)
    bool compare = false;
    uint32_t ref = 0;
    uint32_t sample = 0;    // multisampled dims: the 16-bit sample index after the coordinates
    float grad[7] = {};     // LOD modes 4 and 12: d/dx, d/dy per coordinate, then the minimum
    uint32_t ngrad = 0;
    bool has_offset = false;
    uint32_t offset = 0;    // 4-bit fields per coordinate
    uint32_t gather = 0;    // 0 none, 1 r, 3 g, 5 b, 7 a
    bool query_lod = false;
    bool coherent = false;  // q3 bit 43 of texture_load
};
using TexFn = std::function<void(const TexCall&, uint32_t out[4])>;

// image_write of one lane: PBE descriptor, dim, 32-bit coordinates (the layer is a 16-bit integer as in TexCall)
struct ImgWrite {
    uint32_t pbe = 0, dim = 0, lane = 0, lod = 0;
    uint32_t coord[3] = {};
    uint32_t data[4] = {};
};
using ImgWriteFn = std::function<void(const ImgWrite&)>;

// block_image_store of one lane's pixel: PBE descriptor, dim, format, tile byte offset, layer of array dims
struct BlockStore {
    uint32_t pbe = 0, dim = 0, fmt = 0, offset = 0, lane = 0, layer = 0;
    uint32_t coord = 0; // the coordinate half
};
using BlockStoreFn = std::function<void(const BlockStore&)>;

struct Machine {
    uint32_t lanes = 4;
    uint16_t r[256][kMaxLanes] = {};
    uint16_t ureg[512] = {};
    uint32_t exec = 0;
    // Device memory: buffers at their GPU addresses
    std::map<uint64_t, std::vector<uint8_t>> mem;
    // Interpolated values of each coefficient register, per lane
    std::vector<std::vector<uint32_t>> cf;
    // Coefficient triples ldcf returns for a coefficient register, per lane; others give (0, 0, value)
    std::map<uint32_t, std::vector<std::array<uint32_t, 3>>> coef;
    uint32_t sr_pos[2][kMaxLanes] = {}; // thread_position_in_grid x / y
    uint32_t backfacing[kMaxLanes] = {};
    // Fragment helper invocations: device stores of them are dropped (agx_nir_lower_frag_sidefx.c:67-71), atomics run
    bool helper[kMaxLanes] = {};
    bool write_before_test = false;
    ImgWriteFn img_write; // a lane wrote memory before its samples' depth/stencil tests
    BlockStoreFn block_store;
    TexFn tex;
    // Results
    std::map<uint32_t, uint32_t> vary[kMaxLanes];   // st_var index -> value
    std::map<uint32_t, uint32_t> tile[kMaxLanes];   // tile byte offset -> raw channel bits (tile_store), sample 0
    std::map<uint32_t, uint32_t> xtile[3][kMaxLanes]; // samples 1-3 of multisampled tiles
    uint32_t samples = 1;                           // samples per pixel of the tile buffer
    uint32_t killed_s[kMaxLanes] = {}, tested_s[kMaxLanes] = {}; // samples sample_mask killed or tested
    bool sm_used = false, tile_stored[kMaxLanes] = {};
    std::map<uint32_t, uint32_t> stack[kMaxLanes];  // thread-private stack: byte offset -> word
    int32_t stack_dwords = 0;                       // reserved by stack_adjust
    // Spill stacks in device memory (scratch.h): a SIMD group's first stack_adjust asks the core's helper program
    // for blocks (op 0 with the size class), stop gives them back (op 1). Each request runs the helper program on the
    // buffer header and lists in buf at va; the blocks lie in mem. Dword i of lane l is at block i / bd, offset
    // ((i % bd) * 32 + l) * 4 (UNVERIFIED).
    struct StackHw {
        const std::vector<uint8_t>* code = nullptr;
        uint64_t va = 0;
        std::vector<uint8_t> buf;
        uint32_t core = 0, bucket = 0, allocs = 0, frees = 0, nacks = 0;
        std::string err;
        std::map<size_t, std::array<uint8_t, 16>>* fields = nullptr; // decoded bits of the helper, when recording
    };
    std::optional<StackHw> stack_hw; // copied with the machine, as its memory
    bool stack_mapped = false;
    uint32_t stack_blocks[4] = {};
    // Helper programs: the stack block slots of stack_map / stack_unmap, doorbells rung, stopped at kDbNext (32)
    uint32_t stack_slots[4] = {};
    std::vector<uint32_t> doorbells;
    bool at_doorbell = false;
    uint32_t depth[kMaxLanes] = {};
    bool depth_written[kMaxLanes] = {};
    bool killed[kMaxLanes] = {};
    bool final_seen = false;
    std::string err;
    uint64_t steps = 0;
    std::map<size_t, size_t> insts; // offset and size of each instruction executed
    std::map<size_t, std::array<uint8_t, 16>> fields; // bits each executed instruction decoded as fields
    size_t skip_pc = SIZE_MAX; // probe: the instruction there decodes but leaves no effect
    bool record = true;        // fill insts and fields
    // Loads in flight: registers (halves) per wait slot that may not be read before a wait
    std::vector<uint32_t> pending[2];
    bool stores_pending[2] = {}; // per slot: stores and atomics without a return value, settled by a wait
    // Writes texture loads may not see yet: image_write until image_barrier_1 .. 4, atomics until memory_barrier
    // .. flush_memory_to_texture (agx_compile.c:1558-1579)
    bool pbe_dirty = false, atom_dirty = false, seen_mb = false, seen_ib1 = false;
    // Compute: special registers by number, threadgroup memory shared by the SIMD groups of a threadgroup, and
    // threadgroup_barrier returning to the caller (yield_at_barrier) to run the other SIMD groups up to it
    std::map<uint32_t, std::array<uint32_t, kMaxLanes>> srv;
    std::vector<uint8_t>* local = nullptr;
    bool yield_at_barrier = false, at_barrier = false;
    size_t resume_pc = 0;

    // State of one SIMD group of a threadgroup; the machine runs one at a time and keeps memory and results
    struct Group {
        uint32_t lanes = 0, exec = 0;
        std::vector<uint16_t> r;
        std::map<uint32_t, std::array<uint32_t, kMaxLanes>> srv;
        size_t resume_pc = 0;
        bool at_barrier = false;
        std::vector<uint32_t> pending[2];
        bool stores_pending[2] = {};
        std::map<uint32_t, uint32_t> stack[kMaxLanes];
        int32_t stack_dwords = 0;
        bool stack_mapped = false;
        uint32_t stack_blocks[4] = {};
    };
    void swap_group(Group& g) {
        if (g.r.size() != sizeof(r) / sizeof(r[0][0])) g.r.assign(sizeof(r) / sizeof(r[0][0]), 0);
        uint16_t* rf = &r[0][0];
        for (size_t i = 0; i < g.r.size(); ++i) std::swap(rf[i], g.r[i]);
        std::swap(lanes, g.lanes), std::swap(exec, g.exec), srv.swap(g.srv), std::swap(resume_pc, g.resume_pc);
        std::swap(at_barrier, g.at_barrier), std::swap(stack_dwords, g.stack_dwords), std::swap(stack_mapped, g.stack_mapped);
        for (uint32_t k = 0; k < 4; ++k) std::swap(stack_blocks[k], g.stack_blocks[k]);
        for (uint32_t k = 0; k < 2; ++k) pending[k].swap(g.pending[k]), std::swap(stores_pending[k], g.stores_pending[k]);
        for (uint32_t l = 0; l < kMaxLanes; ++l) stack[l].swap(g.stack[l]);
    }

    std::map<uint32_t, uint32_t>& tile_of(uint32_t l, uint32_t s) { return s ? xtile[(s - 1) % 3][l] : tile[l]; }
    const std::map<uint32_t, uint32_t>& tile_of(uint32_t l, uint32_t s) const { return s ? xtile[(s - 1) % 3][l] : tile[l]; }
    uint32_t all_samples() const { return (1u << samples) - 1u; }

    uint32_t g32(uint32_t h, uint32_t l) const { return r[h & 255][l] | static_cast<uint32_t>(r[(h + 1) & 255][l]) << 16; }
    void s32(uint32_t h, uint32_t l, uint32_t v) { r[h & 255][l] = static_cast<uint16_t>(v), r[(h + 1) & 255][l] = static_cast<uint16_t>(v >> 16); }
    uint32_t u32(uint32_t h) const { return ureg[h & 511] | static_cast<uint32_t>(ureg[(h + 1) & 511]) << 16; }
    uint64_t u64(uint32_t h) const { return u32(h) | static_cast<uint64_t>(u32(h + 2)) << 32; }

    void fail(const std::string& s) { if (err.empty()) err = s; }
    // Registers past r0 hold no defined value at entry: a fixed pattern instead of zeros (r0l, the mask stack, is 0)
    void garbage(uint32_t seed) {
        uint32_t x = seed * 2654435761u + 1;
        for (uint32_t h = 2; h < 256; ++h)
            for (uint32_t l = 0; l < kMaxLanes; ++l) x = x * 1664525u + 1013904223u, r[h][l] = static_cast<uint16_t>(x >> 16);
    }

    // Bits of the instruction word (up to 12 bytes); get() marks the bits as part of a documented field, peek() does not
    struct Bits {
        uint8_t b[16] = {};
        mutable uint8_t used[16] = {};
        uint64_t peek(uint32_t start, uint32_t size) const {
            uint64_t v = 0;
            for (uint32_t i = 0; i < size; ++i) v |= static_cast<uint64_t>(b[(start + i) >> 3] >> ((start + i) & 7) & 1u) << i;
            return v;
        }
        uint64_t get(uint32_t start, uint32_t size) const {
            for (uint32_t i = 0; i < size; ++i) used[(start + i) >> 3] |= static_cast<uint8_t>(1u << ((start + i) & 7));
            return peek(start, size);
        }
    };
    // Registers read with the discard hint lose their value after the instruction (docs.html "Register Cache")
    std::vector<std::pair<uint32_t, uint32_t>> discards, written;
    void zero(const Bits& w, uint32_t start, uint32_t size) {
        if (w.get(start, size)) fail("bits of a field documented as 0 set");
    }

    // Operand as read by one instruction
    struct Opd {
        enum K { kImm, kReg, kUreg, kBad } k = kBad;
        uint32_t half = 0, bits = 16, value = 0;
        bool sx = false;
        uint32_t mods = 0; // float: bit 0 abs, bit 1 neg
    };
    void check_pending(uint32_t half, uint32_t bits) {
        for (auto& p : pending)
            for (uint32_t h : p)
                if (h >= half && h < half + bits / 16) fail("register read before wait: half " + std::to_string(h));
    }
    uint64_t read(const Opd& o, uint32_t l) {
        if (o.k == Opd::kImm) return o.value;
        if (o.k == Opd::kUreg) return o.bits == 32 ? u32(o.half) : ureg[o.half & 511];
        if (o.k == Opd::kReg) {
            check_pending(o.half, o.bits);
            if (o.bits == 16) return r[o.half & 255][l];
            if (o.bits == 32) return g32(o.half, l);
            return g32(o.half, l) | static_cast<uint64_t>(g32(o.half + 2, l)) << 32;
        }
        fail("bad operand");
        return 0;
    }
    static int64_t sext(uint64_t v, uint32_t bits) { return bits >= 64 ? static_cast<int64_t>(v) : static_cast<int64_t>(v << (64 - bits)) >> (64 - bits); }

    // docs.html "ALUSrc"
    Opd alusrc(const Bits& w, uint32_t off, uint32_t ext, uint32_t max_size = 32) {
        Opd o;
        const uint32_t value = static_cast<uint32_t>(w.get(off, 6) | w.get(ext, 2) << 6), t = static_cast<uint32_t>(w.get(off + 6, 4));
        if (t == 0) { o.k = Opd::kImm, o.value = value, o.bits = 16; return o; }
        if (t >> 2 == 1) {
            o.k = Opd::kUreg, o.half = value | (t & 1u) << 8, o.bits = t & 2u ? 32 : 16;
            if (o.bits == 32 && (o.half & 1)) fail("odd 32-bit uniform");
            return o;
        }
        if ((t & 3u) == 0) { fail("undefined ALUSrc flags"); return o; }
        o.k = Opd::kReg, o.half = value;
        if (t >> 2 == 3 && max_size >= 64) o.bits = 64;
        else if (t >> 2 >= 2 && max_size >= 32) o.bits = 32;
        else o.bits = 16;
        if (o.bits > 16 && (value & 1)) fail("odd register pair");
        if ((t & 3u) == 3) discards.push_back({o.half, o.bits});
        return o;
    }
    // docs.html "CmpselSrc"
    Opd cmpselsrc(const Bits& w, uint32_t off, uint32_t ext, bool d32) {
        Opd o;
        const uint32_t value = static_cast<uint32_t>(w.get(off, 6) | w.get(ext, 2) << 6), t = static_cast<uint32_t>(w.get(off + 6, 3));
        if (t == 4) { o.k = Opd::kImm, o.value = value; return o; }
        if (t >> 1 == 3) { o.k = Opd::kUreg, o.half = value | (t & 1u) << 8, o.bits = d32 ? 32 : 16; return o; }
        if ((t & 3u) == 0 || t >> 2) { fail("undefined CmpselSrc flags"); return o; }
        o.k = Opd::kReg, o.half = value, o.bits = d32 ? 32 : 16;
        if (t == 3) discards.push_back({o.half, o.bits});
        return o;
    }
    // docs.html "ALUDst": returns the half and the size
    struct DstR { uint32_t half = 0, bits = 16; };
    DstR aludst(const Bits& w, uint32_t ext, uint32_t max_size = 32) {
        const uint32_t value = static_cast<uint32_t>(w.get(9, 6) | w.get(ext, 2) << 6), t = static_cast<uint32_t>(w.get(7, 2));
        DstR d;
        if ((t & 2u) && (value & 1u) && max_size >= 64) d.half = value - 1, d.bits = 64;
        else if ((t & 2u) && max_size >= 32) d.half = value & ~1u, d.bits = 32;
        else d.half = value, d.bits = 16;
        return d;
    }
    void write(const DstR& d, uint32_t l, uint64_t v) {
        written.push_back({d.half, d.bits});
        for (auto& p : pending)
            for (size_t i = 0; i < p.size(); ++i)
                if (p[i] >= d.half && p[i] < d.half + d.bits / 16) fail("register written before wait");
        if (d.bits == 16) r[d.half & 255][l] = static_cast<uint16_t>(v);
        else if (d.bits == 32) s32(d.half, l, static_cast<uint32_t>(v));
        else s32(d.half, l, static_cast<uint32_t>(v)), s32(d.half + 2, l, static_cast<uint32_t>(v >> 32));
    }

    // docs.html "FloatSrc": real value with modifiers
    float fread(const Opd& o, uint32_t l) {
        float x;
        if (o.k == Opd::kImm) x = decode_float_imm(o.value);
        else if (o.bits == 16) x = half_to_float(static_cast<uint16_t>(read(o, l)));
        else x = ftz(f(static_cast<uint32_t>(read(o, l))));
        if (o.mods & 1) x = std::fabs(x);
        if (o.mods & 2) x = -x;
        return x;
    }
    Opd floatsrc(const Bits& w, uint32_t off, uint32_t ext, uint32_t m) {
        Opd o = alusrc(w, off, ext);
        o.mods = static_cast<uint32_t>(w.get(m, 2));
        return o;
    }
    // docs.html "FloatDst": 32-bit rounds and flushes denormals; saturation is on the real value, NaN gives 0 (UNVERIFIED)
    void fwrite(const DstR& d, uint32_t l, float x, bool sat) {
        if (sat) x = std::isnan(x) || x <= 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
        if (d.bits == 16) write(d, l, float_to_half(x));
        else write(d, l, u(ftz(x)));
    }

    bool icompare(uint32_t cc, uint64_t a, uint32_t ab, uint64_t b, uint32_t bb) {
        bool r;
        if (cc & 4u) {
            const int64_t x = sext(a, ab), y = sext(b, bb);
            r = (cc & 3u) == 0 ? x == y : (cc & 3u) == 1 ? x < y : x > y;
        } else {
            r = (cc & 3u) == 0 ? a == b : (cc & 3u) == 1 ? a < b : a > b;
        }
        if ((cc & 3u) == 3) fail("undefined icond");
        return cc & 8u ? !r : r;
    }
    bool fcompare(uint32_t cc, float a, float b) {
        bool r = false;
        switch (cc & 7u) {
        case 0: r = a == b; break;
        case 1: r = a < b; break;
        case 2: r = a > b; break;
        default: fail("float condition without a consistent description"); break;
        }
        return cc & 8u ? !r : r;
    }

    // One request to the helper program, run from its start up to the doorbell asking for the next (helper.cl:21-40);
    // true when it answered with an ACK. Its stack slots carry blocks in and out.
    static bool helper_request(StackHw& hw, uint32_t op, uint32_t arg, uint32_t blocks[4], uint64_t steps = 1u << 16) {
        Machine h;
        h.lanes = 1, h.record = hw.fields != nullptr;
        h.garbage(0x5c);
        h.mem[hw.va] = std::move(hw.buf);
        h.srv[20][0] = hw.core, h.srv[146][0] = static_cast<uint32_t>(hw.va), h.srv[147][0] = static_cast<uint32_t>(hw.va >> 32);
        bool ok = h.run(*hw.code, steps) && h.at_doorbell;
        if (!ok) hw.err = h.err.empty() ? "helper exited" : h.err;
        else {
            h.at_doorbell = false, h.doorbells.clear();
            h.srv[144][0] = op, h.srv[146][0] = arg, h.srv[147][0] = 0;
            for (uint32_t k = 0; k < 4; ++k) h.stack_slots[k] = blocks[k];
            h.run(*hw.code, steps);
            ok = h.at_doorbell && h.err.empty() && h.doorbells.size() == 2 && h.doorbells[0] == 48;
            if (!ok) hw.err = !h.err.empty() ? h.err : !h.at_doorbell ? "helper exited" : h.doorbells.size() == 2 && h.doorbells[0] == 49 ? "nack" : "no answer";
            if (h.doorbells.size() == 2 && h.doorbells[0] == 49) ++hw.nacks;
            for (uint32_t k = 0; k < 4; ++k) blocks[k] = h.stack_slots[k];
        }
        hw.buf = std::move(h.mem[hw.va]);
        if (hw.fields)
            for (auto& [pc, f] : h.fields)
                for (size_t k = 0; k < 16; ++k) (*hw.fields)[pc][k] |= f[k];
        return ok;
    }

    // Device memory of stack byte a of lane l in the mapped blocks (StackHw)
    std::vector<uint8_t>* stack_mem(uint32_t a, uint32_t l, uint64_t& off) {
        uint32_t log4 = 0;
        while (log4 < 8 && (stack_blocks[0] >> (log4 + 1) & 1u)) ++log4;
        if (!(stack_blocks[0] & 1u)) { fail("stack block 0 without a size"); return nullptr; }
        const uint32_t bd = 8u << 2 * log4, i = a / 4, blk = i / bd;
        if (blk >= 4 || (blk && !(stack_blocks[blk] & 1u))) { fail("stack beyond the mapped blocks"); return nullptr; }
        const uint64_t base = static_cast<uint64_t>(stack_blocks[blk] & ~(blk ? 1u : (2u << log4) - 1u)) << 8;
        std::vector<uint8_t>* b = buffer_at(base + (uint64_t{i % bd} * 32 + l) * 4, 4, off);
        if (!b) fail("stack block outside buffers");
        return b;
    }

    std::vector<uint8_t>* buffer_at(uint64_t addr, uint64_t n, uint64_t& off) {
        auto it = mem.upper_bound(addr);
        if (it == mem.begin()) return nullptr;
        --it;
        if (addr < it->first || n > it->second.size() || addr - it->first > it->second.size() - n) return nullptr; // no wrap
        off = addr - it->first;
        return &it->second;
    }

    // Tile buffer formats (applegpu.py:4482): each channel at offset + channel * its bytes, kept as its raw bits;
    // 10:10:10:2 packed in one word. Conversions as the names say: norm formats clamp and round to nearest even,
    // integers keep their low bits, loads zero-extend them (UNVERIFIED).
    static bool tile_fmt_known(uint32_t fmt) { return fmt <= 8 || fmt == 10; }
    static uint32_t tile_chan_bytes(uint32_t fmt) {
        return fmt == 0 || fmt == 4 || fmt == 5 || fmt == 10 ? 1 : fmt == 2 || fmt == 8 ? 4 : 2;
    }
    static float srgb_encode(float x) { return x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f; }
    static float srgb_decode(float x) { return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f); }
    static uint32_t unorm(float x, uint32_t max) {
        x = std::isnan(x) || x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
        return static_cast<uint32_t>(std::nearbyint(x * static_cast<float>(max)));
    }
    static uint32_t snorm(float x, uint32_t max, uint32_t bits) {
        x = std::isnan(x) ? 0.0f : x < -1.0f ? -1.0f : x > 1.0f ? 1.0f : x;
        return static_cast<uint32_t>(static_cast<int32_t>(std::nearbyint(x * static_cast<float>(max)))) & ((1u << bits) - 1u);
    }
    static void tile_store(uint32_t fmt, std::map<uint32_t, uint32_t>& t, uint32_t off, uint32_t c, uint32_t v) {
        const float x = f(v);
        uint32_t raw = 0;
        switch (fmt) {
        case 0: raw = v & 0xffu; break;
        case 1: raw = v & 0xffffu; break;
        case 2: raw = v; break;
        case 3: raw = float_to_half(x); break;
        case 4: raw = unorm(x, 255); break;
        case 5: raw = snorm(x, 127, 8); break;
        case 6: raw = unorm(x, 65535); break;
        case 7: raw = snorm(x, 32767, 16); break;
        case 10: raw = unorm(c < 3 ? srgb_encode(std::isnan(x) || x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x) : x, 255); break;
        case 8: {
            const uint32_t sh = c * 10, bits = c < 3 ? 10 : 2, m = ((1u << bits) - 1u) << sh;
            t[off] = (t[off] & ~m) | unorm(x, (1u << bits) - 1u) << sh;
            return;
        }
        }
        t[off + c * tile_chan_bytes(fmt)] = raw;
    }
    static uint32_t tile_load(uint32_t fmt, const std::map<uint32_t, uint32_t>& t, uint32_t off, uint32_t c) {
        auto at = [&](uint32_t o) {
            auto it = t.find(o);
            return it != t.end() ? it->second : 0u;
        };
        if (fmt == 8) {
            const uint32_t bits = c < 3 ? 10 : 2, m = (1u << bits) - 1u;
            return u(static_cast<float>(at(off) >> (c * 10) & m) / static_cast<float>(m));
        }
        const uint32_t raw = at(off + c * tile_chan_bytes(fmt));
        switch (fmt) {
        case 3: return u(half_to_float(static_cast<uint16_t>(raw)));
        case 4: return u(static_cast<float>(raw & 0xffu) / 255.0f);
        case 5: return u(std::fmax(static_cast<float>(static_cast<int8_t>(raw)) / 127.0f, -1.0f));
        case 6: return u(static_cast<float>(raw & 0xffffu) / 65535.0f);
        case 7: return u(std::fmax(static_cast<float>(static_cast<int16_t>(raw)) / 32767.0f, -1.0f));
        case 10: {
            const float x = static_cast<float>(raw & 0xffu) / 255.0f;
            return u(c < 3 ? srgb_decode(x) : x);
        }
        default: return raw;
        }
    }

    // Executes until stop; returns false with err set on a fault
    bool run(const std::vector<uint8_t>& code, uint64_t max_steps = 1u << 22) {
        size_t pc = resume_pc;
        if (!pc) exec = lanes >= 32 ? 0xffffffffu : (1u << lanes) - 1u;
        resume_pc = 0, at_barrier = false;
        while (err.empty()) {
            if (pc >= code.size()) { fail("ran off the end"); break; }
            if (++steps > max_steps) { fail("step limit"); break; }
            Bits w;
            for (size_t k = 0; k < 12 && pc + k < code.size(); ++k) w.b[k] = code[pc + k];
            size_t size = 0, next_pc = 0;
            bool jumped = false;
            discards.clear(), written.clear();
            std::unique_ptr<Machine> saved;
            if (pc == skip_pc) {
                const bool rec = record;
                std::map<size_t, size_t> i;
                std::map<size_t, std::array<uint8_t, 16>> fl;
                i.swap(insts), fl.swap(fields);
                saved = std::make_unique<Machine>(*this);
                i.swap(insts), fl.swap(fields), record = rec;
            }
            const uint32_t op7 = static_cast<uint32_t>(w.peek(0, 7)), op6 = static_cast<uint32_t>(w.peek(0, 6)), op8 = static_cast<uint32_t>(w.peek(0, 8));
            const uint32_t op16 = static_cast<uint32_t>(w.peek(0, 16));
            auto sized = [&](uint32_t s, uint32_t l, uint32_t lbit = 15) {
                size = w.get(lbit, 1) ? l : s;
                for (size_t k = size; k < 16; ++k) w.b[k] = 0;
            };
            auto active = [&](uint32_t l) { return exec >> l & 1; };
            if (op16 == 0x88) {
                // agx_nir_lower_sample_mask.c:39: with sample_mask in use every sample is killed or tested once
                for (uint32_t l = 0; l < lanes && sm_used; ++l)
                    if (((killed_s[l] | tested_s[l]) & all_samples()) != all_samples()) fail("sample neither killed nor tested");
                if (stack_mapped) {
                    stack_mapped = false, ++stack_hw->frees;
                    if (!helper_request(*stack_hw, 1, 0, stack_blocks)) fail("stack free refused: " + stack_hw->err);
                }
                return err.empty(); // stop (applegpu.py:3555)
            } else if (op16 == 0x20 && !w.peek(24, 8)) {
                size = 4; // jmp_if_skipping_doorbell (applegpu.py:5792): taken without active threads (UNVERIFIED)
                w.get(0, 16), w.get(24, 8);
                const int64_t off = sext(w.get(16, 8), 8);
                if (!exec) next_pc = static_cast<size_t>(static_cast<int64_t>(pc) + off), jumped = true;
            } else if (op8 == 0x28) {
                size = 2; // doorbell (applegpu.py:5785)
                w.get(0, 8);
                const uint32_t imm = static_cast<uint32_t>(w.get(8, 8));
                if (exec) {
                    doorbells.push_back(imm);
                    if (imm == 32) {
                        at_doorbell = true, resume_pc = pc + 2;
                        return err.empty();
                    }
                }
            } else if (op8 == 0x75) {
                size = 8; // stack_map / stack_unmap (agx_pack.c:1091-1115)
                w.get(0, 8);
                const bool map = w.get(16, 1);
                const uint32_t h = static_cast<uint32_t>(w.get(10, 6) | w.get(40, 2) << 6);
                const uint32_t slot = static_cast<uint32_t>(w.get(20, 4) | w.get(32, 4) << 4 | w.get(56, 8) << 8);
                if (w.get(24, 1) != 1 || w.get(26, 1) != 1 || w.get(42, 5) != 16 || w.get(47, 1) != 1 || w.get(48, 5) != 16)
                    fail("stack map constants");
                zero(w, 8, 2), zero(w, 17, 3), zero(w, 25, 1), zero(w, 27, 5), zero(w, 36, 4), zero(w, 53, 3);
                if (slot > 3 || (h & 1)) fail("stack map slot or register");
                for (uint32_t l = 0; l < lanes && slot < 4; ++l) {
                    if (!active(l)) continue;
                    if (map) check_pending(h, 32), stack_slots[slot] = g32(h, l);
                    else write({h, 32}, l, stack_slots[slot]);
                }
            } else if (op16 == 0x08) {
                fail("trap executed");
            } else if (op16 == 0xc000 || op16 == 0xc020) {
                size = 6; // jmp_exec_any / jmp_exec_none (applegpu.py:3599)
                w.get(0, 16);
                const int32_t off = static_cast<int32_t>(w.get(16, 32));
                if ((op16 == 0xc000) == (exec != 0)) next_pc = static_cast<size_t>(static_cast<int64_t>(pc) + off), jumped = true;
            } else if (op8 == 0x38) {
                size = 2; // wait (applegpu.py:4475)
                w.get(0, 8);
                const uint32_t ws = static_cast<uint32_t>(w.get(8, 1));
                pending[ws].clear(), stores_pending[ws] = false;
            } else if (op7 == 0x62) {
                // mov_imm (applegpu.py:2311, 2341)
                w.get(0, 7);
                const bool imm32 = w.peek(8, 1);
                sized(imm32 ? 6 : 4, imm32 ? 8 : 6);
                const DstR d = aludst(w, imm32 ? 60 : 44);
                const uint32_t v = static_cast<uint32_t>(w.get(16, imm32 ? 32 : 16));
                if (imm32) w.get(62, 1);
                if ((d.bits == 16) == imm32) fail("mov_imm size");
                for (uint32_t l = 0; l < lanes; ++l) if (active(l)) write(d, l, v);
            } else if (op7 == 0x72 && !w.peek(15, 1)) {
                size = 4; // get_sr (applegpu.py:2373)
                w.get(0, 7), w.get(15, 1);
                const DstR d = aludst(w, 28);
                const uint32_t sr = static_cast<uint32_t>(w.get(16, 6) | w.get(26, 2) << 6);
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    uint32_t v = 0;
                    if (srv.count(sr)) v = srv[sr][l];
                    else if (sr == 80) v = sr_pos[0][l];
                    else if (sr == 81) v = sr_pos[1][l];
                    else if (sr == 62) v = backfacing[l];
                    else if (sr == 63) v = !helper[l]; // is_active_thread (agx_compile.c:1436-1442)
                    else fail("special register " + std::to_string(sr));
                    write(d, l, v);
                }
            } else if (op6 == 0x2a || op6 == 0x1a || op6 == 0x0a) {
                sized(4, 6); // fadd32, fmul32, unary (applegpu.py:3297, 3345, 3392)
                w.get(0, 6);
                const DstR d = aludst(w, 44);
                const bool sat = w.get(6, 1);
                const Opd a = floatsrc(w, 16, 42, 26);
                Opd b;
                uint32_t fop = 0;
                if (op6 == 0x0a) {
                    fop = static_cast<uint32_t>(w.get(28, 6));
                    zero(w, 34, 8);
                    if (fop == 0x04 || fop == 0x06) w.get(46, 1);
                } else {
                    b = floatsrc(w, 28, 40, 38);
                }
                float av[kMaxLanes] = {}, res[kMaxLanes] = {};
                for (uint32_t l = 0; l < lanes; ++l) av[l] = fread(a, l);
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    if (op6 == 0x2a) res[l] = std::fma(av[l], 1.0f, fread(b, l));
                    else if (op6 == 0x1a) res[l] = av[l] * fread(b, l);
                    else res[l] = funop(fop, av, l);
                }
                for (uint32_t l = 0; l < lanes; ++l) if (active(l)) fwrite(d, l, res[l], sat);
            } else if (op6 == 0x3a) {
                sized(6, 8); // fmadd32 (applegpu.py:3210)
                w.get(0, 6);
                const DstR d = aludst(w, 60);
                const bool sat = w.get(6, 1);
                const Opd a = floatsrc(w, 16, 58, 26), b = floatsrc(w, 28, 56, 38), c = floatsrc(w, 40, 54, 50);
                for (uint32_t l = 0; l < lanes; ++l)
                    if (active(l)) fwrite(d, l, std::fma(fread(a, l), fread(b, l), fread(c, l)), sat);
            } else if ((op6 == 0x0e || op6 == 0x1e) && !w.peek(15, 1)) {
                size = 8; // iadd, imadd (applegpu.py:2496, 2575)
                w.get(0, 6), w.get(15, 1);
                const bool mad = op6 == 0x1e;
                const DstR d = aludst(w, mad ? 60 : 44, 64);
                Opd a = alusrc(w, 16, mad ? 58 : 42, mad ? 32 : 64), b = alusrc(w, 28, mad ? 56 : 40, mad ? 32 : 64), c;
                a.sx = w.get(26, 1), b.sx = w.get(38, 1);
                if (mad) c = alusrc(w, 40, 54, 64), c.sx = w.get(50, 1);
                const bool sat = w.get(6, 1), neg = w.get(27, 1);
                const uint32_t shift = static_cast<uint32_t>(w.get(39, 1) | w.get(52, 2) << 1);
                auto val = [&](const Opd& o, uint32_t l) { return o.sx ? static_cast<__int128>(sext(read(o, l), o.bits)) : static_cast<__int128>(read(o, l)); };
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    __int128 x = val(a, l), y = val(b, l), res;
                    if (mad) {
                        __int128 z = val(c, l);
                        if (neg) z = -z;
                        z = shift < 5 ? z * (static_cast<__int128>(1) << shift) : 0;
                        res = x * y + z;
                        if (sat && shift == 0 && c.bits <= 32 && d.bits <= 32) res = saturate(res, d.bits, a.sx || b.sx || c.sx);
                    } else {
                        if (neg) y = -y;
                        y = shift < 5 ? y * (static_cast<__int128>(1) << shift) : 0;
                        res = x + y;
                        if (sat && shift == 0 && a.bits <= 32 && b.bits <= 32 && d.bits <= 32) res = saturate(res, d.bits, a.sx || b.sx);
                    }
                    write(d, l, static_cast<uint64_t>(res));
                }
            } else if (op7 == 0x7e && !w.peek(15, 1)) {
                size = 6; // bitop (applegpu.py:2947)
                w.get(0, 7), w.get(15, 1);
                const DstR d = aludst(w, 44);
                const Opd a = alusrc(w, 16, 42), b = alusrc(w, 28, 40);
                const uint32_t tt[4] = {static_cast<uint32_t>(w.get(26, 1)), static_cast<uint32_t>(w.get(27, 1)),
                                        static_cast<uint32_t>(w.get(38, 1)), static_cast<uint32_t>(w.get(39, 1))};
                if (tt[0] == tt[1] && tt[2] == tt[3] && tt[0] != tt[2]) fail("undefined truth table");
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    const uint64_t x = read(a, l), y = read(b, l);
                    uint64_t res = 0;
                    if (tt[0]) res |= ~x & ~y;
                    if (tt[1]) res |= x & ~y;
                    if (tt[2]) res |= ~x & y;
                    if (tt[3]) res |= x & y;
                    write(d, l, res);
                }
            } else if (op7 == 0x2e) {
                size = 8; // shifts and bitfields (applegpu.py:2698-2922)
                w.get(0, 7);
                const DstR d = aludst(w, 60);
                const uint32_t sel = static_cast<uint32_t>(w.get(15, 1) | w.get(26, 2) << 1);
                const Opd a = alusrc(w, 16, 58), b = alusrc(w, 28, 56);
                Opd c;
                uint32_t m = 0;
                if (sel != 3) {
                    c = alusrc(w, 40, 54);
                    m = static_cast<uint32_t>(w.get(38, 2) | w.get(50, 2) << 2 | w.get(63, 1) << 4);
                }
                const unsigned __int128 mask = m ? (static_cast<unsigned __int128>(1) << m) - 1 : 0xffffffffu;
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    const unsigned __int128 x = read(a, l), y = read(b, l);
                    unsigned __int128 res = 0;
                    if (sel == 0 || sel == 1) { // bfi, bfeil
                        const uint32_t sh = static_cast<uint32_t>(read(c, l) & 0x7f);
                        if (sel == 0) res = (x & ~(mask << sh)) | ((y & mask) << sh);
                        else res = (x & ~mask) | ((y >> sh) & mask);
                    } else if (sel == 3) { // asr
                        const uint32_t sh = static_cast<uint32_t>(y & 0x7f);
                        res = static_cast<unsigned __int128>(static_cast<__int128>(sext(static_cast<uint64_t>(x), a.bits)) >> (sh > 127 ? 127 : sh));
                    } else {
                        fail("bitfield op " + std::to_string(sel));
                    }
                    write(d, l, static_cast<uint64_t>(res));
                }
            } else if (op7 == 0x3e && w.peek(15, 1)) {
                size = 6; // convert (applegpu.py:2657)
                w.get(0, 7), w.get(15, 1);
                const DstR d = aludst(w, 44);
                const Opd s = alusrc(w, 28, 40);
                const uint32_t mode = static_cast<uint32_t>(w.get(16, 6)), rnd = static_cast<uint32_t>(w.get(26, 2));
                zero(w, 22, 4), zero(w, 38, 2), zero(w, 42, 2);
                for (uint32_t l = 0; l < lanes; ++l) if (active(l)) write(d, l, convert(mode, rnd, static_cast<uint32_t>(read(s, l)), s.bits));
            } else if (op7 == 0x12 || op7 == 0x02) {
                sized(8, 10); // icmpsel / fcmpsel (applegpu.py:3885, 3923)
                w.get(0, 7);
                const DstR d = aludst(w, 76);
                const uint32_t cc = static_cast<uint32_t>(w.get(61, 3));
                const bool fl = op7 == 0x02;
                const Opd a = fl ? floatsrc(w, 16, 74, 26) : alusrc(w, 16, 74), b = fl ? floatsrc(w, 28, 72, 38) : alusrc(w, 28, 72);
                const Opd x = cmpselsrc(w, 40, 70, d.bits == 32), y = cmpselsrc(w, 52, 68, d.bits == 32);
                if (!fl) zero(w, 26, 2), zero(w, 38, 2);
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    const bool t = fl ? fcompare(cc, fread(a, l), fread(b, l)) : icompare(cc, read(a, l), a.bits, read(b, l), b.bits);
                    write(d, l, read(t ? x : y, l));
                }
            } else if (op7 == 0x52 && w.peek(9, 2) == 3) {
                size = 6; // pop_exec (applegpu.py:3638)
                w.get(0, 7), w.get(9, 2);
                zero(w, 13, 35);
                const uint32_t n = static_cast<uint32_t>(w.get(11, 2));
                exec = 0;
                for (uint32_t l = 0; l < lanes; ++l) {
                    int32_t v = r[0][l] - static_cast<int32_t>(n);
                    r[0][l] = static_cast<uint16_t>(v < 0 ? 0 : v);
                    if (!r[0][l]) exec |= 1u << l;
                }
            } else if (op7 == 0x52 || op7 == 0x42) {
                size = 6; // if / else / while (applegpu.py:3670-3884), all threads
                w.get(0, 7);
                const uint32_t kind = static_cast<uint32_t>(w.get(9, 2)), n = static_cast<uint32_t>(w.get(11, 2));
                const uint32_t cc = static_cast<uint32_t>(w.get(13, 3) | w.get(8, 1) << 3);
                const bool fl = op7 == 0x42;
                const Opd a = fl ? floatsrc(w, 16, 42, 26) : alusrc(w, 16, 42), b = fl ? floatsrc(w, 28, 40, 38) : alusrc(w, 28, 40);
                if (!fl) zero(w, 26, 2), zero(w, 38, 2);
                zero(w, 44, 2);
                uint32_t ne = 0;
                for (uint32_t l = 0; l < lanes; ++l) {
                    auto cmp = [&]() { return fl ? fcompare(cc, fread(a, l), fread(b, l)) : icompare(cc, read(a, l), a.bits, read(b, l), b.bits); };
                    uint32_t v = r[0][l];
                    if (kind == 0) {
                        if (v) v += n;
                        else if (!cmp()) v = 1;
                    } else if (kind == 1) {
                        if (v == 0) v = n;
                        else if (v == 1) v = cmp() ? 0 : 1;
                    } else if (kind == 2) {
                        if (v < n) v = cmp() ? 0 : n;
                    } else {
                        fail("mask op 3");
                    }
                    r[0][l] = static_cast<uint16_t>(v);
                    if (!v) ne |= 1u << l;
                }
                exec = ne;
            } else if ((op8 == 0x35 || op8 == 0xb5) && w.peek(16, 4) == 0) {
                sized(6, 8, 47); // stack_load / stack_store (applegpu.py:5204), byte offsets (agx_lower_spill.c:41)
                w.get(0, 8), w.get(16, 4);
                const bool store = op8 == 0xb5;
                const uint32_t fmt = static_cast<uint32_t>(w.get(8, 2) | w.get(50, 2) << 2), mask = static_cast<uint32_t>(w.get(52, 4));
                const uint32_t rv = static_cast<uint32_t>(w.get(10, 6) | w.get(40, 2) << 6);
                const bool r32 = w.get(49, 1), ot = w.get(24, 1);
                const int64_t off = sext(w.get(20, 4) | w.get(32, 4) << 4 | w.get(56, 8) << 8, 16);
                const uint32_t slot = static_cast<uint32_t>(w.get(30, 1));
                if (w.get(26, 1) != 1 || w.get(36, 3) != 0 || w.get(44, 3) != 4) fail("stack constants");
                if (!ot) fail("stack offset from a register not modelled");
                if (fmt != 2 || !r32) fail("stack format not modelled");
                for (uint32_t l = 0; l < lanes && err.empty(); ++l) {
                    if (!active(l)) continue;
                    uint32_t k = 0;
                    for (uint32_t c = 0; c < 4; ++c) {
                        if (!(mask >> c & 1)) continue;
                        const int64_t a = off + 4 * k;
                        if (a < 0 || a + 4 > int64_t{stack_dwords} * 4) { fail("stack access beyond the adjusted size"); break; }
                        const uint32_t h = rv + 2 * k;
                        std::vector<uint8_t>* b = nullptr;
                        uint64_t bo = 0;
                        if (stack_mapped && !(b = stack_mem(static_cast<uint32_t>(a), l, bo))) break;
                        if (store) {
                            check_pending(h, 32);
                            const uint32_t v = g32(h, l);
                            if (b) for (uint32_t i = 0; i < 4; ++i) (*b)[bo + i] = static_cast<uint8_t>(v >> (8 * i));
                            else stack[l][static_cast<uint32_t>(a)] = v;
                        } else if (b) {
                            uint32_t v = 0;
                            for (uint32_t i = 0; i < 4; ++i) v |= static_cast<uint32_t>((*b)[bo + i]) << (8 * i);
                            write({h, 32}, l, v);
                        } else {
                            auto it = stack[l].find(static_cast<uint32_t>(a));
                            write({h, 32}, l, it != stack[l].end() ? it->second : 0xdeadbeefu);
                        }
                        ++k;
                    }
                }
                if (!store)
                    for (uint32_t c = 0, k = 0; c < 4; ++c)
                        if (mask >> c & 1) pending[slot].push_back(rv + 2 * k), pending[slot].push_back(rv + 2 * k + 1), ++k;
            } else if (op8 == 0xb5 && w.peek(16, 4) == 1) {
                sized(6, 8, 47); // stack_adjust (applegpu.py:5273, agx_pack.c:1156)
                w.get(0, 8), w.get(16, 4);
                if (w.get(24, 2) != 1 || w.get(8, 2) || w.get(26, 1) != 1 || w.get(36, 3) != 2 || w.get(44, 3) || w.get(50, 6))
                    fail("stack_adjust constants");
                const int32_t delta = static_cast<int32_t>(sext(w.get(20, 4) | w.get(32, 4) << 4 | w.get(56, 8) << 8, 16));
                if (stack_hw && !stack_mapped && delta > 0) {
                    ++stack_hw->allocs;
                    if (!helper_request(*stack_hw, 0, stack_hw->bucket, stack_blocks)) fail("no stack memory: " + stack_hw->err);
                    stack_mapped = err.empty();
                }
                stack_dwords += delta;
                if (stack_dwords < 0) fail("stack_adjust below 0");
            } else if (op6 == 0x15) {
                size = 8; // atomic (applegpu.py:5685)
                w.get(0, 6);
                atomic(w);
            } else if (op8 == 0xf5) {
                size = 2; // memory_barrier family (applegpu.py:6042): no slot may be pending (agx_insert_waits.c)
                w.get(0, 16);
                const uint32_t abc = static_cast<uint32_t>(w.get(10, 2) << 8 | w.get(8, 2) << 4 | w.get(12, 4));
                if (abc == 0x129) seen_mb = true;
                if (abc == 0x22a) seen_ib1 = true;
                if (abc == 0x31a && seen_ib1) pbe_dirty = false;
                if (abc == 0x004 && seen_mb) atom_dirty = false;
                if (!pending[0].empty() || !pending[1].empty() || stores_pending[0] || stores_pending[1]) fail("barrier with memory operations pending");
            } else if (op8 == 0x68) {
                size = 2; // threadgroup_barrier (applegpu.py:5623)
                w.get(0, 16);
                if (!pending[0].empty() || !pending[1].empty() || stores_pending[0] || stores_pending[1]) fail("barrier with memory operations pending");
                if (yield_at_barrier && err.empty() && !saved) {
                    if (record) {
                        insts[pc] = size;
                        for (size_t k = 0; k < size; ++k) fields[pc][k] |= w.used[k];
                    }
                    resume_pc = pc + size, at_barrier = true;
                    return true;
                }
            } else if (op7 == 0x69 || op7 == 0x29) {
                size = 8; // threadgroup_load / threadgroup_store (applegpu.py:5289-5320)
                w.get(0, 7);
                localmem(w, op7 == 0x29);
            } else if (op6 == 0x19) {
                size = 10; // threadgroup_atomic (applegpu.py:5712-5735)
                w.get(0, 6);
                localatomic(w);
            } else if (op7 == 0x05 || op7 == 0x45) {
                sized(6, 8, 47); // device_load / device_store (applegpu.py:4896)
                w.get(0, 7);
                devmem(w, op7 == 0x45);
            } else if (op6 == 0x21 && !w.peek(7, 1)) {
                sized(4, 8); // iter / iterproj (applegpu.py:4686)
                w.get(0, 6), w.get(7, 1);
                const bool proj = w.get(6, 1);
                const uint32_t dv = static_cast<uint32_t>(w.get(9, 6) | w.get(56, 2) << 6), d32 = static_cast<uint32_t>(w.get(8, 1));
                uint32_t count = static_cast<uint32_t>(w.get(30, 2));
                if (!count) count = 4;
                const uint32_t cfi = static_cast<uint32_t>(w.get(16, 6) | w.get(58, 2) << 6);
                if (proj) w.get(24, 6), w.get(60, 2);
                if (w.get(23, 1) || w.get(48, 2) || w.get(22, 1) || w.get(32, 8) || w.get(40, 6)) fail("iter mode not modelled");
                w.get(46, 1), w.get(52, 1);
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    for (uint32_t c = 0; c < count; ++c) {
                        const uint32_t v = cfi + c < cf.size() ? cf[cfi + c][l] : 0u;
                        if (d32) write({dv + 2 * c, 32}, l, v);
                        else write({dv + c, 16}, l, float_to_half(f(v)));
                    }
                }
            } else if (op6 == 0x21 && w.peek(6, 2) == 2) {
                sized(4, 8); // ldcf (applegpu.py:4748): coefficient triples, flat value third (agx_compile.c:212)
                w.get(0, 8);
                const uint32_t dv = static_cast<uint32_t>(w.get(9, 6) | w.get(56, 2) << 6);
                uint32_t count = static_cast<uint32_t>(w.get(30, 2));
                if (!count) count = 4;
                const uint32_t cfi = static_cast<uint32_t>(w.get(16, 6) | w.get(58, 2) << 6);
                if (!w.get(8, 1) || w.get(23, 1)) fail("ldcf form not modelled");
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    for (uint32_t c = 0; c < count; ++c) {
                        auto it = coef.find(cfi + c);
                        if (it != coef.end() && l < it->second.size()) {
                            for (uint32_t k = 0; k < 3; ++k) write({dv + 6 * c + 2 * k, 32}, l, it->second[l][k]);
                            continue;
                        }
                        write({dv + 6 * c, 32}, l, 0);
                        write({dv + 6 * c + 2, 32}, l, 0);
                        write({dv + 6 * c + 4, 32}, l, cfi + c < cf.size() ? cf[cfi + c][l] : 0u);
                    }
                }
            } else if ((w.peek(0, 10) & ~0x80u) == 0x11) {
                size = 4; // st_var (applegpu.py:4863)
                w.get(0, 10), w.get(31, 1);
                zero(w, 22, 1);
                const uint32_t reg = static_cast<uint32_t>(w.get(10, 5) | w.get(24, 2) << 5);
                const uint32_t idx = static_cast<uint32_t>(w.get(16, 6) | w.get(26, 2) << 6);
                if (!w.get(23, 1)) fail("st_var index from a register");
                if (final_seen) fail("st_var after the final one");
                check_pending(reg * 2, 32);
                for (uint32_t l = 0; l < lanes; ++l) if (active(l)) vary[l][idx] = g32(reg * 2, l);
                if (w.peek(7, 1)) final_seen = true;
            } else if (op8 == 0xf1) {
                sized(6, 8); // image_write (applegpu.py:5894) with Mesa's constants (agx_pack.c:946-987)
                w.get(0, 8);
                image_write(w);
            } else if (op8 == 0xb1) {
                sized(8, 10); // block_image_store (applegpu.py:5815) as Mesa packs it (agx_pack.c:989-1034)
                w.get(0, 8);
                block_image_store(w);
            } else if (op8 == 0x31 || op8 == 0x71) {
                sized(8, 12); // texture_sample / texture_load (applegpu.py:5538)
                w.get(0, 8);
                texture(w, op8 == 0x71);
            } else if (op6 == 0x09) {
                sized(8, 10); // ld_tile / st_tile (applegpu.py:4517): channels at the offset, format conversions below
                w.get(0, 6);
                const bool load = w.get(6, 1);
                const uint32_t rv = static_cast<uint32_t>(w.get(9, 6) | w.get(60, 2) << 6);
                const uint32_t fmt = static_cast<uint32_t>(w.get(24, 4)), mask = static_cast<uint32_t>(w.get(36, 4));
                const uint32_t off = static_cast<uint32_t>(w.get(28, 7) | w.get(40, 2) << 7);
                w.get(35, 1), w.get(55, 1);
                if (!w.get(8, 1) || !tile_fmt_known(fmt)) fail("tile format not modelled");
                const uint32_t st = static_cast<uint32_t>(w.get(22, 2)), sv = static_cast<uint32_t>(w.get(42, 6) | w.get(56, 2) << 6);
                if (st > 1) fail("tile sample mask type");
                if (w.get(16, 6) || w.get(58, 2)) fail("tile coordinates not modelled");
                for (uint32_t l = 0; l < lanes && err.empty(); ++l) {
                    if (!active(l)) continue;
                    if (st) check_pending(sv, 16);
                    // 0xff: every sample (applegpu.py:4529 "broadcast")
                    const uint32_t sm = st ? r[sv & 255][l] : sv, smask = sm == 0xff ? all_samples() : sm & 0xffu;
                    if (smask & ~all_samples()) fail("tile sample mask beyond the samples");
                    if (load && __builtin_popcount(smask) != 1 && !(samples == 1 && smask == 1))
                        fail("ld_tile of other than one sample");
                    uint32_t k = 0;
                    for (uint32_t c = 0; c < 4; ++c) {
                        if (!(mask >> c & 1)) continue;
                        if (load) {
                            write({rv + 2 * k, 32}, l, tile_load(fmt, tile_of(l, static_cast<uint32_t>(__builtin_ctz(smask | 0x100u))), off, c));
                        } else {
                            check_pending(rv + 2 * k, 32);
                            // killed samples keep their contents (agx_nir_lower_sample_mask.c:34)
                            for (uint32_t smp = 0; smp < samples; ++smp)
                                if ((smask & ~killed_s[l]) >> smp & 1) tile_store(fmt, tile_of(l, smp), off, c, g32(rv + 2 * k, l));
                            tile_stored[l] = true;
                        }
                        ++k;
                    }
                }
            } else if (op8 == 0xc1 && !w.peek(15, 1)) {
                size = 4; // sample_mask (applegpu.py:6021, rules of agx_nir_lower_sample_mask.c:14-66)
                w.get(0, 8), w.get(15, 1);
                const bool ti = w.get(8, 1), li = w.get(23, 1);
                const uint32_t tv = static_cast<uint32_t>(w.get(9, 6) | w.get(24, 2) << 6);
                const uint32_t lv = static_cast<uint32_t>(w.get(16, 6) | w.get(26, 2) << 6);
                sm_used = true;
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    if (!ti) check_pending(tv, 16);
                    if (!li) check_pending(lv, 16);
                    const uint32_t t = ti ? tv : r[tv & 255][l], lm = li ? lv : r[lv & 255][l];
                    const uint32_t tg = (t == 0xff ? 0xffu : t) & all_samples();
                    if (tile_stored[l] && tg) fail("sample_mask after st_tile");
                    const uint32_t kill = tg & ~lm & ~killed_s[l], test = tg & lm & ~killed_s[l];
                    if (kill & tested_s[l]) fail("sample killed after its test");
                    if (test & tested_s[l]) fail("sample tested twice");
                    killed_s[l] |= kill, tested_s[l] |= test;
                    if ((killed_s[l] & all_samples()) == all_samples()) killed[l] = true;
                }
            } else if (op8 == 0x41 && !w.peek(15, 1)) {
                size = 4; // zs_emit (applegpu.py:6030): tests the samples not killed
                w.get(0, 8), w.get(15, 1), w.get(22, 2);
                if (!w.get(8, 1) || (w.get(9, 6) | w.get(24, 2) << 6) != 0xff) fail("zs_emit sample mask not all samples");
                const uint32_t h = static_cast<uint32_t>(w.get(16, 6) | w.get(26, 2) << 6);
                if (!w.get(29, 1) || w.get(30, 1)) fail("zs_emit without depth or with stencil");
                check_pending(h, 32);
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (!active(l)) continue;
                    depth[l] = g32(h, l), depth_written[l] = true;
                    const uint32_t test = all_samples() & ~killed_s[l];
                    if (test & tested_s[l]) fail("zs_emit after the sample test");
                    if (tile_stored[l]) fail("zs_emit after st_tile");
                    tested_s[l] |= test;
                }
            } else if (op8 == 0x48) {
                size = 4; // wait_pix (applegpu.py:4461): ordering only
                w.get(0, 8), w.get(8, 10), w.get(22, 2);
            } else {
                char b[64];
                std::snprintf(b, sizeof(b), "unknown instruction %02x %02x at %zu", w.b[0], w.b[1], pc);
                fail(b);
            }
            for (size_t k = 0; k < size && err.empty(); ++k)
                if (w.b[k] & ~w.used[k]) {
                    char b[96];
                    std::snprintf(b, sizeof(b), "bits outside the documented fields set: byte %zu %02x at %zu", k, w.b[k] & ~w.used[k], pc);
                    fail(b);
                }
            // discarded registers that the instruction did not write hold no defined value afterwards
            for (auto& [h, bits] : discards) {
                bool wr = false;
                for (auto& [wh, wb] : written) wr |= h < wh + wb / 16 && wh < h + bits / 16;
                if (wr) continue;
                for (uint32_t l = 0; l < lanes; ++l)
                    if (active(l))
                        for (uint32_t k = 0; k < bits / 16; ++k) r[(h + k) & 255][l] = 0xdead;
            }
            if (record) {
                insts[pc] = size;
                auto& fu = fields[pc];
                for (size_t k = 0; k < size && k < 16; ++k) fu[k] |= w.used[k];
            }
            if (saved) {
                saved->steps = steps, saved->err = err;
                saved->insts.swap(insts), saved->fields.swap(fields);
                *this = std::move(*saved);
                jumped = false;
            }
            pc = jumped ? next_pc : pc + size;
        }
        return false;
    }

    static __int128 saturate(__int128 v, uint32_t bits, bool sgn) {
        const __int128 lo = sgn ? -(static_cast<__int128>(1) << (bits - 1)) : 0;
        const __int128 hi = sgn ? (static_cast<__int128>(1) << (bits - 1)) - 1 : (static_cast<__int128>(1) << bits) - 1;
        return v < lo ? lo : v > hi ? hi : v;
    }

    // Unary float operations. rsqrt_special(0) = 0 and sin_pt_1 / sin_pt_2 are a model of the documented
    // contract only (docs.html: sqrt = rsqrt_special(x) * x; sin = sin_pt_2(t) * t with t = sin_pt_1(x)): UNVERIFIED.
    float funop(uint32_t op, const float* av, uint32_t l) {
        const float x = av[l];
        switch (op) {
        case 0x00: return std::floor(x);
        case 0x10: return std::ceil(x);
        case 0x20: return std::trunc(x);
        case 0x30: return std::nearbyint(x);
        case 0x08: return 1.0f / x;
        case 0x09: return static_cast<float>(1.0 / std::sqrt(static_cast<double>(x)));
        case 0x01: return x == 0.0f ? 0.0f : std::isinf(x) && x > 0 ? INFINITY : static_cast<float>(1.0 / std::sqrt(static_cast<double>(x)));
        case 0x0c: return static_cast<float>(std::log2(static_cast<double>(x)));
        case 0x0d: return static_cast<float>(std::exp2(static_cast<double>(x)));
        case 0x0a: return x;
        case 0x0e: return x == 0.0f ? static_cast<float>(M_PI / 2) : static_cast<float>(std::sin(static_cast<double>(x) * M_PI / 2) / x);
        case 0x04: case 0x06: { // derivatives within the 2x2 quad, lane = x + 2 y (UNVERIFIED)
            const uint32_t bit = op == 0x04 ? 1u : 2u;
            return av[l | bit] - av[l & ~bit];
        }
        }
        fail("unary op " + std::to_string(op));
        return 0;
    }

    // Saturation and NaN of float to integer conversions follow the IR (UNVERIFIED)
    uint32_t convert(uint32_t mode, uint32_t rnd, uint32_t s, uint32_t bits) {
        auto tofloat = [&](double v) {
            if (rnd == 1) return static_cast<float>(v);
            const float n = static_cast<float>(v);
            return std::fabs(static_cast<double>(n)) > std::fabs(v) ? std::nextafter(n, 0.0f) : n;
        };
        const float x = bits == 16 ? half_to_float(static_cast<uint16_t>(s)) : ftz(f(s));
        switch (mode) {
        case 0: return u(tofloat(s & 0xffu));
        case 1: return u(tofloat(static_cast<int8_t>(s)));
        case 6: return u(tofloat(s & 0xffffu));
        case 7: return u(tofloat(static_cast<int16_t>(s)));
        case 10: return u(tofloat(s));
        case 11: return u(tofloat(static_cast<int32_t>(s)));
        case 8: {
            const double t = rnd ? std::nearbyint(x) : std::trunc(x);
            return std::isnan(x) || t <= 0 ? 0u : t >= 4294967295.0 ? 0xffffffffu : static_cast<uint32_t>(t);
        }
        case 9: {
            const double t = rnd ? std::nearbyint(x) : std::trunc(x);
            return std::isnan(x) ? 0u : t >= 2147483647.0 ? 0x7fffffffu : t <= -2147483648.0 ? 0x80000000u : static_cast<uint32_t>(static_cast<int32_t>(t));
        }
        case 4: {
            const double t = rnd ? std::nearbyint(x) : std::trunc(x);
            return std::isnan(x) || t <= 0 ? 0u : t >= 65535.0 ? 0xffffu : static_cast<uint32_t>(t);
        }
        case 5: {
            const double t = rnd ? std::nearbyint(x) : std::trunc(x);
            return std::isnan(x) ? 0u : t >= 32767.0 ? 0x7fffu : t <= -32768.0 ? 0x8000u : static_cast<uint32_t>(static_cast<int32_t>(t)) & 0xffffu;
        }
        }
        fail("convert mode " + std::to_string(mode));
        return 0;
    }

    // applegpu.py:4951-5175
    void devmem(const Bits& w, bool store) {
        const uint32_t fmt = static_cast<uint32_t>(w.get(7, 3) | w.get(48, 1) << 3), mask = static_cast<uint32_t>(w.get(52, 4));
        const uint32_t rv = static_cast<uint32_t>(w.get(10, 6) | w.get(40, 2) << 6), r32 = static_cast<uint32_t>(w.get(49, 1));
        const uint32_t av = static_cast<uint32_t>(w.get(16, 4) | w.get(36, 4) << 4), at = static_cast<uint32_t>(w.get(27, 1));
        const uint32_t ov = static_cast<uint32_t>(w.get(20, 4) | w.get(32, 4) << 4 | w.get(56, 8) << 8), ot = static_cast<uint32_t>(w.get(24, 1));
        const bool ou = w.get(25, 1);
        uint32_t shift = static_cast<uint32_t>(w.get(42, 2));
        if (shift == 3) shift = 2;
        const uint32_t slot = static_cast<uint32_t>(w.get(30, 1));
        if (av & 1) fail("odd memory base");
        if (!ot && ((ov & 1) || ov >> 8)) fail("odd memory index register or high bits");
        if (w.get(26, 1) != 1 || w.get(28, 2) != 0 || w.get(50, 2) != 0 || (store ? w.get(45, 2) != 2 || w.get(44, 1) : w.get(44, 3) != 4))
            fail("memory constants");
        const uint32_t item = fmt == 1 || fmt == 3 || fmt == 6 || fmt == 7 ? 2 : fmt == 2 ? 4 : 1;
        if (fmt == 8 || fmt > 10 || fmt == 9) fail("packed memory format not modelled");
        if (fmt == 2 && !r32) fail("32-bit values into 16-bit registers");
        uint32_t k = 0;
        for (uint32_t l = 0; l < lanes; ++l) {
            if (!(exec >> l & 1)) continue;
            uint64_t base = at ? u64(av) : (check_pending(av, 64), static_cast<uint64_t>(g32(av, l)) | static_cast<uint64_t>(g32(av + 2, l)) << 32);
            int64_t off;
            if (ot) off = sext(ov, 16);
            else {
                check_pending(ov, 32);
                off = ou ? static_cast<int64_t>(g32(ov, l)) : sext(g32(ov, l), 32);
            }
            off *= 1ll << shift;
            base &= ~static_cast<uint64_t>(item - 1);
            k = 0;
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(mask >> c & 1)) continue;
                const uint64_t addr = base + static_cast<uint64_t>((off + c) * item);
                uint64_t o = 0;
                std::vector<uint8_t>* b = buffer_at(addr, item, o);
                if (!b) { fail("device access outside buffers"); return; }
                const uint32_t dh = rv + (r32 ? 2 : 1) * k;
                if (store) {
                    check_pending(dh, r32 ? 32 : 16);
                    const uint32_t v = r32 ? g32(dh, l) : r[dh & 255][l];
                    for (uint32_t i = 0; i < item && !helper[l]; ++i) (*b)[o + i] = static_cast<uint8_t>(v >> (8 * i));
                    if (!helper[l] && !(tested_s[l] & all_samples())) write_before_test = true;
                } else {
                    uint32_t raw = 0;
                    for (uint32_t i = 0; i < item; ++i) raw |= static_cast<uint32_t>((*b)[o + i]) << (8 * i);
                    float fv = 0;
                    bool isf = true;
                    switch (fmt) {
                    case 4: fv = raw / 255.0f; break;
                    case 5: fv = std::fmax(static_cast<int8_t>(raw) / 127.0f, -1.0f); break;
                    case 6: fv = raw / 65535.0f; break;
                    case 7: fv = std::fmax(static_cast<int16_t>(raw) / 32767.0f, -1.0f); break;
                    case 3: fv = half_to_float(static_cast<uint16_t>(raw)); isf = r32; break;
                    default: isf = false;
                    }
                    const uint32_t v = isf ? (r32 ? u(fv) : float_to_half(fv)) : raw;
                    if (r32) write({dh, 32}, l, v);
                    else write({dh, 16}, l, v);
                }
                ++k;
            }
        }
        if (!store)
            for (uint32_t i = 0; i < k * (r32 ? 2 : 1); ++i) pending[slot].push_back(rv + i);
        else
            stores_pending[slot] = true;
    }

    // applegpu.py:5685-5710 with Mesa's constants (agx_opcodes.py:311-314): bit 45 coherency 0, 46 set
    void atomic(const Bits& w) {
        const uint32_t op = static_cast<uint32_t>(w.get(6, 4));
        const uint32_t rv = static_cast<uint32_t>(w.get(10, 6) | w.get(40, 2) << 6);
        const bool ret = w.get(47, 1);
        const uint32_t av = static_cast<uint32_t>(w.get(16, 4) | w.get(36, 4) << 4), at = static_cast<uint32_t>(w.get(27, 1));
        const uint32_t ov = static_cast<uint32_t>(w.get(20, 4) | w.get(32, 4) << 4 | w.get(56, 8) << 8);
        const bool ot = w.get(24, 1), ou = w.get(25, 1);
        const uint32_t slot = static_cast<uint32_t>(w.get(30, 1)), sv = static_cast<uint32_t>(w.get(48, 8));
        if (w.get(26, 1) != 1 || w.get(28, 2) || w.get(31, 1) != 1 || w.get(42, 3) != 4 || w.get(45, 2) != 2) fail("atomic constants");
        if (op == 1 || op > 10) fail("atomic op not modelled");
        if ((av & 1) || (sv & 1) || (ret && (rv & 1)) || (!ot && ((ov & 1) || ov >> 8))) fail("odd atomic register");
        if (!ret && rv) fail("atomic destination without return");
        for (uint32_t l = 0; l < lanes && err.empty(); ++l) {
            if (!(exec >> l & 1)) continue;
            const uint64_t base = at ? u64(av) : (check_pending(av, 64), static_cast<uint64_t>(g32(av, l)) | static_cast<uint64_t>(g32(av + 2, l)) << 32);
            int64_t idx;
            if (ot) idx = sext(ov, 16);
            else {
                check_pending(ov, 32);
                idx = ou ? static_cast<int64_t>(g32(ov, l)) : sext(g32(ov, l), 32);
            }
            const uint64_t addr = (base & ~uint64_t{3}) + static_cast<uint64_t>(idx * 4);
            uint64_t o = 0;
            std::vector<uint8_t>* b = buffer_at(addr, 4, o);
            if (!b) { fail("atomic outside buffers"); return; }
            check_pending(sv, op == 3 ? 64 : 32);
            const uint32_t x = g32(sv, l), cmp = op == 3 ? g32(sv + 2, l) : 0;
            uint32_t old = 0;
            for (uint32_t i = 0; i < 4; ++i) old |= static_cast<uint32_t>((*b)[o + i]) << (8 * i);
            uint32_t nv = old;
            switch (op) {
            case 0: nv = old + x; break;
            case 2: nv = x; break;
            case 3: nv = old == cmp ? x : old; break;
            case 4: nv = std::min(old, x); break;
            case 5: nv = static_cast<uint32_t>(std::min(static_cast<int32_t>(old), static_cast<int32_t>(x))); break;
            case 6: nv = std::max(old, x); break;
            case 7: nv = static_cast<uint32_t>(std::max(static_cast<int32_t>(old), static_cast<int32_t>(x))); break;
            case 8: nv = old & x; break;
            case 9: nv = old | x; break;
            case 10: nv = old ^ x; break;
            }
            for (uint32_t i = 0; i < 4; ++i) (*b)[o + i] = static_cast<uint8_t>(nv >> (8 * i));
            if (!(tested_s[l] & all_samples())) write_before_test = true;
            if (ret) write({rv, 32}, l, old);
        }
        if (ret) pending[slot].push_back(rv), pending[slot].push_back(rv + 1);
        else stores_pending[slot] = true;
        atom_dirty = true, seen_mb = false;
    }

    // Threadgroup memory address of a lane: 16-bit base (register, uniform or 0) + index elements of 4 bytes
    bool local_addr(const Bits& w, uint32_t l, uint32_t& addr) {
        const uint32_t av = static_cast<uint32_t>(w.get(16, 6) | w.get(58, 2) << 6), at = static_cast<uint32_t>(w.get(22, 2));
        const uint32_t ov = static_cast<uint32_t>(w.get(28, 6) | w.get(48, 10) << 6), ot = static_cast<uint32_t>(w.get(34, 1));
        uint32_t base = 0;
        if (at == 2) {
            if (av) fail("local immediate base not 0");
        } else if (at & 1) {
            base = ureg[(av | (at >> 1) << 8) & 511];
        } else {
            check_pending(av, 16);
            base = r[av & 255][l];
        }
        if (!ot && ov >> 8) fail("local index register high bits");
        const uint32_t idx = ot ? ov : (check_pending(ov, 16), r[ov & 255][l]);
        addr = base + 4 * idx;
        if (!local || (addr & 3) || addr + 4 > local->size()) {
            fail("threadgroup memory access outside the allocation");
            return false;
        }
        return true;
    }

    void localmem(const Bits& w, bool store) {
        w.get(16, 6), w.get(58, 2), w.get(22, 2), w.get(28, 6), w.get(48, 10), w.get(34, 1);
        const uint32_t rv = static_cast<uint32_t>(w.get(9, 6) | w.get(60, 2) << 6), mask = static_cast<uint32_t>(w.get(36, 4));
        if (w.get(4, 1) || w.get(7, 1) || w.get(8, 1) != 1 || w.get(15, 1) != 1 || w.get(24, 4) != 2 || w.get(35, 1))
            fail("threadgroup memory constants (32-bit elements modelled)");
        for (uint32_t l = 0; l < lanes && err.empty(); ++l) {
            if (!(exec >> l & 1)) continue;
            uint32_t a = 0;
            if (!local_addr(w, l, a)) return;
            for (uint32_t c = 0, k = 0; c < 4; ++c) {
                if (!(mask >> c & 1)) continue;
                const uint32_t ac = a + 4 * c, dh = rv + 2 * k++;
                if (ac + 4 > local->size()) { fail("threadgroup memory access outside the allocation"); return; }
                uint8_t* p = local->data() + ac;
                if (store) {
                    check_pending(dh, 32);
                    const uint32_t v = g32(dh, l);
                    std::memcpy(p, &v, 4);
                } else {
                    uint32_t v;
                    std::memcpy(&v, p, 4);
                    write({dh, 32}, l, v);
                }
            }
        }
    }

    void localatomic(const Bits& w) {
        w.get(16, 6), w.get(58, 2), w.get(22, 2), w.get(28, 6), w.get(48, 10), w.get(34, 1);
        const uint32_t op = static_cast<uint32_t>(w.get(24, 4)), rt = static_cast<uint32_t>(w.get(8, 1)), ra = static_cast<uint32_t>(w.get(38, 1));
        const uint32_t rv = static_cast<uint32_t>(w.get(9, 6) | w.get(60, 2) << 6), sv = static_cast<uint32_t>(w.get(64, 8));
        if (w.get(6, 2) || w.get(15, 1) != 1 || w.get(35, 3) != 2 || w.get(39, 1) || w.get(40, 8) != 0x80 || w.get(72, 8) || rt != ra)
            fail("threadgroup_atomic constants");
        if (op > 10 || op == 1) { fail("threadgroup_atomic op not modelled"); return; }
        check_pending(sv, op == 3 ? 64 : 32);
        for (uint32_t l = 0; l < lanes && err.empty(); ++l) {
            if (!(exec >> l & 1)) continue;
            uint32_t a = 0;
            if (!local_addr(w, l, a)) return;
            uint32_t old;
            std::memcpy(&old, local->data() + a, 4);
            const uint32_t x = g32(sv, l), cmp = g32(sv + 2, l);
            uint32_t nv = old;
            switch (op) {
            case 0: nv = old + x; break;
            case 2: nv = x; break;
            case 3: nv = old == cmp ? x : old; break;
            case 4: nv = std::min(old, x); break;
            case 5: nv = static_cast<uint32_t>(std::min(static_cast<int32_t>(old), static_cast<int32_t>(x))); break;
            case 6: nv = std::max(old, x); break;
            case 7: nv = static_cast<uint32_t>(std::max(static_cast<int32_t>(old), static_cast<int32_t>(x))); break;
            case 8: nv = old & x; break;
            case 9: nv = old | x; break;
            case 10: nv = old ^ x; break;
            }
            std::memcpy(local->data() + a, &nv, 4);
            if (ra) write({rv, 32}, l, old);
        }
    }

    void image_write(const Bits& w) {
        static const uint32_t kComps[9] = {1, 1, 2, 2, 2, 3, 3, 3, 2}, kArray[9] = {0, 1, 0, 1, 1, 0, 0, 1, 2};
        const uint32_t rv = static_cast<uint32_t>(w.get(9, 6) | w.get(56, 2) << 6);
        const uint32_t cv = static_cast<uint32_t>(w.get(16, 6) | w.get(58, 2) << 6);
        const uint32_t lod = static_cast<uint32_t>(w.get(24, 6) | w.get(60, 2) << 6);
        const uint32_t pbe = static_cast<uint32_t>(w.get(32, 6) | w.get(62, 2) << 6);
        const uint32_t dim = static_cast<uint32_t>(w.get(40, 3) | w.get(55, 1) << 3);
        if (w.get(8, 1) != 1 || w.get(22, 1) || w.get(23, 1) != 1 || w.get(30, 1) || w.get(31, 1) != 1 || w.get(38, 2) ||
            w.get(43, 4) != 9 || w.get(47, 1) || w.get(48, 5) || w.get(53, 1) || w.get(54, 1))
            fail("image_write constants");
        if (dim > 8 || dim == 4 || dim == 8) { fail("image_write dim not modelled"); return; }
        const uint32_t n = kComps[dim];
        check_pending(rv, 128);
        check_pending(cv, 32 * n + 16 * kArray[dim]);
        pbe_dirty = true, seen_ib1 = false;
        for (uint32_t l = 0; l < lanes && err.empty(); ++l) {
            if (!(exec >> l & 1) || helper[l]) continue;
            if (!(tested_s[l] & all_samples())) write_before_test = true;
            ImgWrite iw;
            iw.pbe = pbe, iw.dim = dim, iw.lane = l, iw.lod = lod;
            for (uint32_t c = 0; c < n; ++c) iw.coord[c] = g32(cv + 2 * c, l);
            if (kArray[dim]) iw.coord[n] = r[(cv + 2 * n) & 255][l];
            for (uint32_t c = 0; c < 4; ++c) iw.data[c] = g32(rv + 2 * c, l);
            if (img_write) img_write(iw);
            else fail("image_write without a model");
        }
    }

    // Implicit pixel coordinates; array dims read the layer half at C, after a 0 half when multisampled
    void block_image_store(const Bits& w) {
        const uint32_t fmt = static_cast<uint32_t>(w.get(8, 1) | w.get(64, 3) << 1);
        const uint32_t rv = static_cast<uint32_t>(w.get(9, 6) | w.get(56, 2) << 6);
        const uint32_t cv = static_cast<uint32_t>(w.get(16, 6) | w.get(58, 2) << 6);
        const uint32_t pbe = static_cast<uint32_t>(w.get(32, 6));
        const uint32_t dim = static_cast<uint32_t>(w.get(40, 3) | w.get(55, 1) << 3);
        if (w.get(15, 1) != 1 || w.get(22, 1) || w.get(23, 1) || w.get(31, 1) != 1 || w.get(38, 2) || w.get(43, 4) != 9 ||
            w.get(47, 1) || w.get(48, 5) || w.get(67, 1) != 1 || (rv & 1))
            fail("block_image_store constants");
        const bool array = dim == 1 || dim == 3 || dim == 7 || dim == 8, ms = dim == 4 || dim == 8;
        check_pending(rv, 32);
        if (array) check_pending(cv, ms ? 32 : 16);
        for (uint32_t l = 0; l < lanes && err.empty(); ++l) {
            if (!(exec >> l & 1)) continue;
            BlockStore b;
            b.pbe = pbe, b.dim = dim, b.fmt = fmt, b.offset = g32(rv, l), b.lane = l, b.coord = cv;
            if (array && ms && r[cv & 255][l]) fail("block_image_store sample half not 0");
            if (array) b.layer = r[(cv + (ms ? 1 : 0)) & 255][l];
            if (block_store) block_store(b);
            else fail("block_image_store without a model");
        }
    }

    // applegpu.py:5322-5620
    void texture(const Bits& w, bool load) {
        static const uint32_t kComps[9] = {1, 1, 2, 2, 2, 3, 3, 3, 2}, kArray[9] = {0, 1, 0, 1, 1, 0, 0, 1, 2};
        const uint32_t dim = static_cast<uint32_t>(w.get(40, 3) | w.get(71, 1) << 3);
        if (dim > 8) { fail("texture dim"); return; }
        if (w.get(38, 2) || w.get(62, 1)) fail("indirect texture or sampler state");
        if (w.get(47, 1) || w.get(22, 1)) fail("16-bit coordinates");
        const bool has_off = w.get(91, 1);
        const uint32_t gather = static_cast<uint32_t>(w.get(87, 3)), qmode = static_cast<uint32_t>(w.get(30, 2));
        if (w.get(86, 1) || w.get(90, 1) || (gather && !(gather & 1)) || (qmode && qmode != 2)) fail("texture q6 or mode");
        if ((gather || qmode) && load) fail("gather or LOD query of texture_load");
        const uint32_t rv = static_cast<uint32_t>(w.get(9, 6) | w.get(72, 2) << 6), r32 = static_cast<uint32_t>(w.get(8, 1));
        const uint32_t mask = static_cast<uint32_t>(w.get(48, 4));
        const uint32_t cv = static_cast<uint32_t>(w.get(16, 6) | w.get(74, 2) << 6);
        const uint32_t lod = static_cast<uint32_t>(w.get(52, 4));
        const uint32_t lv = static_cast<uint32_t>(w.get(24, 6) | w.get(76, 2) << 6);
        const uint32_t ov = static_cast<uint32_t>(w.get(80, 6) | w.get(94, 2) << 6);
        const uint32_t slot = static_cast<uint32_t>(w.get(63, 1));
        const uint32_t tex_i = static_cast<uint32_t>(w.get(32, 6) | w.get(78, 2) << 6), smp_i = static_cast<uint32_t>(w.get(56, 6) | w.get(92, 2) << 6);
        const bool compare = w.get(23, 1);
        // q3 as the blob sets it (agx_pack.c), bit 43 only on texture_load; U and kill unmodelled
        const uint32_t q3 = static_cast<uint32_t>(w.get(43, 4));
        if (q3 != 12 && !(load && q3 == 13)) fail("texture q3");
        w.get(64, 5), w.get(69, 2);
        if (lod != 0 && lod != 4 && lod != 5 && lod != 6 && lod != 12) fail("lod mode not modelled");
        if ((lod == 4 || lod == 12) && (lv & 1)) fail("gradients not 32-bit aligned");
        static const uint32_t kGradComps[9] = {1, 1, 2, 2, 2, 3, 3, 3, 2}; // applegpu.py TEX_SIZES
        if (!r32) fail("16-bit texture results");
        uint32_t n = 0;
        for (uint32_t l = 0; l < lanes; ++l) {
            if (!(exec >> l & 1)) continue;
            TexCall t;
            t.load = load, t.dim = dim, t.lane = l, t.mask = mask, t.lod_mode = lod;
            t.texture = tex_i, t.sampler = smp_i;
            // Multisampled: the sample index, then the layer, as halves after the coordinates (agx_compile.c:1152-1165)
            const bool ms = dim == 4 || dim == 8;
            t.comps = kComps[dim], t.array = ms ? dim == 8 : kArray[dim] != 0;
            check_pending(cv, 32 * t.comps + 16 * (kArray[dim] + (dim == 4 ? 1 : 0)));
            for (uint32_t c = 0; c < t.comps; ++c) t.coord[c] = g32(cv + 2 * c, l);
            if (ms) t.sample = r[(cv + 2 * t.comps) & 255][l];
            if (t.array) t.coord[t.comps] = r[(cv + 2 * t.comps + (ms ? 1 : 0)) & 255][l];
            if (lod == 4 || lod == 12) {
                t.ngrad = 2 * kGradComps[dim] + (lod == 12 ? 1u : 0u);
                check_pending(lv, 32 * t.ngrad);
                for (uint32_t k = 0; k < t.ngrad; ++k) t.grad[k] = f(g32(lv + 2 * k, l));
            } else if (lod) {
                check_pending(lv, 16), t.lod = half_to_float(r[lv & 255][l]), t.lod_raw = r[lv & 255][l];
            }
            t.compare = compare;
            if (t.compare) check_pending(ov, 32), t.ref = g32(ov, l);
            t.has_offset = has_off, t.gather = gather, t.query_lod = qmode == 2, t.coherent = q3 == 13;
            if (has_off) check_pending(ov + (compare ? 2 : 0), 16), t.offset = r[(ov + (compare ? 2 : 0)) & 255][l];
            uint32_t out[4] = {};
            if (tex) tex(t, out);
            n = 0;
            for (uint32_t c = 0; c < 4; ++c)
                if (mask >> c & 1) write({rv + 2 * n++, 32}, l, out[c]);
        }
        for (uint32_t c = 0, k = 0; c < 4; ++c)
            if (mask >> c & 1) pending[slot].push_back(rv + 2 * k), pending[slot].push_back(rv + 2 * k + 1), ++k;
    }
};

} // namespace agxsim
