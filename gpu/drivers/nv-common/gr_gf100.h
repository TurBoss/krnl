// NVIDIA GF100 family (Fermi, Kepler) PGRAPH helpers: unit addresses, topology, screen tiles, ZCULL, ZBC, falcon upload
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/nv_mmio.h"

namespace fb::nv::gf100 {

inline constexpr uint32_t kGpcMax = 32;
inline constexpr uint32_t kTpcMax = 64;
inline constexpr uint32_t kPpcMax = 2;

constexpr uint32_t gpc_unit(uint32_t g, uint32_t r) { return 0x500000 + g * 0x8000 + r; }
constexpr uint32_t tpc_unit(uint32_t g, uint32_t t, uint32_t r) { return 0x504000 + g * 0x8000 + t * 0x800 + r; }
constexpr uint32_t ppc_unit(uint32_t g, uint32_t p, uint32_t r) { return 0x503000 + g * 0x8000 + p * 0x200 + r; }
constexpr uint32_t rop_unit(uint32_t u, uint32_t r) { return 0x410000 + u * 0x400 + r; }

inline constexpr uint32_t kFecs = 0x409000, kGpccs = 0x41a000;

struct GrTopo {
    uint32_t gpc_nr = 0, rop_nr = 0, tpc_total = 0, tpc_max = 0, sm_nr = 0;
    uint32_t screen_tile_row_offset = 0;
    uint8_t tpc_nr[kGpcMax]{};
    uint8_t tile[kTpcMax]{};
    struct { uint8_t gpc, tpc; } sm[kTpcMax]{};
    // Kepler PPCs (GPC_UNIT 0x0c30 + p * 4 TPC masks); ppc_nr 0 on Fermi
    uint32_t ppc_nr = 0;
    uint8_t ppc_mask[kGpcMax]{}, ppc_tpc_mask[kGpcMax][kPpcMax]{}, ppc_tpc_nr[kGpcMax][kPpcMax]{};
};

// GPC/TPC/ROP counts from 0x409604 and GPC_UNIT 0x2608, PPC masks for ppc_nr > 0; false for a topology out of range.
bool discover(const Mmio& m, GrTopo& t, uint32_t ppc_nr);
// nouveau gf100_gr_oneinit_tiles and gf100_gr_oneinit_sm_id.
void compute_tiles(GrTopo& t);

void udelay(const Mmio& m, uint64_t ns);
// nouveau gf100_gr_wait_idle: GR disabled, or idle without a context switch in flight.
bool wait_idle(const Mmio& m);

// ZCULL banks of the screen tiles; magic_bcast is 0x419bd4 (GF100) or 0x41bfd4 (GF117 and later).
void init_zcull(const Mmio& m, const GrTopo& t, uint32_t magic_bcast);
// Screen tile to GPC map: tp_bcast is the TPC broadcast block 0x419b00 (GF100) or 0x41bf00 (GF117 and later).
void rop_mapping(const Mmio& m, const GrTopo& t, uint32_t tp_bcast);
void num_tpc_per_gpc(const Mmio& m, const GrTopo& t);
void sm_ids(const Mmio& m, const GrTopo& t);
// Default clear values 0 and 1 for colour and depth.
void init_zbc(const Mmio& m);

// Falcon DMEM and IMEM upload through the auto-incrementing ports, IMEM tagged per 256 bytes.
void falcon_load(const Mmio& m, uint32_t base, const uint32_t* data, size_t data_words, const uint32_t* code,
                 size_t code_words);

} // namespace fb::nv::gf100
