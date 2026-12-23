// Intel Meteor Lake and Arrow Lake (Xe-LPG) graphics: IP versions, GT and media GT fuses, stolen memory through LMEMBAR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// No PRM covers Meteor Lake. Registers the Xe-HPG PRM (ACM vol 2c) documents are cited by name; the others follow Linux
// i915/xe and are unverified on hardware (docs/intel-xe.md, "Meteor Lake").

#include "gt.h"
#include "regs.h"
#include "xe_tables.h"
#include "drivers/intel-common/devid.h"

namespace fb::xe {

namespace {

constexpr uint32_t kGmdId = 0x0d8c, kGmdIdDisplay = 0x510a0; // xe_gt_regs.h GMD_ID, xe_display_regs GMD_ID_DISPLAY
constexpr uint32_t kEuEnable = 0x9134, kGeometryDss = 0x913c, kComputeDss = 0x9144, kVdboxVeboxDisable = 0x9140; // ACM vol 2c
constexpr uint32_t kGgc = 0x108040;                                     // ACM vol 2c "GMCH Graphics Control"
constexpr uint32_t kStolenReserved = 0x1082c0, kGscPsmiLo = 0x880c, kGscPsmiHi = 0x8810; // i915_reg.h, intel_gt_regs.h
constexpr uint64_t kGsmBytes = 8ull << 20; // GGMS 3: the GTT takes the first 8 MiB of LMEMBAR, DSM follows

// Every 0x7dxx device is Meteor Lake or Arrow Lake graphics; GMD_ID tells them apart (no PRM, docs/intel-xe.md)
constexpr intel::IdRange<bool> kIds[] = {{0x7d00, 0x7dff, true}};

uint16_t ip_of(uint32_t gmd) { return static_cast<uint16_t>((gmd >> 22) * 100 + (gmd >> 14 & 0xff)); }

// GGC GMS (ACM vol 2c): 32 MiB steps up to 512 MiB, 1, 1.5 and 2 GiB, 4 MiB steps from F0h
uint64_t gms_bytes(uint32_t gms) {
    if (gms <= 0x10) return uint64_t{gms} * (32ull << 20);
    if (gms == 0x20 || gms == 0x30 || gms == 0x40) return uint64_t{gms} / 0x10 * (512ull << 20);
    if (gms >= 0xf0 && gms <= 0xfe) return uint64_t{gms - 0xef} * (4ull << 20);
    return 0;
}

} // namespace

bool mtl_device(uint16_t device) { return intel::match_id(kIds, device); }

// GMD_ID of both GTs and of the display (xe_pci.c read_gmdid); readable before forcewake.
bool mtl_identify(Device& d) {
    const uint32_t gmd = d.rd(kGmdId);
    d.gfx = ip_of(gmd), d.gfx_step = gmd & 0x3f;
    if (d.gfx < 1270 || d.gfx > 1274) {
        d.log("mtl: GMD_ID ", gmd, " is not Xe-LPG");
        return d.fail("mtl: unknown graphics IP");
    }
    const uint32_t media = d.rd(kMediaGsi + kGmdId), disp = d.rd(kGmdIdDisplay);
    d.media = media && media != ~0u ? ip_of(media) : 0;
    d.disp_ip = disp && disp != ~0u ? ip_of(disp) : 0;
    d.disp_step = d.disp_ip ? disp & 0x3f : 0;
    d.uc_mocs = tables::kMtlMocsUc;
    d.log("mtl: graphics IP ", d.gfx, " media IP ", d.media);
    d.log("mtl: display IP ", d.disp_ip);
    return true;
}

// Fuses of the render GT and of the media GT, after fw_init.
bool mtl_topology(Device& d) {
    {
        const FwGuard fw(d, kFwGt);
        if (!fw.ok()) return false;
        const uint32_t dss = d.rd(kGeometryDss) | d.rd(kComputeDss);
        d.dss = __builtin_popcount(dss), d.dss_ids = dss ? 32 - __builtin_clz(dss) : 0;
        d.eus = 2 * __builtin_popcount(d.rd(kEuEnable) & 0xff); // one bit per pair of SIMD8 EUs (xe_gt_topology.c)
    }
    if (d.media) {
        const FwGuard fw(d, kFwMediaGt);
        if (!fw.ok()) return false;
        const uint32_t off = d.rd(kMediaGsi + kVdboxVeboxDisable);
        d.vdbox = ~off & 0xff, d.vebox = ~off >> 16 & 0xf;
    }
    d.log("mtl: Xe cores ", d.dss, " EUs per Xe core ", d.eus);
    d.log("mtl: VDBOX mask ", d.vdbox, " VEBOX mask ", d.vebox);
    if (!d.dss || !d.eus) return d.fail("mtl: no Xe core enabled in the fuses");
    return true;
}

// DSM follows the GTT in LMEMBAR (BAR2); GTT entries of stolen pages hold their LMEMBAR offset with the LM bit
// (i915_gem_stolen.c i915_gem_stolen_lmem_setup, HAS_LMEMBAR_SMEM_STOLEN). The reserved part at its top is 1 to 8 MiB
// (GEN6_STOLEN_RESERVED), or starts lower where the BIOS placed the GSC PSMI buffer (Wa_14019821291).
bool mtl_mem_init(Device& d) {
    const uint32_t ggc = d.rd(kGgc), ggms = ggc >> 6 & 3;
    const uint64_t dsm = gms_bytes(ggc >> 8 & 0xff), end = kGsmBytes + dsm;
    d.log("stolen: GGC ", ggc, " DSM bytes ", dsm);
    if (ggms != 3) return d.fail("stolen: GTT memory is not 8 MiB (GGC GGMS)");
    if (!dsm || end > d.lmem_bar) return d.fail("stolen: DSM missing or beyond LMEMBAR");
    const uint64_t rsv = 1ull << (20 + (d.mmio.rd64(kStolenReserved) >> 7 & 3));
    uint64_t top = end > rsv ? end - rsv : kGsmBytes;
    if (d.media == 1300) {
        const uint64_t psmi = d.rd(kGscPsmiLo) | uint64_t{d.rd(kGscPsmiHi)} << 32;
        if (psmi >= kGsmBytes && psmi < top) top = psmi & ~(kPage - 1);
    }
    if (top <= kGsmBytes + kBigPage) return d.fail("stolen: DSM too small");
    d.gsm_base = 0, d.dsm_base = kGsmBytes, d.lmem_lo = kGsmBytes;
    d.lmem_size = d.lmem_end = d.lmem_bar = top;
    if (!d.cpu_heap.init(kGsmBytes, top - kGsmBytes)) return d.fail("stolen: heap init failed");
    d.log("stolen: usable from ", kGsmBytes, " to ", top);
    return true;
}

// PAT (xelpg_setup_private_ppat()): the PTEs use 2 for LMEMBAR and 3 for snooped system pages. MCR registers.
bool mtl_pat(Device& d) {
    constexpr uint32_t kPatIndex = 0x4800;
    bool ok = true;
    for (uint32_t i = 0; i < sizeof(tables::kMtlPat) / sizeof(tables::kMtlPat[0]); ++i) {
        mcr_multicast_write(d, kPatIndex + 4 * i, tables::kMtlPat[i]);
        if (mcr_multicast_read(d, kPatIndex + 4 * i) != tables::kMtlPat[i]) ok = false;
    }
    if (!ok) d.log("gt: PAT readback mismatch");
    return ok;
}

// GLOBAL_MOCS and LNCFCMOCS (MCR from 12.55 on) from mtl_mocs_table; unused entries take the unused index.
bool mtl_mocs(Device& d) {
    constexpr uint32_t kGlobalMocs = 0x4000, kLncfMocs = 0xb020;
    auto at = [](uint32_t i) {
        const tables::MocsEntry* unused = nullptr;
        for (const tables::MocsEntry& e : tables::kMtlMocs) {
            if (e.index == i) return e;
            if (e.index == tables::kMtlMocsUnused) unused = &e;
        }
        return *unused;
    };
    bool ok = true;
    for (uint32_t i = 0; i < tables::kMtlMocsEntries; ++i) {
        d.wr(kGlobalMocs + 4 * i, at(i).control);
        ok = ok && d.rd(kGlobalMocs + 4 * i) == at(i).control;
    }
    for (uint32_t i = 0; i < tables::kMtlMocsEntries / 2; ++i) {
        const uint32_t v = at(2 * i + 1).l3cc << 16 | at(2 * i).l3cc;
        mcr_multicast_write(d, kLncfMocs + 4 * i, v);
        ok = ok && mcr_multicast_read(d, kLncfMocs + 4 * i) == v;
    }
    if (!ok) d.log("gt: MOCS readback mismatch");
    return ok;
}

} // namespace fb::xe
