// CI20: clock, supplies and reset of the Wi-Fi chip against models of the CGU, RTC, GPIO, I2C0 and the ACT8600
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "hal/hal.h"
#include "hal/common/percpu.h"

// In place of mips_hal.h, whose instructions no host can assemble
namespace mips_hal {
constexpr uintptr_t kKseg0Base = 0x80000000u;
constexpr uint32_t kPageSize = 4096;
std::string g_log;
void print(const char* s) { g_log += s; }
} // namespace mips_hal

#define CI20_HOST_TEST
#include "hal/mips/ci20/wifi.h"

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(c) (++g_checks, (c) ? void() : (++g_failed, void(std::printf("line %d: %s\n", __LINE__, #c))))

struct Event {
    std::string what;
    uint64_t us;
};

struct Board {
    std::map<uint32_t, uint32_t> regs;
    std::map<uint32_t, uint32_t> latch; // GPIO: INT, MSK, PAT1, PAT0 of each port
    std::vector<Event> events;
    std::vector<std::string> errors;
    std::string log;
    uint64_t ticks = 0xFFFFFF00u; // the low half of the counter runs over early
    bool pmic = true, rtc = true;
    uint8_t supply[256] = {};
    std::vector<uint32_t> cmds;
    std::vector<uint8_t> in;
    bool rtc_open = false, hold = false, enabled = false;
    uint32_t aborted = 0;

    void event(const std::string& what) { events.push_back({what, ticks / 3u}); }
    // Position in the sequence, -1 when it did not happen
    int at(const std::string& what) const {
        for (size_t i = 0; i < events.size(); ++i) if (events[i].what == what) return int(i);
        return -1;
    }
    uint64_t between(const std::string& a, const std::string& b) const {
        const int i = at(a), j = at(b);
        return i < 0 || j < i ? 0 : events[size_t(j)].us - events[size_t(i)].us;
    }
    // Output level of a pin: 0, 1, or 2 for anything else
    int pin(uint32_t port, uint32_t bit) {
        const auto v = [&](uint32_t reg) { return latch[port << 8 | reg] >> bit & 1u; };
        if (v(ci20::kGpioInt) || !v(ci20::kGpioMsk) || v(ci20::kGpioPat1)) return 2;
        return int(v(ci20::kGpioPat0));
    }

    void stop() {
        if (cmds.empty()) return;
        if (regs[ci20::kI2c0Base + ci20::kI2cTar] != 0x5Au) errors.push_back("another chip on I2C0");
        if (!pmic) aborted = 1;
        else if (cmds.size() != 2) errors.push_back("length of an I2C transfer");
        else {
            const uint32_t reg = cmds[0];
            if (reg != 0x60u && reg != 0x61u) errors.push_back("another supply of the ACT8600");
            if (cmds[1] & 0x100u) in.push_back(supply[reg & 0xFFu]);
            else {
                supply[reg & 0xFFu] = uint8_t(cmds[1]);
                event(reg == 0x60u ? "ldo6 volts" : "ldo6 on");
            }
        }
        cmds.clear();
    }

    uint32_t read(uint32_t a) {
        using namespace ci20;
        ++ticks;
        if (a == kTcuBase + kOstCntl) return ticks += 30, uint32_t(ticks);
        if (a == kTcuBase + kOstCnth) return uint32_t(ticks >> 32);
        if (a == kRtcBase + kRtcCtrl) return rtc ? kRtcReady : 0u;
        if (a == kRtcBase + kRtcWenr) return rtc_open ? kRtcWritable : 0u;
        if (a == kI2c0Base + kI2cEnsta) return enabled;
        if (a == kI2c0Base + kI2cSta) return kI2cTxEmpty | (in.empty() ? 0u : kI2cRxReady);
        if (a == kI2c0Base + kI2cTxAbort) return aborted;
        if (a == kI2c0Base + kI2cCintr) return aborted = 0;
        if (a == kI2c0Base + kI2cDc) {
            if (in.empty()) return errors.push_back("I2C read without data"), 0u;
            const uint8_t v = in.front();
            in.erase(in.begin());
            return v;
        }
        return regs[a];
    }

    void write(uint32_t a, uint32_t v) {
        using namespace ci20;
        ++ticks;
        if (a >= kGpioBase && a < kGpioBase + kGpioPorts * 0x100u) return gpio(a - kGpioBase, v);
        if (a == kRtcBase + kRtcWenr) return void(rtc_open = v == kRtcWriteMagic);
        if (a == kRtcBase + kRtcCkpcr) {
            if (!rtc_open) return errors.push_back("RTC write while locked");
            if (v == kClk32kOut) event("32 kHz");
            rtc_open = false;
        }
        if (a == kI2c0Base + kI2cEnb) enabled = v & 1u;
        if (a == kI2c0Base + kI2cDc) {
            if (!enabled || !hold) errors.push_back("I2C command outside of a transfer");
            cmds.push_back(v);
            return;
        }
        if (a == kI2c0Base + kI2cCtrl) {
            hold = v & kI2cHoldStop;
            if (!hold) stop();
        }
        if (a == kCguBase + kCguMsc1Cdr) event("msc1 clock");
        regs[a] = v;
    }

    void gpio(uint32_t off, uint32_t v) {
        const uint32_t port = off >> 8, reg = off & 0xF0u, how = off & 0xFu;
        if (how != ci20::kGpioSet && how != ci20::kGpioClear) return errors.push_back("GPIO write without set or clear");
        const int reset = pin(5, 7), power = pin(1, 19);
        uint32_t& l = latch[port << 8 | reg];
        l = how == ci20::kGpioSet ? l | v : l & ~v;
        if (const int now = pin(5, 7); now != reset && now != 2) event(now ? "reset high" : "reset low");
        if (const int now = pin(1, 19); now != power && now != 2) event(now ? "power on" : "power off");
    }

    // Clocks as a boot loader leaves them: MPLL 1200 MHz, EXCLK on SCLK_A, APB from the MPLL divided by 12
    explicit Board(uint32_t mux) {
        using namespace ci20;
        regs[kCguBase + kCguClockControl] = 2u << 30 | 2u << 24 | 11u << 16;
        regs[kCguBase + kCguMpll] = 24u << 19 | kPllEnable;
        regs[kCguBase + kCguMsc0Cdr] = mux << 30 | 0x0Bu;
        regs[kCguBase + kCguClkgr0] = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < 256; ++i) supply[i] = uint8_t(i * 7u + 1u);
        supply[0x60] = 0xC0u | 0x39u;
        supply[0x61] = 0x15u;
    }
};

Board* g_board = nullptr;

struct Run {
    Board b;
    uint32_t before;
    explicit Run(uint32_t mux, bool pmic = true, bool rtc = true) : b(mux) {
        b.pmic = pmic;
        b.rtc = rtc;
        g_board = &b;
        mips_hal::g_log.clear();
        before = ci20::g_devices.count();
        ci20::add_wifi();
        b.log = mips_hal::g_log;
        for (const std::string& e : b.errors) std::printf("model: %s\n", e.c_str());
        CHECK(b.errors.empty());
    }
    bool added() const { return ci20::g_devices.count() == before + 1u; }
};

void sequence(uint32_t mux, uint32_t want_khz) {
    Run r(mux);
    Board& b = r.b;
    CHECK(r.added() && b.log.empty());
    if (!r.added()) return;
    const hal::PlatformDevice& d = ci20::g_devices.data()[r.before];
    CHECK(d.phys == 0x13460000u && d.size == 0x1000u && d.irq == 36u && d.kind == abi::kPlatformBcmSdioWifi);
    CHECK(std::string(d.compat) == "ingenic,jz4780-mmc" && d.clock_khz == want_khz && d.clock_khz <= 25000u);

    CHECK(b.at("msc1 clock") >= 0 && b.at("reset low") >= 0 && b.at("reset low") < b.at("32 kHz"));
    CHECK(b.at("32 kHz") < b.at("power on") && b.at("power on") < b.at("ldo6 volts"));
    CHECK(b.at("ldo6 volts") < b.at("ldo6 on") && b.at("ldo6 on") < b.at("reset high"));
    CHECK(b.between("power on", "ldo6 volts") >= 1400u && b.between("ldo6 on", "reset high") >= 150'000u);
    CHECK(b.ticks / 3u - b.events[size_t(b.at("reset high"))].us >= 10'000u);
    CHECK(b.pin(5, 7) == 1 && b.pin(1, 19) == 1 && b.at("power off") < b.at("power on"));

    CHECK(b.supply[0x60] == (0xC0u | 0x24u) && b.supply[0x61] == (0x80u | 0x15u)); // 1.8 V, the other bits as they were
    bool same = true;
    for (uint32_t i = 0; i < 256; ++i) if (i != 0x60 && i != 0x61) same = same && b.supply[i] == uint8_t(i * 7u + 1u);
    CHECK(same);

    // the source of all controllers and the divider of the SD slot stay
    CHECK(b.regs[ci20::kCguBase + ci20::kCguMsc0Cdr] == (mux << 30 | 0x0Bu));
    CHECK(b.regs[ci20::kCguBase + ci20::kCguClkgr0] == ~(1u << 11 | 1u << 5));
    // pins 20 to 25 of port D: function 0; pin 9 is an input
    for (const uint32_t reg : {ci20::kGpioInt, ci20::kGpioMsk, ci20::kGpioPat1, ci20::kGpioPat0}) CHECK(!(b.latch[3u << 8 | reg] & 0x3Fu << 20));
    CHECK((b.latch[3u << 8 | ci20::kGpioMsk] >> 9 & 1u) && (b.latch[3u << 8 | ci20::kGpioPat1] >> 9 & 1u));
}

} // namespace

uint32_t ci20::reg_r(uint32_t addr) { return g_board->read(addr); }
void ci20::reg_w(uint32_t addr, uint32_t v) { g_board->write(addr, v); }

int main() {
    alignas(4096) static uint8_t ram[64 * 4096];
    ci20::g_mem.set_direct(reinterpret_cast<uintptr_t>(ram) - 0x100000u);
    ci20::g_mem.add(0x100000u, sizeof(ram));
    {
        Board probe(2);
        g_board = &probe;
        CHECK(ci20::pll_hz(ci20::kCguMpll) == 1'200'000'000u && ci20::apb_hz() == 100'000'000u);
    }
    sequence(2, 25000); // MPLL
    sequence(1, 24000); // SCLK_A on EXCLK
    {
        Run r(0); // the SD slot found no source
        CHECK(!r.added() && r.b.events.empty());
    }
    {
        Run r(2, false);
        CHECK(!r.added() && r.b.log == "wifi: no answer from the ACT8600 on I2C0\n");
        CHECK(r.b.pin(1, 19) == 0 && r.b.pin(5, 7) == 0);
    }
    {
        Run r(2, true, false);
        CHECK(!r.added() && r.b.log == "wifi: the RTC does not give the 32 kHz clock\n");
        CHECK(r.b.at("power on") < 0 && r.b.at("ldo6 on") < 0 && r.b.pin(5, 7) == 0);
    }
    std::printf("ci20_wifi_power_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
