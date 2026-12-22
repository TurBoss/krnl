// SGI XIO (Crosstalk) widgets: identification and the IP30 (Octane) small windows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Values of Linux arch/mips/include/asm/xtalk/xwidget.h and arch/mips/sgi-ip30/ip30-xtalk.c. krnl has no IP30 port
// yet: the platform code that walks the crossbar hands a graphics widget to gpu-srv as an abi::PlatformDevInfo whose
// mmio_va maps the widget's small window (docs/IMPACT.md, "IP30 port").

#pragma once

#include <stdint.h>

namespace fb::sgi::xio {

// Registers every widget has, 32-bit at these offsets of its window
constexpr uint32_t kWidgetId = 0x04, kWidgetStatus = 0x0c, kWidgetErrUpper = 0x14, kWidgetErrLower = 0x1c;
constexpr uint32_t kWidgetControl = 0x24, kWidgetReqTimeout = 0x2c, kWidgetIntdestUpper = 0x34, kWidgetIntdestLower = 0x3c;
constexpr uint32_t kWidgetErrCmd = 0x44, kWidgetLlpCfg = 0x4c, kWidgetTflush = 0x54;

constexpr uint32_t id_rev(uint32_t id) { return id >> 28; }
constexpr uint32_t id_part(uint32_t id) { return id >> 12 & 0xffff; }
constexpr uint32_t id_mfg(uint32_t id) { return id >> 1 & 0x7ff; }

enum Part : uint32_t {
    kPartXbow = 0x0000, kPartHeart = 0xc001, kPartBridge = 0xc002, kPartImpact = 0xc003, kPartOdyssey = 0xc013,
    kPartHub = 0xc101, kPartKona = 0xc102, kPartBedrock = 0xc110, kPartXxbow = 0xd000, kPartXbridge = 0xd002,
};

// IP30: widgets 8 (HEART) to 15 (BaseIO bridge) behind the crossbar (widget 0)
constexpr uint32_t kIp30WidgetXbow = 0x0, kIp30WidgetHeart = 0x8, kIp30WidgetBaseIo = 0xf;
constexpr uint64_t ip30_swin_base(uint32_t widget) { return 0x10000000ull | uint64_t{widget} << 24; } // physical
constexpr uint64_t kIp30SwinSize = 1ull << 24;
// Crossbar link status of widget w (8..15): bit 31 alive
constexpr uint32_t xbow_link_status(uint32_t widget) { return 0x114u + 0x40u * (widget - 8u); }
constexpr uint32_t kXbowLinkAlive = 0x80000000u;

} // namespace fb::sgi::xio
