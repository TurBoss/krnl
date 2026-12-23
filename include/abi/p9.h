// 9P2000.L messages, for clients and servers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// size[4] type[1] tag[2], then the arguments, all in little endian; the answer has the next higher type
constexpr uint32_t kP9Header = 7;
enum P9Type : uint8_t {
    kP9Rlerror = 7,
    kP9Tstatfs = 8,
    kP9Tlopen = 12,
    kP9Tlcreate = 14,
    kP9Tsymlink = 16,
    kP9Tmknod = 18,
    kP9Trename = 20,
    kP9Treadlink = 22,
    kP9Tgetattr = 24,
    kP9Tsetattr = 26,
    kP9Txattrwalk = 30,
    kP9Txattrcreate = 32,
    kP9Treaddir = 40,
    kP9Tfsync = 50,
    kP9Tlock = 52,
    kP9Tgetlock = 54,
    kP9Tlink = 70,
    kP9Tmkdir = 72,
    kP9Trenameat = 74,
    kP9Tunlinkat = 76,
    kP9Tversion = 100,
    kP9Tauth = 102,
    kP9Tattach = 104,
    kP9Tflush = 108,
    kP9Twalk = 110,
    kP9Tread = 116,
    kP9Twrite = 118,
    kP9Tclunk = 120,
    kP9Tremove = 122,
};

constexpr uint32_t kP9QidBytes = 13; // type[1] version[4] path[8]
constexpr uint8_t kP9QidDir = 0x80, kP9QidLink = 0x02;
constexpr uint32_t kP9ReadHeader = kP9Header + 4;            // of an answer before its data
constexpr uint32_t kP9WriteHeader = kP9Header + 4 + 8 + 4;   // of a request before its data
constexpr uint64_t kP9GetattrBasic = 0x7FF;                  // mode to blocks
constexpr uint32_t kP9SetMode = 1, kP9SetUid = 2, kP9SetGid = 4, kP9SetSize = 8, kP9SetAtime = 16, kP9SetMtime = 32, kP9SetCtime = 64, kP9SetAtimeTo = 128, kP9SetMtimeTo = 256;
constexpr uint32_t kP9RemoveDir = 0x200; // Tunlinkat
constexpr uint32_t kP9NoFid = ~0u;

} // namespace abi
