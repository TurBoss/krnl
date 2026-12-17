// SMBus host interface in the registers of an ACPI embedded controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "busses/ec_smbus.h"

namespace i2c {

namespace {

// ACPI 6.5, 12.9
enum Reg : uint8_t { kProtocol = 0x00, kStatus = 0x01, kAddress = 0x02, kCommand = 0x03, kData = 0x04, kCount = 0x24, kAlarmAddress = 0x25 };
constexpr uint8_t kAlarm = 0x40, kCode = 0x1F, kPec = 0x80;
constexpr uint32_t kWaitMs = 1000;

uint8_t protocol(SmbusOp op, bool read) {
    const uint8_t r = read ? 1 : 0;
    switch (op) {
    case SmbusOp::kQuick: return static_cast<uint8_t>(0x02 | r);
    case SmbusOp::kByte: return static_cast<uint8_t>(0x04 | r);
    case SmbusOp::kByteData: return static_cast<uint8_t>(0x06 | r);
    case SmbusOp::kWordData: return static_cast<uint8_t>(0x08 | r);
    case SmbusOp::kBlockData: return static_cast<uint8_t>(0x0A | r);
    case SmbusOp::kProcCall: return 0x0C;
    case SmbusOp::kBlockProcCall: return 0x0D;
    default: return 0;
    }
}

int32_t error(uint8_t code) {
    switch (code) {
    case 0x00: return 0;
    case 0x10: return abi::kI2cErrNak;
    case 0x12: case 0x17: return abi::kI2cErrDenied;
    case 0x18: return abi::kErrTimedOut;
    case 0x19: return abi::kErrNotImpl;
    case 0x1A: return abi::kI2cErrBusy;
    case 0x1F: return abi::kI2cErrPec;
    default: return abi::kI2cErrProto;
    }
}

struct Pairs {
    uint8_t b[2 * (kBlockMax + 4)];
    uint32_t n = 0;
    void add(uint32_t reg, uint8_t v) { b[n++] = static_cast<uint8_t>(reg), b[n++] = v; }
};

int32_t wait_idle(EcSmbus& b, int32_t late) {
    for (uint32_t t = 0; t < kWaitMs; ++t) {
        uint8_t p = 0;
        if (!b.read(b.ctx, b.base + kProtocol, &p, 1)) return abi::kErrIo;
        if (!p) return 0;
        b.sleep_ms(b.ctx, 1);
    }
    return late;
}

// The controller keeps one alarm until its flag is cleared.
bool take_alarm(EcSmbus& b) {
    uint8_t a[3];
    if (!b.read(b.ctx, b.base + kAlarmAddress, a, sizeof(a))) return false;
    b.host.notify_addr = static_cast<uint8_t>(a[0] >> 1);
    b.host.notify_data = static_cast<uint16_t>(a[1] | a[2] << 8);
    ++b.host.notify_count;
    Pairs clear;
    clear.add(b.base + kStatus, 0);
    return b.write(b.ctx, clear.b, clear.n);
}

int32_t transfer(Adapter& ad, uint16_t addr, uint16_t flags, bool read, uint8_t cmd, SmbusOp op, SmbusData* data) {
    EcSmbus& b = *static_cast<EcSmbus*>(ad.priv);
    const bool call = op == SmbusOp::kProcCall || op == SmbusOp::kBlockProcCall;
    const bool block = op == SmbusOp::kBlockData || op == SmbusOp::kBlockProcCall;
    const bool word = op == SmbusOp::kWordData || op == SmbusOp::kProcCall;
    if (const int32_t r = wait_idle(b, abi::kI2cErrBusy); r < 0) return r;

    Pairs p;
    p.add(b.base + kAddress, static_cast<uint8_t>(addr << 1));
    p.add(b.base + kCommand, cmd);
    if (!read || call) {
        if (op == SmbusOp::kByteData) p.add(b.base + kData, data->byte);
        if (word) p.add(b.base + kData, static_cast<uint8_t>(data->word)), p.add(b.base + kData + 1u, static_cast<uint8_t>(data->word >> 8));
        if (block) {
            if (!data->block[0] || data->block[0] > kBlockMax) return abi::kErrInval;
            for (uint32_t i = 0; i < data->block[0]; ++i) p.add(b.base + kData + i, data->block[1 + i]);
            p.add(b.base + kCount, data->block[0]);
        }
    }
    p.add(b.base + kProtocol, static_cast<uint8_t>(protocol(op, read) | (flags & kXferPec ? kPec : 0))); // starts it
    if (!b.write(b.ctx, p.b, p.n)) return abi::kErrIo;
    if (const int32_t r = wait_idle(b, abi::kErrTimedOut); r < 0) return r;

    uint8_t status = 0;
    if (!b.read(b.ctx, b.base + kStatus, &status, 1)) return abi::kErrIo;
    int32_t r = error(status & kCode);
    if (r == 0 && (read || call)) {
        uint8_t v[2] = {};
        if (block) {
            bool ok = b.read(b.ctx, b.base + kCount, v, 1);
            if (ok && (!v[0] || v[0] > kBlockMax)) r = abi::kI2cErrProto;
            else if (ok) ok = b.read(b.ctx, b.base + kData, data->block + 1, data->block[0] = v[0]);
            if (!ok) r = abi::kErrIo;
        } else if (op != SmbusOp::kQuick) {
            if (!b.read(b.ctx, b.base + kData, v, word ? 2 : 1)) r = abi::kErrIo;
            else if (word) data->word = static_cast<uint16_t>(v[0] | v[1] << 8);
            else data->byte = v[0];
        }
    }
    if ((status & kAlarm) && !take_alarm(b) && r == 0) r = abi::kErrIo;
    return r;
}

constexpr AdapterOps kOps = {nullptr, transfer};

} // namespace

void ec_smbus_init(EcSmbus& b, const char* name, bool pec) {
    Adapter& ad = b.host.ad;
    ad.ops = &kOps;
    ad.priv = &b;
    ad.hw_func = abi::kI2cFuncQuick | abi::kI2cFuncSmbusByte | abi::kI2cFuncSmbusByteData | abi::kI2cFuncSmbusWordData |
                 abi::kI2cFuncSmbusBlockData | abi::kI2cFuncProcCall | (pec ? abi::kI2cFuncSmbusPec | abi::kI2cFuncBlockProcCall : 0u);
    ad.io_base = b.base;
    ad.driver = abi::kI2cDriverAcpiEc;
    ad.detect = false;
    set_name(ad, name);
}

} // namespace i2c
