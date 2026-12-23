// NVIDIA Tegra20/30 I2C controller in packet mode, polled, as DDC adapter of the generic I2C core
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers and packet protocol documented by Linux drivers/i2c/busses/i2c-tegra.c (tegra20_i2c_regs, tegra30_i2c_hw).
// The pinmux of the bus is used as the bootloader left it.

#include "drivers/nvidia-tegra/ddc.h"
#include "drivers/nvidia-tegra/disp_clk.h"
#include "drivers/common/edid.h"

namespace fb::tegra {
namespace {

constexpr uint32_t kCnfg = 0x000, kSlCnfg = 0x020, kSlAddr1 = 0x02c, kSlAddr2 = 0x030;
constexpr uint32_t kTxFifo = 0x050, kRxFifo = 0x054, kFifoControl = 0x05c, kFifoStatus = 0x060;
constexpr uint32_t kIntMask = 0x064, kIntStatus = 0x068, kClkDivisor = 0x06c;

constexpr uint32_t kCnfgPacketMode = 1u << 10, kCnfgNewMasterFsm = 1u << 11, kCnfgDebounce2 = 2u << 12;
constexpr uint32_t kSlCnfgNack = 1u << 1, kSlCnfgNewSl = 1u << 2;
constexpr uint32_t kFifoTxFlush = 1u << 1, kFifoRxFlush = 1u << 0;
constexpr uint32_t kFifoTrig = (8u - 1) << 5 | (1u - 1) << 2; // TX trigger 8 words, RX 1 word
constexpr uint32_t kIntXferComplete = 1u << 7, kIntNoAck = 1u << 3, kIntArbLost = 1u << 2;
constexpr uint32_t kIntTxReq = 1u << 1, kIntRxReq = 1u << 0;
// Tegra20/30: HS divisor 3, standard/fast divisor 0, tlow 4 + thigh 2 (Linux i2c-tegra.c:1763-1862)
constexpr uint32_t kClkDivisorValue = (0u << 16) | 3u;
constexpr uint32_t kClkMultiplier = (4 + 2 + 2) * (0 + 1);

constexpr uint32_t kHdrProtocolI2c = 1u << 4, kHdrPacketId1 = 1u << 16;
constexpr uint32_t kHdrRead = 1u << 19, kHdrIe = 1u << 17, kHdrRepeatStart = 1u << 16;
constexpr uint32_t kMaxLen = 4096, kHeaderBytes = 12;

struct Ctl {
    uint32_t phys, clk, src;
};
// Linux arch/arm/boot/dts/nvidia/tegra20.dtsi:561-620, tegra30.dtsi i2c nodes; the Tegra20 DVC at 0x7000d000 differs
constexpr Ctl kT20[] = {{0x7000c000u, 12, 0x124}, {0x7000c400u, 54, 0x198}, {0x7000c500u, 67, 0x1b8}};
constexpr Ctl kT30[] = {{0x7000c000u, 12, 0x124}, {0x7000c400u, 54, 0x198}, {0x7000c500u, 67, 0x1b8},
                        {0x7000c700u, 103, 0x3c4}, {0x7000d000u, 47, 0x128}};

uint32_t r32(const I2cBus& b, uint32_t off) { return rd(b.base + off); }
void w32(const I2cBus& b, uint32_t off, uint32_t v) { wr(b.base + off, v); }

bool poll_clear(const I2cBus& b, uint32_t off, uint32_t mask) {
    for (uint32_t i = 0; i < 10000; ++i) {
        if (!(r32(b, off) & mask)) return true;
        delay_us(10);
    }
    return false;
}

bool flush_fifos(const I2cBus& b) {
    w32(b, kFifoControl, r32(b, kFifoControl) | kFifoTxFlush | kFifoRxFlush);
    return poll_clear(b, kFifoControl, kFifoTxFlush | kFifoRxFlush);
}

// FIFO words carry the bytes in ascending order from bit 0
uint32_t pack_word(const uint8_t* p, uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v |= uint32_t{p[i]} << (8 * i);
    return v;
}

void unpack_word(uint32_t v, uint8_t* p, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

int32_t fail(I2cBus& b, int32_t err) {
    // Linux tegra_i2c_disable_packet_mode: two bus clocks for the STOP, then reinitialize
    delay_us((2000000 + b.bus_hz - 1) / b.bus_hz);
    w32(b, kCnfg, r32(b, kCnfg) & ~kCnfgPacketMode);
    (void)i2c_bus_reset(b);
    return err;
}

int32_t xfer_msg(I2cBus& b, const i2c::Msg& m, bool last) {
    const bool read = m.flags & abi::kI2cMsgRead;
    if (!m.len || m.len > (read ? kMaxLen : kMaxLen - kHeaderBytes) || (m.flags & abi::kI2cMsgTen)) return abi::kErrInval;
    if (!flush_fifos(b)) return fail(b, abi::kErrTimedOut);
    w32(b, kFifoControl, kFifoTrig);
    w32(b, kIntStatus, r32(b, kIntStatus));
    w32(b, kIntMask, kIntNoAck | kIntArbLost | (read ? kIntRxReq : kIntTxReq));
    w32(b, kTxFifo, kHdrProtocolI2c | kHdrPacketId1);
    w32(b, kTxFifo, m.len - 1u);
    w32(b, kTxFifo, kHdrIe | (last ? 0 : kHdrRepeatStart) | (uint32_t{m.addr} << 1) | (read ? kHdrRead : 0));

    uint32_t done = 0;
    // Linux xfer_time: 100 ms plus 9 bits per byte with START and STOP, polled in 10 us steps
    const uint64_t bits = (uint64_t{m.len} + (read ? 0 : kHeaderBytes)) * 9 + 2;
    const uint64_t limit = 10000 + bits * 100000 / b.bus_hz;
    for (uint64_t t = 0; t <= limit; ++t) {
        const uint32_t st = r32(b, kIntStatus);
        if (st & (kIntNoAck | kIntArbLost)) {
            w32(b, kIntStatus, st);
            w32(b, kIntMask, 0);
            return fail(b, (st & kIntNoAck) ? abi::kI2cErrNak : abi::kI2cErrArbLost);
        }
        const uint32_t fs = r32(b, kFifoStatus);
        if (read) {
            for (uint32_t words = fs & 0xf; words && done < m.len; --words) {
                const uint32_t n = m.len - done < 4 ? m.len - done : 4;
                unpack_word(r32(b, kRxFifo), m.buf + done, n);
                done += n;
            }
        } else {
            for (uint32_t space = (fs >> 4) & 0xf; space && done < m.len; --space) {
                const uint32_t n = m.len - done < 4 ? m.len - done : 4;
                w32(b, kTxFifo, pack_word(m.buf + done, n));
                done += n;
            }
        }
        if ((st & kIntXferComplete) && done == m.len) {
            w32(b, kIntStatus, st);
            w32(b, kIntMask, 0);
            return 0;
        }
        delay_us(10);
    }
    w32(b, kIntMask, 0);
    return fail(b, abi::kErrTimedOut);
}

int32_t master_xfer(i2c::Adapter& ad, i2c::Msg* msgs, size_t n) {
    I2cBus& b = *static_cast<I2cBus*>(ad.priv);
    for (size_t i = 0; i < n; ++i) {
        // Messages without kI2cMsgNoStart: repeated START between them, STOP after the last
        if (msgs[i].flags & abi::kI2cMsgNoStart) return abi::kErrNotImpl;
        const int32_t r = xfer_msg(b, msgs[i], i + 1 == n);
        if (r < 0) return r;
    }
    return static_cast<int32_t>(n);
}

constexpr i2c::AdapterOps kOps = {master_xfer, nullptr};

} // namespace

bool i2c_bus_init(I2cBus& b, const Soc& s, uintptr_t va, uint32_t phys, uint32_t bus_hz) {
    b = I2cBus{};
    const Ctl* tab = s.t30() ? kT30 : kT20;
    const size_t n = s.t30() ? sizeof(kT30) / sizeof(kT30[0]) : sizeof(kT20) / sizeof(kT20[0]);
    for (size_t i = 0; i < n; ++i)
        if (tab[i].phys == phys) b.clk = tab[i].clk, b.src_reg = tab[i].src;
    if (!b.clk || !va) return false;
    b.soc = &s;
    b.base = va;
    b.bus_hz = bus_hz ? bus_hz : 100000;
    b.ad.ops = &kOps;
    b.ad.priv = &b;
    b.ad.hw_func = abi::kI2cFuncI2c;
    b.ad.no_zero_len = true;
    b.ad.detect = false;
    b.ad.driver = "nvidia-tegra";
    i2c::set_name(b.ad, "tegra-ddc", nullptr, phys);
    return i2c_bus_reset(b);
}

bool i2c_bus_reset(I2cBus& b) {
    const Soc& s = *b.soc;
    rst_assert(s, b.clk, true);
    clk_enable(s, b.clk, true);
    if (!clk::i2c_clk_set(s, b.src_reg, b.bus_hz * kClkMultiplier)) return false;
    delay_us(2);
    rst_assert(s, b.clk, false);
    w32(b, kCnfg, kCnfgNewMasterFsm | kCnfgPacketMode | kCnfgDebounce2);
    w32(b, kIntMask, 0);
    w32(b, kClkDivisor, kClkDivisorValue);
    w32(b, kSlCnfg, r32(b, kSlCnfg) | kSlCnfgNack | kSlCnfgNewSl);
    w32(b, kSlAddr1, 0xfc);
    w32(b, kSlAddr2, 0x00);
    return flush_fifos(b);
}

bool ddc_read_edid(I2cBus& b, gpu::Vec<uint8_t>& out) { return edid_read_all(b.ad, out); }

} // namespace fb::tegra
