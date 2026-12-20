// ARMv7-A QEMU virt HAL (GICv2, PL011 UART, ARMv7 Generic Timer, PL031 RTC)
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

constexpr uint32_t kRamPhysBase   = 0x40000000u;
constexpr uint32_t kGicdBase      = 0xF0000000u; // PA 0x08000000
constexpr uint32_t kGiccBase      = 0xF0010000u; // PA 0x08010000
constexpr uint32_t kUartBase      = 0xF0100000u; // PA 0x09000000 (PL011)
constexpr uint32_t kRtcBase       = 0xF0110000u; // PA 0x09010000 (PL031)
constexpr uint32_t kUartPhys      = 0x09000000u;
constexpr uint32_t kTimerIrq      = 30u; // Non-secure EL1 physical timer PPI
constexpr uint32_t kUartIrq       = 33u; // PL011 SPI 1 (32 + 1)

inline uint32_t mmio_r32(uintptr_t addr) {
    return *reinterpret_cast<const volatile uint32_t*>(addr);
}
inline void mmio_w32(uintptr_t addr, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(addr) = val;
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

uint64_t g_timer_freq = 62'500'000ULL;

uint64_t timer_now() {
    uint32_t lo = 0, hi = 0;
    asm volatile("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi)); // CNTPCT
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

void timer_set_next(uint64_t deadline_ticks) {
    const uint32_t lo = static_cast<uint32_t>(deadline_ticks);
    const uint32_t hi = static_cast<uint32_t>(deadline_ticks >> 32);
    asm volatile("mcrr p15, 2, %0, %1, c14" : : "r"(lo), "r"(hi)); // CNTP_CVAL
    const uint32_t ctl = 1u; // ENABLE=1, IMASK=0
    asm volatile("mcr p15, 0, %0, c14, c2, 1" : : "r"(ctl)); // CNTP_CTL
    hal::arm::isb();
}

void timer_mask() {
    const uint32_t ctl = 2u; // ENABLE=0, IMASK=1
    asm volatile("mcr p15, 0, %0, c14, c2, 1" : : "r"(ctl));
    hal::arm::isb();
}

uint64_t rtc_read_epoch() {
    return mmio_r32(kRtcBase + 0x00u);
}

void gic_enable_irq(uint32_t irq) {
    mmio_w32(kGicdBase + 0x100u + (irq / 32u) * 4u, 1u << (irq % 32u)); // GICD_ISENABLER
    if (irq >= 32u) {
        const uintptr_t reg = kGicdBase + 0x800u + (irq & ~3u);
        const uint32_t shift = (irq & 3u) * 8u;
        mmio_w32(reg, (mmio_r32(reg) & ~(0xFFu << shift)) | (1u << shift)); // Target CPU 0
    }
}

void gic_init() {
    mmio_w32(kGicdBase + 0x000u, 0u); // GICD_CTLR disable
    mmio_w32(kGiccBase + 0x000u, 0u); // GICC_CTLR disable
    mmio_w32(kGiccBase + 0x004u, 0xFFu); // GICC_PMR allow all priorities
    gic_enable_irq(kTimerIrq);
    mmio_w32(kGicdBase + 0x000u, 1u); // GICD_CTLR enable
    mmio_w32(kGiccBase + 0x000u, 1u); // GICC_CTLR enable
    hal::arm::dsb();
}

bool irq_enable(hal::IrqId irq) {
    if (irq >= 256u) return false;
    gic_enable_irq(irq);
    return true;
}

void on_irq() {
    const uint32_t iar = mmio_r32(kGiccBase + 0x00Cu);
    const uint32_t irq = iar & 0x3FFu;
    if (irq >= 1020u) return;
    if (irq == kTimerIrq) {
        timer_mask();
    } else if (irq >= 32u) {
        // Mask level-triggered SPI in GICD until user driver clears device & calls kIrqWait.
        mmio_w32(kGicdBase + 0x180u + (irq / 32u) * 4u, 1u << (irq % 32u));
    }
    mmio_w32(kGiccBase + 0x010u, iar); // GICC_EOIR
    if (irq == kTimerIrq) {
        if (hal::arm::g_state.callbacks && hal::arm::g_state.callbacks->on_timer_tick) {
            hal::arm::g_state.callbacks->on_timer_tick();
        }
    } else if (hal::arm::g_state.callbacks && hal::arm::g_state.callbacks->on_irq) {
        hal::arm::g_state.callbacks->on_irq(irq);
    }
}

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
    gic_init();

    uint32_t cntfrq = 0;
    asm volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(cntfrq));
    if (cntfrq != 0) g_timer_freq = cntfrq;

    uint32_t ram_size = 256u << 20;
    if (dtb_pa >= kRamPhysBase && dtb_pa < kRamPhysBase + (768u << 20)) {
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
                    if (n.get_reg(0, base, size) && base == kRamPhysBase && size >= (64ULL << 20)) {
                        const uint64_t capped = size > (768ULL << 20) ? (768ULL << 20) : size;
                        ram_size = static_cast<uint32_t>(capped);
                    }
                }
            });
        }
    }

    const uint32_t kern_end_pa = (hal::arm::virt_to_phys(reinterpret_cast<uintptr_t>(_kernel_end)) + 0xFFFFFu) & ~0xFFFFFu;
    const uint32_t usable_base = (kern_end_pa > kRamPhysBase + (2u << 20)) ? kern_end_pa : (kRamPhysBase + (2u << 20));
    const uint32_t usable_end = kRamPhysBase + ram_size;
    g_mem_regions[0] = hal::MemRegion{
        .base = usable_base,
        .size = usable_end - usable_base,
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
        .timer_freq_hz = g_timer_freq,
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
        .platform_name = "virt",
        .pci_io_phys = 0,
        .call_frame = 0,
        .phys_map_base = hal::arm::kKernVirtBase - kRamPhysBase,
        .cmdline = g_cmdline,
    };

    kern_main(ops, boot);
}
