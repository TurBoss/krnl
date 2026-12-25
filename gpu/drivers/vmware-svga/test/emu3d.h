// Model of VMware SVGA3D for host tests: command buffers, object tables, MOB page tables, guest-backed surfaces, a DX
// context with its render target view table, view clears, image updates and readbacks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Written from Linux vmwgfx device_include svga_reg.h (S), svga3d_cmd.h (C), svga3d_dx.h (D), svga3d_types.h (T)
// and svga3d_devcaps.h (V), not from the driver: numbers are spelled out here again. Physical addresses are host
// pointers. Device-owned records live in the guest's tables as the device keeps them: MOB entries in the MOB table,
// views in the view table after a readback.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace svgaemu {

struct Gb3dConfig {
    uint32_t cap2 = 0x20;               // S:434 OTABLE_PTDEPTH_2
    uint32_t max_surfaces = 4096, max_contexts = 64, max_tex = 8192, st_max_w = 4096, st_max_h = 4096;
    uint32_t queue_depth = 32;          // buffers context 0 holds; one more comes back QUEUE_FULL at once (S:257)
    bool lazy = true;                   // buffers are read when the guest yields, not when it submits
};

struct Gb3d {
    static constexpr uint32_t kInvalid = 0xffffffffu, kPage = 4096;
    // S:268-286 status, C:99-304 command ids
    enum : uint32_t { kNone = 0, kCompleted = 1, kQueueFull = 2, kCommandError = 3, kHeaderError = 4, kSubmitError = 6 };

    Gb3dConfig cfg;
    std::function<void(const std::string&)> error = [](const std::string&) {};
    std::vector<uint32_t> devcaps;
    uint32_t devcap_index = 0, command_high = 0;
    bool running[2] = {}, halted[2] = {}; // started; stopped by a refused command until preempted and started again
    struct Pending { uint64_t pa; uint32_t queue; uint64_t id, sum; };
    std::vector<Pending> pending;
    std::function<uint32_t(const uint32_t*, uint32_t)> legacy; // FIFO commands in a buffer: words taken, 0 refused
    struct Context;
    std::function<bool(uint32_t, const uint32_t*, uint32_t, Context*)> dx; // the DX pipeline (emu_dx.h)

    struct Table { uint64_t root = 0; uint32_t bytes = 0, depth = kInvalid; };
    Table ot[6];
    // The copy of the device, serialized as in a MOB: per layer every level, rows of whole blocks
    struct Surface {
        uint32_t fmt = 0, flags = 0, w = 0, h = 0, d = 1, levels = 1, layers = 1, cpp = 0, bw = 1, bh = 1, mob = kInvalid;
        uint32_t samples = 1; // multisampled: one level, layer l's sample s in image l * samples + s
        std::vector<uint8_t> img;
        uint32_t lw(uint32_t l) const { return std::max(w >> l, 1u); }
        uint32_t lh(uint32_t l) const { return std::max(h >> l, 1u); }
        uint32_t ld(uint32_t l) const { return std::max(d >> l, 1u); }
        uint32_t pitch(uint32_t l) const { return (lw(l) + bw - 1) / bw * cpp; }
        uint32_t image(uint32_t l) const { return pitch(l) * ((lh(l) + bh - 1) / bh) * ld(l); }
        size_t offset(uint32_t layer, uint32_t level) const {
            size_t chain = 0, below = 0;
            for (uint32_t i = 0; i < levels; ++i) chain += image(i), below += i < level ? image(i) : 0;
            return chain * layer + below;
        }
    };
    std::map<uint32_t, Surface> surfaces;
    struct View { uint32_t sid, fmt, dim = 3, level = 0, layer = 0, layers = 1; };
    struct Context { uint32_t mob = kInvalid, cot_mob[12], cot_bytes[12] = {}; std::map<uint32_t, View> rt; };
    std::map<uint32_t, Context> contexts;
    // Screen targets (C:1416-1446): what target 0 shows after its last update, as 32-bit pixels
    struct Target { uint32_t w = 0, h = 0, sid = kInvalid; };
    std::map<uint32_t, Target> targets;
    std::vector<uint8_t> screen;
    uint32_t st_updates = 0;
    uint32_t buffers = 0, commands = 0, clears = 0, updates = 0, readbacks = 0, cotables = 0, queue_full = 0,
             cmd_errors = 0, preempted = 0, legacy_cmds = 0, max_queued = 0, depth_seen[3] = {};
    uint32_t fail_id = 0; // a command id the device refuses, for the recovery test

    void init(const Gb3dConfig& c) {
        *this = Gb3d{};
        cfg = c;
        devcaps.assign(262, 0);
        devcaps[0] = 1;                    // V:58 3D
        devcaps[19] = devcaps[20] = c.max_tex;
        devcaps[77] = c.max_contexts;
        devcaps[78] = c.max_surfaces;
        devcaps[95] = 1;                   // V:171 DXCONTEXT
        for (uint32_t f = 1; f <= 151; ++f) { // V:180-356 DXFMT: what the model knows the size of
            const uint32_t i = f <= 144 ? f + 99 : f >= 147 ? f + 105 : 0, bw = cpp_of(f) ? block_of(f) : 0;
            if (!i || !bw) continue;
            const bool depth = f == 61 || f == 76 || f == 80 || f == 134;
            devcaps[i] = 1 | 2 | (depth ? 8u : bw == 1 && f != 37 && f != 98 ? 4u : 0u); // no RGB9E5 targets in D3D10
        }
    }
    void fail(const char* what, uint64_t v = 0) {
        char b[160];
        snprintf(b, sizeof(b), "svga3d: %s (0x%llx)", what, static_cast<unsigned long long>(v));
        error(b);
    }
    static uint8_t* phys(uint64_t pa) { return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(pa)); }
    static uint64_t rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }
    static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

    // Registers 48, 49 (COMMAND_LOW/HIGH), 52 (DEV_CAP), 59 (CAP2): S:158-172
    bool reg_read(uint32_t r, uint32_t& v) {
        if (r == 52) return v = devcap_index < devcaps.size() ? devcaps[devcap_index] : 0, true;
        if (r == 59) return v = cfg.cap2, true;
        if (r == 55 || r == 56) return v = r == 55 ? cfg.st_max_w : cfg.st_max_h, true; // S:166-167
        return false;
    }
    bool reg_write(uint32_t r, uint32_t v) {
        if (r == 52) return devcap_index = v, true;
        if (r == 49) return command_high = v, true;
        if (r != 48) return false;
        submit(uint64_t{command_high} << 32 | (v & ~0x3fu), v & 0x3f);
        if (!cfg.lazy) poll();
        return true;
    }

    // The header must stay as it was until the status is written: the id and a sum of the commands are compared then
    uint64_t sum_of(const uint8_t* h) {
        const uint8_t* c = phys(rd64(h + 24)) + rd32(h + 32);
        uint64_t x = 1469598103934665603ull;
        for (uint32_t i = 0, n = rd32(h + 20) & ~3u; i < n && n <= (512u << 10); ++i) x = (x ^ c[i]) * 1099511628211ull;
        return x;
    }
    void submit(uint64_t pa, uint32_t queue) {
        uint8_t* h = phys(pa);
        if (pa & 0x3f) fail("header not 64-byte aligned", pa);
        if (rd32(h) != kNone) fail("status not cleared before submission", rd32(h));
        if (queue != 0x3f) {
            uint32_t queued = 0;
            for (const Pending& p : pending) queued += p.queue == queue;
            if (queued >= cfg.queue_depth) { // S:257, vmwgfx_cmdbuf.c:317: written before the register write returns
                ++queue_full;
                return __atomic_store_n(reinterpret_cast<uint32_t*>(h), uint32_t{kQueueFull}, __ATOMIC_RELEASE);
            }
            max_queued = std::max(max_queued, queued + 1);
        }
        pending.push_back({pa, queue, rd64(h + 8), sum_of(h)});
    }

    // T:1512-1520: PT64_0 one page, PT64_1 a table of 512 page numbers, PT64_2 a directory of tables
    uint8_t* page_of(uint32_t depth, uint64_t root, uint32_t bytes, uint32_t page) {
        if (uint64_t{page} * kPage >= bytes) return fail("page beyond the object", page), nullptr;
        uint64_t pn = 0;
        if (depth == 4) pn = page == 0 ? root : 0;
        else if (depth == 5) pn = page < 512 ? rd64(phys(root << 12) + page * 8) : 0;
        else if (depth == 6) {
            const uint64_t t = rd64(phys(root << 12) + (page / 512) * 8);
            pn = t ? rd64(phys(t << 12) + (page % 512) * 8) : 0;
        } else return fail("page table depth", depth), nullptr;
        if (!pn) return fail("page missing from the page table", page), nullptr;
        return phys(pn << 12);
    }
    bool walk(uint32_t depth, uint64_t root, uint32_t bytes) {
        if (depth < 4 || depth > 6 || !bytes) return fail("object format", uint64_t{depth} << 32 | bytes), false;
        if (depth == 6 && !(cfg.cap2 & 0x20)) fail("two-level table without the capability");
        ++depth_seen[depth - 4];
        for (uint32_t p = 0; p * kPage < bytes; ++p)
            if (!page_of(depth, root, bytes, p)) return false;
        return true;
    }
    template <class F> bool copy(uint32_t depth, uint64_t root, uint32_t bytes, uint32_t off, uint32_t n, F&& f) {
        if (off > bytes || n > bytes - off) return fail("access beyond the object", off), false;
        for (uint32_t done = 0; done < n;) {
            uint8_t* p = page_of(depth, root, bytes, (off + done) / kPage);
            if (!p) return false;
            const uint32_t in = (off + done) % kPage, k = std::min(n - done, kPage - in);
            f(p + in, done, k);
            done += k;
        }
        return true;
    }

    // The MOB table holds {ptDepth, sizeInBytes, base} per id (C:938-944)
    bool mob(uint32_t id, uint32_t& depth, uint32_t& bytes, uint64_t& root) {
        const Table& t = ot[0];
        if (t.depth == kInvalid || uint64_t{id} * 16 + 16 > t.bytes) return fail("MOB id beyond the table", id), false;
        uint8_t rec[16];
        copy(t.depth, t.root, t.bytes, id * 16, 16, [&](uint8_t* p, uint32_t o, uint32_t k) { memcpy(rec + o, p, k); });
        depth = rd32(rec), bytes = rd32(rec + 4), root = rd64(rec + 8);
        if (depth == kInvalid || !bytes) return fail("MOB not defined", id), false;
        return true;
    }
    void mob_record(uint32_t id, uint32_t depth, uint32_t bytes, uint64_t root) {
        uint8_t rec[16];
        memcpy(rec, &depth, 4), memcpy(rec + 4, &bytes, 4), memcpy(rec + 8, &root, 8);
        const Table& t = ot[0];
        copy(t.depth, t.root, t.bytes, id * 16, 16, [&](uint8_t* p, uint32_t o, uint32_t k) { memcpy(p, rec + o, k); });
    }
    bool mob_rw(uint32_t id, uint32_t off, uint8_t* host, uint32_t n, bool to_mob) {
        uint32_t depth, bytes;
        uint64_t root;
        if (!mob(id, depth, bytes, root)) return false;
        return copy(depth, root, bytes, off, n, [&](uint8_t* p, uint32_t o, uint32_t k) {
            if (to_mob) memcpy(p, host + o, k);
            else memcpy(host + o, p, k);
        });
    }
    bool mob_live(uint32_t id) {
        const Table& t = ot[0];
        if (t.depth == kInvalid || uint64_t{id} * 16 + 16 > t.bytes) return false;
        uint8_t rec[4];
        copy(t.depth, t.root, t.bytes, id * 16, 4, [&](uint8_t* p, uint32_t o, uint32_t k) { memcpy(rec + o, p, k); });
        return rd32(rec) != kInvalid && rd32(rec) != 0;
    }
    uint32_t mob_bytes(uint32_t id) {
        uint32_t depth = 0, bytes = 0;
        uint64_t root = 0;
        return mob(id, depth, bytes, root) ? bytes : 0;
    }

    // T:146-311: bytes of a block and its size in texels; 0 for formats the model does not know
    static uint32_t cpp_of(uint32_t fmt, uint32_t* bw = nullptr, uint32_t* bh = nullptr) {
        struct F { uint32_t first, last, bytes, block; };
        static const F t[] = {
            {1, 2, 4, 1}, {3, 3, 2, 1}, {8, 8, 2, 1}, {37, 37, 1, 1}, {46, 48, 16, 1}, {49, 52, 12, 1}, {53, 63, 8, 1},
            {64, 82, 4, 1}, {83, 91, 2, 1}, {92, 96, 1, 1}, {98, 98, 4, 1}, {101, 102, 8, 4}, {103, 106, 16, 4},
            {107, 109, 8, 4}, {110, 112, 16, 4}, {114, 117, 4, 1}, {122, 122, 16, 1}, {123, 125, 8, 1}, {126, 131, 4, 1},
            {132, 134, 2, 1}, {135, 135, 1, 1}, {136, 136, 8, 4}, {137, 138, 16, 4}, {139, 140, 2, 1}, {141, 142, 4, 1},
            {143, 143, 8, 4}, {144, 144, 16, 4}, {145, 145, 2, 1}, {146, 151, 16, 4},
        };
        for (const F& f : t)
            if (fmt >= f.first && fmt <= f.last) {
                if (bw) *bw = f.block, *bh = f.block;
                return f.bytes;
            }
        return 0;
    }
    static uint32_t block_of(uint32_t fmt) {
        uint32_t bw = 0, bh = 0;
        return cpp_of(fmt, &bw, &bh) ? bw : 0;
    }
    static uint8_t unorm8(float f) { return static_cast<uint8_t>(std::lround(std::fmin(std::fmax(f, 0.0f), 1.0f) * 255.0f)); }
    static uint32_t unorm(float f, uint32_t bits) {
        const float m = static_cast<float>((1u << bits) - 1u);
        return static_cast<uint32_t>(std::lround(std::fmin(std::fmax(f, 0.0f), 1.0f) * m));
    }
    static void encode(uint32_t fmt, const float c[4], uint8_t* px) {
        switch (fmt) {
        case 1: case 2: case 141: case 142: px[0] = unorm8(c[2]), px[1] = unorm8(c[1]), px[2] = unorm8(c[0]), px[3] = unorm8(c[3]); break;
        case 68: for (int i = 0; i < 4; ++i) px[i] = unorm8(c[i]); break;
        case 3: { const uint16_t v = static_cast<uint16_t>(unorm(c[0], 5) << 11 | unorm(c[1], 6) << 5 | unorm(c[2], 5)); memcpy(px, &v, 2); break; }
        case 131: memcpy(px, &c[0], 4); break;
        default: break;
        }
    }

    // Device queue buffers run at once; those of a context in order, none of a halted one
    void poll() {
        for (size_t i = 0; i < pending.size();) {
            const Pending p = pending[i];
            if (p.queue != 0x3f && p.queue < 2 && halted[p.queue]) { ++i; continue; }
            pending.erase(pending.begin() + static_cast<long>(i));
            if (rd64(phys(p.pa) + 8) != p.id || sum_of(phys(p.pa)) != p.sum) fail("buffer changed while queued", p.id);
            buffer(p.pa, p.queue);
            i = 0;
        }
    }

    // S:296-327: the header, 64-byte aligned, names `length` bytes at ptr.pa; status is written last
    void buffer(uint64_t pa, uint32_t queue) {
        uint8_t* h = phys(pa);
        auto status = [&](uint32_t s, uint32_t err = 0) {
            memcpy(h + 4, &err, 4);
            __atomic_store_n(reinterpret_cast<uint32_t*>(h), s, __ATOMIC_RELEASE);
        };
        ++buffers;
        for (int i = 10; i < 16; ++i)
            if (rd32(h + i * 4)) return fail("mustBeZero"), status(kHeaderError);
        const uint32_t flags = rd32(h + 16), length = rd32(h + 20), dx_cid = rd32(h + 36);
        if (length & 3 || length > (512u << 10)) return fail("length", length), status(kHeaderError);
        const uint8_t* c = phys(rd64(h + 24)) + rd32(h + 32);
        if (queue == 0x3f) return status(device_commands(c, length) ? kCompleted : kCommandError);
        if (queue > 1 || !running[queue]) return fail("queue not started", queue), status(kSubmitError);
        Context* ctx = nullptr;
        if (flags & 2) {
            auto it = contexts.find(dx_cid);
            if (it == contexts.end() || it->second.mob == kInvalid) return fail("DX buffer without a bound context", dx_cid), status(kCommandError);
            ctx = &it->second;
        }
        for (uint32_t off = 0; off < length;) {
            const uint32_t id = rd32(c + off);
            uint32_t words = 0;
            if (id < 1000) { // a FIFO command (S:635-660)
                ++commands, ++legacy_cmds;
                words = legacy ? legacy(reinterpret_cast<const uint32_t*>(c + off), (length - off) / 4) : 0;
                if (!words) return fail("FIFO command", id), ++cmd_errors, halted[queue] = true, status(kCommandError, off);
                off += words * 4;
                continue;
            }
            if (length - off < 8) return fail("truncated header"), status(kCommandError, off);
            const uint32_t size = rd32(c + off + 4);
            if (size & 3 || size > length - off - 8) return fail("command size", id), status(kCommandError, off);
            ++commands;
            if ((fail_id && id == fail_id) || !command(id, reinterpret_cast<const uint32_t*>(c + off + 8), size / 4, ctx))
                return ++cmd_errors, halted[queue] = true, status(kCommandError, off);
            off += 8 + size;
        }
        status(kCompleted);
    }
    // S:314-337: START_STOP_CONTEXT {enable, context}, PREEMPT {context, ignoreIDZero}
    bool device_commands(const uint8_t* c, uint32_t length) {
        if (length != 12) return fail("device context command", rd32(c)), false;
        const uint32_t cmd = rd32(c), a = rd32(c + 4), b = rd32(c + 8);
        if (cmd == 1) {
            if (b > 1) return fail("context to start", b), false;
            running[b] = a != 0, halted[b] = false;
            return true;
        }
        if (cmd == 2) { // the context's queued buffers come back unread
            if (a > 1) return fail("context to preempt", a), false;
            for (size_t i = 0; i < pending.size();)
                if (pending[i].queue == a) {
                    __atomic_store_n(reinterpret_cast<uint32_t*>(phys(pending[i].pa)), 5u, __ATOMIC_RELEASE);
                    pending.erase(pending.begin() + static_cast<long>(i)), ++preempted;
                } else ++i;
            return true;
        }
        return fail("device context command", cmd), false;
    }

    bool want(uint32_t n, uint32_t have, uint32_t id) { return n == have || (fail("body size", id), false); }

    bool command(uint32_t id, const uint32_t* b, uint32_t n, Context* ctx) {
        switch (id) {
        case 1115: { // SET_OTABLE_BASE64 {type, base64, size, valid, ptDepth} C:1097-1104
            if (!want(n, 6, id) || b[0] >= 6) return fail("table type", b[0]), false;
            const uint64_t root = b[1] | uint64_t{b[2]} << 32;
            if (b[5] == kInvalid && !b[3]) return ot[b[0]] = Table{}, true;
            if (b[3] % kPage || !walk(b[5], root, b[3])) return fail("table size", b[3]), false;
            ot[b[0]] = Table{root, b[3], b[5]};
            if (b[0] == 0) // a new MOB table starts empty
                for (uint32_t i = 0; i < b[3] / 16; ++i) mob_record(i, kInvalid, 0, 0);
            return true;
        }
        case 1135: { // DEFINE_GB_MOB64 {mobid, ptDepth, base64, size} C:1139-1144
            if (!want(n, 5, id)) return false;
            const uint64_t root = b[2] | uint64_t{b[3]} << 32;
            if (ot[0].depth == kInvalid || uint64_t{b[0]} * 16 + 16 > ot[0].bytes) return fail("MOB id", b[0]), false;
            if (mob_live(b[0])) return fail("MOB defined twice", b[0]), false;
            if (!walk(b[1], root, b[4])) return false;
            mob_record(b[0], b[1], b[4], root);
            return true;
        }
        case 1094: { // DESTROY_GB_MOB
            if (!want(n, 1, id) || !mob_live(b[0])) return fail("MOB to destroy", b[0]), false;
            for (auto& s : surfaces)
                if (s.second.mob == b[0]) return fail("MOB destroyed while a surface uses it", b[0]), false;
            for (auto& c : contexts) {
                if (c.second.mob == b[0]) return fail("MOB destroyed while a context uses it", b[0]), false;
                for (uint32_t t = 0; t < 12; ++t)
                    if (c.second.cot_bytes[t] && c.second.cot_mob[t] == b[0]) return fail("MOB destroyed while a table uses it", b[0]), false;
            }
            mob_record(b[0], kInvalid, 0, 0);
            return true;
        }
        case 1134: { // DEFINE_GB_SURFACE_V2 {sid, flags, format, mips, ms, filter, w, h, d, array, pad} C:1175-1185
            if (!want(n, 11, id)) return false;
            if (ot[1].depth == kInvalid || uint64_t{b[0]} * 64 + 64 > ot[1].bytes) return fail("surface id", b[0]), false;
            if (surfaces.count(b[0])) return fail("surface defined twice", b[0]), false;
            Surface n;
            n.cpp = cpp_of(b[2], &n.bw, &n.bh);
            n.flags = b[1], n.fmt = b[2], n.levels = b[3], n.w = b[6], n.h = b[7], n.d = b[8], n.layers = b[9];
            const uint32_t top = 32 - static_cast<uint32_t>(__builtin_clz(std::max({n.w, n.h, n.d})));
            const bool buffer = n.fmt == 37; // T:202 SVGA3D_BUFFER: width in bytes, one row
            if (!n.cpp || !n.levels || n.levels > top || b[4] > 1 || !n.w || !n.h || !n.d || !n.layers ||
                (!buffer && (n.w > cfg.max_tex || n.h > cfg.max_tex)) || (buffer && (n.h != 1 || n.d != 1 || n.levels != 1)) ||
                ((b[1] & 1) && n.layers % 6) || (n.d > 1 && n.layers > 1))
                return fail("surface description", b[2]), false;
            n.img.assign(n.offset(n.layers, 0), 0);
            surfaces[b[0]] = std::move(n);
            return true;
        }
        case 1239: { // DEFINE_GB_SURFACE_V3 {sid, flags64, format, mips, samples, pattern, quality, filter, w, h, d, array}
            // C:1189-1200; multisampled 2D surfaces at a devcap's count (V:327-348), the standard pattern (T:1532-1544)
            if (!want(n, 13, id)) return false;
            if (ot[1].depth == kInvalid || uint64_t{b[0]} * 64 + 64 > ot[1].bytes) return fail("surface id", b[0]), false;
            if (surfaces.count(b[0])) return fail("surface defined twice", b[0]), false;
            if (!(cfg.cap2 & 4)) return fail("DEFINE_GB_SURFACE_V3 without CAP2_DX2", id), false;
            Surface n;
            n.cpp = cpp_of(b[3], &n.bw, &n.bh);
            n.flags = b[1], n.fmt = b[3], n.levels = b[4], n.samples = b[5], n.w = b[9], n.h = b[10], n.d = b[11], n.layers = b[12];
            const bool ms = b[2] & 1, count = (n.samples == 2 && devcaps[245]) || (n.samples == 4 && devcaps[246]) ||
                                              (n.samples == 8 && devcaps[259]);
            const uint32_t dxf = n.fmt <= 144 ? devcaps[n.fmt + 99] : n.fmt >= 147 && n.fmt <= 151 ? devcaps[n.fmt + 105] : 0;
            if (!n.cpp || n.levels != 1 || !n.w || !n.h || n.d != 1 || !n.layers || n.w > cfg.max_tex || n.h > cfg.max_tex ||
                (b[2] & ~1u) || ms != (n.samples > 1) || (ms && (!count || !(dxf & (1u << 9)) || b[6] != 1 || b[7] > 1)) ||
                (b[1] & (1u | 1u << 15)) || b[8])
                return fail("surface description", b[3]), false;
            n.img.assign(n.offset(n.layers * n.samples, 0), 0);
            surfaces[b[0]] = std::move(n);
            return true;
        }
        case 1099: { // BIND_GB_SURFACE {sid, mobid}
            if (!want(n, 2, id) || !surfaces.count(b[0])) return fail("surface to bind", b[0]), false;
            Surface& s = surfaces[b[0]];
            if (b[1] != kInvalid && mob_bytes(b[1]) < s.img.size()) return fail("MOB too small for the surface", b[1]), false;
            s.mob = b[1];
            return true;
        }
        case 1098: // DESTROY_GB_SURFACE
            if (!want(n, 1, id) || !surfaces.erase(b[0])) return fail("surface to destroy", b[0]), false;
            return true;
        case 1101: { // UPDATE_GB_IMAGE {sid, face, mip, box x y z w h d} C:1253, in whole blocks
            if (!want(n, 9, id) || !surfaces.count(b[0])) return fail("surface to update", b[0]), false;
            Surface& s = surfaces[b[0]];
            if (s.mob == kInvalid || s.samples > 1 || b[1] >= s.layers || b[2] >= s.levels || b[3] > s.lw(b[2]) || b[4] > s.lh(b[2]) ||
                b[5] >= s.ld(b[2]) || b[6] > s.lw(b[2]) - b[3] || b[7] > s.lh(b[2]) - b[4] || b[8] > s.ld(b[2]) - b[5] ||
                b[3] % s.bw || b[4] % s.bh)
                return fail("update box", b[0]), false;
            ++updates;
            const uint32_t l = b[2], pitch = s.pitch(l), rows = (s.lh(l) + s.bh - 1) / s.bh;
            const size_t base = s.offset(b[1], l);
            for (uint32_t z = b[5]; z < b[5] + b[8]; ++z)
                for (uint32_t y = b[4] / s.bh; y < (b[4] + b[7] + s.bh - 1) / s.bh; ++y) {
                    const size_t at = base + (size_t{z} * rows + y) * pitch + b[3] / s.bw * s.cpp;
                    if (!mob_rw(s.mob, static_cast<uint32_t>(at), &s.img[at], (b[6] + s.bw - 1) / s.bw * s.cpp, false)) return false;
                }
            return true;
        }
        case 1102: case 1104: { // UPDATE_GB_SURFACE, READBACK_GB_SURFACE {sid}: every image
            if (!want(n, 1, id) || !surfaces.count(b[0])) return fail("surface to update or read back", b[0]), false;
            Surface& s = surfaces[b[0]];
            if (s.mob == kInvalid) return fail("surface without a MOB", b[0]), false;
            ++(id == 1102 ? updates : readbacks);
            return mob_rw(s.mob, 0, s.img.data(), static_cast<uint32_t>(s.img.size()), id == 1104);
        }
        case 1103: { // READBACK_GB_IMAGE {sid, face, mip}
            if (!want(n, 3, id) || !surfaces.count(b[0])) return fail("surface to read back", b[0]), false;
            Surface& s = surfaces[b[0]];
            if (s.mob == kInvalid || s.samples > 1 || b[1] >= s.layers || b[2] >= s.levels) return fail("readback image", b[0]), false;
            ++readbacks;
            const size_t at = s.offset(b[1], b[2]);
            return mob_rw(s.mob, static_cast<uint32_t>(at), &s.img[at], s.image(b[2]), true);
        }
        case 1124: // DEFINE_GB_SCREENTARGET {stid, width, height, xRoot, yRoot, flags, dpi}
            if (!want(n, 7, id) || ot[4].depth == kInvalid || uint64_t{b[0]} * 64 + 64 > ot[4].bytes || targets.count(b[0]) ||
                !b[1] || !b[2] || b[1] > cfg.st_max_w || b[2] > cfg.st_max_h)
                return fail("screen target to define", b[0]), false;
            targets[b[0]] = Target{b[1], b[2], kInvalid};
            if (b[0] == 0) screen.assign(size_t{b[1]} * b[2] * 4, 0);
            return true;
        case 1125: // DESTROY_GB_SCREENTARGET
            if (!want(n, 1, id) || !targets.erase(b[0])) return fail("screen target to destroy", b[0]), false;
            return true;
        case 1126: { // BIND_GB_SCREENTARGET {stid, image {sid, face, mip}}: a screen target surface of its size
            if (!want(n, 4, id) || !targets.count(b[0])) return fail("screen target to bind", b[0]), false;
            Target& t = targets[b[0]];
            if (b[1] != kInvalid) {
                auto it = surfaces.find(b[1]);
                if (it == surfaces.end() || !(it->second.flags & (1u << 16)) || it->second.w != t.w || it->second.h != t.h ||
                    it->second.cpp != 4 || b[2] || b[3])
                    return fail("surface of a screen target", b[1]), false;
            }
            t.sid = b[1];
            return true;
        }
        case 1127: { // UPDATE_GB_SCREENTARGET {stid, rect}
            if (!want(n, 5, id) || !targets.count(b[0])) return fail("screen target to update", b[0]), false;
            Target& t = targets[b[0]];
            if (t.sid == kInvalid || !surfaces.count(t.sid) || b[1] > t.w || b[2] > t.h || b[3] > t.w - b[1] || b[4] > t.h - b[2])
                return fail("screen target update", b[0]), false;
            const Surface& s = surfaces[t.sid];
            for (uint32_t y = b[2]; b[0] == 0 && y < b[2] + b[4]; ++y)
                memcpy(&screen[(size_t{y} * t.w + b[1]) * 4], &s.img[(size_t{y} * t.w + b[1]) * 4], size_t{b[3]} * 4);
            ++st_updates;
            return true;
        }
        case 1143: // DX_DEFINE_CONTEXT
            if (!want(n, 1, id) || ot[5].depth == kInvalid || uint64_t{b[0]} * 8 + 8 > ot[5].bytes || contexts.count(b[0]))
                return fail("context to define", b[0]), false;
            contexts[b[0]];
            return true;
        case 1145: { // DX_BIND_CONTEXT {cid, mobid, validContents}
            if (!want(n, 3, id) || !contexts.count(b[0])) return fail("context to bind", b[0]), false;
            if (b[1] != kInvalid && mob_bytes(b[1]) < 8192) return fail("context MOB", b[1]), false; // D:1644-1707
            contexts[b[0]].mob = b[1];
            return true;
        }
        case 1144: // DX_DESTROY_CONTEXT
            if (!want(n, 1, id) || !contexts.count(b[0])) return fail("context to destroy", b[0]), false;
            if (contexts[b[0]].mob != kInvalid) return fail("context destroyed while bound", b[0]), false;
            contexts.erase(b[0]);
            return true;
        case 1207: { // DX_SET_COTABLE {cid, mobid, type, validSizeInBytes} D:1555-1560
            if (!want(n, 4, id) || !contexts.count(b[0]) || b[2] >= 12) return fail("table to set", b[0]), false;
            Context& c = contexts[b[0]];
            if (c.mob == kInvalid) return fail("table of an unbound context", b[0]), false;
            const uint32_t bytes = b[1] == kInvalid ? 0 : mob_bytes(b[1]);
            if (b[1] != kInvalid && (!bytes || b[3] > bytes)) return fail("table MOB", b[1]), false;
            c.cot_mob[b[2]] = b[1], c.cot_bytes[b[2]] = bytes;
            ++cotables;
            if (b[2] == 0) { // the RT views come from the valid part of the new table (D:907-913)
                c.rt.clear();
                for (uint32_t v = 0; v + 1 <= b[3] / 32; ++v) {
                    uint8_t e[32];
                    if (!mob_rw(b[1], v * 32, e, 32, false)) return false;
                    if (rd32(e) != kInvalid) c.rt[v] = View{rd32(e), rd32(e + 4), rd32(e + 8), rd32(e + 12), rd32(e + 16), rd32(e + 20)};
                }
            }
            return true;
        }
        case 1208: { // DX_READBACK_COTABLE {cid, type}
            if (!want(n, 2, id) || !contexts.count(b[0]) || b[1] >= 12) return fail("table to read back", b[0]), false;
            Context& c = contexts[b[0]];
            if (!c.cot_bytes[b[1]]) return fail("read back of a missing table", b[1]), false;
            if (b[1] == 0)
                for (uint32_t v = 0; v < c.cot_bytes[0] / 32; ++v) {
                    uint32_t e[8] = {kInvalid, 0, 0, 0, 0, 0, 0, 0};
                    auto it = c.rt.find(v);
                    if (it != c.rt.end())
                        e[0] = it->second.sid, e[1] = it->second.fmt, e[2] = it->second.dim, e[3] = it->second.level,
                        e[4] = it->second.layer, e[5] = it->second.layers;
                    if (!mob_rw(c.cot_mob[0], v * 32, reinterpret_cast<uint8_t*>(e), 32, true)) return false;
                }
            return true;
        }
        case 1187: { // DX_DEFINE_RENDERTARGET_VIEW {view, sid, format, dimension, desc[3]} D:939-947
            if (!ctx || !want(n, 7, id)) return fail("view outside a DX buffer", id), false;
            if (uint64_t{b[0]} * 32 + 32 > ctx->cot_bytes[0]) return fail("view beyond its table", b[0]), false;
            if (ctx->rt.count(b[0]) || !surfaces.count(b[1])) return fail("view to define", b[0]), false;
            const Surface& vs = surfaces[b[1]];
            const bool vol = b[3] == 4;
            if (b[2] != vs.fmt || (b[3] != 3 && b[3] != 4) || (vol && vs.samples > 1) || b[4] >= vs.levels || !b[6] ||
                uint64_t{b[5]} + b[6] > (vol ? vs.ld(b[4]) : vs.layers))
                return fail("view description", b[0]), false;
            ctx->rt[b[0]] = View{b[1], b[2], b[3], b[4], b[5], b[6]};
            return true;
        }
        case 1188: // DX_DESTROY_RENDERTARGET_VIEW
            if (!ctx || !want(n, 1, id) || !ctx->rt.erase(b[0])) return fail("view to destroy", b[0]), false;
            return true;
        case 1176: { // DX_CLEAR_RENDERTARGET_VIEW {view, rgba float} D:566-569
            if (!ctx || !want(n, 5, id) || !ctx->rt.count(b[0])) return fail("view to clear", b[0]), false;
            if (dx) return ++clears, dx(id, b, n, ctx); // every format and image of the view
            const View v = ctx->rt[b[0]];
            if (!surfaces.count(v.sid)) return fail("view of a destroyed surface", v.sid), false;
            Surface& s = surfaces[v.sid];
            float c[4];
            memcpy(c, b + 1, 16);
            uint8_t px[4];
            encode(v.fmt, c, px);
            for (size_t i = 0; i < s.image(0); i += s.cpp) memcpy(&s.img[i], px, s.cpp);
            ++clears;
            return true;
        }
        default:
            if (dx) return dx(id, b, n, ctx);
            fail("unknown command", id);
            return false;
        }
    }

    size_t live_mobs() {
        size_t k = 0;
        for (uint32_t i = 0; ot[0].depth != kInvalid && i < ot[0].bytes / 16; ++i) k += mob_live(i);
        return k;
    }
};

} // namespace svgaemu
