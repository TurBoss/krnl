// PowerVR PCX1 / PCX2 (NEC 1033:002a / 1033:0046): registers, chip table and the parameter formats the ISP and TSP read
// Indices and values: Source/pcx/hwregs.h of the PowerVR Series 1 release, the TLB and kick sequence of the vendor VxD
// as verified on a PCX2 (mesa-remeber docs/pcx)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace fb::pcx {

inline constexpr uint16_t kPciVendor = 0x1033, kPciPcx1 = 0x002a, kPciPcx2 = 0x0046;

// BAR 0 register file, dword indices
enum Reg : uint32_t {
    kId = 0x000,
    kRevision = 0x001,
    kSoftReset = 0x002,
    kIntStatus = 0x003, // a read acknowledges
    kIntMask = 0x004,
    kStartRender = 0x005,
    kFogAmount = 0x006,
    kObjectOffset = 0x007,
    kPageCtrl = 0x008,
    kIspBase = 0x00a,
    kPrecBase = 0x00b,
    kTmemSetup = 0x00c,
    kTmemRefresh = 0x00d,
    kFogCol = 0x00e,
    kCamera = 0x00f,
    kPackMode = 0x010,
    kArbMode = 0x011,
    kLStride = 0x012,
    kSofAddr = 0x013,
    kXClip = 0x014,
    kIeeeFp = 0x018, // PCX2 from here
    kBilinear = 0x019,
    kPci21Comp = 0x01b,
    kClkSelect = 0x01c,
    kFastFog = 0x01d,
    kPowerDown = 0x01e,
    kFogTable = 0x080,
    kTlb = 0x100,
    kDividerTable = 0x200,
};
inline constexpr uint32_t kRegsBytes = 0x1000, kShadowRegs = kPowerDown + 1;
inline constexpr uint32_t kIntReset = 0x1, kIntEor = 0x2; // INTSTATUS: after the SOFTRESET pulse, end of render
inline constexpr uint32_t kIeeeFloat = 1, kIeeeEdgeScale = 2, kIeeeConcat = 4, kIeeeDefault = 7; // IEEEFP
inline constexpr uint32_t kObjectTlb = 0x1;        // PCX2: region stream in the TLB space
inline constexpr uint32_t kXClipLeftEn = 1u << 12, kXClipRightEn = 1u << 28, kXClipMax = 1023;
inline constexpr uint32_t kFogEntries = 128, kReciprocalEntries = 512, kTlbSlots = 128;
inline constexpr uint32_t kIspBaseInit = 0x80000; // out of cache planes at the bottom of bank 1
inline constexpr uint32_t kTmem4M = 0x22212275, kTmemRefreshInit = 0x480, kCameraMax = 0x3ff;
inline constexpr uint32_t kFogAmountMax = 31, kFogColMask = 0x01ffffff;

// PACKMODE
inline constexpr uint32_t kFilterBilinear = 0, kFilterAdaptive = 1, kFilterPoint = 3; // BILINEAR register
inline constexpr uint32_t kFmt8888 = 0, kFmt888 = 1, kFmt565 = 2, kFmt555 = 3, kFmtMask = 3;
inline constexpr uint32_t kPackDither = 0x10, kPackBeSwap = 0x80;

// TLB pages of 16 KiB (PAGE_CTRL page size code 2); PAGE_CTRL holds bus address bits 31:24 of slot 0, all slots share
// that 16 MiB window (the other slots in another window is not verified)
inline constexpr uint32_t kTlbPageCode = 2, kTlbPageShift = 14, kTlbPage = 1u << kTlbPageShift;
inline constexpr uint32_t kTlbSpace = kTlbSlots << kTlbPageShift; // 2 MiB
constexpr uint32_t page_ctrl(uint32_t bus) { return bus >> 24 | ((1u << kTlbPageCode) - 1) << 8; }
constexpr uint32_t tlb_entry(uint32_t bus) { return bus >> 12; }

// Local memory (BAR 1): two banks of 2 MiB; TSP tags address the first 2 MiB in 8 byte units (PREC_BASE 0)
inline constexpr uint32_t kLmemBytes = 4u << 20, kLmemBank = 2u << 20, kTspLimit = 2u << 20;
inline constexpr uint32_t kLmemReserved = 4096; // white texel and fog ramp
inline constexpr uint32_t kWhiteTexelOff = 1024, kFogRampOff = 2048;
inline constexpr uint32_t kWhiteTexel = 0x7fff7fff;
inline constexpr uint32_t kOocOff = kLmemBank; // out of cache planes at ISP_BASE 0x80000 dwords

// Region stream: tile headers and object pointers
inline constexpr uint32_t kRegHeader = 0x40000000u, kRegLink = 0x20000000u, kRegLast = 0x80000000u;
inline constexpr uint32_t kCellShift = 5, kCells = 32, kMaxDim = 1024;
constexpr uint32_t region_header(uint32_t xcell, uint32_t y, uint32_t xsize, uint32_t h) {
    return kRegHeader | y << 20 | xcell << 15 | (h - 1) << 5 | (xsize - 1);
}
constexpr uint32_t hdr_xsize(uint32_t v) { return v & 0x1f; }
constexpr uint32_t hdr_ysize(uint32_t v) { return v >> 5 & 0x3ff; }
constexpr uint32_t hdr_xpos(uint32_t v) { return v >> 15 & 0x1f; }
constexpr uint32_t hdr_ypos(uint32_t v) { return v >> 20 & 0x3ff; }
inline constexpr uint32_t kObjAddrMask = 0x7ffff, kObjPlanesShift = 19, kObjPlanesMask = 0x3ff;
constexpr uint32_t obj_pointer(uint32_t planes, uint32_t dword) { return planes << kObjPlanesShift | dword; }

// ISP plane instructions (word 3 of an IEEE plane: instr | tag << 4)
enum Isp : uint32_t {
    kForwVisib = 0,
    kForwInvis = 1,
    kForwPerp = 2,
    kTestShadForw = 3,
    kTestShadPerp = 4,
    kRevVisib = 5,
    kRevInvis = 6,
    kRevReplaceIf = 7,
    kForwVisibFp = 8,
    kForwInvisFp = 9,
    kForwPerpFp = 0xa,
    kTestShadForwFp = 0xb,
    kTestShadPerpFp = 0xc,
    kTestShadowRev = 0xd,
    kTestLightRev = 0xe,
    kBeginTrans = 0xf,
};
inline constexpr uint32_t kTagShift = 4, kTagMask = 0x3ffff;
inline constexpr float kCErratum = 1.0f / (1u << 29); // PCX2_002: |C| up to this reads as 0

// TSP control word
inline constexpr uint32_t kTspTexture = 0x80000000u, kTspSmooth = 0x40000000u, kTspDisableFog = 0x20000000u,
                          kTspShadow = 0x10000000u, kTspBlendOneDst = 0x08000000u, kTspFlatHighlight = 0x04000000u,
                          kTspBlendOneSrc = 0x02000000u, kTspBilinear = 0x20000u, kTspFlipU = 0x1000u,
                          kTspFlipV = 0x800u, kTspTrans = 0x400u;
inline constexpr uint32_t kTspExpShift = 18, kTspGTransShift = 13, kTspGTransMask = 0x1e000;

// Texture control word; ADDR in 16 bit words, MIP levels at kMapOffset with odd levels in the other bank
inline constexpr uint32_t kTexMipmapped = 0x80000000u, kTex16Bit = 0x40000000u, kTexSizeShift = 28,
                          kTex4444 = 0x08000000u, kTexAddrMask = 0xffffff;
inline constexpr uint32_t kMinTexLog2 = 5, kMaxTexLog2 = 8, kBigBankWords = 0x100000;
inline constexpr uint32_t kMapOffset[9] = {1, 2, 6, 0x16, 0x56, 0x156, 0x556, 0x1556, 0x5556};

// Chips and revisions; every difference is a field
enum class Chip : uint8_t { kPcx1, kPcx2_002, kPcx2_003 };
struct ChipInfo {
    Chip chip;
    uint16_t pci_id;
    const char* name;
    uint32_t words_per_plane;
    uint32_t min_planes, max_planes; // per tile (REGION_PLANE_MIN / LIM)
    uint32_t ooc_bytes;              // out of cache plane area at ISP_BASE
    uint32_t arbmode;
    bool pcx2_regs;       // IEEEFP, BILINEAR, PCI21COMP, CLKSELECT, FASTFOG, POWERDOWN
    bool tlb_regions;     // OBJECT_OFFSET = TLB space offset | 1, else a bus address
    bool c_erratum;       // |C| <= 2^-29 written as 0
    bool blend_factors;   // TSP bits 25 / 27
    bool surface_bilinear; // TSP bit 17
    bool tex_1555_444;
    bool tested;          // on a board
};
inline constexpr ChipInfo kChips[] = {
    {Chip::kPcx1, kPciPcx1, "PCX1", 3, 35, 3730, (3730 - 1024) * 16, 0x1, false, false, false, false, false, false, false},
    {Chip::kPcx2_002, kPciPcx2, "PCX2_002", 4, 3, 11000, (11000 - 1024) * 16, 0xd, true, true, true, false, false, false, true},
    {Chip::kPcx2_003, kPciPcx2, "PCX2_003", 4, 3, 11000, (11000 - 1024) * 16, 0xd, true, true, false, true, true, true, false},
};
// The PCI revision tells PCX2_003 (3) from PCX2_002
constexpr const ChipInfo* chip_lookup(uint16_t pci_id, uint8_t rev) {
    if (pci_id == kPciPcx1) return &kChips[0];
    if (pci_id == kPciPcx2) return rev == 3 ? &kChips[2] : &kChips[1];
    return nullptr;
}

extern const uint32_t kFogTableInit[kFogEntries];
extern const uint32_t kReciprocalTable[kReciprocalEntries];

} // namespace fb::pcx
