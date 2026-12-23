// vrtl: a 16550 UART
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "uart.h"

#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

uint8_t Uart::iir() const {
    if ((_ier & kUartIerRx) && _rx_count != 0) return kUartIirRx;
    if ((_ier & kUartIerThre) && _thre_irq) return kUartIirThre;
    return kUartIirNone;
}

uint8_t Uart::msr() const {
    if (!(_mcr & kUartMcrLoop)) return kUartMsrCts | kUartMsrDsr | kUartMsrDcd;
    return static_cast<uint8_t>(((_mcr & kUartMcrRts) ? kUartMsrCts : 0u) | ((_mcr & kUartMcrDtr) ? kUartMsrDsr : 0u) | ((_mcr & 4u) ? kUartMsrRi : 0u) |
                                ((_mcr & kUartMcrOut2) ? kUartMsrDcd : 0u));
}

void Uart::receive(uint8_t c) {
    if (room() == 0) return;
    _rx[(_rx_head + _rx_count++) % sizeof(_rx)] = c;
}

void Uart::flush(int fd) {
    _tx_fd = fd;
    for (size_t done = 0; done < _tx_count;) {
        const ssize_t n = write(fd, _tx + done, _tx_count - done);
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    _tx_count = 0;
}

void Uart::io(uint32_t reg, bool in, uint8_t& v) {
    const bool dlab = _lcr & kUartLcrDlab;
    if (dlab && reg <= kUartDlm) {
        const uint32_t shift = reg == kUartDlm ? 8u : 0u;
        if (in) v = static_cast<uint8_t>(_divisor >> shift);
        else _divisor = static_cast<uint16_t>((_divisor & ~(0xFFu << shift)) | (static_cast<uint32_t>(v) << shift));
        return;
    }
    if (in) {
        switch (reg) {
        case kUartRbr:
            v = 0;
            if (_rx_count == 0) return;
            v = _rx[_rx_head];
            _rx_head = (_rx_head + 1u) % sizeof(_rx);
            --_rx_count;
            return;
        case kUartIer: v = _ier; return;
        case kUartIir:
            v = iir();
            if (v == kUartIirThre) _thre_irq = false;
            if (_fcr & kUartFcrEnable) v |= kUartIirFifo;
            return;
        case kUartLcr: v = _lcr; return;
        case kUartMcr: v = _mcr; return;
        case kUartLsr: v = static_cast<uint8_t>(kUartLsrThre | kUartLsrTemt | (_rx_count != 0 ? kUartLsrDr : 0u)); return;
        case kUartMsr: v = msr(); return;
        default: v = _scr; return;
        }
    }
    switch (reg) {
    case kUartThr:
        _thre_irq = true;
        if (_mcr & kUartMcrLoop) return receive(v);
        if (_tx_count == sizeof(_tx)) flush(_tx_fd);
        _tx[_tx_count++] = v;
        return;
    case kUartIer:
        if ((v & kUartIerThre) && !(_ier & kUartIerThre)) _thre_irq = true;
        _ier = v & 0x0Fu;
        return;
    case kUartFcr:
        _fcr = v;
        if (v & kUartFcrClearRx) _rx_count = 0;
        return;
    case kUartLcr: _lcr = v; return;
    case kUartMcr: _mcr = v & 0x1Fu; return;
    case kUartScr: _scr = v; return;
    default: return;
    }
}

} // namespace vrtl
