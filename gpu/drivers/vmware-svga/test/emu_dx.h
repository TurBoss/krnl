// VMware SVGA3D host model: the DX pipeline of a context, its draws run by the shared software pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "core/util/sw_pipe.h"
#include "drivers/vmware-svga/test/emu3d.h"
#include "drivers/vmware-svga/test/sm4_decode.h"

#include <array>
#include <memory>

// Written from the command layouts of svga3d_dx.h (D:) and svga3d_types.h (T:) with Direct3D 10 semantics: the state
// becomes a gpu::pipe::State over copies of the surfaces, the SM4 shaders become IR by the decoder of this directory.
namespace svgaemu {

namespace P = gpu::pipe;
using abi::PipeFmt;

// T:143-328 by the names of the formats
inline PipeFmt pipe_fmt(uint32_t f) {
    switch (f) {
    case 141: case 142: return PipeFmt::kB8G8R8A8Unorm;
    case 68: return PipeFmt::kR8G8B8A8Unorm;
    case 69: return PipeFmt::kR8G8B8A8Srgb;
    case 139: return PipeFmt::kB5G6R5Unorm;
    case 140: return PipeFmt::kB5G5R5A1Unorm;
    case 93: return PipeFmt::kR8Unorm;
    case 84: return PipeFmt::kR8G8Unorm;
    case 122: return PipeFmt::kR32G32B32A32Float;
    case 123: return PipeFmt::kR16G16B16A16Float;
    case 125: return PipeFmt::kR32G32Float;
    case 50: return PipeFmt::kR32G32B32Float;
    case 131: return PipeFmt::kR32Float;
    case 47: return PipeFmt::kR32G32B32A32Uint;
    case 70: return PipeFmt::kR8G8B8A8Uint;
    case 77: return PipeFmt::kR32Uint;
    case 126: return PipeFmt::kR10G10B10A2Unorm;
    case 136: return PipeFmt::kBc1Unorm;
    case 137: return PipeFmt::kBc2Unorm;
    case 138: return PipeFmt::kBc3Unorm;
    case 76: return PipeFmt::kZ32Float;
    case 80: case 81: return PipeFmt::kZ24UnormS8Uint;
    case 134: return PipeFmt::kZ16Unorm;
    case 88: return PipeFmt::kR16Unorm;
    case 90: return PipeFmt::kR16Snorm;
    case 129: return PipeFmt::kR16G16Unorm;
    case 130: return PipeFmt::kR16G16Snorm;
    case 124: return PipeFmt::kR16G16B16A16Unorm;
    case 55: return PipeFmt::kR16G16B16A16Snorm;
    case 95: return PipeFmt::kR8Snorm;
    case 132: return PipeFmt::kR8G8Snorm;
    case 127: return PipeFmt::kR8G8B8A8Snorm;
    case 133: return PipeFmt::kR16Float;
    case 128: return PipeFmt::kR16G16Float;
    case 66: return PipeFmt::kR11G11B10Float;
    case 98: return PipeFmt::kR9G9B9E5Float;
    case 94: return PipeFmt::kR8Uint;
    case 96: return PipeFmt::kR8Sint;
    case 85: return PipeFmt::kR8G8Uint;
    case 86: return PipeFmt::kR8G8Sint;
    case 71: return PipeFmt::kR8G8B8A8Sint;
    case 89: return PipeFmt::kR16Uint;
    case 91: return PipeFmt::kR16Sint;
    case 73: return PipeFmt::kR16G16Uint;
    case 74: return PipeFmt::kR16G16Sint;
    case 54: return PipeFmt::kR16G16B16A16Uint;
    case 56: return PipeFmt::kR16G16B16A16Sint;
    case 78: return PipeFmt::kR32Sint;
    case 58: return PipeFmt::kR32G32Uint;
    case 59: return PipeFmt::kR32G32Sint;
    case 51: return PipeFmt::kR32G32B32Uint;
    case 52: return PipeFmt::kR32G32B32Sint;
    case 48: return PipeFmt::kR32G32B32A32Sint;
    case 65: return PipeFmt::kR10G10B10A2Uint;
    default: return PipeFmt::kNone;
    }
}

// Sample shading: the sample index read and every interpolated input at the sample
inline bool sample_shaded(const gpu::shader::Module& m) {
    namespace SH = gpu::shader;
    bool sid = false;
    for (const SH::Io& i : m.inputs) {
        sid |= i.sem == SH::Sem::kSampleId;
        if ((i.sem == SH::Sem::kGeneric || i.sem == SH::Sem::kFragCoord) &&
            i.interp != SH::Interp::kFlat && !i.sample) return false;
    }
    return sid;
}

struct DxModel {
    static constexpr uint32_t kInvalid = Gb3d::kInvalid;
    Gb3d& g;
    struct Shader { uint32_t type = 0, bytes = 0; bool bound = false; gpu::shader::Module m; };
    struct Cb { uint32_t sid = kInvalid, off = 0, size = 0; };
    struct Vb { uint32_t sid = kInvalid, stride = 0, off = 0; };
    struct So { uint32_t sid = kInvalid, base = 0, size = 0; }; // the range from the last explicit offset
    struct State {
        uint32_t vs = kInvalid, ps = kInvalid, gs = kInvalid, layout = kInvalid, topo = 0, dsv = kInvalid, nrt = 0, rtv[8] = {};
        Cb cb[3][16]; // VS, PS, GS (T:1253-1262 shader types 1, 2, 3)
        uint32_t srv[3][128], samp[3][16];
        Vb vb[32];
        uint32_t ib_sid = kInvalid, ib_fmt = 0, ib_off = 0;
        uint32_t blend = kInvalid, bmask = ~0u, ds = kInvalid, sref = 0, rs = kInvalid;
        float bf[4] = {}, vp[6] = {};
        int32_t sc[4] = {};
        uint32_t so = kInvalid; // stream output definition, D:1497-1527
        So sot[4];
        State() {
            for (auto& s : srv) for (uint32_t& v : s) v = kInvalid;
            for (auto& s : samp) for (uint32_t& v : s) v = kInvalid;
        }
    };
    std::map<uint32_t, std::vector<uint32_t>> obj[12]; // definitions by table, D:1492-1506 order
    std::map<uint32_t, Shader> shaders;
    // D:437-479 queries: T:1293-1311 type, the MOB and offset of its state and result; counters while begun
    struct Query { uint32_t type = 0, mob = kInvalid, off = 0; bool active = false; uint64_t r[11] = {}; };
    std::map<uint32_t, Query> queries;
    // Stream output targets: D3D's filled size of each surface (offset ~0 appends there)
    std::map<uint32_t, uint32_t> so_filled, so_base;
    uint32_t query_ends = 0, so_appends = 0;
    State st;
    uint32_t draws = 0, decoded = 0, gs_draws = 0, so_draws = 0, resolves = 0, ms_draws = 0, sample_draws = 0;
    size_t most[12] = {}, most_shaders = 0; // the most objects of each table, and shaders, defined at once
    std::string decode_error;

    explicit DxModel(Gb3d& gb) : g(gb) {}

    static constexpr uint32_t kEntry[12] = {32, 32, 32, 1024, 128, 16, 32, 64, 2048, 16, 32, 64};

    bool fit(Gb3d::Context* c, uint32_t type, uint32_t id) {
        return c && uint64_t{id} * kEntry[type] + kEntry[type] <= c->cot_bytes[type];
    }

    bool command(uint32_t id, const uint32_t* b, uint32_t n, Gb3d::Context* c) {
        auto define = [&](uint32_t type, uint32_t words) {
            if (!c || n < words || !fit(c, type, b[0]) || obj[type].count(b[0])) return g.fail("object to define", id), false;
            obj[type][b[0]] = std::vector<uint32_t>(b + 1, b + n);
            most[type] = std::max(most[type], obj[type].size());
            return true;
        };
        // What the context binds is unbound before it goes (as vmwgfx scrubs bindings)
        auto bound = [&](uint32_t type, uint32_t v) {
            bool on = (type == 3 && st.layout == v) || (type == 4 && st.blend == v) || (type == 5 && st.ds == v) ||
                      (type == 6 && st.rs == v) || (type == 8 && st.so == v);
            for (const auto& t : st.samp)
                for (uint32_t u : t) on |= type == 7 && u == v;
            return on;
        };
        auto destroy = [&](uint32_t type) {
            if (!c || n != 1 || bound(type, b[0]) || !obj[type].erase(b[0])) return g.fail("object to destroy", id), false;
            return true;
        };
        switch (id) {
        case 1185: return define(2, 8);
        case 1186: return destroy(2);
        case 1189: return define(1, 8);
        case 1190: return destroy(1);
        case 1191: return (n - 1) % 6 == 0 && define(3, 1);
        case 1192: return destroy(3);
        case 1193: return define(4, 26);
        case 1194: return destroy(4);
        case 1195: return define(5, 5);
        case 1196: return destroy(5);
        case 1197: return define(6, 8);
        case 1198: return destroy(6);
        case 1199: return define(7, 11);
        case 1200: return destroy(7);
        case 1204: { // DX_DEFINE_STREAMOUTPUT {soid, entries, decl[64] {slot, register, mask, stream}, strides[4], rasterized}
            if (n != 263 || b[1] > 64) return g.fail("stream output definition", n), false;
            for (uint32_t i = 0; i < b[1]; ++i) {
                const uint32_t* e = b + 2 + 4 * i, mk = e[2] & 255;
                if (e[0] >= 4 || !mk || ((mk >> __builtin_ctz(mk)) & ((mk >> __builtin_ctz(mk)) + 1)) || e[3])
                    return g.fail("stream output declaration", i), false;
            }
            return define(8, 263);
        }
        case 1205: return destroy(8);
        case 1206: // DX_SET_STREAMOUTPUT {soid}
            if (n != 1 || (b[0] != kInvalid && !obj[8].count(b[0]))) return g.fail("stream output to set", b[0]), false;
            st.so = b[0];
            return true;
        case 1173: // DX_SET_SOTARGETS {pad, {sid, offset, size}...} D:521-533; offset ~0 appends (Mesa's svga_pipe_streamout.c:452)
            if (n < 1 || (n - 1) % 3 || (n - 1) / 3 > 4) return g.fail("stream output targets", n), false;
            for (uint32_t i = 0; i < 4; ++i) st.sot[i] = So{};
            for (uint32_t i = 0; i < (n - 1) / 3; ++i) {
                const uint32_t* t = b + 1 + 3 * i;
                if (t[0] == kInvalid) continue;
                if (!g.surfaces.count(t[0]) || !(g.surfaces[t[0]].flags & (1u << 26))) // T:330-389 BIND_STREAM_OUTPUT
                    return g.fail("stream output target", t[0]), false;
                if (t[1] != kInvalid) so_filled[t[0]] = t[1];
                else if (!so_filled.count(t[0])) return g.fail("stream output appended to a fresh target", t[0]), false;
                else ++so_appends;
                // the range of an appending target is that of its first draw: the filled size within it
                So& o = st.sot[i];
                o.sid = t[0], o.base = t[1] != kInvalid ? t[1] : so_base[t[0]], o.size = t[2];
                so_base[t[0]] = o.base;
                if (uint64_t{o.base} + o.size > g.surfaces[t[0]].img.size() || so_filled[t[0]] < o.base)
                    return g.fail("stream output target range", t[0]), false;
            }
            return true;
        case 1165: // DX_DEFINE_QUERY {qid, type, flags}: occlusion64, pipeline statistics, stream output statistics
            if (!c || n != 3 || !fit(c, 9, b[0]) || queries.count(b[0]) || (b[1] != 3 && b[1] != 5 && b[1] != 7) || b[2])
                return g.fail("query to define", b[0]), false;
            queries[b[0]].type = b[1];
            return true;
        case 1166:
            if (n != 1 || !queries.count(b[0]) || queries[b[0]].active) return g.fail("query to destroy", b[0]), false;
            queries.erase(b[0]);
            return true;
        case 1167: case 1168: // BIND_QUERY {qid, mobid}, SET_QUERY_OFFSET {qid, offset}
            if (n != 2 || !queries.count(b[0]) || queries[b[0]].active || (id == 1168 && b[1] % 8))
                return g.fail("query binding", b[0]), false;
            (id == 1167 ? queries[b[0]].mob : queries[b[0]].off) = b[1];
            return true;
        case 1169: { // BEGIN_QUERY {qid}: the counters restart
            if (n != 1 || !queries.count(b[0]) || queries[b[0]].active || queries[b[0]].mob == kInvalid)
                return g.fail("query to begin", b[0]), false;
            Query& q = queries[b[0]];
            q.active = true;
            for (uint64_t& v : q.r) v = 0;
            return true;
        }
        case 1170: case 1171: // END_QUERY, READBACK_QUERY {qid}: state and result into the MOB
            if (n != 1 || !queries.count(b[0]) || (queries[b[0]].active != (id == 1170))) return g.fail("query to end", b[0]), false;
            queries[b[0]].active = false;
            return query_write(queries[b[0]]);
        case 1201: // DX_DEFINE_SHADER {shid, type, bytes}
            if (!c || n != 3 || !fit(c, 10, b[0]) || shaders.count(b[0]) || b[1] < 1 || b[1] > 3)
                return g.fail("shader to define", b[0]), false;
            shaders[b[0]].type = b[1], shaders[b[0]].bytes = b[2];
            most_shaders = std::max(most_shaders, shaders.size());
            return true;
        case 1202:
            if (!c || n != 1 || st.vs == b[0] || st.ps == b[0] || st.gs == b[0] || !shaders.erase(b[0]))
                return g.fail("shader to destroy", b[0]), false;
            return true;
        case 1203: { // DX_BIND_SHADER {cid, shid, mobid, offset}: the tokens are read and decoded now
            if (n != 4 || !g.contexts.count(b[0]) || !shaders.count(b[1])) return g.fail("shader to bind", b[1]), false;
            Shader& s = shaders[b[1]];
            std::vector<uint32_t> tok(s.bytes / 4);
            if (s.bytes % 4 || !g.mob_rw(b[2], b[3], reinterpret_cast<uint8_t*>(tok.data()), s.bytes, false)) return false;
            s.m = gpu::shader::Module{};
            const char* err = sm4::decode(tok.data(), tok.size(), s.m);
            using St = gpu::shader::Stage;
            if (!err && s.m.stage != (s.type == 1 ? St::kVertex : s.type == 2 ? St::kFragment : St::kGeometry)) err = "program type";
            if (err) return decode_error = err, g.fail("shader tokens", b[1]), false;
            const char* verr = nullptr;
            if (!gpu::shader::validate(s.m, &verr)) return decode_error = verr ? verr : "?", g.fail("decoded shader", b[1]), false;
            s.bound = true, ++decoded;
            return true;
        }
        case 1150: // DX_SET_SHADER {shid, type}
            if (n != 2 || b[1] < 1 || b[1] > 3 || (b[0] != kInvalid && (!shaders.count(b[0]) || shaders[b[0]].type != b[1])))
                return g.fail("shader to set", b[0]), false;
            (b[1] == 1 ? st.vs : b[1] == 2 ? st.ps : st.gs) = b[0];
            return true;
        case 1148: // DX_SET_SINGLE_CONSTANT_BUFFER {slot, type, sid, offset, size}
            if (n != 5 || b[0] >= 16 || b[1] < 1 || b[1] > 3 || (b[2] != kInvalid && !g.surfaces.count(b[2])) ||
                b[4] > 65536 || b[3] % 16)
                return g.fail("constant buffer", b[0]), false;
            st.cb[b[1] - 1][b[0]] = Cb{b[2], b[3], b[4]};
            return true;
        case 1149: case 1151: { // SET_SHADER_RESOURCES / SET_SAMPLERS {start, type, ids...}
            const uint32_t lim = id == 1149 ? 128 : 16;
            if (n < 2 || b[1] < 1 || b[1] > 3 || b[0] + (n - 2) > lim) return g.fail("views or samplers", id), false;
            for (uint32_t i = 2; i < n; ++i) (id == 1149 ? st.srv[b[1] - 1] : st.samp[b[1] - 1])[b[0] + i - 2] = b[i];
            return true;
        }
        case 1157: st.layout = b[0]; return n == 1;
        case 1158: { // SET_VERTEX_BUFFERS {start, {sid, stride, offset}...}
            if (n < 1 || (n - 1) % 3 || b[0] + (n - 1) / 3 > 32) return g.fail("vertex buffers", id), false;
            for (uint32_t i = 0; i < (n - 1) / 3; ++i) st.vb[b[0] + i] = Vb{b[1 + 3 * i], b[2 + 3 * i], b[3 + 3 * i]};
            return true;
        }
        case 1159: // SET_INDEX_BUFFER {sid, format, offset}: R16_UINT or R32_UINT
            if (n != 3 || (b[1] != 89 && b[1] != 77)) return g.fail("index buffer", b[1]), false;
            st.ib_sid = b[0], st.ib_fmt = b[1], st.ib_off = b[2];
            return true;
        case 1160: st.topo = b[0]; return n == 1 && b[0] >= 1 && b[0] <= 10 && b[0] != 6; // T:1145-1157, no fans
        case 1161: // SET_RENDERTARGETS {dsv, rtv...}
            if (n < 1 || n > 9) return g.fail("render targets", n), false;
            st.dsv = b[0], st.nrt = n - 1;
            for (uint32_t i = 1; i < n; ++i) st.rtv[i - 1] = b[i];
            return true;
        case 1162: // SET_BLEND_STATE {id, factor[4], mask}
            if (n != 6) return g.fail("blend state", n), false;
            st.blend = b[0], memcpy(st.bf, b + 1, 16), st.bmask = b[5];
            return true;
        case 1163: st.ds = b[0], st.sref = b[1]; return n == 2;
        case 1164: st.rs = b[0]; return n == 1;
        case 1174: // SET_VIEWPORTS {pad, {x, y, w, h, min, max}}: one
            if (n != 7) return g.fail("viewports", n), false;
            memcpy(st.vp, b + 1, 24);
            return true;
        case 1175:
            if (n != 5) return g.fail("scissors", n), false;
            memcpy(st.sc, b + 1, 16);
            return true;
        case 1177: return clear_dsv(b, n);
        case 1176: return clear_rtv(b, c);
        case 1209: return buffer_copy(b, n);
        case 1178: return copy_region(b, n);
        case 1240: return resolve(b, n);
        case 1152: case 1153: case 1154: case 1155: return draw(id, b, n, c);
        default: return g.fail("unknown command", id), false;
        }
    }

    // T:1400-1406 SUCCEEDED, then the result 8-byte aligned: T:1382-1384 occlusion64, T:1369-1372 written and
    // required primitives, T:1346-1358 the 11 pipeline statistics
    bool query_write(const Query& q) {
        const uint32_t words = q.type == 7 ? 1 : q.type == 5 ? 2 : 11;
        std::vector<uint8_t> out(8 + 8 * words);
        out[0] = 1;
        memcpy(&out[8], q.r, 8 * words);
        ++query_ends;
        return g.mob_rw(q.mob, q.off, out.data(), static_cast<uint32_t>(out.size()), true);
    }

    bool buffer_copy(const uint32_t* b, uint32_t n) { // {dst, src, destX, srcX, width}
        if (n != 5 || !g.surfaces.count(b[0]) || !g.surfaces.count(b[1])) return g.fail("buffer copy", n), false;
        auto& d = g.surfaces[b[0]].img;
        auto& s = g.surfaces[b[1]].img;
        if (uint64_t{b[2]} + b[4] > d.size() || uint64_t{b[3]} + b[4] > s.size()) return g.fail("buffer copy range", b[4]), false;
        memmove(&d[b[2]], &s[b[3]], b[4]);
        return true;
    }

    // {dst, dst subresource, src, src subresource, format} D:677-683: a multisampled subresource averaged into a
    // single-sampled one of its size, both of the format (D3D11 ResolveSubresource: not of integer or depth formats)
    bool resolve(const uint32_t* b, uint32_t n) {
        if (n != 5 || !g.surfaces.count(b[0]) || !g.surfaces.count(b[2])) return g.fail("resolve", n), false;
        const Gb3d::Surface& ds = g.surfaces[b[0]];
        const Gb3d::Surface& ss = g.surfaces[b[2]];
        const uint32_t dl = b[1] % ds.levels, dlay = b[1] / ds.levels;
        const PipeFmt f = pipe_fmt(b[4]);
        if (ss.samples < 2 || ds.samples != 1 || ds.d != 1 || b[3] >= ss.layers || dlay >= ds.layers || ds.fmt != b[4] ||
            ss.fmt != b[4] || ds.lw(dl) != ss.w || ds.lh(dl) != ss.h || f == PipeFmt::kNone || P::fmt_is_integer(f) ||
            P::fmt_info(f).kind == P::kDepth)
            return g.fail("resolve description", b[4]), false;
        std::vector<uint8_t> vram;
        Img di, si;
        if (!image(vram, b[0], b[4], dl, dlay, di) || !image(vram, b[2], b[4], 0, b[3], si)) return false;
        P::Blit bl;
        bl.dst[2] = bl.src[2] = static_cast<int32_t>(ss.w), bl.dst[3] = bl.src[3] = static_cast<int32_t>(ss.h);
        bl.clip = {0, 0, ss.w, ss.h};
        if (!gpu::sw::sw_pipe_blit_region(vram.data(), vram.size(), di.s, si.s, bl)) return g.fail("resolve", b[4]), false;
        put_back(vram, di);
        ++resolves;
        return true;
    }

    // {dst, dst subresource, src, src subresource, box {x, y, z, w, h, d, srcx, srcy, srcz}} D:581-587, T:78-88
    bool copy_region(const uint32_t* b, uint32_t n) {
        if (n != 13 || !g.surfaces.count(b[0]) || !g.surfaces.count(b[2])) return g.fail("copy region", n), false;
        Gb3d::Surface& ds = g.surfaces[b[0]];
        const Gb3d::Surface& ss = g.surfaces[b[2]];
        const uint32_t dl = b[1] % ds.levels, dlay = b[1] / ds.levels, sl = b[3] % ss.levels, slay = b[3] / ss.levels;
        const uint32_t* x = b + 4;
        if (ds.cpp != ss.cpp || ds.bw != ss.bw || ds.bh != ss.bh || dlay >= ds.layers || slay >= ss.layers || ds.samples > 1 || ss.samples > 1 ||
            uint64_t{x[0]} + x[3] > ds.lw(dl) || uint64_t{x[1]} + x[4] > ds.lh(dl) || uint64_t{x[2]} + x[5] > ds.ld(dl) ||
            uint64_t{x[6]} + x[3] > ss.lw(sl) || uint64_t{x[7]} + x[4] > ss.lh(sl) || uint64_t{x[8]} + x[5] > ss.ld(sl) ||
            x[0] % ds.bw || x[1] % ds.bh || x[6] % ds.bw || x[7] % ds.bh)
            return g.fail("copy region box", b[0]), false;
        const std::vector<uint8_t> from = ss.img; // the source as before, also when it is the destination
        const uint32_t drows = (ds.lh(dl) + ds.bh - 1) / ds.bh, srows = (ss.lh(sl) + ss.bh - 1) / ss.bh;
        const uint32_t row = (x[3] + ds.bw - 1) / ds.bw * ds.cpp;
        for (uint32_t z = 0; z < x[5]; ++z)
            for (uint32_t y = 0; y < (x[4] + ds.bh - 1) / ds.bh; ++y) {
                const size_t to = ds.offset(dlay, dl) + (size_t{x[2] + z} * drows + x[1] / ds.bh + y) * ds.pitch(dl) + x[0] / ds.bw * ds.cpp;
                const size_t at = ss.offset(slay, sl) + (size_t{x[8] + z} * srows + x[7] / ss.bh + y) * ss.pitch(sl) + x[6] / ss.bw * ss.cpp;
                memcpy(&ds.img[to], &from[at], row);
            }
        return true;
    }

    // An image of a surface as a linear pipe surface in the arena
    struct Img { uint32_t sid, level, layer, off; P::Surface s; };
    static uint32_t place(std::vector<uint8_t>& vram, const uint8_t* p, size_t n) {
        const size_t at = (vram.size() + 255) & ~size_t{255};
        vram.resize(at + n + 256);
        if (p) memcpy(&vram[at], p, n);
        return static_cast<uint32_t>(at);
    }
    // layers: of a layered view, from layer on as one span with every level between them
    bool image(std::vector<uint8_t>& vram, uint32_t sid, uint32_t fmt, uint32_t level, uint32_t layer, Img& out, uint32_t layers = 1) {
        if (!g.surfaces.count(sid)) return g.fail("view of a missing surface", sid), false;
        const Gb3d::Surface& s = g.surfaces[sid];
        const bool vol = s.d > 1;
        if (level >= s.levels || !layers || uint64_t{layer} + layers > (vol ? s.ld(level) : s.layers))
            return g.fail("view beyond its surface", sid), false;
        const size_t rows = (s.lh(level) + s.bh - 1) / s.bh, bytes = size_t{s.pitch(level)} * rows;
        // Multisampled: the layer's samples one after another, as the software pipe's sample planes
        const size_t at = s.offset(vol ? 0 : layer * s.samples, level) + (vol ? bytes * layer : 0);
        const size_t stride = vol ? bytes : layers > 1 ? s.offset(s.samples, level) - s.offset(0, level) : 0;
        const size_t span = stride * (layers - 1) + bytes * s.samples;
        out.sid = sid, out.level = level, out.layer = layer;
        out.off = place(vram, &s.img[at], span);
        out.s.mem = {out.off, span}, out.s.width = s.lw(level), out.s.height = s.lh(level), out.s.pitch = s.pitch(level);
        out.s.samples = s.samples, out.s.sample_stride = bytes, out.s.layers = layers, out.s.layer_stride = stride;
        out.s.fmt = pipe_fmt(fmt);
        return out.s.fmt != PipeFmt::kNone || (g.fail("view format", fmt), false);
    }
    void put_back(const std::vector<uint8_t>& vram, const Img& im) {
        Gb3d::Surface& s = g.surfaces[im.sid];
        const bool vol = s.d > 1;
        const size_t at = s.offset(vol ? 0 : im.layer * s.samples, im.level) + (vol ? im.s.sample_stride * im.layer : 0);
        memcpy(&s.img[at], &vram[im.off], im.s.mem.size);
    }

    bool clear_dsv(const uint32_t* b, uint32_t n) { // {flags | stencil << 16, dsv, depth} D:572-577
        if (n != 3 || !obj[1].count(b[1])) return g.fail("depth view to clear", n), false;
        const auto& v = obj[1][b[1]];
        for (uint32_t l = 0; l < v[5]; ++l) { // every layer of the view
            std::vector<uint8_t> vram;
            Img im;
            if (!image(vram, v[0], v[1], v[3], v[4] + l, im)) return false;
            P::State ps;
            ps.zs = im.s;
            P::Clear cl;
            cl.mask = ((b[0] & 1) ? abi::kPipeClearDepth : 0u) | ((b[0] & 2) ? abi::kPipeClearStencil : 0u) | abi::kPipeClearNoMasks;
            memcpy(&cl.depth, b + 2, 4);
            cl.stencil = static_cast<uint8_t>(b[0] >> 16);
            if (!gpu::sw::sw_pipe_clear(vram.data(), vram.size(), ps, cl)) return g.fail("depth clear", b[1]), false;
            put_back(vram, im);
        }
        return true;
    }

    bool clear_rtv(const uint32_t* b, Gb3d::Context* c) { // {view, rgba} D:566-569: integer formats take the values converted
        const Gb3d::View v = c->rt[b[0]];
        for (uint32_t l = 0; l < v.layers; ++l) { // every layer of the view
            std::vector<uint8_t> vram;
            Img im;
            if (!image(vram, v.sid, v.fmt, v.level, v.layer + l, im)) return false;
            P::State ps;
            ps.ncolor = 1, ps.color[0] = im.s;
            P::Clear cl;
            cl.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
            memcpy(cl.color, b + 1, 16);
            const bool sint = P::fmt_info(im.s.fmt).kind == P::kSint;
            for (int k = 0; k < 4; ++k)
                cl.color_bits[k] = sint ? static_cast<uint32_t>(static_cast<int32_t>(cl.color[k])) : static_cast<uint32_t>(cl.color[k]);
            if (!gpu::sw::sw_pipe_clear(vram.data(), vram.size(), ps, cl)) return g.fail("colour clear", b[0]), false;
            put_back(vram, im);
        }
        return true;
    }

    static uint32_t byte(uint32_t w, uint32_t i) { return w >> (8 * i) & 255; }
    static abi::PipeWrap wrap(uint32_t a) { // T:1020-1027
        switch (a) {
        case 1: return abi::PipeWrap::kRepeat;
        case 2: return abi::PipeWrap::kMirroredRepeat;
        case 4: return abi::PipeWrap::kClampToBorder;
        case 5: return abi::PipeWrap::kMirrorClampToEdge;
        default: return abi::PipeWrap::kClampToEdge;
        }
    }
    static abi::PipeBlendFactor factor(uint32_t f) { // T:757-777
        using F = abi::PipeBlendFactor;
        static constexpr F kF[20] = {F::kOne, F::kZero, F::kOne, F::kSrcColor, F::kOneMinusSrcColor, F::kSrcAlpha,
                                     F::kOneMinusSrcAlpha, F::kDstAlpha, F::kOneMinusDstAlpha, F::kDstColor,
                                     F::kOneMinusDstColor, F::kSrcAlphaSaturate, F::kConstColor, F::kOneMinusConstColor,
                                     F::kSrc1Color, F::kOneMinusSrc1Color, F::kSrc1Alpha, F::kOneMinusSrc1Alpha,
                                     F::kConstAlpha, F::kOneMinusConstAlpha};
        return f < 20 ? kF[f] : F::kOne;
    }

    bool draw(uint32_t id, const uint32_t* b, uint32_t n, Gb3d::Context* c) {
        if (!c) return g.fail("draw outside a DX buffer", id), false;
        const uint32_t want = id == 1152 ? 2 : id == 1153 ? 3 : id == 1154 ? 4 : 5;
        if (n != want) return g.fail("draw body", id), false;
        // Without a PS only stream output: no targets (depth-only draws are not modelled)
        bool targets = st.dsv != kInvalid;
        for (uint32_t i = 0; i < st.nrt; ++i) targets |= st.rtv[i] != kInvalid;
        const bool no_ps = st.ps == kInvalid && !targets;
        if (!shaders.count(st.vs) || !shaders[st.vs].bound || (!no_ps && (!shaders.count(st.ps) || !shaders[st.ps].bound)))
            return g.fail("draw without shaders", id), false;
        std::vector<uint8_t> vram;
        auto ps = std::make_unique<P::State>();
        P::State& s = *ps;
        s.vs_ir = &shaders[st.vs].m, s.fs_ir = no_ps ? nullptr : &shaders[st.ps].m;
        if (st.gs != kInvalid) {
            if (!shaders.count(st.gs) || !shaders[st.gs].bound) return g.fail("geometry shader", st.gs), false;
            s.gs_ir = &shaders[st.gs].m, ++gs_draws;
        }

        // Targets
        std::vector<Img> outs;
        s.ncolor = st.nrt;
        for (uint32_t i = 0; i < st.nrt; ++i) {
            if (st.rtv[i] == kInvalid) continue;
            if (!c->rt.count(st.rtv[i])) return g.fail("render target view", st.rtv[i]), false;
            const auto& v = rtv_desc(c, st.rtv[i]);
            Img im;
            if (!image(vram, v[0], v[1], v[3], v[4], im, v[5])) return false;
            s.color[i] = im.s, outs.push_back(im);
        }
        if (st.dsv != kInvalid) {
            if (!obj[1].count(st.dsv)) return g.fail("depth view", st.dsv), false;
            const auto& v = obj[1][st.dsv];
            Img im;
            if (!image(vram, v[0], v[1], v[3], v[4], im, v[5])) return false;
            s.zs = im.s, outs.push_back(im);
        }
        // D3D10 leaves a render target array index beyond the views undefined, GL ignores it without layered targets
        const uint32_t vl = s.ncolor && s.color[0].valid() ? s.color[0].layers : s.zs.valid() ? s.zs.layers : 1u;
        for (uint32_t i = 0; s.gs_ir && vl < 2 && i < s.gs_ir->outputs.size(); ++i)
            if (s.gs_ir->outputs[i].sem == gpu::shader::Sem::kLayer) return g.fail("layer of a GS without layered views", id), false;

        // Rasterizer, D:1271-1290: D3D's viewport and clip space, its provoking vertex unless the last is asked for
        const auto* rs = obj[6].count(st.rs) ? &obj[6][st.rs] : nullptr;
        if (!rs) return g.fail("rasterizer state", st.rs), false;
        const uint32_t r0 = (*rs)[0];
        s.rs.flags = abi::kPipeRsClipHalfZ | (byte(r0, 2) ? abi::kPipeRsFrontCcw : 0u) | (byte(r0, 3) ? 0u : abi::kPipeRsFlatFirst);
        if (no_ps) s.rs.flags |= abi::kPipeRsDiscard;
        s.rs.clip_mask = 0xff; // every clip distance the shader writes
        s.rs.cull = byte(r0, 1) == 2 ? abi::PipeCull::kFront : byte(r0, 1) == 3 ? abi::PipeCull::kBack : abi::PipeCull::kNone;
        s.rs.poly_front = s.rs.poly_back = byte(r0, 0) == 2 ? abi::PipePolyMode::kLine : abi::PipePolyMode::kFill;
        int32_t bias;
        memcpy(&bias, &(*rs)[1], 4);
        memcpy(&s.rs.offset_clamp, &(*rs)[2], 4), memcpy(&s.rs.offset_factor, &(*rs)[3], 4);
        s.rs.offset_units = static_cast<float>(bias);
        if (bias || s.rs.offset_factor != 0.0f) s.rs.flags |= abi::kPipeRsOffsetFill | abi::kPipeRsOffsetLine | abi::kPipeRsOffsetPoint;
        const uint32_t r4 = (*rs)[4];
        if (!byte(r4, 0)) s.rs.flags |= abi::kPipeRsDepthClamp;
        s.scissor_en = byte(r4, 1) != 0;
        if (byte(r4, 3)) s.rs.flags |= abi::kPipeRsLineSmooth;
        if (byte(r4, 2) == 1) s.rs.flags |= abi::kPipeRsMultisample; // D:89-93, as GL's MULTISAMPLE (UNVERIFIED)
        if (byte(r4, 2) > 1) return g.fail("multisample rasterization", r4), false;
        // Line width and stipple of the VMware rasterizer state, as far as the devcaps offer them (V:159-160)
        float max_w;
        memcpy(&s.rs.line_width, &(*rs)[5], 4), memcpy(&max_w, &g.devcaps[89], 4);
        if (s.rs.line_width > std::max(max_w, 1.0f)) return g.fail("line width above the devcap", (*rs)[5]), false;
        if (byte((*rs)[6], 0) && !g.devcaps[88]) return g.fail("line stipple without the devcap", (*rs)[6]), false;
        if (byte((*rs)[6], 0)) s.rs.flags |= abi::kPipeRsLineStipple, s.rs.line_factor = static_cast<uint16_t>(byte((*rs)[6], 1) + 1),
                                 s.rs.line_pattern = static_cast<uint16_t>((*rs)[6] >> 16);
        s.vp = {st.vp[0], st.vp[1] + st.vp[3], st.vp[2], -st.vp[3], st.vp[4], st.vp[5]};
        s.scissor = {static_cast<uint32_t>(std::max(st.sc[0], 0)), static_cast<uint32_t>(std::max(st.sc[1], 0)),
                     static_cast<uint32_t>(std::max(st.sc[2] - st.sc[0], 0)), static_cast<uint32_t>(std::max(st.sc[3] - st.sc[1], 0))};

        // Blend, D:1154-1186
        const auto* bl = obj[4].count(st.blend) ? &obj[4][st.blend] : nullptr;
        if (!bl) return g.fail("blend state", st.blend), false;
        s.ms.alpha_to_coverage = byte((*bl)[0], 0) != 0, s.ms.mask = st.bmask;
        memcpy(s.blend_color, st.bf, 16);
        for (uint32_t i = 0; i < 8; ++i) {
            const uint32_t w0 = (*bl)[1 + 3 * i], w1 = (*bl)[2 + 3 * i], w2 = (*bl)[3 + 3 * i];
            P::Blend& o = s.blend[i];
            o.enable = byte(w0, 0) || byte(w2, 0);
            o.src_rgb = factor(byte(w0, 1)), o.dst_rgb = factor(byte(w0, 2)), o.eq_rgb = static_cast<abi::PipeBlendEq>(byte(w0, 3) - 1);
            o.src_a = factor(byte(w1, 0)), o.dst_a = factor(byte(w1, 1)), o.eq_a = static_cast<abi::PipeBlendEq>(byte(w1, 2) - 1);
            o.color_mask = static_cast<uint8_t>(byte(w1, 3));
            o.logic = byte(w2, 0) != 0;
            static constexpr uint8_t kGl[16] = {0, 15, 3, 12, 5, 10, 1, 14, 7, 8, 6, 9, 2, 4, 11, 13}; // D3D11.1 -> GL order
            o.logic_op = static_cast<abi::PipeLogicOp>(kGl[byte(w2, 1) & 15]);
            if (byte(w0, 0) && i < s.ncolor && s.color[i].valid() && P::fmt_is_integer(s.color[i].fmt))
                return g.fail("blending on an integer target", i), false; // undefined in D3D10
        }

        // Depth and stencil, D:1222-1240: one reference and one pair of masks for both faces
        const auto* ds = obj[5].count(st.ds) ? &obj[5][st.ds] : nullptr;
        if (!ds) return g.fail("depth stencil state", st.ds), false;
        auto cmp = [](uint32_t f) { return static_cast<abi::PipeCompare>(f ? f - 1 : 7); };
        auto sop = [](uint32_t o) { return static_cast<abi::PipeStencilOp>(o ? o - 1 : 0); };
        s.ds.depth_test = byte((*ds)[0], 0) != 0, s.ds.depth_write = s.ds.depth_test && byte((*ds)[0], 1) != 0;
        s.ds.depth_func = cmp(byte((*ds)[0], 2)), s.ds.stencil = byte((*ds)[0], 3) != 0;
        for (int f = 0; f < 2; ++f) {
            P::Stencil& o = f ? s.ds.back : s.ds.front;
            const uint32_t w = (*ds)[2 + f];
            o.fail = sop(byte(w, 0)), o.zfail = sop(byte(w, 1)), o.zpass = sop(byte(w, 2)), o.func = cmp(byte(w, 3));
            o.mask = static_cast<uint8_t>(byte((*ds)[1], 2)), o.writemask = static_cast<uint8_t>(byte((*ds)[1], 3));
            o.ref = static_cast<uint8_t>(st.sref);
        }

        // Constant buffers, views and samplers of the stages, those the shaders declare
        const uint32_t stage_of[3] = {0, P::kStageFs, P::kStageGs};
        for (uint32_t t = 0; t < 3; ++t) {
            if (t == 1 && no_ps) continue;
            if (t == 2 && !s.gs_ir) break;
            const gpu::shader::Module& m = t == 0 ? *s.vs_ir : t == 1 ? *s.fs_ir : *s.gs_ir;
            for (const gpu::shader::ConstBuf& decl : m.cbufs) {
                const uint32_t k = decl.binding;
                const Cb& cb = st.cb[t][k];
                if (cb.sid == kInvalid) return g.fail("constant buffer unbound", k), false;
                if (!g.surfaces.count(cb.sid)) return g.fail("constant buffer surface", cb.sid), false;
                const auto& img = g.surfaces[cb.sid].img;
                if (uint64_t{cb.off} + cb.size > img.size()) return g.fail("constant buffer range", cb.sid), false;
                const uint32_t o = place(vram, &img[cb.off], cb.size);
                s.cb[stage_of[t]][k].mem = {o, cb.size}, s.cb[stage_of[t]][k].bytes = cb.size;
            }
            for (const gpu::shader::Sampler& sm : m.samplers) {
                if (!texture(vram, t, sm.unit, sm.target, s.tex[stage_of[t]][sm.unit])) return false;
                // D3D10: the declared return type of a resource matches the view's kind (sint, uint or float)
                const PipeFmt vf = s.tex[stage_of[t]][sm.unit].tex.fmt;
                const auto want = P::fmt_info(vf).kind == P::kUint ? gpu::shader::TexRet::kUint
                                : P::fmt_info(vf).kind == P::kSint ? gpu::shader::TexRet::kInt : gpu::shader::TexRet::kFloat;
                if (sm.ret != want) return g.fail("resource return type of the view's format", static_cast<uint32_t>(vf)), false;
                for (const So& o : st.sot) // D3D unbinds a resource from input that is bound for output
                    if (st.so != kInvalid && o.sid != kInvalid && obj[2][st.srv[t][sm.unit]][0] == o.sid)
                        return g.fail("view of a stream output target", o.sid), false;
            }
        }

        // Stream output of the last stage before the rasterizer: register r of the decoder is kGeneric r
        std::vector<P::StreamDecl> sdecl;
        if (st.so != kInvalid) {
            const auto& so = obj[8][st.so];
            const gpu::shader::Module& last = s.gs_ir ? *s.gs_ir : *s.vs_ir;
            uint16_t at[4] = {};
            for (uint32_t i = 0; i < so[0]; ++i) {
                const uint32_t* e = &so[1 + 4 * i], mk = e[2] & 255;
                if (e[1] == kInvalid) { // a gap (SM5)
                    at[e[0]] = static_cast<uint16_t>(at[e[0]] + 4 * __builtin_popcount(mk));
                    continue;
                }
                bool found = false;
                for (const auto& o : last.outputs) found |= o.sem == gpu::shader::Sem::kGeneric && o.index == e[1];
                if (!found) return g.fail("stream output of an unwritten register", e[1]), false;
                P::StreamDecl dc;
                dc.sem = gpu::shader::Sem::kGeneric, dc.index = static_cast<uint8_t>(e[1]);
                dc.first = static_cast<uint8_t>(__builtin_ctz(mk)), dc.count = static_cast<uint8_t>(__builtin_popcount(mk));
                dc.buffer = static_cast<uint8_t>(e[0]), dc.offset = at[e[0]];
                at[e[0]] = static_cast<uint16_t>(at[e[0]] + 4 * dc.count);
                sdecl.push_back(dc);
            }
            for (uint32_t k = 0; k < 4; ++k) {
                if (!at[k]) continue;
                const So& o = st.sot[k];
                if (o.sid == kInvalid) return g.fail("stream output without its target", k), false;
                const uint32_t stride = so[1 + 64 * 4 + k];
                if (stride < at[k]) return g.fail("stream output stride", stride), false;
                const uint32_t from = so_filled[o.sid], room = from < o.base + o.size ? o.base + o.size - from : 0u;
                const uint32_t off = place(vram, &g.surfaces[o.sid].img[from], room);
                s.so.buf[k].mem = {off, room}, s.so.buf[k].stride = stride;
                s.so.nbuf = k + 1;
            }
            s.so.decl = sdecl.data(), s.so.ndecl = static_cast<uint32_t>(sdecl.size());
        }

        // Vertex input, D:1119-1135
        if (st.layout != kInvalid) {
            if (!obj[3].count(st.layout)) return g.fail("input layout", st.layout), false;
            const auto& el = obj[3][st.layout];
            uint32_t placed[32];
            for (uint32_t& p : placed) p = kInvalid;
            for (size_t e = 0; e + 6 <= el.size(); e += 6) {
                const uint32_t slot = el[e], reg = el[e + 5];
                if (slot >= 32 || reg >= 16 || s.nattrib >= P::kMaxAttribs) return g.fail("input element", slot), false;
                const Vb& vb = st.vb[slot];
                if (!g.surfaces.count(vb.sid)) return g.fail("vertex buffer surface", vb.sid), false;
                const auto& img = g.surfaces[vb.sid].img;
                if (vb.off > img.size()) return g.fail("vertex buffer offset", vb.off), false;
                // the pipe has 16 buffers: the slots as the draw uses them
                uint32_t slot_ix = kInvalid;
                for (uint32_t k = 0; k < 32 && slot_ix == kInvalid; ++k) slot_ix = placed[k] == slot ? k : slot_ix;
                if (slot_ix == kInvalid) {
                    for (slot_ix = 0; slot_ix < 16 && placed[slot_ix] != kInvalid; ++slot_ix) {}
                    if (slot_ix >= 16) return g.fail("vertex buffers of a draw", slot), false;
                    placed[slot_ix] = slot;
                    const uint32_t o = place(vram, &img[vb.off], img.size() - vb.off);
                    s.vb[slot_ix].mem = {o, img.size() - vb.off}, s.vb[slot_ix].stride = vb.stride;
                    s.vb[slot_ix].divisor = el[e + 3] ? el[e + 4] : 0;
                }
                P::Attrib& a = s.attrib[s.nattrib++];
                a.location = static_cast<uint8_t>(reg), a.slot = static_cast<uint8_t>(slot_ix), a.offset = el[e + 1];
                a.fmt = pipe_vertex_fmt(el[e + 2]);
                if (a.fmt == PipeFmt::kNone) return g.fail("vertex format", el[e + 2]), false;
            }
        }

        // The draw; strips cut at the all-ones index (D3D10)
        P::Draw dr;
        static constexpr abi::PipePrim kPrim[11] = {abi::PipePrim::kPoints, abi::PipePrim::kTriangles, abi::PipePrim::kPoints,
                                                     abi::PipePrim::kLines, abi::PipePrim::kLineStrip, abi::PipePrim::kTriangleStrip,
                                                     abi::PipePrim::kPoints, abi::PipePrim::kLinesAdj, abi::PipePrim::kLineStripAdj,
                                                     abi::PipePrim::kTrianglesAdj, abi::PipePrim::kTriangleStripAdj};
        dr.prim = kPrim[st.topo];
        if (dr.prim >= abi::PipePrim::kLinesAdj && !s.gs_ir) return g.fail("adjacency without a geometry shader", id), false;
        dr.indexed = id == 1153 || id == 1155;
        dr.count = b[0];
        if (id == 1152) dr.first = b[1];
        if (id == 1153) dr.first = b[1], dr.base_vertex = static_cast<int32_t>(b[2]);
        if (id == 1154) dr.instances = b[1], dr.first = b[2], dr.base_instance = b[3];
        if (id == 1155) dr.instances = b[1], dr.first = b[2], dr.base_vertex = static_cast<int32_t>(b[3]), dr.base_instance = b[4];
        if (dr.indexed) {
            if (!g.surfaces.count(st.ib_sid)) return g.fail("index buffer surface", st.ib_sid), false;
            const auto& img = g.surfaces[st.ib_sid].img;
            if (st.ib_off > img.size()) return g.fail("index buffer offset", st.ib_off), false;
            const uint32_t o = place(vram, &img[st.ib_off], img.size() - st.ib_off);
            s.ib.mem = {o, img.size() - st.ib_off}, s.ib.index_bytes = st.ib_fmt == 89 ? 2 : 4;
            s.ib.restart = dr.prim == abi::PipePrim::kLineStrip || dr.prim == abi::PipePrim::kTriangleStrip ||
                           dr.prim == abi::PipePrim::kLineStripAdj || dr.prim == abi::PipePrim::kTriangleStripAdj;
            s.ib.restart_index = st.ib_fmt == 89 ? 0xffffu : 0xffffffffu;
            if ((uint64_t{dr.first} + dr.count) * s.ib.index_bytes > s.ib.mem.size) return g.fail("indices beyond the buffer", dr.count), false;
        }
        const uint32_t ns = P::target_samples(s); // D3D11: the targets of a draw have one sample count
        for (uint32_t i = 0; i < s.ncolor; ++i)
            if (s.color[i].valid() && s.color[i].samples != ns) return g.fail("targets of different sample counts", i), false;
        if (s.zs.valid() && s.zs.samples != ns) return g.fail("depth target of another sample count", s.zs.samples), false;
        // D3D runs an FS with SV_SampleIndex or sample interpolation per sample at the sample positions also without
        // multisample rasterization; GL's MULTISAMPLE off has neither, which the reference cannot draw that way
        if (ns > 1 && !(s.rs.flags & abi::kPipeRsMultisample) && s.fs_ir)
            for (const gpu::shader::Io& io : s.fs_ir->inputs)
                if (io.sem == gpu::shader::Sem::kSampleId || io.sample) return g.fail("per-sample FS without multisample rasterization", id), false;
        uint64_t samples = 0;
        P::PrimCount prims;
        if (!gpu::sw::sw_pipe_draw(vram.data(), vram.size(), s, dr, &samples, &prims)) return g.fail("draw refused by the pipe", id), false;
        for (const Img& im : outs) put_back(vram, im);
        for (uint32_t k = 0; k < s.so.nbuf; ++k) {
            if (!s.so.buf[k].stride) continue;
            const uint32_t bytes = prims.stream[0].vertices * s.so.buf[k].stride;
            uint32_t& filled = so_filled[st.sot[k].sid];
            memcpy(&g.surfaces[st.sot[k].sid].img[filled], &vram[s.so.buf[k].mem.vram], bytes);
            filled += bytes;
        }
        for (auto& [qid, q] : queries) {
            if (!q.active) continue;
            if (q.type == 7) q.r[0] += samples;
            else if (q.type == 5 && st.so != kInvalid) q.r[0] += prims.stream[0].written, q.r[1] += prims.stream[0].generated;
            else if (q.type == 3) for (uint32_t k = 0; k < 11; ++k) q.r[k] += prims.stats[k]; // D3D's order is the pipe's
        }
        so_draws += st.so != kInvalid, ms_draws += P::target_samples(s) > 1;
        sample_draws += ns > 1 && s.fs_ir && sample_shaded(*s.fs_ir);
        ++draws;
        return true;
    }

    const std::vector<uint32_t>& rtv_desc(Gb3d::Context* c, uint32_t v) {
        static std::vector<uint32_t> d;
        auto it = c->rt.find(v);
        d = {it->second.sid, it->second.fmt, it->second.dim, it->second.level, it->second.layer, it->second.layers};
        return d;
    }

    static PipeFmt pipe_vertex_fmt(uint32_t f) {
        switch (f) {
        case 122: return PipeFmt::kR32G32B32A32Float;
        case 50: return PipeFmt::kR32G32B32Float;
        case 125: return PipeFmt::kR32G32Float;
        case 131: return PipeFmt::kR32Float;
        case 47: return PipeFmt::kR32G32B32A32Uint;
        case 68: return PipeFmt::kR8G8B8A8Unorm;
        case 141: return PipeFmt::kB8G8R8A8Unorm;
        case 123: return PipeFmt::kR16G16B16A16Float;
        default: return PipeFmt::kNone;
        }
    }

    // A view and a sampler as a pipe texture in its linear layout, D:852-874 and D:1340-1356
    bool texture(std::vector<uint8_t>& vram, uint32_t t, uint32_t unit, gpu::shader::TexTarget target, P::TexBinding& out) {
        const uint32_t v = st.srv[t][unit];
        if (v == kInvalid || !obj[2].count(v)) return g.fail("shader resource view", unit), false;
        const auto& d = obj[2][v];
        if (!g.surfaces.count(d[0])) return g.fail("view of a missing surface", d[0]), false;
        const Gb3d::Surface& sf = g.surfaces[d[0]];
        P::Texture& tx = out.tex;
        const bool depth = sf.fmt == 61 || sf.fmt == 76 || sf.fmt == 80 || sf.fmt == 134; // sampled through typeless views
        tx.fmt = pipe_fmt(depth ? sf.fmt : d[1]);
        if (tx.fmt == PipeFmt::kNone) return g.fail("view format", d[1]), false;
        using T = abi::PipeTexTarget;
        const uint32_t dim = d[2];
        // D3D11 views: 3D ones of volumes only, cube ones of cube maps, 2D (array) ones of 2D and cube resources
        const bool svol = sf.flags & (1u << 15), scube = sf.flags & 1u;
        if (dim != 1 && ((dim == 4) != svol || (dim == 5 && !scube) || (dim == 2 && scube)))
            return g.fail("view dimension of the surface", dim), false;
        // the shader's resource declaration has the view's dimension (D3D11 leaves others undefined)
        using ST = gpu::shader::TexTarget;
        const uint32_t want = target == ST::kBuffer ? 1u
                            : target == ST::k1D || target == ST::k1DArray || target == ST::kShadow1D || target == ST::kShadow1DArray ? 2u
                            : target == ST::k3D ? 4u
                            : target == ST::kCube || target == ST::kCubeArray || target == ST::kShadowCube || target == ST::kShadowCubeArray ? 5u
                                                                                                                              : 3u;
        if (dim != want) return g.fail("resource declaration of another dimension than its view", dim), false;
        tx.width = sf.w, tx.height = sf.h, tx.levels = sf.levels;
        if (dim == 1) { // buffers: the elements of a 1D texture
            tx.target = T::kBuffer, tx.width = d[4], tx.height = 1, tx.levels = 1, tx.depth = 1;
            const uint32_t es = P::fmt_info(tx.fmt).bytes, o = place(vram, &sf.img[uint64_t{d[3]} * es], uint64_t{d[4]} * es);
            tx.mem = {o, uint64_t{d[4]} * es};
        } else {
            const bool cube = dim == 5, vol = dim == 4, ms = sf.samples > 1;
            tx.target = dim == 2 ? (sf.layers > 1 ? T::k1DArray : T::k1D) : vol ? T::k3D
                      : cube ? (sf.layers > 6 ? T::kCubeArray : T::kCube) : ms ? (sf.layers > 1 ? T::k2DMSArray : T::k2DMS)
                      : sf.layers > 1 ? T::k2DArray : T::k2D;
            tx.depth = vol ? sf.d : sf.layers, tx.samples = sf.samples;
            tx.base_level = d[3], tx.max_level = d[3] + d[5] - 1, tx.first_layer = vol ? 0 : d[4], tx.layers = vol ? 0 : d[6];
            const uint64_t total = P::linear_size(tx.fmt, tx.target, tx.width, tx.height, tx.depth, tx.levels, tx.samples);
            const uint32_t o = place(vram, nullptr, total);
            for (uint32_t l = 0; l < sf.levels; ++l)
                for (uint32_t z = 0; z < (vol ? 1u : sf.layers); ++z) {
                    const uint64_t at = P::linear_offset(tx, l, z); // a layer's sample planes in both
                    memcpy(&vram[o + at], &sf.img[sf.offset(z * sf.samples, l)], size_t{sf.image(l)} * sf.samples);
                }
            tx.mem = {o, total};
        }
        if (dim == 1 || sf.samples > 1) return true; // no sampler: fetches only
        const uint32_t sv = st.samp[t][unit];
        if (sv == kInvalid || !obj[7].count(sv)) return g.fail("sampler", unit), false;
        const auto& sp = obj[7][sv];
        P::Sampler& sm = out.samp;
        const uint32_t f = sp[0];
        sm.mip = (f & 1) ? abi::PipeMipFilter::kLinear : abi::PipeMipFilter::kNearest;
        sm.mag = (f & 4) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
        sm.min = (f & 16) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
        sm.wrap[0] = wrap(byte(sp[1], 0)), sm.wrap[1] = wrap(byte(sp[1], 1)), sm.wrap[2] = wrap(byte(sp[1], 2));
        memcpy(&sm.lod_bias, &sp[2], 4);
        sm.max_aniso = (f & 64) ? std::max(byte(sp[3], 0), 1u) : 1u;
        sm.compare = (f & 128) ? byte(sp[3], 1) - 1 : abi::kPipeNone;
        memcpy(sm.border, &sp[4], 16), memcpy(&sm.min_lod, &sp[8], 4), memcpy(&sm.max_lod, &sp[9], 4);
        // D3D minifies above LOD 0 whatever the filters (GL's 0.5 does not apply); nearest levels below 0.5 are the first
        if (!(f & 1) && sm.max_lod < 0.5f) sm.mip = abi::PipeMipFilter::kNone;
        return true;
    }
};

} // namespace svgaemu
