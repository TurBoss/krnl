// PowerVR SGX core generations. The SGX540's values are those of the open-source SGX driver (sgx_core.c, sgx_init.h,
// xpsb_layout.h), which runs on the JZ4780's revision 1.3.0.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/hw.h"

namespace pvr::sgx {
namespace {

constexpr Layout kLayout535 = {
    .pds_exec = 0x20000000u, .heap = 0x20010000u, .usse = 0x20800000u, .rastgeom = 0x30000000u, .param = 0x31000000u,
    .vtx = 0x40000000u, .oom_pt = 0x40700000u, .scene = 0x40800000u, .dpm_pt = 0x41000000u, .twod = 0x7FF00000u,
    .surface = 0x80000000u, .target = 0x84000000u, .depth = 0x85000000u, .tex = 0x86000000u,
};

// 256 MiB of address space; the same distances inside each window as above
constexpr Layout kLayout540 = {
    .pds_exec = 0x00000000u, .heap = 0x00010000u, .usse = 0x00800000u, .rastgeom = 0x0C000000u, .param = 0x0D000000u,
    .vtx = 0x02000000u, .oom_pt = 0x02700000u, .scene = 0x02800000u, .dpm_pt = 0x03000000u, .twod = 0u,
    .surface = 0x04000000u, .target = 0x08000000u, .depth = 0x09000000u, .tex = 0x0A000000u,
};

uint32_t revision_key(uint32_t rev) {
    return ((rev >> 16) & 0xFFu) * 100u + ((rev >> 8) & 0xFFu) * 10u + (rev & 0xFFu);
}

uint32_t errata_535(uint32_t) { return 0u; } // its table of options is hw_init_535's

// 1.3.0's BRN_31076 is not in the DDK's sgxerrata.h; its microkernel handles it and the core needs it
uint32_t errata_540(uint32_t rev) {
    switch (revision_key(rev)) {
        case 120u: return kBrn34028 | kBrn26620 | kBrn31938;
        case 121u: return kBrn34028 | kBrn31938;
        case 130u: return kBrn34028 | kBrn31938 | kBrn31076;
        default:   return 0u;
    }
}

uint32_t hw_init_535(const HwEnv& e, uint32_t rev) {
    const uint32_t key = 100u + ((rev >> 8) & 0xFFu) * 10u + (rev & 0xFFu);
    const bool first = key >= 107u && key <= 109u; // the options from 8 on; 1.1.1 and 1.1.3 only those from 13 on
    uint32_t cache_ctrl = 0xFFFFu;
    e.wrb(kRegBifMemArbConfig, 0xC07Cu);
    e.wr(kRegPdsCacheHostEnable, 0u);
    e.wr(kRegUseG0, 0u);
    e.wrb(kRegUseG1, 0u);
    e.wr(kRegDmsCtrl, first ? 0x05021900u : 0x05188200u);
    e.wrb(kRegDmsAge, 0u);
    // 384 temporary registers, attributes from chunk 12, DOUT timeout disabled.
    e.wr(kRegUseTmpreg, 0x44u);
    e.wr(kRegPds, 0x0Cu | kPdsDoutTimeoutDisable);
    if (first || key == 111u || key == 113u) cache_ctrl = 0x0100FFFFu;
    e.wrb(kRegCacheCtrl, cache_ctrl);
    e.wrb(kRegUseCtrl, 0x7C000u);
    e.wr(kRegDpmAllocMode, 0u);
    e.wr(kRegEventPdsEnable, 0u);
    return cache_ctrl;
}

uint32_t hw_init_540(const HwEnv& e, uint32_t) {
    e.wrb(kRegPower, 0u); // the USE pipes come up disabled
    e.wr(kRegPdsCacheHostEnable, 0u);
    e.wr(kRegUseG0, 0u);
    e.wrb(kRegUseG1, 0u);
    // Partitions: 4 for vertices, 6 for pixels; the TA does not run with none
    e.wr(kRegDmsCtrl, 0x00208200u | 4u << 25 | 6u << kDmsPixShift);
    e.wr(kRegIspDepthSort, 0x100u);
    e.wrb(kRegDmsAge, 0u);
    e.wr(kRegPds, kPdsDoutTimeoutDisable); // attributes start at chunk 0
    e.wrb(kRegCacheCtrl, 0xFFFFu);
    e.wrb(kRegUseCtrl, 0x7C000u);
    e.wr(kRegUseMoe, 0x100u);
    e.wr(kRegDpmAllocMode, 0u);
    e.wr(kRegEventPdsEnable, 0u);
    return 0xFFFFu;
}

} // namespace

const CoreDesc kSgx535 = {
    .name = "SGX535", .id = 0x0113u, .layout = &kLayout535, .errata = errata_535, .hw_init = hw_init_535,
    .mmio_bytes = 0x5000u,
    .reg_core_id = 0x0010u, .reg_core_rev = 0x0014u, .reg_dpm_pds_thresh = 0x0668u,
    .clk_gate = 0x01111111u, .clk_gate2 = 0u,
    .reset_all = 0x0000007Fu,
    .use_dm_shift = 25u, .use_addr_shift = 7u,
    .pds_inv0 = 0u, .pds_inv1 = 0x44u,
    .dms_pix = 0u, .dms_pix_msaa = 0u,
    .twod = true, .banks = true, .split_bif_inv = false, .slc = false, .host_dpm_pt = false, .recovery_init = false,
    .dpm_region_mask = 0x0FFFFFFFu, .dpm_page_mask = 0xFFFFu, .dpm_pt_entry = 32u,
    .pds_row = 8u, .pds_task_max = 32u, .use_pds_ratio = 8u,
    .unified_temps = false, .sec_kick = false, .pbe_line_stride = false, .transfer_copy = false,
    .tex_align = 32u, .depth_align = 16u,
    .zls_base_mask = 0xF0000000u, .zls_ctl = 0x00450000u, // I24ZI8S load and store
    .vdm_task_ctl = 0x0C02A200u,
    .pixel_be = 0x00FFFF80u, .pixel_pds_info = 0x4FFFu, .te_psg = 0x00400000u, .isp_ext_y = 0x07F00000u,
    .depth_unit = 1.0f / 16777215.0f,
};

const CoreDesc kSgx540 = {
    .name = "SGX540", .id = 0x0114u, .layout = &kLayout540, .errata = errata_540, .hw_init = hw_init_540,
    .mmio_bytes = 0x4000u,
    .reg_core_id = 0x0020u, .reg_core_rev = 0x0024u, .reg_dpm_pds_thresh = 0x0614u,
    .clk_gate = 0x00055555u, .clk_gate2 = 0x00155555u,
    .reset_all = 0x0003FFFFu,
    .use_dm_shift = 24u, .use_addr_shift = 8u,
    .pds_inv0 = 0x02u, .pds_inv1 = 0x04u,
    .dms_pix = 6u, .dms_pix_msaa = 2u,
    .twod = false, .banks = false, .split_bif_inv = true, .slc = true, .host_dpm_pt = true, .recovery_init = true,
    .dpm_region_mask = 0x03FFFFFFu, .dpm_page_mask = 0x3FFFu, .dpm_pt_entry = 4u,
    .pds_row = 2u, .pds_task_max = 16u, .use_pds_ratio = 4u,
    .unified_temps = true, .sec_kick = true, .pbe_line_stride = true, .transfer_copy = true,
    .tex_align = 8u, .depth_align = 32u,
    .zls_base_mask = 0x0FF00000u, .zls_ctl = 0x00C50000u, // the external Z buffer has an enable of its own
    .vdm_task_ctl = 0x0E022200u,
    .pixel_be = 0x00000080u, .pixel_pds_info = 0x4CFEu, .te_psg = 0x02400000u, .isp_ext_y = 0x07F80000u,
    .depth_unit = 1.0f / 1048576.0f, // 19 bits of mantissa
};

} // namespace pvr::sgx
