// Qualcomm Adreno 7xx RPMh votes for the GMU: ARC corner votes per frequency and BCM bandwidth votes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/hfi.h"
#include "drivers/qcom-adreno/platform.h"

// The GMU votes with RPMh for the GPU; the host builds the vote words from the OPP tables and cmd-db, as Linux does
// in a6xx_gmu.c (a6xx_gmu_rpmh_arc_votes_init, a6xx_gmu_rpmh_bw_votes_init).
namespace fb::adreno::rpmh {

// BCM TCS command (Linux include/soc/qcom/tcs.h BCM_TCS_CMD)
constexpr uint32_t kBcmCommit = 1u << 30;
constexpr uint32_t kBcmValid = 1u << 29;
constexpr uint32_t kBcmVoteMask = 0x3fff;
constexpr uint32_t bcm_cmd(bool commit, bool valid, uint32_t x, uint32_t y) {
    return (commit ? kBcmCommit : 0u) | (valid ? kBcmValid : 0u) | ((x & kBcmVoteMask) << 14) | (y & kBcmVoteMask);
}

// Index of the first corner >= level; clamp to the highest corner or -1
int arc_index(const ArcLevels& arc, uint32_t level, bool clamp);

// One vote per level: primary corner in bits 16..31, secondary index in 8..15, primary index in 0..7.
// Levels of 0 stand for "off". False when a primary level is not in cmd-db.
bool arc_votes(const ArcLevels& pri, const ArcLevels& sec, const uint32_t* levels, uint32_t count, uint32_t* votes);

struct Votes {
    hfi::PerfLevel gx[hfi::kPerfGxLevels];
    hfi::PerfLevel cx[hfi::kPerfCxLevels];
    uint32_t gx_count = 0, cx_count = 0;
    hfi::BwTable bw;
    uint32_t bw_kbps[hfi::kBwDdrLevels]{}; // bandwidth of each bw level, [0] = 0
};

// Perf levels: "off" plus the OPPs (the highest ones when there are more than the GMU takes), bandwidth levels: off
// plus the distinct OPP peak bandwidths. False with missing cmd-db data.
bool build(const ChipInfo& chip, const Platform& p, Votes& v);
// Index of the bandwidth level for a GPU perf level
uint32_t bw_index_for(const Votes& v, const Platform& p, uint32_t perf_index);

} // namespace fb::adreno::rpmh
