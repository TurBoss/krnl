// Host checks for the Juniper power table. No MMIO or firmware required.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/power.h"
#include <cassert>
#include <initializer_list>

int main() {
    using namespace fb::juniper;
    uint32_t regs[0x13000/4]{};
    regs[0x600/4] = 0x00200000;
    regs[0x604/4] = 2;
    regs[0x608/4] = 0x100fbd80;
    regs[0x624/4] = regs[0x62c/4] = 0x89d00030;
    regs[0x628/4] = 0x0304ffff;
    regs[0x630/4] = 0x030cffff;
    regs[0x648/4] = 0x0700ffcf;
    regs[0x64c/4] = 0x002581f4;
    regs[0x790/4] = 2;
    auto read = [&](unsigned off) { return regs[off/4]; };
    PowerTable t{};
    assert(t.build(read));
    static_assert(sizeof(t) == 0x518);
    for (unsigned i = 1; i < 184/4; ++i) assert(t.words[i] == 0);
    const uint32_t* boot = t.words + 0xbc/4;
    constexpr unsigned clocks[] = {15700, 50000, 85000};
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t* level = t.words + (0x2ec + i*92)/4;
        assert(level[9] == clocks[i]);
        for (unsigned j = 10; j < 23; ++j) assert(level[j] == boot[j]);
        const uint64_t freq = uint64_t(level[6] & 0x3ffffff) * 2700 / (16384 * (level[4] >> 20));
        assert(freq <= clocks[i] && clocks[i]-freq <= 5);
    }
    // Match the electrical configuration separately from the display.
    regs[0x4000/4] = 0x68ba1002;
    regs[0x402c/4] = 0x23121787;
    regs[0x63c/4] = 0x7604;
    regs[0x678/4] = 0x88000;
    regs[0x2760/4] = 0x125a;
    regs[0x2774/4] = 0x1917080a;
    regs[0x2778/4] = 0x0e130920;
    regs[0x28a0/4] = 0x3167398c;
    regs[0x28a4/4] = 0x100e5540;
    regs[0x28a8/4] = 0x05171e24;
    regs[0x28ac/4] = 0x00f26a00;
    regs[0x28bc/4] = regs[0x28c0/4] = 0x20331111;
    regs[0x27b0/4] = 0x19191919;
    regs[0x2aac/4] = 0xb5b;
    regs[0x2a04/4] = 0x20140b5b;
    regs[0x2a2c/4] = 0xa8c0814a;
    regs[0x29f4/4] = 0x10300;
    assert(board_profile(read));
    for (auto off : {0x402c, 0x678, 0x2774, 0x28ac, 0x2a2c, 0x29f4}) {
        regs[off/4] ^= 0x8000 | 0x10000;
        assert(!board_profile(read));
        regs[off/4] ^= 0x8000 | 0x10000;
    }
    regs[0x6e70/4] = 1;
    assert(memory_display(read, 1024, 768, 4096));
    assert(!memory_display(read, 1920, 1080, 7680));
    regs[0x7a70/4] = 1;
    assert(!memory_display(read, 1024, 768, 4096));
    enable_voltages(t);
    assert(t.words[42] == 0x88000 && t.words[44] == 0x40000);
    assert(boot[19] == 0x04b00300 && boot[21] == 0x03e80000);
    MemoryTable mc{};
    mc.build(t);
    assert(mc.count == 9u << 24 && mc.timing[2][0] == 0x10221063);
    assert(mc.timing[3][0] == 0x3167398c);
    constexpr uint32_t vddc[] = {0x03b60000, 0x044c0200, 0x04b00300};
    for (unsigned i = 0; i < 3; ++i) {
        auto* p = t.words + (0x2ec+i*92)/4;
        assert((p[0] >> 16) == ((11+i)*256 + 2+i));
        assert(p[18] == (i ? 120000u : 30000u));
        assert(p[19] == vddc[i] && p[21] == 0x044c0100);
        assert(p[10] == (i ? 0x89d00030 : 0x85b20018));
    }
    regs[0x624/4] ^= 1;
    assert(!t.build(read));
    uint8_t invalid[24352]{};
    assert(!known_smc(nullptr, 0));
    assert(!known_smc(invalid, sizeof(invalid)));
}
