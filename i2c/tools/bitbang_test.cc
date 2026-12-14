// Host test: i2c core and bit-bang algorithm against a simulated open-drain bus and slaves
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// build: g++ -std=c++20 -O1 -Ii2c -Iinclude i2c/tools/bitbang_test.cc i2c/core/core.cc i2c/core/algo_bit.cc
//        i2c/core/algo_bit.cc -o tmp/bitbang_test

#include <cstdio>
#include <cstring>
#include <vector>

#include "core/algo_bit.h"

namespace {

uint64_t g_now = 0;   // simulated microseconds
void bus_update();

// EEPROM-like SMBus slave with a register pointer, optional clock stretching and faults.
struct Slave {
    uint8_t addr = 0;
    uint8_t mem[256]{};
    uint8_t ptr = 0;
    enum St { Idle, Addr, AckAddr, Rx, AckRx, Tx, AckTx, Ignore } st = Idle;
    int bit = 0;
    uint8_t sh = 0, out = 0;
    bool rd = false, first = false, drive_low = false, master_ack = false;
    uint32_t stretch_us = 0;          // hold SCL low after each byte acknowledge
    bool stretch_forever = false;
    uint64_t hold_until = 0;
    uint32_t stretches = 0;
};

std::vector<Slave*> g_slaves;
bool g_m_sda = true, g_m_scl = true;  // master drive (true = released)
bool g_sda = true, g_scl = true;      // effective wire levels
bool g_scl_stuck = false;             // external fault: SCL shorted low
int g_contend = 0;                    // transactions in which another master wins arbitration
bool g_contend_now = false;
int g_contend_falls = 0;
bool g_contend_drive = false;         // the other master holds SDA low for one bit
uint32_t g_starts = 0, g_stops = 0;

bool slave_scl_low() {
    if (g_scl_stuck) return true;
    for (Slave* s : g_slaves) {
        if (s->stretch_forever && s->hold_until) return true;
        if (g_now < s->hold_until) return true;
    }
    return false;
}

bool wire_sda() {
    bool v = g_m_sda;
    for (Slave* s : g_slaves) v = v && !s->drive_low;
    if (g_contend_drive) v = false;
    return v;
}

void load_tx(Slave& s) {
    s.out = s.mem[s.ptr++];
    s.bit = 0;
    s.st = Slave::Tx;
    s.drive_low = !(s.out & 0x80);
}

void on_start() {
    ++g_starts;
    if (g_contend > 0 && !g_contend_now) {
        g_contend_now = true;
        g_contend_falls = 0;
        --g_contend;
    }
    for (Slave* s : g_slaves) {
        s->st = Slave::Addr;
        s->bit = 0;
        s->sh = 0;
        s->drive_low = false;
    }
}

void on_stop() {
    ++g_stops;
    g_contend_now = false;
    for (Slave* s : g_slaves) {
        s->st = Slave::Idle;
        s->drive_low = false;
    }
}

void on_rise(bool sda) {
    for (Slave* s : g_slaves) {
        if (s->st == Slave::Addr || s->st == Slave::Rx) {
            s->sh = static_cast<uint8_t>((s->sh << 1) | (sda ? 1 : 0));
            ++s->bit;
        } else if (s->st == Slave::AckTx) {
            s->master_ack = !sda;
        }
    }
}

void stretch(Slave& s) {
    if (s.stretch_forever || s.stretch_us) {
        s.hold_until = s.stretch_forever ? ~0ull : g_now + s.stretch_us;
        ++s.stretches;
    }
}

void on_fall() {
    if (g_contend_now) g_contend_drive = (++g_contend_falls == 1);
    for (Slave* s : g_slaves) {
        switch (s->st) {
        case Slave::Addr:
            if (s->bit == 8) {
                if ((s->sh >> 1) == s->addr) {
                    s->rd = s->sh & 1;
                    s->st = Slave::AckAddr;
                    s->drive_low = true;
                } else {
                    s->st = Slave::Ignore;
                }
            }
            break;
        case Slave::AckAddr:
            s->drive_low = false;
            if (s->rd) {
                load_tx(*s);
            } else {
                s->st = Slave::Rx;
                s->bit = 0;
                s->sh = 0;
                s->first = true;
            }
            stretch(*s);
            break;
        case Slave::Rx:
            if (s->bit == 8) {
                if (s->first) {
                    s->ptr = s->sh;
                    s->first = false;
                } else {
                    s->mem[s->ptr++] = s->sh;
                }
                s->st = Slave::AckRx;
                s->drive_low = true;
            }
            break;
        case Slave::AckRx:
            s->drive_low = false;
            s->st = Slave::Rx;
            s->bit = 0;
            s->sh = 0;
            stretch(*s);
            break;
        case Slave::Tx:
            if (++s->bit == 8) {
                s->st = Slave::AckTx;
                s->drive_low = false;
            } else {
                s->drive_low = !(s->out & (0x80 >> s->bit));
            }
            break;
        case Slave::AckTx:
            if (s->master_ack) {
                load_tx(*s);
            } else {
                s->st = Slave::Ignore;
                s->drive_low = false;
            }
            break;
        default:
            break;
        }
    }
}

void bus_update() {
    for (int pass = 0; pass < 4; ++pass) {
        const bool scl = g_m_scl && !slave_scl_low();
        const bool sda = wire_sda();
        if (scl == g_scl && sda == g_sda) return;
        if (scl != g_scl && !scl) {
            g_scl = false;
            on_fall();
            continue;
        }
        if (sda != g_sda) {
            g_sda = sda;
            if (g_scl) sda ? on_stop() : on_start();
            continue;
        }
        g_scl = scl;
        on_rise(wire_sda());
    }
}

void sim_set_lines(void*, bool sda, bool scl) {
    g_m_sda = sda;
    g_m_scl = scl;
    bus_update();
}
bool sim_get_sda(void*) { bus_update(); return g_sda; }
bool sim_get_scl(void*) { bus_update(); return g_scl; }

const i2c::BitBangOps kSimOps = {sim_set_lines, sim_get_sda, sim_get_scl};
const i2c::BitBangOps kSimOpsNoScl = {sim_set_lines, sim_get_sda, nullptr};

int g_pass = 0, g_fail = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    ok ? ++g_pass : ++g_fail;
}

void reset_bus() {
    g_m_sda = g_m_scl = g_sda = g_scl = true;
    g_scl_stuck = false;
    g_contend = 0;
    g_contend_now = false;
    g_contend_drive = false;
    for (Slave* s : g_slaves) {
        s->st = Slave::Idle;
        s->drive_low = false;
        s->hold_until = 0;
        s->stretch_us = 0;
        s->stretch_forever = false;
        s->stretches = 0;
    }
}

// Native SMBus-only adapter recording the protocol it was asked to run.
struct FakeSmbus {
    i2c::SmbusOp last_op{};
    bool last_read = false;
    uint8_t last_cmd = 0;
    uint8_t mem[256]{};
};

int32_t fake_smbus(i2c::Adapter& ad, uint16_t addr, uint16_t, bool read, uint8_t cmd, i2c::SmbusOp op,
                   i2c::SmbusData* d) {
    auto& f = *static_cast<FakeSmbus*>(ad.priv);
    if (addr != 0x2a) return abi::kI2cErrNak;
    f.last_op = op;
    f.last_read = read;
    f.last_cmd = cmd;
    switch (op) {
    case i2c::SmbusOp::kByteData:
        read ? (void)(d->byte = f.mem[cmd]) : (void)(f.mem[cmd] = d->byte);
        break;
    case i2c::SmbusOp::kWordData:
        if (read) d->word = static_cast<uint16_t>(f.mem[cmd] | (f.mem[cmd + 1] << 8));
        else { f.mem[cmd] = static_cast<uint8_t>(d->word); f.mem[cmd + 1] = static_cast<uint8_t>(d->word >> 8); }
        break;
    case i2c::SmbusOp::kI2cBlockData:
        for (int i = 0; i < d->block[0]; ++i) {
            if (read) d->block[1 + i] = f.mem[cmd + i];
            else f.mem[cmd + i] = d->block[1 + i];
        }
        break;
    case i2c::SmbusOp::kBlockData:
        if (read) {
            d->block[0] = 3;
            for (int i = 0; i < 3; ++i) d->block[1 + i] = static_cast<uint8_t>(0xA0 + i);
        }
        break;
    default:
        break;
    }
    return 0;
}

} // namespace

namespace i2c {
void clock_init(abi::IoRing&) {}
uint64_t now_us() { return g_now; }
void udelay(uint32_t us) {
    g_now += us ? us : 0;
    bus_update();
}
void msleep(abi::IoRing*, uint32_t ms) { udelay(ms * 1000u); }
} // namespace i2c

int main() {
    Slave eeprom, sensor;
    eeprom.addr = 0x50;
    sensor.addr = 0x48;
    for (int i = 0; i < 256; ++i) eeprom.mem[i] = static_cast<uint8_t>(i * 7 + 3);
    g_slaves = {&eeprom, &sensor};

    i2c::BitBang bb;
    i2c::bit_init(bb, &kSimOps, nullptr, "sim");
    i2c::Adapter& ad = bb.ad;

    const uint8_t crc_vec[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    check(i2c::pec_crc8(0, crc_vec, 9) == 0xF4, "CRC-8 check value 0xF4");

    check((i2c::functionality(ad) & abi::kI2cFuncSmbusEmul) == abi::kI2cFuncSmbusEmul, "bit-bang advertises SMBus emulation");

    // Address scan: exactly the two slaves acknowledge.
    std::vector<int> found;
    for (int a = 0x03; a <= 0x77; ++a) {
        if (i2c::probe_address(ad, static_cast<uint16_t>(a))) found.push_back(a);
    }
    check(found.size() == 2 && found[0] == 0x48 && found[1] == 0x50, "scan ACKs only 0x48 and 0x50");
    check(g_starts == g_stops && g_sda && g_scl, "every START matched by STOP, bus idle");
    check(i2c::smbus_quick(ad, 0x33, false) == abi::kI2cErrNak, "absent address NAK");

    check(i2c::smbus_write_byte_data(ad, 0x48, 0x10, 0x5a) == 0 && sensor.mem[0x10] == 0x5a, "write byte data");
    check(i2c::smbus_read_byte_data(ad, 0x48, 0x10) == 0x5a, "read byte data");
    check(i2c::smbus_write_word_data(ad, 0x48, 0x20, 0xbeef) == 0 && sensor.mem[0x20] == 0xef &&
          sensor.mem[0x21] == 0xbe, "write word data little-endian");
    check(i2c::smbus_read_word_data(ad, 0x48, 0x20) == 0xbeef, "read word data");
    check(i2c::smbus_read_word_swapped(ad, 0x48, 0x20) == 0xefbe, "read word swapped");
    sensor.ptr = 0x30;
    sensor.mem[0x30] = 0x77;
    check(i2c::smbus_read_byte(ad, 0x48) == 0x77, "receive byte at current pointer");
    check(i2c::smbus_write_byte(ad, 0x48, 0x31) == 0 && sensor.ptr == 0x31, "send byte sets pointer");

    uint8_t blk[256]{};
    bool ok = i2c::read_reg_block(ad, 0x50, 0, blk, 256) == 256;
    for (int i = 0; ok && i < 256; ++i) ok = blk[i] == eeprom.mem[i];
    check(ok, "256-byte EEPROM read (EDID path)");

    const uint8_t wr[5] = {1, 2, 3, 4, 5};
    check(i2c::smbus_write_i2c_block(ad, 0x48, 0x40, wr, 5) == 0 && std::memcmp(sensor.mem + 0x40, wr, 5) == 0,
          "I2C block write");
    uint8_t rd[8]{};
    check(i2c::smbus_read_i2c_block(ad, 0x48, 0x40, rd, 5) == 5 && std::memcmp(rd, wr, 5) == 0, "I2C block read");

    sensor.mem[0x60] = 4;
    for (int i = 0; i < 4; ++i) sensor.mem[0x61 + i] = static_cast<uint8_t>(0xc0 + i);
    ok = i2c::smbus_read_block_data(ad, 0x48, 0x60, rd) == 4;
    for (int i = 0; ok && i < 4; ++i) ok = rd[i] == 0xc0 + i;
    check(ok, "SMBus block read (length byte)");
    sensor.mem[0x70] = 40;
    check(i2c::smbus_read_block_data(ad, 0x48, 0x70, rd) == abi::kI2cErrProto, "block length > 32 rejected");
    check(g_sda && g_scl, "bus idle after rejected block");

    // PEC on write: the slave stores cmd, value, PEC sequentially.
    i2c::SmbusData d{};
    d.byte = 0x42;
    check(i2c::smbus_xfer(ad, 0x48, i2c::kXferPec, false, 0x80, i2c::SmbusOp::kByteData, &d) == 0, "byte write with PEC");
    const uint8_t wpec[3] = {0x48 << 1, 0x80, 0x42};
    check(sensor.mem[0x80] == 0x42 && sensor.mem[0x81] == i2c::pec_crc8(0, wpec, 3), "PEC byte on the wire matches CRC-8");
    const uint8_t rpec[4] = {0x48 << 1, 0x90, (0x48 << 1) | 1, 0x99};
    sensor.mem[0x90] = 0x99;
    sensor.mem[0x91] = i2c::pec_crc8(0, rpec, 4);
    check(i2c::smbus_xfer(ad, 0x48, i2c::kXferPec, true, 0x90, i2c::SmbusOp::kByteData, &d) == 0 && d.byte == 0x99,
          "byte read with valid PEC");
    sensor.mem[0x91] ^= 1;
    check(i2c::smbus_xfer(ad, 0x48, i2c::kXferPec, true, 0x90, i2c::SmbusOp::kByteData, &d) == abi::kI2cErrPec,
          "corrupted PEC detected");

    // Clock stretching within and beyond the limit.
    reset_bus();
    sensor.stretch_us = 500;
    check(i2c::smbus_read_word_data(ad, 0x48, 0x20) == 0xbeef && sensor.stretches >= 2, "clock stretching 500 us");
    reset_bus();
    sensor.stretch_forever = true;
    bb.stretch_us = 2000;
    check(i2c::smbus_read_byte_data(ad, 0x48, 0x10) == abi::kErrTimedOut, "endless stretching times out");
    reset_bus();
    bb.stretch_us = 100000;

    // Slave interrupted mid-read keeps SDA low: recovery clocks it out.
    eeprom.mem[0xF0] = 0x00;
    eeprom.ptr = 0xF0;
    load_tx(eeprom);
    g_m_sda = true;
    g_m_scl = true;
    g_sda = false;
    bus_update();
    check(!g_sda, "stuck SDA simulated");
    check(i2c::smbus_read_byte_data(ad, 0x48, 0x10) == 0x5a, "transfer after stuck-SDA recovery");
    load_tx(eeprom);
    bus_update();
    check(i2c::bit_recover(bb) == 0 && g_sda && g_scl, "explicit bus recovery");

    reset_bus();
    g_scl_stuck = true;
    bus_update();
    bb.stretch_us = 1000;
    check(i2c::smbus_quick(ad, 0x48, false) == abi::kI2cErrStuck, "SCL shorted low reported stuck");
    reset_bus();
    bus_update();
    bb.stretch_us = 100000;

    // Arbitration: another master pulls SDA while we send a one.
    bb.multi_master = true;
    g_contend = 1;
    check(i2c::smbus_read_byte_data(ad, 0x48, 0x10) == 0x5a, "arbitration loss retried");
    g_contend = 10;
    check(i2c::smbus_read_byte_data(ad, 0x48, 0x10) == abi::kI2cErrArbLost, "persistent arbitration loss");
    reset_bus();
    bus_update();
    bb.multi_master = false;

    // Without SCL sense the algorithm still runs (DDC on GPIO pairs without clock input).
    i2c::BitBang nb;
    i2c::bit_init(nb, &kSimOpsNoScl, nullptr, "sim-noscl");
    check(i2c::smbus_read_byte_data(nb.ad, 0x48, 0x10) == 0x5a, "transfer without SCL sense");

    // Timing: one byte read costs about 9 clocks per byte at the configured half period.
    const uint64_t t0 = g_now;
    (void)i2c::smbus_read_byte(ad, 0x48);
    const uint64_t dt = g_now - t0;
    check(dt >= 18 * bb.half_us && dt <= 40 * bb.half_us, "receive byte takes 2 bytes of 100 kHz clocks");

    // I2C transfers on an SMBus-only controller.
    FakeSmbus fs;
    static const i2c::AdapterOps kFakeOps = {nullptr, fake_smbus};
    i2c::Adapter sa;
    sa.ops = &kFakeOps;
    sa.priv = &fs;
    sa.hw_func = abi::kI2cFuncQuick | abi::kI2cFuncSmbusByte | abi::kI2cFuncSmbusByteData |
                 abi::kI2cFuncSmbusWordData | abi::kI2cFuncReadBlockData | abi::kI2cFuncReadI2cBlock;
    uint8_t w2[2] = {0x05, 0x99};
    i2c::Msg m1[1] = {{0x2a, 0, 2, w2}};
    check(i2c::transfer(sa, m1, 1) == 1 && fs.last_op == i2c::SmbusOp::kByteData && fs.mem[5] == 0x99,
          "2-byte write mapped to write byte data");
    uint8_t c = 0x05, r2[2]{};
    i2c::Msg m2[2] = {{0x2a, 0, 1, &c}, {0x2a, abi::kI2cMsgRead, 1, r2}};
    check(i2c::transfer(sa, m2, 2) == 2 && r2[0] == 0x99 && fs.last_op == i2c::SmbusOp::kByteData,
          "write+read mapped to read byte data");
    uint8_t r8[8]{};
    i2c::Msg m3[2] = {{0x2a, 0, 1, &c}, {0x2a, abi::kI2cMsgRead, 6, r8}};
    check(i2c::transfer(sa, m3, 2) == 2 && fs.last_op == i2c::SmbusOp::kI2cBlockData, "write+read mapped to I2C block read");
    uint8_t rb[i2c::kBlockMax + 2]{};
    i2c::Msg m4[2] = {{0x2a, 0, 1, &c}, {0x2a, abi::kI2cMsgRead | abi::kI2cMsgRecvLen, 1, rb}};
    check(i2c::transfer(sa, m4, 2) == 2 && m4[1].len == 4 && rb[0] == 3 && rb[3] == 0xA2, "RECV_LEN mapped to block read");
    uint8_t w4[4] = {0x10, 1, 2, 3};
    i2c::Msg m5[1] = {{0x2a, 0, 4, w4}};
    check(i2c::transfer(sa, m5, 1) == abi::kErrNotImpl, "unsupported I2C block write refused");
    i2c::Msg m6[1] = {{0x2a, abi::kI2cMsgRead, 4, r8}};
    check(i2c::transfer(sa, m6, 1) == abi::kErrNotImpl, "multi-byte read without command refused");
    check(i2c::smbus_read_word_data(sa, 0x2a, 0x05) == 0x0099, "native word read");
    check(i2c::smbus_xfer(sa, 0x2a, i2c::kXferPec, true, 0x05, i2c::SmbusOp::kByteData, nullptr) == abi::kErrNotImpl,
          "PEC refused without native PEC or master_xfer");
    check(!(i2c::functionality(sa) & abi::kI2cFuncI2c), "SMBus-only adapter does not claim I2C");

    std::printf("\nalgo-bit host test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
