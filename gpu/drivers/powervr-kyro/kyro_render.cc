// KYRO II ISP scenes: the open scene's bounds in parameter memory, the merged build, backgrounds that clear or load the
// target, the upload, render registers, direct start or the BG3D firmware, and completion (René Rebe's kyro_render.c chain path)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/powervr-kyro/kyro_internal.h"

namespace fb::kyro {

using abi::PipeFmt;

namespace {

constexpr uint32_t kBgDwords = 32;               // one background object in its slot
constexpr uint32_t kBgReserve = 4 * kBgDwords + KYRO_MERGE_WINDOW; // block backgrounds and a window of slack
constexpr uint32_t kPbLow = 0x80000 - KYRO_SCENE_PB_OFFSET;       // 16 MiB boards (KYRO_SCENE_PB_DWORDS)
constexpr uint32_t kSigRegs[5] = {kRenderSig0, 0xcc0, 0xccc, 0xcc8, 0xcd4}; // kyro_wait_render

uint32_t slot_of(const drm_kyro_chain_scene& s) {
    const uint32_t a = kyro_merge_object_dwords(&s), b = kyro_quad_object_dwords(&s);
    return a > b ? a : b;
}

uint32_t log2_ceil(uint32_t v) {
    uint32_t l = 0;
    while ((1u << l) < v) ++l;
    return l;
}

// kyro_render_write: into the firmware's render packet when it runs, else to the register
void rwr(KyroDev* d, uint32_t reg, uint32_t v) {
    if (!ucode_capture(d, reg, v)) wr(d, reg, v);
}

void put(KyroDev* d, uint64_t off, const uint32_t* src, uint32_t dwords) {
    volatile uint32_t* dst = d->base.pixels + off / 4;
    for (uint32_t i = 0; i < dwords; ++i) dst[i] = src[i];
}

// kyro_render_registers, with the target's extent, format and stride
void render_registers(KyroDev* d, const Target& t) {
    for (uint32_t r = 0xc08; r <= 0xc5c; r += 4) rwr(d, r, 0);
    rwr(d, 0xc18, 0xfffffff0u);
    rwr(d, 0xc1c, 0xffffffffu);
    rwr(d, 0xc20, 0xffffffffu);
    rwr(d, 0xc4c, 0xffffffffu);
    rwr(d, 0xc50, 0xffffffffu);
    rwr(d, kTexWindow, 0xffffffffu); // every texture address in local SDRAM
    rwr(d, kTexRemap, 0);
    rwr(d, kRegionBase, d->scene_off);
    rwr(d, kParamBase, d->scene_off + KYRO_SCENE_PB_OFFSET);
    rwr(d, kZsCtl, (d->scene.cols - 1) << 7);
    rwr(d, 0x614, 0x1e3ce508u);
    rwr(d, 0x618, 0x1e3ce508u);
    rwr(d, 0x61c, 0x00010000u);
    for (uint32_t r = 0x620; r <= 0x67c; r += 4) rwr(d, r, 0);
    rwr(d, 0x634, 1);
    rwr(d, 0x648, 1);
    rwr(d, kPackMode, pack_mode(t.fmt));
    rwr(d, kExtentX, (t.width - 1) << 16);
    rwr(d, kExtentY, (t.height - 1) << 16);
    rwr(d, kTarget, static_cast<uint32_t>(t.vram) & 0x03fffff0u);
    rwr(d, kTargetStride, t.pitch / 16);
}

// The background loads the target through textures of up to kBlock texels a side: blocks beyond the first get objects of
// their own after the parameter DWORDs used, their tiles list them in place of the first
uint32_t backgrounds(KyroDev* d, uint32_t* pb, uint32_t used, uint32_t input) {
    const Target& t = d->scene.target;
    const uint32_t cpp = gpu::pipe::fmt_info(t.fmt).bytes;
    const uint32_t nibble = pack_mode(t.fmt) & 7u, stride = t.pitch / (32u * cpp);
    uint32_t tmpl[kBgDwords];
    for (uint32_t i = 0; i < kBgDwords; ++i) tmpl[i] = pb[i];
    const uint32_t bx = (t.width + kBlock - 1) / kBlock, by = (t.height + kBlock - 1) / kBlock;
    uint32_t end = used;
    for (uint32_t j = 0; j < by; ++j)
        for (uint32_t i = 0; i < bx; ++i) {
            const uint32_t x0 = i * kBlock, y0 = j * kBlock;
            const uint32_t x1 = t.width - x0 > kBlock ? x0 + kBlock : t.width, y1 = t.height - y0 > kBlock ? y0 + kBlock : t.height;
            const uint32_t bw = x1 - x0, bh = y1 - y0, wl = log2_ceil(bw < 8 ? 8 : bw), hl = log2_ceil(bh < 8 ? 8 : bh);
            uint32_t at = 0;
            if (i || j) {
                at = (end + kBgDwords - 1) & ~(kBgDwords - 1);
                if (at % KYRO_MERGE_WINDOW + kBgDwords > KYRO_MERGE_WINDOW) at = (at / KYRO_MERGE_WINDOW + 1) * KYRO_MERGE_WINDOW;
                end = at + kBgDwords;
            }
            uint32_t* o = pb + at;
            for (uint32_t k = 0; k < kBgDwords; ++k) o[k] = tmpl[k];
            o[1] = 0xa0000000u | (wl - 3) << 25 | (hl - 3) << 22 | nibble << 16; // clamped both ways
            o[2] = 0x0e000000u | stride << 19 | static_cast<uint32_t>((input + uint64_t{y0} * t.pitch + x0 * cpp) >> 7);
            o[4] = (o[4] & ~0x7ffu) | (at & 0x7ffu);
            const uint32_t umax = kyro_uv_half(kyro_fixed_float(bw << (16 - wl))), vmax = kyro_uv_half(kyro_fixed_float(bh << (16 - hl)));
            for (uint32_t v = 0; v < 4; ++v) {
                o[6 + v * 4] = kyro_fixed_float((v >= 2 ? x1 : x0) << 16);
                o[7 + v * 4] = kyro_fixed_float(((v & 1) ? y0 : y1) << 16);
                o[23 + v * 2] = (v >= 2 ? umax << 16 : 0) | ((v & 1) ? 0 : vmax);
            }
            if (!at) continue;
            for (uint32_t ty = y0 / kTileH; ty < (y1 + kTileH - 1) / kTileH; ++ty)
                for (uint32_t tx = x0 / kTileW; tx < (x1 + kTileW - 1) / kTileW; ++tx) {
                    const uint32_t list = d->scene.build[(ty * d->scene.cols + tx) * 2 + 1] - (d->scene_off + KYRO_SCENE_PB_OFFSET) / 4;
                    pb[list] = 0x60600000u | (at + 4);
                }
        }
    return end;
}

} // namespace

uint32_t pack_mode(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: return kPackRgb565;
    case PipeFmt::kB5G5R5A1Unorm: return kPackArgb1555;
    case PipeFmt::kB4G4R4A4Unorm: return kPackArgb4444;
    default: return kPackArgb8888;
    }
}

// Region array (64 KiB, 63 x 127 tiles of 8 bytes) and parameter block: 448 KiB on 16 MiB boards, 2 MiB above
uint32_t scene_bytes(uint32_t vram) {
    return KYRO_SCENE_PB_OFFSET + (vram > kVramMin ? KYRO_MERGE_PB_DWORDS_HIGH * 4 : kPbLow);
}

void scene_reset(KyroDev* d) {
    Scene& s = d->scene;
    s.tris.clear(), s.uv.clear(), s.spec.clear(), s.items.clear(), s.table.clear();
    s.lists.resize(size_t{s.cols} * s.rows);
    for (size_t i = 0; i < s.lists.size(); ++i) s.lists[i] = 0;
    s.list_dw = uint64_t{s.cols} * s.rows * kyro_list_round(2), s.cursor = KYRO_MERGE_STATE_DWORD;
    s.clear = false, s.ds = false;
}

// A new target or depth buffer: the scene of the old ones renders
bool scene_target(KyroDev* d, const Target& t, const ZsTarget& zs) {
    Scene& s = d->scene;
    const bool zs_same = zs.vram == s.zs.vram && zs.fmt == s.zs.fmt && zs.width == s.zs.width && zs.height == s.zs.height;
    if (s.target.valid() && s.target.same(t) && zs_same) return true;
    if (s.target.valid() && !render_scene(d, false)) return false;
    if (!zs_same && s.zclear && s.zs.valid()) { // a pending clear of the old buffer: the next reader expects it
        render_wait(d);
        zs_fill(d, s.zs, kyro_depth_pack(s.zclear_depth, s.zclear_stencil));
    }
    if (!zs_same) s.zclear = false;
    s.target = t, s.zs = zs;
    s.cols = (t.width + kTileW - 1) / kTileW, s.rows = (t.height + kTileH - 1) / kTileH;
    scene_reset(d);
    return !s.lists.failed();
}

// Whether one more triangle with a box of span_tiles tiles fits the parameter block; open: it starts a new item
bool scene_room(KyroDev* d, const drm_kyro_chain_scene& sc, bool open, uint32_t span_tiles) {
    const Scene& s = d->scene;
    const uint32_t m = slot_of(sc);
    uint32_t cursor = s.cursor, state = open ? kyro_merge_state(&cursor, m) : s.items.back().cursor;
    int copy;
    (void)kyro_merge_record(&cursor, &state, m, &copy);
    const uint64_t need = kyro_list_round(cursor) + s.list_dw + uint64_t{span_tiles} * KYRO_LIST_ALIGN + kBgReserve;
    return need <= d->pb_dwords;
}

// A new item: the state block it starts with
bool scene_open_item(KyroDev* d, const SceneItem& it) {
    Scene& s = d->scene;
    if (!s.items.push(it) || !s.table.push(drm_kyro_chain_texture{}) || !s.table.push(drm_kyro_chain_texture{})) return false;
    SceneItem& last = s.items.back();
    last.first = static_cast<uint32_t>(s.tris.size()), last.scene.triangle_count = 0;
    const uint32_t i = static_cast<uint32_t>(s.items.size() - 1);
    for (uint32_t k = 0; k < 2; ++k) {
        drm_kyro_chain_texture& e = s.table[2 * i + k];
        e.width = it.tex_w[k], e.height = it.tex_h[k], e.format = it.tex_format[k];
        last.scene.texture[k] = 2 * i + k;
    }
    last.cursor = kyro_merge_state(&s.cursor, slot_of(it.scene));
    return true;
}

// The bounds after a triangle of the last item: its record and an entry in each tile of its box
bool scene_add_tri(KyroDev* d, const drm_kyro_triangle_state& t, const drm_kyro_triangle_uv& uv, const drm_kyro_triangle_specular& sp) {
    Scene& s = d->scene;
    if (!s.tris.push(t) || !s.uv.push(uv) || !s.spec.push(sp)) return false;
    SceneItem& last = s.items.back();
    ++last.scene.triangle_count;
    int copy;
    (void)kyro_merge_record(&s.cursor, &last.cursor, slot_of(last.scene), &copy);
    uint32_t span[4];
    if (!kyro_triangle_tiles(&t, s.cols, s.rows, span)) return true;
    for (uint32_t y = span[2]; y <= span[3]; ++y)
        for (uint32_t x = span[0]; x <= span[1]; ++x) {
            uint32_t& n = s.lists[y * s.cols + x];
            s.list_dw += kyro_list_round(n + 3) - kyro_list_round(n + 2);
            ++n;
        }
    return true;
}

// D28S4 words over a whole depth buffer
void zs_fill(KyroDev* d, const ZsTarget& z, uint32_t word) {
    volatile uint32_t* p = d->base.pixels + z.vram / 4;
    const size_t n = size_t{zs_pitch(z.width) / 4} * zs_rows(z.height);
    for (size_t i = 0; i < n; ++i) p[i] = word;
}

// The started render ends: the five progress counters of the ISP hold still for 2 ms (kyro_wait_render), then the 3D
// unit goes back into reset
bool render_wait(KyroDev* d) {
    if (!d->running) return true;
    d->running = false;
    ++d->rstats.waits;
    if (d->uc.on) { // the firmware's status word
        if (ucode_render_wait(d)) return true;
        ++d->rstats.timeouts, d->dead = true;
        return false;
    }
    bool ok = false;
    uint64_t t0 = now_us(d->ring);
    while (!(ok = rd(d, kRenderSig0) != 0) && now_us(d->ring) - t0 < 100000) delay_us(d->ring, 100);
    if (ok) {
        uint32_t prev[5] = {};
        uint64_t quiet = now_us(d->ring);
        t0 = quiet, ok = false;
        while (now_us(d->ring) - t0 < 500000) {
            for (uint32_t i = 0; i < 5; ++i) {
                const uint32_t v = rd(d, kSigRegs[i]);
                if (v != prev[i]) prev[i] = v, quiet = now_us(d->ring);
            }
            if (now_us(d->ring) - quiet >= 2000) {
                ok = true;
                break;
            }
            delay_us(d->ring, 100);
        }
    }
    wr(d, kSoftReset, d->reset_bits & ~kRst3d);
    (void)rd(d, kSoftReset);
    delay_us(d->ring, 10);
    if (!ok) ++d->rstats.timeouts;
    return ok;
}

// The open scene as one ISP scene: built in system memory while the last render may still run, uploaded after it, then
// started; wait: returns once it ended
bool render_scene(KyroDev* d, bool wait) {
    Scene& s = d->scene;
    const bool zclear = s.zclear && s.ds;
    if (!s.target.valid() || d->dead || (s.empty() && !s.clear)) {
        if (wait) render_wait(d);
        return true;
    }
    const Target& t = s.target;
    const uint32_t tiles = s.cols * s.rows;
    drm_kyro_render_chain c{};
    c.width = t.width, c.height = t.height, c.pitch = t.pitch;
    c.clear_argb = s.clear_argb, c.clear_depth = s.zclear_depth, c.clear_stencil = s.zclear_stencil;
    drm_kyro_chain_scene none{};
    const uint32_t n = s.items.empty() ? 1u : static_cast<uint32_t>(s.items.size());
    s.merge.resize(n);
    if (s.items.empty()) {
        s.merge[0] = kyro_merge_item{&none, nullptr, nullptr, nullptr, {0, 0}};
    } else {
        for (uint32_t i = 0; i < n; ++i) {
            const SceneItem& it = s.items[i];
            const bool two = it.scene.stage_count == 2, spec = it.scene.state.flags & KYRO_STATE_SPECULAR;
            s.merge[i] = kyro_merge_item{&it.scene, &s.tris[it.first], two ? &s.uv[it.first] : nullptr, spec ? &s.spec[it.first] : nullptr,
                                         {it.tex[0], it.tex[1]}};
        }
    }
    s.build.resize(KYRO_SCENE_PB_OFFSET / 4 + d->pb_dwords);
    s.scratch.resize(size_t{tiles} * KYRO_MERGE_SCRATCH);
    if (s.build.failed() || s.scratch.failed() || s.merge.failed()) {
        scene_reset(d);
        return pipe_decline(d->base, "powervr-kyro: out of memory");
    }
    uint32_t* ra = s.build.data();
    uint32_t* pb = ra + KYRO_SCENE_PB_OFFSET / 4;
    const uint32_t input = s.clear ? 0u : static_cast<uint32_t>(t.vram);
    uint32_t used = kyro_merged_build(ra, d->scene_off, &c, s.table.data(), s.merge.data(), n, input, zclear, s.scratch.data(),
                                      d->pb_dwords - kBgReserve, 1, 0, 1);
    if (!used) { // the bounds are above what the build takes
        scene_reset(d);
        return pipe_decline(d->base, "powervr-kyro: scene larger than its bounds");
    }
    if (input) used = backgrounds(d, pb, used, input);

    render_wait(d);
    // kyro_render_chain_ioctl: no depth, the 3D unit held in reset over the upload
    rwr(d, kZsCtl, (s.cols - 1) << 7);
    rwr(d, kZsAddr, 0);
    (void)rd(d, kZsAddr);
    d->reset_bits = rd(d, kSoftReset) | kRst3d;
    rwr(d, kSoftReset, d->reset_bits & ~kRst3d);
    (void)rd(d, kSoftReset);
    delay_us(d->ring, 10);
    put(d, d->scene_off, ra, kyro_scene_ra_upload_bytes(t.width, t.height) / 4);
    put(d, d->scene_off + KYRO_SCENE_PB_OFFSET, pb, used);
    rwr(d, kSoftReset, d->reset_bits);
    render_registers(d, t);
    if (s.ds) { // the background writes the clear, else each tile loads; both store
        rwr(d, kZsCtl, (s.cols - 1) << 7 | (zclear ? 0u : kZsLoadStencil | kZsLoadDepth) | kZsStoreStencil | kZsStoreDepth);
        rwr(d, kZsAddr, static_cast<uint32_t>(s.zs.vram));
        s.zclear = false;
    }
    (void)rd(d, kSoftReset);
    if (d->uc.on) {
        if (!ucode_render_submit(d)) return d->dead = true, pipe_decline(d->base, "powervr-kyro: firmware lost");
    } else {
        wr(d, kStartRender, 1);
    }
    d->running = true;
    RenderStats& st = d->rstats;
    ++st.scenes, st.tris += s.tris.size(), st.items += s.items.size();
    st.upload_kib += (kyro_scene_ra_upload_bytes(t.width, t.height) + uint64_t{used} * 4) >> 10;
    scene_reset(d);
    return wait ? render_wait(d) : true;
}

} // namespace fb::kyro
