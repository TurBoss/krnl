// MIPS64 SGI O2 (IP32) HAL (CRIME/MACE, 16550 UART, DS17287 RTC)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "../common/mips64_hal.h"

namespace {

using namespace mips64_hal;

// SGI O2 (IP32) MACE ISA 16550A UART (tty0) at phys 0x1F390000, 0x100 register stride.
constexpr hal::IrqId    kConsoleIrq   = 1;
constexpr hal::PhysAddr kMaceUartPhys = 0x1F390000ULL;
constexpr uintptr_t     kMaceUartBase = static_cast<uintptr_t>(kKseg1Base + kMaceUartPhys);
constexpr uintptr_t     kMaceRtcBase  = static_cast<uintptr_t>(kKseg1Base + 0x1F3A0000ULL);
constexpr uintptr_t     kArcsSpbAddr  = 0xFFFFFFFF80001000ULL;
constexpr uint64_t      kMipsTimerHz  = 50'000'000ULL;

hal::MemMap     g_mem{512ULL << 20, kKseg0Base};
hal::BootModule g_boot_modules[hal::kMaxBootModules];

inline uint8_t mmio_r8(uintptr_t addr) { return *reinterpret_cast<volatile uint8_t*>(addr); }
inline void mmio_w8(uintptr_t addr, uint8_t val) { *reinterpret_cast<volatile uint8_t*>(addr) = val; }

void uart_init() {
    mmio_w8(kMaceUartBase + 0x100, 0x00); // IER = 0
    mmio_w8(kMaceUartBase + 0x300, 0x03); // LCR = 8N1, DLAB = 0
}

void uart_putc_raw(char c) {
    while ((mmio_r8(kMaceUartBase + 0x500) & (1u << 5)) == 0) {}
    mmio_w8(kMaceUartBase + 0x000, static_cast<uint8_t>(c));
}

void console_putc(char c) {
    if (c == '\n') uart_putc_raw('\r');
    uart_putc_raw(c);
}

void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) console_putc(str[i]);
}

uint64_t rtc_read_epoch() {
    return hal::mc146818_unix_secs([](uint8_t reg) { return mmio_r8(kMaceRtcBase + static_cast<uintptr_t>(reg) * 0x100u); });
}

bool irq_enable(hal::IrqId) { return true; }
uint32_t pci_read32(uint8_t, uint8_t, uint8_t, uint16_t) { return 0xFFFFFFFFu; }
void pci_write32(uint8_t, uint8_t, uint8_t, uint16_t, uint32_t) {}

void poll_mace_rx() {
    if (g_state.callbacks && g_state.callbacks->on_irq && (mmio_r8(kMaceUartBase + 0x500) & 1u)) {
        g_state.callbacks->on_irq(kConsoleIrq);
    }
}

} // namespace

extern "C" [[noreturn]] void hal_main() {
    uart_init();

    init_common(PlatformHooks{
        .phys_direct_base  = kKseg0Base,
        .phys_direct_limit = kKseg0Size,
        .user_status_im    = (1ULL << 15), // IM7 (CP0_Compare)
        .arcs_spb_addr     = kArcsSpbAddr,
        .on_timer_poll     = poll_mace_rx,
        .on_platform_irq   = nullptr,
    });

    const uint64_t kern_end_pa =
        (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(_kernel_end)) - kKseg0Base + 0xFFFULL) & ~0xFFFULL;
    arcs_discover_memory(g_mem, kern_end_pa);
    if (g_mem.count() == 0) {
        g_mem.add(0x00C00000ULL, 52ULL * 1024 * 1024);
    }

    const uint32_t mod_count = hal::fill_boot_modules(g_boot_modules);

    static const hal::HalOps ops{
        .console_putc       = console_putc,
        .console_write      = console_write,
        .console_write_screen = nullptr,
        .timer_now          = timer_now,
        .timer_set_next     = timer_set_next,
        .rtc_read_epoch     = rtc_read_epoch,
        .register_callbacks = register_callbacks,
        .irq_enable         = irq_enable,
        .aspace_create      = aspace_create,
        .aspace_destroy     = aspace_destroy,
        .aspace_map_page    = aspace_map_page,
        .aspace_switch      = aspace_switch,
        .phys_write         = phys_write,
        .phys_zero          = phys_zero,
        .icache_sync        = icache_sync,
        .copy_from_user     = copy_from_user,
        .copy_to_user       = copy_to_user,
        .task_init_context  = task_init_context,
        .ctx_get_retval     = ctx_get_retval,
        .ctx_set_retval     = ctx_set_retval,
        .ctx_set_tls        = ctx_set_tls,
        .ctx_get_tls        = ctx_get_tls,
        .ctx_store          = ctx_store,
        .ctx_load           = ctx_load,
        .ctx_reg            = ctx_reg,
        .ctx_set_reg        = ctx_set_reg,
        .task_grant_io      = task_grant_io,
        .task_set_current   = task_set_current,
        .task_run_current   = task_run_current,
        .pci_read32         = pci_read32,
        .pci_write32        = pci_write32,
        .cpu_id             = current_cpu_id,
        .cpu_start          = cpu_start,
        .ipi_send           = ipi_send,
        .cpu_idle           = cpu_idle,
        .halt               = halt,
        .shutdown           = arcs_shutdown,
        .aspace_query_page  = aspace_query_page,
        .rtc_unix_secs      = rtc_read_epoch,
        .wait_for_interrupt = wait_for_interrupt,
    };

    static const hal::BootInfo boot{
        .abi_version      = hal::kAbiVersion,
        .word_bits        = 64,
        .boot_cpu_id      = 0,
        .page_size        = 4096,
        .platform_blob    = kArcsSpbAddr - kKseg0Base,
        .timer_freq_hz    = kMipsTimerHz,
        .user_vbase       = kUserVirtBase,
        .user_vsize       = kUserVirtSize,
        .mem_regions      = g_mem.begin(),
        .mem_region_count = g_mem.count(),
        .modules          = g_boot_modules,
        .module_count     = mod_count,
        .cpu_count        = 1,
        .idle_ticks       = true,
        .console_kind     = abi::kConsole16550Stride256,
        .console_io_port  = 0,
        .console_irq      = kConsoleIrq,
        .reserved_pad     = 0,
        .console_phys     = kMaceUartPhys,
        .blk_mmio_phys    = 0,
        .net_mmio_phys    = 0,
        .blk_io_port      = 0,
        .net_io_port      = 0,
        .blk_irq          = 0,
        .net_irq          = 0,
        .arch_name        = "mips64",
        .platform_name    = "sgi-ip32-arcs",
        .phys_map_base    = kKseg0Base,
    };

    kern_main(ops, boot);
}
