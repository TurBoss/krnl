// vrtl: models of the PC's interrupt controllers, timer, UART and clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "devices.h"

#include "libc/time.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

void Pic::set_line(uint32_t line, bool high) {
    const uint8_t bit = static_cast<uint8_t>(1u << line);
    if (level & bit) irr_ = static_cast<uint8_t>(high ? irr_ | bit : irr_ & ~bit);
    else if (high && !(lines_ & bit)) irr_ |= bit;
    lines_ = static_cast<uint8_t>(high ? lines_ | bit : lines_ & ~bit);
}

int32_t Pic::pending() const {
    const uint32_t want = irr_ & ~imr_ & 0xFFu;
    if (want == 0) return -1;
    const int32_t line = __builtin_ctz(want);
    return isr_ != 0 && __builtin_ctz(isr_) <= line ? -1 : line;
}

uint8_t Pic::ack(uint32_t line) {
    const uint8_t bit = static_cast<uint8_t>(1u << line);
    if (!(level & bit)) irr_ &= static_cast<uint8_t>(~bit);
    if (!auto_eoi_) isr_ |= bit;
    return static_cast<uint8_t>(base_ + line);
}

void Pic::write_cmd(uint8_t v) {
    if (v & kPicIcw1) {
        icw4_ = v & kPicIcw1Icw4;
        single_ = v & kPicIcw1Single;
        init_ = 2;
        irr_ = isr_ = imr_ = 0;
        auto_eoi_ = read_isr_ = false;
    } else if (v & kPicOcw3) {
        if (v == kPicReadIrr || v == kPicReadIsr) read_isr_ = v == kPicReadIsr;
    } else if ((v & 0xE0u) == kPicEoi) {
        isr_ &= static_cast<uint8_t>(isr_ - 1u);
    } else if ((v & 0xE0u) == kPicEoiSpecific) {
        isr_ &= static_cast<uint8_t>(~(1u << (v & 7u)));
    }
}

void Pic::write_data(uint8_t v) {
    if (init_ == 0) {
        imr_ = v;
        return;
    }
    if (init_ == 2) base_ = v & 0xF8u;
    if (init_ == 4) auto_eoi_ = v & kPicIcw4AutoEoi;
    if (init_ == 2 && single_) init_ = 3;
    init_ = init_ == 2 ? 3 : init_ == 3 && icw4_ ? 4 : 0;
}

void Pics::set_irq(uint32_t irq, bool high) {
    if (irq < 8) master_.set_line(irq, high);
    else slave_.set_line(irq - 8u, high);
    master_.set_line(kPicCascadeIrq, slave_.pending() >= 0);
}

uint8_t Pics::ack() {
    const int32_t line = master_.pending();
    if (line < 0) return master_.ack(7); // spurious
    const uint8_t vector = master_.ack(static_cast<uint32_t>(line));
    if (line != static_cast<int32_t>(kPicCascadeIrq)) return vector;
    const int32_t second = slave_.pending();
    const uint8_t from_slave = slave_.ack(second < 0 ? 7u : static_cast<uint32_t>(second));
    master_.set_line(kPicCascadeIrq, false);
    return from_slave;
}

bool Pics::io(uint16_t port, bool in, uint8_t& v) {
    if (port == kElcr1 || port == kElcr2) {
        Pic& pic = port == kElcr1 ? master_ : slave_;
        if (in) v = pic.level;
        else pic.level = v;
        return true;
    }
    const bool master = port == kPic1Cmd || port == kPic1Data;
    if (!master && port != kPic2Cmd && port != kPic2Data) return false;
    Pic& pic = master ? master_ : slave_;
    const bool cmd = port == kPic1Cmd || port == kPic2Cmd;
    if (in) v = cmd ? pic.read_cmd() : pic.read_data();
    else if (cmd) pic.write_cmd(v);
    else pic.write_data(v);
    master_.set_line(kPicCascadeIrq, false); // a new edge if the second one still has some
    master_.set_line(kPicCascadeIrq, slave_.pending() >= 0);
    return true;
}

constexpr uint64_t kSecond = 1'000'000'000ull;
uint64_t to_ticks(uint64_t ns) { return ns / kSecond * kPitBaseHz + ns % kSecond * kPitBaseHz / kSecond; }
uint64_t to_ns(uint64_t ticks) { return ticks / kPitBaseHz * kSecond + (ticks % kPitBaseHz * kSecond + kPitBaseHz - 1u) / kPitBaseHz; }

uint64_t Pit::Channel::ticks(uint64_t now) const { return gate ? to_ticks(now - start) : start; }

uint16_t Pit::Channel::count(uint64_t now) const {
    if (!counting) return static_cast<uint16_t>(reload);
    const uint64_t t = ticks(now);
    if (mode == 2) return static_cast<uint16_t>(reload - t % reload);
    if (mode == 3) return static_cast<uint16_t>(reload - 2u * t % reload);
    return static_cast<uint16_t>(reload - t);
}

bool Pit::Channel::out(uint64_t now) const {
    if (!counting) return mode != 0;
    const uint64_t t = ticks(now);
    if (mode == 2) return t % reload != reload - 1u;
    if (mode == 3) return t % reload < (reload + 1u) / 2u;
    return t >= reload;
}

void Pit::Channel::load(uint32_t value, uint64_t now) {
    reload = value ? value : 65536u;
    counting = true;
    start = gate ? now : 0;
    due = gate ? now + to_ns(reload) : kNever;
}

void Pit::Channel::set_gate(bool on, uint64_t now) {
    if (on == gate) return;
    const uint64_t done = ticks(now);
    gate = on;
    const bool restart = mode != 0 && mode != 4; // these go on where the gate has stopped them
    start = on ? now - (restart ? 0 : to_ns(done)) : done;
}

uint8_t Pit::Channel::read(uint64_t now) {
    const uint16_t v = latched ? latch : count(now);
    const bool high = access == 2 || (access == 3 && high_next);
    if (access == 3) high_next = !high_next;
    if (access != 3 || high) latched = false;
    return static_cast<uint8_t>(high ? v >> 8 : v);
}

void Pit::Channel::write(uint8_t v, uint64_t now) {
    if (access == 1) return load(v, now);
    if (access == 2) return load(static_cast<uint32_t>(v) << 8, now);
    if (!high_next) low = v;
    else load(static_cast<uint32_t>(v) << 8 | low, now);
    high_next = !high_next;
}

bool Pit::io(uint16_t port, bool in, uint8_t& v, uint64_t now) {
    if (port == kPort61) {
        if (in) {
            const bool refresh = now / 15'000u % 2u;
            v = static_cast<uint8_t>((port61_ & (kPort61Gate2 | kPort61Speaker)) | (refresh ? kPort61Refresh : 0u) | (channels_[2].out(now) ? kPort61Out2 : 0u));
        } else {
            port61_ = v;
            channels_[2].set_gate(v & kPort61Gate2, now);
        }
        return true;
    }
    if (port < kPitCh0 || port > kPitCmd) return false;
    if (port != kPitCmd) {
        Channel& c = channels_[port - kPitCh0];
        if (in) v = c.read(now);
        else c.write(v, now);
        return true;
    }
    if (in) {
        v = 0xFF;
        return true;
    }
    if ((v & kPitReadBack) == kPitReadBack) {
        for (uint32_t i = 0; i < 3; ++i) {
            Channel& c = channels_[i];
            if ((v & (2u << i)) && !(v & 0x20u) && !c.latched) c.latch = c.count(now), c.latched = true;
        }
        return true;
    }
    Channel& c = channels_[v >> 6];
    if ((v & kPitLowHigh) == kPitLatch) {
        if (!c.latched) c.latch = c.count(now), c.latched = true;
        return true;
    }
    c.access = (v >> 4) & 3u;
    c.mode = (v >> 1) & 7u;
    if (c.mode > 5) c.mode &= 3u;
    c.counting = c.high_next = c.latched = false;
    c.due = kNever;
    return true;
}

bool Pit::irq_due(uint64_t now) {
    Channel& c = channels_[0];
    if (now < c.due) return false;
    if (c.mode != 2 && c.mode != 3) {
        c.due = kNever;
        return true;
    }
    const uint64_t periods = (to_ticks(now - c.start) + 1u) / c.reload; // missed ones are lost, as with interrupts off
    c.due = c.start + to_ns((periods + 1u) * c.reload);
    return true;
}

uint8_t Uart::iir() const {
    if ((ier_ & kUartIerRx) && rx_count_ != 0) return kUartIirRx;
    if ((ier_ & kUartIerThre) && thre_irq_) return kUartIirThre;
    return kUartIirNone;
}

uint8_t Uart::msr() const {
    if (!(mcr_ & kUartMcrLoop)) return kUartMsrCts | kUartMsrDsr | kUartMsrDcd;
    return static_cast<uint8_t>(((mcr_ & kUartMcrRts) ? kUartMsrCts : 0u) | ((mcr_ & kUartMcrDtr) ? kUartMsrDsr : 0u) | ((mcr_ & 4u) ? kUartMsrRi : 0u) |
                                ((mcr_ & kUartMcrOut2) ? kUartMsrDcd : 0u));
}

void Uart::receive(uint8_t c) {
    if (room() == 0) return;
    rx_[(rx_head_ + rx_count_++) % sizeof(rx_)] = c;
}

void Uart::flush(int fd) {
    tx_fd_ = fd;
    for (size_t done = 0; done < tx_count_;) {
        const ssize_t n = write(fd, tx_ + done, tx_count_ - done);
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    tx_count_ = 0;
}

void Uart::io(uint32_t reg, bool in, uint8_t& v) {
    const bool dlab = lcr_ & kUartLcrDlab;
    if (dlab && reg <= kUartDlm) {
        const uint32_t shift = reg == kUartDlm ? 8u : 0u;
        if (in) v = static_cast<uint8_t>(divisor_ >> shift);
        else divisor_ = static_cast<uint16_t>((divisor_ & ~(0xFFu << shift)) | (static_cast<uint32_t>(v) << shift));
        return;
    }
    if (in) {
        switch (reg) {
        case kUartRbr:
            v = 0;
            if (rx_count_ == 0) return;
            v = rx_[rx_head_];
            rx_head_ = (rx_head_ + 1u) % sizeof(rx_);
            --rx_count_;
            return;
        case kUartIer: v = ier_; return;
        case kUartIir:
            v = iir();
            if (v == kUartIirThre) thre_irq_ = false;
            if (fcr_ & kUartFcrEnable) v |= kUartIirFifo;
            return;
        case kUartLcr: v = lcr_; return;
        case kUartMcr: v = mcr_; return;
        case kUartLsr: v = static_cast<uint8_t>(kUartLsrThre | kUartLsrTemt | (rx_count_ != 0 ? kUartLsrDr : 0u)); return;
        case kUartMsr: v = msr(); return;
        default: v = scr_; return;
        }
    }
    switch (reg) {
    case kUartThr:
        thre_irq_ = true;
        if (mcr_ & kUartMcrLoop) return receive(v);
        if (tx_count_ == sizeof(tx_)) flush(tx_fd_);
        tx_[tx_count_++] = v;
        return;
    case kUartIer:
        if ((v & kUartIerThre) && !(ier_ & kUartIerThre)) thre_irq_ = true;
        ier_ = v & 0x0Fu;
        return;
    case kUartFcr:
        fcr_ = v;
        if (v & kUartFcrClearRx) rx_count_ = 0;
        return;
    case kUartLcr: lcr_ = v; return;
    case kUartMcr: mcr_ = v & 0x1Fu; return;
    case kUartScr: scr_ = v; return;
    default: return;
    }
}

void Ps2::answer(uint8_t v, uint8_t status) {
    data_ = v;
    status_ = static_cast<uint8_t>(kIdle | kPs2StatOutFull | status);
}

void Ps2::io(uint16_t port, bool in, uint8_t& v) {
    if (in) {
        v = port == kPs2Stat ? status_ : data_;
        if (port == kPs2Data) status_ = kIdle;
    } else if (port == kPs2Cmd) {
        command_ = 0;
        switch (v) {
        case kPs2CmdReadConfig: return answer(config_);
        case kPs2CmdTest: return answer(kPs2TestOk);
        case kPs2CmdTestKbd: return answer(0);
        case kPs2CmdWriteConfig:
        case kPs2CmdWriteAux:
        case kPs2CmdWriteOutput: command_ = v; return;
        case kPs2CmdReset: reset_ = true; return;
        default: return;
        }
    } else {
        const uint8_t command = command_;
        command_ = 0;
        if (command == kPs2CmdWriteConfig) config_ = v;
        else if (command != kPs2CmdWriteOutput) answer(kPs2Resend, static_cast<uint8_t>(kPs2StatTimeout | (command == kPs2CmdWriteAux ? kPs2StatAux : 0u)));
    }
}

void Ps2::next_key() {
    if (next_ == keys_.size() || (status_ & kPs2StatOutFull)) return;
    answer(keys_[next_++]);
    if (next_ == keys_.size()) keys_.clear(), next_ = 0;
}

void Rtc::io(uint16_t port, bool in, uint8_t& v) {
    if (port == kCmosIndex) {
        if (in) v = 0xFF;
        else index_ = v & 0x7Fu;
        return;
    }
    if (!in) {
        ram_[index_] = v;
        return;
    }
    const time_t now = time(nullptr);
    tm t{};
    gmtime_r(&now, &t);
    auto bcd = [](int n) { return static_cast<uint8_t>(n / 10 << 4 | n % 10); };
    switch (index_) {
    case kRtcSeconds: v = bcd(t.tm_sec); return;
    case kRtcMinutes: v = bcd(t.tm_min); return;
    case kRtcHours: v = bcd(t.tm_hour); return;
    case kRtcDay: v = bcd(t.tm_mday); return;
    case kRtcMonth: v = bcd(t.tm_mon + 1); return;
    case kRtcYear: v = bcd(t.tm_year % 100); return;
    case kRtcRegA: v = 0x26; return; // 32768 Hz, not updating
    case kRtcRegB: v = kRtcB24h; return;
    case kRtcRegC: v = 0; return;
    case kRtcRegD: v = kRtcDValid; return;
    default: v = ram_[index_]; return;
    }
}

} // namespace vrtl
