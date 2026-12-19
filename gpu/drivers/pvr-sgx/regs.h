// PowerVR SGX5xx / SGX535 hardware register and 2D/3D command definitions
// Bus- and display-agnostic; shared across Intel Poulsbo, ARM (OMAP/AM335x/Allwinner), and MIPS SoCs.
// Ported from the open-source GMA500 / SGX535 driver.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace pvr::sgx {

// --- Clock Gating, Core ID, Soft Reset ---
constexpr uint32_t kRegClkGateCtl          = 0x0000u;
constexpr uint32_t kRegClkGateStatus       = 0x0004u;
constexpr uint32_t kRegCoreId              = 0x0010u;
constexpr uint32_t kRegCoreRevision        = 0x0014u;
constexpr uint32_t kRegDesignerRevField1   = 0x0018u;
constexpr uint32_t kRegDesignerRevField2   = 0x001Cu;
constexpr uint32_t kRegSoftReset           = 0x0080u;

constexpr uint32_t kClkGateAllOn           = 0x01111111u;
constexpr uint32_t kClkGateIsp             = 0x00000010u;
constexpr uint32_t kClkGateTsp             = 0x00000100u;
constexpr uint32_t kClkGateTa              = 0x00001000u;
constexpr uint32_t kClkGateDpm             = 0x00010000u;
constexpr uint32_t kClkGateUse             = 0x00100000u;

constexpr uint32_t kResetBif               = 1u << 0;
constexpr uint32_t kResetTwod              = 1u << 1;
constexpr uint32_t kResetDpm               = 1u << 2;
constexpr uint32_t kResetTa                = 1u << 3;
constexpr uint32_t kResetUse               = 1u << 4;
constexpr uint32_t kResetIsp               = 1u << 5;
constexpr uint32_t kResetTsp               = 1u << 6;
constexpr uint32_t kResetAll               = kResetBif | kResetTwod | kResetDpm | kResetTa |
                                             kResetUse | kResetIsp | kResetTsp;

// --- Event Status / Host Enable / Host Clear ---
constexpr uint32_t kRegEventHostEnable2    = 0x0110u;
constexpr uint32_t kRegEventHostClear2     = 0x0114u;
constexpr uint32_t kRegEventStatus2        = 0x0118u;
constexpr uint32_t kRegEventStatus         = 0x012Cu;
constexpr uint32_t kRegEventHostEnable     = 0x0130u;
constexpr uint32_t kRegEventHostClear      = 0x0134u;
constexpr uint32_t kRegEventStatus3        = 0x0138u;
constexpr uint32_t kRegPdsCacheHostEnable  = 0x013Cu;
constexpr uint32_t kRegEventHostClear3     = 0x0140u;

constexpr uint32_t kEvDpm3dMemFree         = 1u << 0;
constexpr uint32_t kEvDpmOomMt             = 1u << 1;
constexpr uint32_t kEvDpmOomGbl            = 1u << 2;
constexpr uint32_t kEvDpmMemThresh         = 1u << 3;
constexpr uint32_t kEvDpmA                 = 0x00000010u;
constexpr uint32_t kEvDpmB                 = 0x00000020u;
constexpr uint32_t kEvDpmC                 = 0x00000040u;
constexpr uint32_t kEvDpmD                 = 0x00000200u;
constexpr uint32_t kEvTaTerminate          = 1u << 12;
constexpr uint32_t kEvTaFinished           = 1u << 13;
constexpr uint32_t kEvSwEvent              = 1u << 14;
constexpr uint32_t kEvEndRender            = 1u << 18;
constexpr uint32_t kEvTaLoad               = 0x00400000u;
constexpr uint32_t kEvDpmTaMemFree         = 1u << 24;
constexpr uint32_t kEvDpmOomZls            = 1u << 25;
constexpr uint32_t kEvCacheInval           = 1u << 26;
constexpr uint32_t kEvTwodComplete         = 1u << 27;
constexpr uint32_t kEvTaDpmFault           = 1u << 28;
constexpr uint32_t kEvMasterInterrupt      = 1u << 31;
constexpr uint32_t kEvOomMask              = kEvDpmOomMt | kEvDpmOomGbl | kEvDpmMemThresh;
constexpr uint32_t kEvOomHard              = kEvDpmOomMt | kEvDpmOomGbl;

constexpr uint32_t kEv2BifRequesterFault   = 1u << 4;

// --- Tiler (TA) Registers ---
constexpr uint32_t kRegTaKick              = 0x0200u;
constexpr uint32_t kRegTaMtileX            = 0x0208u;
constexpr uint32_t kRegTaMtileY            = 0x020Cu;
constexpr uint32_t kRegTaMtileSize         = 0x0210u;
constexpr uint32_t kRegTaMtileStride       = 0x0214u;
constexpr uint32_t kRegTaRegionBase        = 0x021Cu;
constexpr uint32_t kRegTaParamBase         = 0x0220u;
constexpr uint32_t kRegTaStart             = 0x0224u;
constexpr uint32_t kRegTaZlsBase           = 0x0234u;
constexpr uint32_t kRegTaPixelExtent       = 0x0248u;
constexpr uint32_t kRegTaCtrl2             = 0x024Cu;
constexpr uint32_t kRegTaState             = 0x0274u;

// --- 3D / ISP Registers ---
constexpr uint32_t kReg3dStatus            = 0x0404u;
constexpr uint32_t kReg3dParamBase         = 0x0408u;
constexpr uint32_t kRegIspCtrl             = 0x0414u;
constexpr uint32_t kReg3dKick              = 0x0428u;
constexpr uint32_t kReg3dCtrl              = 0x043Cu;
constexpr uint32_t kRegIspZlsCtl           = 0x0480u;
constexpr uint32_t kRegIspVistestCtrl      = 0x0494u; // EUR_CR_ISP_VISTEST_CTRL (CLEAR0..CLEAR7)
constexpr uint32_t kRegIspVistestVisible0  = 0x0498u; // EUR_CR_ISP_VISTEST_VISIBLE0..7 (4 bytes apart)
constexpr uint32_t kIspVistestRegs         = 8u;
constexpr uint32_t kIspVistestClearAll     = 0x000000FFu;

// --- DPM (Dynamic Parameter Manager) Registers ---
constexpr uint32_t kRegDpmRasterBase       = 0x0600u;
constexpr uint32_t kRegDpmHostdBase        = 0x0608u;
constexpr uint32_t kRegDpmHostaBase        = 0x0610u;
constexpr uint32_t kRegDpmTaBase           = 0x0618u;
constexpr uint32_t kRegDpmTaLocalA         = 0x0620u;
constexpr uint32_t kRegDpmTaLocalB         = 0x0624u;
constexpr uint32_t kRegDpmTaLocalC         = 0x0628u;
constexpr uint32_t kRegDpmPageTable        = 0x062Cu;
constexpr uint32_t kRegDpmAllocMode        = 0x0630u; // EUR_CR_DPM_STATE_CONTEXT_ID
constexpr uint32_t kRegDpmStateTable       = 0x0634u;
constexpr uint32_t kRegDpmTaGlobal         = 0x0638u;
constexpr uint32_t kRegDpmContext          = 0x063Cu;
constexpr uint32_t kRegDpmTaTail2          = 0x0648u;
constexpr uint32_t kRegDpmRasterTail       = 0x064Cu;
constexpr uint32_t kRegDpmHostdTail        = 0x0650u;
constexpr uint32_t kRegDpmHostaTail        = 0x0654u;
constexpr uint32_t kRegDpmPartial          = 0x0658u;
constexpr uint32_t kRegDpmZlsEnable        = 0x065Cu;
constexpr uint32_t kRegDpmRasterGlobal     = 0x0660u;
constexpr uint32_t kRegDpmTaTail           = 0x0668u;
constexpr uint32_t kRegDpmLoadRaster       = 0x0680u;
constexpr uint32_t kRegDpmLoadTa           = 0x0684u;
constexpr uint32_t kRegDpmLoadHosta        = 0x0688u;
constexpr uint32_t kRegDpmLoadHostd        = 0x0690u;
constexpr uint32_t kRegDpmRequest          = 0x0694u;
constexpr uint32_t kRegDpmRequest2         = 0x0698u;
constexpr uint32_t kRegDpmMode             = 0x069Cu;
constexpr uint32_t kRegDpmLoadKick         = 0x06A8u;
constexpr uint32_t kRegDpmStatus           = 0x0720u;
constexpr uint32_t kRegDpmFree             = 0x0724u;

// --- USSE & PDS Registers ---
constexpr uint32_t kRegCacheCtrl           = 0x0804u;
constexpr uint32_t kRegUseCtrl             = 0x0A00u;
constexpr uint32_t kRegPdsCtrl             = 0x0A08u;
constexpr uint32_t kRegUseCodeBase0        = 0x0A0Cu;
constexpr uint32_t kUseCodeBaseCount       = 16u;
constexpr uint32_t kUseDmVertex            = 0u;
constexpr uint32_t kUseDmPixel             = 1u;
constexpr uint32_t kUseBaseDmShift         = 25u;
constexpr uint32_t kRegEventPdsEnable      = 0x0A58u;
constexpr uint32_t kRegDmsCtrl             = 0x0A74u;
constexpr uint32_t kRegDmsAge              = 0x0A78u;
constexpr uint32_t kRegUseG0               = 0x0A7Cu;
constexpr uint32_t kRegUseG1               = 0x0A80u;
constexpr uint32_t kRegUseTmpreg           = 0x0AACu;
constexpr uint32_t kRegPdsExecBase         = 0x0AB8u;
constexpr uint32_t kRegPds                 = 0x0ABCu;
constexpr uint32_t kPdsDoutTimeoutDisable  = 0x40u;
constexpr uint32_t kRegEventKicker         = 0x0AC4u;
constexpr uint32_t kRegEventKick           = 0x0AC8u;
constexpr uint32_t kRegPdsInv1             = 0x0AD4u;
constexpr uint32_t kRegPdsInvCsc           = 0x0AE0u;
constexpr uint32_t kRegPdsPcBase           = 0x0B2Cu;

// --- BIF (Bus Interface / MMU) Registers ---
constexpr uint32_t kRegBifCtrl             = 0x0C00u;
constexpr uint32_t kRegBifIntStat          = 0x0C04u;
constexpr uint32_t kRegBifFault            = 0x0C08u;
constexpr uint32_t kRegBifDirListBase1     = 0x0C38u;
constexpr uint32_t kRegBifBank0            = 0x0C78u;
constexpr uint32_t kRegBifBank1            = 0x0C7Cu;
constexpr uint32_t kRegBifDirListBase0     = 0x0C84u;
constexpr uint32_t kRegBifTwodReqBase      = 0x0C88u;
constexpr uint32_t kRegBifTaReqBase        = 0x0C90u;
constexpr uint32_t kRegBifMemArbConfig     = 0x0CA0u;
constexpr uint32_t kRegBifMemReqStat       = 0x0CA8u;
constexpr uint32_t kRegBif3dReqBase        = 0x0CACu;
constexpr uint32_t kRegBifZlsReqBase       = 0x0CB0u;
constexpr uint32_t kRegBifBankStatus       = 0x0CB4u;

constexpr uint32_t kBifCtrlPause           = 1u << 1;
constexpr uint32_t kBifCtrlFlush           = 1u << 2;
constexpr uint32_t kBifCtrlInvalDc         = 1u << 3;
constexpr uint32_t kBifCtrlClearFault      = 1u << 4;
constexpr uint32_t kBifMmuErMask           = 0x0001FF00u; // Inverted: clear to enable MMU per requestor
constexpr uint32_t kBifMemReqReadsMask     = 0x000000FFu;

// --- 2D Blitter Registers & Block Headers ---
constexpr uint32_t kReg2dBlitStatus        = 0x0E04u;
constexpr uint32_t kReg2dSocif             = 0x0E18u;
constexpr uint32_t kReg2dSlavePort         = 0x4000u;

constexpr uint32_t k2dSocifFreeMask        = 0x000000FFu;
constexpr uint32_t k2dSocifEmpty           = 0x00000080u;
constexpr uint32_t k2dStatusBusy           = 0x01000000u;
constexpr uint32_t k2dFifoChunk            = 0x60u;

constexpr uint32_t k2dClipBh               = 0x00000000u;
constexpr uint32_t k2dPatBh                = 0x10000000u;
constexpr uint32_t k2dCtrlBh               = 0x20000000u;
constexpr uint32_t k2dSrcOffBh             = 0x30000000u;
constexpr uint32_t k2dFenceBh              = 0x70000000u;
constexpr uint32_t k2dBlitBh               = 0x80000000u;
constexpr uint32_t k2dSrcSurfBh            = 0x90000000u;
constexpr uint32_t k2dDstSurfBh            = 0xA0000000u;
constexpr uint32_t k2dFlushBh              = 0xF0000000u;

constexpr uint32_t k2dSurfFormatMask       = 0x00078000u;
constexpr uint32_t k2dSurfStrideMask       = 0x00007FFFu;
constexpr uint32_t k2dAddrMask             = 0x0FFFFFFCu;
constexpr uint32_t k2dReach                = 0x10000000u; // 28-bit offset from BIF_TWOD_REQ_BASE

constexpr uint32_t k2dFmt332Rgb            = 0x00030000u;
constexpr uint32_t k2dFmt4444Argb          = 0x00038000u;
constexpr uint32_t k2dFmt555Rgb            = 0x00040000u;
constexpr uint32_t k2dFmt1555Argb          = 0x00048000u;
constexpr uint32_t k2dFmt565Rgb            = 0x00050000u;
constexpr uint32_t k2dFmt0888Argb          = 0x00058000u;
constexpr uint32_t k2dFmt8888Argb          = 0x00060000u;

constexpr uint32_t k2dCoordMax             = 0xFFFu;
constexpr uint32_t k2dRotNone              = 0u << 25;
constexpr uint32_t k2dCopyOrderTl2Br       = 0u << 23;
constexpr uint32_t k2dCopyOrderBr2Tl       = 1u << 23;
constexpr uint32_t k2dCopyOrderTr2Bl       = 2u << 23;
constexpr uint32_t k2dCopyOrderBl2Tr       = 3u << 23;
constexpr uint32_t k2dUseFill              = 0x00000000u;
constexpr uint32_t k2dRopSrcCopy           = 0xCCu;
constexpr uint32_t k2dRopPatCopy           = 0xF0u;

constexpr uint32_t twod_xy(uint32_t x, uint32_t y) {
    return ((x & k2dCoordMax) << 12) | (y & k2dCoordMax);
}
constexpr uint32_t twod_rop3(uint32_t op) {
    return ((op & 0xFFu) << 8) | (op & 0xFFu);
}
constexpr uint32_t twod_surf_word(uint32_t bh, uint32_t fmt, uint32_t stride) {
    return bh | (fmt & k2dSurfFormatMask) | (stride & k2dSurfStrideMask);
}

// --- SGX Virtual Address Windows ---
constexpr uint32_t kPdsExecVa              = 0x20000000u;
constexpr uint32_t kHeapBaseVa             = 0x20010000u; // PDS/state/control heap
constexpr uint32_t kUsseBaseVa             = 0x20800000u; // USSE shader programs
constexpr uint32_t kRastgeomBaseVa         = 0x30000000u; // Background clear/loadback geometry
constexpr uint32_t kParamBaseVa            = 0x31000000u; // DPM parameter buffer
constexpr uint32_t kVtxBaseVa              = 0x40000000u; // VDM draw records + vertices + indices
constexpr uint32_t kOomPtBaseVa            = 0x40700000u; // Private DPM OOM region table (1 page)
constexpr uint32_t kSceneBaseVa            = 0x40800000u; // Scene macrotile / region headers
constexpr uint32_t kDpmPtBaseVa            = 0x41000000u; // DPM page table
constexpr uint32_t kTwodBaseVa             = 0x7FF00000u; // 1 MiB below surface window; fence page at offset 0
constexpr uint32_t kSurfaceBaseVa          = 0x80000000u; // Linear scanout / GTT VRAM (64 MiB: 0x80000000..0x83FFFFFF)
constexpr uint32_t kTargetBaseVa           = 0x84000000u; // 3D DMA render target (16 MiB slot)
constexpr uint32_t kDepthBaseVa            = 0x85000000u; // 3D DMA depth/stencil buffer (16 MiB slot)
constexpr uint32_t kTexBaseVa              = 0x86000000u; // 3D DMA texture pool (16 MiB slot)
constexpr uint32_t kTwodFencePixelOff      = 0x800u;      // Offset inside fence page (away from 0x000)

// --- ISP ZLS Control (EUR_CR_ISP_ZLSCTL, 0x0480) ---
constexpr uint32_t kZlsSloadEn             = 0x00000002u;
constexpr uint32_t kZlsZloadEn             = 0x00000004u;
constexpr uint32_t kZlsZstoreEn            = 0x00000010u;
constexpr uint32_t kZlsForceZload          = 0x00000020u;
constexpr uint32_t kZlsForceZstore         = 0x00000040u;
constexpr uint32_t kZlsSstoreEn            = 0x00000080u;
constexpr uint32_t kZlsLoadMask            = 0x00200000u;
constexpr uint32_t kZlsStoreMask           = 0x00400000u;

// --- Scene / DPM Fire Flags & Events ---
constexpr uint32_t kEvTaSetup              = 0x00100A40u;
constexpr uint32_t kSceneFlagDirty         = 1u << 0;
constexpr uint32_t kSceneFlagComplete      = 1u << 1;
constexpr uint32_t kSceneFlagSetup         = 1u << 2;
constexpr uint32_t kSceneFlagSetupOnly     = 1u << 3;
constexpr uint32_t kFireFlagRasterDealloc  = 1u << 0;
constexpr uint32_t kFireFlagXhwOom         = 1u << 24;
constexpr uint32_t kSceneEngineTa          = 0u;
constexpr uint32_t kSceneEngineRaster      = 1u;

constexpr uint32_t kActionRasterBlock      = 0u;
constexpr uint32_t kActionRaster           = 1u;
constexpr uint32_t kActionReturn           = 2u;
constexpr uint32_t kActionTa               = 3u;

constexpr uint32_t kDpmMemFlagTa           = 1u << 0;
constexpr uint32_t kDpmMemFlagRaster       = 1u << 1;
constexpr uint32_t kDpmMemFlagHosta        = 1u << 2;
constexpr uint32_t kDpmMemFlagHostd        = 1u << 3;
constexpr uint32_t kDpmMemFlagInit         = 1u << 4;
constexpr uint32_t kDpmMemFlagNewPtOffset  = 1u << 5;

constexpr uint32_t kUseRegFirst            = 3u;
constexpr uint32_t kUseRegNum              = 13u;
constexpr uint32_t kUseOffsetMask          = 0x0007FFFFu;
constexpr uint32_t kUseOffsetSize          = kUseOffsetMask + 1u;
constexpr uint32_t kUseBaseAddrAlignShift  = 7u;

} // namespace pvr::sgx
