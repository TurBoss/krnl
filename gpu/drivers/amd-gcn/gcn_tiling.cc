// amd-gcn tiling: the chip's tile mode tables and surface layouts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-gcn/gcn_internal.h"

namespace fb::gcn {

namespace {

// GB_TILE_MODE0..31 and GB_MACROTILE_MODE0..15 as amdgpu's gfx_v7 / gfx_v8 tiling_mode_table_init programs them;
// kRowSplit marks the entries whose TILE_SPLIT is the DRAM row size
constexpr uint32_t kRowSplit = 0x80000000u;
struct ChipTiles {
    uint32_t tile[kGcnTileModes];
    uint8_t macro[kGcnMacroTileModes];
};
constexpr ChipTiles kTables[] = {
    {// Bonaire
     {0x00800150u, 0x00800950u, 0x00801150u, 0x00801950u, 0x80800150u, 0x00800148u, 0x80800154u, 0x80000000u,
      0x00000144u, 0x00000148u, 0x02000150u, 0x06000154u, 0x80000000u, 0x00400148u, 0x02400150u, 0x02400170u,
      0x06400154u, 0x80000000u, 0x0040014Cu, 0x0040014Cu, 0x0040015Cu, 0x00400174u, 0x00400164u, 0x80000000u,
      0x0040015Cu, 0x00400160u, 0x00400178u, 0x00C00148u, 0x02C00150u, 0x06C00154u, 0x80000000u, 0x00000000u},
     {0xE8u, 0xE4u, 0xD0u, 0xD0u, 0xD0u, 0x90u, 0x40u, 0x00u, 0xEDu, 0xE9u, 0xE8u, 0xE4u, 0xD0u, 0x90u, 0x40u, 0x00u}},
    {// Hawaii
     {0x00800450u, 0x00800C50u, 0x00801450u, 0x00801C50u, 0x80800450u, 0x80800448u, 0x80800454u, 0x80800154u,
      0x00000444u, 0x00000448u, 0x02000450u, 0x06000454u, 0x06000158u, 0x00400448u, 0x02400450u, 0x02400470u,
      0x06400454u, 0x06400154u, 0x0040044Cu, 0x0100044Cu, 0x0100045Cu, 0x01000474u, 0x01000464u, 0x01000164u,
      0x0040045Cu, 0x01000460u, 0x01000478u, 0x00C00448u, 0x02C00450u, 0x06C00454u, 0x06C00154u, 0x00000000u},
     {0xD8u, 0xD4u, 0xC0u, 0xC0u, 0x80u, 0x40u, 0x40u, 0x00u, 0xD8u, 0xD4u, 0xC0u, 0x80u, 0xD0u, 0x90u, 0x40u, 0x00u}},
    {// Kaveri, Kabini, Mullins
     {0x00800010u, 0x00800810u, 0x00801010u, 0x00801810u, 0x80800010u, 0x00800008u, 0x80800014u, 0x80000000u,
      0x00000004u, 0x00000008u, 0x02000010u, 0x06000014u, 0x80000000u, 0x00400008u, 0x02400010u, 0x02400030u,
      0x06400014u, 0x80000000u, 0x0040000Cu, 0x0100000Cu, 0x0100001Cu, 0x01000034u, 0x01000024u, 0x80000000u,
      0x0040001Cu, 0x01000020u, 0x01000038u, 0x00C00008u, 0x02C00010u, 0x06C00014u, 0x80000000u, 0x00000000u},
     {0xA8u, 0xA4u, 0x94u, 0x90u, 0x90u, 0x90u, 0x90u, 0x00u, 0xEEu, 0xEAu, 0xE9u, 0xE5u, 0xE4u, 0xE0u, 0x90u, 0x00u}},
    {// Topaz
     {0x00800010u, 0x00800810u, 0x00801010u, 0x00801810u, 0x00802810u, 0x00802808u, 0x00802814u, 0x00000000u,
      0x00000004u, 0x02000008u, 0x02000010u, 0x06000014u, 0x00000000u, 0x02400008u, 0x02400010u, 0x02400030u,
      0x06400014u, 0x00000000u, 0x0040000Cu, 0x0100000Cu, 0x0100001Cu, 0x01000034u, 0x01000024u, 0x00000000u,
      0x0040001Cu, 0x01000020u, 0x01000038u, 0x02C00008u, 0x02C00010u, 0x06C00014u, 0x00000000u, 0x00000000u},
     {0x9Au, 0x9Au, 0x99u, 0xA8u, 0x94u, 0x90u, 0x90u, 0x00u, 0xEEu, 0xEAu, 0xE9u, 0xE5u, 0xE4u, 0xE0u, 0x90u, 0x00u}},
    {// Fiji
     {0x00800450u, 0x00800C50u, 0x00801450u, 0x00801C50u, 0x00802C50u, 0x00802C48u, 0x00802C54u, 0x00802954u,
      0x00000444u, 0x02000448u, 0x02000450u, 0x06000454u, 0x06000154u, 0x02400448u, 0x02400450u, 0x02400470u,
      0x06400454u, 0x06400154u, 0x0040044Cu, 0x0100044Cu, 0x0100045Cu, 0x01000474u, 0x01000464u, 0x01000164u,
      0x0040045Cu, 0x01000460u, 0x01000478u, 0x02C00448u, 0x02C00450u, 0x06C00454u, 0x06C00154u, 0x00000000u},
     {0x98u, 0x98u, 0x98u, 0x98u, 0x84u, 0x80u, 0x80u, 0x00u, 0x9Cu, 0x98u, 0x84u, 0x80u, 0x94u, 0x90u, 0x40u, 0x00u}},
    {// Tonga
     {0x00800310u, 0x00800B10u, 0x00801310u, 0x00801B10u, 0x00802B10u, 0x00802B08u, 0x00802B14u, 0x00802954u,
      0x00000304u, 0x02000308u, 0x02000310u, 0x06000314u, 0x06000154u, 0x02400308u, 0x02400310u, 0x02400330u,
      0x06400314u, 0x06400154u, 0x0040030Cu, 0x0100030Cu, 0x0100031Cu, 0x01000334u, 0x01000324u, 0x01000164u,
      0x0040031Cu, 0x01000320u, 0x01000338u, 0x02C00308u, 0x02C00310u, 0x06C00314u, 0x06C00154u, 0x00000000u},
     {0xE8u, 0xE8u, 0xE8u, 0xE8u, 0xD4u, 0xC0u, 0xC0u, 0x00u, 0xECu, 0xE8u, 0xD4u, 0xD0u, 0x80u, 0x40u, 0x40u, 0x00u}},
    {// Polaris 11 / 12
     {0x00800150u, 0x00800950u, 0x00801150u, 0x00801950u, 0x00802950u, 0x00802948u, 0x00802954u, 0x00802954u,
      0x00000144u, 0x02000148u, 0x02000150u, 0x06000154u, 0x06000154u, 0x02400148u, 0x02400150u, 0x02400170u,
      0x06400154u, 0x06400154u, 0x0040014Cu, 0x0100014Cu, 0x0100015Cu, 0x01000174u, 0x01000164u, 0x01000164u,
      0x0040015Cu, 0x01000160u, 0x01000178u, 0x02C00148u, 0x02C00150u, 0x06C00154u, 0x06C00154u, 0x00000000u},
     {0xE8u, 0xE8u, 0xE8u, 0xE4u, 0xD0u, 0xD0u, 0xD0u, 0x00u, 0xEDu, 0xE9u, 0xE8u, 0xE4u, 0xD0u, 0x90u, 0x40u, 0x00u}},
    {// Carrizo
     {0x00800010u, 0x00800810u, 0x00801010u, 0x00801810u, 0x00802810u, 0x00802808u, 0x00802814u, 0x00000000u,
      0x00000004u, 0x02000008u, 0x02000010u, 0x06000014u, 0x00000000u, 0x02400008u, 0x02400010u, 0x02400030u,
      0x06400014u, 0x00000000u, 0x0040000Cu, 0x0100000Cu, 0x0100001Cu, 0x01000034u, 0x01000024u, 0x00000000u,
      0x0040001Cu, 0x01000020u, 0x01000038u, 0x02C00008u, 0x02C00010u, 0x06C00014u, 0x00000000u, 0x00000000u},
     {0xA8u, 0xA4u, 0x90u, 0x90u, 0x90u, 0x90u, 0x90u, 0x00u, 0xEEu, 0xEAu, 0xE9u, 0xE5u, 0xE4u, 0xE0u, 0x90u, 0x00u}},
};
enum : uint8_t { kBonaire, kHawaii, kKaveri, kTopaz, kFiji, kTonga, kPolaris11, kCarrizo };

const ChipTiles& chip_tiles(const GcnDev* d) {
    const uint16_t did = d->device_id;
    if (d->gen == GcnGen::kVi) {
        if (did == 0x7300u) return kTables[kFiji];
        if ((did >= 0x6920u && did <= 0x693Fu) || (did >= 0x67C0u && did <= 0x67DFu)) return kTables[kTonga]; // + Polaris 10
        if ((did >= 0x67E0u && did <= 0x67FFu) || (did >= 0x6980u && did <= 0x699Fu)) return kTables[kPolaris11]; // + 12
        if (did >= 0x6900u && did <= 0x691Fu) return kTables[kTopaz];
        return kTables[kCarrizo]; // Carrizo, Stoney
    }
    if (did >= 0x67A0u && did <= 0x67BFu) return kTables[kHawaii];
    if (did >= 0x6640u && did <= 0x665Fu) return kTables[kBonaire];
    return kTables[kKaveri]; // Kaveri, Kabini, Mullins
}

} // namespace

uint32_t gcn_pipe_config(const GcnDev* d) { return chip_tiles(d).tile[kGcnTileLinearAligned] >> 6 & 0x1Fu; }

uint32_t gcn_tile_mode(const GcnDev* d, uint32_t index) {
    const uint32_t v = chip_tiles(d).tile[index];
    if (index == kGcnTileLinearGeneral) return v & 0x1Fu << 6; // the driver's LINEAR_GENERAL, for tight textures
    if (!(v & kRowSplit)) return v;
    const uint32_t row = d->gb_addr_config >> 28 & 3u; // ROW_SIZE 1, 2, 4 KiB: TILE_SPLIT 1KB (4), 2KB, 4KB
    return (v & ~kRowSplit) | (row + 4u) << 11;
}

uint32_t gcn_macrotile_mode(const GcnDev* d, uint32_t index) { return chip_tiles(d).macro[index]; }

bool gcn_tile_programmed(const GcnDev* d, uint32_t index) {
    return d->gen != GcnGen::kVi || index == kGcnTileLinearGeneral || chip_tiles(d).tile[index] != 0u;
}

uint32_t gcn_db_depth_info(const GcnDev* d) {
    if (d->gen == GcnGen::kSi) return 0u;
    const uint32_t t = gcn_tile_mode(d, kGcnDbTileModeIndex);
    return (t >> 2 & 0xFu) << 4 | (t >> 6 & 0x1Fu) << 8; // ARRAY_MODE, PIPE_CONFIG (1D: no bank fields)
}

namespace {

uint32_t log2u(uint32_t v) {
    uint32_t n = 0u;
    while (v > 1u) v >>= 1, ++n;
    return n;
}

// GB_MACROTILE_MODE of the tile mode index for bpe bytes and samples (addrlib HwlComputeMacroModeIndex): the tile
// split of depth entries is in bytes, colour entries split by SAMPLE_SPLIT samples; both at most a DRAM row
uint32_t macro_index(const GcnDev* d, uint32_t tile_index, uint32_t bpe, uint32_t samples, uint32_t& split) {
    const uint32_t t = gcn_tile_mode(d, tile_index), row = 1024u << (d->gb_addr_config >> 28 & 3u);
    const uint32_t tile1x = 64u * bpe;
    if ((t >> 22 & 7u) == 2u) split = 64u << (t >> 11 & 7u);
    else split = tile1x << (t >> 25 & 3u) > 256u ? tile1x << (t >> 25 & 3u) : 256u;
    if (split > row) split = row;
    uint32_t bytes = samples * tile1x < split ? samples * tile1x : split;
    return log2u(bytes < 64u ? 1u : bytes / 64u);
}

} // namespace

bool gcn_macro_layout(const GcnDev* d, GcnSurfKind kind, uint32_t bpe, uint32_t samples, uint32_t width,
                      uint32_t height, GcnMacroLayout& o, const GcnMacroLayout* depth) {
    o = {};
    if (d->gen == GcnGen::kSi || !bpe || bpe > 16u || (bpe & (bpe - 1u)) || !samples || samples > 8u ||
        (samples & (samples - 1u)) || !width || !height || width > 16384u || height > 16384u ||
        (kind == GcnSurfKind::kStencil && (!depth || bpe != 1u)))
        return false;
    // addrlib's choice for radeonsi's 2D surfaces: non-displayable colour, depth by sample count
    uint32_t split = 0u;
    if (kind == GcnSurfKind::kColor) {
        o.tile_index = 14u;
        o.macro_index = macro_index(d, o.tile_index, bpe, samples, split);
    } else if (kind == GcnSurfKind::kDepth) {
        o.tile_index = samples >= 8u ? 2u : samples >= 2u ? 1u : 0u;
        o.macro_index = macro_index(d, o.tile_index, bpe, samples, split);
    } else {
        // the first 2D depth entry whose macro tile mode has the depth's bank parameters (DepthStencilTileCfgMatch)
        const uint32_t want = gcn_macrotile_mode(d, depth->macro_index);
        for (o.tile_index = 0u; o.tile_index <= 4u; ++o.tile_index) {
            o.macro_index = macro_index(d, o.tile_index, 1u, samples, split);
            if (gcn_macrotile_mode(d, o.macro_index) == want) break;
        }
        if (o.tile_index > 4u) return false;
    }
    const uint32_t m = gcn_macrotile_mode(d, o.macro_index);
    const uint32_t pc = gcn_pipe_config(d), pipes = pc >= 16u ? 16u : pc >= 8u ? 8u : pc >= 4u ? 4u : 2u; // P2..P16
    const uint32_t interleave = 256u << (d->gb_addr_config >> 4 & 7u);
    o.tile_split = split;
    o.bank_w = 1u << (m & 3u), o.bank_h = 1u << (m >> 2 & 3u), o.aspect = 1u << (m >> 4 & 3u);
    o.banks = 2u << (m >> 6 & 3u);
    // EgBasedLib ComputeSurfaceAlignmentsMacroTiled: the bank height covers a pipe interleave (SI..VI do not shrink
    // banks to a DRAM row, SiLib::HwlReduceBankWidthHeight)
    const uint32_t tile = split < 64u * bpe * samples ? split : 64u * bpe * samples;
    auto align_of = [&](uint32_t div) { return interleave / div > 1u ? interleave / div : 1u; };
    uint32_t bh_align = align_of(tile * o.bank_w);
    if (o.bank_h < bh_align) o.bank_h = bh_align;
    if (samples == 1u) {
        const uint32_t a = align_of(tile * pipes * o.bank_w);
        if (o.aspect < a) o.aspect = a;
    }
    o.pitch_align = 8u * o.bank_w * pipes * o.aspect;
    o.height_align = 8u * o.bank_h * o.banks / o.aspect;
    o.base_align = pipes * o.bank_w * o.banks * o.bank_h * tile;
    o.pitch = (width + o.pitch_align - 1u) & ~(o.pitch_align - 1u);
    o.height = (height + o.height_align - 1u) & ~(o.height_align - 1u);
    o.slice_bytes = uint64_t{o.pitch} * o.height * bpe * samples;
    return true;
}

bool gcn_ms_layout(const GcnDev* d, gpu::pipe::PipeFmt fmt, uint32_t samples, uint32_t width, uint32_t height,
                   uint32_t layers, GcnMsLayout& o) {
    using gpu::pipe::PipeFmt;
    o = {};
    const gpu::pipe::FmtInfo& fi = gpu::pipe::fmt_info(fmt);
    if (samples < 2u || !layers || layers > 2048u || fi.compressed) return false;
    uint32_t bpe = fi.bytes;
    if (fi.kind == gpu::pipe::kDepth) {
        o.depth = true;
        switch (fmt) {
        case PipeFmt::kZ16Unorm:          bpe = 2u, o.db_fmt = kGcnDepthFmt16; break;
        case PipeFmt::kZ32Float:          bpe = 4u, o.db_fmt = kGcnDepthFmt32F; break;
        case PipeFmt::kZ24UnormS8Uint:    bpe = 4u, o.db_fmt = kGcnDepthFmt24, o.stencil = true; break;
        case PipeFmt::kZ32FloatS8X24Uint: bpe = 4u, o.db_fmt = kGcnDepthFmt32F, o.stencil = true; break;
        default: return false;
        }
    }
    if (!gcn_macro_layout(d, o.depth ? GcnSurfKind::kDepth : GcnSurfKind::kColor, bpe, samples, width, height, o.c))
        return false;
    o.align = o.c.base_align;
    uint64_t size = o.c.slice_bytes * layers;
    if (o.stencil) {
        if (!gcn_macro_layout(d, GcnSurfKind::kStencil, 1u, samples, width, height, o.s, &o.c)) return false;
        o.s.pitch = o.c.pitch, o.s.height = o.c.height, o.s.slice_bytes = uint64_t{o.c.pitch} * o.c.height * samples;
        if (o.s.base_align > o.align) o.align = o.s.base_align;
        o.s_off = (size + o.s.base_align - 1u) & ~uint64_t{o.s.base_align - 1u};
        size = o.s_off + o.s.slice_bytes * layers;
    }
    o.bytes = size + o.align - 256u; // BOs start 256-byte aligned
    return true;
}

uint32_t gcn_db_depth_info_2d(const GcnDev* d, const GcnMacroLayout& z) {
    const uint32_t t = gcn_tile_mode(d, z.tile_index), m = gcn_macrotile_mode(d, z.macro_index);
    return (t >> 2 & 0xFu) << 4 | (t >> 6 & 0x1Fu) << 8 | (m & 0xFFu) << 13; // BANK_WIDTH .. NUM_BANKS
}

} // namespace fb::gcn
