// Host test of the battery values: ACPI packages, and a Smart Battery behind the SMBus of a modelled embedded controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/core/ec.h"
#include "acpi/drivers/battery/battery.h"
#include "busses/ec_smbus.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <utility>

void* usr::malloc(size_t n) { return ::malloc(n); }
void usr::free(void* p) { ::free(p); }

static int fails;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAIL line %d: %s\n", __LINE__, #__VA_ARGS__); ++fails; } } while (0)

// --- Controller with its SMBus registers at 0x20, devices at 0x0A and 0x0B ---

constexpr uint8_t kBase = 0x20;

struct Model {
    uint8_t ram[256]{}, cmd = 0, addr = 0, out = 0;
    int stage = 0;
    bool obf = false;
    int busy = 0, slow = 2; // register reads until a transfer ends
    std::map<std::pair<int, int>, uint16_t> words;
    std::map<std::pair<int, int>, std::string> blocks;
    int transfers = 0, unknown = 0;
    uint8_t status = 0; // forced error

    void start() {
        uint8_t* const r = ram + kBase;
        const int dev = r[2] >> 1;
        const std::pair<int, int> at{dev, r[3]};
        ++transfers, busy = slow;
        r[1] = static_cast<uint8_t>(0x80 | (r[1] & 0x40) | status);
        if (status) return;
        if (dev != 0x0A && dev != 0x0B) r[1] |= 0x10;
        else if (r[0] == 0x09 && words.count(at)) r[4] = static_cast<uint8_t>(words[at]), r[5] = static_cast<uint8_t>(words[at] >> 8);
        else if (r[0] == 0x08) words[at] = static_cast<uint16_t>(r[4] | r[5] << 8);
        else if (r[0] == 0x0B && blocks.count(at)) memcpy(r + 4, blocks[at].data(), blocks[at].size()), r[0x24] = static_cast<uint8_t>(blocks[at].size());
        else if (r[0] == 0x0A) blocks[at].assign(reinterpret_cast<char*>(r) + 4, r[0x24]);
        else r[1] |= 0x07, ++unknown;
    }
    void data(uint8_t v) {
        if (stage == 1) {
            addr = v, stage = 2;
            if (cmd != 0x80) return;
            if (addr == kBase && busy && !--busy) ram[kBase] = 0;
            out = ram[v], obf = true;
        } else if (stage == 2) {
            CHECK(!busy || addr < kBase || addr > kBase + 0x27); // nobody may touch a running transfer
            ram[addr] = v, stage = 0;
            if (addr == kBase && v) start();
        }
    }
} h;

static acpi::Ec ec;
static bool access(void*, acpi::Space, uint64_t a, uint32_t, bool w, uint64_t* v) {
    if (a == 0x66 && w) h.cmd = static_cast<uint8_t>(*v), h.stage = 1;
    else if (a == 0x66) *v = h.obf;
    else if (w) h.data(static_cast<uint8_t>(*v));
    else *v = h.out, h.obf = false;
    return true;
}
static const acpi::Machine m{nullptr, access, [](void*, uint64_t) {}, nullptr, nullptr, nullptr};

static i2c::EcSmbus bus;
static uint32_t slept;

struct Smbus { // what the driver does through i2c-srv
    bool read_word(uint16_t addr, uint8_t cmd, uint16_t* v) {
        const int32_t r = i2c::smbus_read_word_data(bus.host.ad, addr, cmd);
        return r >= 0 && (*v = static_cast<uint16_t>(r), true);
    }
    int32_t read_block(uint16_t addr, uint8_t cmd, uint8_t* out) { return i2c::smbus_read_block_data(bus.host.ad, addr, cmd, out); }
};

static std::string line(const battery::Info& i, const battery::Status& s) {
    battery::Text t;
    battery::format(t, 0, i, s);
    return {t.data(), t.size()};
}

static void test_smart() {
    ec.data = {acpi::kSystemIo, 0x62, 1}, ec.command = {acpi::kSystemIo, 0x66, 1};
    bus.base = kBase;
    bus.read = [](void*, uint32_t reg, uint8_t* out, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) if (!ec.access(m, reg + i, false, out + i)) return false;
        return true;
    };
    bus.write = [](void*, const uint8_t* p, uint32_t n) {
        for (uint32_t i = 0; i < n; i += 2) {
            uint8_t v = p[i + 1];
            if (!ec.access(m, p[i], true, &v)) return false;
        }
        return true;
    };
    bus.sleep_ms = [](void*, uint32_t ms) { slept += ms; };
    i2c::ec_smbus_init(bus, "\\_SB.EC0.SMB0", false);
    CHECK(!i2c::has_func(bus.host.ad, abi::kI2cFuncSmbusPec) && bus.host.ad.io_base == kBase && !bus.host.ad.detect);

    // The registers of a MacBook Air, full and with AC
    const std::pair<int, int> regs[] = {{0x03, 0x4080}, {0x08, 0xBBD}, {0x09, 8328}, {0x0A, 0}, {0x0F, 0x13BC}, {0x10, 0x13BC},
                                        {0x16, 0xC0E0}, {0x17, 1}, {0x18, 0x12C0}, {0x19, 0x1DB0}, {0x1A, 0x10}};
    for (const auto& r : regs) h.words[{0x0B, r.first}] = static_cast<uint16_t>(r.second);
    h.blocks[{0x0B, 0x20}] = "SMP", h.blocks[{0x0B, 0x21}] = "bq20z451", h.blocks[{0x0B, 0x22}] = "LION";
    h.words[{0x0A, 1}] = 0x1001;
    Smbus s;
    battery::Info i;
    battery::Status st;
    CHECK(battery::read_smart(s, i, st) && !h.unknown && h.transfers == 14 && slept);
    CHECK(line(i, st) == "battery0 state=full percent=100 rate=0mA remain=5052mAh full=5052mAh design=4800mAh volt=8328mV "
                         "design_volt=7600mV cycles=1 temp=27C type=\"LION\" model=\"bq20z451\" maker=\"SMP\"");
    CHECK(!st.critical);

    // Discharging in 10 mWh, with scaled currents and voltages
    h.words[{0x0B, 0x03}] = 0x8000, h.words[{0x0B, 0x0A}] = static_cast<uint16_t>(-150), h.words[{0x0B, 0x0F}] = 300, h.words[{0x0B, 0x10}] = 400;
    h.words[{0x0B, 0x09}] = 1200, h.words[{0x0B, 0x1A}] = 0x1110, h.words[{0x0B, 0x16}] = 0x0840;
    CHECK(battery::read_smart(s, i, st) && st.discharging && !st.charging && st.critical);
    CHECK(st.mv == 12000 && st.rate == 18000 && st.remain == 30000 && i.full == 40000 && battery::percent(i, st) == 75 && battery::minutes(i, st) == 100);

    // Errors, alarms, writes
    uint16_t v = 0;
    CHECK(i2c::smbus_read_word_data(bus.host.ad, 0x50, 0) == abi::kI2cErrNak);
    h.status = 0x18;
    CHECK(i2c::smbus_read_word_data(bus.host.ad, 0x0B, 9) == abi::kErrTimedOut);
    h.status = 0;
    h.ram[kBase + 1] = 0x40, h.ram[kBase + 0x25] = 0x0A << 1, h.ram[kBase + 0x26] = 0x34, h.ram[kBase + 0x27] = 0x12;
    CHECK(s.read_word(0x0B, 9, &v) && v == 1200 && bus.host.notify_count == 1 && bus.host.notify_addr == 0x0A && bus.host.notify_data == 0x1234);
    CHECK(!(h.ram[kBase + 1] & 0x40) && s.read_word(0x0B, 9, &v) && bus.host.notify_count == 1);
    CHECK(i2c::smbus_write_word_data(bus.host.ad, 0x0A, 1, 0x2003) == 0 && h.words[{0x0A, 1}] == 0x2003);
    i2c::SmbusData d{};
    d.block[0] = 32, memset(d.block + 1, 'x', 32);
    CHECK(i2c::smbus_xfer(bus.host.ad, 0x0B, 0, false, 0x2F, i2c::SmbusOp::kBlockData, &d) == 0 && h.blocks[{0x0B, 0x2F}] == std::string(32, 'x'));
    const int done = h.transfers;
    h.ram[kBase] = 0x09, h.busy = 1'000'000; // the firmware never ends its transfer
    CHECK(i2c::smbus_read_word_data(bus.host.ad, 0x0B, 9) == abi::kI2cErrBusy && h.transfers == done);
}

static void test_methods() {
    // _BIX and _BST of a Surface Pro 3
    acpi::Writer w;
    w.package(20);
    for (const uint32_t v : {0u, 1u, 0x15ABu, 0x155Cu, 1u, 0x1DB0u, 0x22Au, 0xB8u, 0x99u, 0x186A0u, ~0u, ~0u, ~0u, ~0u, 0x37u, 0x37u}) w.num(v);
    w.data(abi::kAcpiBuffer, "X883815", 8).data(abi::kAcpiString, "1155275012", 10).data(abi::kAcpiBuffer, "LION\0\0\0", 8).data(abi::kAcpiBuffer, "LGC-LGC\0\0\0\0", 12);
    battery::Info i;
    battery::Status s;
    CHECK(!battery::parse_info({w.out.data(), w.out.size() - 9}, true, i) && battery::parse_info({w.out.data(), w.out.size()}, true, i));
    const auto status = [&](uint32_t state, uint32_t rate, uint32_t remain) {
        acpi::Writer b;
        b.package(4).num(state).num(rate).num(remain).num(0x2126);
        CHECK(battery::parse_status({b.out.data(), b.out.size()}, s));
    };
    status(0, 0x37, 0x155C);
    CHECK(line(i, s) == "battery0 state=full percent=100 rate=55mA remain=5468mAh full=5468mAh design=5547mAh volt=8486mV design_volt=7600mV "
                        "cycles=153 type=\"LION\" model=\"X883815\" maker=\"LGC-LGC\" serial=\"1155275012\"");
    status(2, 1000, 2734);
    CHECK(s.charging && battery::percent(i, s) == 50 && battery::minutes(i, s) == 164);
    status(5, 0, 100);
    CHECK(s.discharging && s.critical && battery::minutes(i, s) == battery::kUnknown);
    status(1, ~0u, ~0u);
    CHECK(line(i, s).find("battery0 state=discharging full=") == 0);

    acpi::Writer o; // _BIF
    o.package(13);
    for (const uint32_t v : {0u, 48000u, ~0u, 1u, ~0u, 250u, 100u, 10u, 10u}) o.num(v);
    o.data(abi::kAcpiString, " a\"b ", 5).num(0).data(abi::kAcpiString, "", 0).none();
    CHECK(battery::parse_info({o.out.data(), o.out.size()}, false, i) && !i.amps && i.cycles == battery::kUnknown);
    status(0, 0, 24000);
    CHECK(line(i, s) == "battery0 state=idle percent=50 rate=0mW remain=24000mWh design=48000mWh volt=8486mV model=\"a?b\"");
}

int main() {
    test_smart();
    test_methods();
    printf("%s test-battery: %d failed\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
