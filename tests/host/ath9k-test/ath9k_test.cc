// Host test of net/drivers/ath9k/hw.cc: the registers after a channel change must be those of Linux
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// With -DLINUX_REF and the ath9k objects of a Linux tree (linux_ref.sh) it runs Linux next to the
// driver, shows each difference and prints the table in golden.h.

#include <map>
#include <string>

#include "chip.h"
#include "golden.h"

namespace {

// Registers where the driver differs on purpose or that hold no settings
bool compared(uint32_t r) {
    if (r >= 0x8800 && r < 0x9800) return false; // key table
    switch (r) {
    case 0x0024: case 0x00A0: case 0x00A4: case 0x00A8: case 0x00AC: case 0x00B0: case 0x00B4: // interrupts: driver.cc
    case 0x0080: case 0x0084: case 0x0088: case 0x002C: case 0x0028:
    case 0x4004: case 0x4014: case 0x4040: case 0x4044: // PCI Express setup, Linux does it elsewhere
    case 0x4028: case 0x402C: case 0x4034:
    case 0x4000: case 0x7000: case 0x7040: case 0x704C:
    case 0x8048: case 0x804C: case 0x8050: case 0x8244: // diagnosis: no key search here; clock of the MAC
    case 0x8040: case 0x8044: // multicast filter, set later by Linux
    case 0x99F0: // calibration mode, IQ calibration is not used
        return false;
    }
    return true;
}
uint32_t settings(Chip& c, uint32_t r) {
    uint32_t v = c.at(r);
    if (r == 0x9920) v &= ~0x1F000u; // IQ calibration started
    return v;
}

uint64_t state_hash(Chip& c) {
    uint64_t h = 0xCBF29CE484222325u;
    for (uint32_t r = 0; r < 0x10000; r += 4)
        if (compared(r)) h = (h ^ settings(c, r)) * 0x100000001B3u;
    return h;
}

} // namespace

#ifdef LINUX_REF
extern "C" {
unsigned m_rd(unsigned r) { return g_chip->read(r); }
void m_wr(unsigned r, unsigned v) { g_chip->write(r, v); }
unsigned short m_ee(unsigned w) { return w < g_chip->eeprom.size() ? g_chip->eeprom[w] : 0xFFFF; }
int ref_init(void);
int ref_reset(int freq, int max_dbm);
}
#endif

int main() {
#ifdef LINUX_REF
    unsigned total = 0;
    std::map<uint32_t, std::string> seen;
#endif
    size_t at = 0;
    static constexpr struct { unsigned minor; bool open_loop; int offset; } kBoards[] = {
        {0x16, false, -5}, {0x16, false, 0}, {0x16, true, -5}, {0x16, true, 0}, {0x13, false, -5}, {0x10, false, -5}, {0x02, false, -5}};
    static constexpr uint16_t kFreqs[] = {2412, 2437, 2462, 2472, 5180, 5240, 5320, 5500, 5700, 5745, 5825};
    for (unsigned seed = 1; seed <= 28; ++seed) {
        const auto& board = kBoards[seed % 7];
        Chip mine;
        make_eeprom(mine, seed, board.minor, board.open_loop, board.offset);
        g_chip = &mine;
        Hw hw;
        const char* err = hw.start(0);
        CHECK(!err);
        if (err) { std::printf("seed %u: %s\n", seed, err); continue; }
        CHECK(hw.has_2ghz && hw.has_5ghz && hw.mac[5] == seed);
#ifdef LINUX_REF
        Chip linux_chip;
        linux_chip.eeprom = mine.eeprom;
        g_chip = &linux_chip;
        if (const int rc = ref_init()) { std::printf("seed %u: Linux init %d\n", seed, rc); return 1; }
#endif
        for (uint16_t f : kFreqs) {
            g_chip = &mine;
            CHECK(hw.set_channel(f));
#ifdef LINUX_REF
            g_chip = &linux_chip;
            if (const int rc = ref_reset(f, 20)) { std::printf("Linux reset %d\n", rc); return 1; }
            for (uint32_t r = 0; r < 0x10000; r += 4) {
                const uint32_t a = settings(mine, r), b = settings(linux_chip, r);
                if (!compared(r) || a == b) continue;
                ++total;
                char line[120];
                std::snprintf(line, sizeof(line), "%04x: %08x, Linux %08x (seed %u, %u MHz)", r, a, b, seed, f);
                seen.emplace(r, line);
            }
            std::printf("GOLDEN %#018llxull,\n", static_cast<unsigned long long>(state_hash(linux_chip)));
#else
            const bool same = at < sizeof(kLinuxState) / sizeof(kLinuxState[0]) && state_hash(mine) == kLinuxState[at];
            CHECK(same);
            if (!same) std::printf("  seed %u, %u MHz differs from Linux\n", seed, f);
#endif
            ++at;
        }
    }
#ifdef LINUX_REF
    for (auto& e : seen) std::printf("%s\n", e.second.c_str());
    std::printf("%u differences in %zu registers, %zu states\n", total, seen.size(), at);
    return total != 0;
#endif

    // A board without a valid EEPROM must not transmit.
    {
        Chip c;
        make_eeprom(c, 1, 0x16, false, -5);
        g_chip = &c;
        c.eeprom[0x180] ^= 1;
        Hw hw;
        const char* err = hw.start(0);
        CHECK(err && !std::strcmp(err, "bad checksum"));
        c.eeprom[0] = 0;
        Hw none;
        err = none.start(0);
        CHECK(err && !std::strcmp(err, "bad magic"));
    }
    // The same board stored with the other byte order
    {
        Chip c;
        make_eeprom(c, 5, 0x16, false, 0);
        Hw a, b;
        g_chip = &c;
        CHECK(!a.start(0));
        for (uint16_t& w : c.eeprom) w = __builtin_bswap16(w);
        CHECK(!b.start(0));
        CHECK(!std::memcmp(&a.eep.d, &b.eep.d, sizeof(EepromData)));
    }
    // Noise floor: the median of the readings goes back into the chip, within the limits of the band
    {
        Chip c;
        make_eeprom(c, 2, 0x16, false, -5);
        g_chip = &c;
        Hw hw;
        CHECK(!hw.start(0) && hw.set_channel(2437));
        auto measure = [&](int dbm) {
            c.at(0x9864) = (c.at(0x9864) & ~0x1FF00000u) | (static_cast<uint32_t>(dbm) & 0x1FFu) << 20;
            hw.calibrate();
        };
        for (int v : {-110, -110, -110, -111, -60, -109}) measure(v);
        CHECK(hw.nf[0] == -110);
        for (int i = 0; i < 5; ++i) measure(-60);
        CHECK(hw.nf[0] == -97);
        c.nf_busy = true;
        const uint64_t before = c.writes;
        measure(-120);
        CHECK(c.writes == before && hw.nf[0] == -97);
        c.nf_busy = false;
        c.cal_hangs = true;
        CHECK(!hw.set_channel(2412));
    }
    std::printf("ath9k_test: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed != 0;
}
