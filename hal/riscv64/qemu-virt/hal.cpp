#include "hal/hal.hpp"

extern "C" {
extern char _trap_stack_top[];
extern char _user_start[];
extern char _user_bss_start[];
extern char _user_bss_end[];
extern char _user_stack_top[];
extern char _user_region_end[];

void user_main(uintptr_t task_id);
void hal_trap_entry();
void hal_secondary_start();
[[noreturn]] void hal_enter_user_mode_asm(uintptr_t entry,
                                          uintptr_t user_sp,
                                          uintptr_t trap_stack_top,
                                          uintptr_t arg0);
}

namespace {

// QEMU virt 16550A UART MMIO base address.
constexpr uintptr_t kUartBase = 0x10000000;
constexpr uintptr_t kUartThr = kUartBase + 0x00;
constexpr uintptr_t kUartLsr = kUartBase + 0x05;
constexpr uint8_t kUartLsrThre = 1u << 5;

// QEMU virt aclint-mtimer timebase frequency (10 MHz).
constexpr uint64_t kQemuVirtTimerHz = 10'000'000ULL;

// RISC-V CSR / PTE constants.
constexpr uint64_t kPteV = 1ULL << 0;
constexpr uint64_t kPteR = 1ULL << 1;
constexpr uint64_t kPteW = 1ULL << 2;
constexpr uint64_t kPteX = 1ULL << 3;
constexpr uint64_t kPteU = 1ULL << 4;
constexpr uint64_t kPteA = 1ULL << 6;
constexpr uint64_t kPteD = 1ULL << 7;

constexpr uint64_t kSatpModeSv39 = 8ULL << 60;
constexpr uint64_t kSstatusSie = 1ULL << 1;
constexpr uint64_t kSstatusSum = 1ULL << 18;
constexpr uint64_t kSieSsie = 1ULL << 1;
constexpr uint64_t kSieStie = 1ULL << 5;

constexpr uint64_t kScauseInterrupt = 1ULL << 63;
constexpr uint64_t kScauseSSoft = kScauseInterrupt | 1ULL;
constexpr uint64_t kScauseSTimer = kScauseInterrupt | 5ULL;
constexpr uint64_t kScauseUmodeEcall = 8ULL;

uint32_t g_cpu_count = 1;
hal::CpuId g_boot_hart_id = 0;
uint64_t g_satp_val = 0;

inline hal::CpuId current_cpu_id() {
    uintptr_t tp_val;
    asm volatile("mv %0, tp" : "=r"(tp_val));
    return static_cast<hal::CpuId>(tp_val);
}

alignas(4096) uint64_t g_pt_l2[512];
alignas(4096) uint64_t g_pt_l1[512];
alignas(4096) uint64_t g_pt_l0_dyn[512]; // 2 MiB window at 0x80600000 for dynamic 4 KiB user mappings

constexpr uintptr_t kDynUserBase = 0x80600000;
constexpr size_t kDynUserSize = 2 * 1024 * 1024;

hal::MemRegion g_mem_regions[hal::kMaxMemRegions];
uint32_t g_mem_region_count = 0;

uint32_t bswap32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
}

uint64_t read_be64(const uint8_t* p) {
    uint64_t hi = bswap32(*reinterpret_cast<const uint32_t*>(p));
    uint64_t lo = bswap32(*reinterpret_cast<const uint32_t*>(p + 4));
    return (hi << 32) | lo;
}

bool cstr_starts_with(const char* s, const char* prefix) {
    while (*prefix) {
        if (*s++ != *prefix++) {
            return false;
        }
    }
    return true;
}

bool cstr_eq(const char* a, const char* b) {
    while (*a && *b) {
        if (*a++ != *b++) {
            return false;
        }
    }
    return *a == '\0' && *b == '\0';
}

// Minimal FDT/DTB parser to discover /memory@* reg property (base, size).
void discover_dtb_memory(uintptr_t dtb_addr) {
    g_mem_region_count = 0;
    const uintptr_t reserved_end = 0x80600000; // SBI + kernel + static user

    if (dtb_addr != 0) {
        const auto* hdr = reinterpret_cast<const uint32_t*>(dtb_addr);
        if (bswap32(hdr[0]) == 0xd00dfeedU) {
            const uint32_t off_struct = bswap32(hdr[2]);
            const uint32_t off_strings = bswap32(hdr[3]);
            const auto* p = reinterpret_cast<const uint32_t*>(dtb_addr + off_struct);
            const char* strings = reinterpret_cast<const char*>(dtb_addr + off_strings);

            bool in_memory_node = false;
            bool in_cpus_node = false;
            uint32_t dtb_cpus = 0;
            int depth = 0;
            for (;;) {
                const uint32_t token = bswap32(*p++);
                if (token == 1) { // FDT_BEGIN_NODE
                    const char* name = reinterpret_cast<const char*>(p);
                    if (depth == 1 && cstr_starts_with(name, "memory")) {
                        in_memory_node = true;
                    } else if (depth == 1 && cstr_eq(name, "cpus")) {
                        in_cpus_node = true;
                    } else if (depth == 2 && in_cpus_node && cstr_starts_with(name, "cpu@")) {
                        ++dtb_cpus;
                    }
                    ++depth;
                    size_t len = 0;
                    while (name[len] != '\0') {
                        ++len;
                    }
                    p += (len + 4) / 4;
                } else if (token == 2) { // FDT_END_NODE
                    --depth;
                    if (depth <= 1) {
                        in_memory_node = false;
                        in_cpus_node = false;
                    }
                } else if (token == 3) { // FDT_PROP
                    const uint32_t len = bswap32(*p++);
                    const uint32_t nameoff = bswap32(*p++);
                    const char* prop_name = strings + nameoff;
                    if (in_memory_node && cstr_eq(prop_name, "reg") && len >= 16) {
                        uint64_t base = read_be64(reinterpret_cast<const uint8_t*>(p));
                        uint64_t size = read_be64(reinterpret_cast<const uint8_t*>(p) + 8);
                        uint64_t end = base + size;
                        if (end > reserved_end && g_mem_region_count < hal::kMaxMemRegions) {
                            uint64_t usable_base = base < reserved_end ? reserved_end : base;
                            g_mem_regions[g_mem_region_count++] = hal::MemRegion{
                                .base = usable_base,
                                .size = end - usable_base,
                                .kind = hal::kMemUsable,
                                .reserved = 0,
                            };
                        }
                    }
                    p += (len + 3) / 4;
                } else if (token == 4) { // FDT_NOP
                    continue;
                } else { // FDT_END (9) or unknown
                    break;
                }
            }
            if (dtb_cpus > 0) {
                g_cpu_count = dtb_cpus;
            }
        }
    }

    // Fallback if DTB was absent or unparseable.
    if (g_mem_region_count == 0) {
        g_mem_regions[g_mem_region_count++] = hal::MemRegion{
            .base = reserved_end,
            .size = 64 * 1024 * 1024,
            .kind = hal::kMemUsable,
            .reserved = 0,
        };
    }
}

const hal::KernelCallbacks* g_callbacks = nullptr;

struct TrapFrame {
    uintptr_t ra;
    uintptr_t sp;
    uintptr_t gp;
    uintptr_t tp;
    uintptr_t t0;
    uintptr_t t1;
    uintptr_t t2;
    uintptr_t s0;
    uintptr_t s1;
    uintptr_t a0;
    uintptr_t a1;
    uintptr_t a2;
    uintptr_t a3;
    uintptr_t a4;
    uintptr_t a5;
    uintptr_t a6;
    uintptr_t a7;
    uintptr_t s2;
    uintptr_t s3;
    uintptr_t s4;
    uintptr_t s5;
    uintptr_t s6;
    uintptr_t s7;
    uintptr_t s8;
    uintptr_t s9;
    uintptr_t s10;
    uintptr_t s11;
    uintptr_t t3;
    uintptr_t t4;
    uintptr_t t5;
    uintptr_t t6;
    uintptr_t sepc;
    uintptr_t sstatus;
    uintptr_t scause;
    uintptr_t stval;
};

static_assert(sizeof(TrapFrame) <= sizeof(hal::TaskContext), "TaskContext too small");
TrapFrame* g_current_task = nullptr;

inline uint8_t mmio_read8(uintptr_t addr) {
    return *reinterpret_cast<volatile uint8_t*>(addr);
}

inline void mmio_write8(uintptr_t addr, uint8_t val) {
    *reinterpret_cast<volatile uint8_t*>(addr) = val;
}

void uart_putc_raw(char c) {
    while ((mmio_read8(kUartLsr) & kUartLsrThre) == 0) {
    }
    mmio_write8(kUartThr, static_cast<uint8_t>(c));
}

void console_putc(char c) {
    if (c == '\n') {
        uart_putc_raw('\r');
    }
    uart_putc_raw(c);
}

void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        console_putc(str[i]);
    }
}

uint64_t timer_now() {
    uint64_t t;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

// SBI TIME extension: EID = 0x54494d45 ("TIME"), FID = 0 (sbi_set_timer).
void timer_set_next(uint64_t deadline_ticks) {
    register uintptr_t a0 asm("a0") = static_cast<uintptr_t>(deadline_ticks);
    register uintptr_t a6 asm("a6") = 0;
    register uintptr_t a7 asm("a7") = 0x54494d45;
    asm volatile("ecall"
                 : "+r"(a0)
                 : "r"(a6), "r"(a7)
                 : "memory");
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
    asm volatile("csrs sstatus, %0" : : "r"(kSstatusSum) : "memory");
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = reinterpret_cast<const uint8_t*>(src_user);
    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
    asm volatile("csrc sstatus, %0" : : "r"(kSstatusSum) : "memory");
    return true;
}

bool copy_to_user(hal::VirtAddr dst_user, const void* src, size_t len) {
    if (!user_range_valid(dst_user, len)) {
        return false;
    }
    asm volatile("csrs sstatus, %0" : : "r"(kSstatusSum) : "memory");
    auto* d = reinterpret_cast<uint8_t*>(dst_user);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
    asm volatile("csrc sstatus, %0" : : "r"(kSstatusSum) : "memory");
    return true;
}

[[noreturn]] void halt() {
    for (;;) {
        asm volatile("wfi");
    }
}

// SBI System Reset Extension (SRST): EID = 0x53525354 ("SRST"), FID = 0.
[[noreturn]] void shutdown() {
    register uintptr_t a0 asm("a0") = 0;          // SBI_SRST_RESET_TYPE_SHUTDOWN
    register uintptr_t a1 asm("a1") = 0;          // SBI_SRST_RESET_REASON_NONE
    register uintptr_t a6 asm("a6") = 0;          // FID = 0 (system_reset)
    register uintptr_t a7 asm("a7") = 0x53525354; // EID = SRST
    asm volatile("ecall"
                 : "+r"(a0), "+r"(a1)
                 : "r"(a6), "r"(a7)
                 : "memory");
    halt();
}

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame*>(ctx->storage);
    auto* bytes = reinterpret_cast<uint8_t*>(f);
    for (size_t i = 0; i < sizeof(TrapFrame); ++i) {
        bytes[i] = 0;
    }
    f->sepc = entry;
    f->sp = user_sp;
    f->a0 = arg0;
    f->sstatus = (1ULL << 5); // SPIE=1, SPP=0 (U-mode)
}

void task_set_current(hal::TaskContext* ctx) {
    g_current_task = reinterpret_cast<TrapFrame*>(ctx->storage);
}

// SBI HSM extension: EID = 0x48534D ("HSM"), FID = 0 (hart_start).
bool cpu_start(hal::CpuId target_cpu, void (*entry)(hal::CpuId cpu_id)) {
    register uintptr_t a0 asm("a0") = static_cast<uintptr_t>(target_cpu);
    register uintptr_t a1 asm("a1") = reinterpret_cast<uintptr_t>(&hal_secondary_start);
    register uintptr_t a2 asm("a2") = reinterpret_cast<uintptr_t>(entry);
    register uintptr_t a6 asm("a6") = 0;
    register uintptr_t a7 asm("a7") = 0x48534D;
    asm volatile("ecall"
                 : "+r"(a0), "+r"(a1)
                 : "r"(a2), "r"(a6), "r"(a7)
                 : "memory");
    return a0 == 0;
}

// SBI sPI extension: EID = 0x735049 ("sPI"), FID = 0 (send_ipi).
void ipi_send(hal::CpuId target_cpu) {
    register uintptr_t a0 asm("a0") = (1ULL << target_cpu);
    register uintptr_t a1 asm("a1") = 0; // hart_mask_base = 0
    register uintptr_t a6 asm("a6") = 0;
    register uintptr_t a7 asm("a7") = 0x735049;
    asm volatile("ecall"
                 : "+r"(a0), "+r"(a1)
                 : "r"(a6), "r"(a7)
                 : "memory");
}

[[noreturn]] void cpu_idle() {
    asm volatile("csrs sie, %0" : : "r"(kSieSsie));
    asm volatile("csrs sstatus, %0" : : "r"(kSstatusSie));
    for (;;) {
        asm volatile("wfi");
    }
}

[[noreturn]] void task_run_current() {
    // Enable Supervisor Timer + Software Interrupts before entering U-mode.
    asm volatile("csrs sie, %0" : : "r"(kSieStie | kSieSsie));
    hal_enter_user_mode_asm(g_current_task->sepc, g_current_task->sp,
                            reinterpret_cast<uintptr_t>(_trap_stack_top),
                            g_current_task->a0);
}

uint64_t make_pte(uintptr_t phys, uint64_t flags) {
    return ((static_cast<uint64_t>(phys) >> 12) << 10) | flags;
}

bool mmu_map_user_page(hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    if ((va & 0xFFF) != 0 || (pa & 0xFFF) != 0) {
        return false;
    }
    if (va < kDynUserBase || va >= kDynUserBase + kDynUserSize) {
        return false;
    }
    uint64_t pte_flags = kPteV | kPteU | kPteA | kPteD;
    if (flags & hal::kMapRead)  pte_flags |= kPteR;
    if (flags & hal::kMapWrite) pte_flags |= kPteW;
    if (flags & hal::kMapExec)  pte_flags |= kPteX;

    const size_t idx = (va - kDynUserBase) >> 12;
    g_pt_l0_dyn[idx] = make_pte(static_cast<uintptr_t>(pa), pte_flags);
    asm volatile("sfence.vma %0, zero" : : "r"(va) : "memory");
    return true;
}

void init_sv39_mmu() {
    // L2[0]: 1 GiB identity map for MMIO [0x00000000, 0x40000000), supervisor-only (U=0).
    g_pt_l2[0] = make_pte(0x00000000, kPteV | kPteR | kPteW | kPteA | kPteD);

    // L2[2]: points to L1 covering [0x80000000, 0xc0000000).
    g_pt_l2[2] = make_pte(reinterpret_cast<uintptr_t>(g_pt_l1), kPteV);

    // L1[1]: 2 MiB identity map for kernel + HAL [0x80200000, 0x80400000), supervisor-only (U=0).
    g_pt_l1[1] = make_pte(0x80200000, kPteV | kPteR | kPteW | kPteX | kPteA | kPteD);

    // L1[2]: 2 MiB identity map for isolated user process [0x80400000, 0x80600000), user-accessible (U=1).
    g_pt_l1[2] = make_pte(0x80400000, kPteV | kPteR | kPteW | kPteX | kPteU | kPteA | kPteD);

    // L1[3]: points to L0 page table for dynamic 4 KiB user pages [0x80600000, 0x80800000).
    g_pt_l1[3] = make_pte(reinterpret_cast<uintptr_t>(g_pt_l0_dyn), kPteV);

    const uint64_t satp = kSatpModeSv39 | (reinterpret_cast<uintptr_t>(g_pt_l2) >> 12);
    g_satp_val = satp;
    asm volatile("sfence.vma" ::: "memory");
    asm volatile("csrw satp, %0" : : "r"(satp) : "memory");
    asm volatile("sfence.vma" ::: "memory");
}

void zero_user_bss() {
    for (char* p = _user_bss_start; p < _user_bss_end; ++p) {
        *p = 0;
    }
}

} // namespace

extern "C" void hal_trap_handler(TrapFrame* frame) {
    if (frame->scause == kScauseSSoft) {
        asm volatile("csrc sip, %0" : : "r"(kSieSsie));
        if (g_callbacks && g_callbacks->on_ipi) {
            g_callbacks->on_ipi(current_cpu_id());
        }
        return;
    }

    const bool is_boot_cpu = (current_cpu_id() == g_boot_hart_id);
    if (is_boot_cpu && g_current_task) {
        *g_current_task = *frame;
    }
    TrapFrame* caller = is_boot_cpu ? g_current_task : nullptr;

    if (frame->scause == kScauseSTimer) {
        if (g_callbacks && g_callbacks->on_timer_tick) {
            g_callbacks->on_timer_tick();
        }
        if (is_boot_cpu && g_current_task) {
            *frame = *g_current_task;
        }
        return;
    }

    if (frame->scause == kScauseUmodeEcall) {
        if (caller) {
            caller->sepc += 4;
        } else {
            frame->sepc += 4;
        }
        if (g_callbacks && g_callbacks->on_syscall) {
            intptr_t res = g_callbacks->on_syscall(frame->a7, frame->a0, frame->a1, frame->a2);
            if (caller) {
                caller->a0 = static_cast<uintptr_t>(res);
            } else {
                frame->a0 = static_cast<uintptr_t>(res);
            }
        } else if (caller) {
            caller->a0 = static_cast<uintptr_t>(-1);
        }
        if (is_boot_cpu && g_current_task) {
            *frame = *g_current_task;
        }
        return;
    }

    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(frame->scause, frame->sepc, frame->stval);
    }
    halt();
}

extern "C" [[noreturn]] void hal_secondary_main(uintptr_t hart_id, uintptr_t entry_ptr) {
    asm volatile("mv tp, %0" : : "r"(hart_id));
    asm volatile("sfence.vma" ::: "memory");
    asm volatile("csrw satp, %0" : : "r"(g_satp_val) : "memory");
    asm volatile("sfence.vma" ::: "memory");
    asm volatile("csrw sscratch, zero");
    asm volatile("csrw stvec, %0" : : "r"(reinterpret_cast<uintptr_t>(hal_trap_entry)));

    auto entry = reinterpret_cast<void (*)(hal::CpuId)>(entry_ptr);
    entry(static_cast<hal::CpuId>(hart_id));
    cpu_idle();
}

extern "C" [[noreturn]] void hal_main(uintptr_t hart_id, uintptr_t dtb_addr) {
    g_boot_hart_id = static_cast<hal::CpuId>(hart_id);
    asm volatile("mv tp, %0" : : "r"(hart_id));

    // Parse DTB and zero user BSS while still in bare physical mode, then enable Sv39 isolation.
    discover_dtb_memory(dtb_addr);
    zero_user_bss();
    init_sv39_mmu();

    // Install trap vector and mark sscratch = 0 (currently in S-mode).
    asm volatile("csrw sscratch, zero");
    asm volatile("csrw stvec, %0" : : "r"(reinterpret_cast<uintptr_t>(hal_trap_entry)));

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
        .boot_cpu_id = static_cast<hal::CpuId>(hart_id),
        .page_size = 4096,
        .platform_blob = static_cast<hal::PhysAddr>(dtb_addr),
        .timer_freq_hz = kQemuVirtTimerHz,
        .init_user_entry = reinterpret_cast<hal::VirtAddr>(&user_main),
        .init_user_stack = reinterpret_cast<hal::VirtAddr>(_user_stack_top),
        .init_user_base = reinterpret_cast<hal::VirtAddr>(_user_start),
        .init_user_size = static_cast<size_t>(_user_region_end - _user_start),
        .dynamic_user_base = kDynUserBase,
        .dynamic_user_size = kDynUserSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = g_mem_region_count,
        .cpu_count = g_cpu_count,
        .arch_name = "riscv64",
        .platform_name = "qemu-virt",
    };

    ukernel_main(ops, boot);
}
