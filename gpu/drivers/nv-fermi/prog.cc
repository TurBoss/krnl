// NVIDIA GF100 programmable shader objects: SM20 compile and code segment placement
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "prog.h"
#include "pipe_int.h"
#include "cg/sm20_cg.h"
#include "../nv-common/units.h"
#include "core/mem.h"

namespace fb::nvf {

namespace {

Program* compile(Device& d, const gpu::shader::Module& ir, const Sm20Image* img) {
    Accel& a = *d.accel;
    using gpu::shader::Stage;
    Sm20Options o;
    o.images = img;
    o.img_global = ir.stage == Stage::kVertex; // the 3D IMAGE slots belong to the fragment shader (Mesa nvc0)
    o.max_local_bytes = kSm20LocalMax;
    o.color0_broadcast = ir.color0_all;
    uint8_t map[32], src[nv::kHwUnits];
    bool remap = false;
    if (!nv::map_units(ir, map, src, remap)) return nv::no(d, "more than 16 sampler units in a stage"), nullptr;
    o.unit_map = remap ? map : nullptr;
    Sm20Program sp;
    const char* err = nullptr;
    if (!sm20_compile(ir, o, sp, &err)) return nv::no(d, err ? err : "SM20 compile"), nullptr;
    if (!tls_reserve(d, sp.local_bytes)) return nv::no(d, "no VRAM for the program's local memory", sp.local_bytes), nullptr;
    const uint64_t bytes = sp.code.size() * 4ull;
    // SP_START_ID must be 0x40 aligned; RangeHeap rounds sizes to 256 bytes.
    uint64_t off = a.code_heap.alloc(bytes, 0x100);
    if (!off && code_grow(d, bytes)) off = a.code_heap.alloc(bytes, 0x100);
    if (!off) return nv::no(d, "code heap full", static_cast<uint32_t>(bytes)), nullptr;
    Program* p = gpu::make<Program>();
    if (!p) return nv::no(d, "out of memory"), a.code_heap.release(off, bytes), nullptr;
    p->stage = ir.stage == Stage::kVertex ? 0 : ir.stage == Stage::kFragment ? 1 : 2;
    p->off = off, p->bytes = bytes, p->gprs = static_cast<uint8_t>(sp.gprs), p->local_bytes = sp.local_bytes;
    p->cbuf_mask = sp.cbuf_mask >> 1, p->tex_mask = sp.tex_mask, p->input_mask = sp.attr_mask;
    __builtin_memcpy(p->unit_src, src, sizeof src);
    p->clip_mask = sp.clip_mask, p->writes_depth = sp.writes_depth, p->kills = sp.kills, p->early_z = sp.early_depth;
    p->dual_source = sp.dual_source;
    __builtin_memcpy(p->out_words, sp.out_words, sizeof p->out_words);
    p->shared_bytes = sp.shared_bytes, p->sbuf_mask = sp.sbuf_mask, p->barriers = sp.barriers, p->img_units = sp.img_units;
    p->stores = sp.stores;
    // The range may have held code of a destroyed program that earlier draws still run: drain, then upload
    // in stream order; pipe_draw issues the code MEM_BARRIER.
    {
        Pb pb(d, 2);
        if (!pb.ok()) return nv::no(d, "push buffer"), program_destroy(d, p), nullptr;
        pb.imm(k3d, 0x0110, 0);
    }
    m2mf_push(d, a.code.vram + off, sp.code.data(), static_cast<uint32_t>(bytes));
    a.code_dirty = true;
    return p;
}

} // namespace

Program* program_create(Device& d, const gpu::shader::Module& ir) {
    using gpu::shader::Stage;
    if (ir.stage != Stage::kVertex && ir.stage != Stage::kFragment && ir.stage != Stage::kCompute)
        return nv::no(d, "shader stage", nv::ev(ir.stage)), nullptr;
    const uint32_t stage = ir.stage == Stage::kVertex ? 0 : ir.stage == Stage::kFragment ? 1 : 2;
    if (!ir.images.empty()) { // formats come with the bindings
        Program* p = gpu::make<Program>();
        if (!p) return nv::no(d, "out of memory"), nullptr;
        p->stage = stage, p->img_shell = true;
        return p;
    }
    return compile(d, ir, nullptr);
}

Program* program_variant(Device& d, Program& shell, const gpu::shader::Module& ir, const Sm20Image* key) {
    for (Program* v = shell.img_variants; v; v = v->img_next) {
        bool same = true;
        for (uint32_t u = 0; u < 32 && same; ++u) same = v->img_key[u] == key[u];
        if (same) return v->img_failed ? nullptr : v;
    }
    Program* v = compile(d, ir, key);
    if (!v) { // remembered: the next dispatch with these images is refused without compiling again
        v = gpu::make<Program>();
        if (!v) return nullptr;
        v->stage = shell.stage, v->img_failed = true;
    }
    for (uint32_t u = 0; u < 32; ++u) v->img_key[u] = key[u];
    v->img_next = shell.img_variants, shell.img_variants = v;
    return v->img_failed ? nullptr : v;
}

Program* program_seam(Device& d, Program& p, const gpu::shader::Module& ir) {
    namespace S = gpu::shader;
    if (p.seam_variant || p.seam_failed) return p.seam_variant;
    p.seam_failed = true;
    uint32_t used = 0, cube = 0, shadow = 0, b = 0;
    for (const S::Sampler& sp : ir.samplers) used |= sp.unit < 32 ? 1u << sp.unit : 0u;
    for (const S::Inst& i : ir.code)
        if ((i.target == S::TexTarget::kCube || i.target == S::TexTarget::kShadowCube) && i.unit < 32)
            cube |= 1u << i.unit, shadow |= (i.target == S::TexTarget::kShadowCube ? 1u : 0u) << i.unit;
    uint8_t sunit[32] = {}, from[32] = {};
    uint32_t seam = 0;
    for (uint32_t u = 0, f = 0; u < 32; ++u) {
        if (!(cube >> u & 1)) continue;
        while (f < 32 && (used >> f & 1)) ++f;
        if (f == 32) return nv::no(d, "seamless cube map filtering needs a free sampler unit"), nullptr;
        used |= 1u << f, seam |= 1u << f, sunit[u] = static_cast<uint8_t>(f), from[f] = static_cast<uint8_t>(u);
    }
    for (const S::ConstBuf& cb : ir.cbufs)
        if (cb.binding >= b) b = cb.binding + 1u;
    if (b >= kCbUser) return nv::no(d, "seamless cube map filtering needs a free constant buffer"), nullptr;
    S::Module low;
    if (!S::lower_gather_lodq(ir, nullptr, static_cast<uint16_t>(b), low, sunit)) return nv::no(d, "out of memory"), nullptr;
    Program* v = compile(d, low, ir.images.empty() ? nullptr : p.img_key);
    if (!v) return nullptr;
    for (const S::ConstBuf& cb : low.cbufs)
        if (cb.binding == b) v->lodq_cb = b + 1, v->lodq_units = cb.vec4s / S::kLodqVec4sPerUnit;
    for (uint32_t u = 0; u < nv::kHwUnits; ++u)
        if ((v->tex_mask >> u & 1) && (seam >> v->unit_src[u] & 1)) {
            v->seam_mask |= 1u << u, v->seam_src[u] = from[v->unit_src[u]];
            v->seam_shadow |= (shadow >> v->seam_src[u] & 1) << u;
        }
    p.seam_failed = false;
    return p.seam_variant = v;
}

void program_destroy(Device& d, Program* p) {
    if (!p) return;
    program_destroy(d, p->seam_variant);
    for (Program* v = p->img_variants; v;) {
        Program* n = v->img_next;
        program_destroy(d, v);
        v = n;
    }
    pipe_forget(d, p);
    if (p->bytes) d.accel->code_heap.release(p->off, p->bytes);
    gpu::destroy(p);
}

} // namespace fb::nvf
