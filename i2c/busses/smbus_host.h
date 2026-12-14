// Shared Intel-style SMBus host controller engine (i801/ICH/PCH, PIIX4, SB800/FCH)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/i2c.h"

namespace i2c {

// Register block common to the PIIX4 and i801 families.
enum SmbReg : uint8_t {
    kSmbHstSts = 0x00, kSmbHstCnt = 0x02, kSmbHstCmd = 0x03, kSmbHstAdd = 0x04,
    kSmbHstDat0 = 0x05, kSmbHstDat1 = 0x06, kSmbBlkDat = 0x07,
    kSmbPec = 0x08, kSmbSlvCnt = 0x08, kSmbAuxSts = 0x0C, kSmbAuxCtl = 0x0D,
    kSmbSlvSts = 0x10, kSmbSlvCmd = 0x11, kSmbNtfdAdd = 0x14, kSmbNtfdDat = 0x16,
};

enum SmbStatus : uint8_t {
    kStsHostBusy = 1u << 0, kStsIntr = 1u << 1, kStsDevErr = 1u << 2, kStsBusErr = 1u << 3,
    kStsFailed = 1u << 4, kStsSmbAlert = 1u << 5, kStsInuse = 1u << 6, kStsByteDone = 1u << 7,
};

enum HostFeature : uint32_t {
    kHostPec         = 1u << 0,  // hardware PEC via AUXCTL.CRC
    kHostBlockBuffer = 1u << 1,  // 32-byte block buffer, enabled by AUXCTL.E32B
    kHostBlockFifo   = 1u << 2,  // PIIX4: block data always buffered, index reset by reading HSTCNT
    kHostByteByByte  = 1u << 3,  // BYTE_DONE handshake for block transfers without buffer
    kHostBlockProc   = 1u << 4,
    kHostI2cRead     = 1u << 5,  // I2C block read (command in DAT1)
    kHostProcCall    = 1u << 6,
    kHostNeedIntr    = 1u << 7,  // completion = !HOST_BUSY && (INTR || error)
    kHostKill        = 1u << 8,  // abort a timed-out transaction with HSTCNT.KILL
    kHostInuse       = 1u << 9,  // HSTSTS.INUSE hardware semaphore, released after each access
    kHostSpdWd       = 1u << 10, // SPD write disable: I2C block read needs the R/W bit set
    kHostNotify      = 1u << 11, // SMBus Host Notify receiver (polled)
    kHostI2cWrite    = 1u << 12, // I2C block write through the i2c_mode hook (i801 I2C_EN)
};

struct SmbusHost;

// Chip hooks around each transaction: semaphores, port multiplexing, firmware handshakes.
struct SmbusHostHooks {
    int32_t (*acquire)(SmbusHost& h, SmbusOp op, bool read);
    void    (*release)(SmbusHost& h, SmbusOp op, bool read);
    bool    (*i2c_mode)(SmbusHost& h, bool on); // optional: raw I2C framing for block writes
};

struct SmbusHost {
    Adapter  ad;
    uint16_t io = 0;                 // port base (x86 port I/O)
    volatile uint8_t* mmio = nullptr; // or memory-mapped register block
    uint32_t feat = 0;
    uint32_t settle_us = 250;        // first status poll after START (PIIX4 erratum)
    const SmbusHostHooks* hooks = nullptr;
    void*    chip = nullptr;
    uint32_t notify_count = 0;       // received Host Notify messages
    uint8_t  notify_addr = 0;
    uint16_t notify_data = 0;
    bool     warned_inuse = false;

    uint8_t rd(uint8_t off) const;
    void    wr(uint8_t off, uint8_t v) const;
};

// Wires h.ad to the shared engine and derives the functionality from h.feat.
void smbus_host_init(SmbusHost& h, const char* driver);

// Collects pending Host Notify messages (no interrupt handler: polled between requests).
void smbus_host_poll_notify(SmbusHost& h);

// x86 legacy port I/O; other architectures reach these controllers only through MMIO.
bool    port_io_available();
uint8_t port_in8(uint16_t port);
void    port_out8(uint16_t port, uint8_t v);

} // namespace i2c
