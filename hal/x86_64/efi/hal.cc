#include "hal/hal.h"

extern "C" {
extern const uint8_t g_mod_cons_srv_start[];
extern const uint8_t g_mod_cons_srv_end[];
extern const uint8_t g_mod_blk_srv_start[];
extern const uint8_t g_mod_blk_srv_end[];
extern const uint8_t g_mod_fs_srv_start[];
extern const uint8_t g_mod_fs_srv_end[];
extern const uint8_t g_mod_net_srv_start[];
extern const uint8_t g_mod_net_srv_end[];
extern const uint8_t g_mod_hello_start[];
extern const uint8_t g_mod_hello_end[];
extern const uint8_t g_mod_sh_start[];
extern const uint8_t g_mod_sh_end[];
extern const uint8_t g_mod_tmpfs_srv_start[];
extern const uint8_t g_mod_tmpfs_srv_end[];
extern const uint8_t g_mod_wc_start[];
extern const uint8_t g_mod_wc_end[];

void hal_gdt_flush(uint64_t gdt_ptr_addr);
[[noreturn]] void hal_enter_user_mode_asm(uint64_t entry, uint64_t user_sp, uint64_t arg0);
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
void hal_syscall_entry();
void hal_exc_gp_entry();
void hal_exc_pf_entry();
void hal_exc_default_entry();
}

namespace {

using EfiStatus = uint64_t;
using EfiHandle = void*;

struct EfiTableHeader {
    uint64_t signature;
    uint32_t revision, header_size, crc32, reserved;
};

struct EfiBootServices {
    EfiTableHeader hdr;
    void *raise_tpl, *restore_tpl, *allocate_pages, *free_pages;
    EfiStatus (*get_memory_map)(uint64_t*, void*, uint64_t*, uint64_t*, uint32_t*);
    void *allocate_pool, *free_pool, *create_event, *set_timer, *wait_for_event;
    void *signal_event, *close_event, *check_event, *install_protocol_interface;
    void *reinstall_protocol_interface, *uninstall_protocol_interface, *handle_protocol;
    void *reserved, *register_protocol_notify, *locate_handle, *locate_device_path;
    void *install_configuration_table, *load_image, *start_image, *exit, *unload_image;
    EfiStatus (*exit_boot_services)(EfiHandle, uint64_t);
};

struct EfiSystemTable {
    EfiTableHeader hdr;
    uint16_t* firmware_vendor;
    uint32_t firmware_revision;
    EfiHandle console_in_handle; void* con_in;
    EfiHandle console_out_handle; void* con_out;
    EfiHandle std_err_handle; void* std_err;
    void* runtime_services;
    EfiBootServices* boot_services;
    uint64_t number_of_table_entries;
    void* configuration_table;
};

struct EfiMemoryDescriptor {
    uint32_t type, pad;
    uint64_t physical_start, virtual_start, number_of_pages, attribute;
};

constexpr uint16_t kCom1 = 0x3F8;
constexpr uint16_t kPic1Cmd = 0x20, kPic1Data = 0x21;
constexpr uint16_t kPic2Cmd = 0xA0, kPic2Data = 0xA1;
constexpr uint16_t kPitCh0 = 0x40, kPitCmd = 0x43;
constexpr uint64_t kPitBaseHz = 1'193'182ULL;

constexpr uint64_t kUserVirtBase = 0x0000001000000000ULL; // PML4[0], PDPT[64] (64 GiB)
constexpr size_t   kUserVirtSize = 2 * 1024 * 1024;
constexpr size_t   kMaxAspaces = 12;

hal::MemRegion g_mem_regions[hal::kMaxMemRegions];
uint32_t g_mem_region_count = 0;
hal::BootModule g_boot_modules[hal::kMaxBootModules];

inline void outb(uint16_t port, uint8_t val) { asm volatile("outb %0, %1" : : "a"(val), "Nd"(port)); }
inline uint8_t inb(uint16_t port) { uint8_t v; asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
inline void outw(uint16_t port, uint16_t val) { asm volatile("outw %0, %1" : : "a"(val), "Nd"(port)); }
inline void io_wait() { outb(0x80, 0); }

bool irq_enable(hal::IrqId irq) {
    if (irq >= 16) return false;
    if (irq < 8) {
        outb(kPic1Data, static_cast<uint8_t>(inb(kPic1Data) & ~(1u << irq)));
    } else {
        outb(kPic1Data, static_cast<uint8_t>(inb(kPic1Data) & ~(1u << 2)));
        outb(kPic2Data, static_cast<uint8_t>(inb(kPic2Data) & ~(1u << (irq - 8))));
    }
    return true;
}

void serial_init() {
    outb(kCom1 + 1, 0x00); outb(kCom1 + 3, 0x80);
    outb(kCom1 + 0, 0x01); outb(kCom1 + 1, 0x00);
    outb(kCom1 + 3, 0x03); outb(kCom1 + 2, 0xC7); outb(kCom1 + 4, 0x0B);
}

void serial_putc_raw(char c) {
    while ((inb(kCom1 + 5) & 0x20) == 0) {}
    outb(kCom1, static_cast<uint8_t>(c));
}

void console_putc(char c) {
    if (c == '\n') serial_putc_raw('\r');
    serial_putc_raw(c);
}

void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) console_putc(str[i]);
}

struct [[gnu::packed]] DescriptorPtr64 { uint16_t limit; uint64_t base; };
struct [[gnu::packed]] Tss64 {
    uint32_t reserved0; uint64_t rsp0, rsp1, rsp2, reserved1, ist[7], reserved2;
    uint16_t reserved3, iomap_base;
};

uint64_t g_gdt[7];
Tss64 g_tss{};
DescriptorPtr64 g_gdt_ptr{};
alignas(16) uint8_t g_trap_stack[16384];

void init_gdt_and_tss() {
    g_gdt[0] = 0x0000000000000000ULL;
    g_gdt[1] = 0x00AF9A000000FFFFULL;
    g_gdt[2] = 0x00CF92000000FFFFULL;
    g_gdt[3] = 0x00CFF2000000FFFFULL;
    g_gdt[4] = 0x00AFFA000000FFFFULL;

    g_tss.rsp0 = reinterpret_cast<uint64_t>(&g_trap_stack[sizeof(g_trap_stack)]);
    g_tss.iomap_base = sizeof(Tss64);

    const uint64_t base = reinterpret_cast<uint64_t>(&g_tss);
    const uint64_t limit = sizeof(Tss64) - 1;
    g_gdt[5] = (limit & 0xFFFFULL) | ((base & 0xFFFFFFULL) << 16) |
               (0x89ULL << 40) | (((limit >> 16) & 0xFULL) << 48) | (((base >> 24) & 0xFFULL) << 56);
    g_gdt[6] = (base >> 32) & 0xFFFFFFFFULL;

    g_gdt_ptr.limit = sizeof(g_gdt) - 1;
    g_gdt_ptr.base = reinterpret_cast<uint64_t>(&g_gdt[0]);
    hal_gdt_flush(reinterpret_cast<uint64_t>(&g_gdt_ptr));
    asm volatile("ltr %%ax" : : "a"(static_cast<uint16_t>(0x28)));
}

alignas(4096) uint64_t g_kern_pml4[512];
alignas(4096) uint64_t g_kern_pdpt[512];
alignas(4096) uint64_t g_kern_pd[4][512];

alignas(4096) uint64_t g_aspace_pml4[kMaxAspaces][512];
alignas(4096) uint64_t g_aspace_pdpt[kMaxAspaces][512];
alignas(4096) uint64_t g_aspace_pd[kMaxAspaces][512];
alignas(4096) uint64_t g_aspace_pt[kMaxAspaces][512];
bool g_aspace_used[kMaxAspaces];

void init_paging() {
    constexpr uint64_t kPresent = 1ULL << 0;
    constexpr uint64_t kRw      = 1ULL << 1;
    constexpr uint64_t kPs2M    = 1ULL << 7;

    g_kern_pml4[0] = reinterpret_cast<uint64_t>(&g_kern_pdpt[0]) | kPresent | kRw;
    for (uint64_t g = 0; g < 4; ++g) {
        g_kern_pdpt[g] = reinterpret_cast<uint64_t>(&g_kern_pd[g][0]) | kPresent | kRw;
        for (uint64_t i = 0; i < 512; ++i) {
            g_kern_pd[g][i] = ((g << 30) | (i << 21)) | kPresent | kRw | kPs2M;
        }
    }
    asm volatile("mov %0, %%cr3" : : "r"(reinterpret_cast<uint64_t>(&g_kern_pml4[0])) : "memory");
}

hal::AspaceId aspace_create() {
    size_t slot = kMaxAspaces;
    for (size_t i = 0; i < kMaxAspaces; ++i) {
        if (!g_aspace_used[i]) { slot = i; break; }
    }
    if (slot == kMaxAspaces) return hal::kInvalidAspace;
    g_aspace_used[slot] = true;
    constexpr uint64_t kPresent = 1ULL << 0;
    constexpr uint64_t kRw      = 1ULL << 1;
    constexpr uint64_t kUser    = 1ULL << 2;

    for (size_t i = 0; i < 512; ++i) {
        g_aspace_pml4[slot][i] = 0;
        g_aspace_pdpt[slot][i] = g_kern_pdpt[i]; // PDPT[0..3] remain Ring-0 only (U=0)
        g_aspace_pd[slot][i] = 0;
        g_aspace_pt[slot][i] = 0;
    }
    // PML4[0] has U=1 so Ring 3 can walk to PDPT[64] (0x1000000000), while PDPT[0..3] stay U=0.
    g_aspace_pml4[slot][0] = reinterpret_cast<uint64_t>(&g_aspace_pdpt[slot][0]) | kPresent | kRw | kUser;
    g_aspace_pdpt[slot][64] = reinterpret_cast<uint64_t>(&g_aspace_pd[slot][0]) | kPresent | kRw | kUser;
    g_aspace_pd[slot][0] = reinterpret_cast<uint64_t>(&g_aspace_pt[slot][0]) | kPresent | kRw | kUser;
    return static_cast<hal::AspaceId>(slot + 1);
}

void aspace_destroy(hal::AspaceId aspace) {
    if (aspace == 0 || aspace > kMaxAspaces) return;
    const size_t slot = aspace - 1;
    for (size_t i = 0; i < 512; ++i) g_aspace_pt[slot][i] = 0;
    g_aspace_used[slot] = false;
}

bool aspace_map_page(hal::AspaceId aspace, hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    if (aspace == 0 || aspace > kMaxAspaces) return false;
    if ((va & 0xFFF) != 0 || (pa & 0xFFF) != 0) return false;
    if (va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;

    uint64_t pte = pa | (1ULL << 0) | (1ULL << 2); // Present | User
    if (flags & hal::kMapWrite) pte |= (1ULL << 1);
    if (flags & hal::kMapDevice) pte |= (1ULL << 4); // PCD

    const size_t slot = aspace - 1;
    g_aspace_pt[slot][(va - kUserVirtBase) >> 12] = pte;
    asm volatile("invlpg (%0)" : : "r"(va) : "memory");
    return true;
}

void aspace_switch(hal::AspaceId aspace) {
    uint64_t cr3 = reinterpret_cast<uint64_t>(&g_kern_pml4[0]);
    if (aspace > 0 && aspace <= kMaxAspaces) {
        cr3 = reinterpret_cast<uint64_t>(&g_aspace_pml4[aspace - 1][0]);
    }
    asm volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
}

void phys_write(hal::PhysAddr pa, const void* src, size_t len) {
    auto* d = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(pa));
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) d[i] = s[i];
}

void phys_zero(hal::PhysAddr pa, size_t len) {
    auto* d = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(pa));
    for (size_t i = 0; i < len; ++i) d[i] = 0;
}

struct [[gnu::packed]] IdtEntry64 {
    uint16_t offset_low, selector;
    uint8_t  ist, type_attr;
    uint16_t offset_mid;
    uint32_t offset_high, zero;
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
    for (uint16_t i = 0; i < 32; ++i) set_idt_gate(static_cast<uint8_t>(i), hal_exc_default_entry, 0x8E);
    set_idt_gate(13, hal_exc_gp_entry, 0x8E);
    set_idt_gate(14, hal_exc_pf_entry, 0x8E);
    void (*const irq_entries[16])() = {
        hal_irq0_entry, hal_irq1_entry, hal_irq2_entry, hal_irq3_entry,
        hal_irq4_entry, hal_irq5_entry, hal_irq6_entry, hal_irq7_entry,
        hal_irq8_entry, hal_irq9_entry, hal_irq10_entry, hal_irq11_entry,
        hal_irq12_entry, hal_irq13_entry, hal_irq14_entry, hal_irq15_entry,
    };
    for (uint8_t i = 0; i < 16; ++i) set_idt_gate(static_cast<uint8_t>(0x20 + i), irq_entries[i], 0x8E);
    set_idt_gate(0x80, hal_syscall_entry, 0xEE);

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
    outb(kPic1Data, 0xFE);
    outb(kPic2Data, 0xFF);
}

uint64_t g_pit_ticks = 0;
uint32_t g_pit_armed_delta = 0;
const hal::KernelCallbacks* g_callbacks = nullptr;

uint64_t timer_now() { return g_pit_ticks; }

void timer_set_next(uint64_t deadline_ticks) {
    uint64_t delta = (deadline_ticks > g_pit_ticks) ? (deadline_ticks - g_pit_ticks) : 1;
    if (delta > 65535) delta = 65535;
    g_pit_armed_delta = static_cast<uint32_t>(delta);
    outb(kPitCmd, 0x30);
    outb(kPitCh0, static_cast<uint8_t>(delta & 0xFF));
    outb(kPitCh0, static_cast<uint8_t>((delta >> 8) & 0xFF));
}

void register_callbacks(const hal::KernelCallbacks* callbacks) { g_callbacks = callbacks; }

bool user_range_valid(hal::VirtAddr addr, size_t len) {
    const uint64_t end = kUserVirtBase + kUserVirtSize;
    return addr >= kUserVirtBase && addr <= end && len <= end - addr;
}

bool copy_from_user(void* dst, hal::VirtAddr src_user, size_t len) {
    if (!user_range_valid(src_user, len)) return false;
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = reinterpret_cast<const uint8_t*>(src_user);
    for (size_t i = 0; i < len; ++i) d[i] = s[i];
    return true;
}

bool copy_to_user(hal::VirtAddr dst_user, const void* src, size_t len) {
    if (!user_range_valid(dst_user, len)) return false;
    auto* d = reinterpret_cast<uint8_t*>(dst_user);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) d[i] = s[i];
    return true;
}

struct TrapFrame64 {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t vector, error_code;
    uint64_t rip, cs, rflags, rsp, ss;
};

static_assert(sizeof(TrapFrame64) <= sizeof(hal::TaskContext), "TaskContext too small");
TrapFrame64* g_current_task = nullptr;
hal::AspaceId g_current_aspace = hal::kInvalidAspace;

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame64*>(ctx->storage);
    auto* bytes = reinterpret_cast<uint8_t*>(f);
    for (size_t i = 0; i < sizeof(TrapFrame64); ++i) bytes[i] = 0;
    f->rip = static_cast<uint64_t>(entry);
    f->cs = 0x23;
    f->rflags = 0x00000202;
    f->rsp = static_cast<uint64_t>(user_sp);
    f->ss = 0x1B;
    f->rdi = static_cast<uint64_t>(arg0);
}

void task_grant_io(hal::TaskContext* ctx) {
    auto* f = reinterpret_cast<TrapFrame64*>(ctx->storage);
    f->rflags |= 0x00003000ULL; // IOPL=3 for authorized Ring-3 driver server
}

void task_set_current(hal::TaskContext* ctx, hal::AspaceId aspace) {
    g_current_task = reinterpret_cast<TrapFrame64*>(ctx->storage);
    g_current_aspace = aspace;
    aspace_switch(aspace);
}

[[noreturn]] void task_run_current() {
    aspace_switch(g_current_aspace);
    hal_enter_user_mode_asm(g_current_task->rip, g_current_task->rsp, g_current_task->rdi);
}

hal::CpuId current_cpu_id() { return 0; }
bool cpu_start(hal::CpuId, void (*)(hal::CpuId)) { return false; }
void ipi_send(hal::CpuId) {}
[[noreturn]] void halt() { for (;;) asm volatile("cli; hlt"); }
[[noreturn]] void cpu_idle() { halt(); }

[[noreturn]] void shutdown() {
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    halt();
}

alignas(16) uint8_t g_efi_mmap_buf[16384];

void exit_uefi_boot_services(EfiHandle image_handle, EfiSystemTable* st) {
    EfiBootServices* bs = st->boot_services;
    for (int attempt = 0; attempt < 4; ++attempt) {
        uint64_t map_size = sizeof(g_efi_mmap_buf), map_key = 0, desc_size = 0;
        uint32_t desc_version = 0;
        if (bs->get_memory_map(&map_size, g_efi_mmap_buf, &map_key, &desc_size, &desc_version) == 0) {
            if (bs->exit_boot_services(image_handle, map_key) == 0) {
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

inline void outl(uint16_t port, uint32_t value) {
    asm volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

inline uint32_t inl(uint16_t port) {
    uint32_t value = 0;
    asm volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    const uint32_t addr = (1u << 31) |
                          (static_cast<uint32_t>(bus) << 16) |
                          (static_cast<uint32_t>(slot) << 11) |
                          (static_cast<uint32_t>(func) << 8) |
                          (offset & 0xFCu);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val) {
    const uint32_t addr = (1u << 31) |
                          (static_cast<uint32_t>(bus) << 16) |
                          (static_cast<uint32_t>(slot) << 11) |
                          (static_cast<uint32_t>(func) << 8) |
                          (offset & 0xFCu);
    outl(0xCF8, addr);
    outl(0xCFC, val);
}

uint32_t probe_virtio_pci_io(uint16_t target_device_id, uint32_t* out_irq) {
    if (out_irq) *out_irq = 0;
    // Ensure PIIX3 PIRQ[A..D] routing (bus 0, dev 1, fn 0, reg 0x60) is enabled for 8259A PIC.
    const uint32_t piix_id = pci_read32(0, 1, 0, 0x00);
    if ((piix_id & 0xFFFFu) == 0x8086u) {
        const uint32_t pirq = pci_read32(0, 1, 0, 0x60);
        if ((pirq & 0x80808080u) != 0) {
            pci_write32(0, 1, 0, 0x60, 0x0B0A0B0Au); // PIRQA=10, PIRQB=11, PIRQC=10, PIRQD=11
            outb(0x4D1, static_cast<uint8_t>(inb(0x4D1) | 0x0Cu)); // Level-triggered IRQ 10 & 11
        }
    }
    for (uint8_t slot = 0; slot < 32; ++slot) {
        const uint32_t id = pci_read32(0, slot, 0, 0x00);
        const uint16_t vendor = static_cast<uint16_t>(id & 0xFFFFu);
        const uint16_t device = static_cast<uint16_t>((id >> 16) & 0xFFFFu);
        if (vendor == 0x1AF4u && device == target_device_id) {
            const uint32_t bar0 = pci_read32(0, slot, 0, 0x10);
            if ((bar0 & 1u) != 0) {
                const uint32_t cmd = pci_read32(0, slot, 0, 0x04);
                pci_write32(0, slot, 0, 0x04, (cmd | 0x05u) & ~(1u << 10)); // I/O Space + Bus Master + IRQ enable
                const uint32_t intr = pci_read32(0, slot, 0, 0x3C);
                uint32_t irq_line = intr & 0xFFu;
                const uint32_t pin = (intr >> 8) & 0xFFu;
                if ((piix_id & 0xFFFFu) == 0x8086u && pin >= 1 && pin <= 4) {
                    const uint32_t pirq_idx = (static_cast<uint32_t>(slot) + pin - 2u) & 3u;
                    const uint32_t routed = (pci_read32(0, 1, 0, 0x60) >> (pirq_idx * 8u)) & 0x0Fu;
                    if (routed > 0 && routed < 16) irq_line = routed;
                }
                if (out_irq && irq_line > 0 && irq_line < 16) {
                    if (irq_line >= 8) {
                        outb(0x4D1, static_cast<uint8_t>(inb(0x4D1) | (1u << (irq_line - 8))));
                    }
                    *out_irq = irq_line;
                }
                return bar0 & ~3u;
            }
        }
    }
    return 0;
}

} // namespace

extern "C" void hal_trap_handler(TrapFrame64* frame) {
    if (g_current_task) *g_current_task = *frame;
    TrapFrame64* caller = g_current_task;

    if (frame->vector == 0x20) {
        g_pit_ticks += g_pit_armed_delta;
        outb(kPic1Cmd, 0x20);
        if (g_callbacks && g_callbacks->on_timer_tick) g_callbacks->on_timer_tick();
        if (g_current_task) *frame = *g_current_task;
        return;
    }

    if (frame->vector >= 0x21 && frame->vector <= 0x2F) {
        const uint32_t irq = static_cast<uint32_t>(frame->vector - 0x20);
        if (irq < 8) {
            outb(kPic1Data, static_cast<uint8_t>(inb(kPic1Data) | (1u << irq)));
        } else {
            outb(kPic2Data, static_cast<uint8_t>(inb(kPic2Data) | (1u << (irq - 8))));
            outb(kPic2Cmd, 0x20);
        }
        outb(kPic1Cmd, 0x20);
        if (g_callbacks && g_callbacks->on_irq) g_callbacks->on_irq(irq);
        if (g_current_task) *frame = *g_current_task;
        return;
    }

    if (frame->vector == 0x80) {
        if (g_callbacks && g_callbacks->on_syscall) {
            intptr_t res = g_callbacks->on_syscall(frame->rax, frame->rdi, frame->rsi, frame->rdx);
            if (caller) caller->rax = static_cast<uint64_t>(res);
            else frame->rax = static_cast<uint64_t>(res);
        } else if (caller) {
            caller->rax = static_cast<uint64_t>(-1);
        }
        if (g_current_task) *frame = *g_current_task;
        return;
    }

    uint64_t cr2 = 0;
    asm volatile("mov %%cr2, %0" : "=r"(cr2));
    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(frame->vector, frame->rip, cr2);
        if (g_current_task) {
            *frame = *g_current_task;
            return;
        }
    }
    halt();
}

extern "C" EfiStatus efi_main(EfiHandle image_handle, EfiSystemTable* system_table) {
    exit_uefi_boot_services(image_handle, system_table);
    asm volatile("cli");

    serial_init();
    init_gdt_and_tss();
    init_paging();
    init_idt_and_pic();

    g_boot_modules[0] = hal::BootModule{
        .name = "cons-srv",
        .data = g_mod_cons_srv_start,
        .size = static_cast<size_t>(g_mod_cons_srv_end - g_mod_cons_srv_start),
    };
    g_boot_modules[1] = hal::BootModule{
        .name = "blk-srv",
        .data = g_mod_blk_srv_start,
        .size = static_cast<size_t>(g_mod_blk_srv_end - g_mod_blk_srv_start),
    };
    g_boot_modules[2] = hal::BootModule{
        .name = "fs-srv",
        .data = g_mod_fs_srv_start,
        .size = static_cast<size_t>(g_mod_fs_srv_end - g_mod_fs_srv_start),
    };
    g_boot_modules[3] = hal::BootModule{
        .name = "net-srv",
        .data = g_mod_net_srv_start,
        .size = static_cast<size_t>(g_mod_net_srv_end - g_mod_net_srv_start),
    };
    g_boot_modules[4] = hal::BootModule{
        .name = "hello",
        .data = g_mod_hello_start,
        .size = static_cast<size_t>(g_mod_hello_end - g_mod_hello_start),
    };
    g_boot_modules[5] = hal::BootModule{
        .name = "sh",
        .data = g_mod_sh_start,
        .size = static_cast<size_t>(g_mod_sh_end - g_mod_sh_start),
    };
    g_boot_modules[6] = hal::BootModule{
        .name = "tmpfs-srv",
        .data = g_mod_tmpfs_srv_start,
        .size = static_cast<size_t>(g_mod_tmpfs_srv_end - g_mod_tmpfs_srv_start),
    };
    g_boot_modules[7] = hal::BootModule{
        .name = "wc",
        .data = g_mod_wc_start,
        .size = static_cast<size_t>(g_mod_wc_end - g_mod_wc_start),
    };

    const hal::HalOps ops{
        .console_putc = console_putc,
        .console_write = console_write,
        .timer_now = timer_now,
        .timer_set_next = timer_set_next,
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
        .task_grant_io = task_grant_io,
        .task_set_current = task_set_current,
        .task_run_current = task_run_current,
        .cpu_id = current_cpu_id,
        .cpu_start = cpu_start,
        .ipi_send = ipi_send,
        .cpu_idle = cpu_idle,
        .halt = halt,
        .shutdown = shutdown,
    };

    uint32_t blk_irq = 0;
    uint32_t net_irq = 0;
    const uint32_t blk_io = probe_virtio_pci_io(0x1001, &blk_irq);
    const uint32_t net_io = probe_virtio_pci_io(0x1000, &net_irq);

    const hal::BootInfo boot{
        .abi_version = hal::kAbiVersion,
        .word_bits = static_cast<uint32_t>(sizeof(hal::Word) * 8),
        .boot_cpu_id = 0,
        .page_size = 4096,
        .platform_blob = reinterpret_cast<hal::PhysAddr>(system_table),
        .timer_freq_hz = kPitBaseHz,
        .user_vbase = kUserVirtBase,
        .user_vsize = kUserVirtSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = g_mem_region_count,
        .modules = g_boot_modules,
        .module_count = 8,
        .cpu_count = 1,
        .console_kind = 3, // kConsoleCom1Io
        .console_io_port = kCom1,
        .console_irq = 4,
        .reserved_pad = 0,
        .console_phys = 0,
        .blk_mmio_phys = 0,
        .net_mmio_phys = 0,
        .blk_io_port = blk_io,
        .net_io_port = net_io,
        .blk_irq = blk_irq,
        .net_irq = net_irq,
        .arch_name = "x86_64",
        .platform_name = "efi",
    };

    kern_main(ops, boot);
}
