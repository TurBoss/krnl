// NVIDIA Tesla/Fermi common device state: VRAM helpers, per-generation hooks and PTIMER setup
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/fb_drv.h"
#include "drivers/nv-common/nv_mmio.h"
#include "drivers/nv-common/wait.h"
#include "core/util/range_heap.h"

namespace fb::nv {

using VramHeap = gpu::RangeHeap;

// Both drivers map all of VRAM linearly (kind 0) at this GPU virtual address.
inline constexpr uint64_t kVmBase = 0x0100000000ull;

// Driver-owned VRAM at the top of the CPU-visible BAR1 window.
inline constexpr uint64_t kCpuPoolSize = 8ull << 20;

struct Mem {
    uint64_t vram = 0;
    uint64_t size = 0;
    [[nodiscard]] uint64_t va() const { return kVmBase + vram; }
    [[nodiscard]] explicit operator bool() const { return size != 0; }
};

struct Gpu;
struct Bios;
struct PllLimits;
struct Disp;
struct DispGf119;

// PLL limit table versions 0x10-0x21 address PLLs through a per-chipset register map (nouveau bios/pll.c).
enum class PllMap : uint8_t { kNone, kNv04, kNv40, kNv50, kG84 };

// Per-generation hooks for the code shared between the Tesla and Fermi drivers.
struct ChipOps {
    const char* name;
    uint32_t bar_flush; // 0x00330c on G80, 0x070000 on G84+ (nv50_bar_flush / g84_bar_flush)
    PllMap pll_map;
    bool rom_disp_check; // PRAMIN VBIOS shadow requires display enabled at 0x022500 (GF100)
    bool i2c_pad;        // shared I2C/AUX pads switched through 0xe500 (g94_i2c: G94+, MCP7x, GF100)
    // Programs a PLL from its VBIOS limits (devinit pll_set); false when unsupported.
    bool (*pll_prog)(Gpu& g, const Bios& b, const PllLimits& l, uint32_t khz);
    // VBIOS script register filter (devinit mmio): returns ~0u to skip an access.
    uint32_t (*init_mmio)(Gpu& g, uint32_t reg);
    bool pre_nv50 = false; // NV30 to NV4x: VGA ports per head (nvkm_rdport), PROM through the PCI mirror, no PRAMIN VBIOS
};

struct Gpu {
    FbDev base{};
    Mmio mmio;
    Pramin pramin;
    const ChipOps* ops = nullptr;
    volatile uint8_t* bar1 = nullptr; // CPU view of BAR1 VA 0 == VRAM 0 (identity)
    uint64_t bar1_size = 0;           // CPU-mapped bytes of BAR1
    uint64_t vram_size = 0;
    uint32_t chipset = 0;
    uint32_t crystal = 0; // kHz
    uint32_t units = 0;   // 0x001540 cached by the init script filter
    VramHeap cpu_heap;    // [bar1_size - kCpuPoolSize, bar1_size)
    VramHeap gpu_heap;    // VRAM beyond BAR1, reached through PRAMIN
    uint64_t scanout_vram = 0;
    Disp* disp = nullptr;
    DispGf119* disp_gf119 = nullptr; // GF119+ EVO display
    const char* status = "probe";
    Sys sys;

    [[nodiscard]] bool cpu_visible(uint64_t vram, uint64_t len = 4) const { return vram + len <= bar1_size; }
    [[nodiscard]] volatile uint32_t* cpu32(uint64_t vram) const {
        return reinterpret_cast<volatile uint32_t*>(bar1 + vram);
    }
    void vwr32(uint64_t vram, uint32_t v) {
        if (cpu_visible(vram)) *cpu32(vram) = abi::cpu_to_le32(v);
        else pramin.wr32(vram, v);
    }
    [[nodiscard]] uint32_t vrd32(uint64_t vram) {
        if (cpu_visible(vram)) return abi::le32_to_cpu(*cpu32(vram));
        return pramin.rd32(vram);
    }
    void vfill(const Mem& m, uint32_t v = 0) {
        for (uint64_t i = 0; i < m.size; i += 4) vwr32(m.vram + i, v);
    }
    [[nodiscard]] Mem alloc(VramHeap& heap, uint64_t size, uint64_t align = 4096) {
        const uint64_t at = heap.alloc(size, align);
        return at ? Mem{at, size} : Mem{};
    }
    // "[<driver>] a<v>b<w>" on the console; ~0ull omits a value.
    void log(const char* a, uint64_t v = ~0ull, const char* b = nullptr, uint64_t w = ~0ull) const {
        char m[192];
        size_t p = 0;
        auto put = [&](const char* t) {
            for (; t && *t && p + 20 < sizeof(m); ++t) m[p++] = *t; // keeps room for one hex value
        };
        auto hex = [&](uint64_t x) {
            if (p + 20 >= sizeof(m)) return;
            put("0x");
            int sh = 60;
            while (sh > 0 && !((x >> sh) & 0xf)) sh -= 4;
            for (; sh >= 0; sh -= 4) m[p++] = "0123456789abcdef"[(x >> sh) & 0xf];
        };
        put("[");
        put(base.name ? base.name : "nv");
        put("] ");
        put(a);
        if (v != ~0ull) hex(v);
        put(b);
        if (w != ~0ull) hex(w);
        m[p++] = '\n';
        sys.log(m, p);
    }
    bool fail(const char* why) {
        status = why;
        base.hw_info = why;
        log(why);
        return false;
    }
    // Makes BAR1/BAR3 CPU writes visible to GPU engines.
    void bar_flush() const {
        mmio.wr(ops->bar_flush, 1);
        (void)mmio.wait_eq(ops->bar_flush, 2, 0);
    }
};

// Declines a pipe operation with the reason gpu-srv reports for its software stand-in (FbDev::pipe_reason)
inline bool no(const Gpu& g, const char* why, uint32_t val = FbDev::kPipeNoReasonVal) {
    return pipe_decline(g.base, why, val);
}
template <typename E> constexpr uint32_t ev(E e) { return pipe_ev(e); }

// Strap crystal frequency in kHz (nvkm_device_ctor).
[[nodiscard]] inline uint32_t crystal_khz(const Mmio& m) {
    switch (m.rd(0x101000) & 0x00400040) {
    case 0x00000040: return 14318;
    case 0x00400000: return 27000;
    case 0x00400040: return 25000;
    default: return 13500;
    }
}

// nouveau nv41_timer_init: PTIMER counts nanoseconds from the strap crystal.
inline void timer_init(const Mmio& m) {
    const uint32_t f = crystal_khz(m);
    uint32_t mul = 1, n = f, den = 1000000 / 32;
    while (n < den * 2) {
        n += n / mul;
        ++mul;
    }
    while (n % 5 == 0 && den % 5 == 0) n /= 5, den /= 5;
    while (n % 2 == 0 && den % 2 == 0) n /= 2, den /= 2;
    while (n > 0xffff || den > 0xffff) n >>= 1, den >>= 1;
    m.wr(0x009220, mul - 1);
    m.wr(0x009200, n);
    m.wr(0x009210, den);
}

inline void delay_us(const Mmio& m, uint32_t us) {
    const uint64_t end = m.ns() + uint64_t{us} * 1000u;
    while (m.ns() < end) {
    }
}

} // namespace fb::nv
