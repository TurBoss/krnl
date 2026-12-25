// PowerVR SGX core generations: what differs between them, as data. Selected by generation, confirmed by CORE_ID;
// CORE_REVISION gives the errata.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pvr::sgx {

struct HwEnv;

// Where every buffer sits in the GPU's address space
struct Layout {
    uint32_t pds_exec;  // PDS programs are addressed from here
    uint32_t heap;      // PDS, state and control
    uint32_t usse;      // shader programs
    uint32_t rastgeom;  // background clear and load-back, base of the TA, 3D and ZLS requestors
    uint32_t param;     // DPM parameter buffer
    uint32_t vtx;       // VDM draw records, vertices, indices
    uint32_t oom_pt;    // DPM region table of the out-of-memory recovery (1 page)
    uint32_t scene;     // macrotile and region headers
    uint32_t dpm_pt;    // DPM page table
    uint32_t twod;      // fence page of the 2D block, 0 without one
    uint32_t surface;   // linear scanout or VRAM, 64 MiB
    uint32_t target;    // render target, 16 MiB
    uint32_t depth;     // depth and stencil buffer, 16 MiB
    uint32_t tex;       // texture pool, 16 MiB
};

// Errata the host has to handle
constexpr uint32_t kBrn26620 = 1u << 0; // SLC: leave the low latency path on
constexpr uint32_t kBrn31076 = 1u << 1; // DPM: force the 3D side's free after a render
constexpr uint32_t kBrn31938 = 1u << 2; // ISP reset after a render
constexpr uint32_t kBrn34028 = 1u << 3; // SLC: bypass for one requestor

struct CoreDesc {
    const char* name;
    uint16_t id; // CORE_ID[31:16]
    const Layout* layout;
    uint32_t (*errata)(uint32_t revision);
    uint32_t (*hw_init)(const HwEnv& e, uint32_t revision); // returns CACHE_CTRL without the invalidate bit

    // Registers
    uint32_t mmio_bytes; // the window the driver needs
    uint16_t reg_core_id, reg_core_rev, reg_dpm_pds_thresh;
    uint32_t clk_gate, clk_gate2; // every clock forced on, 0: no such register
    uint32_t reset_all;
    uint8_t use_dm_shift, use_addr_shift; // USE_CODE_BASE: data master field, address unit
    uint8_t pds_inv0, pds_inv1; // PDS_CACHE_STATUS after PDS_INV0 (0: no invalidate) and PDS_INV1
    uint8_t dms_pix, dms_pix_msaa; // DMS_CTRL pixel partitions of a render, 0: as set up once

    // Units
    bool twod;          // 2D block
    bool banks;         // BIF banks and directory lists past the first
    bool split_bif_inv; // INVALDC and FLUSH as pulses of their own
    bool slc;           // system level cache
    bool host_dpm_pt;   // the host builds the DPM page table, for every scene
    bool recovery_init; // the blocks lose hw_init's registers in a recovery's reset

    // DPM
    uint32_t dpm_region_mask, dpm_page_mask;
    uint8_t dpm_pt_entry; // bytes of page table per page

    // Command memory
    uint8_t pds_row;        // dwords of a PDS data bank before the other bank's
    uint8_t pds_task_max, use_pds_ratio;
    bool unified_temps;     // temporaries follow the attributes in one register file
    bool sec_kick;          // a secondary PDS program has to start a USE task
    bool pbe_line_stride;   // the end-of-tile emit takes the line stride as a source of its own
    bool transfer_copy;     // fast-scale renders copy surfaces
    uint8_t tex_align;      // texels a linear row is rounded to, also a colour target's
    uint8_t depth_align;    // pixels a depth row is rounded to
    uint32_t zls_base_mask; // address bits BIF_ZLS_REQ_BASE holds
    uint32_t zls_ctl;       // ISP_ZLSCTL without the enables
    uint32_t vdm_task_ctl;  // word 1 of a VDM record: pipes, partitions, task size
    uint32_t pixel_be, pixel_pds_info, te_psg, isp_ext_y;
    float depth_unit;       // smallest step of the ISP's depth near 1
};

extern const CoreDesc kSgx535, kSgx540;

// Dword of data constant idx of a bank in a PDS program's data segment
constexpr uint32_t pds_ds_dword(const CoreDesc& c, uint32_t bank, uint32_t idx) {
    return (2u * (idx / c.pds_row) + bank) * c.pds_row + idx % c.pds_row;
}

} // namespace pvr::sgx
