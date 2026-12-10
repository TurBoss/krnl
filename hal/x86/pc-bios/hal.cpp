#include "hal/hal.hpp"

extern "C" {
extern char _trap_stack_top[];
extern char _user_start[];
extern char _user_bss_start[];
extern char _user_bss_end[];
extern char _user_stack_top[];
extern char _user_region_end[];

void user_main(uintptr_t task_id);
void hal_gdt_flush(uint32_t gdt_ptr_addr);
[[noreturn]] void hal_enter_user_mode_asm(uint32_t entry, uint32_t user_sp);
void hal_irq0_entry();
void hal_syscall_entry();
void hal_exc_gp_entry();
void hal_exc_pf_entry();
void hal_exc_default_entry();
}

namespace {

// Legacy PC I/O port addresses.
constexpr uint16_t kCom1 = 0x3F8;
constexpr uint16_t kPic1Cmd = 0x20;
constexpr uint16_t kPic1Data = 0x21;
constexpr uint16_t kPic2Cmd = 0xA0;
constexpr uint16_t kPic2Data = 0xA1;
constexpr uint16_t kPitCh0 = 0x40;
constexpr uint16_t kPitCmd = 0x43;

// 8253/8254 PIT base oscillator frequency (1.193182 MHz).
constexpr uint64_t kPitBaseHz = 1'193'182ULL;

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

inline void io_wait() {
    outb(0x80, 0);
}

// COM1 16550 serial console.
void serial_init() {
    outb(kCom1 + 1, 0x00); // Disable interrupts
    outb(kCom1 + 3, 0x80); // Enable DLAB
    outb(kCom1 + 0, 0x01); // 115200 baud (divisor 1)
    outb(kCom1 + 1, 0x00);
    outb(kCom1 + 3, 0x03); // 8N1
    outb(kCom1 + 2, 0xC7); // Enable FIFO
    outb(kCom1 + 4, 0x0B); // RTS/DSR
}

void serial_putc_raw(char c) {
    while ((inb(kCom1 + 5) & 0x20) == 0) {
    }
    outb(kCom1, static_cast<uint8_t>(c));
}

void console_putc(char c) {
    if (c == '\n') {
        serial_putc_raw('\r');
    }
    serial_putc_raw(c);
}

void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        console_putc(str[i]);
    }
}

// GDT + 32-bit TSS for Ring 0 <-> Ring 3 transitions.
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
    uint32_t prev_tss;
    uint32_t esp0;
    uint32_t ss0;
    uint32_t esp1;
    uint32_t ss1;
    uint32_t esp2;
    uint32_t ss2;
    uint32_t cr3;
    uint32_t eip;
    uint32_t eflags;
    uint32_t eax, ecx, edx, ebx;
    uint32_t esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs;
    uint32_t ldt;
    uint16_t trap;
    uint16_t iomap_base;
};

GdtEntry g_gdt[6];
Tss32 g_tss{};
DescriptorPtr g_gdt_ptr{};

void set_gdt_entry(size_t idx, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    g_gdt[idx].limit_low = static_cast<uint16_t>(limit & 0xFFFF);
    g_gdt[idx].base_low  = static_cast<uint16_t>(base & 0xFFFF);
    g_gdt[idx].base_mid  = static_cast<uint8_t>((base >> 16) & 0xFF);
    g_gdt[idx].access    = access;
    g_gdt[idx].gran      = static_cast<uint8_t>(((limit >> 16) & 0x0F) | (gran & 0xF0));
    g_gdt[idx].base_high = static_cast<uint8_t>((base >> 24) & 0xFF);
}

void init_gdt_and_tss() {
    set_gdt_entry(0, 0, 0, 0, 0);                        // 0x00: Null
    set_gdt_entry(1, 0, 0xFFFFF, 0x9A, 0xCF);            // 0x08: Ring 0 Code
    set_gdt_entry(2, 0, 0xFFFFF, 0x92, 0xCF);            // 0x10: Ring 0 Data
    set_gdt_entry(3, 0, 0xFFFFF, 0xFA, 0xCF);            // 0x18: Ring 3 Code
    set_gdt_entry(4, 0, 0xFFFFF, 0xF2, 0xCF);            // 0x20: Ring 3 Data

    g_tss.ss0 = 0x10;
    g_tss.esp0 = reinterpret_cast<uint32_t>(_trap_stack_top);
    g_tss.iomap_base = sizeof(Tss32);

    const uint32_t tss_base = reinterpret_cast<uint32_t>(&g_tss);
    const uint32_t tss_limit = sizeof(Tss32) - 1;
    set_gdt_entry(5, tss_base, tss_limit, 0x89, 0x00);   // 0x28: 32-bit Available TSS

    g_gdt_ptr.limit = sizeof(g_gdt) - 1;
    g_gdt_ptr.base = reinterpret_cast<uint32_t>(&g_gdt[0]);
    hal_gdt_flush(reinterpret_cast<uint32_t>(&g_gdt_ptr));

    asm volatile("ltr %%ax" : : "a"(static_cast<uint16_t>(0x28)));
}

// 32-bit x86 4 MiB PSE paging: Page 0 = Ring 0 only, Page 1 = Ring 3 static, Page 2 = 4 KiB dynamic user pages.
alignas(4096) uint32_t g_pd[1024];
alignas(4096) uint32_t g_pt_dyn[1024];

constexpr uintptr_t kDynUserBase = 0x00800000;
constexpr size_t kDynUserSize = 4 * 1024 * 1024;

hal::MemRegion g_mem_regions[hal::kMaxMemRegions];
uint32_t g_mem_region_count = 0;

struct [[gnu::packed]] MultibootInfo {
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
};

struct [[gnu::packed]] MultibootMmapEntry {
    uint32_t size;
    uint64_t addr;
    uint64_t len;
    uint32_t type;
};

void discover_multiboot_memory(uint32_t magic, uint32_t mb_addr) {
    g_mem_region_count = 0;
    const uint64_t reserved_end = 0x00800000ULL; // Reserve first 8 MiB (BIOS + kernel + static user)

    if (magic == 0x2BADB002U && mb_addr != 0) {
        const auto* mb = reinterpret_cast<const MultibootInfo*>(mb_addr);
        if ((mb->flags & (1u << 6)) != 0 && mb->mmap_addr != 0 && mb->mmap_length > 0) {
            uint32_t off = 0;
            while (off < mb->mmap_length && g_mem_region_count < hal::kMaxMemRegions) {
                const auto* e = reinterpret_cast<const MultibootMmapEntry*>(mb->mmap_addr + off);
                if (e->type == 1 && e->len > 0) {
                    uint64_t end = e->addr + e->len;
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

bool mmu_map_user_page(hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    if ((va & 0xFFF) != 0 || (pa & 0xFFF) != 0 || pa >= 0x100000000ULL) {
        return false;
    }
    if (va < kDynUserBase || va >= kDynUserBase + kDynUserSize) {
        return false;
    }
    uint32_t pte = static_cast<uint32_t>(pa) | (1u << 0) | (1u << 2); // Present | User
    if (flags & hal::kMapWrite) {
        pte |= (1u << 1); // RW
    }
    g_pt_dyn[(va - kDynUserBase) >> 12] = pte;
    asm volatile("invlpg (%0)" : : "r"(va) : "memory");
    return true;
}

void init_paging_pse() {
    constexpr uint32_t kPdePresent = 1u << 0;
    constexpr uint32_t kPdeRw      = 1u << 1;
    constexpr uint32_t kPdeUser    = 1u << 2;
    constexpr uint32_t kPdePs4M    = 1u << 7;

    // [0x00000000, 0x00400000): Kernel + HAL (Ring 0 only)
    g_pd[0] = 0x00000000u | kPdePresent | kPdeRw | kPdePs4M;
    // [0x00400000, 0x00800000): Isolated user process (Ring 3)
    g_pd[1] = 0x00400000u | kPdePresent | kPdeRw | kPdeUser | kPdePs4M;
    // [0x00800000, 0x00C00000): Dynamic 4 KiB user pages (Ring 3)
    g_pd[2] = reinterpret_cast<uint32_t>(&g_pt_dyn[0]) | kPdePresent | kPdeRw | kPdeUser;

    const uint32_t pd_phys = reinterpret_cast<uint32_t>(&g_pd[0]);
    asm volatile(
        "mov %0, %%cr3\n"
        "mov %%cr4, %%eax\n"
        "or $0x00000010, %%eax\n" // CR4.PSE = 1 (4 MiB pages)
        "mov %%eax, %%cr4\n"
        "mov %%cr0, %%eax\n"
        "or $0x80000000, %%eax\n" // CR0.PG = 1
        "mov %%eax, %%cr0\n"
        :
        : "r"(pd_phys)
        : "eax", "memory");
}

// IDT (256 entries).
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
    g_idt[vec].selector    = 0x08; // Ring 0 code selector
    g_idt[vec].zero        = 0;
    g_idt[vec].type_attr   = type_attr;
    g_idt[vec].offset_high = static_cast<uint16_t>((addr >> 16) & 0xFFFF);
}

void init_idt_and_pic() {
    for (uint16_t i = 0; i < 32; ++i) {
        set_idt_gate(static_cast<uint8_t>(i), hal_exc_default_entry, 0x8E);
    }
    set_idt_gate(13, hal_exc_gp_entry, 0x8E);
    set_idt_gate(14, hal_exc_pf_entry, 0x8E);
    set_idt_gate(0x20, hal_irq0_entry, 0x8E);    // PIT IRQ 0 (DPL=0)
    set_idt_gate(0x80, hal_syscall_entry, 0xEE); // Syscall gate (DPL=3)

    g_idt_ptr.limit = sizeof(g_idt) - 1;
    g_idt_ptr.base = reinterpret_cast<uint32_t>(&g_idt[0]);
    asm volatile("lidt %0" : : "m"(g_idt_ptr));

    // Remap 8259A Master/Slave PIC to vectors 0x20..0x2F.
    outb(kPic1Cmd, 0x11); io_wait();
    outb(kPic2Cmd, 0x11); io_wait();
    outb(kPic1Data, 0x20); io_wait();
    outb(kPic2Data, 0x28); io_wait();
    outb(kPic1Data, 0x04); io_wait();
    outb(kPic2Data, 0x02); io_wait();
    outb(kPic1Data, 0x01); io_wait();
    outb(kPic2Data, 0x01); io_wait();

    // Unmask only IRQ 0 (PIT timer); mask all other legacy IRQs.
    outb(kPic1Data, 0xFE);
    outb(kPic2Data, 0xFF);
}

// PIT one-shot timer implementing HalOps::timer_now / timer_set_next.
uint64_t g_pit_ticks = 0;
uint32_t g_pit_armed_delta = 0;
const hal::KernelCallbacks* g_callbacks = nullptr;

uint64_t timer_now() {
    return g_pit_ticks;
}

void timer_set_next(uint64_t deadline_ticks) {
    uint64_t delta = (deadline_ticks > g_pit_ticks) ? (deadline_ticks - g_pit_ticks) : 1;
    if (delta > 65535) {
        delta = 65535;
    }
    g_pit_armed_delta = static_cast<uint32_t>(delta);
    // Channel 0, lobyte/hibyte, Mode 0 (interrupt on terminal count), binary.
    outb(kPitCmd, 0x30);
    outb(kPitCh0, static_cast<uint8_t>(delta & 0xFF));
    outb(kPitCh0, static_cast<uint8_t>((delta >> 8) & 0xFF));
}

void register_callbacks(const hal::KernelCallbacks* callbacks) {
    g_callbacks = callbacks;
}

bool user_range_valid(hal::VirtAddr addr, size_t len) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(_user_start);
    const uintptr_t end = reinterpret_cast<uintptr_t>(_user_region_end);
    if (addr >= base && addr <= end && len <= end - addr) {
        return true;
    }
    const uintptr_t d_end = kDynUserBase + kDynUserSize;
    if (addr >= kDynUserBase && addr <= d_end && len <= d_end - addr) {
        return true;
    }
    return false;
}

bool copy_from_user(void* dst, hal::VirtAddr src_user, size_t len) {
    if (!user_range_valid(src_user, len)) {
        return false;
    }
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = reinterpret_cast<const uint8_t*>(src_user);
    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
    return true;
}

bool copy_to_user(hal::VirtAddr dst_user, const void* src, size_t len) {
    if (!user_range_valid(dst_user, len)) {
        return false;
    }
    auto* d = reinterpret_cast<uint8_t*>(dst_user);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
    return true;
}

[[noreturn]] void halt() {
    for (;;) {
        asm volatile("cli; hlt");
    }
}

[[noreturn]] void shutdown() {
    // QEMU i440fx / PIIX4 ACPI poweroff and legacy Bochs poweroff ports.
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    halt();
}

struct TrapFrame {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;
    uint32_t vector, error_code;
    uint32_t eip, cs, eflags, user_esp, user_ss;
};

static_assert(sizeof(TrapFrame) <= sizeof(hal::TaskContext), "TaskContext too small");
TrapFrame* g_current_task = nullptr;

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame*>(ctx->storage);
    auto* bytes = reinterpret_cast<uint8_t*>(f);
    for (size_t i = 0; i < sizeof(TrapFrame); ++i) {
        bytes[i] = 0;
    }
    // Push cdecl argument (arg0) and dummy return address onto user stack.
    uint32_t stack_frame[2] = {0, static_cast<uint32_t>(arg0)};
    const uint32_t sp = static_cast<uint32_t>(user_sp) - sizeof(stack_frame);
    copy_to_user(sp, stack_frame, sizeof(stack_frame));

    f->gs = 0x23;
    f->fs = 0x23;
    f->es = 0x23;
    f->ds = 0x23;
    f->eip = static_cast<uint32_t>(entry);
    f->cs = 0x1B;
    f->eflags = 0x00000202; // IF=1, IOPL=0
    f->user_esp = sp;
    f->user_ss = 0x23;
}

void task_set_current(hal::TaskContext* ctx) {
    g_current_task = reinterpret_cast<TrapFrame*>(ctx->storage);
}

[[noreturn]] void task_run_current() {
    hal_enter_user_mode_asm(g_current_task->eip, g_current_task->user_esp);
}

bool cpu_start(hal::CpuId /*target_cpu*/, void (* /*entry*/)(hal::CpuId)) {
    return false;
}

void ipi_send(hal::CpuId /*target_cpu*/) {}

[[noreturn]] void cpu_idle() {
    halt();
}

void zero_user_bss() {
    for (char* p = _user_bss_start; p < _user_bss_end; ++p) {
        *p = 0;
    }
}

} // namespace

extern "C" void hal_trap_handler(TrapFrame* frame) {
    if (g_current_task) {
        *g_current_task = *frame;
    }
    TrapFrame* caller = g_current_task;

    if (frame->vector == 0x20) {
        g_pit_ticks += g_pit_armed_delta;
        outb(kPic1Cmd, 0x20); // EOI to master 8259A PIC
        if (g_callbacks && g_callbacks->on_timer_tick) {
            g_callbacks->on_timer_tick();
        }
        if (g_current_task) {
            *frame = *g_current_task;
        }
        return;
    }

    if (frame->vector == 0x80) {
        if (g_callbacks && g_callbacks->on_syscall) {
            intptr_t res = g_callbacks->on_syscall(frame->eax, frame->ebx, frame->ecx, frame->edx);
            if (caller) {
                caller->eax = static_cast<uint32_t>(res);
            } else {
                frame->eax = static_cast<uint32_t>(res);
            }
        } else if (caller) {
            caller->eax = static_cast<uint32_t>(-1);
        }
        if (g_current_task) {
            *frame = *g_current_task;
        }
        return;
    }

    uint32_t cr2 = 0;
    asm volatile("mov %%cr2, %0" : "=r"(cr2));
    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(frame->vector, frame->eip, cr2);
    }
    halt();
}

extern "C" [[noreturn]] void hal_main(uint32_t multiboot_magic, uint32_t multiboot_info) {
    serial_init();
    discover_multiboot_memory(multiboot_magic, multiboot_info);
    zero_user_bss();
    init_gdt_and_tss();
    init_paging_pse();
    init_idt_and_pic();

    const hal::HalOps ops{
        .console_putc = console_putc,
        .console_write = console_write,
        .timer_now = timer_now,
        .timer_set_next = timer_set_next,
        .register_callbacks = register_callbacks,
        .mmu_map_user_page = mmu_map_user_page,
        .copy_from_user = copy_from_user,
        .copy_to_user = copy_to_user,
        .task_init_context = task_init_context,
        .task_set_current = task_set_current,
        .task_run_current = task_run_current,
        .cpu_start = cpu_start,
        .ipi_send = ipi_send,
        .cpu_idle = cpu_idle,
        .halt = halt,
        .shutdown = shutdown,
    };

    const hal::BootInfo boot{
        .abi_version = hal::kAbiVersion,
        .word_bits = static_cast<uint32_t>(sizeof(hal::Word) * 8),
        .boot_cpu_id = 0,
        .page_size = 4096,
        .platform_blob = static_cast<hal::PhysAddr>(multiboot_info),
        .timer_freq_hz = kPitBaseHz,
        .init_user_entry = reinterpret_cast<hal::VirtAddr>(&user_main),
        .init_user_stack = reinterpret_cast<hal::VirtAddr>(_user_stack_top),
        .init_user_base = reinterpret_cast<hal::VirtAddr>(_user_start),
        .init_user_size = static_cast<size_t>(_user_region_end - _user_start),
        .dynamic_user_base = kDynUserBase,
        .dynamic_user_size = kDynUserSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = g_mem_region_count,
        .cpu_count = 1,
        .arch_name = "i386",
        .platform_name = "pc-bios",
    };

    ukernel_main(ops, boot);
}
