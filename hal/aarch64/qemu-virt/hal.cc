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

void hal_vectors();
void hal_secondary_start();
[[noreturn]] void hal_enter_user_mode_asm(uint64_t entry, uint64_t user_sp, uint64_t arg0);
}

namespace {

constexpr uintptr_t kUartBase = 0x09000000;
constexpr uintptr_t kUartDr   = kUartBase + 0x00;
constexpr uintptr_t kUartFr   = kUartBase + 0x18;
constexpr uint32_t  kUartFrTxff = 1u << 5;

constexpr uintptr_t kGicdBase      = 0x08000000;
constexpr uintptr_t kGicdCtlr      = kGicdBase + 0x000;
constexpr uintptr_t kGicdIsenabler = kGicdBase + 0x100;
constexpr uintptr_t kGicdSgir      = kGicdBase + 0xF00;

constexpr uintptr_t kGiccBase = 0x08010000;
constexpr uintptr_t kGiccCtlr = kGiccBase + 0x000;
constexpr uintptr_t kGiccPmr  = kGiccBase + 0x004;
constexpr uintptr_t kGiccIar  = kGiccBase + 0x00C;
constexpr uintptr_t kGiccEoir = kGiccBase + 0x010;

constexpr uint32_t kIpiSgi   = 0;
constexpr uint32_t kTimerIrq = 30;
constexpr uint32_t kUartIrq  = 33; // PL011 UART0 SPI 1 (32 + 1)

uint32_t g_cpu_count = 1;

inline hal::CpuId current_cpu_id() {
    uint64_t mpidr;
    asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    return static_cast<hal::CpuId>(mpidr & 0xFFu);
}

constexpr uintptr_t kUserVirtBase = 0x0000001000000000ULL; // L1[64] (64 GiB)
constexpr size_t    kUserVirtSize = 2 * 1024 * 1024;
constexpr size_t    kMaxAspaces = 12;

inline uint32_t mmio_read32(uintptr_t addr) {
    return *reinterpret_cast<volatile uint32_t*>(addr);
}

inline void mmio_write32(uintptr_t addr, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(addr) = val;
}

void uart_putc_raw(char c) {
    while ((mmio_read32(kUartFr) & kUartFrTxff) != 0) {}
    mmio_write32(kUartDr, static_cast<uint32_t>(static_cast<uint8_t>(c)));
}

void console_putc(char c) {
    if (c == '\n') uart_putc_raw('\r');
    uart_putc_raw(c);
}

void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) console_putc(str[i]);
}

uint64_t timer_freq() {
    uint64_t f;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f;
}

uint64_t timer_now() {
    uint64_t t;
    asm volatile("mrs %0, cntpct_el0" : "=r"(t));
    return t;
}

void timer_set_next(uint64_t deadline_ticks) {
    asm volatile("msr cntp_cval_el0, %0" : : "r"(deadline_ticks));
    uint64_t ctl = 1;
    asm volatile("msr cntp_ctl_el0, %0" : : "r"(ctl));
    asm volatile("isb");
}

hal::MemRegion g_mem_regions[hal::kMaxMemRegions];
uint32_t g_mem_region_count = 0;
hal::BootModule g_boot_modules[hal::kMaxBootModules];

bool irq_enable(hal::IrqId irq) {
    if (irq >= 128) return false;
    if (irq >= 32) {
        // Route SPI to CPU 0 in GICD_ITARGETSR (byte-accessible) and set priority in GICD_IPRIORITYR.
        const uintptr_t target_reg = kGicdBase + 0x800 + (irq & ~3u);
        const uint32_t shift = (irq & 3u) * 8u;
        uint32_t t = mmio_read32(target_reg);
        t = (t & ~(0xFFu << shift)) | (0x01u << shift);
        mmio_write32(target_reg, t);

        const uintptr_t prio_reg = kGicdBase + 0x400 + (irq & ~3u);
        uint32_t p = mmio_read32(prio_reg);
        p = (p & ~(0xFFu << shift)) | (0x80u << shift);
        mmio_write32(prio_reg, p);
    }
    mmio_write32(kGicdIsenabler + (irq / 32) * 4, 1u << (irq % 32));
    return true;
}

hal::PhysAddr probe_virtio_mmio(uint32_t want_dev_id) {
    for (uint32_t i = 0; i < 32; ++i) {
        const uintptr_t base = 0x0a000000ULL + static_cast<uintptr_t>(i) * 0x200ULL;
        const uint32_t magic = mmio_read32(base + 0x00);
        const uint32_t dev_id = mmio_read32(base + 0x08);
        if (magic == 0x74726976u && dev_id == want_dev_id) {
            return static_cast<hal::PhysAddr>(base);
        }
    }
    return 0;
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

void discover_dtb_memory(uintptr_t dtb_addr) {
    g_mem_region_count = 0;
    const uintptr_t reserved_end = 0x40600000;
    if (dtb_addr == 0) {
        dtb_addr = 0x40000000; // QEMU virt places DTB at start of RAM when booting ELF directly
    }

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
                    if (depth == 1 && cstr_starts_with(name, "memory")) in_memory_node = true;
                    else if (depth == 1 && cstr_eq(name, "cpus")) in_cpus_node = true;
                    else if (depth == 2 && in_cpus_node && cstr_starts_with(name, "cpu@")) ++dtb_cpus;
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

alignas(4096) uint64_t g_kern_l1[512];
alignas(4096) uint64_t g_kern_l2[512];
alignas(4096) uint64_t g_aspace_l1[kMaxAspaces][512];
alignas(4096) uint64_t g_aspace_l2[kMaxAspaces][512];
alignas(4096) uint64_t g_aspace_l3[kMaxAspaces][512];
bool g_aspace_used[kMaxAspaces];

constexpr uint64_t kDescValid = 1ULL << 0;
constexpr uint64_t kDescTable = 1ULL << 1;
constexpr uint64_t kDescPage  = 1ULL << 1;
constexpr uint64_t kAttrDev   = 0ULL << 2;
constexpr uint64_t kAttrNorm  = 1ULL << 2;
constexpr uint64_t kApEl1Rw   = 0ULL << 6;
constexpr uint64_t kApEl0Rw   = 1ULL << 6;
constexpr uint64_t kShInner   = 3ULL << 8;
constexpr uint64_t kAf        = 1ULL << 10;
constexpr uint64_t kPxn       = 1ULL << 53;
constexpr uint64_t kUxn       = 1ULL << 54;

void init_aarch64_mmu() {
    g_kern_l1[0] = 0x00000000ULL | kDescValid | kAttrDev | kApEl1Rw | kAf | kPxn | kUxn;
    g_kern_l1[1] = reinterpret_cast<uint64_t>(&g_kern_l2[0]) | kDescValid | kDescTable;
    for (size_t i = 0; i < 64; ++i) { // 128 MiB RAM identity-mapped EL1-only
        g_kern_l2[i] = (0x40000000ULL + i * 0x200000ULL) |
                       kDescValid | kAttrNorm | kApEl1Rw | kShInner | kAf | kUxn;
    }

    const uint64_t mair = 0x000000000000FF00ULL;
    const uint64_t tcr = (25ULL << 0) | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) |
                         (0ULL << 14) | (1ULL << 23) | (2ULL << 32);

    asm volatile("msr mair_el1, %0" : : "r"(mair));
    asm volatile("msr tcr_el1, %0" : : "r"(tcr));
    asm volatile("msr ttbr0_el1, %0" : : "r"(reinterpret_cast<uint64_t>(&g_kern_l1[0])));
    asm volatile("isb");

    uint64_t sctlr;
    asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr |= (1ULL << 0) | (1ULL << 2) | (1ULL << 12);
    asm volatile("msr sctlr_el1, %0" : : "r"(sctlr));
    asm volatile("isb");
}

hal::AspaceId aspace_create() {
    size_t slot = kMaxAspaces;
    for (size_t i = 0; i < kMaxAspaces; ++i) {
        if (!g_aspace_used[i]) { slot = i; break; }
    }
    if (slot == kMaxAspaces) return hal::kInvalidAspace;
    g_aspace_used[slot] = true;
    for (size_t i = 0; i < 512; ++i) {
        g_aspace_l1[slot][i] = g_kern_l1[i];
        g_aspace_l2[slot][i] = 0;
        g_aspace_l3[slot][i] = 0;
    }
    g_aspace_l1[slot][64] = reinterpret_cast<uint64_t>(&g_aspace_l2[slot][0]) | kDescValid | kDescTable;
    g_aspace_l2[slot][0] = reinterpret_cast<uint64_t>(&g_aspace_l3[slot][0]) | kDescValid | kDescTable;
    return static_cast<hal::AspaceId>(slot + 1);
}

void aspace_destroy(hal::AspaceId aspace) {
    if (aspace == 0 || aspace > kMaxAspaces) return;
    const size_t slot = aspace - 1;
    for (size_t i = 0; i < 512; ++i) g_aspace_l3[slot][i] = 0;
    g_aspace_used[slot] = false;
    asm volatile("dsb ish; tlbi vmalle1; dsb ish; isb" ::: "memory");
}

bool aspace_map_page(hal::AspaceId aspace, hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    if (aspace == 0 || aspace > kMaxAspaces) return false;
    if ((va & 0xFFF) != 0 || (pa & 0xFFF) != 0) return false;
    if (va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;

    uint64_t attr = (flags & hal::kMapDevice) ? kAttrDev : (kAttrNorm | kShInner);
    uint64_t pte = pa | kDescValid | kDescPage | attr | kApEl0Rw | kAf;
    if ((flags & hal::kMapExec) == 0) pte |= kUxn | kPxn;

    const size_t slot = aspace - 1;
    const size_t idx = (va - kUserVirtBase) >> 12;
    g_aspace_l3[slot][idx] = pte;
    asm volatile("dsb ishst; tlbi vmalle1; dsb ish; isb" ::: "memory");
    return true;
}

void aspace_switch(hal::AspaceId aspace) {
    uint64_t ttbr = reinterpret_cast<uint64_t>(&g_kern_l1[0]);
    if (aspace > 0 && aspace <= kMaxAspaces) {
        const size_t slot = aspace - 1;
        ttbr = (static_cast<uint64_t>(aspace) << 48) | reinterpret_cast<uint64_t>(&g_aspace_l1[slot][0]);
    }
    asm volatile("msr ttbr0_el1, %0; isb; tlbi vmalle1; dsb ish; isb" : : "r"(ttbr) : "memory");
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

void init_gicv2() {
    mmio_write32(kGicdCtlr, 1);
    mmio_write32(kGicdIsenabler, (1u << kTimerIrq) | (1u << kIpiSgi));
    mmio_write32(kGiccPmr, 0xFF);
    mmio_write32(kGiccCtlr, 1);
}

struct TrapFrame {
    uint64_t x[31];
    uint64_t sp_el0;
    uint64_t elr_el1;
    uint64_t spsr_el1;
};

static_assert(sizeof(TrapFrame) <= sizeof(hal::TaskContext), "TaskContext too small");
const hal::KernelCallbacks* g_callbacks = nullptr;
TrapFrame* g_current_task[2] = {nullptr, nullptr};
hal::AspaceId g_current_aspace[2] = {hal::kInvalidAspace, hal::kInvalidAspace};

void register_callbacks(const hal::KernelCallbacks* callbacks) {
    g_callbacks = callbacks;
}

bool user_range_valid(hal::VirtAddr addr, size_t len) {
    const uintptr_t end = kUserVirtBase + kUserVirtSize;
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

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame*>(ctx->storage);
    auto* bytes = reinterpret_cast<uint8_t*>(f);
    for (size_t i = 0; i < sizeof(TrapFrame); ++i) bytes[i] = 0;
    f->x[0] = arg0;
    f->sp_el0 = user_sp;
    f->elr_el1 = entry;
    f->spsr_el1 = 0;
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
    hal_enter_user_mode_asm(g_current_task[cpu]->elr_el1, g_current_task[cpu]->sp_el0, g_current_task[cpu]->x[0]);
}

// PSCI CPU_ON (0xC4000003) via HVC.
bool cpu_start(hal::CpuId target_cpu, void (*entry)(hal::CpuId)) {
    register uint64_t x0 asm("x0") = 0xC4000003ULL;
    register uint64_t x1 asm("x1") = static_cast<uint64_t>(target_cpu);
    register uint64_t x2 asm("x2") = reinterpret_cast<uint64_t>(&hal_secondary_start);
    register uint64_t x3 asm("x3") = reinterpret_cast<uint64_t>(entry);
    asm volatile("hvc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0 == 0;
}

// GICv2 Software Generated Interrupt (SGI 0) to target CPU.
void ipi_send(hal::CpuId target_cpu) {
    asm volatile("dsb ishst" ::: "memory");
    mmio_write32(kGicdSgir, (1u << (16u + target_cpu)) | kIpiSgi);
}

[[noreturn]] void halt() { for (;;) asm volatile("wfe"); }

[[noreturn]] void cpu_idle() {
    asm volatile("msr daifclr, #2; isb"); // Unmask IRQ
    for (;;) asm volatile("wfi");
}

[[noreturn]] void shutdown() {
    register uint64_t x0 asm("x0") = 0x84000008ULL;
    asm volatile("hvc #0" : "+r"(x0) :: "memory");
    halt();
}

} // namespace

extern "C" void hal_trap_handler(TrapFrame* frame, uint64_t kind) {
    const uint32_t cpu = current_cpu_id() & 1u;
    if (g_current_task[cpu] && (kind == 0 || kind == 1)) *g_current_task[cpu] = *frame;
    TrapFrame* caller = (kind == 0 || kind == 1) ? g_current_task[cpu] : nullptr;

    if (kind == 1 || kind == 3) {
        const uint32_t iar = mmio_read32(kGiccIar);
        const uint32_t irq = iar & 0x3FFu;
        if (irq == kIpiSgi && g_callbacks && g_callbacks->on_ipi) {
            g_callbacks->on_ipi(current_cpu_id());
        } else if (irq == kTimerIrq && g_callbacks && g_callbacks->on_timer_tick) {
            g_callbacks->on_timer_tick();
        } else if (irq < 1020 && g_callbacks && g_callbacks->on_irq) {
            // Mask level-triggered SPI in GICD until user driver clears device & calls kIrqWait.
            if (irq < 128) {
                mmio_write32(kGicdBase + 0x180 + (irq / 32) * 4, 1u << (irq % 32));
            }
            g_callbacks->on_irq(irq);
        }
        mmio_write32(kGiccEoir, iar);
        if (caller && g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    uint64_t esr = 0, far = 0;
    asm volatile("mrs %0, esr_el1" : "=r"(esr));
    asm volatile("mrs %0, far_el1" : "=r"(far));
    const uint32_t ec = static_cast<uint32_t>((esr >> 26) & 0x3Fu);

    if (kind == 0 && ec == 0x15u) {
        if (g_callbacks && g_callbacks->on_syscall) {
            intptr_t res = g_callbacks->on_syscall(frame->x[8], frame->x[0], frame->x[1], frame->x[2]);
            if (caller) caller->x[0] = static_cast<uint64_t>(res);
            else frame->x[0] = static_cast<uint64_t>(res);
        }
        if (caller && g_current_task[cpu]) *frame = *g_current_task[cpu];
        return;
    }

    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(esr, frame->elr_el1, far);
        if (g_current_task[cpu]) {
            *frame = *g_current_task[cpu];
            return;
        }
    }
    halt();
}

extern "C" [[noreturn]] void hal_secondary_main(uintptr_t entry_ptr) {
    // Enable the same 39-bit EL1 MMU configuration on secondary core.
    const uint64_t mair = 0x000000000000FF00ULL;
    const uint64_t tcr = (25ULL << 0) | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) |
                         (0ULL << 14) | (1ULL << 23) | (2ULL << 32);
    asm volatile("msr mair_el1, %0" : : "r"(mair));
    asm volatile("msr tcr_el1, %0" : : "r"(tcr));
    asm volatile("msr ttbr0_el1, %0; isb" : : "r"(reinterpret_cast<uint64_t>(&g_kern_l1[0])));
    uint64_t sctlr;
    asm volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    sctlr |= (1ULL << 0) | (1ULL << 2) | (1ULL << 12);
    asm volatile("msr sctlr_el1, %0; isb" : : "r"(sctlr));

    asm volatile("msr vbar_el1, %0; isb" : : "r"(reinterpret_cast<uint64_t>(&hal_vectors)));
    mmio_write32(kGicdIsenabler, (1u << kIpiSgi) | (1u << kTimerIrq));
    mmio_write32(kGiccPmr, 0xFF);
    mmio_write32(kGiccCtlr, 1);

    auto entry = reinterpret_cast<void (*)(hal::CpuId)>(entry_ptr);
    entry(current_cpu_id());
    cpu_idle();
}

extern "C" [[noreturn]] void hal_main(uintptr_t dtb_addr) {
    init_aarch64_mmu();
    discover_dtb_memory(dtb_addr);
    init_gicv2();

    asm volatile("msr vbar_el1, %0; isb" : : "r"(reinterpret_cast<uint64_t>(&hal_vectors)));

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
    const uint32_t blk_irq = blk_phys ? static_cast<uint32_t>(48 + ((blk_phys - 0x0a000000ULL) / 0x200ULL)) : 0;
    const uint32_t net_irq = net_phys ? static_cast<uint32_t>(48 + ((net_phys - 0x0a000000ULL) / 0x200ULL)) : 0;

    const hal::BootInfo boot{
        .abi_version = hal::kAbiVersion,
        .word_bits = static_cast<uint32_t>(sizeof(hal::Word) * 8),
        .boot_cpu_id = 0,
        .page_size = 4096,
        .platform_blob = static_cast<hal::PhysAddr>(dtb_addr),
        .timer_freq_hz = timer_freq(),
        .user_vbase = kUserVirtBase,
        .user_vsize = kUserVirtSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = g_mem_region_count,
        .modules = g_boot_modules,
        .module_count = 8,
        .cpu_count = g_cpu_count,
        .console_kind = 2, // kConsolePl011Mmio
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
        .arch_name = "aarch64",
        .platform_name = "qemu-virt",
    };

    kern_main(ops, boot);
}
