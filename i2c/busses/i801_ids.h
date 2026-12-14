// Intel i801/ICH/PCH SMBus controller IDs and features (generated from Linux i2c-i801)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: linux (Linux 7.2.10) drivers/i2c/busses/i2c-i801.c include/linux/pci_ids.h
// Regenerate with i2c/tools/gen_ids.cc; do not edit.
//
// Copyright (c) 1998 - 2002  Frodo Looijaard <frodol@dds.nl>,
// Philip Edelbrock <phil@netroedge.com>, and Mark D. Studebaker
// <mdsxyz123@yahoo.com>
// Copyright (C) 2007 - 2014  Jean Delvare <jdelvare@suse.de>
// Copyright (C) 2010         Intel Corporation,
// David Woodhouse <dwmw2@infradead.org>

#pragma once

#include <stdint.h>

namespace i2c::i801 {

// FEATURE_* bits of i2c-i801.c
inline constexpr uint32_t kFeatSmbusPec = 0x00001u;
inline constexpr uint32_t kFeatBlockBuffer = 0x00002u;
inline constexpr uint32_t kFeatBlockProc = 0x00004u;
inline constexpr uint32_t kFeatI2cBlockRead = 0x00008u;
inline constexpr uint32_t kFeatIrq = 0x00010u;
inline constexpr uint32_t kFeatHostNotify = 0x00020u;
inline constexpr uint32_t kFeatIdf = 0x08000u;
inline constexpr uint32_t kFeatTcoSpt = 0x10000u;
inline constexpr uint32_t kFeatTcoCnl = 0x20000u;

struct Id {
    uint16_t device;
    uint32_t features;
    const char* name;
};

// i801_ids[] (vendor Intel)
inline constexpr Id kIds[] = {
    {0x2413, 0x00000u, "82801AA (ICH)"},
    {0x2423, 0x00000u, "82801AB (ICH0)"},
    {0x2443, 0x00000u, "82801BA (ICH2)"},
    {0x2483, 0x00020u, "82801CA (ICH3)"},
    {0x24c3, 0x00023u, "82801DB (ICH4)"},
    {0x24d3, 0x0003fu, "82801E (ICH5)"},
    {0x25a4, 0x0003fu, "6300ESB"},
    {0x266a, 0x0003fu, "82801F (ICH6)"},
    {0x27da, 0x0003fu, "82801G (ICH7)"},
    {0x269b, 0x0003fu, "6310ESB/6320ESB"},
    {0x283e, 0x0003fu, "82801H (ICH8)"},
    {0x2930, 0x0003fu, "82801I (ICH9)"},
    {0x5032, 0x0003fu, "EP80579 (Tolapai)"},
    {0x3a30, 0x0003fu, "ICH10"},
    {0x3a60, 0x0003fu, "ICH10"},
    {0x3b30, 0x0003fu, "5/3400 Series (PCH)"},
    {0x1c22, 0x0003fu, "6 Series (PCH)"},
    {0x1d22, 0x0003fu, "Patsburg (PCH)"},
    {0x1d70, 0x0803fu, "Patsburg (PCH) IDF"},
    {0x1d71, 0x0803fu, "Patsburg (PCH) IDF"},
    {0x1d72, 0x0803fu, "Patsburg (PCH) IDF"},
    {0x2330, 0x0003fu, "DH89xxCC (PCH)"},
    {0x1e22, 0x0003fu, "Panther Point (PCH)"},
    {0x8c22, 0x0003fu, "Lynx Point (PCH)"},
    {0x9c22, 0x0003fu, "Lynx Point-LP (PCH)"},
    {0x1f3c, 0x0003fu, "Avoton (SOC)"},
    {0x8d22, 0x0003fu, "Wellsburg (PCH)"},
    {0x8d7d, 0x0803fu, "Wellsburg (PCH) MS"},
    {0x8d7e, 0x0803fu, "Wellsburg (PCH) MS"},
    {0x8d7f, 0x0803fu, "Wellsburg (PCH) MS"},
    {0x23b0, 0x0003fu, "Coleto Creek (PCH)"},
    {0x31d4, 0x0003fu, "Gemini Lake (SOC)"},
    {0x8ca2, 0x0003fu, "Wildcat Point (PCH)"},
    {0x9ca2, 0x0003fu, "Wildcat Point-LP (PCH)"},
    {0x0f12, 0x0003fu, "BayTrail (SOC)"},
    {0x2292, 0x0003fu, "Braswell (SOC)"},
    {0xa123, 0x1003fu, "Sunrise Point-H (PCH)"},
    {0x9d23, 0x1003fu, "Sunrise Point-LP (PCH)"},
    {0x18df, 0x2003fu, "Cedar Fork (PCH)"},
    {0x19df, 0x1003fu, "DNV (SOC)"},
    {0x1bc9, 0x2003fu, "Emmitsburg (PCH)"},
    {0x5ad4, 0x0003fu, "Broxton (SOC)"},
    {0xa1a3, 0x1003fu, "Lewisburg (PCH)"},
    {0xa223, 0x1003fu, "Lewisburg Supersku (PCH)"},
    {0xa2a3, 0x1003fu, "Kaby Lake PCH-H (PCH)"},
    {0xa323, 0x2003fu, "Cannon Lake-H (PCH)"},
    {0x9da3, 0x2003fu, "Cannon Lake-LP (PCH)"},
    {0x34a3, 0x2003fu, "Ice Lake-LP (PCH)"},
    {0x38a3, 0x2003fu, "Ice Lake-N (PCH)"},
    {0x02a3, 0x2003fu, "Comet Lake (PCH)"},
    {0x06a3, 0x2003fu, "Comet Lake-H (PCH)"},
    {0xa3a3, 0x1003fu, "Comet Lake-V (PCH)"},
    {0x4b23, 0x2003fu, "Elkhart Lake (PCH)"},
    {0xa0a3, 0x2003fu, "Tiger Lake-LP (PCH)"},
    {0x43a3, 0x2003fu, "Tiger Lake-H (PCH)"},
    {0x4da3, 0x2003fu, "Jasper Lake (SOC)"},
    {0x7aa3, 0x2003fu, "Alder Lake-S (PCH)"},
    {0x51a3, 0x2003fu, "Alder Lake-P (PCH)"},
    {0x54a3, 0x2003fu, "Alder Lake-M (PCH)"},
    {0x7a23, 0x2003fu, "Raptor Lake-S (PCH)"},
    {0x7e22, 0x2003fu, "Meteor Lake-P (SOC)"},
    {0xae22, 0x2003fu, "Meteor Lake SoC-S (SOC)"},
    {0x7f23, 0x2003fu, "Meteor Lake PCH-S (PCH)"},
    {0x5796, 0x0003fu, "Birch Stream (SOC)"},
    {0x5827, 0x0003fu, "Diamond Rapids (SOC)"},
    {0x7722, 0x2003fu, "Arrow Lake-H (SOC)"},
    {0xe322, 0x2003fu, "Panther Lake-H (SOC)"},
    {0xe422, 0x2003fu, "Panther Lake-P (SOC)"},
    {0x4d22, 0x2003fu, "Wildcat Lake-U (SOC)"},
    {0x6e23, 0x2003fu, "Nova Lake-S (PCH)"},
};

} // namespace i2c::i801
