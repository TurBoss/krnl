// Shared Intel-style SMBus host controller engine, following Linux i2c-i801 and i2c-piix4
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "busses/smbus_host.h"

namespace i2c {

bool port_io_available() {
#if defined(__i386__) || defined(__x86_64__)
    return true;
#else
    return false;
#endif
}

uint8_t port_in8(uint16_t port) {
#if defined(__i386__) || defined(__x86_64__)
    uint8_t v;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
#else
    (void)port;
    return 0xFF;
#endif
}

void port_out8(uint16_t port, uint8_t v) {
#if defined(__i386__) || defined(__x86_64__)
    asm volatile("outb %0, %1" : : "a"(v), "Nd"(port));
#else
    (void)port;
    (void)v;
#endif
}

uint8_t SmbusHost::rd(uint8_t off) const {
    if (mmio) return mmio[off];
    return port_in8(static_cast<uint16_t>(io + off));
}

void SmbusHost::wr(uint8_t off, uint8_t v) const {
    if (mmio) {
        mmio[off] = v;
        return;
    }
    port_out8(static_cast<uint16_t>(io + off), v);
}

namespace {

enum : uint8_t {
    kCntIntrEn = 1u << 0, kCntKill = 1u << 1, kCntLastByte = 1u << 5, kCntStart = 1u << 6,
};
enum : uint8_t {
    kXactQuick = 0x00, kXactByte = 0x04, kXactByteData = 0x08, kXactWord = 0x0C,
    kXactProcCall = 0x10, kXactBlock = 0x14, kXactI2cBlock = 0x18, kXactBlockProc = 0x1C,
};
constexpr uint8_t kAuxCrc = 1u << 0, kAuxE32b = 1u << 1;
constexpr uint8_t kAuxStsCrce = 1u << 0;
constexpr uint8_t kStatusErrors = kStsFailed | kStsBusErr | kStsDevErr;
constexpr uint8_t kStatusFlags = kStsByteDone | kStsFailed | kStsBusErr | kStsDevErr | kStsIntr;
constexpr uint32_t kPollUs = 250;

// Returns the error bits (0 on success) or kErrTimedOut.
int32_t wait_intr(SmbusHost& h) {
    udelay(h.settle_us);
    for (uint32_t waited = h.settle_us;; waited += kPollUs) {
        const uint8_t s = h.rd(kSmbHstSts);
        const bool busy = (s & kStsHostBusy) != 0;
        if (!busy && (!(h.feat & kHostNeedIntr) || (s & (kStatusErrors | kStsIntr)))) {
            return s & kStatusErrors;
        }
        if (waited >= h.ad.timeout_us) return abi::kErrTimedOut;
        udelay(kPollUs);
    }
}

// Transaction ended with INTR instead of a final BYTE_DONE (QEMU pm_smbus does this).
constexpr int32_t kDoneByIntr = 0x1000;

int32_t wait_byte_done(SmbusHost& h) {
    for (uint32_t waited = 0;; waited += kPollUs) {
        udelay(kPollUs);
        const uint8_t s = h.rd(kSmbHstSts);
        if (s & (kStatusErrors | kStsByteDone)) return s & kStatusErrors;
        if ((s & (kStsIntr | kStsHostBusy)) == kStsIntr) return kDoneByIntr;
        if (waited >= h.ad.timeout_us) return abi::kErrTimedOut;
    }
}

int32_t check_pre(SmbusHost& h) {
    uint8_t s = h.rd(kSmbHstSts);
    if (s & kStsHostBusy) return abi::kI2cErrBusy;
    s &= kStatusFlags;
    if (s) {
        h.wr(kSmbHstSts, s);
        if (h.rd(kSmbHstSts) & kStatusFlags) return abi::kI2cErrBusy;
    }
    if (h.feat & kHostPec) {
        const uint8_t a = h.rd(kSmbAuxSts) & kAuxStsCrce;
        if (a) h.wr(kSmbAuxSts, a);
    }
    return 0;
}

bool pec_error(SmbusHost& h) {
    if (!(h.feat & kHostPec)) return false;
    const uint8_t a = h.rd(kSmbAuxSts) & kAuxStsCrce;
    if (a) h.wr(kSmbAuxSts, a);
    return a != 0;
}

int32_t check_post(SmbusHost& h, int32_t st) {
    if (st == abi::kErrTimedOut) {
        if (h.feat & kHostKill) {
            h.wr(kSmbHstCnt, kCntKill);
            (void)wait_intr(h);
            h.wr(kSmbHstCnt, 0);
        }
        return abi::kErrTimedOut;
    }
    if (st < 0) return st;
    int32_t r = 0;
    if (st & kStsFailed) r = abi::kI2cErrProto;
    if (st & kStsDevErr) r = pec_error(h) ? abi::kI2cErrPec : abi::kI2cErrNak;
    if (st & kStsBusErr) r = abi::kI2cErrArbLost;
    return r;
}

int32_t transaction(SmbusHost& h, uint8_t xact) {
    h.wr(kSmbHstCnt, xact);
    h.wr(kSmbHstCnt, static_cast<uint8_t>(xact | kCntStart));
    return wait_intr(h);
}

void set_addr(SmbusHost& h, uint16_t addr, bool read) {
    h.wr(kSmbHstAdd, static_cast<uint8_t>((addr << 1) | (read ? 1u : 0u)));
}

int32_t simple(SmbusHost& h, uint16_t addr, bool read, uint8_t cmd, SmbusOp op, SmbusData* d) {
    uint8_t xact;
    switch (op) {
    case SmbusOp::kQuick:
        set_addr(h, addr, read);
        xact = kXactQuick;
        break;
    case SmbusOp::kByte:
        set_addr(h, addr, read);
        if (!read) h.wr(kSmbHstCmd, cmd);
        xact = kXactByte;
        break;
    case SmbusOp::kByteData:
        set_addr(h, addr, read);
        h.wr(kSmbHstCmd, cmd);
        if (!read) h.wr(kSmbHstDat0, d->byte);
        xact = kXactByteData;
        break;
    case SmbusOp::kWordData:
        set_addr(h, addr, read);
        h.wr(kSmbHstCmd, cmd);
        if (!read) {
            h.wr(kSmbHstDat0, static_cast<uint8_t>(d->word));
            h.wr(kSmbHstDat1, static_cast<uint8_t>(d->word >> 8));
        }
        xact = kXactWord;
        break;
    case SmbusOp::kProcCall:
        set_addr(h, addr, false);
        h.wr(kSmbHstCmd, cmd);
        h.wr(kSmbHstDat0, static_cast<uint8_t>(d->word));
        h.wr(kSmbHstDat1, static_cast<uint8_t>(d->word >> 8));
        read = true;
        xact = kXactProcCall;
        break;
    default:
        return abi::kErrNotImpl;
    }
    const int32_t st = transaction(h, xact);
    if (st || !read || op == SmbusOp::kQuick) return st;
    if (op == SmbusOp::kWordData || op == SmbusOp::kProcCall) {
        d->word = static_cast<uint16_t>(h.rd(kSmbHstDat0) | (h.rd(kSmbHstDat1) << 8));
    } else {
        d->byte = h.rd(kSmbHstDat0);
    }
    return 0;
}

int32_t block_len(SmbusHost& h) {
    const uint8_t len = h.rd(kSmbHstDat0);
    return (len < 1 || len > kBlockMax) ? abi::kI2cErrProto : len;
}

// Whole block through the controller buffer (i801 E32B or PIIX4).
int32_t block_buffered(SmbusHost& h, bool read, SmbusOp op, SmbusData* d) {
    const bool e32b = (h.feat & kHostBlockBuffer) != 0;
    if (e32b) h.wr(kSmbAuxCtl, static_cast<uint8_t>(h.rd(kSmbAuxCtl) | kAuxE32b));
    if (!read) {
        h.wr(kSmbHstDat0, d->block[0]);
        (void)h.rd(kSmbHstCnt);
        for (uint32_t i = 1; i <= d->block[0]; ++i) h.wr(kSmbBlkDat, d->block[i]);
    }
    int32_t st = transaction(h, op == SmbusOp::kBlockProcCall ? kXactBlockProc : kXactBlock);
    if (st == 0 && (read || op == SmbusOp::kBlockProcCall)) {
        const int32_t len = block_len(h);
        if (len < 0) {
            st = len;
        } else {
            d->block[0] = static_cast<uint8_t>(len);
            (void)h.rd(kSmbHstCnt);
            for (int32_t i = 1; i <= len; ++i) d->block[i] = h.rd(kSmbBlkDat);
        }
    }
    if (e32b) h.wr(kSmbAuxCtl, static_cast<uint8_t>(h.rd(kSmbAuxCtl) & ~kAuxE32b));
    return st;
}

// BYTE_DONE handshake: block data without buffer and I2C block read.
int32_t block_bytewise(SmbusHost& h, bool read, SmbusOp op, SmbusData* d) {
    constexpr uint32_t kLenUnknown = 0xFFFFu;
    uint32_t len = (read && op == SmbusOp::kBlockData) ? kLenUnknown : d->block[0];
    if (!read) {
        h.wr(kSmbHstDat0, static_cast<uint8_t>(len));
        h.wr(kSmbBlkDat, d->block[1]);
    }
    uint8_t xact = (op == SmbusOp::kI2cBlockData && read) ? kXactI2cBlock : kXactBlock;
    if (len == 1 && read) xact |= kCntLastByte;
    h.wr(kSmbHstCnt, static_cast<uint8_t>(xact | kCntStart));
    for (uint32_t i = 1; i <= len; ++i) {
        const int32_t st = wait_byte_done(h);
        if (st == kDoneByIntr) {
            if (!read || i != len) return abi::kI2cErrProto;
            d->block[i] = h.rd(kSmbBlkDat);
            return 0;
        }
        if (st) return st;
        if (len == kLenUnknown) {
            const int32_t l = block_len(h);
            if (l < 0) {
                for (uint32_t n = 0; n < 1000u && (h.rd(kSmbHstSts) & kStsHostBusy); ++n) h.wr(kSmbHstSts, kStsByteDone);
                h.wr(kSmbHstSts, kStsIntr);
                return l;
            }
            len = static_cast<uint32_t>(l);
            d->block[0] = static_cast<uint8_t>(len);
        }
        if (read) {
            d->block[i] = h.rd(kSmbBlkDat);
            if (i == len - 1) h.wr(kSmbHstCnt, static_cast<uint8_t>(xact | kCntLastByte));
        } else if (i + 1 <= len) {
            h.wr(kSmbBlkDat, d->block[i + 1]);
        }
        h.wr(kSmbHstSts, kStsByteDone);
    }
    return wait_intr(h);
}

int32_t block(SmbusHost& h, uint16_t addr, bool read, uint8_t cmd, SmbusOp op, SmbusData* d) {
    if (!(read && op == SmbusOp::kBlockData) && (d->block[0] < 1 || d->block[0] > kBlockMax)) return abi::kI2cErrProto;
    set_addr(h, addr, op == SmbusOp::kBlockProcCall ? false : read);
    h.wr(kSmbHstCmd, cmd);
    if (h.feat & (kHostBlockBuffer | kHostBlockFifo)) return block_buffered(h, read, op, d);
    if (op == SmbusOp::kBlockProcCall) return abi::kErrNotImpl;
    return block_bytewise(h, read, op, d);
}

int32_t i2c_block(SmbusHost& h, uint16_t addr, bool read, uint8_t cmd, SmbusData* d) {
    if (d->block[0] < 1 || d->block[0] > kBlockMax) return abi::kI2cErrProto;
    if (!read) {
        // Block data framing without the count byte while I2C_EN is set (Linux i801).
        if (!(h.feat & kHostI2cWrite) || !h.hooks || !h.hooks->i2c_mode || !h.hooks->i2c_mode(h, true)) {
            return abi::kErrNotImpl;
        }
        set_addr(h, addr, false);
        h.wr(kSmbHstCmd, cmd);
        const int32_t st = block_bytewise(h, false, SmbusOp::kI2cBlockData, d);
        h.hooks->i2c_mode(h, false);
        return st;
    }
    if (!(h.feat & kHostI2cRead)) return abi::kErrNotImpl;
    // ICH5 datasheet: R/W clear even for reads, except with SPD write disable (Lynx Point+).
    set_addr(h, addr, (h.feat & kHostSpdWd) ? read : false);
    h.wr(kSmbHstDat1, cmd);
    return block_bytewise(h, true, SmbusOp::kI2cBlockData, d);
}

int32_t host_xfer(Adapter& ad, uint16_t addr, uint16_t flags, bool read, uint8_t cmd, SmbusOp op, SmbusData* d) {
    SmbusHost& h = *static_cast<SmbusHost*>(ad.priv);
    if (h.hooks && h.hooks->acquire) {
        const int32_t r = h.hooks->acquire(h, op, read);
        if (r < 0) return r;
    }
    int32_t r = check_pre(h);
    if (r == 0) {
        const bool hwpec = (h.feat & kHostPec) && (flags & kXferPec) && op != SmbusOp::kQuick &&
                           op != SmbusOp::kI2cBlockData;
        if (h.feat & kHostPec) {
            const uint8_t aux = h.rd(kSmbAuxCtl);
            h.wr(kSmbAuxCtl, static_cast<uint8_t>(hwpec ? (aux | kAuxCrc) : (aux & ~kAuxCrc)));
        }
        if (op == SmbusOp::kBlockData || op == SmbusOp::kBlockProcCall) {
            r = block(h, addr, read, cmd, op, d);
        } else if (op == SmbusOp::kI2cBlockData) {
            r = i2c_block(h, addr, read, cmd, d);
        } else {
            r = simple(h, addr, read, cmd, op, d);
        }
        r = check_post(h, r);
        // Some BIOSes misbehave with PEC left enabled (Linux i801_access).
        if (hwpec) h.wr(kSmbAuxCtl, static_cast<uint8_t>(h.rd(kSmbAuxCtl) & ~kAuxCrc));
        // Release INUSE for firmware/ACPI and clear the remaining status flags.
        const uint8_t clr = (h.feat & kHostInuse) ? (kStsInuse | kStatusFlags) : (h.rd(kSmbHstSts) & kStatusFlags);
        if (clr) h.wr(kSmbHstSts, clr);
    }
    if (h.hooks && h.hooks->release) h.hooks->release(h, op, read);
    return r;
}

const AdapterOps kHostOps = {nullptr, host_xfer};

} // namespace

void smbus_host_init(SmbusHost& h, const char* driver) {
    h.ad.ops = &kHostOps;
    h.ad.priv = &h;
    h.ad.driver = driver;
    h.ad.io_base = h.io;
    uint32_t f = abi::kI2cFuncQuick | abi::kI2cFuncSmbusByte | abi::kI2cFuncSmbusByteData | abi::kI2cFuncSmbusWordData;
    if (h.feat & kHostProcCall) f |= abi::kI2cFuncProcCall;
    if (h.feat & (kHostBlockBuffer | kHostBlockFifo | kHostByteByByte)) f |= abi::kI2cFuncSmbusBlockData;
    if ((h.feat & kHostBlockProc) && (h.feat & (kHostBlockBuffer | kHostBlockFifo))) f |= abi::kI2cFuncBlockProcCall;
    if (h.feat & kHostI2cRead) f |= abi::kI2cFuncReadI2cBlock;
    if (h.feat & kHostI2cWrite) f |= abi::kI2cFuncWriteI2cBlock;
    if (h.feat & kHostPec) f |= abi::kI2cFuncSmbusPec;
    if (h.feat & kHostNotify) f |= abi::kI2cFuncHostNotify;
    h.ad.hw_func = f;
}

void smbus_host_poll_notify(SmbusHost& h) {
    if (!(h.feat & kHostNotify)) return;
    if (!(h.rd(kSmbSlvSts) & 0x01u)) return;
    h.notify_addr = static_cast<uint8_t>(h.rd(kSmbNtfdAdd) >> 1);
    h.notify_data = static_cast<uint16_t>(h.rd(kSmbNtfdDat) | (h.rd(kSmbNtfdDat + 1) << 8));
    ++h.notify_count;
    h.wr(kSmbSlvSts, 0x01u);
}

} // namespace i2c
