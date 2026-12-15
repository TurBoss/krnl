// x86 32-bit PC BIOS HAL (PIC, 16550 UART, CMOS RTC, 2-level paging, PCI)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "hal/hal.h"
#include "../../common/acpi.h"
#include "../../common/boot_mods.h"
#include "../../common/rtc.h"
#include "../../common/x86_hwreg.h"

extern "C" {
extern char _trap_stack_top[];
extern char _kernel_end[];

void hal_gdt_flush(uint32_t gdt_ptr_addr);
[[noreturn]] void hal_enter_user_mode_asm(uint32_t entry, uint32_t user_sp);
[[noreturn]] void hal_resume_user_frame_asm(const void* tf, uint32_t kstack_top);
void hal_irq0_entry();
void hal_irq1_entry();
void hal_irq2_entry();
void hal_irq3_entry();
void hal_irq4_entry();
void hal_irq5_entry();
void hal_irq6_entry();
void hal_irq7_entry();
void hal_irq8_entry();
void hal_irq9_entry();
void hal_irq10_entry();
void hal_irq11_entry();
void hal_irq12_entry();
void hal_irq13_entry();
void hal_irq14_entry();
void hal_irq15_entry();
void hal_irq16_entry();
void hal_irq17_entry();
void hal_irq18_entry();
void hal_irq19_entry();
void hal_irq20_entry();
void hal_irq21_entry();
void hal_irq22_entry();
void hal_irq23_entry();
void hal_irq32_entry();
void hal_irq33_entry();
void hal_irq34_entry();
void hal_irq35_entry();
void hal_irq36_entry();
void hal_irq37_entry();
void hal_irq38_entry();
void hal_irq39_entry();
void hal_irq40_entry();
void hal_irq41_entry();
void hal_irq42_entry();
void hal_irq43_entry();
void hal_irq44_entry();
void hal_irq45_entry();
void hal_irq46_entry();
void hal_irq47_entry();
void hal_irq48_entry();
void hal_irq49_entry();
void hal_irq50_entry();
void hal_irq51_entry();
void hal_irq52_entry();
void hal_irq53_entry();
void hal_irq54_entry();
void hal_irq55_entry();
void hal_irq56_entry();
void hal_irq57_entry();
void hal_irq58_entry();
void hal_irq59_entry();
void hal_irq60_entry();
void hal_irq61_entry();
void hal_irq62_entry();
void hal_irq63_entry();
void hal_syscall_entry();
void hal_ipi_entry();
void hal_lapic_timer_entry();
void hal_spurious_entry();
void hal_exc_gp_entry();
void hal_exc_pf_entry();
void hal_exc_err_entry();
void hal_exc_default_entry();
extern char hal_ap_trampoline_start[];
extern char hal_ap_trampoline_end[];
[[noreturn]] void hal_secondary_main(void (*entry)(hal::CpuId));
}

namespace {

constexpr uint16_t kCom1 = 0x3F8;
constexpr uint16_t kPic1Cmd = 0x20;
constexpr uint16_t kPic1Data = 0x21;
constexpr uint16_t kPic2Cmd = 0xA0;
constexpr uint16_t kPic2Data = 0xA1;
constexpr uint16_t kPitCh0 = 0x40;
constexpr uint16_t kPitCmd = 0x43;

constexpr uint64_t kPitBaseHz = 1'193'182ULL;

constexpr uintptr_t kUserVirtBase   = 0x10000000u; // PD[64] (256 MiB)
constexpr uint32_t kAcpiWindowPde   = 0x83u; // Present | RW | PS (4 MiB), not global
constexpr size_t    kUserVirtSize   = 0xAC000000u; // 2.75 GiB per-process user window (0x10000000..0xBC000000)
constexpr uintptr_t kDevVirtBase    = kUserVirtBase + kUserVirtSize; // Device-mapping window (BARs, VBE FB)
constexpr uintptr_t kEcamWinVa      = 0xFE800000u;  // PDE 1018: per-access 4 MiB ECAM window (Ring 0 only)
constexpr size_t    kDevVirtSize    = kEcamWinVa - kDevVirtBase;    // 0xBC000000..0xFE800000 (1064 MiB)
constexpr size_t    kMaxAspaces     = 64;

inline void outb(uint16_t port, uint8_t val) {
    asm volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

inline uint8_t inb(uint16_t port) {
    uint8_t val;
    asm volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

inline void outw(uint16_t port, uint16_t val) {
    asm volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}

inline void io_wait() { outb(0x80, 0); }

constexpr uintptr_t kVgaTextBase = 0xB8000u;
constexpr uint32_t  kVgaCols = 80;
constexpr uint32_t  kVgaRows = 25;
uint32_t g_vga_row = 0;
uint32_t g_vga_col = 0;

void vga_putc(char c) {
    auto* vga = reinterpret_cast<volatile uint16_t*>(kVgaTextBase);
    if (c == '\r') {
        g_vga_col = 0;
        return;
    }
    if (c == '\n') {
        g_vga_col = 0;
        ++g_vga_row;
    } else if (c == '\b') {
        if (g_vga_col > 0) {
            --g_vga_col;
            vga[g_vga_row * kVgaCols + g_vga_col] = 0x0720u;
        }
        return;
    } else if (c >= 0x20 && c < 0x7F) {
        vga[g_vga_row * kVgaCols + g_vga_col] = static_cast<uint16_t>(0x0700u | static_cast<uint8_t>(c));
        ++g_vga_col;
        if (g_vga_col >= kVgaCols) {
            g_vga_col = 0;
            ++g_vga_row;
        }
    }
    if (g_vga_row >= kVgaRows) {
        for (uint32_t r = 1; r < kVgaRows; ++r) {
            for (uint32_t col = 0; col < kVgaCols; ++col) {
                vga[(r - 1) * kVgaCols + col] = vga[r * kVgaCols + col];
            }
        }
        for (uint32_t col = 0; col < kVgaCols; ++col) {
            vga[(kVgaRows - 1) * kVgaCols + col] = 0x0720u;
        }
        g_vga_row = kVgaRows - 1;
    }
}

void serial_init() {
    outb(kCom1 + 1, 0x00);
    outb(kCom1 + 3, 0x80);
    outb(kCom1 + 0, 0x01);
    outb(kCom1 + 1, 0x00);
    outb(kCom1 + 3, 0x03);
    outb(kCom1 + 2, 0xC7);
    outb(kCom1 + 4, 0x0B);
    auto* vga = reinterpret_cast<volatile uint16_t*>(kVgaTextBase);
    for (uint32_t i = 0; i < kVgaCols * kVgaRows; ++i) vga[i] = 0x0720u;
    g_vga_row = 0;
    g_vga_col = 0;
}

void serial_putc_raw(char c) {
    while ((inb(kCom1 + 5) & 0x20) == 0) {}
    outb(kCom1, static_cast<uint8_t>(c));
}

void console_putc(char c) {
    if (c == '\n') serial_putc_raw('\r');
    serial_putc_raw(c);
    vga_putc(c);
}

void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) console_putc(str[i]);
}

void console_write_screen(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) vga_putc(str[i]);
}

struct [[gnu::packed]] GdtEntry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  gran;
    uint8_t  base_high;
};

struct [[gnu::packed]] DescriptorPtr {
    uint16_t limit;
    uint32_t base;
};

struct [[gnu::packed]] Tss32 {
    uint32_t prev_tss, esp0, ss0, esp1, ss1, esp2, ss2, cr3;
    uint32_t eip, eflags, eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs, ldt;
    uint16_t trap, iomap_base;
    uint8_t  iomap[8193];
};

GdtEntry g_gdt[6 + hal::kMaxCpus];
Tss32 g_tss[hal::kMaxCpus]{};
// Double faults switch to their own task and stack so a broken kernel stack is reported instead of resetting.
constexpr uint32_t kDfTssIdx = 5u + hal::kMaxCpus;
Tss32 g_df_tss{};
alignas(16) uint8_t g_df_stack[8192];
DescriptorPtr g_gdt_ptr{};
bool g_tss_io_open[hal::kMaxCpus]{};
alignas(16) uint8_t g_trap_stack[hal::kMaxCpus][16384];
alignas(16) uint8_t g_ap_boot_stack[hal::kMaxCpus][16384];

hal::AcpiInfo g_acpi{};
hal::HpetState g_hpet{};
uint32_t g_lapic_base = 0;
uint32_t g_ioapic_base = 0;
bool g_use_ioapic = false;
uint32_t g_bsp_cr4_bits = 0x00000010u;

inline uint32_t lapic_r32(uint32_t off) {
    return *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(g_lapic_base + off));
}
inline void lapic_w32(uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(g_lapic_base + off)) = val;
}
inline void lapic_eoi() {
    if (g_lapic_base != 0) lapic_w32(0x0B0u, 0u);
}

void init_lapic() {
    if (g_lapic_base == 0) return;
    lapic_w32(0x0F0u, 0x000001FFu); // SVR: APIC software enable + spurious vector 0xFF
    lapic_w32(0x080u, 0u);          // TPR = 0 (accept all priorities)
    lapic_w32(0x280u, 0u);          // Clear ESR
}

inline void ioapic_w32(uint32_t reg, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(g_ioapic_base)) = reg;
    *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(g_ioapic_base + 0x10u)) = val;
}

void ioapic_set_redir(uint32_t gsi, uint8_t vector, bool masked, bool level_low) {
    if (g_ioapic_base == 0 || gsi >= 24u) return;
    uint32_t lo = vector;
    if (level_low) lo |= (1u << 13) | (1u << 15); // Active-low | Level-triggered
    if (masked)    lo |= (1u << 16);
    const uint32_t bsp_apic = (g_acpi.cpu_count > 0) ? g_acpi.apic_ids[0] : 0u;
    ioapic_w32(0x10u + gsi * 2u + 1u, bsp_apic << 24);
    ioapic_w32(0x10u + gsi * 2u, lo);
}

void init_ioapic() {
    if (g_ioapic_base == 0 || g_lapic_base == 0) return;
    outb(kPic1Data, 0xFF);
    outb(kPic2Data, 0xFF);
    for (uint32_t g = 0; g < 24u; ++g) {
        ioapic_set_redir(g, static_cast<uint8_t>(0x20u + g), true, false);
    }
    ioapic_set_redir(g_acpi.iso_gsi[0], 0x20u, false, false);
    g_use_ioapic = true;
}

hal::CpuId current_cpu_id() {
    if (g_lapic_base == 0) return 0;
    const uint32_t hw_apic = lapic_r32(0x020u) >> 24;
    if (g_acpi.cpu_count > 0) {
        for (uint32_t i = 0; i < g_acpi.cpu_count && i < hal::kMaxCpus; ++i) {
            if (g_acpi.apic_ids[i] == hw_apic) return i;
        }
    }
    return (hw_apic < hal::kMaxCpus) ? static_cast<hal::CpuId>(hw_apic) : 0u;
}

void tss_set_io_bitmap(uint32_t cpu, bool allow) {
    if (cpu >= hal::kMaxCpus || allow == g_tss_io_open[cpu]) return;
    g_tss_io_open[cpu] = allow;
    g_tss[cpu].iomap_base = allow
        ? static_cast<uint16_t>(__builtin_offsetof(Tss32, iomap))
        : static_cast<uint16_t>(sizeof(Tss32));
}

void set_gdt_entry(size_t idx, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    g_gdt[idx].limit_low = static_cast<uint16_t>(limit & 0xFFFF);
    g_gdt[idx].base_low  = static_cast<uint16_t>(base & 0xFFFF);
    g_gdt[idx].base_mid  = static_cast<uint8_t>((base >> 16) & 0xFF);
    g_gdt[idx].access    = access;
    g_gdt[idx].gran      = static_cast<uint8_t>(((limit >> 16) & 0x0F) | (gran & 0xF0));
    g_gdt[idx].base_high = static_cast<uint8_t>((base >> 24) & 0xFF);
}

extern uint32_t g_kern_pd[1024];

void df_hex(const char* name, uint32_t v) {
    char b[20];
    size_t n = 0;
    while (*name) b[n++] = *name++;
    b[n++] = '=';
    for (int i = 7; i >= 0; --i) b[n++] = "0123456789abcdef"[(v >> (i * 4)) & 0xFu];
    b[n++] = ' ';
    console_write(b, n);
}

// Entered by the #DF task gate: the faulting context is in the TSS named by the back link.
[[noreturn]] void df_task() {
    const uint32_t idx = g_df_tss.prev_tss >> 3;
    uint32_t cr2;
    asm volatile("mov %%cr2, %0" : "=r"(cr2));
    static constexpr char kHdr[] = "\n[hal] DOUBLE FAULT ";
    console_write(kHdr, sizeof(kHdr) - 1);
    df_hex("tss", idx);
    df_hex("cr2", cr2);
    if (idx >= 5u && idx < kDfTssIdx) {
        const Tss32& t = g_tss[idx - 5u];
        df_hex("cpu", idx - 5u);
        df_hex("eip", t.eip), df_hex("cs", t.cs), df_hex("eflags", t.eflags), df_hex("cr3", t.cr3);
        console_write("\n", 1);
        df_hex("eax", t.eax), df_hex("ebx", t.ebx), df_hex("ecx", t.ecx), df_hex("edx", t.edx);
        df_hex("esi", t.esi), df_hex("edi", t.edi), df_hex("ebp", t.ebp), df_hex("esp", t.esp);
        df_hex("esp0", t.esp0);
        console_write("\n", 1);
        // Only the identity-mapped kernel image is known to be readable here.
        const uint32_t lo = 0x00100000u, hi = reinterpret_cast<uint32_t>(_kernel_end);
        for (uint32_t i = 0; i < 16u; ++i) {
            const uint32_t a = t.esp + i * 4u;
            if (a < lo || a + 4u > hi) break;
            df_hex("", *reinterpret_cast<const uint32_t*>(a));
        }
        console_write("\n", 1);
    }
    for (;;) asm volatile("cli; hlt");
}

// Per-CPU event log in RAM below the 8 MiB boot reservation; it survives a warm reset and is printed at
// the next boot, the only trace a triple fault leaves. A deliberate reboot or shutdown clears it.
constexpr uint32_t kCrumbBase = 0x007F0000u, kCrumbMagic = 0x6b726e6cu, kCrumbEvents = 48;
enum : uint32_t { kCrumbTrap = 1, kCrumbSwitch, kCrumbDestroy };
struct Crumb {
    uint32_t tsc, kind, a, b;
};
struct CrumbCpu {
    uint32_t magic, pos;
    Crumb ev[kCrumbEvents];
};
bool g_crumbs_on = false;

CrumbCpu* crumbs() { return reinterpret_cast<CrumbCpu*>(kCrumbBase); }

void crumb(uint32_t cpu, uint32_t kind, uint32_t a, uint32_t b) {
    if (!g_crumbs_on || cpu >= hal::kMaxCpus) return;
    CrumbCpu& c = crumbs()[cpu];
    uint32_t lo, hi;
    asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    c.ev[c.pos % kCrumbEvents] = Crumb{lo, kind, a, b};
    ++c.pos;
}

void crumbs_clear() {
    for (uint32_t c = 0; c < hal::kMaxCpus; ++c) crumbs()[c].magic = 0, crumbs()[c].pos = 0;
}

void crumbs_report_and_arm() {
    if (reinterpret_cast<uint32_t>(_kernel_end) > kCrumbBase) return;
    static constexpr const char* kKind[] = {"?", "trap", "switch", "destroy"};
    for (uint32_t c = 0; c < hal::kMaxCpus; ++c) {
        const CrumbCpu& cc = crumbs()[c];
        if (cc.magic != kCrumbMagic || !cc.pos) continue;
        static constexpr char kHdr[] = "[hal] events before the last reset: ";
        console_write(kHdr, sizeof(kHdr) - 1);
        df_hex("cpu", c), df_hex("count", cc.pos);
        console_write("\n", 1);
        const uint32_t n = cc.pos < kCrumbEvents ? cc.pos : kCrumbEvents;
        const uint32_t last = cc.ev[(cc.pos - 1u) % kCrumbEvents].tsc;
        for (uint32_t i = cc.pos - n; i < cc.pos; ++i) {
            const Crumb& e = cc.ev[i % kCrumbEvents];
            const char* k = kKind[e.kind < 4u ? e.kind : 0u];
            console_write("  ", 2);
            size_t kl = 0;
            while (k[kl]) ++kl;
            console_write(k, kl);
            console_write(" ", 1);
            df_hex("a", e.a), df_hex("b", e.b), df_hex("dtsc", last - e.tsc);
            console_write("\n", 1);
        }
    }
    for (uint32_t c = 0; c < hal::kMaxCpus; ++c) crumbs()[c].pos = 0, crumbs()[c].magic = kCrumbMagic;
    g_crumbs_on = true;
}

void init_gdt_and_tss() {
    set_gdt_entry(0, 0, 0, 0, 0);
    set_gdt_entry(1, 0, 0xFFFFF, 0x9A, 0xCF);
    set_gdt_entry(2, 0, 0xFFFFF, 0x92, 0xCF);
    set_gdt_entry(3, 0, 0xFFFFF, 0xFA, 0xCF);
    set_gdt_entry(4, 0, 0xFFFFF, 0xF2, 0xCF);

    for (uint32_t c = 0; c < hal::kMaxCpus; ++c) {
        g_tss[c].ss0 = 0x10;
        g_tss[c].esp0 = (c == 0)
            ? reinterpret_cast<uint32_t>(_trap_stack_top)
            : reinterpret_cast<uint32_t>(&g_trap_stack[c][sizeof(g_trap_stack[c])]);
        for (size_t i = 0; i < 8192; ++i) g_tss[c].iomap[i] = 0x00u;
        g_tss[c].iomap[8192] = 0xFFu;
        auto deny = [&](uint16_t port) { g_tss[c].iomap[port >> 3] |= static_cast<uint8_t>(1u << (port & 7u)); };
        for (uint16_t p = 0x20; p <= 0x21; ++p) deny(p);   // PIC1
        for (uint16_t p = 0x40; p <= 0x43; ++p) deny(p);   // PIT
        for (uint16_t p = 0x70; p <= 0x71; ++p) deny(p);   // CMOS/RTC
        for (uint16_t p = 0xA0; p <= 0xA1; ++p) deny(p);   // PIC2
        for (uint16_t p = 0xCF8; p <= 0xCFF; ++p) deny(p); // PCI config & reset (0xCF9)
        g_tss[c].iomap_base = static_cast<uint16_t>(sizeof(Tss32));
        g_tss_io_open[c] = false;
        set_gdt_entry(5u + c, reinterpret_cast<uint32_t>(&g_tss[c]), sizeof(Tss32) - 1, 0x89, 0x00);
    }

    g_df_tss.ss0 = g_df_tss.ss = g_df_tss.ds = g_df_tss.es = g_df_tss.fs = g_df_tss.gs = 0x10;
    g_df_tss.cs = 0x08;
    g_df_tss.eip = reinterpret_cast<uint32_t>(&df_task);
    g_df_tss.esp = g_df_tss.esp0 = reinterpret_cast<uint32_t>(&g_df_stack[sizeof(g_df_stack)]);
    g_df_tss.eflags = 0x2u;
    g_df_tss.cr3 = reinterpret_cast<uint32_t>(&g_kern_pd[0]);
    g_df_tss.iomap_base = static_cast<uint16_t>(sizeof(Tss32));
    for (uint8_t& b : g_df_tss.iomap) b = 0xFFu;
    set_gdt_entry(kDfTssIdx, reinterpret_cast<uint32_t>(&g_df_tss), sizeof(Tss32) - 1, 0x89, 0x00);

    g_gdt_ptr.limit = sizeof(g_gdt) - 1;
    g_gdt_ptr.base = reinterpret_cast<uint32_t>(&g_gdt[0]);
    hal_gdt_flush(reinterpret_cast<uint32_t>(&g_gdt_ptr));
    asm volatile("ltr %%ax" : : "a"(static_cast<uint16_t>(0x28)));
}

alignas(4096) uint32_t g_kern_pd[1024];
uint32_t* g_aspace_pd[kMaxAspaces];
bool g_aspace_used[kMaxAspaces];
bool g_aspace_io_allowed[kMaxAspaces];

hal::MemRegion g_mem_regions[hal::kMaxMemRegions];
uint32_t g_mem_region_count = 0;
hal::BootModule g_boot_modules[hal::kMaxBootModules];

bool irq_enable(hal::IrqId irq) {
    if (irq >= 32u && irq < 64u) {
        return g_lapic_base != 0; // Edge-triggered MSI/MSI-X delivered directly to LAPIC
    }
    if (g_use_ioapic) {
        if (irq >= 24u) return false;
        const uint32_t gsi = (irq < 16u) ? g_acpi.iso_gsi[irq] : irq;
        const bool level_low = (irq >= 16u)
            ? true
            : (((g_acpi.iso_flags[irq] & 0x0Cu) == 0x0Cu) || (irq >= 9u && irq <= 11u));
        ioapic_set_redir(gsi, static_cast<uint8_t>(0x20u + irq), false, level_low);
        return true;
    }
    if (irq >= 16u) return false;
    if (irq < 8) {
        outb(kPic1Data, static_cast<uint8_t>(inb(kPic1Data) & ~(1u << irq)));
    } else {
        outb(kPic1Data, static_cast<uint8_t>(inb(kPic1Data) & ~(1u << 2)));
        outb(kPic2Data, static_cast<uint8_t>(inb(kPic2Data) & ~(1u << (irq - 8))));
    }
    return true;
}

struct [[gnu::packed]] MultibootInfo {
    uint32_t flags, mem_lower, mem_upper, boot_device, cmdline;
    uint32_t mods_count, mods_addr, syms[4], mmap_length, mmap_addr;
    uint32_t drives_length, drives_addr, config_table, boot_loader_name, apm_table;
    uint32_t vbe_control_info, vbe_mode_info;
    uint16_t vbe_mode, vbe_interface_seg, vbe_interface_off, vbe_interface_len;
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch, framebuffer_width, framebuffer_height;
    uint8_t  framebuffer_bpp, framebuffer_type;
};

struct [[gnu::packed]] VbeModeInfo {
    uint16_t attributes;
    uint8_t  win_a, win_b;
    uint16_t granularity, win_size, seg_a, seg_b;
    uint32_t win_func_ptr;
    uint16_t pitch;
    uint16_t width, height;
    uint8_t  w_char, y_char, planes, bpp, banks;
    uint8_t  memory_model, bank_size, image_pages, reserved0;
    uint8_t  red_mask, red_pos, green_mask, green_pos, blue_mask, blue_pos;
    uint8_t  rsvd_mask, rsvd_pos, direct_color_attrs;
    uint32_t phys_base_ptr;
    uint32_t offscreen_mem_off;
    uint16_t offscreen_mem_size;
    uint16_t lin_pitch;
};

uint64_t g_vbe_fb_phys = 0;
uint32_t g_vbe_fb_w = 0;
uint32_t g_vbe_fb_h = 0;
uint32_t g_vbe_fb_pitch = 0;
uint32_t g_vbe_fb_bpp = 0;
char g_cmdline[256]{};

struct [[gnu::packed]] MultibootMmapEntry {
    uint32_t size;
    uint64_t addr;
    uint64_t len;
    uint32_t type;
};

uint64_t g_mem_beyond_window = 0;

void discover_multiboot_memory(uint32_t magic, uint32_t mb_addr) {
    g_mem_region_count = 0;
    const uint64_t reserved_end = 0x00800000ULL;

    if (magic == 0x2BADB002U && mb_addr != 0) {
        const auto* mb = reinterpret_cast<const MultibootInfo*>(mb_addr);
        if ((mb->flags & (1u << 6)) != 0 && mb->mmap_addr != 0 && mb->mmap_length > 0) {
            uint32_t off = 0;
            while (off < mb->mmap_length && g_mem_region_count < hal::kMaxMemRegions) {
                const auto* e = reinterpret_cast<const MultibootMmapEntry*>(mb->mmap_addr + off);
                if (e->type == 1 && e->len > 0) {
                    uint64_t end = e->addr + e->len;
                    if (end > kUserVirtBase) {
                        g_mem_beyond_window += end - (e->addr > kUserVirtBase ? e->addr : kUserVirtBase);
                        end = kUserVirtBase; // Clamp to 256 MiB Ring-0 identity window
                    }
                    if (end > reserved_end) {
                        uint64_t base = e->addr < reserved_end ? reserved_end : e->addr;
                        g_mem_regions[g_mem_region_count++] = hal::MemRegion{
                            .base = base,
                            .size = end - base,
                            .kind = hal::kMemUsable,
                            .reserved = 0,
                        };
                    }
                }
                off += e->size + sizeof(e->size);
            }
        }
        if ((mb->flags & (1u << 2)) != 0 && mb->cmdline != 0 && mb->cmdline < 0x00800000u) {
            const auto* src = reinterpret_cast<const char*>(mb->cmdline);
            size_t i = 0;
            while (i + 1 < sizeof(g_cmdline) && src[i] != '\0') {
                g_cmdline[i] = src[i];
                ++i;
            }
            g_cmdline[i] = '\0';
        }
        if ((mb->flags & (1u << 12)) != 0 && mb->framebuffer_type == 1u &&
            mb->framebuffer_addr != 0 && mb->framebuffer_addr < 0x100000000ULL &&
            mb->framebuffer_bpp == 32u && mb->framebuffer_width > 0 && mb->framebuffer_height > 0 &&
            mb->framebuffer_pitch >= mb->framebuffer_width * 4u) {
            g_vbe_fb_phys  = mb->framebuffer_addr;
            g_vbe_fb_w     = mb->framebuffer_width;
            g_vbe_fb_h     = mb->framebuffer_height;
            g_vbe_fb_pitch = mb->framebuffer_pitch;
            g_vbe_fb_bpp   = mb->framebuffer_bpp;
        } else if ((mb->flags & (1u << 11)) != 0 && mb->vbe_mode_info != 0) {
            const auto* vmi = reinterpret_cast<const VbeModeInfo*>(mb->vbe_mode_info);
            const uint32_t pitch = (vmi->lin_pitch != 0) ? vmi->lin_pitch : vmi->pitch;
            if ((vmi->attributes & 0x80u) != 0 && vmi->bpp == 32u && vmi->phys_base_ptr != 0 &&
                vmi->width > 0 && vmi->height > 0 && pitch >= static_cast<uint32_t>(vmi->width) * 4u) {
                g_vbe_fb_phys  = static_cast<uint64_t>(vmi->phys_base_ptr);
                g_vbe_fb_w     = vmi->width;
                g_vbe_fb_h     = vmi->height;
                g_vbe_fb_pitch = pitch;
                g_vbe_fb_bpp   = vmi->bpp;
            }
        }
    }

    if (g_mem_region_count == 0) {
        g_mem_regions[g_mem_region_count++] = hal::MemRegion{
            .base = reserved_end,
            .size = 64 * 1024 * 1024,
            .kind = hal::kMemUsable,
            .reserved = 0,
        };
    }
}

hal::AspaceId g_loaded_aspace[hal::kMaxCpus] = {
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
};
const hal::KernelCallbacks* g_callbacks = nullptr;
constexpr size_t kApicPdeIdx = 0xFEC00000u >> 22; // PDE 1019: [0xFEC00000..0xFEFFFFFF] (IOAPIC + LAPIC)
constexpr size_t kEcamPdeIdx = kEcamWinVa >> 22;
bool g_pat_wc = false;

// IA32_PAT: power-on layout (WB, WT, UC-, UC) x2 with entry 1 changed to WC; same value on every CPU.
void init_pat() {
    uint32_t eax = 1, ebx = 0, ecx = 0, edx = 0;
    asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if ((edx & (1u << 16)) == 0) return;
    asm volatile("wrmsr" : : "c"(0x277u), "a"(0x00070106u), "d"(0x00070406u));
    asm volatile("wbinvd" ::: "memory");
    g_pat_wc = true;
}

void init_paging_pse() {
    constexpr uint32_t kPdePresent = 1u << 0;
    constexpr uint32_t kPdeRw      = 1u << 1;
    constexpr uint32_t kPdePcd     = 1u << 4;
    constexpr uint32_t kPdePs4M    = 1u << 7;
    constexpr uint32_t kPdeGlobal  = 1u << 8;

    // Probe CPUID.01H:EDX[13] (PGE) so kernel 4 MiB pages stay pinned across CR3 switches.
    uint32_t eax = 1, ebx = 0, ecx = 0, edx = 0;
    asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    const bool has_pge = (edx & (1u << 13)) != 0;
    const uint32_t gbit = has_pge ? kPdeGlobal : 0u;

    // Identity-map [0, 256 MiB) as Ring-0-only 4 MiB PSE+Global pages (covers kernel + all PMM RAM).
    for (uint32_t i = 0; i < 64; ++i) {
        g_kern_pd[i] = (i * 0x00400000u) | kPdePresent | kPdeRw | kPdePs4M | gbit;
    }
    // Map [0xFEC00000, 0xFF000000) uncacheable (PCD) for IOAPIC (0xFEC00000) & LAPIC (0xFEE00000).
    g_kern_pd[kApicPdeIdx] = 0xFEC00000u | kPdePresent | kPdeRw | kPdePcd | kPdePs4M | gbit;

    const uint32_t pd_phys = reinterpret_cast<uint32_t>(&g_kern_pd[0]);
    uint32_t cr4_bits = has_pge ? 0x00000090u : 0x00000010u; // PSE | (PGE)
    uint32_t max_leaf = 0, lb = 0, lc = 0, ld = 0;
    asm volatile("cpuid" : "+a"(max_leaf), "=b"(lb), "=c"(lc), "=d"(ld));
    if (max_leaf >= 7u) {
        uint32_t a7 = 7u, b7 = 0, c7 = 0, d7 = 0;
        asm volatile("cpuid" : "+a"(a7), "=b"(b7), "+c"(c7), "=d"(d7));
        if (b7 & (1u << 7))  cr4_bits |= (1u << 20); // SMEP
        if (b7 & (1u << 20)) cr4_bits |= (1u << 21); // SMAP
    }
    g_bsp_cr4_bits = cr4_bits;
    asm volatile(
        "mov %0, %%cr3\n"
        "mov %%cr4, %%eax\n"
        "or %1, %%eax\n"
        "mov %%eax, %%cr4\n"
        "mov %%cr0, %%eax\n"
        "and $0xFFFFFFF3, %%eax\n"
        "or $0x80010022, %%eax\n"
        "mov %%eax, %%cr0\n"
        "fninit\n"
        : : "r"(pd_phys), "r"(cr4_bits) : "eax", "memory");
    g_loaded_aspace[0] = 0;
    init_pat();
}

hal::AspaceId aspace_create() {
    if (!g_callbacks || !g_callbacks->alloc_pt_page) return hal::kInvalidAspace;
    size_t slot = kMaxAspaces;
    for (size_t i = 0; i < kMaxAspaces; ++i) {
        if (!__atomic_test_and_set(&g_aspace_used[i], __ATOMIC_ACQUIRE)) { slot = i; break; }
    }
    if (slot == kMaxAspaces) return hal::kInvalidAspace;
    const hal::PhysAddr pd_pa = g_callbacks->alloc_pt_page();
    if (pd_pa == 0 || pd_pa >= kUserVirtBase) {
        __atomic_clear(&g_aspace_used[slot], __ATOMIC_RELEASE);
        return hal::kInvalidAspace;
    }
    auto* pd = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(pd_pa));
    for (size_t i = 0; i < 64; ++i) pd[i] = g_kern_pd[i];
    for (size_t i = 64; i < 1024; ++i) pd[i] = 0;
    pd[kApicPdeIdx] = g_kern_pd[kApicPdeIdx];
    g_aspace_pd[slot] = pd;
    g_aspace_io_allowed[slot] = false;
    return static_cast<hal::AspaceId>(slot + 1);
}

void aspace_destroy(hal::AspaceId aspace) {
    if (aspace == 0 || aspace > kMaxAspaces) return;
    const size_t slot = aspace - 1;
    const uint32_t cpu = current_cpu_id();
    crumb(cpu, kCrumbDestroy, aspace, reinterpret_cast<uint32_t>(g_aspace_pd[slot]));
    if (g_loaded_aspace[cpu] == aspace) {
        g_loaded_aspace[cpu] = 0;
        const uint32_t cr3 = reinterpret_cast<uint32_t>(&g_kern_pd[0]);
        asm volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
    }
    uint32_t* pd = g_aspace_pd[slot];
    if (pd) {
        if (g_callbacks && g_callbacks->free_pt_page) {
            for (size_t i = 64; i < 1024; ++i) {
                if (i == kApicPdeIdx || i == kEcamPdeIdx) continue;
                if ((pd[i] & 1u) != 0u) {
                    g_callbacks->free_pt_page(static_cast<hal::PhysAddr>(pd[i] & ~0xFFFu));
                    pd[i] = 0;
                }
            }
            g_callbacks->free_pt_page(static_cast<hal::PhysAddr>(reinterpret_cast<uintptr_t>(pd)));
        }
        g_aspace_pd[slot] = nullptr;
    }
    g_aspace_io_allowed[slot] = false;
    __atomic_clear(&g_aspace_used[slot], __ATOMIC_RELEASE);
}

bool aspace_map_page(hal::AspaceId aspace, hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    if (aspace == 0 || aspace > kMaxAspaces) return false;
    if ((va & 0xFFF) != 0 || (pa & 0xFFF) != 0 || pa >= 0x100000000ULL) return false;
    if (va < kUserVirtBase || va >= kDevVirtBase + kDevVirtSize) return false;

    const size_t slot = aspace - 1;
    uint32_t* pd = g_aspace_pd[slot];
    if (!pd) return false;

    const size_t pd_idx = static_cast<size_t>(va >> 22);
    const size_t pt_idx = static_cast<size_t>((va >> 12) & 0x3FFu);
    uint32_t* pt = nullptr;
    if ((pd[pd_idx] & 1u) != 0u) {
        pt = reinterpret_cast<uint32_t*>(pd[pd_idx] & ~0xFFFu);
    } else {
        if (flags == 0) return true;
        if (!g_callbacks || !g_callbacks->alloc_pt_page) return false;
        const hal::PhysAddr pt_pa = g_callbacks->alloc_pt_page();
        if (pt_pa == 0 || pt_pa >= kUserVirtBase) return false;
        pt = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(pt_pa));
        for (size_t i = 0; i < 1024; ++i) pt[i] = 0;
        pd[pd_idx] = static_cast<uint32_t>(pt_pa) | (1u << 0) | (1u << 1) | (1u << 2);
    }

    if (flags == 0) {
        pt[pt_idx] = 0;
        if (g_loaded_aspace[current_cpu_id()] == aspace) {
            asm volatile("invlpg (%0)" : : "r"(va) : "memory");
        }
        return true;
    }

    uint32_t pte = static_cast<uint32_t>(pa) | (1u << 0) | (1u << 2); // Present | User
    if (flags & hal::kMapWrite) pte |= (1u << 1);
    if (flags & hal::kMapDevice) {
        // PAT index 1 (PWT) is WC after init_pat(); without PAT fall back to PCD (UC-).
        pte |= ((flags & hal::kMapWriteCombine) && g_pat_wc) ? (1u << 3) : (1u << 4);
    }

    pt[pt_idx] = pte;
    if (g_loaded_aspace[current_cpu_id()] == aspace) {
        asm volatile("invlpg (%0)" : : "r"(va) : "memory");
    }
    return true;
}

bool aspace_query_page(hal::AspaceId aspace, hal::VirtAddr va, hal::PhysAddr* out_pa, uint32_t* out_flags) {
    if (aspace == 0 || aspace > kMaxAspaces || (va & 0xFFF) != 0) return false;
    if (va < kUserVirtBase || va >= kDevVirtBase + kDevVirtSize) return false;
    const uint32_t* pd = g_aspace_pd[aspace - 1];
    if (!pd) return false;
    const uint32_t pde = pd[va >> 22];
    if ((pde & 1u) == 0u) return false;
    const auto* pt = reinterpret_cast<const uint32_t*>(pde & ~0xFFFu);
    const uint32_t pte = pt[(va >> 12) & 0x3FFu];
    if ((pte & 1u) == 0u) return false;
    if (out_pa) *out_pa = static_cast<hal::PhysAddr>(pte & ~0xFFFu);
    if (out_flags) {
        uint32_t f = hal::kMapRead | hal::kMapExec;
        if (pte & (1u << 1)) f |= hal::kMapWrite;
        if (pte & (1u << 4)) f |= hal::kMapDevice;
        if (pte & (1u << 3)) f |= hal::kMapDevice | hal::kMapWriteCombine;
        *out_flags = f;
    }
    return true;
}

void aspace_switch(hal::AspaceId aspace) {
    const uint32_t cpu = current_cpu_id();
    if (g_loaded_aspace[cpu] == aspace) return;
    g_loaded_aspace[cpu] = aspace;
    uint32_t cr3 = reinterpret_cast<uint32_t>(&g_kern_pd[0]);
    if (aspace > 0 && aspace <= kMaxAspaces && g_aspace_pd[aspace - 1] != nullptr) {
        cr3 = reinterpret_cast<uint32_t>(g_aspace_pd[aspace - 1]);
    }
    crumb(cpu, kCrumbSwitch, aspace, cr3);
    asm volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
}

inline void fast_copy(void* dst, const void* src, size_t len) {
    using u32_u = uint32_t __attribute__((aligned(1), may_alias));
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    while (len >= 4) {
        *reinterpret_cast<u32_u*>(d) = *reinterpret_cast<const u32_u*>(s);
        d += 4;
        s += 4;
        len -= 4;
    }
    while (len-- > 0) *d++ = *s++;
}

inline void fast_zero(void* dst, size_t len) {
    using u32_u = uint32_t __attribute__((aligned(1), may_alias));
    auto* d = static_cast<uint8_t*>(dst);
    while (len >= 4) {
        *reinterpret_cast<u32_u*>(d) = 0;
        d += 4;
        len -= 4;
    }
    while (len-- > 0) *d++ = 0;
}

void phys_write(hal::PhysAddr pa, const void* src, size_t len) {
    fast_copy(reinterpret_cast<void*>(static_cast<uintptr_t>(pa)), src, len);
}

void phys_zero(hal::PhysAddr pa, size_t len) {
    fast_zero(reinterpret_cast<void*>(static_cast<uintptr_t>(pa)), len);
}

struct [[gnu::packed]] IdtEntry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  zero;
    uint8_t  type_attr;
    uint16_t offset_high;
};

IdtEntry g_idt[256];
DescriptorPtr g_idt_ptr{};

void set_idt_gate(uint8_t vec, void (*handler)(), uint8_t type_attr) {
    const uint32_t addr = reinterpret_cast<uint32_t>(handler);
    g_idt[vec].offset_low  = static_cast<uint16_t>(addr & 0xFFFF);
    g_idt[vec].selector    = 0x08;
    g_idt[vec].zero        = 0;
    g_idt[vec].type_attr   = type_attr;
    g_idt[vec].offset_high = static_cast<uint16_t>((addr >> 16) & 0xFFFF);
}

void init_idt_and_pic() {
    for (uint16_t i = 0; i < 32; ++i) set_idt_gate(static_cast<uint8_t>(i), hal_exc_default_entry, 0x8E);
    g_idt[8] = IdtEntry{0, static_cast<uint16_t>(kDfTssIdx * 8u), 0, 0x85, 0}; // task gate
    set_idt_gate(10, hal_exc_err_entry, 0x8E);
    set_idt_gate(11, hal_exc_err_entry, 0x8E);
    set_idt_gate(12, hal_exc_err_entry, 0x8E);
    set_idt_gate(13, hal_exc_gp_entry, 0x8E);
    set_idt_gate(14, hal_exc_pf_entry, 0x8E);
    set_idt_gate(17, hal_exc_err_entry, 0x8E);
    set_idt_gate(21, hal_exc_err_entry, 0x8E);
    void (*const irq_entries[24])() = {
        hal_irq0_entry, hal_irq1_entry, hal_irq2_entry, hal_irq3_entry,
        hal_irq4_entry, hal_irq5_entry, hal_irq6_entry, hal_irq7_entry,
        hal_irq8_entry, hal_irq9_entry, hal_irq10_entry, hal_irq11_entry,
        hal_irq12_entry, hal_irq13_entry, hal_irq14_entry, hal_irq15_entry,
        hal_irq16_entry, hal_irq17_entry, hal_irq18_entry, hal_irq19_entry,
        hal_irq20_entry, hal_irq21_entry, hal_irq22_entry, hal_irq23_entry,
    };
    for (uint8_t i = 0; i < 24; ++i) set_idt_gate(static_cast<uint8_t>(0x20 + i), irq_entries[i], 0x8E);
    void (*const msi_entries[32])() = {
        hal_irq32_entry, hal_irq33_entry, hal_irq34_entry, hal_irq35_entry,
        hal_irq36_entry, hal_irq37_entry, hal_irq38_entry, hal_irq39_entry,
        hal_irq40_entry, hal_irq41_entry, hal_irq42_entry, hal_irq43_entry,
        hal_irq44_entry, hal_irq45_entry, hal_irq46_entry, hal_irq47_entry,
        hal_irq48_entry, hal_irq49_entry, hal_irq50_entry, hal_irq51_entry,
        hal_irq52_entry, hal_irq53_entry, hal_irq54_entry, hal_irq55_entry,
        hal_irq56_entry, hal_irq57_entry, hal_irq58_entry, hal_irq59_entry,
        hal_irq60_entry, hal_irq61_entry, hal_irq62_entry, hal_irq63_entry,
    };
    for (uint8_t i = 0; i < 32; ++i) set_idt_gate(static_cast<uint8_t>(0x40 + i), msi_entries[i], 0x8E);
    set_idt_gate(0x80, hal_syscall_entry, 0xEE);
    set_idt_gate(0xF0, hal_ipi_entry, 0x8E);
    set_idt_gate(0xF1, hal_lapic_timer_entry, 0x8E);
    set_idt_gate(0xFF, hal_spurious_entry, 0x8E);

    g_idt_ptr.limit = sizeof(g_idt) - 1;
    g_idt_ptr.base = reinterpret_cast<uint32_t>(&g_idt[0]);
    asm volatile("lidt %0" : : "m"(g_idt_ptr));

    outb(kPic1Cmd, 0x11); io_wait();
    outb(kPic2Cmd, 0x11); io_wait();
    outb(kPic1Data, 0x20); io_wait();
    outb(kPic2Data, 0x28); io_wait();
    outb(kPic1Data, 0x04); io_wait();
    outb(kPic2Data, 0x02); io_wait();
    outb(kPic1Data, 0x01); io_wait();
    outb(kPic2Data, 0x01); io_wait();
    outb(kPic1Data, 0xFE);
    outb(kPic2Data, 0xFF);
}

uint64_t g_pit_ticks = 0;
uint32_t g_pit_armed_delta = 0;

void init_hpet() {
    if (g_acpi.hpet_base >= 0xFEC00000ULL && g_acpi.hpet_base <= 0xFEFFF000ULL) {
        (void)hal::hpet_init(g_acpi.hpet_base, g_hpet);
    }
}

uint64_t timer_now() {
    if (g_hpet.active) return hal::hpet_read_counter(g_hpet);
    return g_pit_ticks;
}

void timer_set_next(uint64_t deadline_ticks) {
    if (current_cpu_id() != 0 && g_lapic_base != 0) {
        lapic_w32(0x3E0u, 0x03u);       // Divide by 16
        lapic_w32(0x320u, 0x000000F1u); // LVT Timer: one-shot, unmasked, vector 0xF1
        lapic_w32(0x380u, 100000u);     // Initial count (~10ms on QEMU LAPIC)
        return;
    }
    uint32_t pit_delta = 1u;
    if (g_hpet.active) {
        const uint64_t now = hal::hpet_read_counter(g_hpet);
        const uint64_t delta = (deadline_ticks > now) ? (deadline_ticks - now) : 1ULL;
        pit_delta = hal::hpet_delta_to_pit(delta, g_hpet);
    } else {
        uint64_t delta = (deadline_ticks > g_pit_ticks) ? (deadline_ticks - g_pit_ticks) : 1ULL;
        if (delta > 65535ULL) delta = 65535ULL;
        pit_delta = static_cast<uint32_t>(delta);
    }
    g_pit_armed_delta = pit_delta;
    outb(kPitCmd, 0x30);
    outb(kPitCh0, static_cast<uint8_t>(pit_delta & 0xFFu));
    outb(kPitCh0, static_cast<uint8_t>((pit_delta >> 8) & 0xFFu));
}

uint8_t cmos_read(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}

uint64_t rtc_read_epoch() {
    // MC146818 PC CMOS RTC via I/O ports 0x70/0x71.
    while ((cmos_read(0x0A) & 0x80u) != 0) {}
    uint8_t sec   = cmos_read(0x00), min   = cmos_read(0x02), hour  = cmos_read(0x04);
    uint8_t day   = cmos_read(0x07), month = cmos_read(0x08), year  = cmos_read(0x09);
    const uint8_t reg_b = cmos_read(0x0B);
    if ((reg_b & 0x04u) == 0) {
        sec   = hal::bcd_to_bin(sec);
        min   = hal::bcd_to_bin(min);
        hour  = hal::bcd_to_bin(hour & 0x7Fu);
        day   = hal::bcd_to_bin(day);
        month = hal::bcd_to_bin(month);
        year  = hal::bcd_to_bin(year);
    }
    return hal::ymd_to_epoch(2000u + year, month, day, hour, min, sec);
}

void register_callbacks(const hal::KernelCallbacks* callbacks) { g_callbacks = callbacks; }

bool user_range_valid(hal::VirtAddr addr, size_t len) {
    const uintptr_t end = kUserVirtBase + kUserVirtSize;
    return addr >= kUserVirtBase && addr <= end && len <= end - addr;
}

bool translate_user_page(hal::VirtAddr va, bool write, hal::PhysAddr* out_pa) {
    constexpr hal::PhysAddr kKernelIdentityLimit = kUserVirtBase; // 256 MiB Ring-0 identity window
    const hal::AspaceId loaded = g_loaded_aspace[current_cpu_id()];
    if (loaded == 0 || loaded > kMaxAspaces || !g_aspace_pd[loaded - 1]) return false;
    if (va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;
    const uint32_t pde = g_aspace_pd[loaded - 1][va >> 22];
    if ((pde & ((1u << 0) | (1u << 2))) != ((1u << 0) | (1u << 2))) return false;
    const auto* pt = reinterpret_cast<const uint32_t*>(pde & ~0xFFFu);
    const uint32_t pte = pt[(va >> 12) & 0x3FFu];
    if ((pte & ((1u << 0) | (1u << 2))) != ((1u << 0) | (1u << 2))) return false;
    if ((pte & ((1u << 4) | (1u << 3))) != 0) return false; // Reject PCD/PWT (device MMIO) pages
    if (write && (pte & (1u << 1)) == 0) return false;
    const hal::PhysAddr pa = (pte & ~0xFFFu) | (va & 0xFFFu);
    if (pa >= kKernelIdentityLimit) return false;
    *out_pa = pa;
    return true;
}

bool copy_from_user(void* dst, hal::VirtAddr src_user, size_t len) {
    if (!user_range_valid(src_user, len)) return false;
    auto* d = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < len) {
        const hal::VirtAddr va = src_user + done;
        hal::PhysAddr pa = 0;
        if (!translate_user_page(va, false, &pa)) return false;
        size_t chunk = 4096u - static_cast<size_t>(va & 0xFFFu);
        if (chunk > len - done) chunk = len - done;
        fast_copy(d + done, reinterpret_cast<const void*>(static_cast<uintptr_t>(pa)), chunk);
        done += chunk;
    }
    return true;
}

bool copy_to_user(hal::VirtAddr dst_user, const void* src, size_t len) {
    if (!user_range_valid(dst_user, len)) return false;
    const auto* s = static_cast<const uint8_t*>(src);
    size_t done = 0;
    while (done < len) {
        const hal::VirtAddr va = dst_user + done;
        hal::PhysAddr pa = 0;
        if (!translate_user_page(va, true, &pa)) return false;
        size_t chunk = 4096u - static_cast<size_t>(va & 0xFFFu);
        if (chunk > len - done) chunk = len - done;
        fast_copy(reinterpret_cast<void*>(static_cast<uintptr_t>(pa)), s + done, chunk);
        done += chunk;
    }
    return true;
}

struct TrapFrame {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;
    uint32_t vector, error_code;
    uint32_t eip, cs, eflags, user_esp, user_ss;
};

static_assert(sizeof(TrapFrame) == 76, "TrapFrame size must match hal_resume_user_frame_asm");
static_assert(sizeof(TrapFrame) <= sizeof(hal::TaskContext), "TaskContext too small");
TrapFrame* g_current_task[hal::kMaxCpus]{};
hal::TaskContext* g_current_ctx[hal::kMaxCpus]{};
hal::AspaceId g_current_aspace[hal::kMaxCpus] = {
    hal::kInvalidAspace, hal::kInvalidAspace, hal::kInvalidAspace, hal::kInvalidAspace,
    hal::kInvalidAspace, hal::kInvalidAspace, hal::kInvalidAspace, hal::kInvalidAspace,
};

// Saved user registers in report order for kernel fault logs.
constexpr hal::RegDesc kCtxRegs[] = {
    {"eip", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, eip)), 4, hal::RegRole::kPc},
    {"esp", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, user_esp)), 4, hal::RegRole::kSp},
    {"ebp", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, ebp)), 4, hal::RegRole::kFp},
    {"eax", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, eax)), 4, hal::RegRole::kGp},
    {"ebx", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, ebx)), 4, hal::RegRole::kGp},
    {"ecx", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, ecx)), 4, hal::RegRole::kGp},
    {"edx", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, edx)), 4, hal::RegRole::kGp},
    {"esi", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, esi)), 4, hal::RegRole::kGp},
    {"edi", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, edi)), 4, hal::RegRole::kGp},
    {"eflags", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, eflags)), 4, hal::RegRole::kStatus},
    {"err", static_cast<uint16_t>(__builtin_offsetof(TrapFrame, error_code)), 4, hal::RegRole::kStatus},
};
bool ctx_reg(const hal::TaskContext* ctx, uint32_t idx, hal::CtxReg& out) {
    return hal::ctx_reg_from_table(kCtxRegs, sizeof(kCtxRegs) / sizeof(kCtxRegs[0]), ctx, idx, out);
}

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame*>(ctx->storage);
    auto* bytes = reinterpret_cast<uint8_t*>(f);
    for (size_t i = 0; i < sizeof(TrapFrame); ++i) bytes[i] = 0;
    ctx->fpu_valid = 0;
    uint32_t stack_frame[2] = {0, static_cast<uint32_t>(arg0)};
    const uint32_t sp = static_cast<uint32_t>(user_sp) - sizeof(stack_frame);
    copy_to_user(sp, stack_frame, sizeof(stack_frame));

    f->gs = 0x23; f->fs = 0x23; f->es = 0x23; f->ds = 0x23;
    f->eip = static_cast<uint32_t>(entry);
    f->cs = 0x1B;
    f->eflags = 0x00000202;
    f->user_esp = sp;
    f->user_ss = 0x23;
}

hal::Word ctx_get_retval(const hal::TaskContext* ctx) {
    return reinterpret_cast<const TrapFrame*>(ctx)->eax;
}

void ctx_set_retval(hal::TaskContext* ctx, hal::Word value) {
    reinterpret_cast<TrapFrame*>(ctx)->eax = value;
}

void task_grant_io(hal::TaskContext* /*ctx*/) {
    // H7: keep IOPL=0 (no cli/sti or PCI 0xCF8/0xCF9); grant device ports via TSS I/O bitmap.
    const uint32_t cpu = current_cpu_id();
    const hal::AspaceId as = g_current_aspace[cpu];
    if (as > 0 && as <= kMaxAspaces) {
        g_aspace_io_allowed[as - 1] = true;
        tss_set_io_bitmap(cpu, true);
    }
}

void task_set_current(hal::TaskContext* ctx, hal::AspaceId aspace) {
    const uint32_t cpu = current_cpu_id();
    if (g_current_ctx[cpu] && g_current_ctx[cpu] != ctx) {
        asm volatile("fnsave %0" : "=m"(*g_current_ctx[cpu]->fpu) :: "memory");
        g_current_ctx[cpu]->fpu_valid = 1;
    }
    if (!ctx) {
        g_current_ctx[cpu] = nullptr;
        g_current_task[cpu] = nullptr;
        g_current_aspace[cpu] = hal::kInvalidAspace;
        aspace_switch(hal::kInvalidAspace);
        tss_set_io_bitmap(cpu, false);
        return;
    }
    if (ctx != g_current_ctx[cpu]) {
        if (ctx->fpu_valid) {
            asm volatile("frstor %0" : : "m"(*ctx->fpu) : "memory");
        } else {
            asm volatile("fninit" ::: "memory");
        }
    }
    g_current_ctx[cpu] = ctx;
    g_current_task[cpu] = reinterpret_cast<TrapFrame*>(ctx->storage);
    g_current_aspace[cpu] = aspace;
    aspace_switch(aspace);
    const bool io_ok = (aspace > 0 && aspace <= kMaxAspaces) ? g_aspace_io_allowed[aspace - 1] : false;
    tss_set_io_bitmap(cpu, io_ok);
}

[[noreturn]] void task_run_current() {
    const uint32_t cpu = current_cpu_id();
    aspace_switch(g_current_aspace[cpu]);
    hal_resume_user_frame_asm(g_current_task[cpu], g_tss[cpu].esp0);
}

uint32_t cpu_to_apic_id(hal::CpuId cpu) {
    if (g_acpi.cpu_count > 0 && cpu < g_acpi.cpu_count) return g_acpi.apic_ids[cpu];
    return cpu;
}

bool cpu_start(hal::CpuId cpu, void (*entry)(hal::CpuId)) {
    if (g_lapic_base == 0 || cpu == 0 || cpu >= hal::kMaxCpus || cpu >= g_acpi.cpu_count) return false;
    const size_t tlen = static_cast<size_t>(hal_ap_trampoline_end - hal_ap_trampoline_start);
    fast_copy(reinterpret_cast<void*>(0x8000u), hal_ap_trampoline_start, tlen);
    *reinterpret_cast<volatile uint32_t*>(0x8F00u) = reinterpret_cast<uint32_t>(&g_kern_pd[0]);
    *reinterpret_cast<volatile uint32_t*>(0x8F04u) = g_bsp_cr4_bits;
    *reinterpret_cast<volatile uint32_t*>(0x8F08u) = reinterpret_cast<uint32_t>(&g_ap_boot_stack[cpu][sizeof(g_ap_boot_stack[cpu])]);
    *reinterpret_cast<volatile uint32_t*>(0x8F0Cu) = reinterpret_cast<uint32_t>(&hal_secondary_main);
    *reinterpret_cast<volatile uint32_t*>(0x8F10u) = reinterpret_cast<uint32_t>(entry);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    const uint32_t apic_id = cpu_to_apic_id(cpu);
    lapic_w32(0x310u, apic_id << 24);
    lapic_w32(0x300u, 0x00004500u); // INIT IPI
    for (int d = 0; d < 20000; ++d) io_wait();
    for (int s = 0; s < 2; ++s) {
        lapic_w32(0x310u, apic_id << 24);
        lapic_w32(0x300u, 0x00004608u); // SIPI -> vector 0x08 (0x8000)
        for (int d = 0; d < 5000; ++d) io_wait();
    }
    return true;
}

void ipi_send(hal::CpuId cpu) {
    if (g_lapic_base == 0 || cpu >= hal::kMaxCpus) return;
    const uint32_t apic_id = cpu_to_apic_id(cpu);
    for (uint32_t spin = 0; spin < 100000u && (lapic_r32(0x300u) & (1u << 12)) != 0u; ++spin) {}
    lapic_w32(0x310u, apic_id << 24);
    lapic_w32(0x300u, 0x000040F0u); // Fixed IPI vector 0xF0
}

[[noreturn]] void halt() { for (;;) asm volatile("cli; hlt"); }
[[noreturn]] void cpu_idle() {
    asm volatile("sti");
    for (;;) asm volatile("hlt");
}

void wait_for_interrupt() {
    // STI defers interrupt delivery until HLT has executed.
    asm volatile("sti; hlt; cli" ::: "memory");
}

[[noreturn]] void shutdown() {
    crumbs_clear();
    if (g_acpi.pm1a_cnt != 0) {
        const uint16_t typa = g_acpi.s5_valid ? g_acpi.s5_typa : 5u;
        outw(g_acpi.pm1a_cnt, static_cast<uint16_t>((typa << 10) | (1u << 13)));
        if (g_acpi.pm1b_cnt != 0) {
            const uint16_t typb = g_acpi.s5_valid ? g_acpi.s5_typb : 5u;
            outw(g_acpi.pm1b_cnt, static_cast<uint16_t>((typb << 10) | (1u << 13)));
        }
    }
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    halt();
}

[[noreturn]] void reboot() {
    asm volatile("cli");
    crumbs_clear();
    if (g_acpi.reset_supported && g_acpi.reset_addr != 0) {
        if (g_acpi.reset_space == 1u && g_acpi.reset_addr < 0x10000ULL) {
            outb(static_cast<uint16_t>(g_acpi.reset_addr), g_acpi.reset_value);
        } else if (g_acpi.reset_space == 0u && g_acpi.reset_addr < 0x10000000ULL) {
            *reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(g_acpi.reset_addr)) = g_acpi.reset_value;
        }
    }
    outb(0xCF9, 0x02);
    outb(0xCF9, 0x06);
    for (int i = 0; i < 10000; ++i) {
        if ((inb(0x64) & 0x02u) == 0u) break;
    }
    outb(0x64, 0xFE);
    struct { uint16_t lim; uint32_t base; } __attribute__((packed)) null_idtr{0, 0};
    asm volatile("lidt %0; int3" : : "m"(null_idtr));
    halt();
}

inline void outl(uint16_t port, uint32_t value) {
    asm volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

inline uint32_t inl(uint16_t port) {
    uint32_t value = 0;
    asm volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

// ECAM is reached through a 4 MiB PSE window (PDE 1018) of the live page directory, re-pointed per access.
uint32_t g_ecam_lock = 0;

volatile uint32_t* ecam_map(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset) {
    const uint64_t base = g_acpi.ecam_base;
    if (base == 0 || bus < g_acpi.ecam_start_bus || bus > g_acpi.ecam_end_bus) return nullptr;
    const uint64_t pa = base + ((static_cast<uint64_t>(bus) << 20) | (static_cast<uint64_t>(slot & 0x1Fu) << 15) |
                                (static_cast<uint64_t>(func & 0x7u) << 12) | (offset & 0xFFCu));
    if (pa >= 0x100000000ULL) return nullptr;
    while (__atomic_exchange_n(&g_ecam_lock, 1u, __ATOMIC_ACQUIRE)) asm volatile("pause");
    uint32_t cr3 = 0;
    asm volatile("mov %%cr3, %0" : "=r"(cr3));
    auto* pd = reinterpret_cast<volatile uint32_t*>(cr3 & ~0xFFFu);
    pd[kEcamPdeIdx] = (static_cast<uint32_t>(pa) & ~0x3FFFFFu) | (1u << 0) | (1u << 1) | (1u << 4) | (1u << 7);
    const uintptr_t va = kEcamWinVa + (static_cast<uint32_t>(pa) & 0x3FFFFFu);
    asm volatile("invlpg (%0)" : : "r"(va) : "memory");
    return reinterpret_cast<volatile uint32_t*>(va);
}

void ecam_unmap() { __atomic_store_n(&g_ecam_lock, 0u, __ATOMIC_RELEASE); }

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset) {
    if (offset >= 0x1000u) return 0xFFFFFFFFu;
    if (offset >= 0x100u) {
        volatile uint32_t* r = ecam_map(bus, slot, func, offset);
        if (!r) return 0xFFFFFFFFu;
        const uint32_t v = *r;
        ecam_unmap();
        return v;
    }
    const uint32_t addr = (1u << 31) |
                          (static_cast<uint32_t>(bus) << 16) |
                          (static_cast<uint32_t>(slot) << 11) |
                          (static_cast<uint32_t>(func) << 8) |
                          (offset & 0xFCu);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset, uint32_t val) {
    if (offset >= 0x1000u) return;
    if (offset >= 0x100u) {
        if (volatile uint32_t* r = ecam_map(bus, slot, func, offset)) {
            *r = val;
            ecam_unmap();
        }
        return;
    }
    const uint32_t addr = (1u << 31) |
                          (static_cast<uint32_t>(bus) << 16) |
                          (static_cast<uint32_t>(slot) << 11) |
                          (static_cast<uint32_t>(func) << 8) |
                          (offset & 0xFCu);
    outl(0xCF8, addr);
    outl(0xCFC, val);
}

uint32_t pci_route_irq(uint8_t bus, uint8_t slot, uint8_t /*func*/, uint8_t pin, uint8_t legacy_irq) {
    uint8_t cur_bus = bus;
    uint8_t cur_slot = slot;
    uint8_t cur_pin = pin;
    // Swizzle INTx across PCI-to-PCI / PCIe bridges up to bus 0 before consulting ACPI _PRT.
    for (int hops = 0; cur_bus > 0u && cur_pin >= 1u && cur_pin <= 4u && hops < 4; ++hops) {
        bool found = false;
        for (uint8_t pb = 0; pb < cur_bus && !found; ++pb) {
            for (uint8_t ps = 0; ps < 32u && !found; ++ps) {
                const uint32_t id0 = pci_read32(pb, ps, 0, 0x00);
                if ((id0 & 0xFFFFu) == 0xFFFFu || (id0 & 0xFFFFu) == 0x0000u) continue;
                const uint8_t hdr0 = static_cast<uint8_t>((pci_read32(pb, ps, 0, 0x0C) >> 16) & 0xFFu);
                const uint8_t mf = ((hdr0 & 0x80u) != 0) ? 8u : 1u;
                for (uint8_t pf = 0; pf < mf; ++pf) {
                    const uint32_t id = (pf == 0) ? id0 : pci_read32(pb, ps, pf, 0x00);
                    if ((id & 0xFFFFu) == 0xFFFFu || (id & 0xFFFFu) == 0x0000u) continue;
                    const uint8_t ht = static_cast<uint8_t>((pci_read32(pb, ps, pf, 0x0C) >> 16) & 0x7Fu);
                    if (ht != 1u) continue;
                    const uint32_t bus_reg = pci_read32(pb, ps, pf, 0x18);
                    const uint8_t sec_bus = static_cast<uint8_t>((bus_reg >> 8) & 0xFFu);
                    if (sec_bus == cur_bus) {
                        cur_pin = static_cast<uint8_t>(((cur_pin - 1u + cur_slot) & 3u) + 1u);
                        cur_bus = pb;
                        cur_slot = ps;
                        found = true;
                        break;
                    }
                }
            }
        }
        if (!found) break;
    }
    if (cur_bus == 0u) {
        uint32_t gsi = 0;
        if (hal::acpi_lookup_pci_gsi(g_acpi, cur_slot, cur_pin, &gsi)) {
            if (g_use_ioapic ? (gsi < 24u) : (gsi < 16u)) {
                return gsi;
            }
        }
    }
    return legacy_irq;
}

uint32_t probe_virtio_pci_io(uint16_t target_device_id, uint32_t* out_irq) {
    if (out_irq) *out_irq = 0;
    for (uint8_t slot = 0; slot < 32; ++slot) {
        const uint32_t id = pci_read32(0, slot, 0, 0x00);
        const uint16_t vendor = static_cast<uint16_t>(id & 0xFFFFu);
        const uint16_t device = static_cast<uint16_t>((id >> 16) & 0xFFFFu);
        if (vendor == 0x1AF4u && device == target_device_id) {
            const uint32_t bar0 = pci_read32(0, slot, 0, 0x10);
            if ((bar0 & 1u) != 0) {
                const uint32_t cmd = pci_read32(0, slot, 0, 0x04);
                pci_write32(0, slot, 0, 0x04, (cmd | 0x05u) & ~(1u << 10)); // I/O Space + Bus Master + IRQ enable
                const uint32_t irq_line = pci_read32(0, slot, 0, 0x3C) & 0xFFu;
                if (out_irq && irq_line > 0 && irq_line < 16) *out_irq = irq_line;
                return bar0 & ~3u;
            }
        }
    }
    return 0;
}

} // namespace

extern "C" [[noreturn]] void hal_secondary_main(void (*entry)(hal::CpuId)) {
    hal_gdt_flush(reinterpret_cast<uint32_t>(&g_gdt_ptr));
    asm volatile("lidt %0" : : "m"(g_idt_ptr));
    init_lapic();
    const uint32_t cpu = current_cpu_id();
    g_loaded_aspace[cpu] = 0;
    const uint16_t tss_sel = static_cast<uint16_t>(0x28u + cpu * 8u);
    asm volatile("ltr %%ax" : : "a"(tss_sel));
    init_pat();
    entry(cpu);
    cpu_idle();
}

extern "C" void hal_trap_handler(TrapFrame* frame) {
    const uint32_t cpu = current_cpu_id();
    const bool from_user = (frame->cs & 3u) == 3u;
    if (frame->vector != 0xF1 && frame->vector != 0x20) crumb(cpu, kCrumbTrap, frame->vector | (from_user ? 0x100u : 0u), frame->eip);
    if (from_user && g_current_task[cpu]) *g_current_task[cpu] = *frame;
    TrapFrame* caller = from_user ? g_current_task[cpu] : nullptr;

    if (frame->vector == 0xF0) {
        lapic_eoi();
        if (g_callbacks && g_callbacks->on_ipi) g_callbacks->on_ipi(cpu);
        if (from_user && g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (frame->vector == 0xF1) {
        lapic_eoi();
        if (g_callbacks && g_callbacks->on_timer_tick) g_callbacks->on_timer_tick();
        if (from_user && g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (frame->vector == 0x20) {
        g_pit_ticks += g_pit_armed_delta;
        if (g_use_ioapic) lapic_eoi();
        else outb(kPic1Cmd, 0x20);
        if (g_callbacks && g_callbacks->on_timer_tick) g_callbacks->on_timer_tick();
        if (from_user && g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (frame->vector >= 0x21 && frame->vector <= 0x37) {
        const uint32_t irq = frame->vector - 0x20;
        if (g_use_ioapic) {
            const uint32_t gsi = (irq < 16u) ? g_acpi.iso_gsi[irq] : irq;
            const bool level_low = (irq >= 16u)
                ? true
                : (((g_acpi.iso_flags[irq] & 0x0Cu) == 0x0Cu) || (irq >= 9u && irq <= 11u));
            ioapic_set_redir(gsi, static_cast<uint8_t>(frame->vector), true, level_low);
            lapic_eoi();
        } else if (irq < 16u) {
            if (irq < 8) {
                outb(kPic1Data, static_cast<uint8_t>(inb(kPic1Data) | (1u << irq)));
            } else {
                outb(kPic2Data, static_cast<uint8_t>(inb(kPic2Data) | (1u << (irq - 8))));
                outb(kPic2Cmd, 0x20);
            }
            outb(kPic1Cmd, 0x20);
        }
        if (g_callbacks && g_callbacks->on_irq) g_callbacks->on_irq(irq);
        if (from_user && g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (frame->vector >= 0x40 && frame->vector <= 0x5F) {
        const uint32_t irq = frame->vector - 0x40u + 32u;
        lapic_eoi();
        if (g_callbacks && g_callbacks->on_irq) g_callbacks->on_irq(irq);
        if (from_user && g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (frame->vector == 0x80) {
        if (g_callbacks && g_callbacks->on_syscall) {
            intptr_t res = g_callbacks->on_syscall(frame->eax, frame->ebx, frame->ecx, frame->edx);
            if (caller && g_current_task[cpu] == caller) caller->eax = static_cast<uint32_t>(res);
            else if (!caller) frame->eax = static_cast<uint32_t>(res);
        } else if (caller && g_current_task[cpu] == caller) {
            caller->eax = static_cast<uint32_t>(-1);
        }
        if (from_user && g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (!from_user) {
        uintptr_t ip = static_cast<uintptr_t>(frame->eip);
        if (hal::x86::rdmsr_fixup(&ip)) {
            frame->eip = ip;
            return;
        }
        halt();
    }

    uint32_t cr2 = 0;
    asm volatile("mov %%cr2, %0" : "=r"(cr2));
    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(frame->vector, frame->eip, cr2);
        if (g_current_task[cpu]) {
            *frame = *g_current_task[cpu];
            return;
        }
    }
    halt();
}

// BIOSes place the ACPI tables at the top of RAM, above the 256 MiB identity window on larger machines.
// Identity-maps [256 MiB, end of the 4 MiB page after the RSDT/XSDT) for parsing, before any user address
// space exists; returns the parse limit. acpi_window_unmap() removes exactly these entries again.
uint32_t acpi_window_map(uint64_t rsdp_pa) {
    const auto* rsdp = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(rsdp_pa));
    uint64_t sdt = hal::acpi_detail::rd32(rsdp + 16u);
    if (rsdp[15u] >= 2u && hal::acpi_detail::rd64(rsdp + 24u) != 0) sdt = hal::acpi_detail::rd64(rsdp + 24u);
    if (sdt < kUserVirtBase || sdt >= 0xFEC00000ULL) return kUserVirtBase;
    uint64_t end = (sdt & ~0x3FFFFFULL) + 0x800000ULL;
    if (end > 0xFEC00000ULL) end = 0xFEC00000ULL;
    for (uint32_t pa = kUserVirtBase; pa < end; pa += 0x400000u) {
        if (g_kern_pd[pa >> 22] == 0) g_kern_pd[pa >> 22] = pa | kAcpiWindowPde;
    }
    asm volatile("mov %%cr3, %%eax\n mov %%eax, %%cr3" : : : "eax", "memory");
    return static_cast<uint32_t>(end);
}

void acpi_window_unmap(uint32_t end) {
    for (uint32_t pa = kUserVirtBase; pa < end; pa += 0x400000u) {
        if (g_kern_pd[pa >> 22] == (pa | kAcpiWindowPde)) g_kern_pd[pa >> 22] = 0;
    }
    asm volatile("mov %%cr3, %%eax\n mov %%eax, %%cr3" : : : "eax", "memory");
}

extern "C" [[noreturn]] void hal_main(uint32_t multiboot_magic, uint32_t multiboot_info) {
    serial_init();
    discover_multiboot_memory(multiboot_magic, multiboot_info);
    init_gdt_and_tss();
    crumbs_report_and_arm();
    init_paging_pse();
    if (const uint64_t rsdp = hal::acpi_find_rsdp_bios()) {
        const uint32_t limit = acpi_window_map(rsdp);
        (void)hal::acpi_parse_tables(rsdp, limit, g_acpi);
        acpi_window_unmap(limit);
    }
    init_hpet();
    init_idt_and_pic();
    if (g_acpi.lapic_base >= 0xFEC00000ULL && g_acpi.lapic_base <= 0xFEFFF000ULL) {
        g_lapic_base = static_cast<uint32_t>(g_acpi.lapic_base);
        init_lapic();
        if (g_acpi.cpu_count > 1) {
            const uint8_t bsp_apic = static_cast<uint8_t>(lapic_r32(0x020u) >> 24);
            for (uint32_t i = 1; i < g_acpi.cpu_count && i < hal::kMaxCpus; ++i) {
                if (g_acpi.apic_ids[i] == bsp_apic) {
                    g_acpi.apic_ids[i] = g_acpi.apic_ids[0];
                    g_acpi.apic_ids[0] = bsp_apic;
                    break;
                }
            }
        }
        if (g_acpi.ioapic_base >= 0xFEC00000ULL && g_acpi.ioapic_base <= 0xFEFFF000ULL) {
            g_ioapic_base = static_cast<uint32_t>(g_acpi.ioapic_base);
            init_ioapic();
        }
    }

    if (g_mem_beyond_window != 0) {
        char msg[] = "[hal] RAM beyond the identity window, unused MiB: 00000\n";
        uint32_t mib = static_cast<uint32_t>(g_mem_beyond_window >> 20);
        for (size_t i = sizeof(msg) - 3; mib != 0 && msg[i] == '0'; --i, mib /= 10) msg[i] = static_cast<char>('0' + mib % 10);
        console_write(msg, sizeof(msg) - 1);
    }
    const uint32_t mod_count = hal::fill_boot_modules(g_boot_modules);

    hal::x86::sideband_init(pci_read32, pci_write32);
    {
        static constexpr char kOk[] = "[hal] rdmsr #GP fixup self-test OK\n";
        static constexpr char kFail[] = "[hal] rdmsr #GP fixup self-test FAILED\n";
        const bool ok = hal::x86::rdmsr_fault_selftest();
        console_write(ok ? kOk : kFail, ok ? sizeof(kOk) - 1 : sizeof(kFail) - 1);
    }

    const hal::HalOps ops{
        .console_putc = console_putc,
        .console_write = console_write,
        .console_write_screen = console_write_screen,
        .timer_now = timer_now,
        .timer_set_next = timer_set_next,
        .rtc_read_epoch = rtc_read_epoch,
        .register_callbacks = register_callbacks,
        .irq_enable = irq_enable,
        .aspace_create = aspace_create,
        .aspace_destroy = aspace_destroy,
        .aspace_map_page = aspace_map_page,
        .aspace_switch = aspace_switch,
        .phys_write = phys_write,
        .phys_zero = phys_zero,
        .copy_from_user = copy_from_user,
        .copy_to_user = copy_to_user,
        .task_init_context = task_init_context,
        .ctx_get_retval = ctx_get_retval,
        .ctx_set_retval = ctx_set_retval,
        .ctx_reg = ctx_reg,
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
        .rtc_unix_secs = []() -> uint64_t {
            return hal::mc146818_unix_secs([](uint8_t reg) -> uint8_t { outb(0x70, reg); return inb(0x71); });
        },
        .pci_route_irq = pci_route_irq,
        .wait_for_interrupt = wait_for_interrupt,
        .cpu_topology = hal::x86::cpu_topology_op,
        .cpu_reg_read = hal::x86::cpu_reg_read_op,
        .sideband_read = hal::x86::sideband_read_op,
    };

    (void)&probe_virtio_pci_io;

    const hal::BootInfo boot{
        .abi_version = hal::kAbiVersion,
        .word_bits = static_cast<uint32_t>(sizeof(hal::Word) * 8),
        .boot_cpu_id = 0,
        .page_size = 4096,
        .platform_blob = static_cast<hal::PhysAddr>(multiboot_info),
        .timer_freq_hz = g_hpet.active ? g_hpet.freq_hz : kPitBaseHz,
        .user_vbase = kUserVirtBase,
        .user_vsize = kUserVirtSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = g_mem_region_count,
        .modules = g_boot_modules,
        .module_count = mod_count,
        .cpu_count = (g_lapic_base != 0 && g_acpi.cpu_count >= 1u)
            ? ((g_acpi.cpu_count <= hal::kMaxCpus) ? g_acpi.cpu_count : hal::kMaxCpus)
            : 1u,
        .console_kind = 3, // kConsoleCom1Io
        .console_io_port = kCom1,
        .console_irq = 4,
        .reserved_pad = 0,
        .console_phys = 0,
        .blk_mmio_phys = 0,
        .net_mmio_phys = 0,
        .blk_io_port = 0,
        .net_io_port = 0,
        .blk_irq = 0,
        .net_irq = 0,
        .arch_name = "i386",
        .platform_name = "pc-bios",
        .fb_phys = g_vbe_fb_phys,
        .fb_width = g_vbe_fb_w,
        .fb_height = g_vbe_fb_h,
        .fb_pitch = g_vbe_fb_pitch,
        .fb_bpp = g_vbe_fb_bpp,
        .dev_vbase = kDevVirtBase,
        .dev_vsize = kDevVirtSize,
        .phys_map_base = 0,
        .acpi_lapic_base = static_cast<hal::PhysAddr>(g_acpi.lapic_base),
        .acpi_ioapic_base = static_cast<hal::PhysAddr>(g_acpi.ioapic_base),
        .acpi_ecam_base = static_cast<hal::PhysAddr>(g_acpi.ecam_base),
        .acpi_ecam_end_bus = g_acpi.ecam_end_bus,
        .acpi_ecam_start_bus = g_acpi.ecam_start_bus,
        .acpi_cpu_count = g_acpi.cpu_count,
        .acpi_hpet_base = static_cast<hal::PhysAddr>(g_acpi.hpet_base),
        .acpi_hpet_hz = g_hpet.active ? g_hpet.freq_hz : 0ULL,
        .acpi_pm1a_cnt = g_acpi.pm1a_cnt,
        .acpi_s5_typa = g_acpi.s5_typa,
        .acpi_s5_valid = g_acpi.s5_valid,
        .acpi_aml_nodes = g_acpi.aml_nodes,
        .acpi_prt_count = g_acpi.prt_count,
        .cmdline = g_cmdline,
        .acpi_bsp_apic_id = (g_lapic_base != 0) ? (lapic_r32(0x020u) >> 24) : 0u,
    };

    kern_main(ops, boot);
}
