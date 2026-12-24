// PS3 system manager packets over the LV1 virtual UART: power off and reboot of the partition
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Layouts from linux drivers/ps3/ps3-sys-manager.c (documentation): 16 byte header, then the payload.

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace ps3::sysmgr {

enum Service : uint16_t { kRequest = 1, kResponse = 2, kCommand = 3, kSetNextOp = 5, kSetAttr = 8 }; // ps3-sys-manager.c:125-138
enum NextOp : uint8_t { kSysShutdown = 1, kLparReboot = 0x82 };        // ps3-sys-manager.c:200-205
inline constexpr size_t kHeader = 16, kPayload = 16, kPacket = kHeader + kPayload;

// {u8 version 1, u8 header size 16, u16, u32 payload size, u16 service, u16, u32 tag} [ps3-sys-manager.c:73-82]
inline void header(uint8_t* p, Service service) {
    for (size_t i = 0; i < kPacket; ++i) p[i] = 0;
    p[0] = 1;
    p[1] = kHeader;
    p[7] = kPayload;
    p[8] = static_cast<uint8_t>(service >> 8);
    p[9] = static_cast<uint8_t>(service);
}

// {u8 version 1, u8[3], u32 attributes} [ps3-sys-manager.c:286-311]; 0 = no events
inline void set_attr(uint8_t* p, uint32_t attr) {
    header(p, kSetAttr);
    p[16] = 1;
    for (int i = 0; i < 4; ++i) p[20 + i] = static_cast<uint8_t>(attr >> (24 - 8 * i));
}

// {u8 version 3, u8 type, u8 gos id 3 (other os), u8, u32 wake source, u8[8]} [ps3-sys-manager.c:319-350]
inline void set_next_op(uint8_t* p, NextOp op, uint32_t wake) {
    header(p, kSetNextOp);
    p[16] = 3;
    p[17] = op;
    p[18] = 3;
    for (int i = 0; i < 4; ++i) p[20 + i] = static_cast<uint8_t>(wake >> (24 - 8 * i));
}

// {u8 version 1, u8 type 1 (shutdown), u8 gos id 0 (self), u8[13]} [ps3-sys-manager.c:364-391]
inline void request_shutdown(uint8_t* p) {
    header(p, kRequest);
    p[16] = 1;
    p[17] = 1;
}

// Acknowledge of a command: {u8 version 1, u8[3], u8 status, u8[11]} [ps3-sys-manager.c:401-428]
inline void response(uint8_t* p, uint8_t status) {
    header(p, kResponse);
    p[16] = 1;
    p[20] = status;
}

// Payload bytes that follow a received header, 0 for a malformed one [ps3-sys-manager.c:569-584]
inline size_t payload_size(const uint8_t* h) {
    const uint32_t n = static_cast<uint32_t>(h[4]) << 24 | static_cast<uint32_t>(h[5]) << 16 | h[6] << 8 | h[7];
    return h[0] == 1 && h[1] == kHeader && (n == 8 || n == 16) ? n : 0;
}

inline uint16_t service(const uint8_t* h) { return static_cast<uint16_t>(h[8] << 8 | h[9]); }

// The system manager's shutdown command, which the partition acknowledges [ps3-sys-manager.c:517-550]
inline bool is_shutdown_command(const uint8_t* h, const uint8_t* payload) {
    return service(h) == kCommand && payload[0] == 1 && payload[1] == 1;
}

} // namespace ps3::sysmgr
