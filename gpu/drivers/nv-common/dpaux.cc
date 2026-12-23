// NVIDIA G94+ DisplayPort AUX channel: native and I2C-over-AUX transactions, DPCD access and EDID over AUX
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers per envytools rnndb/io/pnvio.xml AUXCH (0xe4c0 + ch * 0x50), the sequence per nouveau
// nvkm/subdev/i2c/auxg94.c, pad modes per padg94.c and the GK110 DPCD poller per i2c/gk110.c.

#include "drivers/nv-common/dpaux.h"

namespace fb::nv {
namespace {

constexpr uint32_t kData = 0xe4c0, kDataIn = 0xe4d0, kAddr = 0xe4e0, kCtrl = 0xe4e4, kStat = 0xe4e8;
constexpr uint32_t kAutoDpcd = 0xe4f8;
constexpr uint32_t kCtrlReset = 0x80000000, kCtrlPending = 0x00010000;
constexpr uint32_t kStatSink = 0x10000000, kStatTimeout = 0x00000100, kStatErr = 0x00000e00;
constexpr uint32_t kMaxBytes = 16;

uint32_t reg(const AuxCh& a, uint32_t r) { return r + a.ch * 0x50; }

// Waits for the channel to be idle and requests it (g94_i2c_aux_init, "unksel" 1).
bool acquire(const AuxCh& a) {
    const Mmio& m = *a.mmio;
    if (!m.wait(1 * kMsec, [&] { return !(m.rd(reg(a, kCtrl)) & 0x03010000); })) return false;
    m.mask(reg(a, kCtrl), 0x00300000, 0x00100000);
    return m.wait(1 * kMsec, [&] { return (m.rd(reg(a, kCtrl)) & 0x03000000) == 0x01000000; });
}

void release(const AuxCh& a) { a.mmio->mask(reg(a, kCtrl), 0x00310000, 0); }

void pad_aux(const AuxCh& a) {
    if (!a.pad) return;
    a.mmio->mask(a.pad, 0x0000c003, 0x00000002);
    a.mmio->mask(a.pad + 0x0c, 0x00000001, 0);
}

// I2C-over-AUX: every message in pieces of 16 bytes, MOT set until the last piece of the last message.
int32_t aux_i2c_xfer(i2c::Adapter& ad, i2c::Msg* msgs, size_t n) {
    const AuxCh& a = *static_cast<const AuxCh*>(ad.priv);
    for (size_t i = 0; i < n; ++i) {
        const i2c::Msg& msg = msgs[i];
        const bool rd = msg.flags & abi::kI2cMsgRead;
        uint32_t done = 0;
        do {
            uint8_t want = static_cast<uint8_t>(msg.len - done < kMaxBytes ? msg.len - done : kMaxBytes);
            const bool last = i + 1 == n && done + want >= msg.len;
            const uint8_t cmd = static_cast<uint8_t>((rd ? kAuxI2cRd : kAuxI2cWr) | (last ? 0 : kAuxMot));
            int r = -1;
            uint8_t got = want;
            for (uint32_t t = 0; t < 32; ++t) {
                got = want;
                r = aux_xfer(a, cmd, msg.addr, msg.buf ? msg.buf + done : nullptr, got);
                if (r < 0 || ((r & 3) != kAuxDefer && ((r >> 2) & 3) != kAuxDefer)) break;
                delay_us(*a.mmio, 500);
            }
            if (r != kAuxAck) return r < 0 ? static_cast<int32_t>(abi::kErrIo) : static_cast<int32_t>(abi::kI2cErrNak);
            if (rd && want && !got) return abi::kErrIo;
            done += rd ? got : want; // a short read continues with the rest
        } while (done < msg.len);
    }
    return static_cast<int32_t>(n);
}

constexpr i2c::AdapterOps kAuxI2cOps = {aux_i2c_xfer, nullptr};

} // namespace

bool aux_init(AuxCh& a, const Gpu& g, const CcbEntry& e) {
    if (e.auxch == kCcbUnused || e.auxch >= 4) return false;
    a.mmio = &g.mmio;
    a.ch = e.auxch;
    a.pad = g.ops && g.ops->i2c_pad && e.share != kCcbUnused ? 0x00e500 + e.share * 0x50u : 0;
    a.autodpcd = g.chipset >= 0xf0;
    a.ad = i2c::Adapter{};
    a.ad.ops = &kAuxI2cOps;
    a.ad.priv = &a;
    a.ad.driver = "nv";
    a.ad.detect = false;
    i2c::set_name(a.ad, "nv-dpaux", nullptr, a.ch);
    pad_aux(a);
    return true;
}

bool aux_sink(const AuxCh& a) { return a.mmio && (a.mmio->rd(reg(a, kStat)) & kStatSink); }

int aux_xfer(const AuxCh& a, uint8_t cmd, uint32_t addr, uint8_t* data, uint8_t& size) {
    const Mmio& m = *a.mmio;
    if (size > kMaxBytes) return -1;
    pad_aux(a);
    if (!acquire(a)) {
        release(a);
        return -1;
    }
    if (!(m.rd(reg(a, kStat)) & kStatSink)) {
        release(a);
        return -1;
    }
    if (a.autodpcd) m.mask(reg(a, kAutoDpcd), 0x00010000, 0);
    if (!(cmd & 1)) {
        for (uint32_t i = 0; i < kMaxBytes; i += 4) {
            uint32_t w = 0;
            for (uint32_t b = 0; b < 4 && i + b < size; ++b) w |= uint32_t{data[i + b]} << (b * 8);
            m.wr(reg(a, kData) + i, w);
        }
    }
    uint32_t ctrl = m.rd(reg(a, kCtrl)) & ~0x0001f1ffu;
    ctrl |= uint32_t{cmd} << 12 | (size ? size - 1u : 0x100u); // 0x100: address-only transaction
    m.wr(reg(a, kAddr), addr);
    // reset pulse, request, wait for completion (2 ms)
    m.wr(reg(a, kCtrl), kCtrlReset | ctrl);
    m.wr(reg(a, kCtrl), ctrl);
    m.wr(reg(a, kCtrl), kCtrlPending | ctrl);
    const bool done = m.wait(2 * kMsec, [&] { return !(m.rd(reg(a, kCtrl)) & kCtrlPending); });
    const uint32_t stat = m.rd(reg(a, kStat));
    int r = static_cast<int>((stat & 0x000f0000) >> 16);
    if (!done || (stat & (kStatTimeout | kStatErr))) r = -1;
    if (r >= 0 && (cmd & 1)) {
        const uint32_t got = stat & 0x1f;
        for (uint32_t i = 0; i < got && i < size; i += 4) {
            const uint32_t w = m.rd(reg(a, kDataIn) + i);
            for (uint32_t b = 0; b < 4 && i + b < size; ++b) data[i + b] = static_cast<uint8_t>(w >> (b * 8));
        }
        size = static_cast<uint8_t>(got < size ? got : size);
    }
    if (a.autodpcd) m.mask(reg(a, kAutoDpcd), 0x00010000, 0x00010000);
    release(a);
    return r;
}

bool dpcd_read(const AuxCh& a, uint32_t addr, uint8_t* data, uint32_t len) {
    for (uint32_t done = 0; done < len;) {
        const uint8_t want = static_cast<uint8_t>(len - done < kMaxBytes ? len - done : kMaxBytes);
        uint8_t got = want;
        int r = -1;
        for (uint32_t t = 0; t < 32; ++t) {
            got = want;
            r = aux_xfer(a, kAuxRd, addr + done, data + done, got);
            if (r != kAuxDefer) break;
            delay_us(*a.mmio, 500);
        }
        if (r != kAuxAck || !got) return false;
        done += got;
    }
    return true;
}

bool dpcd_write(const AuxCh& a, uint32_t addr, const uint8_t* data, uint32_t len) {
    for (uint32_t done = 0; done < len;) {
        uint8_t buf[kMaxBytes];
        const uint8_t want = static_cast<uint8_t>(len - done < kMaxBytes ? len - done : kMaxBytes);
        int r = -1;
        for (uint32_t t = 0; t < 32; ++t) {
            for (uint32_t i = 0; i < want; ++i) buf[i] = data[done + i];
            uint8_t sz = want;
            r = aux_xfer(a, kAuxWr, addr + done, buf, sz);
            if (r != kAuxDefer) break;
            delay_us(*a.mmio, 500);
        }
        if (r != kAuxAck) return false;
        done += want;
    }
    return true;
}

} // namespace fb::nv
