#include "hal/hal.hpp"

extern "C" {
extern const uint8_t g_user_blob_start[];
extern const uint8_t g_user_blob_end[];

void hal_gdt_flush(uint64_t gdt_ptr_addr);
[[noreturn]] void hal_enter_user_mode_asm(uint64_t entry, uint64_t user_sp, uint64_t arg0);
void hal_irq0_entry();
void hal_syscall_entry();
void hal_exc_gp_entry();
void hal_exc_pf_entry();
void hal_exc_default_entry();
}

namespace {

// Minimal freestanding UEFI types (UEFI Spec 2.x, x86_64 MS ABI).
using EfiStatus = uint64_t;
using EfiHandle = void*;

struct EfiTableHeader {
    uint64_t signature;
    uint32_t revision;
    uint32_t header_size;
    uint32_t crc32;
    uint32_t reserved;
};

struct EfiBootServices {
    EfiTableHeader hdr;
    void* raise_tpl;
    void* restore_tpl;
    void* allocate_pages;
    void* free_pages;
    EfiStatus (*get_memory_map)(uint64_t* map_size,
                                void* memory_map,
                                uint64_t* map_key,
                                uint64_t* desc_size,
                                uint32_t* desc_version);
    void* allocate_pool;
    void* free_pool;
    void* create_event;
    void* set_timer;
    void* wait_for_event;
    void* signal_event;
    void* close_event;
    void* check_event;
    void* install_protocol_interface;
    void* reinstall_protocol_interface;
    void* uninstall_protocol_interface;
    void* handle_protocol;
    void* reserved;
    void* register_protocol_notify;
    void* locate_handle;
    void* locate_device_path;
    void* install_configuration_table;
    void* load_image;
    void* start_image;
    void* exit;
    void* unload_image;
    EfiStatus (*exit_boot_services)(EfiHandle image_handle, uint64_t map_key);
};

struct EfiSystemTable {
    EfiTableHeader hdr;
    uint16_t* firmware_vendor;
    uint32_t firmware_revision;
    EfiHandle console_in_handle;
    void* con_in;
    EfiHandle console_out_handle;
    void* con_out;
    EfiHandle std_err_handle;
    void* std_err;
    void* runtime_services;
    EfiBootServices* boot_services;
    uint64_t number_of_table_entries;
    void* configuration_table;
};

// Legacy PC I/O port addresses (available on QEMU pc/q35).
constexpr uint16_t kCom1 = 0x3F8;
constexpr uint16_t kPic1Cmd = 0x20;
constexpr uint16_t kPic1Data = 0x21;
constexpr uint16_t kPic2Cmd = 0xA0;
constexpr uint16_t kPic2Data = 0xA1;
constexpr uint16_t kPitCh0 = 0x40;
constexpr uint16_t kPitCmd = 0x43;

constexpr uint64_t kPitBaseHz = 1'193'182ULL;

// Isolated user virtual address space (PML4[1] = 512 GiB).
constexpr uint64_t kUserVirtBase = 0x0000008000000000ULL;
constexpr size_t kUserMemSize = 128 * 1024; // 128 KiB (32 x 4 KiB pages)
constexpr uint64_t kDynUserBase = kUserVirtBase + kUserMemSize;
constexpr size_t kDynUserSize = (512 - 32) * 4096; // Remaining 480 x 4 KiB pages in g_pt_user

hal::MemRegion g_mem_regions[hal::kMaxMemRegions];
uint32_t g_mem_region_count = 0;

struct EfiMemoryDescriptor {
    uint32_t type;
    uint32_t pad;
    uint64_t physical_start;
    uint64_t virtual_start;
    uint64_t number_of_pages;
    uint64_t attribute;
};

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

void serial_init() {
    outb(kCom1 + 1, 0x00);
    outb(kCom1 + 3, 0x80);
    outb(kCom1 + 0, 0x01);
    outb(kCom1 + 1, 0x00);
    outb(kCom1 + 3, 0x03);
    outb(kCom1 + 2, 0xC7);
    outb(kCom1 + 4, 0x0B);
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

// 64-bit GDT + TSS for Ring 0 <-> Ring 3 transitions.
struct [[gnu::packed]] DescriptorPtr64 {
    uint16_t limit;
    uint64_t base;
};

struct [[gnu::packed]] Tss64 {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
};

uint64_t g_gdt[7]; // 5 standard entries + 16-byte 64-bit TSS descriptor (entries 5..6)
Tss64 g_tss{};
DescriptorPtr64 g_gdt_ptr{};
alignas(16) uint8_t g_trap_stack[16384];

void init_gdt_and_tss() {
    g_gdt[0] = 0x0000000000000000ULL; // 0x00: Null
    g_gdt[1] = 0x00AF9A000000FFFFULL; // 0x08: Ring 0 64-bit Code
    g_gdt[2] = 0x00CF92000000FFFFULL; // 0x10: Ring 0 Data
    g_gdt[3] = 0x00CFF2000000FFFFULL; // 0x18: Ring 3 Data (selector 0x1B)
    g_gdt[4] = 0x00AFFA000000FFFFULL; // 0x20: Ring 3 64-bit Code (selector 0x23)

    g_tss.rsp0 = reinterpret_cast<uint64_t>(&g_trap_stack[sizeof(g_trap_stack)]);
    g_tss.iomap_base = sizeof(Tss64);

    const uint64_t base = reinterpret_cast<uint64_t>(&g_tss);
    const uint64_t limit = sizeof(Tss64) - 1;
    g_gdt[5] = (limit & 0xFFFFULL) |
               ((base & 0xFFFFFFULL) << 16) |
               (0x89ULL << 40) | // Present, 64-bit Available TSS
               (((limit >> 16) & 0xFULL) << 48) |
               (((base >> 24) & 0xFFULL) << 56);
    g_gdt[6] = (base >> 32) & 0xFFFFFFFFULL;

    g_gdt_ptr.limit = sizeof(g_gdt) - 1;
    g_gdt_ptr.base = reinterpret_cast<uint64_t>(&g_gdt[0]);
    hal_gdt_flush(reinterpret_cast<uint64_t>(&g_gdt_ptr));

    asm volatile("ltr %%ax" : : "a"(static_cast<uint16_t>(0x28)));
}

// 4-level x86_64 page tables:
//   - Low 4 GiB identity-mapped via 2 MiB pages (U=0, Ring 0 only)
//   - User region at kUserVirtBase mapped via 4 KiB pages (U=1, Ring 3)
alignas(4096) uint64_t g_pml4[512];
alignas(4096) uint64_t g_pdpt_low[512];
alignas(4096) uint64_t g_pd_low[4][512];
alignas(4096) uint64_t g_pdpt_user[512];
alignas(4096) uint64_t g_pd_user[512];
alignas(4096) uint64_t g_pt_user[512];
alignas(4096) uint8_t  g_user_mem[kUserMemSize];

void init_paging_and_user_image() {
    constexpr uint64_t kPresent = 1ULL << 0;
    constexpr uint64_t kRw      = 1ULL << 1;
    constexpr uint64_t kUser    = 1ULL << 2;
    constexpr uint64_t kPs2M    = 1ULL << 7;

    // Copy embedded user binary into g_user_mem (rest stays zeroed as user .bss + stack).
    const size_t blob_size = static_cast<size_t>(g_user_blob_end - g_user_blob_start);
    for (size_t i = 0; i < blob_size && i < kUserMemSize; ++i) {
        g_user_mem[i] = g_user_blob_start[i];
    }

    // Identity-map [0, 4 GiB) as Ring-0-only 2 MiB pages.
    g_pml4[0] = reinterpret_cast<uint64_t>(&g_pdpt_low[0]) | kPresent | kRw;
    for (uint64_t g = 0; g < 4; ++g) {
        g_pdpt_low[g] = reinterpret_cast<uint64_t>(&g_pd_low[g][0]) | kPresent | kRw;
        for (uint64_t i = 0; i < 512; ++i) {
            const uint64_t phys = (g << 30) | (i << 21);
            g_pd_low[g][i] = phys | kPresent | kRw | kPs2M;
        }
    }

    // Map isolated Ring-3 user region at PML4[1] (0x0000008000000000).
    g_pml4[1] = reinterpret_cast<uint64_t>(&g_pdpt_user[0]) | kPresent | kRw | kUser;
    g_pdpt_user[0] = reinterpret_cast<uint64_t>(&g_pd_user[0]) | kPresent | kRw | kUser;
    g_pd_user[0] = reinterpret_cast<uint64_t>(&g_pt_user[0]) | kPresent | kRw | kUser;

    const uint64_t user_phys_base = reinterpret_cast<uint64_t>(&g_user_mem[0]);
    for (size_t p = 0; p < kUserMemSize / 4096; ++p) {
        g_pt_user[p] = (user_phys_base + p * 4096ULL) | kPresent | kRw | kUser;
    }

    const uint64_t cr3 = reinterpret_cast<uint64_t>(&g_pml4[0]);
    asm volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
}

// 64-bit IDT (256 entries).
struct [[gnu::packed]] IdtEntry64 {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
};

IdtEntry64 g_idt[256];
DescriptorPtr64 g_idt_ptr{};

void set_idt_gate(uint8_t vec, void (*handler)(), uint8_t type_attr) {
    const uint64_t addr = reinterpret_cast<uint64_t>(handler);
    g_idt[vec].offset_low  = static_cast<uint16_t>(addr & 0xFFFF);
    g_idt[vec].selector    = 0x08;
    g_idt[vec].ist         = 0;
    g_idt[vec].type_attr   = type_attr;
    g_idt[vec].offset_mid  = static_cast<uint16_t>((addr >> 16) & 0xFFFF);
    g_idt[vec].offset_high = static_cast<uint32_t>((addr >> 32) & 0xFFFFFFFF);
    g_idt[vec].zero        = 0;
}

void init_idt_and_pic() {
    for (uint16_t i = 0; i < 32; ++i) {
        set_idt_gate(static_cast<uint8_t>(i), hal_exc_default_entry, 0x8E);
    }
    set_idt_gate(13, hal_exc_gp_entry, 0x8E);
    set_idt_gate(14, hal_exc_pf_entry, 0x8E);
    set_idt_gate(0x20, hal_irq0_entry, 0x8E);
    set_idt_gate(0x80, hal_syscall_entry, 0xEE); // DPL=3

    g_idt_ptr.limit = sizeof(g_idt) - 1;
    g_idt_ptr.base = reinterpret_cast<uint64_t>(&g_idt[0]);
    asm volatile("lidt %0" : : "m"(g_idt_ptr));

    outb(kPic1Cmd, 0x11); io_wait();
    outb(kPic2Cmd, 0x11); io_wait();
    outb(kPic1Data, 0x20); io_wait();
    outb(kPic2Data, 0x28); io_wait();
    outb(kPic1Data, 0x04); io_wait();
    outb(kPic2Data, 0x02); io_wait();
    outb(kPic1Data, 0x01); io_wait();
    outb(kPic2Data, 0x01); io_wait();

    outb(kPic1Data, 0xFE); // Unmask only IRQ 0 (PIT)
    outb(kPic2Data, 0xFF);
}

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
    outb(kPitCmd, 0x30);
    outb(kPitCh0, static_cast<uint8_t>(delta & 0xFF));
    outb(kPitCh0, static_cast<uint8_t>((delta >> 8) & 0xFF));
}

void register_callbacks(const hal::KernelCallbacks* callbacks) {
    g_callbacks = callbacks;
}

bool mmu_map_user_page(hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    if ((va & 0xFFF) != 0 || (pa & 0xFFF) != 0) {
        return false;
    }
    if (va < kDynUserBase || va >= kDynUserBase + kDynUserSize) {
        return false;
    }
    uint64_t pte = pa | (1ULL << 0) | (1ULL << 2); // Present | User
    if (flags & hal::kMapWrite) {
        pte |= (1ULL << 1); // RW
    }
    const size_t idx = (va - kUserVirtBase) >> 12;
    g_pt_user[idx] = pte;
    asm volatile("invlpg (%0)" : : "r"(va) : "memory");
    return true;
}

bool user_range_valid(hal::VirtAddr addr, size_t len) {
    const uint64_t end = kDynUserBase + kDynUserSize;
    if (addr < kUserVirtBase || addr > end) {
        return false;
    }
    if (len > end - addr) {
        return false;
    }
    return true;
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
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    halt();
}

struct TrapFrame64 {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t vector, error_code;
    uint64_t rip, cs, rflags, rsp, ss;
};

static_assert(sizeof(TrapFrame64) <= sizeof(hal::TaskContext), "TaskContext too small");
TrapFrame64* g_current_task = nullptr;

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame64*>(ctx->storage);
    auto* bytes = reinterpret_cast<uint8_t*>(f);
    for (size_t i = 0; i < sizeof(TrapFrame64); ++i) {
        bytes[i] = 0;
    }
    f->rip = static_cast<uint64_t>(entry);
    f->cs = 0x23;
    f->rflags = 0x00000202; // IF=1, IOPL=0
    f->rsp = static_cast<uint64_t>(user_sp);
    f->ss = 0x1B;
    f->rdi = static_cast<uint64_t>(arg0);
}

void task_set_current(hal::TaskContext* ctx) {
    g_current_task = reinterpret_cast<TrapFrame64*>(ctx->storage);
}

[[noreturn]] void task_run_current() {
    hal_enter_user_mode_asm(g_current_task->rip, g_current_task->rsp, g_current_task->rdi);
}

bool cpu_start(hal::CpuId /*target_cpu*/, void (* /*entry*/)(hal::CpuId)) {
    return false;
}

void ipi_send(hal::CpuId /*target_cpu*/) {}

[[noreturn]] void cpu_idle() {
    halt();
}

// Exit UEFI Boot Services so the HAL takes full ownership of hardware.
alignas(16) uint8_t g_efi_mmap_buf[16384];

void exit_uefi_boot_services(EfiHandle image_handle, EfiSystemTable* st) {
    EfiBootServices* bs = st->boot_services;
    for (int attempt = 0; attempt < 4; ++attempt) {
        uint64_t map_size = sizeof(g_efi_mmap_buf);
        uint64_t map_key = 0;
        uint64_t desc_size = 0;
        uint32_t desc_version = 0;
        EfiStatus status = bs->get_memory_map(&map_size, g_efi_mmap_buf,
                                              &map_key, &desc_size, &desc_version);
        if (status == 0) {
            if (bs->exit_boot_services(image_handle, map_key) == 0) {
                // Parse EfiConventionalMemory (type 7) above 1 MiB into g_mem_regions.
                g_mem_region_count = 0;
                for (uint64_t off = 0;
                     desc_size > 0 && off + desc_size <= map_size && g_mem_region_count < hal::kMaxMemRegions;
                     off += desc_size) {
                    const auto* d = reinterpret_cast<const EfiMemoryDescriptor*>(g_efi_mmap_buf + off);
                    if (d->type == 7 && d->number_of_pages > 0 && d->physical_start >= 0x100000ULL) {
                        g_mem_regions[g_mem_region_count++] = hal::MemRegion{
                            .base = d->physical_start,
                            .size = d->number_of_pages * 4096ULL,
                            .kind = hal::kMemUsable,
                            .reserved = 0,
                        };
                    }
                }
                return;
            }
        }
    }
}

} // namespace

extern "C" void hal_trap_handler(TrapFrame64* frame) {
    if (g_current_task) {
        *g_current_task = *frame;
    }
    TrapFrame64* caller = g_current_task;

    if (frame->vector == 0x20) {
        g_pit_ticks += g_pit_armed_delta;
        outb(kPic1Cmd, 0x20);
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
            intptr_t res = g_callbacks->on_syscall(frame->rax, frame->rdi, frame->rsi, frame->rdx);
            if (caller) {
                caller->rax = static_cast<uint64_t>(res);
            } else {
                frame->rax = static_cast<uint64_t>(res);
            }
        } else if (caller) {
            caller->rax = static_cast<uint64_t>(-1);
        }
        if (g_current_task) {
            *frame = *g_current_task;
        }
        return;
    }

    uint64_t cr2 = 0;
    asm volatile("mov %%cr2, %0" : "=r"(cr2));
    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(frame->vector, frame->rip, cr2);
    }
    halt();
}

extern "C" EfiStatus efi_main(EfiHandle image_handle, EfiSystemTable* system_table) {
    exit_uefi_boot_services(image_handle, system_table);
    asm volatile("cli");

    serial_init();
    init_gdt_and_tss();
    init_paging_and_user_image();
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
        .platform_blob = reinterpret_cast<hal::PhysAddr>(system_table),
        .timer_freq_hz = kPitBaseHz,
        .init_user_entry = kUserVirtBase,
        .init_user_stack = kUserVirtBase + kUserMemSize - 16,
        .init_user_base = kUserVirtBase,
        .init_user_size = kUserMemSize,
        .dynamic_user_base = kDynUserBase,
        .dynamic_user_size = kDynUserSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = g_mem_region_count,
        .cpu_count = 1,
        .arch_name = "x86_64",
        .platform_name = "efi",
    };

    ukernel_main(ops, boot);
}
