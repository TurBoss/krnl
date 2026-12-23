// NVIDIA Kepler compute (KEPLER_COMPUTE_A/B): object setup and grid launches through queue meta data (QMD)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Methods of cla0c0.h / cla1c0.h, QMD fields of cla0c0qmd.h (V00_06) and cla1c0qmd.h (V01_07), whose positions
// agree for every field written here; setup and QMD defaults follow Mesa nve4_compute.c.

#include "pipe.h"

namespace fb::kep {

namespace {

enum : uint32_t {
    cSharedWindow = 0x0214, cCwdRefCounter = 0x0248, cSendPcasA = 0x02b4, cSendSignalingPcasB = 0x02bc,
    cLocalNonThrottledA = 0x02e4, cLocalThrottledA = 0x02f0, cSpaVersion = 0x0310, cLocalWindow = 0x077c,
    cLocalA = 0x0790, cWaitForIdle = 0x0110, cSamplerPoolA = 0x155c, cHeaderPoolA = 0x1574, cProgramRegionA = 0x1608,
    cInvalidateShaderCaches = 0x1698, cBindlessTexture = 0x2608,
};
constexpr uint32_t kPcasInvalidate = 1, kPcasSchedule = 2;
constexpr uint32_t kCrsBytes = 0x800; // Mesa nve4_compute_setup_launch_desc

// MW(hi:lo) of the QMD headers
void qmd_set(uint32_t* q, uint32_t hi, uint32_t lo, uint64_t v) {
    for (uint32_t b = lo; b <= hi; ++b, v >>= 1)
        if (v & 1) q[b / 32] |= 1u << (b % 32);
}

void qmd_cb(uint32_t* q, uint32_t i, uint64_t va, uint32_t size) {
    qmd_set(q, 640 + i, 640 + i, 1);                                // CONSTANT_BUFFER_VALID(i)
    qmd_set(q, 959 + i * 64, 928 + i * 64, static_cast<uint32_t>(va)); // CONSTANT_BUFFER_ADDR_LOWER(i)
    qmd_set(q, 967 + i * 64, 960 + i * 64, va >> 32 & 0xff);       // CONSTANT_BUFFER_ADDR_UPPER(i)
    qmd_set(q, 991 + i * 64, 975 + i * 64, size);                    // CONSTANT_BUFFER_SIZE(i)
}

} // namespace

// nve4_screen_compute_setup: local memory per SM (non-throttled and throttled), windows, code and texture pools
void emit_cp_setup(Device& d, Pb& pb) {
    const PipeCtx& c = ctx(d);
    const bool gk110 = d.chip->cls_compute == 0xa1c0;
    const uint64_t tls = c.tls.va(), per_sm = c.tls.size / (d.gr.topo.tpc_total ? d.gr.topo.tpc_total : 1);
    const uint64_t code = c.code.va(), tic = c.txc.va(), tsc = tic + 0x10000;
    pb.sq(kCp, cLocalA, hi(tls), lo(tls));
    pb.sq(kCp, cLocalNonThrottledA, static_cast<uint32_t>(per_sm >> 32) & 0xff, static_cast<uint32_t>(per_sm) & ~0x7fffu, 0xff);
    pb.sq(kCp, cLocalThrottledA, static_cast<uint32_t>(per_sm >> 32) & 0xff, static_cast<uint32_t>(per_sm) & ~0x7fffu, 0xff);
    pb.sq(kCp, cLocalWindow, 0xffu << 24);
    pb.sq(kCp, cSharedWindow, 0xfeu << 24);
    pb.sq(kCp, cProgramRegionA, hi(code), lo(code));
    pb.sq(kCp, cSpaVersion, gk110 ? 0x400u : 0x300u); // SET_SPA_VERSION major 4 / 3 as Mesa
    pb.sq(kCp, cHeaderPoolA, hi(tic), lo(tic), kTexEntries - 1);
    pb.sq(kCp, cSamplerPoolA, hi(tsc), lo(tsc), kTexEntries - 1);
    if (gk110) { // SET_CWD_REF_COUNTER 63..0 to 0x380, then idle (Mesa nve4_screen_compute_setup, NVF0)
        pb.ni(kCp, cCwdRefCounter, 64);
        for (uint32_t i = 64; i-- > 0;) pb.word(0x38000u | i);
        pb.sq(kCp, cWaitForIdle, 0);
    }
    pb.sq(kCp, cBindlessTexture, 0); // texture handles in c[0]
    pb.sq(kCp, cInvalidateShaderCaches, 0x1011);
}

uint32_t storage_aux_words(uint32_t nimg) { return nv::gf100::storage_aux_words(nimg, kKepBufInfo, kKepImgInfo); }

bool storage_aux(Device& d, const Program& p, const P::Mem* sbuf, uint32_t nsbuf, const ImgSlot* img, uint32_t nimg, uint32_t* aux) {
    return nv::gf100::storage_aux(d, p.sbuf_mask, sbuf, nsbuf, img, nimg, kKepBufInfo, kKepImgInfo, aux);
}

// Images always take the global path on Kepler (kep_cg.h)
const Program* image_program(Device& d, const Program* p, const gpu::shader::Module& ir, const P::Image* bound, uint32_t units,
                             ImgSlot* img, uint32_t& nimg) {
    return nv::gf100::image_program(d, p, ir, bound, units, true, img, nimg,
                                    [&](Program& shell, const nvf::Sm20Image* key) { return program_variant(d, shell, ir, key); });
}

// One QMD per dispatch in the launch ring: c[0] with handles, buffer table and image info, c[b + 1] IR constant
// buffer b; the launch ends with WAIT_FOR_IDLE so later 3D, copies and CPU reads see its writes.
bool pipe_dispatch(FbDev* self, P::State& st, const P::Dispatch& dp) {
    Device& d = dev(self);
    PipeCtx& c = ctx(d);
    const Program* p = st.cs ? prog(st.cs) : nullptr;
    if (!p || p->stage != kStageCs || !st.cs_ir) return nv::no(d, "compute shader");
    ImgSlot img[nvf::kSm20MaxImages];
    uint32_t nimg = 0;
    p = image_program(d, p, *st.cs_ir, st.img, P::kMaxImages, img, nimg);
    if (!p) return false;
    uint32_t g[3] = {dp.groups[0], dp.groups[1], dp.groups[2]};
    if (dp.indirect.size >= 12) {
        if (!nv::gf100::in_fb(d, dp.indirect, 12)) return nv::no(d, "indirect dispatch buffer");
        chans_idle(d); // the counts may come from earlier GPU work
        for (uint32_t i = 0; i < 3; ++i) g[i] = d.vrd32(d.scanout_vram + dp.indirect.vram + 4 * i);
    }
    if (!g[0] || !g[1] || !g[2]) return true;
    for (uint32_t& n : g) n = n > P::kMaxGroups ? P::kMaxGroups : n; // client undefined behaviour, kept bounded
    const uint32_t* bs = st.cs_ir->local_size;
    const uint32_t threads = bs[0] * bs[1] * bs[2];
    if (!threads || threads > 1024 || bs[2] > 64) return nv::no(d, "workgroup size", threads);
    if (p->shared_bytes > 48 * 1024) return nv::no(d, "shared memory", p->shared_bytes);

    uint32_t aux[kAuxBytes / 4] = {};
    if (!storage_aux(d, *p, st.sbuf, P::kMaxStorageBufs, img, nimg, aux)) return false;
    bool tex_written = false;
    for (uint32_t u = 0; u < kKepMaxTex; ++u) {
        if (!(p->tex_mask >> u & 1)) continue;
        const P::TexBinding& tb = st.tex[kStageCs][u];
        if (!tb.bound()) return nv::no(d, "unbound texture unit", u);
        if (!tex_entry(d, kStageCs, u, tb, aux[kKepTexHandles / 4 + u], tex_written)) return false;
    }
    // QMD, c[0] and user constants in one CPU-visible launch ring allocation, CB addresses 256 aligned
    uint32_t cb_size[kCpCbUser]{}, user_bytes = 0;
    uint64_t cb_va[kCpCbUser]{};
    for (uint32_t b = 0; b < P::kMaxCbufs; ++b) {
        if (!(p->cbuf_mask >> b & 1)) continue;
        if (b >= kCpCbUser) return nv::no(d, "compute constant buffer slot", b + 1);
        const P::CBuf& cb = st.cb[kStageCs][b];
        if (cb.mem.size) {
            if (!nv::gf100::cb_bo(d, cb, kCbMax, cb_va[b], cb_size[b])) return false;
            continue;
        }
        if (!cb.cpu || !cb.bytes) return nv::no(d, "constant buffer source");
        cb_size[b] = static_cast<uint32_t>(nv::gf100::align_up(cb.bytes < kCbMax ? cb.bytes : kCbMax, 256));
        user_bytes += cb_size[b];
    }
    const uint64_t bytes = kQmdBytes + kAuxBytes + user_bytes;
    if (bytes > c.launch.seg_bytes()) return nv::no(d, "compute constants larger than a launch segment");
    uint64_t at;
    if (!c.launch.alloc(c.gr, bytes, 256, at)) return nv::no(d, "launch ring");
    const uint64_t qmd_va = kVmBase + at, aux_va = qmd_va + kQmdBytes;
    for (uint32_t i = 0; i < kAuxBytes / 4; ++i) *d.cpu32(at + kQmdBytes + i * 4) = abi::cpu_to_le32(aux[i]);
    uint64_t put = at + kQmdBytes + kAuxBytes;
    for (uint32_t b = 0; b < kCpCbUser; ++b) {
        if (!(p->cbuf_mask >> b & 1) || cb_va[b]) continue;
        const P::CBuf& cb = st.cb[kStageCs][b];
        const uint32_t n = cb.bytes < cb_size[b] ? cb.bytes : cb_size[b];
        for (uint32_t i = 0; i < cb_size[b]; i += 4) {
            uint32_t v = 0;
            if (i < n) __builtin_memcpy(&v, cb.cpu + i, i + 4 <= n ? 4 : n - i);
            *d.cpu32(put + i) = v;
        }
        cb_va[b] = kVmBase + put, put += cb_size[b];
    }

    uint32_t q[kQmdBytes / 4] = {};
    const bool v1 = d.chip->cls_compute == 0xa1c0; // KEPLER_COMPUTE_B: QMD V01_07, else V00_06 (as NVK)
    qmd_set(q, 255, 250, 0x3f);                     // INVALIDATE_TEXTURE_HEADER .. SHADER_CONSTANT caches
    qmd_set(q, 287, 256, p->off);                   // PROGRAM_OFFSET
    qmd_set(q, 366, 366, 1);                        // RELEASE_MEMBAR_TYPE FE_SYSMEMBAR
    qmd_set(q, 369, 368, 1);                        // CWD_MEMBAR_TYPE L1_SYSMEMBAR
    qmd_set(q, 378, 378, 1);                        // API_VISIBLE_CALL_LIMIT NO_CHECK
    qmd_set(q, 415, 384, g[0]);                     // CTA_RASTER_WIDTH
    qmd_set(q, 431, 416, g[1]);                     // CTA_RASTER_HEIGHT
    qmd_set(q, 447, 432, g[2]);                     // CTA_RASTER_DEPTH
    const uint32_t shared = static_cast<uint32_t>(nv::gf100::align_up(p->shared_bytes, 0x100));
    qmd_set(q, 561, 544, shared);                   // SHARED_MEMORY_SIZE
    qmd_set(q, 579, 576, v1 ? 7 : 6);               // QMD_VERSION
    qmd_set(q, 583, 580, v1 ? 1 : 0);               // QMD_MAJOR_VERSION
    qmd_set(q, 607, 592, bs[0]);                    // CTA_THREAD_DIMENSION0..2
    qmd_set(q, 623, 608, bs[1]);
    qmd_set(q, 639, 624, bs[2]);
    qmd_set(q, 671, 669, shared > 32 * 1024 ? 3 : shared > 16 * 1024 ? 2 : 1); // L1_CONFIGURATION 48 / 32 / 16 KiB
    qmd_cb(q, 0, aux_va, kAuxBytes);
    for (uint32_t b = 0; b < kCpCbUser; ++b)
        if (p->cbuf_mask >> b & 1) qmd_cb(q, b + 1, cb_va[b], cb_size[b]);
    qmd_set(q, 1463, 1440, nv::gf100::align_up(p->local_bytes, 16)); // SHADER_LOCAL_MEMORY_LOW_SIZE
    qmd_set(q, 1471, 1467, p->barriers ? 1 : 0);                     // BARRIER_COUNT
    qmd_set(q, 1503, 1496, p->gprs);                                 // REGISTER_COUNT
    qmd_set(q, 1527, 1504, kCrsBytes);                               // SHADER_LOCAL_MEMORY_CRS_SIZE
    qmd_set(q, 1535, 1528, 0x30);                                    // SASS_VERSION as Mesa and NVK
    for (uint32_t i = 0; i < kQmdBytes / 4; ++i) *d.cpu32(at + i * 4) = abi::cpu_to_le32(q[i]);

    serialize_if_busy(d); // 3D results are inputs
    pipe_cs_invocations(d, uint64_t{g[0]} * g[1] * g[2] * threads); // counted by the CPU, as Mesa nvc0
    {
        Pb pb(c.gr, 8);
        if (!pb.ok()) return nv::no(d, "push buffer");
        pb.sq(kCp, cSendPcasA, static_cast<uint32_t>(qmd_va >> 8));
        pb.sq(kCp, cSendSignalingPcasB, kPcasInvalidate | kPcasSchedule);
        pb.sq(kCp, cWaitForIdle, 0);
    }
    (void)tex_written; // the QMD invalidates the texture header and sampler caches on every launch
    c.mem_dirty = c.tex_dirty = true;
    return true;
}

} // namespace fb::kep
