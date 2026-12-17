// NVIDIA GF100 COMPUTE engine (class 0x90c0): channel setup and dispatches of IR compute shaders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Reference: Mesa nvc0_compute.c (nvc0_screen_compute_setup, nvc0_launch_grid) and nvc0_compute.xml.h.

#include "pipe_int.h"
#include "cg/sm20_cg.h"

namespace fb::nvf {

namespace {

// nvc0_compute.xml.h
enum : uint32_t {
    cLocalPosAlloc = 0x0204, cSharedBase = 0x0214, cBindTsc = 0x0228, cBindTic = 0x022c, cGridDimYx = 0x0238,
    cSharedSize = 0x024c, cComputeBegin = 0x029c, cUnk02a0 = 0x02a0, cGprAlloc = 0x02c0, cUnk02c4 = 0x02c4,
    cGlobalBase = 0x02c8, cCacheSplit = 0x0308, cUnk0360 = 0x0360, cLaunch = 0x0368, cUnk036c = 0x036c,
    cBlockDimYx = 0x03ac, cStartId = 0x03b4, cMpLimit = 0x0758, cLocalBase = 0x077c, cGridId = 0x0780,
    cTempAddress = 0x0790, cWarpTempAlloc = 0x07a0, cComputeEnd = 0x0a04, cUnk0a08 = 0x0a08, cCallLimitLog = 0x0d64,
    cWaitForIdle = 0x0110, cTscFlush = 0x1330, cTicFlush = 0x1334, cTexCacheCtl = 0x1338, cTscAddress = 0x155c,
    cTicAddress = 0x1574, cTexMisc = 0x1664, cCodeAddress = 0x1608, cCbSize = 0x2380, cCbBind = 0x1694, cFlush = 0x1698,
};
// FLUSH bits as Mesa names them
constexpr uint32_t kFlushCode = 0x1, kFlushGlobal = 0x10, kFlushUnk8 = 0x100, kFlushCb = 0x1000;
constexpr uint32_t kCacheSplit48kShared = 3;

} // namespace

// nvc0_screen_compute_setup; the TLS and code areas are the 3D engine's (tls_reserve and code_grow follow both)
void cp_setup(Device& d, Pb& pb) {
    const Accel& a = *d.accel;
    const uint64_t tls = a.tls.va(), code = a.code.va(), tic = a.txc.va(), tsc = tic + 0x10000;
    pb.sq(kCp, 0x0000, 0x90c0);
    pb.sq(kCp, cMpLimit, d.gr.topo.tpc_total);
    pb.sq(kCp, cCallLimitLog, 0xf);
    pb.sq(kCp, cUnk02a0, 0x8000);
    pb.sq(kCp, cUnk02c4, 0);
    pb.ni(kCp, cGlobalBase, 0x100); // identity windows of the 40-bit address space, read and write
    for (uint32_t i = 0; i <= 0xff; ++i) pb.word(0xcu << 28 | i << 16 | i);
    pb.sq(kCp, cUnk02c4, 1);
    pb.sq(kCp, cTempAddress, hi(tls), lo(tls), static_cast<uint32_t>(a.tls.size >> 32), static_cast<uint32_t>(a.tls.size));
    pb.sq(kCp, cWarpTempAlloc, 0);
    pb.sq(kCp, cLocalBase, 0xffu << 24);
    pb.sq(kCp, cCacheSplit, kCacheSplit48kShared);
    pb.sq(kCp, cSharedBase, 0xfeu << 24);
    pb.sq(kCp, cSharedSize, 0);
    pb.sq(kCp, cCodeAddress, hi(code), lo(code));
    pb.sq(kCp, cTicAddress, hi(tic), lo(tic), kTexEntries - 1);
    pb.sq(kCp, cTscAddress, hi(tsc), lo(tsc), kTexEntries - 1);
}

// One grid launch per dispatch: c[0] carries the storage buffer table, c[b + 1] IR constant buffer b. The COMPUTE
// constant buffer and texture bindings alias the 3D ones (Mesa), so the 3D shadows are dropped afterwards; the
// launch ends with WAIT_FOR_IDLE so later 3D, copies and CPU reads see its writes.
uint64_t img_va(const Device& d, const P::Image& im) {
    return gpu_va(d, im.tex.target == abi::PipeTexTarget::kBuffer ? kVmBase : kVmBlBase, im.tex.mem);
}

// c[0] words a program reads: the driver words and the buffer table, then the info of its images
uint32_t storage_aux_words(uint32_t nimg) { return (nimg ? kSm20ImgInfo + kSm20ImgInfoStride * nimg : kSm20BufInfo + 16 * kSm20MaxBufs) / 4; }

bool storage_aux(Device& d, const Program& p, const P::Mem* sbuf, uint32_t nsbuf, const ImgSlot* img, uint32_t nimg, uint32_t* aux) {
    static_assert(kSm20AuxBytes <= kCpAuxBytes && kSm20AuxBytes <= kAuxBytes);
    if (p.sbuf_mask >> (nsbuf < kSm20MaxBufs ? nsbuf : kSm20MaxBufs)) return nv::no(d, "storage buffer binding");
    for (uint32_t b = 0; b < kSm20MaxBufs; ++b) { // unbound ones have 0 bytes, so every access is dropped
        uint32_t* w = aux + (kSm20BufInfo + 16 * b) / 4;
        w[0] = w[1] = w[2] = w[3] = 0;
        if (!(p.sbuf_mask >> b & 1) || !sbuf[b].size) continue;
        const P::Mem& m = sbuf[b];
        if (!in_fb(d, m, m.size)) return nv::no(d, "storage buffer outside VRAM", b);
        const uint64_t va = gpu_va(d, kVmBase, m);
        w[0] = lo(va), w[1] = static_cast<uint32_t>(va >> 32);
        w[2] = static_cast<uint32_t>((m.size > 0xffffffffu ? 0xffffffffu : m.size) & ~3ull);
    }
    for (uint32_t k = 0; k < nimg; ++k) __builtin_memcpy(aux + (kSm20ImgInfo + kSm20ImgInfoStride * k) / 4, img[k].info, kSm20ImgInfoStride);
    return true;
}

// Slots of the bound levels and the variant for their formats; the surface slot path cannot store formats
// without an rt format, the global path (vertex shaders) converts every format itself
const Program* image_program(Device& d, const Program* p, const gpu::shader::Module& ir, const P::Image* bound, uint32_t units,
                             ImgSlot* img, uint32_t& nimg) {
    nimg = 0;
    if (!p->img_shell) return p;
    Sm20Image key[32];
    const bool global = p->stage == 0;
    for (const gpu::shader::Image& im : ir.images) {
        if (im.unit >= units) return nv::no(d, "image unit", im.unit), nullptr;
        const P::Image& b = bound[im.unit];
        if (!b.bound()) continue;
        ImgSlot s;
        if (!in_fb(d, b.tex.mem, b.tex.mem.size) || !img_slot(b, img_va(d, b), s))
            return nv::no(d, "storage image", im.unit), nullptr;
        if (im.writes && s.raw && !global) return nv::no(d, "storage image format without stores", nv::ev(b.tex.fmt)), nullptr;
        key[im.unit] = s.key;
    }
    p = program_variant(d, *const_cast<Program*>(p), ir, key);
    if (!p) return nv::no(d, "shader for the bound images"), nullptr;
    for (uint32_t u = 0; u < 32; ++u) {
        if (!(p->img_units >> u & 1)) continue;
        if (key[u].fmt.bits[0]) img_slot(bound[u], img_va(d, bound[u]), img[nimg]);
        else img[nimg].words[4] = 0x14000; // unbound, as Mesa nvc0_validate_suf
        ++nimg;
    }
    return p;
}

bool pipe_dispatch(FbDev* self, P::State& st, const P::Dispatch& dp) {
    Device& d = dev(self);
    Accel& a = *d.accel;
    PipeCtx& c = ctx(d);
    const Program* p = st.cs ? prog(st.cs) : nullptr;
    if (!p || p->stage != kStageCs || !st.cs_ir) return nv::no(d, "compute shader");
    // images: slots of the bound levels and the program for their formats
    ImgSlot img[kSm20MaxImages];
    uint32_t nimg = 0;
    p = image_program(d, p, *st.cs_ir, st.img, P::kMaxImages, img, nimg);
    if (!p) return false;
    uint32_t g[3] = {dp.groups[0], dp.groups[1], dp.groups[2]};
    if (dp.indirect.size >= 12) {
        if (!in_fb(d, dp.indirect, 12)) return nv::no(d, "indirect dispatch buffer");
        if (!fence_wait(d, fence_emit(d))) return false; // the counts may come from earlier GPU work
        for (uint32_t i = 0; i < 3; ++i) g[i] = d.vrd32(d.scanout_vram + dp.indirect.vram + 4 * i);
    }
    if (!g[0] || !g[1] || !g[2]) return true;
    for (uint32_t& n : g) n = n > P::kMaxGroups ? P::kMaxGroups : n; // client undefined behaviour, kept bounded
    const uint32_t* bs = st.cs_ir->local_size;
    const uint32_t threads = bs[0] * bs[1] * bs[2];
    if (!threads || threads > 1024 || bs[2] > 64) return nv::no(d, "workgroup size", threads);

    // c[0]: storage buffer table and image info
    uint32_t aux[kCpAuxBytes / 4] = {};
    if (!storage_aux(d, *p, st.sbuf, P::kMaxStorageBufs, img, nimg, aux)) return false;

    // textures first: entries may wait on fences
    uint32_t tic[kHwUnits]{}, tex_mask = 0;
    bool tex_written = false;
    int seamless = -1;
    {
        const P::TexBinding* texs[1] = {st.tex[kStageCs]};
        const gpu::shader::Module* irs[1] = {st.cs_ir};
        if (!seam_plan(d, texs, &p, irs, 1, seamless)) return false;
    }
    for (uint32_t u = 0; u < P::kMaxUnits; ++u) {
        if (!(p->tex_mask >> u & 1)) continue;
        if (u >= kHwUnits) return nv::no(d, "texture unit", u);
        P::TexBinding tmp;
        const P::TexBinding& tb = unit_binding(st.tex[kStageCs], *p, u, tmp);
        if (!tb.bound()) return nv::no(d, "unbound texture unit", u);
        if (!tex_entry(d, kStageCs, u, tb, tic[u], tex_written)) return false;
        tex_mask |= 1u << u;
    }
    serialize_if_busy(d); // 3D results are inputs
    const uint64_t aux_va = c.cp_aux.va();
    cb_data(d, kCp, aux_va, kCpAuxBytes, 0, aux, storage_aux_words(nimg));
    uint64_t cb_va[kCbUser]{};
    uint32_t cb_size[kCbUser]{};
    for (uint32_t b = 0; b < P::kMaxCbufs; ++b) {
        if (!(p->cbuf_mask >> b & 1)) continue;
        if (b >= kCbUser) return nv::no(d, "constant buffer slot", b + 1);
        if (b + 1 == p->lodq_cb) seam_params(d, kStageCs, *p, st.tex[kStageCs], cb_va[b], cb_size[b]);
        else if (!cb_source(d, kStageCs, b, st.cb[kStageCs][b], cb_va[b], cb_size[b])) return false;
    }

    pipe_cs_invocations(d, uint64_t{g[0]} * g[1] * g[2] * threads); // counted by the CPU, as Mesa nvc0
    {
        Pb pb(d, 82 + 8 * kCbUser + 4 * kHwUnits + (nimg ? 14 * kSm20MaxImages : 0));
        if (!pb.ok()) return nv::no(d, "push buffer");
        pb.sq(kCp, cCbSize, kCpAuxBytes, hi(aux_va), lo(aux_va));
        pb.sq(kCp, cCbBind, 0u << 8 | 1);
        for (uint32_t b = 0; b < kCbUser; ++b)
            if (p->cbuf_mask >> b & 1) {
                pb.sq(kCp, cCbSize, cb_size[b], hi(cb_va[b]), lo(cb_va[b]));
                pb.sq(kCp, cCbBind, (b + 1) << 8 | 1);
            }
        if (nimg) { // the 3D slots alias these: both are cleared first (Mesa nvc0_compute_validate_surfaces)
            for (uint32_t k = 0; k < kSm20MaxImages; ++k) {
                pb.sq(k3d, kImageSlots + 0x20 * k, 0, 0, 0, 0, 0x14000, 0);
                const uint32_t* w = k < nimg ? img[k].words : nullptr;
                if (w) pb.sq(kCp, kImageSlots + 0x20 * k, w[0], w[1], w[2], w[3], w[4], w[5]);
                else pb.sq(kCp, kImageSlots + 0x20 * k, 0, 0, 0, 0, 0x14000, 0);
            }
        }
        if (tex_written) pb.sq(kCp, cTicFlush, 0), pb.sq(kCp, cTscFlush, 0);
        if (seamless >= 0 && seamless != c.cp_tex_misc) // the compute class has SEAMLESS_CUBE_MAP in bit 1 (gf100_compute.xml)
            pb.sq(kCp, cTexMisc, seamless ? 2u : 0u), c.cp_tex_misc = static_cast<int8_t>(seamless);
        if (tex_mask && c.cp_tex_dirty) pb.sq(kCp, cTexCacheCtl, 0), c.cp_tex_dirty = false;
        for (uint32_t u = 0; u < kHwUnits; ++u)
            if (tex_mask >> u & 1) {
                pb.sq(kCp, cBindTsc, tic[u] << 12 | u << 4 | 1);
                pb.sq(kCp, cBindTic, tic[u] << 9 | u << 1 | 1);
            }
        // code may be new since the last launch; constant buffers were rebound
        pb.sq(kCp, cFlush, kFlushCode | kFlushCb);
        pb.sq(kCp, cStartId, static_cast<uint32_t>(p->off));
        pb.sq(kCp, cLocalPosAlloc, static_cast<uint32_t>(align_up(p->local_bytes, 16)) & 0xfffff0u, 0, 0x800);
        pb.sq(kCp, cSharedSize, static_cast<uint32_t>(align_up(p->shared_bytes, 0x100)), threads, p->barriers ? 1u : 0u);
        pb.sq(kCp, cGprAlloc, p->gprs);
        pb.sq(kCp, cGridId, 1);
        pb.sq(kCp, cUnk036c, 0);
        pb.sq(kCp, cFlush, kFlushGlobal | kFlushUnk8);
        pb.sq(kCp, cBlockDimYx, bs[1] << 16 | bs[0], bs[2]);
        pb.sq(kCp, cGridDimYx, g[1] << 16 | g[0], g[2]);
        pb.sq(kCp, cComputeBegin, 0);
        pb.sq(kCp, cUnk0a08, 0);
        pb.sq(kCp, cLaunch, 0x1000);
        pb.sq(kCp, cComputeEnd, 0);
        pb.sq(kCp, cUnk0360, 1);
        pb.sq(kCp, cWaitForIdle, 0);
    }
    // buffers and textures may hold new data for 3D and later launches
    c.valid = false, c.mem_dirty = c.tex_dirty = c.cp_tex_dirty = true;
    a.pipe_state = true; // the fixed-function draws rebind their constant buffer (pipe_leave)
    return true;
}

} // namespace fb::nvf
