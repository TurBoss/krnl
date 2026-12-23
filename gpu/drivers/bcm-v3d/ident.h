// Broadcom V3D identification registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/bcm-v3d/regs.h"

namespace fb::v3d {

struct Ident {
    uint32_t hub[4] = {}, core[3] = {}, mmu_debug = 0;
    uint32_t ver = 0, core_ver = 0, rev = 0, cores = 0, slices = 0, qpus = 0, tmus = 0, vpm_bytes = 0;
    uint32_t pa_width = 0, va_width = 0;
    bool tfu = false, mmu = false;
};
// Fields of the registers; false unless they are those of a V3D 4 or newer. The version is the hub's as in Linux,
// Mesa takes the core's (open question whether they ever differ).
inline bool decode_ident(Ident& id) {
    const uint32_t tver = hub::ident1_tver(id.hub[1]);
    id.core_ver = core::ident0_ver(id.core[0]) * 10u + core::ident1_rev(id.core[1]);
    id.ver = tver * 10u + hub::ident1_rev(id.hub[1]);
    if (tver < 4 || tver > 9) return id.ver = 0, false;
    id.rev = hub::ident3_iprev(id.hub[3]);
    id.cores = hub::ident1_ncores(id.hub[1]);
    id.slices = core::ident1_slices(id.core[1]);
    id.qpus = id.slices * core::ident1_qpus_per_slice(id.core[1]);
    id.tmus = core::ident1_tmus(id.core[1]);
    id.vpm_bytes = core::ident1_vpm_bytes(id.core[1]);
    id.tfu = hub::ident1_tfu(id.hub[1]);
    id.mmu = hub::ident2_mmu(id.hub[2]);
    id.pa_width = hub::mmu_pa_width(id.mmu_debug);
    id.va_width = hub::mmu_va_width(id.mmu_debug);
    return id.cores >= 1 && id.qpus > 0;
}

} // namespace fb::v3d
