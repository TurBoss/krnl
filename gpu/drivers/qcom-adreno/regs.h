// Qualcomm Adreno 7xx register offsets of the GPU, GMU, RSCC, PDC and CX_MISC blocks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

// Dword offsets from freedreno's register descriptions (src/freedreno/registers/adreno/a6xx.xml, a6xx_gmu.xml), a7xx
// variants. GPU and GMU offsets count from the start of the GPU block (DT "kgsl_3d0_reg_memory"); the GMU region of
// the DT starts inside that address map, so GMU accesses subtract the distance of the two regions.
namespace fb::adreno::reg {

// RBBM
constexpr uint32_t kRbbmGbifClientQosCntl = 0x00011;
constexpr uint32_t kRbbmGbifHalt = 0x00016;
constexpr uint32_t kRbbmGbifHaltAck = 0x00017;
constexpr uint32_t kRbbmInterfaceHangIntCntl = 0x0001f;
constexpr uint32_t kRbbmIntClearCmd = 0x00037;
constexpr uint32_t kRbbmInt0Mask = 0x00038;
constexpr uint32_t kRbbmSwResetCmd = 0x00043;
constexpr uint32_t kRbbmClockCntlGlobal = 0x000ad;
constexpr uint32_t kRbbmInt0Status = 0x00201;
constexpr uint32_t kRbbmStatus = 0x00210;
constexpr uint32_t kRbbmStatus3 = 0x00213;
constexpr uint32_t kRbbmPerfctrCp0 = 0x00300; // RBBM_PERFCTR_CP(0), 64 bit
constexpr uint32_t kRbbmPerfctrCntl = 0x00500;
constexpr uint32_t kRbbmPerfctrGpuBusyMasked = 0x0050b;
constexpr uint32_t kRbbmPerfctrSramInitCmd = 0x0050e;
constexpr uint32_t kRbbmPerfctrSramInitStatus = 0x0050f;
constexpr uint32_t kRbbmNcModeCntl = 0x00534;
constexpr uint32_t kRbbmSecvidTrustCntl = 0x0f400;
constexpr uint32_t kRbbmSecvidTsbTrustedBase = 0x0f800; // 64 bit
constexpr uint32_t kRbbmSecvidTsbTrustedSize = 0x0f802;
constexpr uint32_t kRbbmSecvidTsbCntl = 0x0f803;

// RBBM_INT_0 bits (A6XX_RBBM_INT_0_MASK bitset)
constexpr uint32_t kIntCpAhbError = 1u << 1;
constexpr uint32_t kIntAtbAsyncFifoOverflow = 1u << 6;
constexpr uint32_t kIntGpcError = 1u << 7;
constexpr uint32_t kIntCpSw = 1u << 8;
constexpr uint32_t kIntCpHwError = 1u << 9;
constexpr uint32_t kIntPm4CpInterrupt = 1u << 15;
constexpr uint32_t kIntCpRbDoneTs = 1u << 17;
constexpr uint32_t kIntCpCacheFlushTs = 1u << 20;
constexpr uint32_t kIntAtbBusOverflow = 1u << 22;
constexpr uint32_t kIntHangDetect = 1u << 23;
constexpr uint32_t kIntUcheOobAccess = 1u << 24;
constexpr uint32_t kIntUcheTrap = 1u << 25;
constexpr uint32_t kIntTsbWriteError = 1u << 28;
constexpr uint32_t kIntSwFuseViolation = 1u << 29;

// RBBM_STATUS bit 0: only the CX master (AHB access from the CPU) is busy
constexpr uint32_t kRbbmStatusCpAhbBusyCxMaster = 1u << 0;

// CP
constexpr uint32_t kCpRbBase = 0x0800; // 64 bit
constexpr uint32_t kCpRbCntl = 0x0802;
constexpr uint32_t kCpRbRptrAddr = 0x0804; // 64 bit
constexpr uint32_t kCpRbRptr = 0x0806;
constexpr uint32_t kCpRbWptr = 0x0807;
constexpr uint32_t kCpSqeCntl = 0x0808;
constexpr uint32_t kCpHwFault = 0x0821;
constexpr uint32_t kCpInterruptStatus = 0x0823;
constexpr uint32_t kCpSqeInstrBase = 0x0830; // 64 bit
constexpr uint32_t kCpChickenDbg = 0x0841;
constexpr uint32_t kCpAprivCntl = 0x0844;
constexpr uint32_t kCpProtectCntl = 0x084f;
constexpr uint32_t kCpProtect0 = 0x0850;
constexpr uint32_t kCpScratch0 = 0x0883;
constexpr uint32_t kCpContextSwitchCntl = 0x08a0;
constexpr uint32_t kCpPerfctrCpSel0 = 0x08d0;
constexpr uint32_t kCpSqeStatAddr = 0x0908;
constexpr uint32_t kCpIb1Base = 0x0928; // 64 bit
constexpr uint32_t kCpIb1RemSize = 0x092a;
constexpr uint32_t kCpAlwaysOnCounter = 0x0980; // 64 bit
constexpr uint32_t kCpAlwaysOnContext = 0x0982; // 64 bit
constexpr uint32_t kCpAhbCntl = 0x098d;
constexpr uint32_t kCpApertureCntlHost = 0x0a00;
constexpr uint32_t kCpBvRbRptr = 0x0a66;
constexpr uint32_t kCpBvRbRptrAddr = 0x0a98; // 64 bit
constexpr uint32_t kCpBvAprivCntl = 0x0ad0;
constexpr uint32_t kCpLpacAprivCntl = 0x0b31;

// CP_RB_CNTL fields (adreno_common.xml AXXX_CP_RB_CNTL)
constexpr uint32_t kRbCntlBufszShift = 0;  // log2(ring bytes / 8), 6 bits
constexpr uint32_t kRbCntlBlkszShift = 8;  // log2(rptr report block bytes / 8), 6 bits
constexpr uint32_t kRbCntlNoUpdate = 1u << 27;

// CP_PROTECT_CNTL
constexpr uint32_t kProtectAccessEn = 1u << 0;
constexpr uint32_t kProtectFaultOnViolation = 1u << 1;
constexpr uint32_t kProtectLastSpanInfRange = 1u << 3;
// CP_PROTECT(n): register base in bits 0..17, length in 18..31 (Linux a6xx_gpu.h A6XX_PROTECT_*), bit 31 also blocks reads
constexpr uint32_t protect_entry(uint32_t reg, uint32_t len, bool no_read) {
    return (no_read ? 1u << 31 : 0u) | ((len & 0x3fffu) << 18) | (reg & 0x3ffffu);
}

// CP_APRIV_CNTL bits: which CP accesses use the privileged (TTBR1) context
constexpr uint32_t kAprivIcache = 1u << 0;
constexpr uint32_t kAprivRbFetch = 1u << 1;
constexpr uint32_t kAprivRbPrivLevel = 1u << 2;
constexpr uint32_t kAprivRbRptrWb = 1u << 3;
constexpr uint32_t kAprivCdRead = 1u << 5;
constexpr uint32_t kAprivCdWrite = 1u << 6;

// CP_INTERRUPT_STATUS bits (A6XX_CP_INT)
constexpr uint32_t kCpIntOpcodeError = 1u << 0;
constexpr uint32_t kCpIntUcodeError = 1u << 1;
constexpr uint32_t kCpIntHwFault = 1u << 2;
constexpr uint32_t kCpIntRegisterProtection = 1u << 4;
constexpr uint32_t kCpIntAhbError = 1u << 5;
constexpr uint32_t kCpIntIllegalInstr = 1u << 7;
constexpr uint32_t kCpIntOpcodeErrorBv = 1u << 13;
constexpr uint32_t kCpIntHwFaultBv = 1u << 15;
constexpr uint32_t kCpIntRegisterProtectionBv = 1u << 16;
constexpr uint32_t kCpIntIllegalInstrBv = 1u << 17;

// CP_APERTURE_CNTL_HOST pipe field (bits 12..13)
constexpr uint32_t kPipeNone = 0, kPipeBr = 1, kPipeBv = 2;
constexpr uint32_t aperture_pipe(uint32_t pipe) { return (pipe & 3u) << 12; }

// UCHE, RB, SP, TP, GRAS
constexpr uint32_t kUcheModeCntl = 0x0e01;
constexpr uint32_t kUcheWriteThruBase = 0x0e07; // 64 bit
constexpr uint32_t kUcheTrapBase = 0x0e09;      // 64 bit
constexpr uint32_t kUcheGmemRangeMin = 0x0e0b;  // 64 bit
constexpr uint32_t kUcheGmemRangeMax = 0x0e0d;  // 64 bit
constexpr uint32_t kUcheCacheWays = 0x0e17;
constexpr uint32_t kUcheClientPf = 0x0e19;
constexpr uint32_t kUcheGbifGxConfig = 0x0e3a;
constexpr uint32_t kUcheCmdqConfig = 0x0e3c;
constexpr uint32_t kGrasNcModeCntl = 0x8602;
constexpr uint32_t kRbNcModeCntl = 0x8e08;
constexpr uint32_t kRbCmpDbgEcoCntl = 0x8e28;
constexpr uint32_t kSpNcModeCntl = 0xae02;
constexpr uint32_t kTpl1DbgEcoCntl1 = 0xb602;
constexpr uint32_t kTpl1NcModeCntl = 0xb604;

// GBIF
constexpr uint32_t kGbifCxConfig = 0x3c00;
constexpr uint32_t kGbifQsbSide0 = 0x3c03; // four registers
constexpr uint32_t kGbifHalt = 0x3c45;
constexpr uint32_t kGbifHaltAck = 0x3c46;

// GMU (offsets in the GPU address map)
constexpr uint32_t kGmuCm3ItcmStart = 0x1b400;
constexpr uint32_t kGmuCm3DtcmStart = 0x1c400;
constexpr uint32_t kGmuCoreFwVersion = 0x1d3f8;
constexpr uint32_t kGmuIcacheConfig = 0x1f400;
constexpr uint32_t kGmuDcacheConfig = 0x1f401;
constexpr uint32_t kGmuSysBusConfig = 0x1f40f;
constexpr uint32_t kGmuCm3Sysreset = 0x1f800;
constexpr uint32_t kGmuCm3BootConfig = 0x1f801;
constexpr uint32_t kGmuCm3FwInitResult = 0x1f81c;
constexpr uint32_t kGmuCm3Cfg = 0x1f82d;
constexpr uint32_t kGmuPowerCounterEnable = 0x1f840;
constexpr uint32_t kGmuPowerCounterSelect0 = 0x1f841;
constexpr uint32_t kGmuPowerCounterSelect1 = 0x1f842;
constexpr uint32_t kGmuAoCounterLo = 0x1f880; // a750 family
constexpr uint32_t kGmuAoCounterHi = 0x1f881;
constexpr uint32_t kGmuAlwaysOnCounterLo = 0x1f888;
constexpr uint32_t kGmuAlwaysOnCounterHi = 0x1f889;
constexpr uint32_t kGmuPwrColKeepalive = 0x1f8c3;
constexpr uint32_t kGmuSptpracPwrClkStatus = 0x1f8d0;
constexpr uint32_t kGmuRpmhPowerState = 0x1f8ec;
constexpr uint32_t kGmuCxFalIntf = 0x1f8f0;
constexpr uint32_t kGmuCxFalNextIntf = 0x1f8f1;
constexpr uint32_t kGmuHfiCtrlStatus = 0x1f980;
constexpr uint32_t kGmuHfiQtblInfo = 0x1f984;
constexpr uint32_t kGmuHfiQtblAddr = 0x1f985;
constexpr uint32_t kGmuHfiCtrlInit = 0x1f986;
constexpr uint32_t kGmuGmu2HostIntrClr = 0x1f991;
constexpr uint32_t kGmuGmu2HostIntrInfo = 0x1f992;
constexpr uint32_t kGmuGmu2HostIntrMask = 0x1f993;
constexpr uint32_t kGmuHost2GmuIntrSet = 0x1f994;
constexpr uint32_t kGmuGeneral8 = 0x1f9cd;  // log buffer address and size
constexpr uint32_t kGmuGeneral9 = 0x1f9ce;  // log write index
constexpr uint32_t kGmuGeneral10 = 0x1f9cf; // chip id in the GMU layout
constexpr uint32_t kGmuAoHostInterruptClr = 0x23b04;
constexpr uint32_t kGmuAoHostInterruptStatus = 0x23b05;
constexpr uint32_t kGmuAoHostInterruptMask = 0x23b06;
constexpr uint32_t kGmuRscControlReq = 0x23b07;
constexpr uint32_t kGmuRscControlAck = 0x23b08;
constexpr uint32_t kGmuAoGpuCxBusyStatus = 0x23b0c;
constexpr uint32_t kGmuAoGpuCxBusyStatus2 = 0x23b0d;
constexpr uint32_t kGmuAoGpuCxBusyMask = 0x23b0e;
constexpr uint32_t kGmuAoAhbFenceCtrl = 0x23b10;
constexpr uint32_t kGmuAhbFenceRange0 = 0x23b11;
constexpr uint32_t kGmuAhbFenceStatus = 0x23b13;
constexpr uint32_t kGmuAhbFenceStatusClr = 0x23b14;

constexpr uint32_t kGmu2HostMsgq = 1u << 0;
constexpr uint32_t kGmu2HostCm3Fault = 1u << 23;
constexpr uint32_t kAoIntWdogBite = 1u << 0;
constexpr uint32_t kAoIntFenceErr = 1u << 3;
constexpr uint32_t kAoIntHostAhbBusError = 1u << 5;
constexpr uint32_t kGxHmGdscPowerOff = 1u << 0;
constexpr uint32_t kGxHmClkOff = 1u << 1;
constexpr uint32_t kCxBusyGpuBusyIgnAhb = 1u << 23;

// RSCC (offsets in the DT "rscc" region)
constexpr uint32_t kRscStatus0Drv0 = 0x0004;
constexpr uint32_t kRscPdcSeqStartAddr = 0x0008;
constexpr uint32_t kRscPdcMatchValueLo = 0x0009;
constexpr uint32_t kRscPdcMatchValueHi = 0x000a;
constexpr uint32_t kRscPdcSlaveIdDrv0 = 0x000b;
constexpr uint32_t kRscHiddenTcsCmd0Addr = 0x000d;
constexpr uint32_t kRscHiddenTcsCmd0Data = 0x000e;
constexpr uint32_t kRscOverrideStartAddr = 0x0100;
constexpr uint32_t kRscSeqBusyDrv0 = 0x0101;
constexpr uint32_t kRscSeqMem0Drv0A730 = 0x0180;
constexpr uint32_t kRscSeqMem0Drv0A740 = 0x0154; // moved on the a740 family
constexpr uint32_t kRscTcs0Drv0Status = 0x0346; // + 4 on the a740 family, TCS n at + n * 0xa8

// PDC (offsets in the DT "gmu_pdc" region)
constexpr uint32_t kPdcGpuEnablePdc = 0x1140;
constexpr uint32_t kPdcGpuSeqStartAddr = 0x1148;

// CX_MISC (offsets in the DT "cx_mem" region)
constexpr uint32_t kCxMiscTcmRetCntl = 0x0039;
constexpr uint32_t kCxMiscSwFuseValue = 0x0400;
constexpr uint32_t kFuseFastblend = 1u << 0;
constexpr uint32_t kFuseLpac = 1u << 1;
constexpr uint32_t kFuseRaytracing = 1u << 2;

// Shader processor, compute stage (a6xx.xml, A7XX variants)
constexpr uint32_t kSpCsCntl0 = 0xa9b0;
constexpr uint32_t kSpCsCntl1 = 0xa9b1;
constexpr uint32_t kSpCsProgramCounterOffset = 0xa9b3;
constexpr uint32_t kSpCsBase = 0xa9b4; // 64 bit
constexpr uint32_t kSpCsPvtMemParam = 0xa9b6;
constexpr uint32_t kSpCsPvtMemBase = 0xa9b7; // 64 bit
constexpr uint32_t kSpCsPvtMemSize = 0xa9b9;
constexpr uint32_t kSpCsConfig = 0xa9bb;
constexpr uint32_t kSpCsInstrSize = 0xa9bc;
constexpr uint32_t kSpCsPvtMemStackOffset = 0xa9bd;
constexpr uint32_t kSpCsHysteresis = 0xa9be;
constexpr uint32_t kSpCsWieCntl0 = 0xa9c2;
constexpr uint32_t kSpCsWieCntl1 = 0xa9c3;
constexpr uint32_t kSpCsVgsCntl = 0xa9c5;
constexpr uint32_t kSpPsWaveCntl = 0xa9c6;
constexpr uint32_t kSpCsConstConfig = 0xa9cd;
constexpr uint32_t kSpCsNdrange0 = 0xa9d4; // _0.._6 consecutive
constexpr uint32_t kSpCsWgeCntl = 0xa9db;
constexpr uint32_t kSpCsKernelGroupX = 0xa9dc; // Y, Z follow
constexpr uint32_t kSpCsNdrange7 = 0xa9df;
constexpr uint32_t kSpCsBindlessBase = 0xa9e8; // 8 x 64 bit
constexpr uint32_t kSpCsBindlessBases = 8;
constexpr uint32_t kSpUpdateCntl = 0xab1f;
constexpr uint32_t kSpPsInstrSize = 0xab05;
constexpr uint32_t kTpl1CsBorderColorBase = 0xb180; // 64 bit
constexpr uint32_t kTpl1GfxBorderColorBase = 0xb302;

// SP_xS_CNTL_0
constexpr uint32_t kXsCntl0HalfRegShift = 1;    // 6 bits
constexpr uint32_t kXsCntl0FullRegShift = 7;    // 6 bits
constexpr uint32_t kXsCntl0BranchStackShift = 13; // 7 bits
constexpr uint32_t kCsCntl0Thread128 = 1u << 20;
constexpr uint32_t kCsCntl0EarlyPreamble = 1u << 23;
constexpr uint32_t kXsCntl0MergedRegs = 1u << 31;
// SP_CS_CNTL_1
constexpr uint32_t kCsCntl1ConstRamModeShift = 5; // CONSTLEN_128/192/256/512
// SP_xS_CONST_CONFIG: CONSTLEN in vec4 units shifted right by 2
constexpr uint32_t kConstConfigEnabled = 1u << 8;
// SP_xS_CONFIG
constexpr uint32_t kXsConfigBindlessTex = 1u << 0;
constexpr uint32_t kXsConfigBindlessSamp = 1u << 1;
constexpr uint32_t kXsConfigBindlessUav = 1u << 2;
constexpr uint32_t kXsConfigBindlessUbo = 1u << 3;
constexpr uint32_t kXsConfigEnabled = 1u << 8;
constexpr uint32_t kXsConfigNtexShift = 9, kXsConfigNsampShift = 17, kXsConfigNuavShift = 22;
// SP_CS_WIE_CNTL_1
constexpr uint32_t kWieCntl1Thread128 = 1u << 8;
constexpr uint32_t kWieCntl1RastOrderTiled = 1u << 15;
// SP_CS_WGE_CNTL
constexpr uint32_t kWgeCntlThread128 = 1u << 9;
constexpr uint32_t kWgeCntlZFirst = 1u << 11;
constexpr uint32_t kWgeCntlTileWShift = 20, kWgeCntlTileHShift = 26;
// SP_UPDATE_CNTL: per stage state, compute and graphics UAVs, bindless bases
constexpr uint32_t kUpdateAllStages = 0xffu;
constexpr uint32_t kUpdateCsBindlessShift = 9;
// Bindless base descriptor: DESC_SIZE in bits 0..1
constexpr uint32_t kBindlessDesc64B = 3;
// Register id fields that name no register (ir3 regid(63, 0))
constexpr uint32_t kInvalidRegId = 0xfc;

// Render targets and the sysmem pass (a6xx.xml, A7XX variants)
constexpr uint32_t kGrasClArraySize = 0x8004;
constexpr uint32_t kGrasLrzCbCntl = 0x8007;
constexpr uint32_t kGrasSuDepthBufferInfo = 0x8098;
constexpr uint32_t kGrasScBinCntl = 0x80a1;
constexpr uint32_t kGrasScRasMsaaCntl = 0x80a2;
constexpr uint32_t kGrasScDestMsaaCntl = 0x80a3;
constexpr uint32_t kGrasScWindowScissorTl = 0x80f0;
constexpr uint32_t kGrasScWindowScissorBr = 0x80f1;
constexpr uint32_t kGrasLrzMrtBufferInfo0 = 0x8102;
constexpr uint32_t kGrasModeCntl = 0x8110;
constexpr uint32_t kGrasSuRenderCntl = 0x8116;
constexpr uint32_t kGrasA2dScissorTl = 0x840a;
constexpr uint32_t kGrasA2dScissorBr = 0x840b;
constexpr uint32_t kRbCntl = 0x8800;
constexpr uint32_t kRbRenderCntl = 0x8801;
constexpr uint32_t kRbRasMsaaCntl = 0x8802;
constexpr uint32_t kRbDestMsaaCntl = 0x8803;
constexpr uint32_t kRbSrgbCntl = 0x880f;
constexpr uint32_t kRbBufferCntl = 0x8812;
constexpr uint32_t kRbMrt = 0x8820; // 8 targets, stride 8
constexpr uint32_t kRbMrtStride = 8;
constexpr uint32_t kRbMrtControl = 0, kRbMrtBlendControl = 1, kRbMrtBufInfo = 2, kRbMrtPitch = 3, kRbMrtArrayPitch = 4,
                   kRbMrtBase = 5, kRbMrtBaseGmem = 7;
constexpr uint32_t kRbDepthBufferInfo = 0x8872;
constexpr uint32_t kRbDepthBufferPitch = 0x8873;
constexpr uint32_t kRbDepthBufferArrayPitch = 0x8874;
constexpr uint32_t kRbDepthBufferBase = 0x8875; // 64 bit
constexpr uint32_t kRbDepthGmemBase = 0x8877;
constexpr uint32_t kRbStencilBufferInfo = 0x8881;
constexpr uint32_t kRbStencilBufferPitch = 0x8882;
constexpr uint32_t kRbStencilBufferArrayPitch = 0x8883;
constexpr uint32_t kRbStencilBufferBase = 0x8884; // 64 bit
constexpr uint32_t kRbStencilGmemBase = 0x8886;
constexpr uint32_t kRbWindowOffset = 0x8890;
constexpr uint32_t kRbResolveCntl3 = 0x88d3;
constexpr uint32_t kRbResolveWindowOffset = 0x88d4;
constexpr uint32_t kRbResolveGmemBufferInfo = 0x88d5;
constexpr uint32_t kRbClearTarget = 0x88e4;
constexpr uint32_t kRbCcuCacheCntl = 0x88e5;
constexpr uint32_t kRbDepthFlagBufferBase = 0x8900; // 64 bit
constexpr uint32_t kRbDepthFlagBufferPitch = 0x8902;
constexpr uint32_t kRbColorFlagBuffer = 0x8903; // 8 targets, stride 3: address (64 bit), pitch
constexpr uint32_t kRbColorFlagBufferStride = 3;
constexpr uint32_t kVpcSoOverride = 0x9306;
constexpr uint32_t kVpcAttrBufGmemSize = 0x9308;
constexpr uint32_t kVpcAttrBufGmemBase = 0x9309;
constexpr uint32_t kPcAttrBufGmemSize = 0x9b09;
constexpr uint32_t kVfdRenderMode = 0xa007;
constexpr uint32_t kSpSrgbCntl = 0xa98a;
constexpr uint32_t kSpPsMrt = 0xa996; // 8 targets
constexpr uint32_t kSpWindowOffset = 0xab21;
constexpr uint32_t kTpl1A2dWindowOffset = 0xb2d1;
constexpr uint32_t kTpl1RasMsaaCntl = 0xb300;
constexpr uint32_t kTpl1DestMsaaCntl = 0xb301;
constexpr uint32_t kTpl1WindowOffset = 0xb307;
// RB_MRT_BUF_INFO
constexpr uint32_t kMrtBufTileShift = 8, kMrtBufLossless = 1u << 11, kMrtBufSwapShift = 13;
// SP_PS_MRT_REG
constexpr uint32_t kPsMrtSint = 1u << 8, kPsMrtUint = 1u << 9;
// RB_DEPTH_BUFFER_INFO: DEPTH6 format in bits 0..2
constexpr uint32_t kDepth6None = 0, kDepth6_16 = 1, kDepth6_24_8 = 2, kDepth6_32 = 4;
constexpr uint32_t kDepthBufTileShift = 5, kDepthBufLossless = 1u << 7;
// RB_STENCIL_BUFFER_INFO
constexpr uint32_t kStencilBufSeparate = 1u << 0, kStencilBufTileShift = 2;
// RB_*_FLAG_BUFFER_PITCH: pitch in 64 byte units, array pitch in bits 11 and up
constexpr uint32_t kFlagArrayPitchShift = 11;
// a3xx_msaa_samples in bits 0..1, *_DEST_MSAA_CNTL MSAA_DISABLE
constexpr uint32_t kMsaaDisable = 1u << 2;
constexpr uint32_t kResolveGmemSamplesShift = 3;
// GRAS_SC_BIN_CNTL / RB_CNTL: LRZ_FEEDBACK_ZMODE_MASK
constexpr uint32_t kBinCntlLrzFeedbackShift = 24;
// RB_BUFFER_CNTL: depth, stencil and the 8 colour targets in system memory
constexpr uint32_t kBufferCntlAllSysmem = 0x3ff;
// RB_CCU_CACHE_CNTL: GMEM offset bits 12..20 of depth in bits 12..20 and of colour in 23..31, bit 21 in 0 and 2
constexpr uint32_t kCcuDepthOffsetHiShift = 0, kCcuColorOffsetHiShift = 2, kCcuDepthSizeShift = 10,
                   kCcuColorSizeShift = 21, kCcuColorOffsetShift = 11;
constexpr uint32_t kCcuOffsetLowMask = 0x1ff000;

// Fixed function draw state (a6xx.xml, A7XX variants)
constexpr uint32_t kGrasClCntl = 0x8000;
constexpr uint32_t kGrasClGuardbandClipAdj = 0x8006;
constexpr uint32_t kGrasClViewport = 0x8010; // 16 viewports, stride 6: x, y, z offset and scale
constexpr uint32_t kGrasClViewportStride = 6;
constexpr uint32_t kGrasClViewportZclamp = 0x8070; // 16 viewports, stride 2: min, max
constexpr uint32_t kGrasSuCntl = 0x8090;
constexpr uint32_t kGrasSuPointMinmax = 0x8091;
constexpr uint32_t kGrasSuPointSize = 0x8092;
constexpr uint32_t kGrasSuPolyOffsetScale = 0x8095;
constexpr uint32_t kGrasSuPolyOffsetOffset = 0x8096;
constexpr uint32_t kGrasSuPolyOffsetClamp = 0x8097;
constexpr uint32_t kGrasSuDepthCntl = 0x8114;
constexpr uint32_t kGrasSuStencilCntl = 0x8115;
constexpr uint32_t kGrasScScreenScissor = 0x80b0;   // 16 viewports, stride 2: TL, BR
constexpr uint32_t kGrasScViewportScissor = 0x80d0; // 16 viewports, stride 2: TL, BR
constexpr uint32_t kRbDitherCntl = 0x880e;
constexpr uint32_t kRbBlendConstant = 0x8860; // red, green, blue, alpha as fp32
constexpr uint32_t kRbAlphaTestCntl = 0x8864;
constexpr uint32_t kRbBlendCntl = 0x8865;
constexpr uint32_t kRbDepthCntl = 0x8871;
constexpr uint32_t kRbDepthBoundMin = 0x8878;
constexpr uint32_t kRbDepthBoundMax = 0x8879;
constexpr uint32_t kRbStencilCntl = 0x8880;
constexpr uint32_t kRbStencilRefCntl = 0x8887;
constexpr uint32_t kRbStencilMask = 0x8888;
constexpr uint32_t kRbStencilWriteMask = 0x8889;
constexpr uint32_t kRbViewportZclampMin = 0x88c0;
constexpr uint32_t kRbViewportZclampMax = 0x88c1;
constexpr uint32_t kVpcRastStreamCntl = 0x9107;
constexpr uint32_t kVpcRastCntl = 0x9108;
constexpr uint32_t kVpcPcCntl = 0x9109;
constexpr uint32_t kVpcPsRastCntl = 0x9307;
constexpr uint32_t kPcDgenRastCntl = 0x9809;
constexpr uint32_t kPcCntl = 0x9b00;
constexpr uint32_t kSpBlendCntl = 0xa989;
// GRAS_CL_CNTL
constexpr uint32_t kClZnearClipDisable = 1u << 1, kClZfarClipDisable = 1u << 2, kClZClampEnable = 1u << 5,
                   kClZeroGbScaleZ = 1u << 6, kClVpClipCodeIgnore = 1u << 7;
// GRAS_SU_CNTL: LINEHALFWIDTH in bits 3..10, 2 fraction bits
constexpr uint32_t kSuCullFront = 1u << 0, kSuCullBack = 1u << 1, kSuFrontCw = 1u << 2, kSuLineHalfWidthShift = 3,
                   kSuPolyOffset = 1u << 11, kSuLineModeRect = 1u << 13;
// PC_CNTL, VPC_PC_CNTL
constexpr uint32_t kPcPrimitiveRestart = 1u << 0, kPcProvokingVtxLast = 1u << 1;
// a6xx_polygon_mode
constexpr uint32_t kPolyPoints = 1, kPolyLines = 2, kPolyTriangles = 3;
// VPC_RAST_STREAM_CNTL
constexpr uint32_t kRastStreamDiscard = 1u << 2;
// RB_DEPTH_CNTL
constexpr uint32_t kDepthTest = 1u << 0, kDepthWrite = 1u << 1, kDepthFuncShift = 2, kDepthClamp = 1u << 5,
                   kDepthRead = 1u << 6, kDepthBounds = 1u << 7;
// RB_STENCIL_CNTL: front func/fail/zpass/zfail at 8/11/14/17, back at 20/23/26/29
constexpr uint32_t kStencilEnable = 1u << 0, kStencilEnableBf = 1u << 1, kStencilRead = 1u << 2;
// RB_MRT_CONTROL
constexpr uint32_t kMrtColorBlend = 1u << 0, kMrtAlphaBlend = 1u << 1, kMrtRop = 1u << 2, kMrtRopShift = 3,
                   kMrtComponentShift = 7;
// RB_BLEND_CNTL and SP_BLEND_CNTL: per target masks in bits 0..7
constexpr uint32_t kBlendIndependent = 1u << 8, kBlendDualColor = 1u << 9, kBlendAlphaToCoverage = 1u << 10,
                   kBlendAlphaToOne = 1u << 11, kBlendSampleMaskShift = 16;

// Vertex fetch and draw parameters
constexpr uint32_t kPcRestartIndex = 0x9803;
constexpr uint32_t kVfdCntl0 = 0xa000;
constexpr uint32_t kVfdIndexOffset = 0xa00e;
constexpr uint32_t kVfdInstanceStartOffset = 0xa00f;
constexpr uint32_t kVfdVertexBuffer = 0xa010; // 32 buffers, stride 4: base (64 bit), size, stride
constexpr uint32_t kVfdFetchInstr = 0xa090;   // 32 attributes, stride 2: instruction, step rate
constexpr uint32_t kVfdDestCntl = 0xa0d0;     // 32 attributes
constexpr uint32_t kVfdMaxBuffers = 32, kVfdMaxAttribs = 32;
// VFD_FETCH_INSTR_INSTR
constexpr uint32_t kFetchOffsetShift = 5, kFetchInstanced = 1u << 17, kFetchFormatShift = 20, kFetchSwapShift = 28,
                   kFetchUnk30 = 1u << 30, kFetchFloat = 1u << 31;

// 2D engine (A2D): clears and copies
constexpr uint32_t kGrasA2dBltCntl = 0x8400;
constexpr uint32_t kGrasA2dSrcXmin = 0x8401; // with XMAX, YMIN, YMAX: coordinates in bits 8..24
constexpr uint32_t kGrasA2dDestTl = 0x8405;
constexpr uint32_t kGrasA2dDestBr = 0x8406;
constexpr uint32_t kRbA2dBltCntl = 0x8c00;
constexpr uint32_t kRbA2dPixelCntl = 0x8c01;
constexpr uint32_t kRbA2dDestBufferInfo = 0x8c17;
constexpr uint32_t kRbA2dDestBufferBase = 0x8c18; // 64 bit
constexpr uint32_t kRbA2dDestBufferPitch = 0x8c1a;
constexpr uint32_t kRbA2dDestFlagBufferBase = 0x8c20; // 64 bit
constexpr uint32_t kRbA2dDestFlagBufferPitch = 0x8c22;
constexpr uint32_t kRbA2dClearColor = 0x8c2c; // 4 dwords
constexpr uint32_t kSpA2dOutputInfo = 0xa9bf;
constexpr uint32_t kTpl1A2dSrcTextureInfo = 0xb2c0;
constexpr uint32_t kTpl1A2dSrcTextureSize = 0xb2c1;
constexpr uint32_t kTpl1A2dSrcTextureBase = 0xb2c2; // 64 bit
constexpr uint32_t kTpl1A2dSrcTexturePitch = 0xb2c4;
constexpr uint32_t kTpl1A2dSrcTextureFlagBase = 0xb2ca; // 64 bit
constexpr uint32_t kTpl1A2dSrcTextureFlagPitch = 0xb2cc;
constexpr uint32_t kTpl1A2dBltCntl = 0xb2d2;
// RB/GRAS_A2D_BLT_CNTL
constexpr uint32_t kA2dSolidColor = 1u << 7, kA2dFormatShift = 8, kA2dMaskShift = 20, kA2dIfmtShift = 24;
constexpr uint32_t kA2dSrcYuv = 1u << 19; // a6xx.xml: required when blitting D24S8
// adreno_2d_ifmt
constexpr uint32_t kR2dUnorm8 = 0, kR2dUnorm8Srgb = 1, kR2dFloat16 = 3, kR2dFloat32 = 4, kR2dInt8 = 5, kR2dInt16 = 6,
                   kR2dInt32 = 7;
// SP_A2D_OUTPUT_INFO
constexpr uint32_t kA2dOutIfmtTypeShift = 1, kA2dOutFormatShift = 3, kA2dOutSrgb = 1u << 11, kA2dOutMaskShift = 12;
constexpr uint32_t kA2dOutFloat = 0, kA2dOutSint = 1, kA2dOutUint = 2;
// TPL1_A2D_BLT_CNTL TYPE (a6xx_tex_type) in bits 29..31
constexpr uint32_t kA2dTex2d = 1u << 29;
// A2D source and destination buffer info
constexpr uint32_t kA2dBufTileShift = 8, kA2dBufSwapShift = 10, kA2dBufFlags = 1u << 12, kA2dBufSrgb = 1u << 13;
constexpr uint32_t kA2dSrcUnk20 = 1u << 20, kA2dSrcUnk22 = 1u << 22, kA2dSrcSamplesShift = 14, kA2dSrcFilter = 1u << 16,
                   kA2dSrcSamplesAverage = 1u << 18;
// TPL1_A2D_SRC_TEXTURE_PITCH: bytes in bits 3..23; bits 3..9 must be zero for 2D sources (a6xx.xml)
constexpr uint32_t kA2dSrcPitchShift = 3, kA2dSrcPitchAlign = 128;
// RB/GRAS_A2D_BLT_CNTL ROTATE (a6xx_rotation) and SCISSOR
constexpr uint32_t kA2dRotate0 = 0, kA2dRotate180 = 2, kA2dHflip = 4, kA2dVflip = 5, kA2dScissor = 1u << 16;
constexpr uint32_t kA2dOutHalf = 1u << 0;
// RB_A2D_PIXEL_CNTL
constexpr uint32_t kA2dPixelBlend = 1, kA2dColorSrcShift = 6, kA2dColorDstShift = 14, kA2dAlphaSrcShift = 19,
                   kA2dAlphaDstShift = 27;

// Graphics shader stages (a6xx.xml); VS registers, the other geometry stages are not used yet
constexpr uint32_t kSpVsCntl0 = 0xa800;
constexpr uint32_t kSpVsOutputCntl = 0xa802;
constexpr uint32_t kSpVsOutput = 0xa803;  // 16: two outputs each (regid 0-7, mask 8-11; regid 16-23, mask 24-27)
constexpr uint32_t kSpVsVpcDest = 0xa813; // 8: four locations each
constexpr uint32_t kSpVsProgramCounterOffset = 0xa81b;
constexpr uint32_t kSpVsBase = 0xa81c;
constexpr uint32_t kSpVsPvtMemParam = 0xa81e;
constexpr uint32_t kSpVsPvtMemBase = 0xa81f;
constexpr uint32_t kSpVsPvtMemSize = 0xa821;
constexpr uint32_t kSpVsConfig = 0xa823;
constexpr uint32_t kSpVsInstrSize = 0xa824;
constexpr uint32_t kSpVsPvtMemStackOffset = 0xa825;
constexpr uint32_t kSpVsConstConfig = 0xa827;
constexpr uint32_t kSpVsVgsCntl = 0xa82d;
constexpr uint32_t kSpHsConfig = 0xa83b, kSpHsConstConfig = 0xa83f;
constexpr uint32_t kSpDsConfig = 0xa863, kSpDsConstConfig = 0xa867;
constexpr uint32_t kSpGsConfig = 0xa894, kSpGsConstConfig = 0xa898;
constexpr uint32_t kVsCntl0MergedRegs = 1u << 20, kVsCntl0EarlyPreamble = 1u << 21;
constexpr uint32_t kSpPsCntl0 = 0xa980;
constexpr uint32_t kSpPsProgramCounterOffset = 0xa982;
constexpr uint32_t kSpPsBase = 0xa983;
constexpr uint32_t kSpPsPvtMemParam = 0xa985;
constexpr uint32_t kSpPsPvtMemBase = 0xa986;
constexpr uint32_t kSpPsPvtMemSize = 0xa988;
constexpr uint32_t kSpPsOutputMask = 0xa98b;
constexpr uint32_t kSpPsOutputCntl = 0xa98c; // depth regid 8-15, sample mask 16-23, stencil ref 24-31
constexpr uint32_t kSpPsMrtCntl = 0xa98d;
constexpr uint32_t kSpPsOutput = 0xa98e; // 8: regid 0-7, half bit 8
constexpr uint32_t kSpPsInitialTexLoadCntl = 0xa99e;
constexpr uint32_t kSpPsPvtMemStackOffset = 0xa9a9;
constexpr uint32_t kSpRenderCntl = 0xa9aa;
constexpr uint32_t kSpPsCntl1 = 0xa9ae;
constexpr uint32_t kSpLbParamLimit = 0xa9c7;
constexpr uint32_t kSpRegProgId0 = 0xa9c8; // 4
constexpr uint32_t kSpPsVgsCntl = 0xaa01;
constexpr uint32_t kSpPsOutputConstCntl = 0xaa02, kSpPsOutputConstMask = 0xaa03;
constexpr uint32_t kSpPsConstConfig = 0xab03, kSpPsConfig = 0xab04;
constexpr uint32_t kSpGfxUsize = 0xab20;
constexpr uint32_t kPsCntl0Thread128 = 1u << 20, kPsCntl0Varying = 1u << 22, kPsCntl0LodPixMask = 1u << 23,
                   kPsCntl0InOutRegOverlap = 1u << 24, kPsCntl0PixLod = 1u << 26, kPsCntl0EarlyPreamble = 1u << 28;
constexpr uint32_t kPsCntl1DeferWaveAllocDis = 1u << 8, kPsCntl1EvictBufMode1 = 1u << 9;
constexpr uint32_t kTexLoadCntlIjWriteDisable = 1u << 3, kTexLoadCntlConstSlotShift = 6,
                   kTexLoadCntlCoordSlotShift = 16;
constexpr uint32_t kPsWaveCntlVaryings = 1u << 1;
// Interpolation, varyings and position
constexpr uint32_t kGrasClVsClipCullDistance = 0x8001;
constexpr uint32_t kGrasClInterpCntl = 0x8005;
constexpr uint32_t kGrasSuVsSivCntl = 0x809b;
constexpr uint32_t kGrasLrzPsInputCntl = 0x8101, kGrasLrzPsSamplefreqCntl = 0x8109;
constexpr uint32_t kRbInterpCntl = 0x8809, kRbPsInputCntl = 0x880a, kRbPsOutputCntl = 0x880b, kRbPsMrtCntl = 0x880c,
                   kRbPsOutputMask = 0x880d, kRbPsSamplefreqCntl = 0x8810;
constexpr uint32_t kVpcVsClipCullCntl = 0x9101, kVpcVsSivCntl = 0x9104;
constexpr uint32_t kVpcVaryingInterpMode = 0x9200;  // 8, 2 bits per component location
constexpr uint32_t kVpcVaryingReplaceMode = 0x9208; // 8, 2 bits per component location
constexpr uint32_t kVpcVaryingLmTransferCntl = 0x9212; // 4, one disable bit per component location
constexpr uint32_t kVpcVsCntl = 0x9301, kVpcPsCntl = 0x9304;
constexpr uint32_t kVpcVsClipCullCntlV2 = 0x9311, kVpcVsSivCntlV2 = 0x9314;
constexpr uint32_t kPcPsCntl = 0x9806;
constexpr uint32_t kPcVsCntl = 0x9b01, kPcStereoRenderingCntl = 0x9b07;
constexpr uint32_t kVfdCntl1 = 0xa001; // to VFD_CNTL_6 at 0xa006
// a6xx_interp_cntl (GRAS_CL and RB): barycentrics and fragment coordinate components
constexpr uint32_t kIjPerspPixel = 1u << 0, kIjPerspCentroid = 1u << 1, kIjPerspSample = 1u << 2,
                   kIjLinearPixel = 1u << 3, kIjLinearCentroid = 1u << 4, kIjLinearSample = 1u << 5,
                   kInterpCoordMaskShift = 6, kGrasInterpFaceness = 1u << 10, kGrasInterpCenterRhw = 1u << 11,
                   kRbInterpEnable = 1u << 10;
constexpr uint32_t kPsInputSampleMask = 1u << 0, kPsInputFaceness = 1u << 2, kPsInputSampleId = 1u << 3,
                   kPsInputFragcoordSample = 1u << 4, kPsInputCenterRhw = 1u << 6;
constexpr uint32_t kRbPsOutputDualColor = 1u << 0, kRbPsOutputZ = 1u << 1, kRbPsOutputSampMask = 1u << 2,
                   kRbPsOutputStencilRef = 1u << 3;
constexpr uint32_t kPcVsCntlPsize = 1u << 8, kPcVsCntlLayer = 1u << 9, kPcVsCntlView = 1u << 10,
                   kPcVsCntlClipShift = 16;
// a6xx_varying_interp_mode and a6xx_varying_ps_repl_mode
constexpr uint32_t kInterpFlat = 1, kInterpZero = 2, kInterpOne = 3;
constexpr uint32_t kReplS = 1, kReplT = 2, kReplOneMinusT = 3;

// Static non-context registers of static_regs.cc (offsets: freedreno a6xx.xml; most are undocumented)
constexpr uint32_t kSpUnknown0ce2 = 0x0ce2; // three 64 bit registers up to 0x0ce7
constexpr uint32_t kUcheUnknown0e10 = 0x0e10, kUcheUnknown0e11 = 0x0e11, kUcheUnknown0e12 = 0x0e12;
constexpr uint32_t kGrasRotationCntl = 0x80a7, kGrasDbgEcoCntl = 0x8600;
constexpr uint32_t kRbLrzCntl2 = 0x8899, kRbRbpCntl = 0x8e01, kRbDbgEcoCntl = 0x8e04, kRbCcuDbgEcoCntl = 0x8e06;
constexpr uint32_t kRbUnknown8e79 = 0x8e79;
constexpr uint32_t kVpcDbgEcoCntl = 0x9600, kVpcFlatshadeModeCntl = 0x960a;
constexpr uint32_t kPcModeCntl = 0x9804, kPcDbgEcoCntl = 0x9e00, kPcUnknown9e24 = 0x9e24;
constexpr uint32_t kVfdDbgEcoCntl = 0xa600;
constexpr uint32_t kSpUnknownAb01 = 0xab01, kSpHlsqModeCntl = 0xab02, kSpUnknownAb22 = 0xab22;
constexpr uint32_t kSpDbgEcoCntl = 0xae00, kSpChickenBits = 0xae03, kSpIsdbCntl = 0xae06;
constexpr uint32_t kSpChickenBits1 = 0xae08, kSpChickenBits2 = 0xae09, kSpChickenBits3 = 0xae0a;
constexpr uint32_t kSpUnknownAe6a = 0xae6a, kSpHlsqTimeoutThresholdDp = 0xae6b, kSpHlsqDbgEcoCntl = 0xae6c;
constexpr uint32_t kSpHlsqDbgEcoCntl1 = 0xae73;
constexpr uint32_t kSpUnknownB310 = 0xb310, kTpl1DbgEcoCntl = 0xb600;
constexpr uint32_t kSpChickenEolmEnable = 1u << 1;           // waves unlock local memory at (eolm)
constexpr uint32_t kTpl1LinearMipFallbackInBlocks = 1u << 25; // TPL1_DBG_ECO_CNTL: the linear level threshold counts blocks
constexpr uint32_t kTpl1UbwcFlagHint = 1u << 18;             // TPL1_DBG_ECO_CNTL1

} // namespace fb::adreno::reg
