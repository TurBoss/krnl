// Ingenic JZ4780 MSC (MMC/SD/SDIO host controller): registers, commands and FIFO transfers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/hwio.h"

namespace usr {

namespace ingenic_msc {

// Registers and bits: Linux drivers/mmc/host/jz4740_mmc.c:30-112
constexpr uint32_t kStrpcl = 0x00u, kStatus = 0x04u, kClkrt = 0x08u, kCmdat = 0x0Cu;
constexpr uint32_t kBlklen = 0x18u, kNob = 0x1Cu, kImask = 0x24u, kIreg = 0x28u;
constexpr uint32_t kCmd = 0x2Cu, kArg = 0x30u, kResFifo = 0x34u, kRxFifo = 0x38u, kTxFifo = 0x3Cu;
constexpr uint32_t kLpm = 0x40u, kDmac = 0x44u, kRegEnd = 0x48u;

constexpr uint32_t kStrpclReset = 1u << 3, kStrpclStartOp = 1u << 2, kStrpclClockStart = 2u, kStrpclClockStop = 1u;

constexpr uint32_t kStatusResetting = 1u << 15, kStatusSdioInt = 1u << 14, kStatusClkEn = 1u << 8, kStatusFifoEmpty = 1u << 6;
constexpr uint32_t kStatusCrcRes = 1u << 5, kStatusTimeoutRes = 1u << 1;
constexpr uint32_t kStatusReadErr = (1u << 4) | (1u << 0), kStatusWriteErr = (1u << 3) | (1u << 2);

constexpr uint32_t kCmdatBus4 = 1u << 10, kCmdatInit = 1u << 7, kCmdatBusy = 1u << 6;
constexpr uint32_t kCmdatWrite = 1u << 4, kCmdatData = 1u << 3;
constexpr uint32_t kRspNone = 0u, kRspR1 = 1u, kRspR2 = 2u, kRspR3 = 3u, kRspMask = 7u;

constexpr uint32_t kIrqSdio = 1u << 7, kIrqTxReq = 1u << 6, kIrqRxReq = 1u << 5;
constexpr uint32_t kIrqEndCmd = 1u << 2, kIrqPrgDone = 1u << 1, kIrqDataDone = 1u << 0;

// Above 25 MHz: drive and sample a quarter phase late; the clock stops while the bus idles (jz4740_mmc.c:906)
constexpr uint32_t kLpmFast = (1u << 31) | (1u << 29) | (1u << 0);

constexpr uint32_t kMaxClkDiv = 7u;       // CLKRT divides by 2^n
constexpr uint32_t kFifoBytes = 32u;      // a FIFO request stands for eight words (jz4740_mmc.c:527,571)
constexpr uint32_t kCmdTimeoutMs = 1000u, kDataTimeoutMs = 5000u;

} // namespace ingenic_msc

// `Wait` is bool(uint32_t ms, auto done): returns once done() holds, false after ms.
struct IngenicMsc {
    volatile uint8_t* regs = nullptr;
    uint32_t module_hz = 0;
    uint32_t bus_hz = 0;
    uint32_t bus_width = 0;   // CMDAT bits
    uint32_t last_cmd = 0, last_status = 0;
    bool send_init = false;
    bool wait_irq = true;     // the awaited flag reaches the interrupt line; else IMASK stays as it is

    uint32_t r32(uint32_t off) const { return mmio_le_r32(at(off)); }
    uint32_t r16(uint32_t off) const { return mmio_le_r16(at(off)); }
    void w32(uint32_t off, uint32_t v) { mmio_le_w32(at(off), v); }
    void w16(uint32_t off, uint32_t v) { mmio_le_w16(at(off), static_cast<uint16_t>(v)); }
    void w8(uint32_t off, uint32_t v) { mmio_w8(at(off), static_cast<uint8_t>(v)); }

    // `fail` are STATUS bits that end the wait as well.
    template <class Wait> bool wait_flag(Wait&& wait, uint32_t flag, uint32_t fail, uint32_t ms) {
        using namespace ingenic_msc;
        if (wait_irq) w32(kImask, ~flag);
        const bool done = wait(ms, [&] { return (r32(kIreg) & flag) || (r32(kStatus) & fail); });
        if (wait_irq) w32(kImask, ~0u);
        last_status = r32(kStatus);
        return done && !(last_status & fail);
    }

    bool clock_stop() {
        using namespace ingenic_msc;
        w16(kStrpcl, kStrpclClockStop);
        for (uint32_t i = 0; i < 100000u; ++i)
            if (!(r32(kStatus) & kStatusClkEn)) return true;
        return false;
    }

    void set_clock(uint32_t hz) {
        using namespace ingenic_msc;
        uint32_t div = 0, rate = module_hz;
        for (; rate > hz && div < kMaxClkDiv; ++div) rate >>= 1;
        (void)clock_stop();
        w16(kClkrt, div);
        w32(kLpm, rate > 25'000'000u ? kLpmFast : 0u);
        bus_hz = rate;
    }

    template <class Wait> bool host_reset(Wait&& wait) {
        using namespace ingenic_msc;
        w16(kStrpcl, kStrpclReset);
        if (!wait(100u, [&] { return !(r32(kStatus) & kStatusResetting); })) return false;
        w32(kImask, ~0u);
        w32(kIreg, ~0u);
        w32(kDmac, 0u);
        if (bus_hz) set_clock(bus_hz);
        return true;
    }

    // `flags`: response format, kCmdatBusy, kCmdatData and kCmdatWrite. R2 fills four words, bits 127:96 first.
    template <class Wait> bool command(Wait&& wait, uint32_t op, uint32_t arg, uint32_t flags, uint32_t* resp = nullptr,
                                       uint32_t blocks = 0, uint32_t block_bytes = 512u) {
        using namespace ingenic_msc;
        last_cmd = op;
        if (!clock_stop()) {
            last_status = r32(kStatus);
            return false;
        }
        uint32_t cmdat = bus_width | flags;
        if (send_init) cmdat |= kCmdatInit;
        send_init = false;
        if (flags & kCmdatData) {
            w16(kBlklen, block_bytes);
            w16(kNob, blocks);
        }
        w32(kIreg, kIrqEndCmd | kIrqPrgDone | kIrqDataDone);
        w8(kCmd, op);
        w32(kArg, arg);
        w32(kCmdat, cmdat);
        w16(kStrpcl, kStrpclClockStart | kStrpclStartOp);

        const uint32_t rsp = flags & kRspMask;
        const uint32_t fail = rsp == kRspNone ? 0u : rsp == kRspR3 ? kStatusTimeoutRes : kStatusTimeoutRes | kStatusCrcRes;
        const bool ok = wait_flag(wait, kIrqEndCmd, fail, kCmdTimeoutMs);
        w32(kIreg, kIrqEndCmd);
        if (!ok) return false;

        if (rsp == kRspR2) {
            uint32_t word = r16(kResFifo);
            for (uint32_t i = 0; i < 4u; ++i) {
                uint32_t v = word << 24;
                word = r16(kResFifo);
                v |= word << 8;
                word = r16(kResFifo);
                v |= word >> 8;
                if (resp) resp[i] = v;
            }
        } else if (rsp != kRspNone) {
            uint32_t v = r16(kResFifo) << 24;
            v |= r16(kResFifo) << 8;
            v |= r16(kResFifo) & 0xFFu;
            if (resp) resp[0] = v;
        }
        if (flags & kCmdatBusy) {
            const bool idle = wait_flag(wait, kIrqPrgDone, 0u, kDataTimeoutMs);
            w32(kIreg, kIrqPrgDone);
            return idle;
        }
        return true;
    }

    // The last word of a length that is no multiple of four holds the rest in its low bytes.
    template <class Wait> bool read_data(Wait&& wait, uint8_t* buf, uint32_t bytes) {
        using namespace ingenic_msc;
        for (uint32_t done = 0; done < bytes;) {
            if (!wait_flag(wait, kIrqRxReq, kStatusReadErr, kDataTimeoutMs)) return false;
            const uint32_t end = bytes - done < kFifoBytes ? bytes : done + kFifoBytes;
            for (; end - done >= 4u; done += 4u) abi::wr_le32(buf + done, r32(kRxFifo));
            if (done < end)
                for (uint32_t v = r32(kRxFifo); done < end; ++done, v >>= 8) buf[done] = static_cast<uint8_t>(v);
        }
        // at times one word more than requested is in the FIFO (jz4740_mmc.c:617)
        for (uint32_t i = 0; i < 1000u && !(r32(kStatus) & kStatusFifoEmpty); ++i) (void)r32(kRxFifo);
        return true;
    }

    template <class Wait> bool write_data(Wait&& wait, const uint8_t* buf, uint32_t bytes) {
        using namespace ingenic_msc;
        for (uint32_t done = 0; done < bytes;) {
            if (!wait_flag(wait, kIrqTxReq, kStatusWriteErr, kDataTimeoutMs)) return false;
            const uint32_t end = bytes - done < kFifoBytes ? bytes : done + kFifoBytes;
            for (; end - done >= 4u; done += 4u) w32(kTxFifo, abi::rd_le32(buf + done));
            if (done < end) {
                uint32_t v = 0;
                for (uint32_t shift = 0; done < end; ++done, shift += 8u) v |= static_cast<uint32_t>(buf[done]) << shift;
                w32(kTxFifo, v);
            }
        }
        return true;
    }

    template <class Wait> bool data_end(Wait&& wait, bool write) {
        using namespace ingenic_msc;
        const bool ok = wait_flag(wait, kIrqDataDone, write ? kStatusWriteErr : kStatusReadErr, kDataTimeoutMs);
        w32(kIreg, kIrqDataDone);
        return ok;
    }

private:
    uintptr_t at(uint32_t off) const { return reinterpret_cast<uintptr_t>(regs) + off; }
};

} // namespace usr
