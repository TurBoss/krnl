// Juniper XT SMC. See Linux radeon/{rv770_smc,rv770_dpm,cypress_dpm}.c
// and the packed RV770_SMC_STATETABLE in rv770_smc.h.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "dma.h"
#include "drivers/common/amd_fw.h"

namespace fb::juniper {

// Only the 27 MHz, 850/1200 MHz GDDR5 configuration tested on 1787:2312.
// The base profile keeps BIOS memory timings and zero GPIO write masks.
// Only the matching board profile below may extend it.
struct PowerTable {
    static constexpr unsigned initial = 184, state_size = 280, level_size = 92;
    uint32_t words[(initial + 4*state_size)/4]{};
    template<class Read>
    bool build(Read read) {
        if (read(0x600) != 0x00200000 || read(0x604) != 2 || read(0x608) != 0x100fbd80 ||
            read(0x624) != 0x89d00030 || read(0x628) != 0x0304ffff ||
            read(0x62c) != 0x89d00030 || read(0x630) != 0x030cffff ||
            read(0x648) != 0x0700ffcf || read(0x64c) != 0x002581f4 ||
            read(0x790) != 2 || read(0x794) || read(0x85c) || read(0x860)) return false;
        words[0] = 0x00040000; // internal thermal protection, GDDR5
        for (unsigned state = 0; state < 3; ++state) {
            auto* sw = words + (initial + state*state_size)/4;
            sw[0] = 1u << 24;
            for (unsigned i = 0; i < 3; ++i) {
                auto* p = sw + 1 + i*level_size/4;
                const unsigned n = state == 2 ? i : 2;
                // Board performance levels in 10 kHz. Use the exact BIOS
                // feedback divider for the top level, never exceed it.
                constexpr uint32_t clocks[] = {15700, 50000, 85000};
                constexpr uint32_t limits[] = {0x0f4b, 0x04381491, 0x114d5265};
                constexpr uint32_t feedback[] = {0x100ba12f, 0x101284bd, 0x100fbd80};
                p[0] = 0x0a000000;
                p[1] = 0x01000f03;
                p[2] = state == 2 ? limits[i] : 0xffff;
                p[3] = state == 2 && i == 2 ? 0x4a4cb : 0x6978;
                p[4] = (8u >> n) << 20;
                p[5] = 2;
                p[6] = feedback[n];
                p[7] = 2;
                p[9] = clocks[n];
                constexpr unsigned memory[] = {0x624, 0x628, 0x62c, 0x630, 0x648, 0x64c, 0x85c, 0x860};
                for (unsigned j = 0; j < 8; ++j) p[10+j] = read(memory[j]);
                p[18] = 120000;
                p[19] = 1200 << 16;
                p[20] = 0xffff0000;
                p[21] = 1000 << 16;
            }
        }
        return true;
    }
};

// Board 113-110419-001. VoltageObjectInfo uses GPIO 15/19 for VDDC
// and 18 for VDDCI. Check both PCI IDs, the boot VID and the memory
// timings before permitting SMC control. No arbitrary voltage requests.
template<class Read>
bool board_profile(Read r) {
    return r(0x4000) == 0x68ba1002 && r(0x402c) == 0x23121787 &&
           (r(0x63c) & 0x4c1) == 0x400 && (r(0x678) & 0xc8000) == 0x88000 &&
           r(0x2760) == 0x125a && r(0x2774) == 0x1917080a && r(0x2778) == 0x0e130920 &&
           r(0x28a0) == 0x3167398c && r(0x28a4) == 0x100e5540 && r(0x28a8) == 0x05171e24 &&
           r(0x28ac) == 0x00f26a00 && r(0x28bc) == 0x20331111 && r(0x28c0) == 0x20331111 &&
           r(0x27b0) == 0x19191919 && r(0x2aac) == 0xb5b &&
           r(0x2a04) == 0x20140b5b && r(0x2a2c) == 0xa8c0814a && (r(0x29f4) & 0x10000);
}

// Memory transitions are synchronized to the single tested VBE scanout.
template<class Read>
bool memory_display(Read r, unsigned width, unsigned height, unsigned pitch) {
    if (width != 1024 || height != 768 || pitch != 4096 || (r(0x4fc) & 7)) return false;
    constexpr unsigned offsets[] = {0, 0xc00, 0x9800, 0xa400, 0xb000, 0xbc00};
    for (unsigned off : offsets)
        if ((r(0x6e70+off) & 1) != unsigned(off == 0)) return false;
    return true;
}

inline void enable_voltages(PowerTable& table) {
    auto* w = table.words;
    w[0] = 0x00060300; // internal thermal, GDDR5, stepped VDDC, max VID 3
    w[9] = 0x40000;
    w[10] = 0x08000;
    w[11] = 0x80000;
    w[12] = 0x88000;
    w[42] = 0x88000;
    w[44] = 0x40000;
    constexpr uint32_t vid[] = {950, 1100, 1200};
    constexpr unsigned index[] = {0, 2, 3};
    for (unsigned state = 0; state < 3; ++state) {
        for (unsigned i = 0; i < 3; ++i) {
            auto* p = w + (PowerTable::initial + state*PowerTable::state_size + 4 + i*PowerTable::level_size)/4;
            const auto n = state == 2 ? i : 2;
            p[19] = (vid[n] << 16) | (index[n] << 8);
            // Memory I/O uses the board's single run-state setting.
            p[21] = state == 2 ? (1100u << 16) | 0x100 : 1000u << 16;
        }
    }
}

// SMC_Evergreen_MCRegisters for the A2419LCA.HGK 1 GiB GDDR5 board.
// These are the board's ATOM AC timing ranges as programmed by Radeon.
// Entries pack the S0 and S1 MMIO word indices, in that order.
struct MemoryTable {
    uint32_t count = 9u << 24;
    uint32_t addresses[16] = {
        0x0a9b0a28, 0x0a9c0a29, 0x0a9d0a2a, 0x0a9e0a2b, 0x0a9f0a2f,
        0x0aa00a30, 0x0aa20aab, 0x0a810a81, 0x0a8b0a8b
    };
    uint32_t timing[5][16]{};
    void build(PowerTable& table) {
        constexpr uint32_t ranges[][9] = {
            {0x3167398c, 0x100e5540, 0x05171e24, 0x00e36a00, 0x20335155,
             0x20335155, 0xb5b, 0x20140b5b, 0xa8c0874a},
            {0x08110821, 0x050754a0, 0x00c1070c, 0x00004000, 0x20333133,
             0x20333133, 2, 0x20140002, 0xa180868a},
            {0x10221063, 0x0a0954e0, 0x01920e10, 0x00404000, 0x20335155,
             0x20335155, 0x12b, 0x2014012b, 0xa300868a},
        };
        for (unsigned i = 0; i < 5; ++i)
            for (unsigned j = 0; j < 9; ++j) timing[i][j] = ranges[i < 3 ? i : 0][j];
        auto* low = table.words + (PowerTable::initial + 2*PowerTable::state_size + 4)/4;
        for (unsigned i = 0; i < 3; ++i)
            low[i*PowerTable::level_size/4] = ((11+i) << 24) | ((2+i) << 16) | (i == 2 ? 0x100 : 0);
        low[1] = 0x01001800; // strobe mode, no EDC at 300 MHz
        low[10] = 0x85b20018;
        low[11] = 0x2304ffff;
        low[12] = 0x05b20018;
        low[13] = 0x230cffff;
        low[14] = 0x0700ffc8;
        low[18] = 30000;
    }
};
static_assert(sizeof(MemoryTable) == 388);

inline bool known_smc(const uint8_t* data, size_t bytes) {
    if (bytes != 24352) return false;
    // The table layout and interrupt vectors below belong to revision 0x12f.
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < bytes; ++i) hash = (hash ^ data[i]) * 16777619u;
    return hash == 0x06e60cccu;
}

struct Smc {
    uintptr_t m;
    uint32_t read(unsigned reg) const { return mmio_r32(m, reg); }
    void set(unsigned reg, uint32_t value) const { mmio_w32(m, reg, value); }
    void ram(unsigned address, uint32_t word) const {
        set(0x200, 0x10000 | address);
        set(0x204, word);
    }
    bool message(unsigned msg) const {
        set(0x20c, (read(0x20c) & ~255u) | msg);
        for (unsigned i = 0; i < 200000; ++i) {
            const auto response = (read(0x20c) >> 8) & 255;
            if (response) return response == 1;
        }
        return false;
    }
    bool upload(const uint8_t* data, const PowerTable& table) const {
        set(0x208, read(0x208) & ~1u);
        set(0x208, read(0x208) & ~0x800u);
        for (unsigned i = 0; i < 0x8000; i += 4) ram(i, 0);
        for (unsigned i = 0; i < 24352; i += 4) {
            const auto word = __builtin_bswap32(abi::rd_le32(data+i));
            ram(0x100+i, word);
            set(0x200, 0x10100+i);
            if (read(0x204) != word) return false;
        }
        // First writable interrupt vector is FFD8. The reset vector is 04F6.
        for (unsigned i = 0; i < 6; ++i) set(0x218+i*4, 0x0b050b05);
        set(0x230, 0x0b05118b);
        set(0x234, 0x0b200b05);
        set(0x238, 0x04f604f6);
        set(0x23c, 0x04f604f6);
        for (unsigned i = 0; i < sizeof(table.words)/4; ++i) ram(0x7000+i*4, table.words[i]);
        for (unsigned i = 0; i < sizeof(table.words)/4; ++i) {
            set(0x200, 0x17000+i*4);
            if (read(0x204) != table.words[i]) return false;
        }
        constexpr unsigned soft = 0x134;
        ram(soft, 168750);       // 100 ms vblank timeout, 27 MHz / 16
        ram(soft+0xc, 1687);
        ram(soft+0x10, 1687);
        ram(soft+0x2c, 25312);
        ram(soft+0x68, 1);
        ram(soft+0x78, 12420);
        ram(soft+0x90, 0xaa);
        return true;
    }
    bool prepare_memory(const MemoryTable& mc) const {
        for (unsigned i = 0; i < sizeof(mc); i += 4) {
            uint32_t word;
            __builtin_memcpy(&word, reinterpret_cast<const uint8_t*>(&mc)+i, 4);
            ram(0x7518+i, word);
            set(0x200, 0x17518+i);
            if (read(0x204) != word) return false;
        }
        // Keep S1 running while initializing S0. The firmware switches at
        // vblank. Alternate timing banks must be valid on both channels.
        if (!(read(0x29f4) & 0x10000)) return false;
        constexpr unsigned pairs[][2] = {
            {0x2a6c,0x28a0}, {0x2a70,0x28a4}, {0x2a74,0x28a8}, {0x2a78,0x28ac},
            {0x2b1c,0x28b4}, {0x2b20,0x28b8}, {0x2a7c,0x28bc}, {0x2a80,0x28c0},
            {0x2a84,0x2a0c}, {0x2a88,0x2aac}, {0x2b48,0x2b44}
        };
        for (const auto& pair : pairs) set(pair[0], read(pair[1]));
        // State zero retains the firmware boot timings and refresh rate.
        constexpr uint32_t arb[] = {0x04040101, 0x0e0e0506, 0x1917080a,
                                    0x08020005, 0x080b0513, 0x0e130921};
        for (unsigned i = 0; i < 6; ++i) set(0x27f0+i*4, arb[i]);
        set(0x27b0, (read(0x27b0) & 255) | 0x190e0400);
        set(0x2808, (read(0x2808) & ~0xfffe0u) | 0x8000);
        set(0x714, (read(0x714) & ~0x0f00000fu) | 0x0d00000c);
        ram(0x198, 1); // active memory sequencer is S1
        return true;
    }
    const char* start(bool memory, bool& active) const {
        const auto pm = read(0x63c), sclk = read(0x644), mclk = read(0x648);
        set(0x6d0, 0x6978); // sampling period
        set(0x6d8, 0x200);
        for (unsigned i = 0; i < 15; ++i) set(0x694+i*4, i ? 0x8822 : 0x9024);
        set(0x640, 0x200);
        set(0x6e8, 200);
        set(0x610, read(0x610) | 0x20);
        set(0x690, 0xc00033);
        set(0x208, read(0x208) | 1);
        set(0x208, read(0x208) | 0x800);
        if (!message(0x5e)) {
            set(0x208, read(0x208) & ~0x801u);
            return "no-response";
        }
        set(0x648, memory ? mclk & ~0x20u : mclk | 0x20); // MPLL_PWRMGT_OFF
        set(0x644, sclk & ~0x11u);
        set(0x63c, (pm & ~4u) | 1); // enable thermal protection and DPM
        if (message(0x20) && message(0x13) && message(0x41)) {
            active = true;
            return "active";
        }
        if (!message(0x40)) return "recovery";
        set(0x63c, pm);
        set(0x644, sclk);
        set(0x648, mclk);
        set(0x208, read(0x208) & ~0x801u);
        return "state";
    }
};

inline const char* start_power(Device& d, bool full) {
    Smc smc{d.mmio};
    if ((smc.read(0x63c) & 1) || (smc.read(0x208) & 1)) return "inherited";
    PowerTable table{};
    auto read = [&](unsigned reg) { return smc.read(reg); };
    if (!table.build(read)) return "unsupported";
    MemoryTable mc{};
    const bool voltage = full && board_profile(read);
    const bool memory = voltage && d.mmio_bytes >= 0x12a74 && memory_display(read, d.width, d.height, d.pitch);
    if (voltage) enable_voltages(table);
    if (memory) mc.build(table);
    amd::FirmwareReader fw(*d.io);
    uint8_t* data = nullptr;
    size_t size = 0;
    bool legacy = false;
    const char* result = "firmware";
    bool active = false;
    if (fw.load("JUNIPER", "smc", &data, &size, &legacy) && legacy && known_smc(data, size))
        result = smc.upload(data, table) && (!memory || smc.prepare_memory(mc))
            ? smc.start(memory, active) : "verify";
    d.voltage = active && voltage;
    usr::free(data);
    return result;
}

} // namespace fb::juniper
