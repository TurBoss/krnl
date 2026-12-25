// Vivante GC identification: chip registers, feature words and the hardware database
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/vivante-gc/regs.h"

namespace fb::viv {

// Feature word 0 is CHIP_FEATURE, words 1 to 12 are minor features 0 to 11; a feature is word << 5 | bit.
// Bits from the rnndb, Mesa src/etnaviv/hw/common.xml.h:95-484.
enum class Feat : uint16_t {
    kFastClear = 0 << 5 | 0, kPipe3d = 0 << 5 | 2, kDxt = 0 << 5 | 3, kMsaa = 0 << 5 | 7, kPipe2d = 0 << 5 | 9, kEtc1 = 0 << 5 | 10,
    kPipeVg = 0 << 5 | 26, kFe20 = 0 << 5 | 28, kIndices32 = 0 << 5 | 31,
    kTexture8k = 1 << 5 | 3, kRenderTarget8k = 1 << 5 | 9, k2BitPerTile = 1 << 5 | 10, kSuperTiled = 1 << 5 | 12,
    kSignFloorCeil = 1 << 5 | 16, kSqrtTrig = 1 << 5 | 20, kMoreMinorFeatures = 1 << 5 | 21, kMc20 = 1 << 5 | 22,
    kHz = 1 << 5 | 27,
    kAutoDisable = 2 << 5 | 7, kDisablePeGating = 2 << 5 | 9, kHalfFloat = 2 << 5 | 11, kTextureHalign = 2 << 5 | 20, kWideLine = 2 << 5 | 29,
    kNonPowerOfTwo = 2 << 5 | 21, kSeamlessCubeMap = 3 << 5 | 2,
    kLinearTexture = 2 << 5 | 22, kHalti0 = 2 << 5 | 23, kMmuVersion = 2 << 5 | 28,
    kLineLoop = 3 << 5 | 0, kSupertiledTexture = 3 << 5 | 3, kLinearPe = 3 << 5 | 4, kHalti1 = 3 << 5 | 11, kDynamicFrequencyScaling = 3 << 5 | 14,
    kInstructionCache = 4 << 5 | 3, kUnifiedSamplers = 4 << 5 | 11, kFastTranscendentals = 4 << 5 | 14,
    kBugFixes12 = 4 << 5 | 15, kPeDitherFix = 4 << 5 | 27,
    kSingleBuffer = 5 << 5 | 6, kHalti2 = 5 << 5 | 16, kSmallMsaa = 5 << 5 | 18,
    kHalti3 = 6 << 5 | 9, kHalti4 = 6 << 5 | 14, kRsDepthStencilNative = 6 << 5 | 27, kHalti5 = 6 << 5 | 29,
    kBltEngine = 6 << 5 | 31,
    kCache128b256bPerLine = 7 << 5 | 14, kNewGpipe = 7 << 5 | 19, kNoDxt = 7 << 5 | 24,
    kRsNewBaseAddr = 8 << 5 | 2, kSupportMovai = 8 << 5 | 12, kBitSecurity = 8 << 5 | 21, kNoOneConstLimit = 9 << 5 | 18,
    kDec400 = 11 << 5 | 9, kSecurityAhb = 11 << 5 | 14, kWidelineTriangleEmu = 11 << 5 | 31,
};
constexpr uint32_t kFeatWords = 13;

// What one chip is, as Linux etnaviv_gpu.h:19-78 describes it
struct Ident {
    uint32_t model = 0, revision = 0, product_id = 0, customer_id = 0, eco_id = 0;
    uint32_t stream_count = 0, register_max = 0, thread_count = 0, shader_core_count = 0, nn_core_count = 0;
    uint32_t vertex_cache_size = 0, vertex_output_buffer_size = 0, pixel_pipes = 0, instruction_count = 0;
    uint32_t num_constants = 0, buffer_size = 0, varyings_count = 0;
    uint32_t feat[kFeatWords] = {};
    bool from_hwdb = false;

    bool has(Feat f) const { return feat[static_cast<uint32_t>(f) >> 5] >> (static_cast<uint32_t>(f) & 31u) & 1u; }
    bool is(uint32_t m, uint32_t r) const { return model == m && revision == r; }
    // HALTI level, -1 before HALTI0 (Mesa etnaviv_screen.c: the highest HALTI bit set)
    int halti() const {
        constexpr Feat kLevels[] = {Feat::kHalti5, Feat::kHalti4, Feat::kHalti3, Feat::kHalti2, Feat::kHalti1, Feat::kHalti0};
        for (uint32_t i = 0; i < 6; ++i)
            if (has(kLevels[i])) return 5 - static_cast<int>(i);
        return -1;
    }
    uint32_t mmu_version() const { return has(Feat::kMmuVersion) ? 2 : 1; }
    uint32_t ts_bits_per_tile() const { // Mesa etnaviv_screen.c:858-860
        return !has(Feat::k2BitPerTile) || has(Feat::kCache128b256bPerLine) ? 4 : 2;
    }
    uint32_t ts_clear_value() const { // Mesa etnaviv_screen.c:862-864
        return has(Feat::kDec400) ? 0xffffffffu : ts_bits_per_tile() == 4 ? 0x11111111u : 0x55555555u;
    }
    uint32_t idle_mask() const { // Linux etnaviv_gpu.c, etnaviv_hw_identify
        if (model == 0x600 || model == 0x300)
            return hi::kIdleTx | hi::kIdleRa | hi::kIdleSe | hi::kIdlePa | hi::kIdleSh | hi::kIdlePe | hi::kIdleDe | hi::kIdleFe;
        return ~hi::kIdleAxiLp;
    }
    // Power registers of GC300 before 2.0 are 0x100 higher (Linux etnaviv_gpu.h:187-195)
    uint32_t power_reg(uint32_t r) const { return model == 0x300 && revision < 0x2000 ? r + 0x100 : r; }
};

constexpr uint32_t kAny = 0xffffffffu;

struct HwdbEntry {
    uint32_t model, revision, product_id, customer_id, eco_id;
    uint32_t stream_count, register_max, thread_count, shader_core_count, nn_core_count;
    uint32_t vertex_cache_size, vertex_output_buffer_size, pixel_pipes, instruction_count, num_constants, buffer_size;
    uint32_t varyings_count;
    uint32_t feat[kFeatWords];
};

// Chips whose registers do not tell the truth, Linux drivers/gpu/drm/etnaviv/etnaviv_hwdb.c (line of .model)
inline constexpr HwdbEntry kHwdb[] = {
    {0x400, 0x4652, 0x70001, 0x100, 0, 4, 64, 128, 1, 0, 8, 1024, 1, 256, 320, 0, 8, {0xa0e9e004, 0xe1299fff, 0xbe13b219, 0xce110010, 0x8000001, 0x20102, 0x120000, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0}}, // etnaviv_hwdb.c:10
    {0x520, 0x5341, 0x5202, 0x204, 0, 1, 64, 256, 1, 0, 8, 512, 1, 256, 168, 0, 8, {0xe02c7eca, 0xe9399eff, 0xfe1fb2db, 0xcedf0080, 0x10800005, 0x20000000, 0x00020880, 0x00000000, 0x00001000, 0x00000000, 0x00000000, 0x00000000, 0x00000000}}, // etnaviv_hwdb.c:42
    {0x7000, 0x6202, 0x70003, 0, 0, 8, 64, 512, 2, 0, 16, 1024, 1, 512, 320, 0, 16, {0xe0287cad, 0xc1489eff, 0xfefbfad9, 0xeb9d4fbf, 0xedfffced, 0xdb0dafc7, 0x3b5ac333, 0xfccee201, 0x03fffa6f, 0x00e10ef0, 0x0088003c, 0x00004040, 0x00000024}}, // etnaviv_hwdb.c:73
    {0x7000, 0x6203, 0x70003, 0x4, 0, 16, 64, 512, 2, 0, 16, 1024, 1, 512, 320, 0, 16, {0xe0287c8d, 0xc1589eff, 0xfefbfad9, 0xeb9d4fbf, 0xedfffced, 0xdb0dafc7, 0x3b5ac333, 0xfcce6000, 0xfffbfa6f, 0x00e10ef3, 0x00c8003c, 0x00004040, 0x00000024}}, // etnaviv_hwdb.c:105
    {0x7000, 0x6204, kAny, kAny, 0, 16, 64, 512, 2, 0, 16, 1024, 1, 512, 320, 0, 16, {0xe0287c8d, 0xc1589eff, 0xfefbfad9, 0xeb9d4fbf, 0xedfffced, 0xdb0dafc7, 0x3b5ac333, 0xfcce6000, 0xfffbfa6f, 0x00e10ef3, 0x04c8003c, 0x00004060, 0x00000024}}, // etnaviv_hwdb.c:137
    {0x7000, 0x6214, kAny, kAny, kAny, 16, 64, 1024, 4, 0, 16, 1024, 2, 512, 320, 0, 16, {0xe0287cad, 0xc1799eff, 0xfefbfad9, 0xeb9d4fbf, 0xedfffced, 0xdb0dafc7, 0xbb5ac333, 0xfc8ee200, 0x03fbfa6f, 0x00ef0ef0, 0x0edbf03c, 0x90044250, 0x00000024}}, // etnaviv_hwdb.c:168
    {0x8000, 0x6205, 0x80003, 0x15, 0, 16, 64, 512, 2, 2, 16, 1024, 1, 512, 320, 0, 16, {0xe0287c8d, 0xc1799eff, 0xfefbfad9, 0xeb9d4fbf, 0xedfffced, 0xdb0dafc7, 0x7b5ac333, 0xfcce6000, 0x03fbfa6f, 0x00ef0ef0, 0x0eca703c, 0x898048f0, 0x00000034}}, // etnaviv_hwdb.c:200
    {0x8000, 0x7120, 0x45080009, 0x88, 0, 8, 64, 256, 1, 8, 16, 1024, 1, 512, 320, 0, 16, {0xe0287cac, 0xc1799eff, 0xfefbfadb, 0xeb9d6fbf, 0xedfffced, 0xd30dafc7, 0x7b5ac333, 0xfc8ee200, 0x03fffa6f, 0x00fe0ef0, 0x0088003c, 0x108048c0, 0x00000010}}, // etnaviv_hwdb.c:232
    {0x8000, 0x8002, 0x5080009, 0x9f, 0x6000000, 8, 64, 256, 1, 6, 16, 1024, 1, 512, 320, 0, 16, {0xe0287cac, 0xc1799eff, 0xfefbfadb, 0xeb9d6fbf, 0xedfffced, 0xd30dafc7, 0x7b5ac333, 0xfc8ee200, 0x03fffa6f, 0x00fe0ef0, 0x0088003c, 0x108048c0, 0x00000010}}, // etnaviv_hwdb.c:264
};

// Registers of the host interface, read as the chip powers up
struct IdentRegs {
    uint32_t identity = 0, model = 0, rev = 0, date = 0, time = 0, customer_id = 0, product_id = 0, eco_id = 0;
    uint32_t feature = 0, minor[6] = {}, specs[4] = {};
};

// Reads what decode_ident needs; rd(reg) is a register read. GC600 rev 0x19 faults on PRODUCT_ID and ECO_ID.
template <class Rd> IdentRegs read_ident_regs(Rd rd) {
    IdentRegs r;
    r.identity = rd(hi::kChipIdentity);
    const bool gc500 = (r.identity >> 24) == 0x01;
    if (!gc500) {
        r.model = rd(hi::kChipModel), r.rev = rd(hi::kChipRev), r.date = rd(hi::kChipDate), r.time = rd(hi::kChipTime);
        r.customer_id = rd(hi::kChipCustomerId);
        if (!(r.model == 0x600 && r.rev == 0x19)) r.product_id = rd(hi::kChipProductId), r.eco_id = rd(hi::kChipEcoId);
    }
    r.feature = rd(hi::kChipFeature);
    // GC500 before 2 and GC300 before 2.0 lack the minor feature registers
    const uint32_t rev = gc500 ? r.identity >> 12 & 0xfu : r.rev;
    if ((gc500 && rev < 2) || (r.model == 0x300 && rev < 0x2000)) return r;
    r.minor[0] = rd(hi::kChipMinorFeature0);
    if (r.minor[0] & 1u << 21) { // MORE_MINOR_FEATURES
        r.minor[1] = rd(hi::kChipMinorFeature1), r.minor[2] = rd(hi::kChipMinorFeature2);
        r.minor[3] = rd(hi::kChipMinorFeature3), r.minor[4] = rd(hi::kChipMinorFeature4);
        r.minor[5] = rd(hi::kChipMinorFeature5);
        r.specs[0] = rd(hi::kChipSpecs), r.specs[1] = rd(hi::kChipSpecs2), r.specs[2] = rd(hi::kChipSpecs3);
        r.specs[3] = rd(hi::kChipSpecs4);
    }
    return r;
}

bool decode_ident(const IdentRegs& r, Ident& id);
const HwdbEntry* hwdb_find(const Ident& id);

} // namespace fb::viv
