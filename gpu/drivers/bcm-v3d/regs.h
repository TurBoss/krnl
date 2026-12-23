// Broadcom V3D 4.2 and 7.1 register map
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

// Offsets and fields as the Linux v3d driver uses them (drivers/gpu/drm/v3d/v3d_regs.h);
// Broadcom published no register manual. ver is 42 (BCM2711) or 71 (BCM2712).
namespace fb::v3d {

constexpr uint32_t bit(unsigned n) { return 1u << n; }
constexpr uint32_t bits(uint32_t v, unsigned hi, unsigned lo) { return (v >> lo) & ((2u << (hi - lo)) - 1u); }

// Hub block (shared by all cores)
namespace hub {
constexpr uint32_t kAxiCfg = 0x0000, kUifCfg = 0x0004;
constexpr uint32_t kIdent0 = 0x0008, kIdent1 = 0x000c, kIdent2 = 0x0010, kIdent3 = 0x0014;
constexpr uint32_t kIntSts = 0x0050, kIntSet = 0x0054, kIntClr = 0x0058;
constexpr uint32_t kIntMskSts = 0x005c, kIntMskSet = 0x0060, kIntMskClr = 0x0064;

constexpr uint32_t kIntTfuFull = bit(0), kIntTfuDone = bit(1), kIntMso = bit(2);
constexpr uint32_t kIntMmuCap = bit(3), kIntMmuPti = bit(4), kIntMmuWrv = bit(5);
constexpr uint32_t kIntGmpv71 = bit(6); // 7.1 moved the GMP into the hub
constexpr uint32_t kIntMmu = kIntMmuCap | kIntMmuPti | kIntMmuWrv;
constexpr uint32_t irqs(uint32_t ver) { return kIntTfuDone | kIntMmu | (ver >= 71 ? kIntGmpv71 : 0u); }

// IDENT1: technology version, revision, cores and optional units
constexpr uint32_t ident1_tver(uint32_t v) { return bits(v, 3, 0); }
constexpr uint32_t ident1_rev(uint32_t v) { return bits(v, 7, 4); }
constexpr uint32_t ident1_ncores(uint32_t v) { return bits(v, 11, 8); }
constexpr bool ident1_tfu(uint32_t v) { return v & bit(17); }
constexpr bool ident2_mmu(uint32_t v) { return v & bit(8); }
constexpr uint32_t ident3_iprev(uint32_t v) { return bits(v, 15, 8); }

// Texture formatting unit: one job per write of ICFG
constexpr uint32_t tfu(uint32_t ver) { return ver >= 71 ? 0x0700 : 0x0400; }
constexpr uint32_t kTfuCs = 0x00, kTfuSu = 0x04, kTfuIcfg = 0x08, kTfuIia = 0x0c, kTfuIca = 0x10, kTfuIis = 0x14;
constexpr uint32_t kTfuIua = 0x18;
constexpr uint32_t kTfuIoc71 = 0x1c; // 7.1 only, shifts IOA, IOS and the coefficients by 4
constexpr uint32_t tfu_ioa(uint32_t ver) { return ver >= 71 ? 0x20 : 0x1c; }
constexpr uint32_t tfu_ios(uint32_t ver) { return ver >= 71 ? 0x24 : 0x20; }
constexpr uint32_t tfu_coef(uint32_t ver, uint32_t i) { return (ver >= 71 ? 0x28 : 0x24) + 4u * i; }
constexpr uint32_t kTfuCsReset = bit(31), kTfuCsBusy = bit(0);
constexpr uint32_t tfu_cs_converted(uint32_t v) { return bits(v, 23, 16); }
constexpr uint32_t kTfuIcfgIoc = bit(0);

// Cache in front of the MMU and the MMU itself
constexpr uint32_t kMmucControl = 0x1000;
constexpr uint32_t kMmucEnable = bit(0), kMmucFlush = bit(1), kMmucFlushing = bit(2);
constexpr uint32_t mmuc_clear(uint32_t ver) { return ver >= 71 ? bit(11) : bit(3); }

constexpr uint32_t kMmuCtl = 0x1200, kMmuPtPaBase = 0x1204, kMmuHit = 0x1208, kMmuMisses = 0x120c, kMmuStalls = 0x1210;
constexpr uint32_t kMmuAddrCap = 0x1214, kMmuShootDown = 0x1218, kMmuBypassStart = 0x121c, kMmuBypassEnd = 0x1220;
constexpr uint32_t kMmuVioId = 0x122c, kMmuIllegalAddr = 0x1230, kMmuVioAddr = 0x1234, kMmuDebugInfo = 0x1238;
constexpr uint32_t kMmuEnable = bit(0), kMmuTlbClear = bit(2), kMmuTlbClearing = bit(7);
constexpr uint32_t kMmuWrvAbort = bit(11), kMmuWrvInt = bit(10), kMmuWrv = bit(12);
constexpr uint32_t kMmuPtiEnable = bit(16), kMmuPtiInt = bit(18), kMmuPtiAbort = bit(19), kMmuPti = bit(20);
constexpr uint32_t kMmuCapInt = bit(25), kMmuCapAbort = bit(26), kMmuCap = bit(27);
constexpr uint32_t kMmuAddrCapEnable = bit(31), kMmuIllegalEnable = bit(31);
constexpr uint32_t mmu_pa_width(uint32_t debug) { return 30u + bits(debug, 11, 8); }
constexpr uint32_t mmu_va_width(uint32_t debug) { return 30u + bits(debug, 7, 4); }

// 7.1: the GMP sits in the hub
constexpr uint32_t kGmpStatus71 = 0x0600, kGmpCfg71 = 0x0604, kGmpVioAddr71 = 0x0608;
} // namespace hub

// Core block (core 0 only on both chips)
namespace core {
constexpr uint32_t kIdent0 = 0x0000, kIdent1 = 0x0004, kIdent2 = 0x0008;
constexpr uint32_t kMiscCfg = 0x0018, kL2CaCtl = 0x0020, kSlcaCtl = 0x0024;
constexpr uint32_t kL2tCaCtl = 0x0030, kL2tFlushStart = 0x0034, kL2tFlushEnd = 0x0038;
constexpr uint32_t kIntSts = 0x0050, kIntSet = 0x0054, kIntClr = 0x0058;
constexpr uint32_t kIntMskSts = 0x005c, kIntMskSet = 0x0060, kIntMskClr = 0x0064;

constexpr uint32_t ident0_ver(uint32_t v) { return bits(v, 31, 24); }
constexpr uint32_t ident1_rev(uint32_t v) { return bits(v, 3, 0); }
constexpr uint32_t ident1_slices(uint32_t v) { return bits(v, 7, 4); }
constexpr uint32_t ident1_qpus_per_slice(uint32_t v) { return bits(v, 11, 8); }
constexpr uint32_t ident1_tmus(uint32_t v) { return bits(v, 15, 12); }
constexpr uint32_t ident1_semaphores(uint32_t v) { return bits(v, 23, 16); }
constexpr uint32_t ident1_vpm_bytes(uint32_t v) { return bits(v, 31, 28) * 8192u; } // Mesa v3d_device_info.c

// SLCACTL: writing all ones to a field invalidates that slice cache
constexpr uint32_t kSlcaInvalidateAll = 0x0f0f0f0fu;
// L2TCACTL: flush mode in 2:1 and the start bit
constexpr uint32_t kL2tFlush = bit(0), kL2tModeFlush = 0u << 1, kL2tModeClear = 1u << 1, kL2tModeClean = 2u << 1;
constexpr uint32_t kL2tTmuWriteFlush = bit(8);

constexpr uint32_t kIntFrameDone = bit(0), kIntFlushDone = bit(1), kIntOutOfMem = bit(2), kIntSpillUse = bit(3);
constexpr uint32_t int_gmpv(uint32_t ver) { return ver >= 71 ? 0u : bit(5); }
constexpr uint32_t int_csd_done(uint32_t ver) { return ver >= 71 ? bit(6) : bit(7); }
constexpr uint32_t irqs(uint32_t ver) {
    return kIntFrameDone | kIntFlushDone | kIntOutOfMem | int_csd_done(ver) | int_gmpv(ver);
}

// Control list executors: thread 0 bins, thread 1 renders
constexpr uint32_t ct_cs(uint32_t t) { return 0x0100 + 4u * t; }
constexpr uint32_t ct_ea(uint32_t t) { return 0x0108 + 4u * t; }
constexpr uint32_t ct_ca(uint32_t t) { return 0x0110 + 4u * t; }
constexpr uint32_t ct_ra(uint32_t t) { return 0x0118 + 4u * t; }
constexpr uint32_t ct_lc(uint32_t t) { return 0x0120 + 4u * t; }
constexpr uint32_t ct_pc(uint32_t t) { return 0x0128 + 4u * t; }
constexpr uint32_t kPcs = 0x0130, kBfc = 0x0134, kRfc = 0x0138;
constexpr uint32_t kCt0Qts = 0x015c; // bin job tile state address
constexpr uint32_t ct_qba(uint32_t t) { return 0x0160 + 4u * t; }
constexpr uint32_t ct_qea(uint32_t t) { return 0x0168 + 4u * t; } // writing it starts the queued job
constexpr uint32_t kCt0Qma = 0x0170, kCt0Qms = 0x0174;
constexpr uint32_t kCtQtsEnable = bit(1);

// Primitive tile binner overflow memory
constexpr uint32_t kPtbBpca = 0x0300, kPtbBpcs = 0x0304, kPtbBpoa = 0x0308, kPtbBpos = 0x030c;

// 4.2: the GMP sits in the core
constexpr uint32_t kGmpStatus42 = 0x0800, kGmpCfg42 = 0x0804, kGmpVioAddr42 = 0x0808;
constexpr uint32_t kGmpCfgStopReq = bit(1);
constexpr uint32_t kGmpStatusIdleMask = (0x7fu << 24) | (0x7fu << 16) | bit(3); // writes, reads, config busy

// Compute shader dispatch
constexpr uint32_t kCsdStatus = 0x0900;
constexpr uint32_t csd_queued(uint32_t ver, uint32_t i) { return (ver >= 71 ? 0x0930 : 0x0904) + 4u * i; }
constexpr uint32_t csd_current(uint32_t ver, uint32_t i) { return (ver >= 71 ? 0x0958 : 0x0920) + 4u * i; }
constexpr uint32_t csd_cfgs(uint32_t ver) { return ver >= 71 ? 8u : 7u; }
constexpr uint32_t csd_completed(uint32_t v) { return bits(v, 11, 4); }
constexpr uint32_t csd_active(uint32_t v) { return bits(v, 3, 2); }
constexpr uint32_t kCsdHaveCurrent = bit(1), kCsdHaveQueued = bit(0);

constexpr uint32_t kErrStat = 0x0f20;
} // namespace core

// 7.1 power and reset sequencer
namespace sms {
constexpr uint32_t kReeCs = 0x0000, kTeeCs = 0x0400;
constexpr uint32_t kPowerOff = bit(30), kClearPowerOff = bit(29);
constexpr uint32_t state(uint32_t v) { return bits(v, 3, 0); }
constexpr uint32_t kIdle = 0x0, kStartReset = 0x4, kIsolatingForReset = 0xa, kResetting = 0xb, kPowerOffState = 0xd;
} // namespace sms

// BCM2711/2712 power manager and the V3D AXI bridge (Linux drivers/pmdomain/bcm/bcm2835-power.c)
namespace pm {
constexpr uint32_t kPassword = 0x5a000000u;
constexpr uint32_t kGrafx2711 = 0x10c, kGrafx2712 = 0x304;
constexpr uint32_t kV3dResetN = bit(6);
constexpr uint32_t kAsbV3dSlave = 0x08, kAsbV3dMaster = 0x0c, kAsbBridgeId = 0x20;
constexpr uint32_t kAsbReqStop = bit(0), kAsbAck = bit(1);
constexpr uint32_t kAsbBridgeMagic = 0x62726467u; // "brdg"
} // namespace pm

} // namespace fb::v3d
