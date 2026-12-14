// JEDEC JC-42.4 temperature sensor IDs (generated from Linux jc42)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: linux (Linux 7.2.10) drivers/hwmon/jc42.c
// Regenerate with i2c/tools/gen_ids.cc; do not edit.
//
// jc42.c - driver for Jedec JC42.4 compliant temperature sensors
//
// Copyright (c) 2010  Ericsson AB.
//
// Derived from lm77.c by Andras BALI <drewie@freemail.hu>.
//
// JC42.4 compliant temperature sensors are typically used on memory modules.

#pragma once

#include <stdint.h>

namespace i2c::jc42 {

struct Chip {
    uint16_t manid;
    uint16_t devid;
    uint16_t mask;
    const char* name;
};

// jc42_chips[]
inline constexpr Chip kChips[] = {
    {0x11d4, 0x0801, 0xffff, "ADT7408"}, // ADT_MANID
    {0x001f, 0x8201, 0xffff, "AT30TS00"}, // ATMEL_MANID
    {0x1114, 0x2200, 0xff00, "TSE2004"}, // ATMEL_MANID2
    {0x1c68, 0x2200, 0xff00, "TSE2004"}, // GT_MANID
    {0x132d, 0x3300, 0xff00, "GT34TS02"}, // GT_MANID2
    {0x00b3, 0x2200, 0xff00, "TSE2004"}, // IDT_MANID
    {0x00b3, 0x2900, 0xff00, "TS3000"}, // IDT_MANID
    {0x00b3, 0x3000, 0xff00, "TS3001"}, // IDT_MANID
    {0x004d, 0x3e00, 0xffff, "MAX6604"}, // MAX_MANID
    {0x0054, 0x0200, 0xfffc, "MCP9804"}, // MCP_MANID
    {0x0054, 0x0400, 0xfffc, "MCP9808"}, // MCP_MANID
    {0x0054, 0x2000, 0xfffc, "MCP98242"}, // MCP_MANID
    {0x0054, 0x2100, 0xfffc, "MCP98243"}, // MCP_MANID
    {0x0054, 0x2200, 0xff00, "TSE2004"}, // MCP_MANID
    {0x0054, 0x0000, 0xfffe, "MCP9843"}, // MCP_MANID
    {0x1131, 0xa200, 0xfffc, "SE97"}, // NXP_MANID
    {0x1b09, 0x0800, 0xffe0, "CAT6095"}, // ONS_MANID
    {0x1b09, 0x0a00, 0xfff0, "CAT34TS02C"}, // ONS_MANID
    {0x1b09, 0x2200, 0xff00, "TSE2004"}, // ONS_MANID
    {0x1b09, 0x2200, 0xff00, "TSE2004"}, // ONS_MANID
    {0x1131, 0xa100, 0xfffc, "SE98"}, // NXP_MANID
    {0x1c85, 0x2200, 0xff00, "TSE2004"}, // SI_MANID
    {0x104a, 0x0101, 0xffff, "STTS424"}, // STM_MANID
    {0x104a, 0x0000, 0xfffe, "STTS424E"}, // STM_MANID
    {0x104a, 0x0300, 0xffff, "STTS2002"}, // STM_MANID
    {0x104a, 0x2200, 0xff00, "TSE2004"}, // STM_MANID
    {0x104a, 0x0200, 0xffff, "STTS3000"}, // STM_MANID
};

} // namespace i2c::jc42
