// Adreno 7xx texture and sampler state of a shader stage
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Registers from a6xx.xml; the preload as freedreno's build_texture_state

#include "drivers/qcom-adreno/tex.h"

namespace fb::adreno::tex {

namespace {

struct StageRegs {
    uint32_t sampler_base, texmemobj_base, tsize;
};
constexpr StageRegs kRegs[] = {
    {0xa8a0, 0xa8a8, 0xa822}, {0xa8a2, 0xa8aa, 0xa83a}, {0xa8a4, 0xa8ac, 0xa862},
    {0xa8a6, 0xa8ae, 0xa893}, {0xa9e0, 0xa9e4, 0xa9a7}, {0xa9e2, 0xa9e6, 0xa9ba},
};
constexpr uint32_t kSamplerAlign = 16, kTextureAlign = 64;

} // namespace

bool emit(pm4::Writer& o, Stage s, uint64_t textures, uint32_t ntex, uint64_t samplers, uint32_t nsamp) {
    if (ntex > kMaxTextures || nsamp > kMaxSamplers || (ntex && !nsamp)) return false;
    if ((ntex && (!textures || textures % kTextureAlign)) || (nsamp && (!samplers || samplers % kSamplerAlign)))
        return false;
    const StageRegs& r = kRegs[uint32_t(s)];
    o.reg64(r.sampler_base, nsamp ? samplers : 0);
    o.reg64(r.texmemobj_base, ntex ? textures : 0);
    o.reg(r.tsize, ntex);
    // Vertex to geometry stages load through the GEOM opcode, fragment and compute through FRAG
    const uint32_t op = s <= Stage::kGs ? pm4::kLoadState6Geom : pm4::kLoadState6Frag;
    constexpr pm4::StateBlock kBlocks[] = {pm4::kSbVsTex, pm4::kSbHsTex, pm4::kSbDsTex,
                                           pm4::kSbGsTex, pm4::kSbFsTex, pm4::kSbCsTex};
    const pm4::StateBlock block = kBlocks[uint32_t(s)];
    if (nsamp) {
        o.pkt(op, 3);
        o.put(pm4::load_state6(0, pm4::kStShader, pm4::kSsIndirect, block, nsamp));
        o.put(static_cast<uint32_t>(samplers)), o.put(static_cast<uint32_t>(samplers >> 32));
    }
    if (ntex) {
        o.pkt(op, 3);
        o.put(pm4::load_state6(0, pm4::kStConstants, pm4::kSsIndirect, block, ntex));
        o.put(static_cast<uint32_t>(textures)), o.put(static_cast<uint32_t>(textures >> 32));
    }
    return o.ok;
}

} // namespace fb::adreno::tex
