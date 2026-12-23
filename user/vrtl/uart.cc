// vrtl: a 16550 UART
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "uart.h"

#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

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

} // namespace vrtl
