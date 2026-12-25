// StarFive JH7110 SPI0 (PL022) driver for the VisionFive 2 40-pin header
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Header pins: 19 MOSI (GPIO52), 21 MISO (GPIO53), 23 SCLK (GPIO48),
// 24 CS0 (GPIO49). CS is toggled as a GPIO so it stays low for the whole
// full-duplex frame expected by the riocore FPGA gateware.
//
// The header is SPI0 at 0x10060000 (arm,pl022 / PrimeCell SSP). Its APB
// clock gate is SYSCRG clock id 131 and its reset is SYSCRG reset id 69.
// The 40-pin header uses sys_iomux pins 48, 49, 52 and 53:
//   GPOUT_SYS_SPI0_CLK=30  GPOUT_SYS_SPI0_FSS=31  GPOUT_SYS_SPI0_TXD=32
//   GPI_SYS_SPI0_CLK=26    GPI_SYS_SPI0_RXD=28

#include "internal.h"
#include "jh7110_spi.h"

namespace {

constexpr uintptr_t kSysCrg    = 0x13020000ULL;
constexpr uintptr_t kSysSyscon = 0x13030000ULL;
constexpr uintptr_t kSysIomux  = 0x13040000ULL;
constexpr uintptr_t kSpi0      = 0x10060000ULL;

// sys_iomux registers
constexpr uintptr_t kDoen   = 0x000;
constexpr uintptr_t kDout   = 0x040;
constexpr uintptr_t kGpi    = 0x080;
constexpr uintptr_t kPadCfg = 0x120;

// PL022
constexpr uintptr_t kCr0   = 0x000;
constexpr uintptr_t kCr1   = 0x004;
constexpr uintptr_t kDr    = 0x008;
constexpr uintptr_t kSr    = 0x00c;
constexpr uintptr_t kCpsr  = 0x010;
constexpr uintptr_t kImsc  = 0x014;
constexpr uintptr_t kIcr   = 0x020;
constexpr uintptr_t kDmacr = 0x024;

constexpr uint16_t kSrTnf = 1u << 1;
constexpr uint16_t kSrRne = 1u << 2;
constexpr uint16_t kSrBsy = 1u << 4;
constexpr uint16_t kCr1Lbm = 1u << 0;
constexpr uint16_t kCr1Sse = 1u << 1;
// CR1.MS is 0 for master, 1 for slave. SOD (bit 3) matches Linux's
// default PL022 setup (it only gates TXD in slave mode).
constexpr uint16_t kCr1Sod = 1u << 3;

constexpr uint32_t kPadIe  = 1u << 0;
constexpr uint32_t kPadPu  = 1u << 3;
constexpr uint32_t kPadPd  = 1u << 4;
constexpr uint32_t kPadSmt = 1u << 6;

constexpr uint32_t kGateEnable = 1u << 31;
// syscrg clock ids
constexpr uint32_t kClkApb0 = 12;
constexpr uint32_t kClkIomuxApb = 112;
constexpr uint32_t kClkSpi0Apb = 131;
// syscrg reset group 2 (ids 64..95); SPI0_APB is id 69
constexpr uintptr_t kResetAssert2 = 0x300;
constexpr uintptr_t kResetStatus2 = 0x310;
constexpr uint32_t kRstSpi0Bit = 1u << 5;

inline uintptr_t mmio(uintptr_t pa) {
    return (kern_int::g_boot ? kern_int::g_boot->phys_map_base : 0) + pa;
}
inline uint32_t r32(uintptr_t a) {
    return *reinterpret_cast<volatile uint32_t*>(mmio(a));
}
inline void w32(uintptr_t a, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(mmio(a)) = v;
}
inline uint16_t r16(uintptr_t a) {
    return *reinterpret_cast<volatile uint16_t*>(mmio(a));
}
inline void w16(uintptr_t a, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(mmio(a)) = v;
}
inline void rmw32(uintptr_t a, uint32_t mask, uint32_t value) {
    w32(a, (r32(a) & ~mask) | (value & mask));
}

bool g_ready = false;

bool wait_sr(uint16_t mask, bool set, uint32_t limit = 2000000u) {
    for (uint32_t i = 0; i < limit; ++i) {
        const bool now = (r16(kSpi0 + kSr) & mask) != 0;
        if (now == set) return true;
    }
    return false;
}

void gpiomux(uint32_t pin, uint32_t din, uint32_t dout, uint32_t doen) {
    const uintptr_t off = 4u * (pin / 4u);
    const uint32_t shift = 8u * (pin % 4u);
    rmw32(kSysIomux + kDout + off, 0x7fu << shift, dout << shift);
    rmw32(kSysIomux + kDoen + off, 0x3fu << shift, doen << shift);
    if (din != 0xffu) {
        const uintptr_t ioff = 4u * (din / 4u);
        const uint32_t ishift = 8u * (din % 4u);
        rmw32(kSysIomux + kGpi + ioff, 0x7fu << ishift, (pin + 2u) << ishift);
    }
}

void pin_function0(uint32_t pin, uint32_t offset) {
    // sys_iomux function select: 0 selects the sys_iomux GPIO/peripheral
    // routing (bits are from the mainline JH7110 sys pinctrl table).
    uint32_t shift = 0;
    if (pin == 48) shift = 21;
    else if (pin == 49) shift = 24;
    else if (pin == 52) shift = 0;
    else if (pin == 53) shift = 2;
    rmw32(kSysSyscon + offset, 0x3u << shift, 0u);
}

void pad_config(uint32_t pin, uint32_t clear_mask, uint32_t set_mask) {
    const uintptr_t a = kSysIomux + kPadCfg + 4u * pin;
    w32(a, (r32(a) & ~clear_mask) | set_mask);
}

void cs_set(bool high) {
    const uintptr_t off = 4u * (49u / 4u);
    const uint32_t shift = 8u * (49u % 4u);
    rmw32(kSysIomux + kDout + off, 0x7fu << shift, (high ? 1u : 0u) << shift);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

bool spi_byte(uint8_t tx, uint8_t* rx) {
    if (!wait_sr(kSrTnf, true)) return false;
    w16(kSpi0 + kDr, tx);
    if (!wait_sr(kSrRne, true)) return false;
    const uint16_t v = r16(kSpi0 + kDr);
    if (rx) *rx = static_cast<uint8_t>(v & 0xffu);
    return true;
}

void spi_mode(uint16_t extra, bool enable) {
    w16(kSpi0 + kCr1, 0u);
    w16(kSpi0 + kCr1, static_cast<uint16_t>(kCr1Sod | extra));
    if (enable)
        w16(kSpi0 + kCr1, static_cast<uint16_t>(kCr1Sod | extra | kCr1Sse));
}

void spi_drain() {
    for (uint32_t i = 0; i < 16u && (r16(kSpi0 + kSr) & kSrRne) != 0; ++i) {
        (void)r16(kSpi0 + kDr);
    }
}

} // namespace

int32_t jh7110_spi0_init() {
    if (g_ready) return 0;

    // Enable APB0, the sys_iomux clock and the SPI0 APB clock.
    w32(kSysCrg + 4u * kClkApb0, r32(kSysCrg + 4u * kClkApb0) | kGateEnable);
    w32(kSysCrg + 4u * kClkIomuxApb, r32(kSysCrg + 4u * kClkIomuxApb) | kGateEnable);
    w32(kSysCrg + 4u * kClkSpi0Apb, r32(kSysCrg + 4u * kClkSpi0Apb) | kGateEnable);

    // Pulse only the SPI0 reset (id 69) so the controller starts clean.
    // Do not reset the whole IOMUX block: U-Boot configured other pins
    // (SDIO1, GMAC0, ...) there.
    w32(kSysCrg + kResetAssert2, r32(kSysCrg + kResetAssert2) | kRstSpi0Bit);
    for (uint32_t i = 0; i < 100000u && (r32(kSysCrg + kResetStatus2) & kRstSpi0Bit) != 0; ++i) {}
    w32(kSysCrg + kResetAssert2, r32(kSysCrg + kResetAssert2) & ~kRstSpi0Bit);
    for (uint32_t i = 0; i < 100000u && (r32(kSysCrg + kResetStatus2) & kRstSpi0Bit) == 0; ++i) {}

    // Configure PL022: Motorola SPI mode 0, 8-bit, ~1 MHz from the
    // ~51.2 MHz APB0 clock (CPSDVSR = 2, SCR = 24).
    w16(kSpi0 + kCr1, 0u);
    w16(kSpi0 + kDmacr, 0u);
    w16(kSpi0 + kImsc, 0u);
    w16(kSpi0 + kIcr, 0x3u);
    w16(kSpi0 + kCpsr, 2u);
    w16(kSpi0 + kCr0, (24u << 8) | 0x7u);
    spi_drain();

    // Internal loopback self-test, before touching the pins: catches
    // clock/reset/controller configuration mistakes even without an FPGA.
    spi_mode(kCr1Lbm, true);
    uint8_t lb = 0;
    const bool lb_ok = spi_byte(0x5a, &lb) && lb == 0x5a;
    if (!lb_ok) {
        spi_mode(0, false);
        return -3;
    }
    if (!wait_sr(kSrBsy, false)) {
        spi_mode(0, false);
        return -4;
    }

    // Pinmux from the VF2 DTS spi0_pins group.
    pin_function0(48, 0x2a8);
    pin_function0(49, 0x2a8);
    pin_function0(52, 0x2ac);
    pin_function0(53, 0x2ac);

    // MOSI (52, output), SCK (48, output), CS (49, GPIO output high),
    // MISO (53, input).
    gpiomux(52, 0xffu, 32u, 0u); // GPOUT_SYS_SPI0_TXD, GPOEN_ENABLE
    gpiomux(48, 26u, 30u, 0u);   // GPOUT_SYS_SPI0_CLK, GPI_SYS_SPI0_CLK
    gpiomux(49, 0xffu, 1u, 0u);  // GPOUT_HIGH, GPOEN_ENABLE, manual CS
    gpiomux(53, 28u, 0u, 1u);    // GPI_SYS_SPI0_RXD, GPOEN_DISABLE (input)

    const uint32_t io = kPadPu | kPadPd | kPadIe | kPadSmt;
    pad_config(48, io, 0u);
    pad_config(49, io, 0u);
    pad_config(52, io, 0u);
    pad_config(53, io, kPadPu | kPadIe | kPadSmt);

    // Leave the controller enabled in normal master mode.
    spi_mode(0, true);
    g_ready = true;
    return 0;
}

int32_t jh7110_spi0_transfer(const uint8_t* tx, uint8_t* rx, size_t len) {
    if (!g_ready || len == 0 || len > 512u) return -1;
    cs_set(false);
    for (size_t i = 0; i < len; ++i) {
        const uint8_t out = tx ? tx[i] : 0u;
        uint8_t in = 0;
        if (!spi_byte(out, &in)) {
            cs_set(true);
            return -3;
        }
        if (rx) rx[i] = in;
    }
    if (!wait_sr(kSrBsy, false)) {
        cs_set(true);
        return -4;
    }
    cs_set(true);
    return static_cast<int32_t>(len);
}
