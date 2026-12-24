// krnl HAL for the MIPS Creator CI20 (Ingenic JZ4780, XBurst)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "../common/mips_hal.h"
#include "abi/endian.h"
#include "abi/platform.h"
#include "hal/fdt.h"
#include "hw/uart16550.h"
#include "../../common/report.h"

namespace {

using namespace mips_hal;

// Addresses and interrupt numbers: Linux arch/mips/boot/dts/ingenic/jz4780.dtsi and ci20.dts
constexpr uint32_t kCguBase  = 0x10000000u;
constexpr uint32_t kIntcBase = 0x10001000u;
constexpr uint32_t kTcuBase  = 0x10002000u;
constexpr uint32_t kRtcBase  = 0x10003000u;
constexpr uint32_t kGpioBase = 0x10010000u;
constexpr uint32_t kUart4Base = 0x10034000u; // stdout-path of ci20.dts
constexpr uint32_t kUart4Irq = 34u;
constexpr uint32_t kExtHz    = 48'000'000u;  // EXCLK, ci20.dts:160
constexpr uint32_t kRamLow   = 0x10000000u;  // ci20.dts:27; the second range at 0x30000000 is beyond KSEG0
constexpr uint32_t kCauseIp2 = 1u << 10;     // INTC, jz4780.dtsi:49

// CGU, drivers/clk/ingenic/jz4780-cgu.c:30,754
constexpr uint32_t kCguClkgr1 = 0x28u, kClkgr1Uart4 = 1u << 10;

// INTC: two banks of 32 sources, drivers/irqchip/irq-ingenic.c:27-32
constexpr uint32_t kIntcBanks = 2u, kIntcBankSize = 0x20u, kIrqCount = kIntcBanks * 32u;
constexpr uint32_t kIntcSetMask = 0x08u, kIntcClearMask = 0x0Cu, kIntcPending = 0x10u;
constexpr uint32_t kTcuIrqs = (1u << 27) | (1u << 26) | (1u << 25); // jz4780.dtsi:114, all in bank 0

// TCU, include/linux/mfd/ingenic-tcu.h:10-54
constexpr uint32_t kWdtTdr = 0x00u, kWdtTcer = 0x04u, kWdtTcnt = 0x08u, kWdtTcsr = 0x0Cu;
constexpr uint32_t kTcuTesr = 0x14u, kTcuTecr = 0x18u, kTcuTfr = 0x20u, kTcuTfcr = 0x28u;
constexpr uint32_t kTcuTmr = 0x30u, kTcuTmsr = 0x34u, kTcuTmcr = 0x38u, kTcuTscr = 0x3Cu;
constexpr uint32_t kTcuTdfr0 = 0x40u, kTcuTdhr0 = 0x44u, kTcuTcnt0 = 0x48u, kTcuTcsr0 = 0x4Cu;
constexpr uint32_t kOstDr = 0xE0u, kOstCntl = 0xE4u, kOstCnth = 0xE8u, kOstTcsr = 0xECu;
constexpr uint32_t kTcsrExt = 1u << 2, kTcsrPrescaleLsb = 3u, kTcsrPrescaleMax = 5u; // EXCLK / 4^n
constexpr uint32_t kOstCntMd = 1u << 15;    // the counter goes on past the compare value
constexpr uint32_t kChanTick = 1u << 0, kChanOst = 1u << 15, kChanWdt = 1u << 16;
constexpr uint32_t kOstPrescale = 2u;       // 3 MHz as in ci20.dts:190
constexpr uint32_t kTimerHz = kExtHz >> (kOstPrescale * 2u);
constexpr uint32_t kTickMax = 0xFFFFu;      // TDFR has 16 bits

// RTC, drivers/rtc/rtc-jz4740.c:24,30,148
constexpr uint32_t kRtcSec = 0x04u, kRtcScratchpad = 0x34u, kRtcValid = 0x12345678u;

// GPIO port C pins 10 and 20 in function 2 carry UART4, drivers/pinctrl/pinctrl-ingenic.c:1772,1830,3982
constexpr uint32_t kGpioPortC = 2u * 0x100u, kUart4Pins = (1u << 10) | (1u << 20);
constexpr uint32_t kGpioInt = 0x10u, kGpioMsk = 0x20u, kGpioPat1 = 0x30u, kGpioPat0 = 0x40u;
constexpr uint32_t kGpioSet = 0x4u, kGpioClear = 0x8u;
constexpr uint32_t kGpioPin = 0x00u, kGpioFlag = 0x50u, kGpioPen = 0x70u; // pinctrl-ingenic.c:32,57,58
constexpr uint32_t kPortA = 0u, kPortB = 1u, kPortE = 4u, kPortF = 5u, kGpioPorts = 6u;
constexpr uint32_t kGpioIntcTop = 17u;                 // INTC source of port n is 17 - n, jz4780.dtsi:181-256
constexpr uint32_t kGpioIntcIrqs = 0x3Fu << (kGpioIntcTop + 1u - kGpioPorts);
constexpr uint32_t kGpioIrqBase = kIrqCount;           // pin interrupts follow the INTC sources: base + port * 32 + pin

// Clock tree, drivers/clk/ingenic/jz4780-cgu.c:22-40,270-289,328-333,372-383,441-452,553-557
constexpr uint32_t kCguClockControl = 0x00u, kCguApll = 0x10u, kCguMpll = 0x14u, kCguClkgr0 = 0x20u, kCguMsc0Cdr = 0x68u;
constexpr uint32_t kClkgr0Nemc = 1u << 0, kClkgr0Msc0 = 1u << 3;
constexpr uint32_t kPllEnable = 1u << 0, kPllBypass = 1u << 1;
constexpr uint32_t kMuxSclkA = 1u, kMuxMpll = 2u, kSclkAApll = 1u, kSclkAExt = 2u;
constexpr uint32_t kMscCdrCe = 1u << 29, kMscCdrBusy = 1u << 28, kMscCdrStop = 1u << 27, kMscCdrDivMask = 0xFFu;
constexpr uint32_t kMscMaxHz = 50'000'000u;            // ci20.dts:198

// SD card slot, ci20.dts:193-205,603-607 and pinctrl-ingenic.c:1207,1208
constexpr uint32_t kMsc0Base = 0x13450000u, kMsc0Size = 0x1000u, kMsc0Irq = 37u; // jz4780.dtsi mmc0
constexpr uint32_t kMsc0Pins = (1u << 28) | (1u << 29) | (0xFu << 20);         // port E, function 0
constexpr uint32_t kCardDetectPin = 20u;                                        // port F, low with a card

// DM9000 on chip select 6 of the NEMC, ci20.dts:70-79,477-501 and jz4780.dtsi:489-500
constexpr uint32_t kNemcBase = 0x13410000u, kNemcCs6 = 0x16000000u, kNemcSmcr6 = 0x14u + 5u * 4u;
constexpr uint32_t kDm9000Size = 4u;                   // index port at 0, data port at 2
constexpr uint32_t kNemcPinsA = 0xFFu | (3u << 16) | (1u << 26), kNemcPinsB = 3u; // data, RD and WE, CS6; address 0 and 1
constexpr uint32_t kEthPowerPin = 25u, kEthResetPin = 12u, kEthIrqPin = 19u;      // ports B, F (active low), E
constexpr uint32_t kSmcrSmt = 1u << 0, kSmcrBwMask = 3u << 6;                    // drivers/memory/jz4780-nemc.c:27-40
constexpr uint32_t kNemcTasNs = 15u, kNemcTahNs = 10u, kNemcTbpNs = 20u, kNemcTawNs = 50u, kNemcStrvNs = 100u;

// EFUSE inside the NEMC range holds the MAC address, drivers/nvmem/jz4780-efuse.c:39-60 and jz4780.dtsi:506-517
constexpr uint32_t kEfuseBase = kNemcBase + 0xD0u, kEfuCtrl = 0x0u, kEfuCfg = 0x4u, kEfuState = 0x8u, kEfuData = 0xCu;
constexpr uint32_t kEfuMacChunk = 0x20u, kEfuMacOffset = 2u, kEfuReadLen = 31u, kEfuRdEn = 1u << 0, kEfuRdDone = 1u << 0;

// The UART runs only with this bit of the FIFO control register, drivers/tty/serial/8250/8250_ingenic.c:37
constexpr uint32_t kUartFcrUme = 1u << 4;
constexpr uint32_t kBaud = 115200u;

hal::MemMap g_mem{kRamLow, kKseg0Base};
hal::BootModule g_boot_modules[hal::kMaxBootModules];
hal::PlatformDevice g_platform_devs[2];
uint32_t g_platform_dev_count = 0;
char g_cmdline[1024];

// The SoC is little endian; its registers are 32 bits wide.
inline uint32_t reg_r(uint32_t addr) { return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(device_ptr(addr))); }
inline void reg_w(uint32_t addr, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(device_ptr(addr)) = abi::cpu_to_le32(v); }
inline uint32_t tcu_r(uint32_t reg) { return reg_r(kTcuBase + reg); }
inline void tcu_w(uint32_t reg, uint32_t v) { reg_w(kTcuBase + reg, v); }
inline uint32_t uart_r(uint32_t reg) { return reg_r(kUart4Base + (reg << 2)); }
inline void uart_w(uint32_t reg, uint32_t v) { reg_w(kUart4Base + (reg << 2), v); }

// =========================================================================
// Console: UART4, a 16550 with registers four bytes apart
// =========================================================================
void console_init() {
    reg_w(kCguBase + kCguClkgr1, reg_r(kCguBase + kCguClkgr1) & ~kClkgr1Uart4);
    const uint32_t port = kGpioBase + kGpioPortC;
    reg_w(port + kGpioInt + kGpioClear, kUart4Pins);
    reg_w(port + kGpioMsk + kGpioClear, kUart4Pins);
    reg_w(port + kGpioPat1 + kGpioSet, kUart4Pins);
    reg_w(port + kGpioPat0 + kGpioClear, kUart4Pins);

    const uint32_t divisor = (kExtHz + 8u * kBaud) / (16u * kBaud);
    uart_w(hw::kUartIer, 0);
    uart_w(hw::kUartLcr, hw::kUartLcrDlab);
    uart_w(hw::kUartDll, divisor & 0xFFu);
    uart_w(hw::kUartDlm, divisor >> 8);
    uart_w(hw::kUartLcr, hw::kUartLcr8);
    uart_w(hw::kUartFcr, kUartFcrUme | hw::kUartFcrEnable | hw::kUartFcrClearRx | hw::kUartFcrClearTx);
    uart_w(hw::kUartMcr, hw::kUartMcrDtr | hw::kUartMcrRts);
}

void console_putc(char c) {
    for (uint32_t spin = 0; spin < 1'000'000u && !(uart_r(hw::kUartLsr) & hw::kUartLsrThre); ++spin) {}
    uart_w(hw::kUartThr, static_cast<uint8_t>(c));
}

void console_write(const char* s, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (s[i] == '\n') console_putc('\r');
        console_putc(s[i]);
    }
}

// =========================================================================
// Timers: the XBurst has no CP0 Count. The 64-bit OST gives the time, TCU channel 0 the next tick.
// =========================================================================
void timer_init() {
    tcu_w(kTcuTmsr, ~0u);
    tcu_w(kTcuTscr, kChanTick | kChanOst);
    tcu_w(kTcuTecr, kChanTick | kChanOst);
    tcu_w(kOstTcsr, kTcsrExt | kOstPrescale << kTcsrPrescaleLsb | kOstCntMd);
    tcu_w(kOstDr, ~0u);
    tcu_w(kOstCntl, 0);
    tcu_w(kOstCnth, 0);
    tcu_w(kTcuTesr, kChanOst);
    tcu_w(kTcuTcsr0, kTcsrExt | kOstPrescale << kTcsrPrescaleLsb);
    tcu_w(kTcuTdhr0, kTickMax);
    tcu_w(kTcuTfcr, ~0u);
    tcu_w(kTcuTmcr, kChanTick); // only the full match of channel 0 interrupts
}

uint64_t ost_now() {
    for (;;) {
        const uint32_t hi = tcu_r(kOstCnth), lo = tcu_r(kOstCntl);
        if (tcu_r(kOstCnth) == hi) return uint64_t{hi} << 32 | lo;
    }
}

// Channel 0 counts EXCLK / 4^n up to 16 bits: the smallest divider that holds the delay, a longer one ends early.
void tick_set_next(uint64_t deadline_ticks) {
    const uint64_t now = ost_now();
    uint64_t count = deadline_ticks > now ? deadline_ticks - now : 0;
    uint32_t prescale = kOstPrescale;
    for (; prescale < kTcsrPrescaleMax && count > kTickMax; ++prescale) count >>= 2;
    if (count > kTickMax) count = kTickMax;
    if (count < 2u) count = 2u;
    tcu_w(kTcuTecr, kChanTick);
    tcu_w(kTcuTcsr0, kTcsrExt | prescale << kTcsrPrescaleLsb);
    tcu_w(kTcuTdfr0, static_cast<uint32_t>(count));
    tcu_w(kTcuTcnt0, 0);
    tcu_w(kTcuTfcr, kChanTick);
    tcu_w(kTcuTesr, kChanTick);
}

// =========================================================================
// Interrupts: INTC behind IP2, level triggered
// =========================================================================
inline uint32_t intc_reg(uint32_t bank, uint32_t reg) { return kIntcBase + bank * kIntcBankSize + reg; }

void intc_init() {
    for (uint32_t bank = 0; bank < kIntcBanks; ++bank) reg_w(intc_reg(bank, kIntcSetMask), ~0u);
    reg_w(intc_reg(0, kIntcClearMask), kTcuIrqs);
}

inline uint32_t gpio_reg(uint32_t port, uint32_t reg) { return kGpioBase + port * 0x100u + reg; }

bool irq_enable(hal::IrqId irq) {
    if (irq >= kGpioIrqBase) {
        const uint32_t port = (irq - kGpioIrqBase) >> 5, bit = 1u << (irq & 31u);
        if (port >= kGpioPorts || !(reg_r(gpio_reg(port, kGpioInt)) & bit)) return false;
        reg_w(gpio_reg(port, kGpioFlag) + kGpioClear, bit);
        reg_w(gpio_reg(port, kGpioMsk) + kGpioClear, bit);
        reg_w(intc_reg(0, kIntcClearMask), 1u << (kGpioIntcTop - port));
        return true;
    }
    if (irq < 32u && ((kTcuIrqs | kGpioIntcIrqs) >> irq & 1u)) return false;
    reg_w(intc_reg(irq >> 5, kIntcClearMask), 1u << (irq & 31u));
    return true;
}

// A pin stays masked from its interrupt until the kernel enables it again.
void gpio_irq(uint32_t ports) {
    for (uint32_t port = 0; port < kGpioPorts; ++port) {
        if (!(ports >> (kGpioIntcTop - port) & 1u)) continue;
        uint32_t req = reg_r(gpio_reg(port, kGpioFlag)) & reg_r(gpio_reg(port, kGpioInt)) & ~reg_r(gpio_reg(port, kGpioMsk));
        if (req) reg_w(gpio_reg(port, kGpioMsk) + kGpioSet, req);
        for (; req; req &= req - 1u) {
            const uint32_t irq = kGpioIrqBase + port * 32u + static_cast<uint32_t>(__builtin_ctz(req));
            if (g_state.callbacks && g_state.callbacks->on_irq) g_state.callbacks->on_irq(irq);
        }
    }
}

void on_irq(uint32_t pending) {
    if (!(pending & kCauseIp2)) return;
    for (uint32_t bank = 0; bank < kIntcBanks; ++bank) {
        uint32_t req = reg_r(intc_reg(bank, kIntcPending));
        if (bank == 0 && (req & kTcuIrqs)) {
            req &= ~kTcuIrqs;
            if (tcu_r(kTcuTfr) & ~tcu_r(kTcuTmr) & kChanTick) {
                tcu_w(kTcuTecr, kChanTick); // one shot
                tcu_w(kTcuTfcr, kChanTick);
                timer_tick();
            }
        }
        if (bank == 0 && (req & kGpioIntcIrqs)) {
            gpio_irq(req & kGpioIntcIrqs);
            req &= ~kGpioIntcIrqs;
        }
        // masked until the kernel enables it again, after its owner serviced the device
        if (req) reg_w(intc_reg(bank, kIntcSetMask), req);
        for (; req; req &= req - 1u) {
            const uint32_t irq = bank * 32u + static_cast<uint32_t>(__builtin_ctz(req));
            if (g_state.callbacks && g_state.callbacks->on_irq) g_state.callbacks->on_irq(irq);
        }
    }
}

// =========================================================================
// Clock, reset
// =========================================================================
// The seconds are valid once somebody set them; two equal reads rule out one during the update.
uint64_t rtc_read_epoch() {
    if (reg_r(kRtcBase + kRtcScratchpad) != kRtcValid) return 0;
    uint32_t secs = reg_r(kRtcBase + kRtcSec);
    for (uint32_t tries = 0; tries < 5u; ++tries) {
        const uint32_t again = reg_r(kRtcBase + kRtcSec);
        if (again == secs) return secs;
        secs = again;
    }
    return 0;
}

// The watchdog with a period of zero, as drivers/watchdog/jz4740_wdt.c:106 restarts
[[noreturn]] void reboot() {
    tcu_w(kTcuTscr, kChanWdt);
    tcu_w(kWdtTcer, 0);
    tcu_w(kWdtTcsr, kTcsrExt | kTcsrPrescaleMax << kTcsrPrescaleLsb);
    tcu_w(kWdtTdr, 0);
    tcu_w(kWdtTcnt, 0);
    tcu_w(kWdtTcer, 1);
    halt();
}

[[noreturn]] void shutdown() {
    static constexpr char kMsg[] = "[hal] ci20: no power off, halted\n";
    console_write(kMsg, sizeof(kMsg) - 1);
    halt();
}

void boot_report(void (*put)(const char* s, size_t len)) {
    hal::Report r{put};
    r.s("[hal] cpu prid=").x(MIPS_MFC0(15, 0)).s(" tlb=").u(g_state.tlb_entries).s(g_state.fpu ? " fpu" : " no fpu");
    r.s(g_state.user_local ? " userlocal" : "").s(" icache line=").u(g_state.cache.iline).s(" size=").u(g_state.cache.isize);
    r.s(" dcache line=").u(g_state.cache.dline).s(" way=").u(g_state.cache.dway).s("\n");
    if (g_state.cache.dway > kPageSize) r.s("[hal] data cache ways are larger than a page: aliases are not handled\n");
    r.s("[hal] ost ").u(kTimerHz).s(" Hz, one of two cores, ").u(kRamLow >> 20).s(" MiB below the devices in use\n");
}

// A pointer from the boot loader is usable if it points into KSEG0 or KSEG1.
bool boot_ptr(uint32_t p) { return p >= kKseg0Base && p < kKseg1Base + kKsegSize; }

// U-Boot passes a device tree (a0 = -2, a1 = its address) or argc and argv; argv[0] is not an argument.
void boot_args(uint32_t a0, uint32_t a1) {
    size_t n = 0;
    if (a0 == static_cast<uint32_t>(-2) && boot_ptr(a1)) {
        if (const char* s = hal::fdt::bootargs(a1))
            for (; *s && n + 1u < sizeof(g_cmdline); ++s) g_cmdline[n++] = *s;
    } else if (boot_ptr(a1) && a0 < 64u) {
        const auto* args = reinterpret_cast<const uint32_t*>(a1);
        for (uint32_t i = 1; i < a0 && boot_ptr(args[i]); ++i) {
            const char* s = reinterpret_cast<const char*>(args[i]);
            if (n && n + 1u < sizeof(g_cmdline)) g_cmdline[n++] = ' ';
            for (; *s && n + 1u < sizeof(g_cmdline); ++s) g_cmdline[n++] = *s;
        }
    }
    g_cmdline[n] = 0;
    // the vectors and the kernel stay out
    const uint32_t first = (virt_to_phys(reinterpret_cast<uintptr_t>(_kernel_end)) + kPageSize - 1u) & ~(kPageSize - 1u);
    g_mem.add(first, kRamLow - first);
}

// =========================================================================
// Pins and clocks of the on-board devices
// =========================================================================
void gpio_function(uint32_t port, uint32_t pins, uint32_t fn) {
    reg_w(gpio_reg(port, kGpioInt) + kGpioClear, pins);
    reg_w(gpio_reg(port, kGpioMsk) + kGpioClear, pins);
    reg_w(gpio_reg(port, kGpioPat1) + (fn & 2u ? kGpioSet : kGpioClear), pins);
    reg_w(gpio_reg(port, kGpioPat0) + (fn & 1u ? kGpioSet : kGpioClear), pins);
    reg_w(gpio_reg(port, kGpioPen) + kGpioSet, pins); // no pull
}

void gpio_output(uint32_t port, uint32_t pin, bool high) {
    reg_w(gpio_reg(port, kGpioInt) + kGpioClear, 1u << pin);
    reg_w(gpio_reg(port, kGpioMsk) + kGpioSet, 1u << pin);
    reg_w(gpio_reg(port, kGpioPat1) + kGpioClear, 1u << pin);
    reg_w(gpio_reg(port, kGpioPat0) + (high ? kGpioSet : kGpioClear), 1u << pin);
}

void gpio_input(uint32_t port, uint32_t pin) {
    reg_w(gpio_reg(port, kGpioInt) + kGpioClear, 1u << pin);
    reg_w(gpio_reg(port, kGpioMsk) + kGpioSet, 1u << pin);
    reg_w(gpio_reg(port, kGpioPat1) + kGpioSet, 1u << pin);
}

// Interrupt while the pin is high, masked until irq_enable.
void gpio_irq_high(uint32_t port, uint32_t pin) {
    reg_w(gpio_reg(port, kGpioMsk) + kGpioSet, 1u << pin);
    reg_w(gpio_reg(port, kGpioPat1) + kGpioClear, 1u << pin);
    reg_w(gpio_reg(port, kGpioPat0) + kGpioSet, 1u << pin);
    reg_w(gpio_reg(port, kGpioInt) + kGpioSet, 1u << pin);
}

void delay_us(uint32_t us) {
    const uint64_t end = ost_now() + uint64_t{us} * (kTimerHz / 1000u) / 1000u + 1u;
    while (ost_now() < end) {}
}

// EXCLK * (m + 1) / ((n + 1) * (od + 1)), drivers/clk/ingenic/cgu.c:80-127
uint32_t pll_hz(uint32_t reg) {
    const uint32_t ctl = reg_r(kCguBase + reg);
    if (ctl & kPllBypass) return kExtHz;
    if (!(ctl & kPllEnable)) return 0;
    const uint32_t m = (ctl >> 19 & 0x1FFFu) + 1u, n = (ctl >> 13 & 0x3Fu) + 1u, od = (ctl >> 9 & 0xFu) + 1u;
    return static_cast<uint32_t>(uint64_t{kExtHz} * m / (n * od));
}

uint32_t sclk_a_hz() {
    const uint32_t sel = reg_r(kCguBase + kCguClockControl) >> 30;
    return sel == kSclkAApll ? pll_hz(kCguApll) : sel == kSclkAExt ? kExtHz : 0;
}

uint32_t mux_hz(uint32_t sel) { return sel == kMuxSclkA ? sclk_a_hz() : sel == kMuxMpll ? pll_hz(kCguMpll) : 0; }

uint32_t ahb2_hz() {
    const uint32_t cc = reg_r(kCguBase + kCguClockControl);
    return mux_hz(cc >> 24 & 3u) / ((cc >> 12 & 0xFu) + 1u);
}

// Gives MSC0 the fastest clock up to kMscMaxHz from the source the boot loader chose, or the MPLL without one.
uint32_t msc0_clock() {
    uint32_t cdr = reg_r(kCguBase + kCguMsc0Cdr);
    if (!mux_hz(cdr >> 30)) cdr = (cdr & 0x3FFFFFFFu) | (pll_hz(kCguMpll) ? kMuxMpll : kMuxSclkA) << 30;
    const uint32_t parent = mux_hz(cdr >> 30);
    if (!parent) return 0;
    uint32_t div = (parent + 2u * kMscMaxHz - 1u) / (2u * kMscMaxHz); // the field counts steps of two
    if (div > kMscCdrDivMask + 1u) div = kMscCdrDivMask + 1u;
    reg_w(kCguBase + kCguClkgr0, reg_r(kCguBase + kCguClkgr0) & ~kClkgr0Msc0);
    reg_w(kCguBase + kCguMsc0Cdr, (cdr & ~(kMscCdrDivMask | kMscCdrStop)) | kMscCdrCe | (div - 1u));
    for (uint32_t spin = 0; spin < 1'000'000u && (reg_r(kCguBase + kCguMsc0Cdr) & kMscCdrBusy); ++spin) {}
    return parent / (2u * div);
}

bool card_present() { return !(reg_r(gpio_reg(kPortF, kGpioPin)) >> kCardDetectPin & 1u); }

void add_sd_slot() {
    const uint32_t hz = msc0_clock();
    if (!hz) return;
    gpio_function(kPortE, kMsc0Pins, 0);
    gpio_input(kPortF, kCardDetectPin);
    hal::PlatformDevice& dev = g_platform_devs[g_platform_dev_count++];
    dev.phys = kMsc0Base;
    dev.size = kMsc0Size;
    dev.irq = kMsc0Irq;
    dev.kind = abi::kPlatformIngenicMmc;
    dev.clock_khz = static_cast<uint16_t>(hz / 1000u);
    dev.media_present = card_present;
}

// Bus cycles of a time; tBP and tAW take the steps of drivers/memory/jz4780-nemc.c:168-185.
uint32_t nemc_cycles(uint32_t ns, uint32_t period_ps, uint32_t max, bool stepped) {
    uint32_t c = (ns * 1000u + period_ps - 1u) / period_ps;
    if (stepped) c = c <= 10u ? c : c <= 12u ? 11u : c <= 15u ? 12u : c <= 20u ? 13u : c <= 25u ? 14u : 15u;
    return c < max ? c : max;
}

// The address is programmed at the factory; the read strobe timing follows jz4780-efuse.c:171-186.
void efuse_mac(uint32_t bus_hz, uint8_t mac[6]) {
    const uint32_t adj = bus_hz / 153846154u, strobe_end = bus_hz / 28571429u + 1u;
    const uint32_t strobe = strobe_end > 5u + adj ? strobe_end - 5u - adj : 0u;
    if (adj > 15u || strobe > 15u) return;
    reg_w(kEfuseBase + kEfuCfg, (reg_r(kEfuseBase + kEfuCfg) & ~(0xFFu << 16)) | adj << 20 | strobe << 16);
    reg_w(kEfuseBase + kEfuCtrl, kEfuMacChunk << 21 | kEfuReadLen << 16 | kEfuRdEn);
    for (uint32_t waited = 0; !(reg_r(kEfuseBase + kEfuState) & kEfuRdDone); waited += 100u) {
        if (waited >= 50000u) return;
        delay_us(100);
    }
    for (uint32_t i = 0; i < 6u; ++i) {
        const uint32_t at = kEfuMacOffset + i;
        mac[i] = static_cast<uint8_t>(reg_r(kEfuseBase + kEfuData + (at & ~3u)) >> ((at & 3u) * 8u));
    }
}

void add_ethernet() {
    const uint32_t bus_hz = ahb2_hz();
    if (!bus_hz) return;
    reg_w(kCguBase + kCguClkgr0, reg_r(kCguBase + kCguClkgr0) & ~kClkgr0Nemc);
    gpio_function(kPortA, kNemcPinsA, 0);
    gpio_function(kPortB, kNemcPinsB, 0);
    const uint32_t ps = static_cast<uint32_t>(1'000'000'000'000ull / bus_hz);
    uint32_t smcr = reg_r(kNemcBase + kNemcSmcr6) & ~(kSmcrSmt | kSmcrBwMask) & 0xFFu;
    smcr |= nemc_cycles(kNemcTasNs, ps, 15u, false) << 8 | nemc_cycles(kNemcTahNs, ps, 15u, false) << 12;
    smcr |= nemc_cycles(kNemcTbpNs, ps, 15u, true) << 16 | nemc_cycles(kNemcTawNs, ps, 15u, true) << 20;
    smcr |= nemc_cycles(kNemcStrvNs, ps, 63u, false) << 24;
    reg_w(kNemcBase + kNemcSmcr6, smcr);

    // supply on, then the reset low for over 1 ms and 3 ms for the chip to start (dm9000.c:1455-1459)
    gpio_output(kPortB, kEthPowerPin, true);
    gpio_output(kPortF, kEthResetPin, false);
    delay_us(2000);
    gpio_output(kPortF, kEthResetPin, true);
    delay_us(4000);
    // the chip holds its line high until served: taken as a level, a rising edge could pass while masked
    gpio_irq_high(kPortE, kEthIrqPin);

    hal::PlatformDevice& dev = g_platform_devs[g_platform_dev_count++];
    dev.phys = kNemcCs6;
    dev.size = kDm9000Size;
    dev.irq = kGpioIrqBase + kPortE * 32u + kEthIrqPin;
    dev.kind = abi::kPlatformDavicomDm9000;
    efuse_mac(bus_hz, dev.mac);
}

// No PCI on this SoC.
uint32_t pci_read32(uint8_t, uint8_t, uint8_t, uint16_t) { return 0xFFFFFFFFu; }
void pci_write32(uint8_t, uint8_t, uint8_t, uint16_t, uint32_t) {}

} // namespace

extern "C" [[noreturn]] void hal_main(uint32_t a0, uint32_t a1, uint32_t, uint32_t) {
    console_init();
    init_common(Platform{
        .status_im = kCauseIp2,
        .cp0_timer = false,
        .cca_write_combine = 1u, // XBurst: cacheable, write accelerated (Linux cpu-probe.c:1820)
        .icache_vtag = true,     // Linux cpu-probe.c:1767
        .irq = on_irq,
        .console_write = console_write,
    });
    boot_args(a0, a1);
    intc_init();
    timer_init();
    add_sd_slot();
    add_ethernet();

    const uint32_t mod_count = hal::fill_boot_modules(g_boot_modules);

    static const hal::HalOps ops{
        .console_putc = console_putc,
        .console_write = console_write,
        .console_write_screen = nullptr,
        .timer_now = ost_now,
        .clock_source = []() -> const char* { return "ingenic-ost"; },
        .timer_set_next = tick_set_next,
        .rtc_read_epoch = rtc_read_epoch,
        .register_callbacks = register_callbacks,
        .irq_enable = irq_enable,
        .aspace_create = aspace_create,
        .aspace_destroy = aspace_destroy,
        .aspace_map_page = aspace_map_page,
        .aspace_switch = aspace_switch,
        .phys_write = phys_write,
        .phys_zero = phys_zero,
        .icache_sync = icache_sync,
        .cache_clean = cache_clean,
        .copy_from_user = copy_from_user,
        .copy_to_user = copy_to_user,
        .task_init_context = task_init_context,
        .ctx_get_retval = ctx_get_retval,
        .ctx_set_retval = ctx_set_retval,
        .ctx_set_tls = ctx_set_tls,
        .ctx_get_tls = ctx_get_tls,
        .ctx_store = ctx_store,
        .ctx_load = ctx_load,
        .ctx_reg = ctx_reg,
        .ctx_set_reg = ctx_set_reg,
        .task_grant_io = task_grant_io,
        .task_set_current = task_set_current,
        .task_run_current = task_run_current,
        .pci_read32 = pci_read32,
        .pci_write32 = pci_write32,
        .cpu_id = current_cpu_id,
        .cpu_start = cpu_start,
        .ipi_send = ipi_send,
        .cpu_idle = cpu_idle,
        .halt = halt,
        .shutdown = shutdown,
        .reboot = reboot,
        .aspace_query_page = aspace_query_page,
        .rtc_unix_secs = rtc_read_epoch,
        .map_mmio = map_mmio,
        .wait_for_interrupt = wait_for_interrupt,
        .boot_report = boot_report,
    };

    static hal::BootInfo boot{};
    boot.abi_version = hal::kAbiVersion;
    boot.word_bits = 32;
    boot.page_size = kPageSize;
    boot.timer_freq_hz = kTimerHz;
    boot.user_vbase = kUserVirtBase;
    boot.user_vsize = kUserVirtSize;
    boot.mem_regions = g_mem.begin();
    boot.mem_region_count = g_mem.count();
    boot.modules = g_boot_modules;
    boot.module_count = mod_count;
    boot.platform_devices = g_platform_devs;
    boot.platform_device_count = g_platform_dev_count;
    boot.cpu_count = 1;
    boot.console_kind = abi::kConsoleIngenicMmio;
    boot.console_irq = kUart4Irq;
    boot.console_phys = kUart4Base;
    boot.arch_name = abi::is_big_endian() ? "mips" : "mipsel";
    boot.platform_name = "ci20";
    boot.call_frame = 16;
    boot.phys_map_base = kKseg0Base;
    boot.cmdline = g_cmdline[0] ? g_cmdline : nullptr;

    kern_main(ops, boot);
}
