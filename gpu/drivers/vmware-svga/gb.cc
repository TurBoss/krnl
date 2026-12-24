// VMware SVGA3D: command buffers, guest-backed objects and the DX context
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vmware-svga/svga.h"

namespace fb::svga {

uint32_t IdPool::take() {
    for (uint32_t i = hint; i < used.size(); ++i)
        if (!used[i]) return used[i] = 1, hint = i + 1, i;
    if (used.size() >= limit || !used.push(1)) return kInvalidId;
    hint = static_cast<uint32_t>(used.size());
    return hint - 1u;
}

void IdPool::give(uint32_t id) {
    if (id >= used.size()) return;
    used[id] = 0;
    if (id < hint) hint = id;
}

namespace {

// Object table entries of vmwgfx_drv.h:62-71, a MOB for every other object
constexpr uint32_t kNumContexts = 256, kNumShaders = 20000, kNumSurfaces = 32768, kNumScreenTargets = 8,
                   kNumDxContexts = 256;
constexpr uint32_t kMobFmtInvalid = kInvalidId;

uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

// vmwgfx_mob.c:600-640: a single page directly, else tables of 512 page numbers, at most two levels
bool mob_tables(SvgaDev& d, Mob& m) {
    const auto n = static_cast<uint32_t>(m.data.bus.size());
    if (n == 1) return m.depth = kMobPt64Depth0, m.root = m.data.bus[0] >> 12, true;
    const uint32_t l1 = (n + kPtEntries - 1u) / kPtEntries, first = l1 == 1 ? 0u : 1u;
    if (l1 > kPtEntries || !d.sys.mem_alloc((first + l1) * kPage, false, m.pt)) return false;
    auto* e = reinterpret_cast<uint64_t*>(m.pt.cpu);
    for (uint32_t i = 0; i < n; ++i) e[first * kPtEntries + i] = abi::cpu_to_le64(m.data.bus[i] >> 12);
    for (uint32_t j = 0; first && j < l1; ++j) e[j] = abi::cpu_to_le64(m.pt.bus[1 + j] >> 12);
    m.depth = first ? kMobPt64Depth2 : kMobPt64Depth1;
    m.root = m.pt.bus[0] >> 12;
    return true;
}

void mob_free(SvgaDev& d, Mob& m) {
    d.sys.mem_free(m.data);
    d.sys.mem_free(m.pt);
    m.id = kInvalidId;
}

bool otable_create(SvgaDev& d, uint32_t t) {
    Gb& g = d.gb;
    Mob& m = g.otable[t];
    const uint32_t bytes = (g.ot_entries[t] * kOtEntryBytes[t] + kPage - 1u) & ~(kPage - 1u);
    if (!d.sys.mem_alloc(bytes, false, m.data) || !mob_tables(d, m)) return false;
    if (m.depth == kMobPt64Depth2 && !(g.cap2 & kCap2OtablePtdepth2)) return false;
    return put3d(d, false, kCmdSetOtableBase64, t, lo(m.root), hi(m.root), bytes, 0u, m.depth);
}

} // namespace

// vmwgfx_cotable.c:270-300: the device writes the table back, the new one starts with its contents
bool cotable_grow(SvgaDev& d, uint32_t type, uint32_t bytes) {
    Gb& g = d.gb;
    Mob& old = g.cotable[type];
    Mob next;
    if (!mob_create(d, bytes, next)) return false;
    uint32_t valid = 0;
    if (old.id != kInvalidId) {
        if (!put3d(d, false, kCmdDxReadbackCotable, g.cid, type) || !cb_idle(d)) return mob_destroy(d, next), false;
        valid = old.data.bytes;
        __builtin_memcpy(next.data.cpu, old.data.cpu, valid);
    }
    if (!put3d(d, false, kCmdDxSetCotable, g.cid, next.id, type, valid)) return mob_destroy(d, next), false;
    if (old.id != kInvalidId) mob_destroy(d, old);
    old = static_cast<Mob&&>(next);
    return true;
}

// vmwgfx_devcaps.c:62-74, vmwgfx_drv.c:1086-1089: a DX context needs guest-backed objects and the DXCONTEXT devcap
bool gb_probe(SvgaDev& d) {
    Gb& g = d.gb;
    constexpr uint32_t kNeed = kCapGbobjects | kCapCommandBuffers | kCapDx | kCapCap2Register;
    if ((d.caps & kNeed) != kNeed || !g.devcaps.resize(kDevCapMax)) return false;
    g.cap2 = d.rd(kRegCap2);
    for (uint32_t i = 0; i < kDevCapMax; ++i) {
        d.wr(kRegDevCap, i);
        g.devcaps[i] = d.rd(kRegDevCap);
    }
    return g.dx = g.devcaps[kDevCapDxContext] != 0;
}

bool gb_init(SvgaDev& d) {
    Gb& g = d.gb;
    if (g.ready) return true;
    if (!g.dx || (!g.cb && !cb_init(d))) return false;
    const uint32_t max_surf = g.devcaps[kDevCapMaxSurfaceIds], max_ctx = g.devcaps[kDevCapMaxContextIds];
    g.ot_entries[kOtSurface] = max_surf && max_surf < kNumSurfaces ? max_surf : kNumSurfaces;
    g.ot_entries[kOtContext] = max_ctx && max_ctx < kNumContexts ? max_ctx : kNumContexts;
    g.ot_entries[kOtShader] = kNumShaders;
    g.ot_entries[kOtScreenTarget] = kNumScreenTargets;
    g.ot_entries[kOtDxContext] = kNumDxContexts;
    g.ot_entries[kOtMob] = g.ot_entries[kOtSurface] + g.ot_entries[kOtContext] + kNumShaders + kNumScreenTargets;
    for (uint32_t t = 0; t < kOtCount; ++t)
        if (!otable_create(d, t)) return gb_fini(d), false;
    mem_init(d);
    g.mobs.limit = g.ot_entries[kOtMob];
    g.surfaces.limit = g.ot_entries[kOtSurface];
    g.dx_contexts.limit = g.ot_entries[kOtDxContext];

    // vmwgfx_context.c:480-530: the context, then its memory
    g.cid = g.dx_contexts.take();
    if (!put3d(d, false, kCmdDxDefineContext, g.cid) || !mob_create(d, kDxContextMobBytes, g.ctx_mob) ||
        !put3d(d, false, kCmdDxBindContext, g.cid, g.ctx_mob.id, 0u) || !cotable_grow(d, kCoRtView, kPage) || !cb_idle(d))
        return gb_fini(d), false;
    g.rt_views.limit = g.cotable[kCoRtView].data.bytes / kCoEntryBytes[kCoRtView];
    return g.ready = true;
}

// Commands go out even after a failure: what the device has must be torn down before the memory goes
void gb_fini(SvgaDev& d) {
    Gb& g = d.gb;
    pipe_fini(d);
    while (g.bos.size()) bo_give(d, g.bos[g.bos.size() - 1]);
    if (g.cid != kInvalidId) {
        (void)put3d(d, false, kCmdDxBindContext, g.cid, kInvalidId, 0u);
        (void)put3d(d, false, kCmdDxDestroyContext, g.cid);
        g.dx_contexts.give(g.cid);
        g.cid = kInvalidId;
    }
    for (Mob& m : g.cotable)
        if (m.id != kInvalidId) mob_destroy(d, m);
    if (g.ctx_mob.id != kInvalidId) mob_destroy(d, g.ctx_mob);
    for (uint32_t t = 0; t < kOtCount; ++t)
        if (g.otable[t].data.shm) (void)put3d(d, false, kCmdSetOtableBase64, t, 0u, 0u, 0u, 0u, kMobFmtInvalid); // vmwgfx_mob.c:210-220
    (void)cb_idle(d);
    for (Mob& m : g.otable) mob_free(d, m);
    g.mobs = IdPool{}, g.surfaces = IdPool{}, g.dx_contexts = IdPool{}, g.rt_views = IdPool{};
    g.ready = false;
}

bool mob_create(SvgaDev& d, uint32_t bytes, Mob& m) {
    if (!d.sys.mem_alloc(bytes, false, m.data)) return false;
    if (mob_create_pages(d, m)) return true;
    d.sys.mem_free(m.data);
    return false;
}

// m.data.bus holds the pages; on failure the pages stay with the caller
bool mob_create_pages(SvgaDev& d, Mob& m) {
    Gb& g = d.gb;
    m.id = g.mobs.take();
    if (m.id != kInvalidId && mob_tables(d, m) &&
        put3d(d, false, kCmdDefineGbMob64, m.id, m.depth, lo(m.root), hi(m.root), m.data.bytes))
        return true;
    g.mobs.give(m.id);
    d.sys.mem_free(m.pt);
    m.id = kInvalidId;
    return false;
}

// The pages go once the device has run the destroy
void mob_destroy(SvgaDev& d, Mob& m) {
    if (m.id == kInvalidId) return mob_free(d, m);
    (void)put3d(d, false, kCmdDestroyGbMob, m.id);
    (void)cb_idle(d);
    d.gb.mobs.give(m.id);
    mob_free(d, m);
}

uint32_t rt_view_create(SvgaDev& d, const Res& s) {
    Gb& g = d.gb;
    if (!g.ready || s.sid == kInvalidId) return kInvalidId;
    uint32_t v = g.rt_views.take();
    if (v == kInvalidId) {
        if (!cotable_grow(d, kCoRtView, g.cotable[kCoRtView].data.bytes * 2u)) return kInvalidId;
        g.rt_views.limit = g.cotable[kCoRtView].data.bytes / kCoEntryBytes[kCoRtView];
        v = g.rt_views.take();
    }
    // D:939-947 a 2D view of mip 0, layer 0
    if (put3d(d, true, kCmdDxDefineRenderTargetView, v, s.sid, s.desc.fmt, kResTexture2d, 0u, 0u, 1u)) return v;
    g.rt_views.give(v);
    return kInvalidId;
}

void rt_view_destroy(SvgaDev& d, uint32_t view) {
    if (view == kInvalidId) return;
    (void)put3d(d, true, kCmdDxDestroyRenderTargetView, view);
    d.gb.rt_views.give(view);
}

bool rt_view_clear(SvgaDev& d, uint32_t view, const float rgba[4]) {
    return view != kInvalidId &&
           put3d(d, true, kCmdDxClearRenderTargetView, view, fbits(rgba[0]), fbits(rgba[1]), fbits(rgba[2]), fbits(rgba[3]));
}

} // namespace fb::svga
