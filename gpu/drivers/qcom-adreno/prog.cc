// Adreno 7xx graphics program state: vertex and fragment stages and the varyings between them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Registers from a6xx.xml; the linkage as freedreno's fd6_program.cc (emit_vpc, emit_fs_inputs, emit_fs_outputs)

#include "drivers/qcom-adreno/prog.h"

#include "drivers/qcom-adreno/regs.h"

namespace fb::adreno::prog {

namespace {

using namespace reg;

constexpr uint32_t kPrimAllocThreshold = 7; // SP_LB_PARAM_LIMIT of a7xx (freedreno prim_alloc_threshold)
constexpr uint32_t kNoLoc = 0xff;

// VS outputs in VPC order and the component locations they occupy
struct Link {
    VsOutput var[kMaxOutputs];
    uint8_t locs[kMaxOutputs] = {};
    uint32_t count = 0, max_loc = 0;
    uint32_t varmask[4] = {};

    bool add(uint8_t slot, uint8_t reg, uint8_t mask, uint32_t loc) {
        const uint32_t n = 32 - __builtin_clz(mask | 1u);
        if (loc + n > kMaxLocations) return false;
        for (uint32_t j = 0; j < n; ++j) varmask[(loc + j) / 32] |= 1u << ((loc + j) % 32);
        if (loc + n > max_loc) max_loc = loc + n;
        if (reg == kNoReg) return true;
        if (count == kMaxOutputs) return false;
        var[count] = {slot, reg, mask};
        locs[count++] = static_cast<uint8_t>(loc);
        return true;
    }
};

uint8_t find(const Vs& vs, uint8_t slot) {
    for (uint32_t i = 0; i < vs.noutputs; ++i)
        if (vs.outputs[i].slot == slot) return vs.outputs[i].reg;
    return kNoReg;
}

uint32_t config(const cs::Program& p) {
    return (p.bindless & 0xfu) | kXsConfigEnabled | p.ntex << kXsConfigNtexShift | p.nsamp << kXsConfigNsampShift |
           p.nuav << kXsConfigNuavShift;
}

uint32_t footprint(const cs::Program& p) {
    return p.half_regs << kXsCntl0HalfRegShift | p.full_regs << kXsCntl0FullRegShift |
           ((p.branchstack + 1) & ~1u) << kXsCntl0BranchStackShift;
}

// Program address and private memory: the same layout for VS (0xa81b..) and PS (0xa982..)
void stage(pm4::Writer& o, const cs::Program& p, uint32_t pc, uint32_t base, uint32_t param, uint32_t pvt_base,
           uint32_t pvt_size, uint32_t stack) {
    o.reg(pc, 0);
    o.reg64(base, p.iova);
    o.reg(param, p.pvt_per_fiber >> 9);
    o.reg64(pvt_base, p.pvt_iova);
    o.reg(pvt_size, p.pvt_per_sp >> 12 | (p.pvt_per_wave ? 1u << 31 : 0));
    o.reg(stack, p.pvt_per_sp >> 11);
}

bool valid(const cs::Program& p) {
    return p.iova && p.iova % 128 == 0 && p.instrlen && p.full_regs <= 63 && p.half_regs <= 63 &&
           p.constlen % 4 == 0 && p.constlen <= 0x3fc && p.ntex <= 0xff && p.nsamp <= 0x1f && p.nuav <= 0x7f &&
           (!p.pvt_per_sp || p.pvt_iova);
}

uint32_t regs_of(uint8_t r, uint32_t n) { return r == kNoReg ? 0 : n; }
uint32_t used(uint8_t r, uint32_t bit) { return r == kNoReg ? 0 : bit; }

} // namespace

bool emit(pm4::Writer& o, const ChipInfo& chip, const Vs& vs, const Fs& fs, const Options& opt) {
    if (!valid(vs.prog) || !valid(fs.prog) || (vs.noutputs && !vs.outputs) || (fs.ninputs && !fs.inputs)) return false;
    if (fs.total_in > kMaxLocations) return false;

    // Varyings the fragment shader reads, at its locations; unwritten ones only reserve their locations
    Link l;
    for (uint32_t i = 0; i < fs.ninputs; ++i) {
        const FsInput& in = fs.inputs[i];
        if (in.loc < fs.total_in && !l.add(in.slot, find(vs, in.slot), in.mask, in.loc)) return false;
    }
    uint32_t layer_loc = kNoLoc, view_loc = kNoLoc, pos_loc = kNoLoc, psize_loc = kNoLoc, clip0_loc = kNoLoc,
             clip1_loc = kNoLoc;
    auto append = [&](uint8_t reg, uint8_t mask, uint32_t& loc) {
        if (reg == kNoReg) return true;
        loc = l.max_loc;
        return l.add(0xff, reg, mask, l.max_loc);
    };
    const uint8_t clip_cull = vs.clip_mask | vs.cull_mask;
    if (!append(vs.layer, 1, layer_loc) || !append(vs.viewport, 1, view_loc) || !append(vs.position, 0xf, pos_loc) ||
        !append(vs.point_size, 1, psize_loc) || !append(vs.clip0, clip_cull & 0xf, clip0_loc) ||
        !append(vs.clip1, clip_cull >> 4, clip1_loc))
        return false;
    if (!l.count && !l.add(0, 0, 1, l.max_loc)) return false;

    // Stage configuration; hull, domain and geometry stages are off
    o.reg(kSpUpdateCntl, kUpdateAllStages);
    o.reg(kSpVsConstConfig, vs.prog.constlen >> 2 | kConstConfigEnabled);
    o.reg(kSpHsConstConfig, 0), o.reg(kSpDsConstConfig, 0), o.reg(kSpGsConstConfig, 0);
    o.reg(kSpPsConstConfig, fs.prog.constlen >> 2 | kConstConfigEnabled);
    o.reg(kSpVsConfig, config(vs.prog));
    o.reg(kSpHsConfig, 0), o.reg(kSpDsConfig, 0), o.reg(kSpGsConfig, 0);
    o.reg(kSpPsConfig, config(fs.prog));
    o.reg(kSpGfxUsize, fs.prog.nuav);

    // Vertex stage
    o.reg(kSpVsCntl0, footprint(vs.prog) | (vs.prog.merged_regs ? kVsCntl0MergedRegs : 0) |
                          (vs.prog.early_preamble ? kVsCntl0EarlyPreamble : 0));
    o.reg(kSpVsInstrSize, vs.prog.instrlen);
    stage(o, vs.prog, kSpVsProgramCounterOffset, kSpVsBase, kSpVsPvtMemParam, kSpVsPvtMemBase, kSpVsPvtMemSize,
          kSpVsPvtMemStackOffset);
    o.reg(kSpVsVgsCntl, 0);
    o.reg(kPcStereoRenderingCntl, 0);
    o.reg(kVfdCntl1, vs.vertex_id | uint32_t(vs.instance_id) << 8 | kInvalidRegId << 16 | kInvalidRegId << 24);
    o.reg(kVfdCntl1 + 1, kInvalidRegId | kInvalidRegId << 8);
    o.reg(kVfdCntl1 + 2, kInvalidRegId | kInvalidRegId << 8 | kInvalidRegId << 16 | kInvalidRegId << 24);
    o.reg(kVfdCntl1 + 3, kInvalidRegId);
    o.reg(kVfdCntl1 + 4, kInvalidRegId | kInvalidRegId << 8);
    o.reg(kVfdCntl1 + 5, fs.reads_primid ? 1 : 0);

    // Outputs to the VPC
    for (uint32_t i = 0; i < 4; ++i) o.reg(kVpcVaryingLmTransferCntl + i, ~l.varmask[i]);
    for (uint32_t i = 0; i < (l.count + 1) / 2; ++i) {
        uint32_t v = 0;
        for (uint32_t j = 0; j < 2 && 2 * i + j < l.count; ++j)
            v |= (l.var[2 * i + j].reg | uint32_t(l.var[2 * i + j].mask) << 8) << (16 * j);
        o.reg(kSpVsOutput + i, v);
    }
    for (uint32_t i = 0; i < (l.count + 3) / 4; ++i) {
        uint32_t v = 0;
        for (uint32_t j = 0; j < 4 && 4 * i + j < l.count; ++j) v |= uint32_t(l.locs[4 * i + j]) << (8 * j);
        o.reg(kSpVsVpcDest + i, v);
    }
    o.reg(kVpcVsCntl, l.max_loc | pos_loc << 8 | psize_loc << 16);
    const uint32_t clip = clip_cull | clip0_loc << 8 | clip1_loc << 16;
    o.reg(kVpcVsClipCullCntl, clip), o.reg(kVpcVsClipCullCntlV2, clip);
    o.reg(kGrasClVsClipCullDistance, (vs.clip_mask & opt.clip_planes) | uint32_t(vs.cull_mask) << 8);
    o.reg(kPcVsCntl, l.max_loc | used(vs.point_size, kPcVsCntlPsize) | used(vs.layer, kPcVsCntlLayer) |
                         used(vs.viewport, kPcVsCntlView) | uint32_t(clip_cull) << kPcVsCntlClipShift);
    o.reg(kSpVsOutputCntl, l.count);
    const uint32_t siv = layer_loc | view_loc << 8 | kNoLoc << 16;
    o.reg(kVpcVsSivCntl, siv), o.reg(kVpcVsSivCntlV2, siv);
    o.reg(kGrasSuVsSivCntl, used(vs.layer, 1) | used(vs.viewport, 2));
    o.reg(kPcPsCntl, fs.reads_primid ? 1 : 0);
    o.reg(kSpRenderCntl, 0);
    // a730 and a740 need the varying count in pairs of vec4 (freedreno QCTDD08049535)
    uint32_t nonpos = fs.total_in;
    if (chip.family != Family::kGen3 && ((nonpos + 3) / 4) & 1) nonpos += 4;
    o.reg(kVpcPsCntl, nonpos | kNoLoc << 8 | (fs.total_in ? 1u << 16 : 0) | kNoLoc << 24);

    // Fragment stage
    const bool varyings = fs.total_in != 0;
    o.reg(kSpPsCntl0, footprint(fs.prog) | (fs.prog.thread128 ? kPsCntl0Thread128 : 0) |
                          (varyings ? kPsCntl0Varying : 0) | (fs.full_quad ? kPsCntl0LodPixMask : 0) |
                          kPsCntl0InOutRegOverlap | (fs.pixlod ? kPsCntl0PixLod : 0) |
                          (fs.prog.early_preamble ? kPsCntl0EarlyPreamble : 0) |
                          (fs.prog.merged_regs ? kXsCntl0MergedRegs : 0));
    o.reg(kSpPsInstrSize, fs.prog.instrlen);
    stage(o, fs.prog, kSpPsProgramCounterOffset, kSpPsBase, kSpPsPvtMemParam, kSpPsPvtMemBase, kSpPsPvtMemSize,
          kSpPsPvtMemStackOffset);
    o.reg(kSpPsVgsCntl, 0);
    o.reg(kSpPsInitialTexLoadCntl, (fs.ij_persp_pixel == kNoReg ? kTexLoadCntlIjWriteDisable : 0) |
                                       0x1ffu << kTexLoadCntlConstSlotShift | 0x1ffu << kTexLoadCntlCoordSlotShift);
    o.reg(kSpLbParamLimit, kPrimAllocThreshold);
    const uint8_t zw = fs.frag_coord == kNoReg ? kNoReg : static_cast<uint8_t>(fs.frag_coord + 2);
    o.reg(kSpRegProgId0, fs.front_face | uint32_t(fs.sample_id) << 8 | uint32_t(fs.sample_mask_in) << 16 |
                             uint32_t(fs.ij_center_rhw) << 24);
    o.reg(kSpRegProgId0 + 1, fs.ij_persp_pixel | uint32_t(fs.ij_linear_pixel) << 8 |
                                 uint32_t(fs.ij_persp_centroid) << 16 | uint32_t(fs.ij_linear_centroid) << 24);
    o.reg(kSpRegProgId0 + 2, fs.ij_persp_sample | uint32_t(fs.ij_linear_sample) << 8 |
                                 uint32_t(fs.frag_coord) << 16 | uint32_t(zw) << 24);
    o.reg(kSpRegProgId0 + 3, kInvalidRegId | kInvalidRegId << 8);
    const uint32_t sysvals = regs_of(fs.ij_persp_pixel, 2) + regs_of(fs.ij_linear_pixel, 2) +
                             regs_of(fs.ij_persp_centroid, 2) + regs_of(fs.ij_linear_centroid, 2) +
                             regs_of(fs.ij_persp_sample, 2) + regs_of(fs.ij_linear_sample, 2) +
                             regs_of(fs.ij_center_rhw, 1) + regs_of(fs.front_face, 1) + regs_of(fs.sample_id, 1) +
                             regs_of(fs.sample_mask_in, 1) + regs_of(fs.frag_coord, 2) + regs_of(zw, 2);
    o.reg(kSpPsCntl1, sysvals | kPsCntl1DeferWaveAllocDis | kPsCntl1EvictBufMode1);
    o.reg(kSpPsWaveCntl, (fs.prog.thread128 ? 1u : 0) | (varyings ? kPsWaveCntlVaryings : 0));

    // a730 derives face and fragment coordinates from the linear barycentrics (freedreno need_size)
    const bool implicit = chip.family != Family::kGen1;
    const bool rhw = fs.ij_center_rhw != kNoReg;
    const bool size = (!implicit && (fs.front_face != kNoReg || fs.coord_mask)) || (rhw && !fs.sample_shading);
    const bool size_sample = rhw && fs.sample_shading;
    const uint32_t ij = used(fs.ij_persp_pixel, kIjPerspPixel) | used(fs.ij_persp_centroid, kIjPerspCentroid) |
                        used(fs.ij_persp_sample, kIjPerspSample) |
                        (fs.ij_linear_pixel != kNoReg || size ? kIjLinearPixel : 0) |
                        used(fs.ij_linear_centroid, kIjLinearCentroid) |
                        (fs.ij_linear_sample != kNoReg || size_sample ? kIjLinearSample : 0) |
                        uint32_t(fs.coord_mask & 0xf) << kInterpCoordMaskShift;
    o.reg(kGrasClInterpCntl, ij | used(fs.front_face, kGrasInterpFaceness) | (rhw ? kGrasInterpCenterRhw : 0));
    o.reg(kRbInterpCntl, ij | (varyings ? kRbInterpEnable : 0));
    o.reg(kRbPsInputCntl, used(fs.sample_mask_in, kPsInputSampleMask) | used(fs.front_face, kPsInputFaceness) |
                              used(fs.sample_id, kPsInputSampleId) |
                              (fs.sample_shading ? kPsInputFragcoordSample : 0) | (rhw ? kPsInputCenterRhw : 0));
    o.reg(kRbPsSamplefreqCntl, fs.sample_shading ? 1 : 0);
    o.reg(kGrasLrzPsInputCntl, used(fs.sample_id, 1) | (fs.sample_shading ? 2u : 0));
    o.reg(kGrasLrzPsSamplefreqCntl, fs.sample_shading ? 1 : 0);

    // Interpolation modes and point sprite replacement, 2 bits per component location
    uint32_t interp[8] = {}, repl[8] = {};
    auto put = [](uint32_t* t, uint32_t loc, uint32_t v) {
        if (loc < kMaxLocations) t[loc / 16] |= v << (loc % 16 * 2);
    };
    for (uint32_t i = 0; i < fs.ninputs; ++i) {
        const FsInput& in = fs.inputs[i];
        if (in.loc >= fs.total_in) continue;
        uint32_t loc = in.loc;
        if (in.point_coord && opt.point_sprite) {
            if (in.mask & 1) put(repl, loc++, kReplS);
            if (in.mask & 2) put(repl, loc++, opt.sprite_lower_left ? kReplOneMinusT : kReplT);
            if (in.mask & 4) put(interp, loc++, kInterpZero);
            if (in.mask & 8) put(interp, loc++, kInterpOne);
        } else if (in.flat) {
            for (uint32_t c = 0; c < 4; ++c)
                if (in.mask & 1u << c) put(interp, loc++, kInterpFlat);
        }
    }
    for (uint32_t i = 0; i < 8; ++i) o.reg(kVpcVaryingInterpMode + i, interp[i]);
    for (uint32_t i = 0; i < 8; ++i) o.reg(kVpcVaryingReplaceMode + i, repl[i]);

    // Fragment outputs
    const uint8_t smask = opt.samples > 1 ? fs.sample_mask : kNoReg;
    o.reg(kSpPsOutputCntl, (fs.dual_src ? 1u : 0) | uint32_t(fs.depth) << 8 | uint32_t(smask) << 16 |
                               uint32_t(fs.stencil_ref) << 24);
    uint32_t written = 0, nout = 0;
    for (uint32_t i = 0; i < 8; ++i)
        if (fs.color[i] != kNoReg) written |= 0xfu << (4 * i), nout = i + 1;
    for (uint32_t i = 0; i < nout; ++i) o.reg(kSpPsOutput + i, fs.color[i]);
    o.reg(kSpPsOutputConstCntl, 0), o.reg(kSpPsOutputConstMask, 0);
    uint32_t mrts = opt.discard || !opt.targets ? 0 : 32 - __builtin_clz(uint32_t(opt.targets));
    uint32_t mask = 0;
    for (uint32_t i = 0; i < 8; ++i)
        if (opt.targets & 1u << i) mask |= 0xfu << (4 * i);
    if (fs.dual_src) ++mrts, mask |= 0xfu << 4; // the second source is the output of target 1
    if (mrts > 8) return false;
    mask &= written;
    o.reg(kRbPsOutputCntl, (fs.dual_src ? kRbPsOutputDualColor : 0) | used(fs.depth, kRbPsOutputZ) |
                               used(smask, kRbPsOutputSampMask) | used(fs.stencil_ref, kRbPsOutputStencilRef));
    o.reg(kRbPsMrtCntl, mrts), o.reg(kSpPsMrtCntl, mrts);
    o.reg(kSpPsOutputMask, mask), o.reg(kRbPsOutputMask, mask);
    return o.ok;
}

} // namespace fb::adreno::prog
