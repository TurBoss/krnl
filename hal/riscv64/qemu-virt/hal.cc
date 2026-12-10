#include "hal/hal.h"

extern "C" {
extern char _trap_stack_top[];
extern char _secondary_stack_bottom[];
extern char _secondary_trap_stack_top[];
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

void hal_trap_entry();
void hal_secondary_start();
[[noreturn]] void hal_enter_user_mode_asm(uintptr_t entry,
                                          uintptr_t user_sp,
                                          uintptr_t trap_stack_top,
                                          uintptr_t arg0);
}

namespace {

constexpr uintptr_t kUartBase = 0x10000000;
constexpr uintptr_t kUartThr = kUartBase + 0x00;
constexpr uintptr_t kUartLsr = kUartBase + 0x05;
constexpr uint8_t kUartLsrThre = 1u << 5;

constexpr uint64_t kQemuVirtTimerHz = 10'000'000ULL;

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
constexpr uint64_t kSieSeie = 1ULL << 9;

constexpr uint64_t kScauseInterrupt = 1ULL << 63;
constexpr uint64_t kScauseSSoft = kScauseInterrupt | 1ULL;
constexpr uint64_t kScauseSTimer = kScauseInterrupt | 5ULL;
constexpr uint64_t kScauseSExt = kScauseInterrupt | 9ULL;
constexpr uint64_t kScauseUmodeEcall = 8ULL;

constexpr uintptr_t kPlicBase = 0x0c000000;
constexpr uint32_t kUartIrq = 10;

constexpr uintptr_t kUserVirtBase = 0x0000001000000000ULL; // L2[64] (64 GiB)
constexpr size_t    kUserVirtSize = 2 * 1024 * 1024;       // 2 MiB per-process window (512 x 4 KiB)
constexpr size_t    kMaxAspaces = 12;

uint32_t g_cpu_count = 1;
hal::CpuId g_boot_hart = 0;
uint64_t g_kernel_satp = 0;

// Shared kernel L1 table (covers [0x80000000, 0xc0000000) with 2 MiB supervisor-only pages).
alignas(4096) uint64_t g_kern_l2[512];
alignas(4096) uint64_t g_kern_l1[512];

// Per-process Sv39 page tables (aspace IDs 1..kMaxAspaces).
alignas(4096) uint64_t g_aspace_l2[kMaxAspaces][512];
alignas(4096) uint64_t g_aspace_l1[kMaxAspaces][512];
alignas(4096) uint64_t g_aspace_l0[kMaxAspaces][512];
bool g_aspace_used[kMaxAspaces];

hal::MemRegion g_mem_regions[hal::kMaxMemRegions];
uint32_t g_mem_region_count = 0;
hal::BootModule g_boot_modules[hal::kMaxBootModules];

bool irq_enable(hal::IrqId irq) {
    if (irq == 0 || irq >= 64) return false;
    const uintptr_t ctx = 2u * g_boot_hart + 1u;
    *reinterpret_cast<volatile uint32_t*>(kPlicBase + irq * 4) = 1;
    volatile uint32_t* en = reinterpret_cast<volatile uint32_t*>(kPlicBase + 0x2000 + ctx * 0x80 + (irq / 32) * 4);
    *en |= (1u << (irq % 32));
    *reinterpret_cast<volatile uint32_t*>(kPlicBase + 0x200000 + ctx * 0x1000) = 0;
    asm volatile("csrs sie, %0" : : "r"(kSieSeie));
    return true;
}

hal::PhysAddr probe_virtio_mmio(uint32_t want_dev_id) {
    for (uint32_t i = 0; i < 8; ++i) {
        const uintptr_t base = 0x10001000ULL + static_cast<uintptr_t>(i) * 0x1000ULL;
        const uint32_t magic = *reinterpret_cast<volatile uint32_t*>(base + 0x00);
        const uint32_t dev_id = *reinterpret_cast<volatile uint32_t*>(base + 0x08);
        if (magic == 0x74726976u && dev_id == want_dev_id) {
            return static_cast<hal::PhysAddr>(base);
        }
    }
    return 0;
}

inline hal::CpuId current_cpu_id() {
    uintptr_t tp_val;
    asm volatile("mv %0, tp" : "=r"(tp_val));
    return static_cast<hal::CpuId>(tp_val);
}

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
        if (*s++ != *prefix++) return false;
    }
    return true;
}

bool cstr_eq(const char* a, const char* b) {
    while (*a && *b) {
        if (*a++ != *b++) return false;
    }
    return *a == '\0' && *b == '\0';
}

void discover_dtb(uintptr_t dtb_addr) {
    g_mem_region_count = 0;
    const uintptr_t reserved_end = 0x80600000;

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
                if (token == 1) {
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
                    while (name[len] != '\0') ++len;
                    p += (len + 4) / 4;
                } else if (token == 2) {
                    --depth;
                    if (depth <= 1) {
                        in_memory_node = false;
                        in_cpus_node = false;
                    }
                } else if (token == 3) {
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
                } else if (token == 4) {
                    continue;
                } else {
                    break;
                }
            }
            if (dtb_cpus > 0) g_cpu_count = dtb_cpus;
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
    if (c == '\n') uart_putc_raw('\r');
    uart_putc_raw(c);
}

void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) console_putc(str[i]);
}

uint64_t timer_now() {
    uint64_t t;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

void timer_set_next(uint64_t deadline_ticks) {
    register uintptr_t a0 asm("a0") = static_cast<uintptr_t>(deadline_ticks);
    register uintptr_t a6 asm("a6") = 0;
    register uintptr_t a7 asm("a7") = 0x54494d45;
    asm volatile("ecall" : "+r"(a0) : "r"(a6), "r"(a7) : "memory");
}

uint64_t make_pte(uintptr_t phys, uint64_t flags) {
    return ((static_cast<uint64_t>(phys) >> 12) << 10) | flags;
}

void init_sv39_mmu() {
    // L2[0]: 1 GiB MMIO [0x00000000, 0x40000000), supervisor-only (U=0).
    g_kern_l2[0] = make_pte(0x00000000, kPteV | kPteR | kPteW | kPteA | kPteD);
    // L2[2]: 1 GiB RAM [0x80000000, 0xc0000000), 2 MiB supervisor-only pages (skipping OpenSBI at L1[0]).
    g_kern_l2[2] = make_pte(reinterpret_cast<uintptr_t>(g_kern_l1), kPteV);
    for (size_t i = 1; i < 64; ++i) { // 126 MiB RAM identity-mapped for kernel + phys_write
        g_kern_l1[i] = make_pte(0x80000000ULL + i * 0x200000ULL,
                                kPteV | kPteR | kPteW | kPteX | kPteA | kPteD);
    }

    g_kernel_satp = kSatpModeSv39 | (reinterpret_cast<uintptr_t>(g_kern_l2) >> 12);
    asm volatile("sfence.vma" ::: "memory");
    asm volatile("csrw satp, %0" : : "r"(g_kernel_satp) : "memory");
    asm volatile("sfence.vma" ::: "memory");
}

hal::AspaceId aspace_create() {
    size_t slot = kMaxAspaces;
    for (size_t i = 0; i < kMaxAspaces; ++i) {
        if (!g_aspace_used[i]) { slot = i; break; }
    }
    if (slot == kMaxAspaces) return hal::kInvalidAspace;
    g_aspace_used[slot] = true;
    for (size_t i = 0; i < 512; ++i) {
        g_aspace_l2[slot][i] = g_kern_l2[i];
        g_aspace_l1[slot][i] = 0;
        g_aspace_l0[slot][i] = 0;
    }
    // Wire L2[64] (0x1000000000) -> L1[0] -> L0[0..511] for private 2 MiB user space.
    g_aspace_l2[slot][64] = make_pte(reinterpret_cast<uintptr_t>(g_aspace_l1[slot]), kPteV);
    g_aspace_l1[slot][0] = make_pte(reinterpret_cast<uintptr_t>(g_aspace_l0[slot]), kPteV);
    return static_cast<hal::AspaceId>(slot + 1);
}

void aspace_destroy(hal::AspaceId aspace) {
    if (aspace == 0 || aspace > kMaxAspaces) return;
    const size_t slot = aspace - 1;
    for (size_t i = 0; i < 512; ++i) g_aspace_l0[slot][i] = 0;
    g_aspace_used[slot] = false;
    asm volatile("sfence.vma" ::: "memory");
}

bool aspace_map_page(hal::AspaceId aspace, hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    if (aspace == 0 || aspace > kMaxAspaces) return false;
    if ((va & 0xFFF) != 0 || (pa & 0xFFF) != 0) return false;
    if (va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;

    uint64_t pte_flags = kPteV | kPteU | kPteA | kPteD;
    if (flags & hal::kMapRead)  pte_flags |= kPteR;
    if (flags & hal::kMapWrite) pte_flags |= kPteW;
    if (flags & hal::kMapExec)  pte_flags |= kPteX;

    const size_t slot = aspace - 1;
    const size_t idx = (va - kUserVirtBase) >> 12;
    g_aspace_l0[slot][idx] = make_pte(static_cast<uintptr_t>(pa), pte_flags);
    asm volatile("sfence.vma" ::: "memory");
    return true;
}

void aspace_switch(hal::AspaceId aspace) {
    uint64_t satp = g_kernel_satp;
    if (aspace > 0 && aspace <= kMaxAspaces) {
        const size_t slot = aspace - 1;
        satp = kSatpModeSv39 | (static_cast<uint64_t>(aspace) << 44) |
               (reinterpret_cast<uintptr_t>(g_aspace_l2[slot]) >> 12);
    }
    asm volatile("csrw satp, %0; sfence.vma" : : "r"(satp) : "memory");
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

bool user_range_valid(hal::VirtAddr addr, size_t len) {
    const uintptr_t end = kUserVirtBase + kUserVirtSize;
    return addr >= kUserVirtBase && addr <= end && len <= end - addr;
}

bool copy_from_user(void* dst, hal::VirtAddr src_user, size_t len) {
    if (!user_range_valid(src_user, len)) return false;
    asm volatile("csrs sstatus, %0" : : "r"(kSstatusSum) : "memory");
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = reinterpret_cast<const uint8_t*>(src_user);
    for (size_t i = 0; i < len; ++i) d[i] = s[i];
    asm volatile("csrc sstatus, %0" : : "r"(kSstatusSum) : "memory");
    return true;
}

bool copy_to_user(hal::VirtAddr dst_user, const void* src, size_t len) {
    if (!user_range_valid(dst_user, len)) return false;
    asm volatile("csrs sstatus, %0" : : "r"(kSstatusSum) : "memory");
    auto* d = reinterpret_cast<uint8_t*>(dst_user);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) d[i] = s[i];
    asm volatile("csrc sstatus, %0" : : "r"(kSstatusSum) : "memory");
    return true;
}

struct TrapFrame {
    uintptr_t ra, sp, gp, tp, t0, t1, t2, s0, s1;
    uintptr_t a0, a1, a2, a3, a4, a5, a6, a7;
    uintptr_t s2, s3, s4, s5, s6, s7, s8, s9, s10, s11;
    uintptr_t t3, t4, t5, t6;
    uintptr_t sepc, sstatus, scause, stval;
};

static_assert(sizeof(TrapFrame) <= sizeof(hal::TaskContext), "TaskContext too small");
const hal::KernelCallbacks* g_callbacks = nullptr;
TrapFrame* g_current_task[2] = {nullptr, nullptr};
hal::AspaceId g_current_aspace[2] = {hal::kInvalidAspace, hal::kInvalidAspace};

void register_callbacks(const hal::KernelCallbacks* callbacks) {
    g_callbacks = callbacks;
}

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame*>(ctx->storage);
    auto* bytes = reinterpret_cast<uint8_t*>(f);
    for (size_t i = 0; i < sizeof(TrapFrame); ++i) bytes[i] = 0;
    f->sepc = entry;
    f->sp = user_sp;
    f->a0 = arg0;
    f->sstatus = (1ULL << 5); // SPIE=1, SPP=0
}

void task_grant_io(hal::TaskContext* /*ctx*/) {}

void task_set_current(hal::TaskContext* ctx, hal::AspaceId aspace) {
    const uint32_t cpu = current_cpu_id() & 1u;
    g_current_task[cpu] = reinterpret_cast<TrapFrame*>(ctx->storage);
    g_current_aspace[cpu] = aspace;
    aspace_switch(aspace);
}

[[noreturn]] void task_run_current() {
    const uint32_t cpu = current_cpu_id() & 1u;
    aspace_switch(g_current_aspace[cpu]);
    const uintptr_t trap_sp = (current_cpu_id() == g_boot_hart)
        ? reinterpret_cast<uintptr_t>(_trap_stack_top)
        : reinterpret_cast<uintptr_t>(_secondary_trap_stack_top);
    asm volatile("csrs sie, %0" : : "r"(kSieStie | kSieSsie));
    hal_enter_user_mode_asm(g_current_task[cpu]->sepc, g_current_task[cpu]->sp,
                            trap_sp, g_current_task[cpu]->a0);
}

bool cpu_start(hal::CpuId target_cpu, void (*entry)(hal::CpuId cpu_id)) {
    register uintptr_t a0 asm("a0") = static_cast<uintptr_t>(target_cpu);
    register uintptr_t a1 asm("a1") = reinterpret_cast<uintptr_t>(&hal_secondary_start);
    register uintptr_t a2 asm("a2") = reinterpret_cast<uintptr_t>(entry);
    register uintptr_t a6 asm("a6") = 0;
    register uintptr_t a7 asm("a7") = 0x48534D;
    asm volatile("ecall" : "+r"(a0), "+r"(a1) : "r"(a2), "r"(a6), "r"(a7) : "memory");
    return a0 == 0;
}

void ipi_send(hal::CpuId target_cpu) {
    register uintptr_t a0 asm("a0") = (1ULL << target_cpu);
    register uintptr_t a1 asm("a1") = 0;
    register uintptr_t a6 asm("a6") = 0;
    register uintptr_t a7 asm("a7") = 0x735049;
    asm volatile("ecall" : "+r"(a0), "+r"(a1) : "r"(a6), "r"(a7) : "memory");
}

[[noreturn]] void halt() {
    for (;;) asm volatile("wfi");
}

[[noreturn]] void cpu_idle() {
    asm volatile("csrs sie, %0" : : "r"(kSieSsie));
    asm volatile("csrs sstatus, %0" : : "r"(kSstatusSie));
    for (;;) asm volatile("wfi");
}

[[noreturn]] void shutdown() {
    register uintptr_t a0 asm("a0") = 0;
    register uintptr_t a1 asm("a1") = 0;
    register uintptr_t a6 asm("a6") = 0;
    register uintptr_t a7 asm("a7") = 0x53525354;
    asm volatile("ecall" : "+r"(a0), "+r"(a1) : "r"(a6), "r"(a7) : "memory");
    halt();
}

} // namespace

extern "C" void hal_trap_handler(TrapFrame* frame) {
    // Restore authoritative kernel hart ID into tp from the per-core kernel stack.
    const bool is_secondary = reinterpret_cast<uintptr_t>(frame) >=
                              reinterpret_cast<uintptr_t>(_secondary_stack_bottom);
    const uintptr_t hart = is_secondary ? (g_boot_hart ^ 1u) : g_boot_hart;
    asm volatile("mv tp, %0" : : "r"(hart));

    if (frame->scause == kScauseSSoft) {
        asm volatile("csrc sip, %0" : : "r"(kSieSsie));
        if (g_callbacks && g_callbacks->on_ipi) {
            g_callbacks->on_ipi(current_cpu_id());
        }
        return;
    }

    if (frame->scause == kScauseSExt) {
        const uintptr_t ctx = 2u * g_boot_hart + 1u;
        volatile uint32_t* claim = reinterpret_cast<volatile uint32_t*>(kPlicBase + 0x200000 + ctx * 0x1000 + 4);
        const uint32_t irq = *claim;
        if (irq != 0 && irq < 64) {
            // Mask level-triggered IRQ until user driver clears device & calls kIrqWait.
            volatile uint32_t* en = reinterpret_cast<volatile uint32_t*>(kPlicBase + 0x2000 + ctx * 0x80 + (irq / 32) * 4);
            *en &= ~(1u << (irq % 32));
            if (g_callbacks && g_callbacks->on_irq) {
                g_callbacks->on_irq(irq);
            }
        }
        *claim = irq;
        return;
    }

    const uint32_t cpu = current_cpu_id() & 1u;
    if (g_current_task[cpu]) *g_current_task[cpu] = *frame;
    TrapFrame* caller = g_current_task[cpu];

    if (frame->scause == kScauseSTimer) {
        if (g_callbacks && g_callbacks->on_timer_tick) g_callbacks->on_timer_tick();
        if (g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (frame->scause == kScauseUmodeEcall) {
        if (caller) caller->sepc += 4;
        else frame->sepc += 4;
        if (g_callbacks && g_callbacks->on_syscall) {
            intptr_t res = g_callbacks->on_syscall(frame->a7, frame->a0, frame->a1, frame->a2);
            if (caller) caller->a0 = static_cast<uintptr_t>(res);
            else frame->a0 = static_cast<uintptr_t>(res);
        } else if (caller) {
            caller->a0 = static_cast<uintptr_t>(-1);
        }
        if (g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(frame->scause, frame->sepc, frame->stval);
        if (g_current_task[cpu]) {
            *frame = *g_current_task[cpu];
            return;
        }
    }
    halt();
}

extern "C" [[noreturn]] void hal_secondary_main(uintptr_t hart_id, uintptr_t entry_ptr) {
    asm volatile("mv tp, %0" : : "r"(hart_id));
    asm volatile("sfence.vma" ::: "memory");
    asm volatile("csrw satp, %0" : : "r"(g_kernel_satp) : "memory");
    asm volatile("sfence.vma" ::: "memory");
    asm volatile("csrw sscratch, zero");
    asm volatile("csrw stvec, %0" : : "r"(reinterpret_cast<uintptr_t>(hal_trap_entry)));

    auto entry = reinterpret_cast<void (*)(hal::CpuId)>(entry_ptr);
    entry(static_cast<hal::CpuId>(hart_id));
    cpu_idle();
}

extern "C" [[noreturn]] void hal_main(uintptr_t hart_id, uintptr_t dtb_addr) {
    g_boot_hart = static_cast<hal::CpuId>(hart_id);
    asm volatile("mv tp, %0" : : "r"(hart_id));

    discover_dtb(dtb_addr);
    init_sv39_mmu();

    asm volatile("csrw sscratch, zero");
    asm volatile("csrw stvec, %0" : : "r"(reinterpret_cast<uintptr_t>(hal_trap_entry)));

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

    const hal::PhysAddr blk_phys = probe_virtio_mmio(2);
    const hal::PhysAddr net_phys = probe_virtio_mmio(1);
    const uint32_t blk_irq = blk_phys ? static_cast<uint32_t>(1 + ((blk_phys - 0x10001000ULL) / 0x1000ULL)) : 0;
    const uint32_t net_irq = net_phys ? static_cast<uint32_t>(1 + ((net_phys - 0x10001000ULL) / 0x1000ULL)) : 0;

    const hal::BootInfo boot{
        .abi_version = hal::kAbiVersion,
        .word_bits = static_cast<uint32_t>(sizeof(hal::Word) * 8),
        .boot_cpu_id = static_cast<hal::CpuId>(hart_id),
        .page_size = 4096,
        .platform_blob = static_cast<hal::PhysAddr>(dtb_addr),
        .timer_freq_hz = kQemuVirtTimerHz,
        .user_vbase = kUserVirtBase,
        .user_vsize = kUserVirtSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = g_mem_region_count,
        .modules = g_boot_modules,
        .module_count = 8,
        .cpu_count = g_cpu_count,
        .console_kind = 1, // kConsole16550Mmio
        .console_io_port = 0,
        .console_irq = kUartIrq,
        .reserved_pad = 0,
        .console_phys = kUartBase,
        .blk_mmio_phys = blk_phys,
        .net_mmio_phys = net_phys,
        .blk_io_port = 0,
        .net_io_port = 0,
        .blk_irq = blk_irq,
        .net_irq = net_irq,
        .arch_name = "riscv64",
        .platform_name = "qemu-virt",
    };

    kern_main(ops, boot);
}
