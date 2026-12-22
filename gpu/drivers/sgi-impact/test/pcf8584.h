// Host model of the PCF8584 I2C controller on the IMPACT monitor connector, clocking bits through the DDC monitor model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The datasheet register file (S0 data, S0' own address, S2 clock, S1 control/status) as the IRIX driver uses it
// (DDC reference §2-§4): START from idle sends S0, a repeated START sends the next S0 write, an S0 read in receive
// mode returns the byte received and clocks in the next one with the ACK bit of S1. Every START, address, data,
// acknowledge and STOP bit goes through emu::DdcSlave. It rejects what the Octane did not survive or what IRIX never
// does: S1 read with ES0 clear, S0'/S2 readbacks [T(hw) lock-up of i2c-algo-pcf's set-up], S0 writes while a byte
// is in flight, receptions after a NACK.

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include <stdint.h>
#include <string>
#include <vector>

namespace emu {

struct Pcf8584 {
    DdcSlave mon;           // the monitor: mon.edid
    bool present = true;    // a monitor on the lines
    uint32_t pin_polls = 0; // status reads that still show PIN after each byte
    std::vector<std::string> errors;
    uint32_t starts = 0, restarts = 0, stops = 0, bytes_read = 0, bytes_written = 0, stop_while_sending = 0;

    static constexpr uint8_t kPin = 0x80, kEso = 0x40, kEs1 = 0x20, kEs2 = 0x10, kSta = 0x04, kSto = 0x02, kAck = 0x01;
    static constexpr uint8_t kIni = 0x40, kLrb = 0x08, kNotBusy = 0x01;

    // byte registers at chip->ddc_s0 (s1 false) and chip->ddc_s1
    uint8_t read(bool s1) {
        if (s1) {
            if (!(ctl & kEso)) error("S1 read with ES0 clear");
            if (wait) return --wait, static_cast<uint8_t>(status() | kPin);
            return status();
        }
        if (!(ctl & kEso)) {
            error("S0'/S2/S3 readback");
            return ctl & kEs1 ? s2 : ctl & kEs2 ? s3 : own;
        }
        const uint8_t v = s0;
        if (mode == kRx) {
            if (wait) error("S0 read while a byte is in flight");
            if (nacked) error("reception after the NACKed byte");
            nacked = !(ctl & kAck);
            s0 = receive(!nacked);
            ++bytes_read;
            wait = pin_polls;
        }
        return v;
    }

    void write(bool s1, uint8_t v) {
        if (!s1) {
            if (!(ctl & kEso)) {
                if (ctl & kEs1)
                    s2 = v & 0x1f, clock_set = true;
                else if (ctl & kEs2)
                    s3 = v;
                else
                    own = v & 0x7f, own_set = true;
                return;
            }
            if (wait) error("S0 written while a byte is in flight");
            if (mode == kRx) error("S0 written in receive mode");
            s0 = v;
            if (mode == kAddr)
                address(v);
            else if (mode == kTx)
                ++bytes_written, lrb = send(v), wait = pin_polls;
            return;
        }
        ctl = v & 0x7f;
        if (!(v & kEso)) {
            if (busy) error("serial interface switched off during a transfer");
            busy = false, mode = kIdle, wait = 0;
            return;
        }
        if ((v & kSta) && (v & kSto)) error("START and STOP at once");
        if (v & kSta) {
            if (!busy) {
                if (!own_set || !clock_set) error("START before S0'/S2 were set");
                ++starts;
                busy = true;
                line(true, false), line(false, false);
                address(s0);
            } else {
                ++restarts;
                line(false, true), line(true, true), line(true, false), line(false, false);
                nacked = false;
                mode = kAddr;
            }
        } else if ((v & kSto) && busy) {
            ++stops;
            line(false, false), line(true, false);
            if (present && !mon.out) ++stop_while_sending; // the monitor holds SDA low: no STOP on the wire
            line(true, true);
            busy = false, mode = kIdle, wait = 0;
        }
    }

private:
    enum Mode { kIdle, kAddr, kTx, kRx };
    uint8_t ctl = 0, s0 = 0, own = 0, s2 = 0, s3 = 0;
    bool own_set = false, clock_set = false, busy = false, lrb = false, nacked = false;
    Mode mode = kIdle;
    uint32_t wait = 0;

    void error(const char* what) {
        if (errors.size() < 16) errors.push_back(what);
    }
    uint8_t status() const {
        return static_cast<uint8_t>((own_set ? 0 : kIni) | (lrb ? kLrb : 0) | (busy ? 0 : kNotBusy));
    }
    void line(bool scl, bool sda) {
        if (present) mon.update(scl, sda);
    }
    bool sda() const { return !present || mon.line_sda(); }
    // eight data bits, then the slave's acknowledge: true for NACK
    bool send(uint8_t v) {
        for (int b = 7; b >= 0; b--) {
            const bool d = v >> b & 1;
            line(false, d), line(true, d), line(false, d);
        }
        line(false, true), line(true, true);
        const bool nack = sda();
        line(false, true);
        return nack;
    }
    uint8_t receive(bool ack) {
        uint8_t v = 0;
        for (int b = 0; b < 8; b++) {
            line(false, true), line(true, true);
            v = static_cast<uint8_t>(v << 1 | sda());
            line(false, true);
        }
        line(false, !ack), line(true, !ack), line(false, !ack), line(false, true);
        return v;
    }
    void address(uint8_t a) {
        nacked = false;
        lrb = send(a);
        mode = lrb ? kTx : a & 1 ? kRx : kTx; // after a NACK the master still owns the bus until its STOP
        wait = pin_polls;
    }
};

} // namespace emu
