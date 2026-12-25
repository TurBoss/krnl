// AMD R600/R700: 3D engine state, its shaders and the rectangles of 2D work
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"

namespace fb::r600 {

using namespace reg;
using isa::Program;

namespace {

constexpr uint32_t kVertexStride = 16; // x, y, s, t

// Two exports of one fetch: position (x, y, 0, 1) and parameter 0 (s, t, 0, 1)
bool build_vs_rect(R600Dev* d) {
    Program p(chip(d));
    isa::Fetch f;
    f.src = 0, f.dst = 1, f.resource = 0, f.format = kFmt32_32_32_32Float, f.mega = 16;
    f.num_format = 2, f.signed_comp = true; // float data as Mesa fetches it (UNVERIFIED that it matters)
    p.fetch(f, true);
    const uint8_t pos[4] = {kSelX, kSelY, kSel0, kSel1}, par[4] = {kSelZ, kSelW, kSel0, kSel1};
    p.exp(isa::Export::kPos, 60, 1, 1, pos);
    p.exp(isa::Export::kParam, 0, 1, 1, par);
    return store_program(d, p, d->vs_rect, d->vs_rect_gprs);
}

// Position (x, y, z, 1) of one fetch, also as parameter 0
bool build_vs_clear(R600Dev* d) {
    Program p(chip(d));
    isa::Fetch f;
    f.src = 0, f.dst = 1, f.resource = 0, f.format = kFmt32_32_32_32Float, f.mega = 16;
    f.num_format = 2, f.signed_comp = true;
    p.fetch(f, true);
    p.exp(isa::Export::kPos, 60, 1);
    p.exp(isa::Export::kParam, 0, 1);
    return store_program(d, p, d->vs_clear, d->vs_clear_gprs);
}

// The raw pixel of constant 0 of kcache bank 0
bool build_ps_fill(R600Dev* d) {
    Program p(chip(d));
    for (uint32_t c = 0; c < 4; ++c) p.mov(0, c, isa::kconst(0, 0, c));
    p.exp(isa::Export::kPixel, 0, 0);
    return store_program(d, p, d->ps_fill, d->ps_fill_gprs);
}

// The texel at the interpolated texel centre in R0.xy, as is (LD)
bool build_ps_copy_int(R600Dev* d) {
    Program p(chip(d));
    p.op1(isa::kFltToInt, 1, 0, isa::gpr(0, 0));
    p.op1(isa::kFltToInt, 1, 1, isa::gpr(0, 1));
    p.mov(1, 2, isa::zero()), p.mov(1, 3, isa::zero());
    isa::Fetch f;
    f.inst = isa::kTexLd, f.src = 1, f.dst = 0;
    for (bool& n : f.normalized) n = false;
    p.fetch(f, false);
    p.exp(isa::Export::kPixel, 0, 0);
    return store_program(d, p, d->ps_copy_int, d->ps_copy_int_gprs);
}

// Bit 7 - (x & 7) of byte x / 8 of row y in the texture: constant 0 of bank 0 when set, else 1
bool build_ps_mono(R600Dev* d) {
    Program p(chip(d));
    p.op1(isa::kFltToInt, 1, 0, isa::gpr(0, 0));
    p.op1(isa::kFltToInt, 2, 1, isa::gpr(0, 1));
    p.op2(isa::kLshrInt, 2, 0, isa::gpr(1, 0), isa::lit(3));
    p.mov(2, 2, isa::zero()), p.mov(2, 3, isa::zero());
    p.op2(isa::kAndInt, 3, 0, isa::gpr(1, 0), isa::lit(7));
    p.op2(isa::kSubInt, 3, 1, isa::lit(7), isa::gpr(3, 0));
    isa::Fetch f;
    f.inst = isa::kTexLd, f.src = 2, f.dst = 4;
    for (bool& n : f.normalized) n = false;
    p.fetch(f, false);
    p.op2(isa::kLshrInt, 4, 1, isa::gpr(4, 0), isa::gpr(3, 1));
    p.op2(isa::kAndInt, 4, 2, isa::gpr(4, 1), isa::lit(1));
    for (uint32_t c = 0; c < 4; ++c) p.op3(isa::kCndEInt, 0, c, isa::gpr(4, 2), isa::kconst(0, 1, c), isa::kconst(0, 0, c));
    p.exp(isa::Export::kPixel, 0, 0);
    return store_program(d, p, d->ps_mono, d->ps_mono_gprs);
}

void draw_list(Commands& c, uint32_t prim, uint32_t count) {
    c.set(kVgtPrimitiveType, prim);
    c.packet(kPm4IndexType, 1);
    c.emit(0);
    c.packet(kPm4NumInstances, 1);
    c.emit(1);
    c.packet(kPm4DrawIndexAuto, 2);
    c.emit(count);
    c.emit(2); // DI_SRC_SEL_AUTO_INDEX
}

void vertex_buffer(Commands& c, uint64_t at, uint32_t bytes, uint32_t stride) {
    const uint32_t res[7] = {static_cast<uint32_t>(at), bytes - 1, static_cast<uint32_t>(at >> 32 & 0xff) | stride << 8,
                             0, 0, 0, 3u << 30};
    c.resource(kResVs, res);
}

// Rectangles as two triangles each of x, y, s, t with s, t = x, y + (sx - x, sy - y)
uint64_t rect_vertices(R600Dev* d, const uint32_t* rects, uint32_t n, uint32_t& bytes) {
    bytes = n * 6 * kVertexStride;
    volatile uint8_t* cpu;
    const uint64_t at = vertices(d, bytes, cpu);
    if (!at) return 0;
    auto* v = reinterpret_cast<volatile uint32_t*>(cpu);
    for (uint32_t i = 0; i < n; ++i, rects += 6) {
        const float x0 = static_cast<float>(rects[0]), y0 = static_cast<float>(rects[1]);
        const float x1 = x0 + static_cast<float>(rects[2]), y1 = y0 + static_cast<float>(rects[3]);
        const float ds = static_cast<float>(rects[4]) - x0, dt = static_cast<float>(rects[5]) - y0;
        const float corner[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y0}, {x1, y1}, {x0, y1}};
        for (const auto& k : corner) {
            v[0] = abi::cpu_to_le32(f2u(k[0]));
            v[1] = abi::cpu_to_le32(f2u(k[1]));
            v[2] = abi::cpu_to_le32(f2u(k[0] + ds));
            v[3] = abi::cpu_to_le32(f2u(k[1] + dt));
            v += 4;
        }
    }
    return at;
}

} // namespace

// Without room the fixed-function programs go once the GPU is done with them; code_epoch tells their users
bool store_program(R600Dev* d, Program& p, uint32_t& off, uint8_t& gprs) {
    if (!p.finish()) return false;
    const uint32_t bytes = (p.size() * 4 + 255) & ~255u;
    if (d->shader_at + bytes > kShaderBytes && d->engine_end) {
        wait_idle(&d->base);
        d->fixed_vs.clear(), d->fixed_ps.clear();
        d->shader_at = d->engine_end, ++d->code_epoch;
    }
    if (d->shader_at + bytes > kShaderBytes) return false;
    off = d->area + kAreaShaders + d->shader_at;
    auto* dst = reinterpret_cast<volatile uint32_t*>(d->vram + off);
    for (uint32_t i = 0; i < p.size(); ++i) dst[i] = abi::cpu_to_le32(p.data()[i]);
    d->shader_at += bytes, d->new_code = true;
    gprs = static_cast<uint8_t>(p.gprs() ? p.gprs() : 1);
    if (gprs > d->engine_gprs) d->engine_gprs = gprs;
    return true;
}

// Space for vertices of the next draw; from the start again once all draws before are done
uint64_t vertices(R600Dev* d, uint32_t bytes, volatile uint8_t*& cpu) {
    bytes = (bytes + 255) & ~255u;
    if (bytes > kVertexBytes) return 0;
    if (d->vertex_at + bytes > kVertexBytes) {
        if (bytes > d->vertex_mark) return 0; // from the start again would overwrite data of the same draw
        wait_idle(&d->base);
        if (!d->ready) return 0;
        d->vertex_at = 0;
        if (d->vertex_mark != ~0u) d->vertex_mark = 0;
    }
    const uint32_t off = d->area + kAreaVertices + d->vertex_at;
    d->vertex_at += bytes;
    cpu = d->vram + off;
    return mc(d, off);
}

uint64_t stage_consts(R600Dev* d, const void* v, uint32_t bytes, uint32_t vec4s) {
    const uint32_t room = (vec4s + 15) / 16 * 256;
    volatile uint8_t* cpu;
    const uint64_t at = vertices(d, room, cpu);
    if (!at) return 0;
    auto* src = static_cast<const uint8_t*>(v);
    for (uint32_t i = 0; i < room; ++i) cpu[i] = i < bytes ? src[i] : 0;
    return at;
}

bool engine_init(R600Dev* d) {
    d->shader_at = 0;
    d->engine_end = 0, d->fixed_vs.clear(), d->fixed_ps.clear();
    if (!build_vs_rect(d) || !build_vs_clear(d) || !build_ps_fill(d) || !build_ps_copy_int(d) || !build_ps_mono(d) ||
        !build_ps_resolve_zs(d) || !build_ps_copy_sample(d))
        return false;
    d->engine_end = d->shader_at, d->new_code = false;
    hdp_flush(d);
    Commands c(*d);
    c.sync(kCoherShAction);
    emit_defaults(c);
    return c.fence() && fence_wait(d, d->seq);
}

// Registers no operation changes (R6xx/R7xx 3D programming guide 5, Linux radeon r600.c:2330 and rv770.c:1547)
void emit_defaults(Commands& c) {
    c.packet(kPm4ContextControl, 2);
    c.emit(0x80000000u), c.emit(0x80000000u);
    const bool r7 = is_r700(c.d.family);
    c.set(kSxMisc, 0u);
    c.set(kPaScModeCntl, 0u);
    c.set(kPaScAaConfig, 0u);
    c.set(kPaScAaMask, 0xffffffffu);
    c.set(kVgtOutDeallocCntl, (c.d.qd_pipes * 4) & 0x7fu); // r600.c gpu_init values
    c.set(kVgtVertexReuseBlockCntl, (c.d.qd_pipes * 4 - 2) & 0xffu);
    c.set(kPaScLineStipple, 0u);
    c.set(kPaScLineCntl, 0u);
    c.set(kPaSuLineCntl, 8u << 0); // width 1: 16.0 fixed point half width
    c.set(kPaScWindowOffset, 0u);
    c.set(kPaScClipRectRule, 0xffffu);
    if (r7) c.set(kPaScEdgeRule, 0xaaaaaaaau);
    c.set(kPaScScreenScissorTl, 0u);
    c.set(kPaScScreenScissorBr, 8192u | 8192u << 16);
    c.set(kPaScGenericScissorTl, 1u << 31);
    c.set(kPaScGenericScissorBr, 8192u | 8192u << 16);
    c.set(kPaScVportScissor0Tl, 1u << 31);
    c.set(kPaScVportScissor0Br, 8192u | 8192u << 16);
    c.set(kPaScVportZmin0, f2u(0.0f));
    c.set(kPaScVportZmax0, f2u(1.0f));
    const uint32_t gb[4] = {f2u(1.0f), f2u(1.0f), f2u(1.0f), f2u(1.0f)};
    c.set(kPaClGbVertClipAdj, gb, 4);
    c.set(kPaClVsOutCntl, 0u);
    c.set(kPaClNaninfCntl, 0u);
    c.set(kPaSuPolyOffsetDbFmtCntl, 0u);
    c.set(kPaSuPolyOffsetClamp, 0u);
    // Vertices in screen coordinates: XY and Z as given, W0 is 1/W (PA_CL_VTE_CNTL), no clipping
    c.set(kPaClVteCntl, 1u << 8 | 1u << 9);
    c.set(kPaClClipCntl, 1u << 16);
    // Pixel centres at 0.5 as GL, ties rounded away from zero as the software pipe (UNVERIFIED for negative
    // coordinates; GL leaves the rule open), 1/256 subpixels (PA_SU_VTX_CNTL)
    c.set(kPaSuVtxCntl, 1u | 1u << 1 | 5u << 3);
    c.set(kVgtMaxVtxIndx, 0xffffffu);
    c.set(kVgtMinVtxIndx, 0u);
    c.set(kVgtIndxOffset, 0u);
    c.set(kVgtMultiPrimIbResetIndx, 0u);
    c.set(kVgtOutputPathCntl, 0u);
    c.set(kVgtGsMode, 0u);
    c.set(kVgtPrimitiveIdEn, 0u);
    c.set(kVgtMultiPrimIbResetEn, 0u);
    c.set(kVgtStrmoutEn, 0u);
    c.set(kVgtReuseOff, 0u);
    c.set(kVgtVtxCntEn, 0u);
    c.set(kVgtStrmoutBufferEn, 0u);
    c.set(kSqPgmResourcesFs, 0u);
    c.set(kSqPgmResourcesGs, 0u);
    c.set(kSqPgmResourcesEs, 0u);
    const uint32_t zero4[4] = {};
    c.set(kSqPgmCfOffsetPs, zero4, 4); // PS, VS, GS, ES
    c.set(kSpiInputZ, 0u);
    c.set(kSpiFogCntl, 0u);
    c.set(kSpiInterpControl0, 0u);
    c.set(kSxAlphaTestControl, 0u);
    c.set(kSxAlphaRef, 0u);
    c.set(kCbClrcmpControl, 0x01000000u); // CLRCMP_SEL_SRC: compare never drops pixels
    c.set(kCbColorControl, 0xccu << 16);
    c.set(kCbTargetMask, 0xfu);
    c.set(kCbShaderMask, 0xfu);
    c.set(kCbShaderControl, 0xffu); // RT0-7_ENABLE (UNVERIFIED: Mesa r600d.h:3050)
    c.set(kDbAlphaToMask, 0u);
    c.set(kDbDepthInfo, 0u);
    c.set(kDbDepthControl, 0u);
    c.set(kDbShaderControl, 0u);
    c.set(kDbRenderControl, kDbZpassIncrementDisable);
    c.set(kDbRenderOverride, 2u | 2u << 2 | 2u << 4); // FORCE_DISABLE of HiZ and HiS until depth buffers have them
    c.set(kDbHtileSurface, 0u);
    c.set(kDbPreloadControl, 0u);
    c.set(kDbPrefetchLimit, 0u);
    c.set(kDbSresultsCompareState1, 0u);
    c.set(kDbStencilClear, 0u);
    c.set(kDbDepthClear, f2u(1.0f));
    c.packet(kPm4SetCtlConst, 3);
    c.emit((kSqVtxBaseVtxLoc - 0x3cff0u) / 4);
    c.emit(0), c.emit(0);
}

// CB_COLOR0 for img (R6xx_3D_Registers CB_COLOR*_INFO, _SIZE)
uint32_t comp_bits(uint32_t format) {
    switch (format) {
    case kFmt16: case kFmt16_16: case kFmt16_16_16_16: case kFmt16Float: case kFmt16_16Float: case kFmt16_16_16_16Float:
        return 16;
    case kFmt8_24: return 24;
    case kFmt32: case kFmt32_32: case kFmt32_32_32_32: case kFmt32Float: case kFmt32_32Float: case kFmt32_32_32_32Float:
    case kFmtX24_8_32Float:
        return 32;
    default: return 8;
    }
}

// CB_COLOR_INFO BLEND_FLOAT32: "must be one for floating point components larger than 16-bits or non-floating
// components larger than 12-bits, otherwise it must be 0" (R6xx_3D_Registers CB_COLOR0_INFO)
bool blend_float32(const Image& img) {
    return img.number != kNumUint && img.number != kNumSint && comp_bits(img.format) > (img.number == kNumFloat ? 16u : 12u);
}

void emit_target(Commands& c, const Image& img, uint32_t slot) {
    const uint64_t at = mc(&c.d, img.off);
    const uint32_t r = slot * 4;
    const uint32_t tiles = img.pitch / 8 * (img.rows / 8);
    const bool integer = img.number == kNumUint || img.number == kNumSint;
    uint32_t info = cb_format(img.format) | cb_array_mode(img.mode) | cb_number_type(img.number) | cb_comp_swap(img.swap);
    info |= integer ? kCbBlendBypass : img.number == kNumFloat ? 0u : kCbBlendClamp;
    if (blend_float32(img)) info |= 1u << 23;
    c.set(kCbColor0Base + r, static_cast<uint32_t>(at >> 8));
    c.set(kCbColor0Size + r, (img.pitch / 8 - 1) | (tiles - 1) << 10);
    c.set(kCbColor0View + r, 0u);
    emit_cb_info(c, img, slot, info);
}

// CB_COLOR*_INFO and the per-tile data: CMASK and FMASK of multisampled colour (TILE_FRAG_ENABLE), else any valid
// address
void emit_cb_info(Commands& c, const Image& img, uint32_t slot, uint32_t info) {
    const uint32_t r = slot * 4, base = static_cast<uint32_t>(mc(&c.d, img.off) >> 8);
    const bool ms = img.cmask_bytes != 0;
    c.set(kCbColor0Info + r, info | (ms ? kCbTileFragEnable : 0u));
    c.set(kCbColor0Tile + r, ms ? static_cast<uint32_t>(mc(&c.d, img.cmask) >> 8) : base);
    c.set(kCbColor0Frag + r, ms ? static_cast<uint32_t>(mc(&c.d, img.fmask) >> 8) : base);
    c.set(kCbColor0Mask + r, ms ? img.mask_word : 0u);
    c.base_update(2u << slot);
}

// SQ_TEX_RESOURCE of img (R6xx_3D_Registers SQ_TEX_RESOURCE_WORD0-6), PS resource slot
void emit_texture(Commands& c, uint32_t slot, const Image& img) {
    const uint64_t at = mc(&c.d, img.off), mip = mc(&c.d, img.last_level ? img.mip_off : img.off);
    const uint32_t comp = img.number == kNumSnorm || img.number == kNumSint ? 1u : 0u;
    const uint32_t num = img.number == kNumUint || img.number == kNumSint ? 1u : 0u;
    const uint32_t degamma = img.number == kNumSrgb ? 1u << 11 : 0u; // SQ_TEX_RESOURCE_WORD4 FORCE_DEGAMMA
    const uint32_t res[7] = {
        img.dim | img.mode << 3 | uint32_t{img.tile_type} << 7 | (img.pitch / 8 - 1) << 8 | (img.width - 1) << 19,
        (img.height - 1) | (img.depth - 1) << 13 | img.format << 26,
        static_cast<uint32_t>(at >> 8),
        static_cast<uint32_t>(mip >> 8),
        comp * 0x55u | num << 8 | degamma | uint32_t{img.sel[0]} << 16 | uint32_t{img.sel[1]} << 19 | uint32_t{img.sel[2]} << 22 |
            uint32_t{img.sel[3]} << 25 | uint32_t{img.base_level} << 28,
        img.last_level | (img.dim == 3 || img.dim >= 4 ? (img.depth - 1) << 17 : 0u),
        2u << 30,
    };
    c.resource(kResPs + slot, res);
}

void emit_scissor(Commands& c, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    c.set(kPaScWindowScissorTl, x0 | y0 << 16 | 1u << 31);
    c.set(kPaScWindowScissorBr, x1 | y1 << 16);
}

// Programs and the parameter routing: interp parameters from the VS, all as semantic i at PS GPR i, those in
// linear without perspective (SPI_PS_INPUT_CNTL SEL_LINEAR)
void emit_shaders(Commands& c, uint32_t vs, uint8_t vs_gprs, uint32_t ps, uint8_t ps_gprs, uint32_t interp,
                  uint32_t linear) {
    c.set(kSqPgmStartVs, static_cast<uint32_t>(mc(&c.d, vs) >> 8));
    // UNCACHED_FIRST_INST: "On R600 only: this bit MUST be set" (R6xx_3D_Registers SQ_PGM_RESOURCES_PS)
    const uint32_t first = c.d.family == Family::kR600 ? 1u << 28 : 0u;
    c.set(kSqPgmResourcesVs, vs_gprs | 1u << 8 | first);
    c.set(kSqPgmStartPs, static_cast<uint32_t>(mc(&c.d, ps) >> 8));
    c.set(kSqPgmResourcesPs, ps_gprs | 1u << 8 | first);
    c.set(kSqPgmExportsPs, 2u); // one colour, no depth
    c.set(kSpiVsOutConfig, (interp ? interp - 1 : 0) << 1);
    uint32_t ids[10] = {};
    for (uint32_t i = 0; i < interp; ++i) ids[i / 4] |= i << (i % 4 * 8);
    c.set(kSpiVsOutId0, ids, 10);
    for (uint32_t i = 0; i < interp; ++i) c.set(kSpiPsInputCntl0 + i * 4, i | (linear >> i & 1u) << 12);
    c.set(kSpiPsInControl0, (interp ? interp : 1u) | 1u << 28 | (linear ? 1u << 29 : 0u));
    c.set(kSpiPsInControl1, 0u);
}

// Rectangles x, y, w, h, sx, sy of dst by the PS ps; tex at sx, sy when given
bool draw_rects(R600Dev* d, const Image& dst, const RectShader& ps, const uint32_t* rects, uint32_t n) {
    if (!d->ready || !n) return d->ready;
    uint32_t bytes;
    const uint64_t vb = rect_vertices(d, rects, n, bytes);
    if (!vb) return false;
    uint32_t words[4 * 4] = {};
    for (uint32_t i = 0; i < ps.nconst * 4 && i < 16; ++i) words[i] = abi::cpu_to_le32(f2u(ps.consts[i]));
    const uint64_t cb = ps.nconst ? stage_consts(d, words, ps.nconst * 16, ps.nconst) : 0;
    if (ps.nconst && !cb) return false;
    hdp_flush(d);
    Commands c(*d);
    c.sync((ps.tex ? kCoherTcAction | kCoherVcAction : kCoherVcAction) | (cb ? kCoherShAction : 0u));
    const bool r6 = !is_r700(c.d.family);
    if (ps.resolve) {
        // target 0 averaged into target 1 (R6xx_3D_Registers CB_COLOR_CONTROL SPECIAL_RESOLVE_BOX); UNVERIFIED masks,
        // blending and CB_SHADER_CONTROL of Mesa r600_state.c:1508, 1541, 2791-2818
        emit_target(c, *ps.resolve, 0);
        emit_target(c, dst, 1);
        c.set(kCbColorControl, 0xccu << 16 | 7u << 4 | (r6 ? 3u << 8 : 0u));
        c.set(kCbBlendControl, 0u);
        c.set(kCbTargetMask, r6 ? 0xffu : 0xfu);
        c.set(kCbShaderMask, r6 ? 0xffu : 0xfu);
        c.set(kCbShaderControl, 1u);
    } else if (ps.expand) {
        emit_target(c, dst);
        c.set(kCbColorControl, 0xccu << 16 | 6u << 4);
        c.set(kCbBlendControl, 0u);
        c.set(kCbTargetMask, 0xfu);
        c.set(kCbShaderMask, 0xfu);
    } else if (ps.zs_out) {
        c.set(kCbColor0Info, 0u);
        c.set(kCbTargetMask, 0u);
        c.set(kCbShaderMask, 0u);
    } else {
        emit_target(c, dst);
        c.set(kCbColorControl, ps.rop3 << 16);
        c.set(kCbBlendControl, 1u | 1u << 16);
        c.set(kCbTargetMask, 0xfu); // undo what pipe draws left: masks, depth/stencil, alpha test, face
    }
    if (ps.zs) {
        const Image& z = *ps.zs;
        c.set(kDbDepthBase, static_cast<uint32_t>(mc(&c.d, z.off) >> 8));
        c.set(kDbDepthSize, (z.pitch / 8 - 1) | (z.pitch * z.rows / 64 - 1) << 10);
        c.set(kDbDepthView, 0u);
        c.set(kDbDepthInfo, db_format(ps.zs_format) | db_array_mode(z.mode));
        c.base_update(1u);
        c.set(kDbRenderControl, kDbDepthCopy | (ps.zs_format == kDepth8_24 || ps.zs_format == kDepthX24_8_32Float ? kDbStencilCopy : 0u) |
                                    kDbCopyCentroid | kDbZpassIncrementDisable);
    } else if (ps.zs_out) {
        zs_written(d, dst.off, dst.bytes());
        c.set(kDbDepthBase, static_cast<uint32_t>(mc(&c.d, dst.off) >> 8));
        c.set(kDbDepthSize, (dst.pitch / 8 - 1) | (dst.pitch * dst.rows / 64 - 1) << 10);
        c.set(kDbDepthView, 0u);
        c.set(kDbDepthInfo, db_format(ps.zs_out_format) | db_array_mode(dst.mode));
        c.base_update(1u);
        c.set(kDbRenderControl, kDbZpassIncrementDisable);
        c.set(kPaScVportZmin0, f2u(0.0f));
        c.set(kPaScVportZmax0, f2u(1.0f));
    } else {
        c.set(kDbDepthInfo, 0u);
    }
    const Family fam = c.d.family;
    if (ps.zs && (fam == Family::kRv610 || fam == Family::kRv620 || fam == Family::kRv630 || fam == Family::kRv635)) {
        // Copies with Z LEQUAL at Z 0 and stencil ALWAYS, zfail INCR (UNVERIFIED: Mesa r600_state.c:2836 quirk)
        c.set(kDbDepthControl, 1u | 1u << 1 | 3u << 4 | 7u << 8 | 3u << 17);
        c.set(kDbStencilRefMask, 0xffu << 16);
    } else if (ps.zs_out) {
        // Z ALWAYS and written; stencil ALWAYS, REPLACE by the exported reference (R6xx registers DB_SHADER_CONTROL)
        c.set(kDbDepthControl, (ps.out_depth ? 2u | 4u | 7u << 4 : 0u) | (ps.out_stencil ? 1u | 7u << 8 | 2u << 14 | 2u << 17 : 0u));
        c.set(kDbStencilRefMask, 0xffu << 8 | 0xffu << 16);
    } else {
        c.set(kDbDepthControl, 0u);
    }
    c.set(kDbShaderControl, ps.zs_out ? 1u | (ps.out_stencil ? 2u : 0u) : 0u); // Z_EXPORT, STENCIL_REF_EXPORT
    c.set(kSxAlphaTestControl, 0u);
    c.set(kPaSuScModeCntl, 0u);
    emit_scissor(c, 0, 0, dst.width, dst.height);
    emit_msaa(c, ps.resolve ? ps.resolve->samples : ps.expand || ps.sample_mask ? dst.samples : 1, ps.sample_mask != 0,
              ps.sample_mask ? ps.sample_mask : ~0u, false);
    emit_shaders(c, d->vs_rect, d->vs_rect_gprs, ps.off, ps.gprs, 1);
    if (ps.zs_out) c.set(kSqPgmExportsPs, 1u); // Z alone
    if (cb) c.const_buffer(true, 0, cb, ps.nconst);
    if (ps.tex) {
        emit_texture(c, 0, *ps.tex);
        const uint32_t samp[3] = {2u | 2u << 3 | 2u << 6, 0u, 0u}; // CLAMP_LAST_TEXEL, point
        c.sampler(kSampPs, samp);
    }
    if (ps.tex2) emit_texture(c, 1, *ps.tex2);
    vertex_buffer(c, vb, bytes, kVertexStride);
    draw_list(c, kPrimTriList, n * 6);
    if (ps.zs_out) {
        c.sync(kCoherDbAction | kCoherDbDestBase, dst.off, dst.bytes());
        c.set(kCbTargetMask, 0xfu);
        c.set(kCbShaderMask, 0xfu);
        c.set(kDbShaderControl, 0u);
        c.set(kDbDepthControl, 0u);
        c.set(kDbDepthInfo, 0u);
    } else {
        c.sync(kCoherCbAction | (kCoherCb0DestBase << (ps.resolve ? 1 : 0)), dst.off, dst.bytes());
    }
    if (ps.zs) c.set(kDbRenderControl, kDbZpassIncrementDisable);
    if (ps.expand) c.set(kCbColorControl, 0xccu << 16);
    if (ps.expand || ps.sample_mask) emit_msaa(c, 1, false, ~0u, false);
    if (ps.resolve) {
        c.set(kCbTargetMask, 0xfu);
        c.set(kCbShaderMask, 0xfu);
        c.set(kCbShaderControl, 0xffu);
        c.set(kCbColor0Info + 4, 0u);
        c.set(kCbColorControl, 0xccu << 16);
        emit_msaa(c, 1, false, ~0u, false);
    }
    return c.post();
}

} // namespace fb::r600
