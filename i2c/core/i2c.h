// Generic I2C/SMBus core: adapters, combined transfers, SMBus emulation, PEC and probing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/i2c.h"
#include "abi/ring.h"

namespace i2c {

using SmbusOp = abi::I2cSmbusOp;

inline constexpr uint32_t kBlockMax = abi::kI2cSmbusBlockMax;

// One segment of a combined transfer. buf holds len bytes; kI2cMsgRecvLen reads
// start with len = 1 (+1 for a trailing PEC byte) and grow by the received count.
struct Msg {
    uint16_t addr = 0;
    uint16_t flags = 0;
    uint16_t len = 0;
    uint8_t* buf = nullptr;
};

// block[0] carries the block length, payload follows (one spare byte for PEC).
union SmbusData {
    uint8_t  byte;
    uint16_t word;
    uint8_t  block[kBlockMax + 2];
};

enum XferFlags : uint16_t {
    kXferPec = 1u << 0, // SMBus packet error checking
};

struct Adapter;

// Host-controller interface; a driver provides master_xfer, smbus_xfer or both.
struct AdapterOps {
    // Returns the number of messages transferred or a negative error.
    int32_t (*master_xfer)(Adapter& ad, Msg* msgs, size_t n);
    int32_t (*smbus_xfer)(Adapter& ad, uint16_t addr, uint16_t flags, bool read, uint8_t cmd,
                          SmbusOp op, SmbusData* data);
};

struct Adapter {
    const AdapterOps* ops = nullptr;
    void*    priv = nullptr;
    uint32_t hw_func = 0;        // abi::I2cFunc natively implemented by the controller
    uint32_t timeout_us = 100000;
    uint8_t  retries = 2;        // repeats after lost arbitration
    bool     no_zero_len = false; // master_xfer cannot issue zero-length (quick) messages
    uint8_t  port = 0;           // multiplexed controller port
    bool     detect = true;      // look for sensors and memory modules; not on buses of other devices
    uint16_t io_base = 0;
    uint32_t pci_bdf = ~0u;
    const char* driver = "";
    char     name[48]{};
};

void set_name(Adapter& ad, const char* a, const char* b = nullptr, uint32_t hex = ~0u);

// Native plus emulated functionality.
uint32_t functionality(const Adapter& ad);
inline bool has_func(const Adapter& ad, uint32_t f) { return (functionality(ad) & f) == f; }

// Combined transfer: native, or mapped onto SMBus protocols where the wire format matches.
int32_t transfer(Adapter& ad, Msg* msgs, size_t n);

// One SMBus transaction: native, or emulated over transfer() including software PEC.
int32_t smbus_xfer(Adapter& ad, uint16_t addr, uint16_t flags, bool read, uint8_t cmd,
                   SmbusOp op, SmbusData* data);

// Convenience wrappers returning the value (>= 0) or a negative error.
int32_t smbus_quick(Adapter& ad, uint16_t addr, bool read);
int32_t smbus_read_byte(Adapter& ad, uint16_t addr);
int32_t smbus_write_byte(Adapter& ad, uint16_t addr, uint8_t val);
int32_t smbus_read_byte_data(Adapter& ad, uint16_t addr, uint8_t cmd);
int32_t smbus_write_byte_data(Adapter& ad, uint16_t addr, uint8_t cmd, uint8_t val);
int32_t smbus_read_word_data(Adapter& ad, uint16_t addr, uint8_t cmd);
int32_t smbus_write_word_data(Adapter& ad, uint16_t addr, uint8_t cmd, uint16_t val);
// Big-endian register word (LM75, JC-42.4, SPD5118 style).
int32_t smbus_read_word_swapped(Adapter& ad, uint16_t addr, uint8_t cmd);
int32_t smbus_read_block_data(Adapter& ad, uint16_t addr, uint8_t cmd, uint8_t* out);
int32_t smbus_read_i2c_block(Adapter& ad, uint16_t addr, uint8_t cmd, uint8_t* out, uint8_t len);
int32_t smbus_write_i2c_block(Adapter& ad, uint16_t addr, uint8_t cmd, const uint8_t* in, uint8_t len);

// Read len bytes from 8-bit register offset reg (EEPROM/DDC style), any length.
int32_t read_reg_block(Adapter& ad, uint16_t addr, uint8_t reg, uint8_t* out, size_t len);

// Presence check as Linux i2c_default_probe: quick write, read byte for EEPROM ranges.
bool probe_address(Adapter& ad, uint16_t addr);

// SMBus PEC: CRC-8, polynomial x^8 + x^2 + x + 1.
uint8_t pec_crc8(uint8_t crc, const uint8_t* p, size_t n);

const char* strerror(int32_t err);

// Monotonic time base: calibrated cycle counter where user mode can read one, else a
// calibrated spin loop with virtual time. Calibration needs a ring and runs once.
void     clock_init(abi::IoRing& ring);
uint64_t now_us();
uint32_t counter_khz(); // rate of the cycle counter, 0 without one
void     udelay(uint32_t us);
// Wait without burning the CPU when the delay exceeds a scheduler tick.
void     msleep(abi::IoRing* ring, uint32_t ms);

} // namespace i2c
