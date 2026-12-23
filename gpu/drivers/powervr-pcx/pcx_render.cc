// PowerVR PCX2 renders: a scene per frame in rotated parameter sets, rendered on flushes, waits and target changes and
// when a parameter memory runs full (by tile bands, the frame recorded); depth layers for depth clears; the target kept
// by tile copies where a scene does not clear it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/powervr-pcx/pcx_internal.h"

#include "core/shader/fmath.h"

namespace fb::pcx {

namespace fm = gpu::fmath;

namespace {

void set_buffers(PcxDev* d, ParamSet& s, Buffers& b) {
    b = {};
    b.isp_block = s.isp_block;
    b.block_shift = static_cast<uint32_t>(__builtin_ctz(s.block_bytes / 4));
    b.isp_dwords = kPlaneBytes / 4, b.region_dwords = kRegionBytes / 4, b.slot_dwords = s.block_bytes / 4;
    b.tsp = s.tsp_host, b.tsp_dwords = s.tsp_bytes / 4, b.tsp_tag_base = s.tsp_off >> 3;
    b.tsp_dev = reinterpret_cast<volatile uint32_t*>(d->lmem + s.tsp_off);
}

// 16 bit target pixel or 32 bit xRGB as 555
uint16_t pixel555(const volatile uint8_t* p, uint32_t cpp, bool x555) {
    if (cpp >= 3) return static_cast<uint16_t>((p[2] >> 3) << 10 | (p[1] >> 3) << 5 | p[0] >> 3);
    const uint16_t c = static_cast<uint16_t>(p[0] | p[1] << 8);
    return x555 ? c & 0x7fff : static_cast<uint16_t>(((c >> 1) & 0x7fe0) | (c & 0x1f));
}

// The background object cannot keep the target (board 2026-11-14): a render over a target whose content is not in the
// scene gets, for every tile it lists, a 555 texture copy of that tile as the background (565 loses the green LSB, 32 bit
// targets their low bits)
void keep_target(PcxDev* d) {
    Scene& s = d->scene;
    const Target& t = d->target;
    const uint32_t ntiles = s.xtiles() * s.ytiles();
    if (s.clearing() || !t.valid() || !d->fb->pixels) return;
    if (!d->keep_listed.resize(ntiles) || !d->keep_tex.resize(ntiles)) return;
    s.keep_tiles(d->keep_listed.data());
    uint32_t n = 0;
    for (uint32_t i = 0; i < ntiles; ++i) n += d->keep_listed[i];
    if (!n) return;
    const uint32_t bytes = n * kTile * kTile * 2;
    uint32_t off = d->heap.alloc(bytes, kLmemUnit, d->lmem_bytes, false);
    if (off == ~0u && tex_evict(d, bytes)) off = d->heap.alloc(bytes, kLmemUnit, d->lmem_bytes, false);
    if (off == ~0u) return;
    wait_render(d, d->seq_kicked); // the renders so far and the display's engine wrote the target
    sync_display(d);
    const auto* src = reinterpret_cast<const volatile uint8_t*>(d->fb->pixels) + t.vram;
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    const bool x555 = t.fmt == abi::PipeFmt::kB5G5R5A1Unorm;
    uint16_t words[kTile * kTile];
    for (uint32_t i = 0, slot = 0; i < ntiles; ++i) {
        d->keep_tex[i] = 0;
        if (!d->keep_listed[i]) continue;
        const uint32_t x0 = (i % s.xtiles()) << kTileShift, y0 = (i / s.xtiles()) << kTileShift;
        for (uint32_t y = 0; y < kTile; ++y)
            for (uint32_t x = 0; x < kTile; ++x) {
                const uint32_t px = mn(x0 + x, t.width - 1), py = mn(y0 + y, t.height - 1);
                words[twiddle(x, y)] = pixel555(src + size_t{py} * t.pitch + px * cpp, cpp, x555);
            }
        const uint32_t at = off + slot * kTile * kTile * 2;
        tex_pack_dwords(words, kTile * kTile, reinterpret_cast<volatile uint32_t*>(d->lmem + at));
        d->keep_tex[i] = kTex16Bit | ((at >> 1) & kTexAddrMask);
        ++slot;
    }
    d->stats.keep_tiles += n;
    lmem_retire(d, off, bytes, false, d->scene_gen);
    s.set_keep(d->keep_tex.data(), d->scene_filter != static_cast<int>(kFilterPoint));
}

uint32_t pack_mode(const Target& t) {
    switch (t.fmt) {
    case abi::PipeFmt::kB5G6R5Unorm: return kFmt565 | kPackDither;
    case abi::PipeFmt::kB5G5R5A1Unorm: return kFmt555 | kPackDither;
    case abi::PipeFmt::kB8G8R8Unorm: return kFmt888;
    default: return kFmt8888;
    }
}

void submit(PcxDev* d, const RenderInfo& info) {
    ParamSet& s = d->sets[d->cur];
    d->scene.flush_tsp();
    Target t = d->target;
    t.packmode = pack_mode(t);
    sync_display(d); // its engine may still write the target or the textures
    kick(d, s, info, t);
    d->kick_mem = t.vram, d->kick_bytes = uint64_t{t.pitch} * t.height;
    tex_rendered(d, d->kick_mem, d->kick_bytes);
}

// TSP area sizes from use: double after a render that ran out, else the window's peak times two (at least kTspMinBytes),
// so textures get the rest of local memory
void tsp_track(PcxDev* d, uint32_t used, bool full) {
    const uint32_t max = mn(kTspLimit, d->lmem_bytes / 4);
    d->tsp_peak = mx(d->tsp_peak, used);
    if (full) {
        d->tsp_want = mn(2 * d->tsp_want, max), d->tsp_peak = 0, d->tsp_renders = 0;
    } else if (++d->tsp_renders >= kTspWindow) {
        uint32_t want = kTspMinBytes;
        while (want < 2 * d->tsp_peak) want *= 2;
        if (want < d->tsp_want) d->tsp_want = mn(want, max);
        d->tsp_peak = 0, d->tsp_renders = 0;
    }
}

void next_set(PcxDev* d) { d->cur = (d->cur + 1) % static_cast<uint32_t>(d->sets.size()); }

// A deferred frame: halves of the tile rows, halved again while a band overflows, each band with all the recorded
// geometry in the next parameter set; a single tile row that still overflows leaves out what does not fit
void render_bands(PcxDev* d) {
    Scene& s = d->scene;
    gpu::Vec<uint32_t> stack; // pairs ty0, ty1
    bool first = true;
    if (!stack.reserve(4 * s.ytiles() + 4)) return;
    (void)stack.push((s.ytiles() + 1) / 2), (void)stack.push(s.ytiles());
    (void)stack.push(0), (void)stack.push((s.ytiles() + 1) / 2);
    while (!stack.empty()) {
        const uint32_t ty1 = stack.back();
        stack.pop();
        const uint32_t ty0 = stack.back();
        stack.pop();
        if (ty0 >= ty1) continue;
        if (!first) {
            next_set(d);
            if (d->sets[d->cur].seq) wait_render(d, d->sets[d->cur].seq);
        }
        Buffers buf;
        set_buffers(d, d->sets[d->cur], buf);
        if (!s.replay(buf, ty0, ty1, false)) {
            if (ty1 - ty0 > 1) {
                const uint32_t mid = (ty0 + ty1 + 1) / 2;
                (void)stack.push(mid), (void)stack.push(ty1), (void)stack.push(ty0), (void)stack.push(mid);
                continue;
            }
            s.replay(buf, ty0, ty1, true);
            ++d->stats.band_drops;
        }
        first = false;
        ++d->stats.bands;
        keep_target(d);
        RenderInfo info;
        if (s.finish(info)) submit(d, info), tsp_track(d, info.tsp_used * 4, s.full() == Full::kTsp);
    }
}

} // namespace

// Window z to the depth value of a polarity: nearest wins, larger is nearer (D3D HAL mapping); GREATER / GEQUAL reversed
float depth_value(const PcxDev*, float z, int polarity) {
    return polarity == 2 ? kDepthScale * z : kDepthScale * (1.0f - z);
}

bool scene_open(PcxDev* d) {
    if (d->scene_open) return true;
    if (!d->target.valid() || d->dead || d->sets.empty()) return false;
    ParamSet& s = d->sets[d->cur];
    if (s.seq) wait_render(d, s.seq);
    if (s.tsp_bytes != d->tsp_want) (void)tsp_resize(d, s, d->tsp_want);
    Buffers buf;
    set_buffers(d, s, buf);
    if (!d->scene.begin(buf, d->target.width, d->target.height)) return false;
    d->scene.set_clear(d->clear_pending, d->clear_rgb);
    d->scene.record(d->rec_frames != 0); // the band renders' record only after a recent overflow
    if (d->fog_on) d->scene.set_fog(d->fog_amount, d->fog_rgb);
    d->scene_open = true, ++d->scene_gen;
    d->scene_polarity = 0, d->scene_filter = -1, d->scene_fogged = false;
    return true;
}

// The open scene ends: the next one in the next parameter set
void close_scene(PcxDev* d) {
    if (!d->scene_open) return;
    d->scene_open = false, d->chain = false;
    d->scene.rec_reset();
    if (d->seq_kicked <= d->seq_done) d->gen_done = d->scene_gen;
    else if (!d->closing.push({d->scene_gen, d->seq_kicked})) wait_render(d, d->seq_kicked), d->gen_done = d->scene_gen;
    if (d->rec_frames) --d->rec_frames;
    next_set(d);
    lmem_reclaim(d);
}

// Renders the open scene. keep_open: inside a frame (flushes, waits) the scene stays open, later geometry is appended
// behind what the render reads and the next render repeats all, as the background object cannot keep the target
void render_scene(PcxDev* d, bool keep_open) {
    if (!d->scene_open && (!d->clear_pending || !scene_open(d))) return;
    Scene& s = d->scene;
    if (d->chain && !s.deferred() && s.nbins() == d->chain_bins) { // nothing new: the target shows it
        ++d->stats.skipped;
    } else if (s.deferred()) {
        render_bands(d);
    } else {
        keep_target(d);
        RenderInfo info;
        if (s.finish(info)) submit(d, info), tsp_track(d, info.tsp_used * 4, s.full() == Full::kTsp);
    }
    d->chain_bins = s.nbins();
    d->clear_pending = false;
    if (keep_open) {
        d->chain = true;
        return;
    }
    close_scene(d);
}

// A rendered scene's fixed parameter memory is rewritten (background depth): its renders first
void scene_quiesce(PcxDev* d) {
    if (!d->chain || d->scene.deferred()) return;
    wait_render(d, d->seq_kicked);
    d->chain = false;
}

// A new depth layer (depth clear, scissored colour clear, depth mapping change); the scene renders when they are used up
void scene_layer(PcxDev* d, float dz, bool clip) {
    if (!d->scene_open) return;
    if (!d->scene.layer(dz, clip)) return render_scene(d, true);
    ++d->stats.layers;
}

void scene_zclear(PcxDev* d, const ZClear& z, int polarity) {
    const float dz = depth_value(d, z.z, polarity);
    if (!d->scene_open) return;
    if (!d->scene.layer_rect(z.x0, z.y0, z.x1, z.y1, dz, dz != 0.0f)) return render_scene(d, true);
    ++d->stats.layers;
}

// A primitive did not fit: the frame goes on recorded only and renders by bands, or (no record) renders in two parts
// and the next frames record
bool scene_full(PcxDev* d) {
    Scene& s = d->scene;
    if (s.recording() && s.full() != Full::kHost) {
        s.defer();
        return true;
    }
    d->rec_frames = kRecFrames;
    render_scene(d, false);
    return scene_open(d);
}

} // namespace fb::pcx
