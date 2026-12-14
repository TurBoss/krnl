// ISA and ISAPnP 1.0a bus constants, EISA/PNP ID decoding, and device metadata
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace abi {

// ISAPnP 1.0a I/O ports.
inline constexpr uint16_t kIsaPnpAddrPort    = 0x0279u;
inline constexpr uint16_t kIsaPnpWritePort   = 0x0A79u;
inline constexpr uint16_t kIsaPnpReadMin     = 0x0203u;
inline constexpr uint16_t kIsaPnpReadMax     = 0x03FFu;

// ISAPnP 1.0a global configuration registers.
inline constexpr uint8_t kIsaPnpRegSetRdData = 0x00u;
inline constexpr uint8_t kIsaPnpRegIsol      = 0x01u;
inline constexpr uint8_t kIsaPnpRegCfgCtrl   = 0x02u;
inline constexpr uint8_t kIsaPnpRegWake      = 0x03u;
inline constexpr uint8_t kIsaPnpRegResData   = 0x04u;
inline constexpr uint8_t kIsaPnpRegStatus    = 0x05u;
inline constexpr uint8_t kIsaPnpRegCsn       = 0x06u;
inline constexpr uint8_t kIsaPnpRegLdn       = 0x07u;

// ISAPnP Config Control register (0x02) bits.
inline constexpr uint8_t kIsaPnpCtrlReset    = 0x01u;
inline constexpr uint8_t kIsaPnpCtrlWaitKey  = 0x02u;
inline constexpr uint8_t kIsaPnpCtrlResetCsn = 0x04u;

// ISAPnP per-logical-device configuration registers.
inline constexpr uint8_t kIsaPnpRegActivate  = 0x30u;
inline constexpr uint8_t kIsaPnpRegIoCheck   = 0x31u;
inline constexpr uint8_t kIsaPnpRegIo0Hi     = 0x60u;
inline constexpr uint8_t kIsaPnpRegIo0Lo     = 0x61u;
inline constexpr uint8_t kIsaPnpRegIrq0Level = 0x70u;
inline constexpr uint8_t kIsaPnpRegIrq0Type  = 0x71u;
inline constexpr uint8_t kIsaPnpRegDma0      = 0x74u;
inline constexpr uint8_t kIsaPnpRegDma1      = 0x75u;

// ISAPnP Resource Data small tag IDs (bits [6:3] when bit 7 == 0).
inline constexpr uint8_t kIsaTagPnpVersion   = 0x01u;
inline constexpr uint8_t kIsaTagLogDevId     = 0x02u;
inline constexpr uint8_t kIsaTagCompatId     = 0x03u;
inline constexpr uint8_t kIsaTagIrq          = 0x04u;
inline constexpr uint8_t kIsaTagDma          = 0x05u;
inline constexpr uint8_t kIsaTagStartDep     = 0x06u;
inline constexpr uint8_t kIsaTagEndDep       = 0x07u;
inline constexpr uint8_t kIsaTagIoPort       = 0x08u;
inline constexpr uint8_t kIsaTagFixedIo      = 0x09u;
inline constexpr uint8_t kIsaTagEnd          = 0x0Fu; // raw byte 0x79

// ISAPnP Resource Data large tag raw header bytes (bit 7 == 1).
inline constexpr uint8_t kIsaTagMem24        = 0x81u;
inline constexpr uint8_t kIsaTagAnsiStr      = 0x82u;
inline constexpr uint8_t kIsaTagUnicodeStr   = 0x83u;
inline constexpr uint8_t kIsaTagVendorLarge  = 0x84u;
inline constexpr uint8_t kIsaTagMem32        = 0x85u;
inline constexpr uint8_t kIsaTagFixedMem32   = 0x86u;

inline constexpr uint8_t kIsaNoDma           = 0xFFu;

struct IsaDevice {
    uint8_t  csn;          // 0 = legacy non-PnP ISA, 1..N = ISAPnP Card Select Number
    uint8_t  ldn;          // Logical Device Number on card
    uint8_t  irq;          // IRQ line (0 = none)
    uint8_t  dma;          // DMA channel (kIsaNoDma = none)
    uint16_t io_base;      // Primary I/O port base (0 = none)
    uint16_t io_len;       // Primary I/O port length in bytes
    uint32_t mem_base;     // Memory-mapped ISA window base (0 = none)
    uint32_t mem_len;      // Memory-mapped ISA window length in bytes
    uint8_t  is_pnp;       // 1 = discovered via ISAPnP 1.0a, 0 = legacy ISA probe
    uint8_t  active;       // 1 = active/enabled
    char     pnp_id[8];    // 7-char EISA/PNP ID (e.g. "PNP0501", "CTL0001") + NUL
    char     compat_id[8]; // Optional compatible PNP ID + NUL
    char     name[32];     // Human-readable name or ANSI string from ISAPnP
};

// Decode a 4-byte EISA/PNP compressed ID (as read sequentially from ISAPnP serial/resource data)
// into a 7-character ASCII string like "PNP0501" or "CTL0001".
inline void isa_decode_pnp_id(const uint8_t id[4], char out[8]) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    const uint8_t c0 = static_cast<uint8_t>(((id[0] >> 2) & 0x1Fu) + '@');
    const uint8_t c1 = static_cast<uint8_t>((((id[0] & 0x03u) << 3) | ((id[1] >> 5) & 0x07u)) + '@');
    const uint8_t c2 = static_cast<uint8_t>((id[1] & 0x1Fu) + '@');
    auto safe_alpha = [](uint8_t c) -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c) : '?';
    };
    out[0] = safe_alpha(c0);
    out[1] = safe_alpha(c1);
    out[2] = safe_alpha(c2);
    out[3] = kHex[(id[2] >> 4) & 0x0Fu];
    out[4] = kHex[id[2] & 0x0Fu];
    out[5] = kHex[(id[3] >> 4) & 0x0Fu];
    out[6] = kHex[id[3] & 0x0Fu];
    out[7] = '\0';
}

inline bool isa_id_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a++ != *b++) return false;
    }
    return *a == '\0' && *b == '\0';
}

inline const char* isa_pnp_device_name(const char* pnp_id) {
    if (!pnp_id || !pnp_id[0]) return "isa-device";
    if (isa_id_eq(pnp_id, "PNP0501") || isa_id_eq(pnp_id, "PNP0500")) return "ns16550a-uart";
    if (isa_id_eq(pnp_id, "PNP0400") || isa_id_eq(pnp_id, "PNP0401")) return "lpt-parallel";
    if (isa_id_eq(pnp_id, "PNP0303")) return "i8042-ps2";
    if (isa_id_eq(pnp_id, "PNP0F13")) return "ps2-mouse";
    if (isa_id_eq(pnp_id, "PNP0100")) return "pit-8254";
    if (isa_id_eq(pnp_id, "PNP0B00")) return "mc146818-rtc";
    if (isa_id_eq(pnp_id, "PNP0700")) return "fdc-82077";
    if (isa_id_eq(pnp_id, "PNP0900")) return "vga-compat";
    if (isa_id_eq(pnp_id, "PNPB002") || isa_id_eq(pnp_id, "PNPB003") ||
        isa_id_eq(pnp_id, "CTL0001") || isa_id_eq(pnp_id, "CTL0031") ||
        isa_id_eq(pnp_id, "CTL0041") || isa_id_eq(pnp_id, "CTL0045")) return "sb16-audio";
    if (isa_id_eq(pnp_id, "PNP80D6") || isa_id_eq(pnp_id, "PNP80D4")) return "ne2000-isa";
    if (isa_id_eq(pnp_id, "PNPB02F")) return "gameport";
    if (isa_id_eq(pnp_id, "PNPB006")) return "mpu401-midi";
    return "isapnp-device";
}

} // namespace abi
