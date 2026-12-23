// Qualcomm Adreno 7xx RPMh votes for the GMU: ARC corner votes per frequency and BCM bandwidth votes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/rpmh.h"

namespace fb::adreno::rpmh {
namespace {

// cmd-db pads ARC tables with zero corners at the end
uint32_t arc_count(const ArcLevels& a) {
    uint32_t n = a.level ? a.count : 0;
    while (n && !a.level[n - 1]) --n;
    return n;
}

// The GMU takes this many OPPs below "off"; keep the fastest
uint32_t first_opp(uint32_t opps, uint32_t cap) { return opps + 1 > cap ? opps + 1 - cap : 0; }

} // namespace

int arc_index(const ArcLevels& arc, uint32_t level, bool clamp) {
    const uint32_t n = arc_count(arc);
    for (uint32_t j = 0; j < n; ++j)
        if (arc.level[j] >= level) return static_cast<int>(j);
    return clamp && n ? static_cast<int>(n - 1) : -1;
}

bool arc_votes(const ArcLevels& pri, const ArcLevels& sec, const uint32_t* levels, uint32_t count, uint32_t* votes) {
    if (!arc_count(pri) || !arc_count(sec)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const int p = arc_index(pri, levels[i], false);
        if (p < 0) return false;
        // The secondary rail follows the primary corner actually chosen, not the requested level
        const int s = arc_index(sec, pri.level[p], true);
        votes[i] = (static_cast<uint32_t>(pri.level[p]) << 16) | (static_cast<uint32_t>(s) << 8) |
                   static_cast<uint32_t>(p);
    }
    return true;
}

bool build(const ChipInfo& chip, const Platform& p, Votes& v) {
    v = Votes{};
    uint32_t levels[hfi::kPerfGxLevels]{}, votes[hfi::kPerfGxLevels]{};

    const uint32_t g0 = first_opp(p.gpu_opp_count, hfi::kPerfGxLevels);
    v.gx_count = 1;
    for (uint32_t i = g0; i < p.gpu_opp_count; ++i) {
        levels[v.gx_count] = p.gpu_opp[i].level;
        v.gx[v.gx_count++].freq_khz = static_cast<uint32_t>(p.gpu_opp[i].hz / 1000u);
    }
    const ArcLevels& gx_sec = arc_count(p.gmxc_lvl) ? p.gmxc_lvl : p.mx_lvl;
    if (!arc_votes(p.gfx_lvl, gx_sec, levels, v.gx_count, votes)) return false;
    for (uint32_t i = 0; i < v.gx_count; ++i) v.gx[i].vote = votes[i];

    const uint32_t c0 = first_opp(p.gmu_opp_count, hfi::kPerfCxLevels);
    v.cx_count = 1;
    levels[0] = 0;
    for (uint32_t i = c0; i < p.gmu_opp_count; ++i) {
        levels[v.cx_count] = p.gmu_opp[i].level;
        v.cx[v.cx_count++].freq_khz = static_cast<uint32_t>(p.gmu_opp[i].hz / 1000u);
    }
    if (!arc_votes(p.cx_lvl, p.mx_lvl, levels, v.cx_count, votes)) return false;
    for (uint32_t i = 0; i < v.cx_count; ++i) v.cx[i].vote = votes[i];

    // Distinct peak bandwidths of the OPPs and the extra levels in ascending order after the "off" level
    uint32_t nbw = 1;
    auto add_bw = [&](uint32_t k) {
        uint32_t pos = 1;
        while (pos < nbw && v.bw_kbps[pos] < k) ++pos;
        if (!k || (pos < nbw && v.bw_kbps[pos] == k) || nbw == hfi::kBwDdrLevels) return;
        for (uint32_t j = nbw; j > pos; --j) v.bw_kbps[j] = v.bw_kbps[j - 1];
        v.bw_kbps[pos] = k, ++nbw;
    };
    for (uint32_t i = 0; i < p.gpu_opp_count; ++i) add_bw(p.gpu_opp[i].peak_kbps);
    for (uint32_t i = 0; p.bw_kbps && i < p.bw_kbps_count; ++i) add_bw(p.bw_kbps[i]);

    hfi::BwTable& t = v.bw;
    const Bcm* bcm[3] = {&p.sh0, &p.mc0, &p.acv};
    const uint32_t width[3] = {kSh0BusWidth, kMc0BusWidth, 0};
    t.levels = 1;
    if (nbw > 1) {
        for (const Bcm* b : bcm)
            if (!b->present || !b->unit) return false;
        t.levels = nbw;
    }
    t.ddr_cmds = 3;
    for (uint32_t i = 0; i < 3; ++i) t.ddr_addr[i] = bcm[i]->addr;
    for (uint32_t l = 0; l < t.levels; ++l) {
        const uint64_t kbps = v.bw_kbps[l];
        for (uint32_t i = 0; i < 3; ++i) {
            const bool commit = i == 2 || bcm[i]->vcd != bcm[i + 1]->vcd;
            uint32_t cmd = bcm_cmd(commit, false, 0, 0);
            if (kbps && i == 2) {
                const bool perf = chip.acv_perfmode_kbps && kbps >= chip.acv_perfmode_kbps;
                cmd = bcm_cmd(commit, true, 0, perf ? chip.acv_perfmode : 0);
            } else if (kbps) {
                // KB/s times the BCM width over the bus width, in BCM units; a7xx GMUs vote x and y alike
                uint64_t peak = kbps * bcm[i]->width / width[i] * 1000u / bcm[i]->unit;
                if (peak < 1) peak = 1;
                if (peak > kBcmVoteMask) peak = kBcmVoteMask;
                cmd = bcm_cmd(commit, true, static_cast<uint32_t>(peak), static_cast<uint32_t>(peak));
            }
            t.ddr_data[l][i] = cmd;
        }
    }
    for (uint32_t i = 0; i < t.ddr_cmds; ++i)
        if (t.ddr_data[0][i] & kBcmCommit) t.ddr_wait |= 1u << i;

    // CNOC: the config NoC path of the GMU, off and on
    if (!p.cn0.present) return false;
    t.cnoc_cmds = 1;
    t.cnoc_addr[0] = p.cn0.addr;
    t.cnoc_data[0][0] = bcm_cmd(true, false, 0, 0);
    t.cnoc_data[1][0] = bcm_cmd(true, true, 0, 1);
    t.cnoc_wait = 1;
    return true;
}

uint32_t bw_index_for(const Votes& v, const Platform& p, uint32_t perf_index) {
    const uint32_t g0 = first_opp(p.gpu_opp_count, hfi::kPerfGxLevels);
    if (!perf_index || v.bw.levels <= 1 || g0 + perf_index - 1 >= p.gpu_opp_count) return 0;
    const uint32_t k = p.gpu_opp[g0 + perf_index - 1].peak_kbps;
    for (uint32_t i = 1; i < v.bw.levels; ++i)
        if (v.bw_kbps[i] == k) return i;
    return 0;
}

} // namespace fb::adreno::rpmh
