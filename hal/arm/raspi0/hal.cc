// ARMv6 Raspberry Pi Zero (BCM2835 / ARM1176JZF-S) HAL
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/ring.h"
#include "hal/hal.h"
#include "hal/fdt.h"
#include "../common/arm_hal.h"
#include "../../common/boot_mods.h"

extern "C" {
extern char _kernel_end[];
void hal_trap_handler(hal::arm::TrapFrame32* frame) { hal::arm::trap_dispatch(frame); }
}

namespace {

constexpr uint32_t kRamPhysBase   = 0x00000000u;
constexpr uint32_t kPeriVirtBase  = 0xF0000000u; // PA 0x20000000
constexpr uint32_t kSysTimerBase  = kPeriVirtBase + 0x00003000u; // BCM2835 System Timer (1 MHz)
constexpr uint32_t kIrqCtrlBase   = kPeriVirtBase + 0x0000B200u; // BCM2835 IRQ Controller
constexpr uint32_t kUartBase      = kPeriVirtBase + 0x00201000u; // PL011 UART0
constexpr uint32_t kUartPhys      = 0x20201000u;
constexpr uint32_t kTimerIrq      = 1u;  // System Timer Compare 1 (GPU IRQ 1)
constexpr uint32_t kUartIrq       = 57u; // PL011 UART0 (GPU IRQ 57 -> pending2 bit 25)
constexpr uint64_t kTimerFreqHz   = 1'000'000ULL;

inline uint32_t mmio_r32(uintptr_t addr) {
    return *reinterpret_cast<const volatile uint32_t*>(addr);
}
inline void mmio_w32(uintptr_t addr, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(addr) = val;
}

void uart_init() {
    mmio_w32(kUartBase + 0x30u, 0u);     // CR = 0 (disable)
    mmio_w32(kUartBase + 0x44u, 0x7FFu); // ICR clear all interrupts
    mmio_w32(kUartBase + 0x24u, 1u);     // IBRD (3 MHz / 115200)
    mmio_w32(kUartBase + 0x28u, 40u);    // FBRD
    mmio_w32(kUartBase + 0x2Cu, 0x70u);  // LCRH: 8N1 + FIFO enable
    mmio_w32(kUartBase + 0x30u, 0x301u); // CR: UARTEN | TXE | RXE
}

void console_putc(char c) {
    while (mmio_r32(kUartBase + 0x18u) & (1u << 5)) {} // UARTFR.TXFF
    mmio_w32(kUartBase + 0x00u, static_cast<uint32_t>(static_cast<uint8_t>(c)));
}

void console_write(const char* s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '\n') console_putc('\r');
        console_putc(s[i]);
    }
}

uint64_t timer_now() {
    uint32_t hi1 = 0, lo = 0, hi2 = 0;
    do {
        hi1 = mmio_r32(kSysTimerBase + 0x08u);
        lo  = mmio_r32(kSysTimerBase + 0x04u);
        hi2 = mmio_r32(kSysTimerBase + 0x08u);
    } while (hi1 != hi2);
    return (static_cast<uint64_t>(hi1) << 32) | lo;
}

void timer_set_next(uint64_t deadline_ticks) {
    const uint64_t now = timer_now();
    uint64_t delta = (deadline_ticks > now) ? (deadline_ticks - now) : 10u;
    if (delta < 10u) delta = 10u;
    if (delta > 0x7FFFFFFFu) delta = 0x7FFFFFFFu;
    const uint32_t target = static_cast<uint32_t>(now) + static_cast<uint32_t>(delta);
    mmio_w32(kSysTimerBase + 0x00u, 1u << 1); // CS: clear M1
    mmio_w32(kSysTimerBase + 0x10u, target);  // C1
    mmio_w32(kIrqCtrlBase + 0x10u, 1u << kTimerIrq); // ENABLE_IRQS_1
}

void bcm_irq_init() {
    mmio_w32(kIrqCtrlBase + 0x1Cu, 0xFFFFFFFFu); // DISABLE_IRQS_1
    mmio_w32(kIrqCtrlBase + 0x20u, 0xFFFFFFFFu); // DISABLE_IRQS_2
    mmio_w32(kIrqCtrlBase + 0x24u, 0xFFFFFFFFu); // DISABLE_BASIC_IRQS
    mmio_w32(kSysTimerBase + 0x00u, 0xFu);       // Clear all timer match flags
    mmio_w32(kIrqCtrlBase + 0x10u, 1u << kTimerIrq);
}

bool irq_enable(hal::IrqId irq) {
    if (irq < 32u) {
        mmio_w32(kIrqCtrlBase + 0x10u, 1u << irq);
        return true;
    }
    if (irq < 64u) {
        mmio_w32(kIrqCtrlBase + 0x14u, 1u << (irq - 32u));
        return true;
    }
    return false;
}

void on_irq() {
    const uint32_t p1 = mmio_r32(kIrqCtrlBase + 0x04u); // IRQ_PENDING_1
    const uint32_t p2 = mmio_r32(kIrqCtrlBase + 0x08u); // IRQ_PENDING_2
    if (p1 & (1u << kTimerIrq)) {
        mmio_w32(kSysTimerBase + 0x00u, 1u << 1); // Ack System Timer C1
        if (hal::arm::g_state.callbacks && hal::arm::g_state.callbacks->on_timer_tick) {
            hal::arm::g_state.callbacks->on_timer_tick();
        }
    }
    if (p2 & (1u << (kUartIrq - 32u))) {
        if (hal::arm::g_state.callbacks && hal::arm::g_state.callbacks->on_irq) {
            hal::arm::g_state.callbacks->on_irq(kUartIrq);
        }
    }
}

uint64_t rtc_read_epoch() { return 0; }

hal::MemRegion  g_mem_regions[1];
hal::BootModule g_boot_modules[hal::kMaxBootModules];
char            g_cmdline[256]{};

hal::CpuId current_cpu_id() { return 0; }
const char* cpu_start(hal::CpuId, void (*)(hal::CpuId)) { return "single CPU platform"; }
void ipi_send(hal::CpuId) {}
[[noreturn]] void cpu_idle() { hal::arm::halt(); }
void shutdown() { hal::arm::halt(); }
void reboot() { hal::arm::halt(); }
uint32_t pci_read32(uint8_t, uint8_t, uint8_t, uint16_t) { return 0xFFFFFFFFu; }
void pci_write32(uint8_t, uint8_t, uint8_t, uint16_t, uint32_t) {}

} // namespace

extern "C" [[noreturn]] void hal_main(uintptr_t dtb_pa) {
    hal::arm::g_state.hooks = {kRamPhysBase, on_irq};
    hal::arm::enable_vfp();
    uart_init();
    bcm_irq_init();

    // Pi Zero has 512 MiB RAM; reserve the top 64 MiB for VideoCore GPU split by default.
    uint32_t ram_size = 448u << 20;
    if (dtb_pa && dtb_pa < (512u << 20)) {
        hal::fdt::FdtView fdt;
        if (hal::fdt::FdtView::parse(hal::arm::phys_to_virt(dtb_pa), fdt)) {
            fdt.walk([&](const hal::fdt::Node& n) {
                if (n.depth == 1 && hal::fdt::detail::str_eq(n.name, "chosen")) {
                    uint32_t len = 0;
                    if (const auto* s = n.prop("bootargs", &len); s && len) {
                        const size_t copy = len < sizeof(g_cmdline) ? len : sizeof(g_cmdline) - 1;
                        for (size_t i = 0; i < copy; ++i) g_cmdline[i] = static_cast<char>(s[i]);
                        g_cmdline[copy] = '\0';
                    }
                }
                if (n.device_type && hal::fdt::detail::str_eq(n.device_type, "memory")) {
                    uint64_t base = 0, size = 0;
                    if (n.get_reg(0, base, size) && base == 0 && size >= (64ULL << 20)) {
                        const uint64_t capped = size > (448ULL << 20) ? (448ULL << 20) : size;
                        ram_size = static_cast<uint32_t>(capped);
                    }
                }
            });
        }
    }

    const uint32_t kern_end_pa = (hal::arm::virt_to_phys(reinterpret_cast<uintptr_t>(_kernel_end)) + 0xFFFFFu) & ~0xFFFFFu;
    const uint32_t usable_base = (kern_end_pa > (2u << 20)) ? kern_end_pa : (2u << 20);
    g_mem_regions[0] = hal::MemRegion{
        .base = usable_base,
        .size = ram_size - usable_base,
        .kind = hal::kMemUsable,
        .reserved = 0,
    };

    const uint32_t mod_count = hal::fill_boot_modules(g_boot_modules);

    const hal::HalOps ops{
        .console_putc = console_putc,
        .console_write = console_write,
        .console_write_screen = nullptr,
        .timer_now = timer_now,
        .timer_set_next = timer_set_next,
        .rtc_read_epoch = rtc_read_epoch,
        .register_callbacks = hal::arm::register_callbacks,
        .irq_enable = irq_enable,
        .aspace_create = hal::arm::aspace_create,
        .aspace_destroy = hal::arm::aspace_destroy,
        .aspace_map_page = hal::arm::aspace_map_page,
        .aspace_switch = hal::arm::aspace_switch,
        .phys_write = hal::arm::phys_write,
        .phys_zero = hal::arm::phys_zero,
        .icache_sync = hal::arm::icache_sync,
        .copy_from_user = hal::arm::copy_from_user,
        .copy_to_user = hal::arm::copy_to_user,
        .task_init_context = hal::arm::task_init_context,
        .ctx_get_retval = hal::arm::ctx_get_retval,
        .ctx_set_retval = hal::arm::ctx_set_retval,
        .ctx_set_tls = hal::arm::ctx_set_tls,
        .ctx_get_tls = hal::arm::ctx_get_tls,
        .ctx_store = hal::arm::ctx_store,
        .ctx_load = hal::arm::ctx_load,
        .ctx_reg = hal::arm::ctx_reg,
        .ctx_set_reg = hal::arm::ctx_set_reg,
        .ctx_set_step = hal::arm::ctx_set_step,
        .task_grant_io = hal::arm::task_grant_io,
        .task_set_current = hal::arm::task_set_current,
        .task_run_current = hal::arm::task_run_current,
        .pci_read32 = pci_read32,
        .pci_write32 = pci_write32,
        .cpu_id = current_cpu_id,
        .cpu_start = cpu_start,
        .ipi_send = ipi_send,
        .cpu_idle = cpu_idle,
        .halt = hal::arm::halt,
        .shutdown = shutdown,
        .reboot = reboot,
        .aspace_query_page = hal::arm::aspace_query_page,
        .rtc_unix_secs = rtc_read_epoch,
        .wait_for_interrupt = hal::arm::wait_for_interrupt,
    };

    const hal::BootInfo boot{
        .abi_version = hal::kAbiVersion,
        .word_bits = 32,
        .boot_cpu_id = 0,
        .page_size = 4096,
        .platform_blob = dtb_pa,
        .timer_freq_hz = kTimerFreqHz,
        .user_vbase = hal::arm::kUserVirtBase,
        .user_vsize = hal::arm::kUserVirtSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = 1,
        .modules = g_boot_modules,
        .module_count = mod_count,
        .cpu_count = 1,
        .idle_ticks = true,
        .console_kind = abi::kConsolePl011Mmio,
        .console_io_port = 0,
        .console_irq = kUartIrq,
        .reserved_pad = 0,
        .console_phys = kUartPhys,
        .blk_mmio_phys = 0,
        .net_mmio_phys = 0,
        .blk_io_port = 0,
        .net_io_port = 0,
        .blk_irq = 0,
        .net_irq = 0,
        .arch_name = "arm",
        .platform_name = "raspi0",
        .pci_io_phys = 0,
        .call_frame = 0,
        .phys_map_base = hal::arm::kKernVirtBase - kRamPhysBase,
        .cmdline = g_cmdline,
    };

    kern_main(ops, boot);
}
