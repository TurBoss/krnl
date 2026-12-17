// I2C/SMBus client ABI: adapter functionality, transactions and replies over /dev/i2c/<n>
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace abi {

// /dev/i2c/ctl lists adapters and takes "scan" for new ones, /dev/i2c/spd decoded memory modules (text); /dev/i2c/<n> carries
// binary pairs: write() I2cReq + payload (may span writes), then read() I2cResp + data.
// Temperature chips are published through the bus-neutral hwmon node /dev/hwmon/i2c.

inline constexpr uint32_t kI2cAbiVersion   = 1;
inline constexpr uint32_t kI2cSmbusBlockMax = 32;   // SMBus 2.0 block length limit
inline constexpr uint32_t kI2cXferMaxMsgs  = 42;    // combined messages per kXfer (Linux I2C_RDWR limit)
inline constexpr uint32_t kI2cIoMax        = 2048;  // request or reply bytes (one libc read)
inline constexpr uint32_t kI2cLeaseMaxMs   = 1000;  // longest exclusive adapter lease
inline constexpr char kI2cDriverAcpiEc[]   = "acpi-ec"; // I2cAdapterInfo::driver; base is the first register then

// Adapter functionality (semantics of Linux I2C_FUNC_*).
enum I2cFunc : uint32_t {
    kI2cFuncI2c            = 1u << 0,  // combined raw I2C messages
    kI2cFunc10BitAddr      = 1u << 1,
    kI2cFuncNoStart        = 1u << 2,
    kI2cFuncSmbusPec       = 1u << 3,
    kI2cFuncHostNotify     = 1u << 4,
    kI2cFuncQuick          = 1u << 8,
    kI2cFuncReadByte       = 1u << 9,
    kI2cFuncWriteByte      = 1u << 10,
    kI2cFuncReadByteData   = 1u << 11,
    kI2cFuncWriteByteData  = 1u << 12,
    kI2cFuncReadWordData   = 1u << 13,
    kI2cFuncWriteWordData  = 1u << 14,
    kI2cFuncProcCall       = 1u << 15,
    kI2cFuncReadBlockData  = 1u << 16,
    kI2cFuncWriteBlockData = 1u << 17,
    kI2cFuncReadI2cBlock   = 1u << 18,
    kI2cFuncWriteI2cBlock  = 1u << 19,
    kI2cFuncBlockProcCall  = 1u << 20,
};

inline constexpr uint32_t kI2cFuncSmbusByte = kI2cFuncReadByte | kI2cFuncWriteByte;
inline constexpr uint32_t kI2cFuncSmbusByteData = kI2cFuncReadByteData | kI2cFuncWriteByteData;
inline constexpr uint32_t kI2cFuncSmbusWordData = kI2cFuncReadWordData | kI2cFuncWriteWordData;
inline constexpr uint32_t kI2cFuncSmbusBlockData = kI2cFuncReadBlockData | kI2cFuncWriteBlockData;
inline constexpr uint32_t kI2cFuncSmbusI2cBlock = kI2cFuncReadI2cBlock | kI2cFuncWriteI2cBlock;
// Everything a plain I2C master can emulate (Linux I2C_FUNC_SMBUS_EMUL).
inline constexpr uint32_t kI2cFuncSmbusEmul =
    kI2cFuncQuick | kI2cFuncSmbusByte | kI2cFuncSmbusByteData | kI2cFuncSmbusWordData |
    kI2cFuncProcCall | kI2cFuncWriteBlockData | kI2cFuncSmbusI2cBlock | kI2cFuncSmbusPec;

// SMBus protocols (numbering of Linux I2C_SMBUS_*).
enum class I2cSmbusOp : uint8_t {
    kQuick         = 0,
    kByte          = 1,
    kByteData      = 2,
    kWordData      = 3,
    kProcCall      = 4,
    kBlockData     = 5,
    kBlockProcCall = 7,
    kI2cBlockData  = 8,
};

// Raw message flags (semantics of Linux I2C_M_*).
enum I2cMsgFlags : uint16_t {
    kI2cMsgRead    = 0x0001,
    kI2cMsgTen     = 0x0010,
    kI2cMsgRecvLen = 0x0400, // SMBus block read: first byte received is the length
    kI2cMsgNoStart = 0x4000,
};

// I2C-specific status codes; generic failures use abi::ErrCode.
enum I2cErr : int32_t {
    kI2cErrNak     = -120, // address or data not acknowledged
    kI2cErrArbLost = -121, // arbitration lost / bus collision
    kI2cErrBusy    = -122, // bus or controller semaphore held by another owner
    kI2cErrProto   = -123, // protocol violation (bad block length, failed transaction)
    kI2cErrPec     = -124, // packet error check mismatch
    kI2cErrStuck   = -125, // SDA/SCL held low and recovery failed
    kI2cErrDenied  = -126, // write to a protected address refused (use kI2cReqForce)
};

enum class I2cReqOp : uint16_t {
    kSmbus  = 1, // one SMBus transaction
    kXfer   = 2, // combined I2C messages
    kLock   = 3, // exclusive adapter lease of lease_ms (other clients are queued)
    kUnlock = 4,
    kInfo   = 5, // reply data: I2cAdapterInfo
};

enum I2cReqFlags : uint16_t {
    kI2cReqPec   = 1u << 0, // SMBus packet error checking
    kI2cReqForce = 1u << 1, // override the protected-address write policy (uid 0 only)
};

// Request header, followed by payload:
//   kSmbus write: byte (1), word (2, little-endian) or block (len) bytes; kByte sends cmd only
//   kSmbus kProcCall/kBlockProcCall: the written word/block as above
//   kSmbus reads carry no payload; kI2cBlockData read uses len as the byte count
//   kXfer: I2cMsg[nmsgs], then the bytes of all write messages in order
struct I2cReq {
    uint16_t op;       // I2cReqOp
    uint16_t flags;    // I2cReqFlags
    uint16_t addr;     // 7-bit target address
    uint8_t  read;     // kSmbus: 1 = read
    uint8_t  smbus;    // kSmbus: I2cSmbusOp
    uint8_t  cmd;      // kSmbus: command byte
    uint8_t  nmsgs;    // kXfer: message count
    uint16_t len;      // kSmbus: block/I2C block length; kXfer: write payload bytes
    uint16_t lease_ms; // kLock
    uint16_t reserved;
};
static_assert(sizeof(I2cReq) == 16, "I2cReq must be 16 bytes");

struct I2cMsg {
    uint16_t addr;
    uint16_t flags;    // I2cMsgFlags
    uint16_t len;      // kI2cMsgRecvLen: maximum length including the count byte
    uint16_t reserved;
};
static_assert(sizeof(I2cMsg) == 8, "I2cMsg must be 8 bytes");

// Reply, followed by len bytes: kSmbus read byte/word (LE)/block bytes, kXfer read bytes in order.
struct I2cResp {
    int32_t  status;   // 0 or negative ErrCode / I2cErr
    uint16_t len;
    uint16_t reserved;
};
static_assert(sizeof(I2cResp) == 8, "I2cResp must be 8 bytes");

struct I2cAdapterInfo {
    uint32_t func;     // I2cFunc
    uint32_t index;
    uint32_t pci_bdf;  // pci_encode_bdf() of the controller, ~0 if none
    uint16_t base;     // I/O port base (0 for MMIO or bit-banged)
    uint8_t  port;     // multiplexed controller port
    uint8_t  pad;
    char     name[48];
    char     driver[16];
};

} // namespace abi
