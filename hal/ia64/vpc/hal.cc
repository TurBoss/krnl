// IA-64 QEMU ia64-vpc HAL (physical kernel, software-refilled 4 KiB Region-0 user TLB)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/ring.h"
#include "hal/hal.h"
#include "../../common/aspace_registry.h"
#include "../../common/boot_mods.h"
#include "../../common/usercopy.h"

#include <stddef.h>
#include <stdint.h>

extern "C" char _kernel_end[];

struct TrapFrame64 {
    uint64_t r[32];           // 0x000..0x0F8 (r[16..31] = bank-1)
    uint64_t b[8];            // 0x100..0x138
    uint64_t pr;              // 0x140
    uint64_t ipsr;            // 0x148
    uint64_t iip;             // 0x150
    uint64_t ifs;             // 0x158
    uint64_t ifa;             // 0x160
    uint64_t isr;             // 0x168
    uint64_t iim;             // 0x170
    uint64_t pfs;             // 0x178
    uint64_t unat;            // 0x180
    uint64_t ccv;             // 0x188
    uint64_t lc;              // 0x190
    uint64_t ec;              // 0x198
    uint64_t fpsr;            // 0x1A0
    uint64_t user_rsc;        // 0x1A8
    uint64_t user_bsp;        // 0x1B0
    uint64_t user_bspstore;   // 0x1B8
    uint64_t user_rnat;       // 0x1C0
    uint64_t ndirty;          // 0x1C8
    uint64_t k_bsp_end;       // 0x1D0
    uint64_t k_rnat;          // 0x1D8
    uint64_t rse_buf_pa;      // 0x1E0
};

static_assert(sizeof(TrapFrame64) <= sizeof(hal::TaskContext::storage),
              "TrapFrame64 must fit in hal::TaskContext::storage");
static_assert(offsetof(TrapFrame64, rse_buf_pa) == 0x1E0);

extern "C" [[noreturn]] void hal_enter_user_mode_asm(TrapFrame64* frame);

// Exposed to trap.S
extern "C" TrapFrame64* g_current_task = nullptr;
extern "C" TrapFrame64 g_kern_trap_frame{};
alignas(512) static uint8_t g_kern_rse_buf[1536];

namespace {

constexpr uint64_t kPageSize        = 4096ULL;
constexpr uint64_t kUserVirtBase    = 0x0000001000000000ULL; // 64 GiB (Region 0)
constexpr uint64_t kUserVirtSize    = 0x0000000100000000ULL; // 4 GiB
constexpr uint64_t kUserStackLow    = kUserVirtBase + kUserVirtSize - (8ULL * 1024 * 1024);

// QEMU ia64-vpc physical MMIO addresses (from hw/ia64/ia64_vpc.c & ia64_pci.h)
constexpr uint64_t kUartBase        = 0x00000047f0000000ULL; // 16550 MMIO, 1-byte stride, IOSAPIC pin 4
constexpr uint64_t kIosapicBase     = 0x0000000080110000ULL;
constexpr uint64_t kRtcBase         = 0x00000000ffef0000ULL; // 64-bit Unix epoch seconds
constexpr uint64_t kPciConfigBase   = 0x0000007ff0000000ULL; // ECAM
constexpr uint64_t kPciIoBase       = 0x0000800010000000ULL; // Dense fallback PCI I/O
constexpr uint64_t kAcpiPmIoBase    = 0x2000ULL;
constexpr uint64_t kFwHandoffAddr   = 0x00000000000ff000ULL;
constexpr uint64_t kFwHandoffMagic  = 0x4d41523436414951ULL; // "QIA64RAM"

// Local SAPIC / ITC interrupt vectors
constexpr uint8_t  kTimerVec        = 0xEFu;
constexpr uint8_t  kIrqVecBase      = 0x40u;

// IA-64 PSR bits
constexpr uint64_t kPsrIc           = 1ULL << 13;
constexpr uint64_t kPsrI            = 1ULL << 14;
constexpr uint64_t kPsrDt           = 1ULL << 17;
constexpr uint64_t kPsrRt           = 1ULL << 27;
constexpr uint64_t kPsrCpl3         = 3ULL << 32;
constexpr uint64_t kPsrIt           = 1ULL << 36;
constexpr uint64_t kPsrBn           = 1ULL << 44;
constexpr uint64_t kFpsrDefault     = 0x0009804c0270033fULL;

// IA-64 PTE bits (4 KiB page)
constexpr uint64_t kPtePresent      = 1ULL << 0;
constexpr uint64_t kPteMaWb         = 0ULL << 2;
constexpr uint64_t kPteMaUc         = 4ULL << 2;
constexpr uint64_t kPteAccessed     = 1ULL << 5;
constexpr uint64_t kPteDirty        = 1ULL << 6;
constexpr uint64_t kPtePlUser       = 3ULL << 7;
// Access rights (bits 11:9): 0=R, 1=RX, 2=RW, 3=RWX
constexpr uint64_t kPteArR          = 0ULL << 9;
constexpr uint64_t kPteArRx         = 1ULL << 9;
constexpr uint64_t kPteArRw         = 2ULL << 9;
constexpr uint64_t kPteArRwx        = 3ULL << 9;

inline uint8_t mmio_r8(uint64_t addr) {
    return *reinterpret_cast<volatile uint8_t*>(addr);
}
inline void mmio_w8(uint64_t addr, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(addr) = v;
}
inline void mmio_w16(uint64_t addr, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(addr) = v;
}
inline uint32_t mmio_r32(uint64_t addr) {
    return *reinterpret_cast<volatile uint32_t*>(addr);
}
inline void mmio_w32(uint64_t addr, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(addr) = v;
}
inline uint64_t mmio_r64(uint64_t addr) {
    return *reinterpret_cast<volatile uint64_t*>(addr);
}

inline uint64_t read_itc() {
    uint64_t v;
    asm volatile("mov %0 = ar.itc" : "=r"(v));
    return v;
}

inline void write_itm(uint64_t v) {
    asm volatile("mov cr.itm = %0;; srlz.d" : : "r"(v) : "memory");
}

inline void write_itv(uint64_t v) {
    asm volatile("mov cr.itv = %0;; srlz.d" : : "r"(v) : "memory");
}

inline void write_tpr(uint64_t v) {
    asm volatile("mov cr.tpr = %0;; srlz.d" : : "r"(v) : "memory");
}

inline uint64_t read_ivr() {
    uint64_t v;
    asm volatile("srlz.d;; mov %0 = cr.ivr;; srlz.d" : "=r"(v) : : "memory");
    return v;
}

inline void write_eoi() {
    asm volatile("mov cr.eoi = r0;; srlz.d" : : : "memory");
}

inline void write_rr0(uint64_t rid) {
    // Region 0: RID in bits[31:8], PS = 12 (4 KiB) in bits[7:2], VE = 0 (Alt ITLB/DTLB).
    const uint64_t val = ((rid & 0xFFFFFFULL) << 8) | (12ULL << 2);
    asm volatile("mov rr[r0] = %0;; srlz.d;; srlz.i" : : "r"(val) : "memory");
}

inline void tlb_insert_i(uint64_t va, uint64_t pte) {
    const uint64_t itir = 12ULL << 2; // PS = 12 (4 KiB), key = 0
    asm volatile(
        "rsm psr.ic;; srlz.d;;\n"
        "mov cr.ifa = %0;;\n"
        "mov cr.itir = %1;;\n"
        "srlz.d;;\n"
        "itc.i %2;;\n"
        "ssm psr.ic;; srlz.d;; srlz.i;;\n"
        : : "r"(va & ~0xFFFULL), "r"(itir), "r"(pte) : "memory");
}

inline void tlb_insert_d(uint64_t va, uint64_t pte) {
    const uint64_t itir = 12ULL << 2;
    asm volatile(
        "rsm psr.ic;; srlz.d;;\n"
        "mov cr.ifa = %0;;\n"
        "mov cr.itir = %1;;\n"
        "srlz.d;;\n"
        "itc.d %2;;\n"
        "ssm psr.ic;; srlz.d;; srlz.i;;\n"
        : : "r"(va & ~0xFFFULL), "r"(itir), "r"(pte) : "memory");
}

inline void tlb_purge_page(uint64_t va) {
    const uint64_t ps = 12ULL << 2;
    asm volatile("ptc.l %0, %1;; srlz.d;; srlz.i" : : "r"(va & ~0xFFFULL), "r"(ps) : "memory");
}

// 16550 MMIO UART console
void console_putc(char c) {
    if (c == '\n') console_putc('\r');
    while ((mmio_r8(kUartBase + 5u) & 0x20u) == 0) {}
    mmio_w8(kUartBase + 0u, static_cast<uint8_t>(c));
}

void console_write(const char* s, size_t n) {
    for (size_t i = 0; i < n; ++i) console_putc(s[i]);
}

void init_uart() {
    mmio_w8(kUartBase + 1u, 0x00u); // Disable interrupts
    mmio_w8(kUartBase + 3u, 0x80u); // DLAB=1
    mmio_w8(kUartBase + 0u, 0x01u); // 115200 baud
    mmio_w8(kUartBase + 1u, 0x00u);
    mmio_w8(kUartBase + 3u, 0x03u); // 8N1
    mmio_w8(kUartBase + 2u, 0xC7u); // Enable FIFO
    mmio_w8(kUartBase + 4u, 0x0Bu); // DTR|RTS|OUT2
}

// Software 3-level page tables for Region 0 user space [0x10_0000_0000, 0x11_0000_0000) (4 GiB = 4 L2s)
struct AspaceRec {
    uint64_t l1_pa; // 4 KiB page holding 512 L2 pointers (only indices 0..3 used for 4 GiB)
};

hal::AspaceRegistry<AspaceRec> g_aspaces;
hal::AspaceId g_current_aspace = 0;
const hal::KernelCallbacks* g_callbacks = nullptr;
hal::MemRegion g_mem_regions[4];
hal::BootModule g_boot_modules[hal::kMaxBootModules];

uint64_t timer_now() {
    return read_itc() / 1000ULL; // 1 GHz ITC -> microseconds
}

void timer_set_next(uint64_t us_from_now) {
    const uint64_t delta = (us_from_now == 0 ? 1ULL : us_from_now) * 1000ULL;
    write_itm(read_itc() + delta);
    write_itv(kTimerVec); // Unmasked, vector = 0xEF
}

uint64_t rtc_read_epoch() {
    return mmio_r64(kRtcBase);
}

void register_callbacks(const hal::KernelCallbacks* cb) {
    g_callbacks = cb;
    g_aspaces.init(cb, [](hal::PhysAddr pa) -> uintptr_t { return static_cast<uintptr_t>(pa); }, 4096u);
}

void iosapic_write_reg(uint32_t reg, uint32_t val) {
    mmio_w32(kIosapicBase + 0x00u, reg);
    mmio_w32(kIosapicBase + 0x10u, val);
}

bool irq_enable(hal::IrqId irq) {
    if (irq >= 24u) return false;
    const uint8_t vec = static_cast<uint8_t>(kIrqVecBase + irq);
    const uint32_t rte_reg = 0x10u + irq * 2u;
    // Fixed delivery, active high, edge-triggered (level for PCI >= 16), unmasked, target CPU 0 (ID=0, EID=0)
    uint32_t lo = vec;
    if (irq >= 16u) lo |= (1u << 15); // level-triggered for PCI INTx
    iosapic_write_reg(rte_reg + 1u, 0u);
    iosapic_write_reg(rte_reg, lo);
    return true;
}

hal::AspaceId aspace_create() {
    if (!g_callbacks || !g_callbacks->alloc_pt_page) return hal::kInvalidAspace;
    const hal::AspaceId id = g_aspaces.alloc();
    if (id == hal::kInvalidAspace) return hal::kInvalidAspace;
    const hal::PhysAddr pa = g_callbacks->alloc_pt_page();
    if (!pa) {
        g_aspaces.release(id);
        return hal::kInvalidAspace;
    }
    __builtin_memset(reinterpret_cast<void*>(pa), 0, kPageSize);
    g_aspaces.get(id)->l1_pa = pa;
    return id;
}

void aspace_destroy(hal::AspaceId id) {
    AspaceRec* rec = g_aspaces.get(id);
    if (!rec) return;
    if (g_current_aspace == id) {
        g_current_aspace = 0;
        write_rr0(0);
    }
    if (rec->l1_pa && g_callbacks && g_callbacks->free_pt_page) {
        auto* l1 = reinterpret_cast<uint64_t*>(rec->l1_pa);
        for (uint32_t i = 0; i < 4u; ++i) {
            if (!l1[i]) continue;
            auto* l2 = reinterpret_cast<uint64_t*>(l1[i]);
            for (uint32_t j = 0; j < 512u; ++j) {
                if (l2[j]) g_callbacks->free_pt_page(l2[j]);
            }
            g_callbacks->free_pt_page(l1[i]);
        }
        g_callbacks->free_pt_page(rec->l1_pa);
    }
    rec->l1_pa = 0;
    g_aspaces.release(id);
}

uint64_t make_ia64_pte(hal::PhysAddr pa, uint32_t flags) {
    uint64_t ar = kPteArR;
    const bool w = (flags & hal::kMapWrite) != 0;
    const bool x = (flags & hal::kMapExec) != 0;
    if (w && x) ar = kPteArRwx;
    else if (w) ar = kPteArRw;
    else if (x) ar = kPteArRx;
    const uint64_t ma = (flags & hal::kMapDevice) ? kPteMaUc : kPteMaWb;
    return (pa & ~0xFFFULL) | kPtePresent | ma | kPteAccessed | kPteDirty | kPtePlUser | ar;
}

bool aspace_map_page(hal::AspaceId id, hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    AspaceRec* rec = g_aspaces.get(id);
    if (!rec || !rec->l1_pa || !g_callbacks || !g_callbacks->alloc_pt_page) return false;
    if (va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;

    const uint64_t off = va - kUserVirtBase;
    const uint32_t i1 = static_cast<uint32_t>((off >> 30) & 0x3u);
    const uint32_t i2 = static_cast<uint32_t>((off >> 21) & 0x1FFu);
    const uint32_t i3 = static_cast<uint32_t>((off >> 12) & 0x1FFu);

    auto* l1 = reinterpret_cast<uint64_t*>(rec->l1_pa);
    if (!l1[i1]) {
        if (flags == 0u) return true;
        const hal::PhysAddr p = g_callbacks->alloc_pt_page();
        if (!p) return false;
        __builtin_memset(reinterpret_cast<void*>(p), 0, kPageSize);
        l1[i1] = p;
    }
    auto* l2 = reinterpret_cast<uint64_t*>(l1[i1]);
    if (!l2[i2]) {
        if (flags == 0u) return true;
        const hal::PhysAddr p = g_callbacks->alloc_pt_page();
        if (!p) return false;
        __builtin_memset(reinterpret_cast<void*>(p), 0, kPageSize);
        l2[i2] = p;
    }
    auto* l3 = reinterpret_cast<uint64_t*>(l2[i2]);
    l3[i3] = (flags == 0u) ? 0ULL : make_ia64_pte(pa, flags);

    if (g_current_aspace == id) tlb_purge_page(va);
    return true;
}

bool lookup_pte(hal::AspaceId id, uint64_t va, uint64_t* out_pte) {
    AspaceRec* rec = g_aspaces.get(id);
    if (!rec || !rec->l1_pa) return false;
    if (va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;
    const uint64_t off = va - kUserVirtBase;
    auto* l1 = reinterpret_cast<const uint64_t*>(rec->l1_pa);
    const uint64_t e1 = l1[(off >> 30) & 0x3u];
    if (!e1) return false;
    auto* l2 = reinterpret_cast<const uint64_t*>(e1);
    const uint64_t e2 = l2[(off >> 21) & 0x1FFu];
    if (!e2) return false;
    auto* l3 = reinterpret_cast<const uint64_t*>(e2);
    const uint64_t pte = l3[(off >> 12) & 0x1FFu];
    if ((pte & kPtePresent) == 0) return false;
    *out_pte = pte;
    return true;
}

bool aspace_query_page(hal::AspaceId id, hal::VirtAddr va, hal::PhysAddr* out_pa, uint32_t* out_flags) {
    uint64_t pte = 0;
    if (!lookup_pte(id, va, &pte)) return false;
    if (out_pa) *out_pa = pte & ~0xFFFULL;
    if (out_flags) {
        const uint64_t ar = (pte >> 9) & 7ULL;
        uint32_t fl = hal::kMapRead;
        if (ar == 2ULL || ar == 3ULL) fl |= hal::kMapWrite;
        if (ar == 1ULL || ar == 3ULL) fl |= hal::kMapExec;
        if (((pte >> 2) & 7ULL) == 4ULL) fl |= hal::kMapDevice;
        *out_flags = fl;
    }
    return true;
}

void aspace_switch(hal::AspaceId id) {
    if (id != 0 && !g_aspaces.get(id)) return;
    g_current_aspace = id;
    write_rr0(id);
}

void phys_write(hal::PhysAddr pa, const void* src, size_t len) {
    __builtin_memcpy(reinterpret_cast<void*>(pa), src, len);
}

void phys_zero(hal::PhysAddr pa, size_t len) {
    __builtin_memset(reinterpret_cast<void*>(pa), 0, len);
}

void icache_sync(hal::PhysAddr pa, size_t len) {
    const uint64_t end = pa + len;
    for (uint64_t a = pa & ~31ULL; a < end; a += 32ULL) {
        asm volatile("fc %0" : : "r"(a) : "memory");
    }
    asm volatile("sync.i;; srlz.i" : : : "memory");
}

bool translate_user(hal::VirtAddr va, bool write, hal::PhysAddr* out_pa) {
    uint64_t pte = 0;
    if (!lookup_pte(g_current_aspace, va, &pte)) return false;
    const uint64_t ar = (pte >> 9) & 7ULL;
    if (write && ar != 2ULL && ar != 3ULL) return false;
    *out_pa = pte & ~0xFFFULL;
    return true;
}

bool copy_from_user(void* dst, hal::VirtAddr src, size_t len) {
    return hal::copy_from_user_pages<kPageSize>(dst, src, len, translate_user,
                                                [](hal::PhysAddr pa) { return static_cast<uintptr_t>(pa); });
}

bool copy_to_user(hal::VirtAddr dst, const void* src, size_t len) {
    return hal::copy_to_user_pages<kPageSize>(dst, src, len, translate_user,
                                              [](hal::PhysAddr pa) { return static_cast<uintptr_t>(pa); });
}

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame64*>(ctx->storage);
    __builtin_memset(f, 0, sizeof(*f));
    f->rse_buf_pa = reinterpret_cast<uintptr_t>(ctx->rse_buf);
    f->ipsr = kPsrIc | kPsrI | kPsrDt | kPsrRt | kPsrIt | kPsrCpl3 | kPsrBn;
    f->iip = entry;
    f->ifs = 0;
    f->fpsr = kFpsrDefault;
    f->pr = 1; // p0 is always 1
    f->r[8] = arg0;
    f->r[12] = (user_sp - 16ULL) & ~15ULL;
    // RSE backing store grows upward from the bottom of the mapped stack VMA.
    const uint64_t bsp = (user_sp >= kUserStackLow) ? kUserStackLow : ((user_sp - 0x4000ULL) & ~511ULL);
    f->user_bsp = bsp;
    f->user_bspstore = bsp;
    f->user_rnat = 0;
    f->user_rsc = 3ULL | (3ULL << 2); // enforced lazy, PL=3
    f->ndirty = 0;
    ctx->fpu_valid = 0;
    ctx->step = false;
    ctx->tls = 0;
}

hal::Word ctx_get_retval(const hal::TaskContext* ctx) {
    return reinterpret_cast<const TrapFrame64*>(ctx->storage)->r[8];
}

void ctx_set_tls(hal::TaskContext* ctx, hal::Word tp) {
    ctx->tls = tp;
    reinterpret_cast<TrapFrame64*>(ctx->storage)->r[13] = tp;
}

hal::Word ctx_get_tls(const hal::TaskContext* ctx) {
    return reinterpret_cast<const TrapFrame64*>(ctx->storage)->r[13];
}

void ctx_store(hal::TaskContext*) {}
void ctx_load(const hal::TaskContext*) {}

constexpr hal::RegDesc kRegs[] = {
    {"ip",   offsetof(TrapFrame64, iip),   8, hal::RegRole::kPc},
    {"sp",   offsetof(TrapFrame64, r[12]), 8, hal::RegRole::kSp},
    {"gp",   offsetof(TrapFrame64, r[1]),  8, hal::RegRole::kGp},
    {"tp",   offsetof(TrapFrame64, r[13]), 8, hal::RegRole::kGp},
    {"b0",   offsetof(TrapFrame64, b[0]),  8, hal::RegRole::kRa},
    {"psr",  offsetof(TrapFrame64, ipsr),  8, hal::RegRole::kStatus, 0x3EULL},
    {"r8",   offsetof(TrapFrame64, r[8]),  8, hal::RegRole::kGp},
    {"r9",   offsetof(TrapFrame64, r[9]),  8, hal::RegRole::kGp},
    {"r10",  offsetof(TrapFrame64, r[10]), 8, hal::RegRole::kGp},
    {"r11",  offsetof(TrapFrame64, r[11]), 8, hal::RegRole::kGp},
    {"r15",  offsetof(TrapFrame64, r[15]), 8, hal::RegRole::kGp},
    {"r16",  offsetof(TrapFrame64, r[16]), 8, hal::RegRole::kGp},
    {"r17",  offsetof(TrapFrame64, r[17]), 8, hal::RegRole::kGp},
    {"bsp",  offsetof(TrapFrame64, user_bsp), 8, hal::RegRole::kGp},
};

bool ctx_reg(const hal::TaskContext* ctx, uint32_t idx, hal::CtxReg& out) {
    return hal::ctx_reg_from_table(kRegs, sizeof(kRegs) / sizeof(kRegs[0]), ctx, idx, out);
}

bool ctx_set_reg(hal::TaskContext* ctx, uint32_t idx, hal::Word value) {
    return hal::ctx_set_reg_from_table(kRegs, sizeof(kRegs) / sizeof(kRegs[0]), ctx, idx, value);
}

void task_grant_io(hal::TaskContext*) {}

void task_set_current(hal::TaskContext* ctx, hal::AspaceId aspace) {
    if (ctx) {
        auto* f = reinterpret_cast<TrapFrame64*>(ctx->storage);
        // Ensure rse_buf_pa always points to this TaskContext's own rse_buf (handles fork copies!).
        f->rse_buf_pa = reinterpret_cast<uintptr_t>(ctx->rse_buf);
        g_current_task = f;
    } else {
        g_current_task = nullptr;
    }
    if (aspace != hal::kInvalidAspace) aspace_switch(aspace);
}

[[noreturn]] void task_run_current() {
    hal_enter_user_mode_asm(g_current_task);
}

uint32_t pci_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t reg) {
    const uint64_t addr = kPciConfigBase | (static_cast<uint64_t>(bus) << 20) |
                          (static_cast<uint64_t>(dev) << 15) | (static_cast<uint64_t>(fn) << 12) |
                          (reg & 0xFFCu);
    return mmio_r32(addr);
}

void pci_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t reg, uint32_t val) {
    const uint64_t addr = kPciConfigBase | (static_cast<uint64_t>(bus) << 20) |
                          (static_cast<uint64_t>(dev) << 15) | (static_cast<uint64_t>(fn) << 12) |
                          (reg & 0xFFCu);
    mmio_w32(addr, val);
}

hal::CpuId current_cpu_id() { return 0; }
const char* cpu_start(hal::CpuId, void (*)(hal::CpuId)) { return "unsupported"; }
void ipi_send(hal::CpuId) {}
void cpu_idle() { asm volatile("hint @pause"); }

void wait_for_interrupt() {
    // Enable interrupts briefly so pending ITC/IOSAPIC interrupts fire.
    asm volatile("ssm psr.i;; srlz.d;; hint @pause;; rsm psr.i;; srlz.d" : : : "memory");
}

[[noreturn]] void halt() {
    asm volatile("rsm psr.i;; srlz.d" : : : "memory");
    for (;;) asm volatile("hint @pause");
}

[[noreturn]] void shutdown() {
    // ACPI PM1a_CNT S5 sleep (SLP_TYP=5, SLP_EN=1)
    mmio_w16(kPciIoBase + kAcpiPmIoBase + 0x04u, 0x3400u);
    halt();
}

[[noreturn]] void reboot() {
    mmio_w8(kPciIoBase + kAcpiPmIoBase + 0x0Cu, 0x01u);
    halt();
}

void print_hex64(uint64_t v) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (int s = 60; s >= 0; s -= 4) console_putc(kHex[(v >> s) & 0xFu]);
}

} // namespace

extern "C" TrapFrame64* hal_trap_dispatch(TrapFrame64* frame, uint64_t vec) {
    const bool from_user = ((frame->ipsr >> 32) & 3u) == 3u;

    // Alternate ITLB / DTLB Miss: fast software refill from current aspace page table.
    if (from_user && (vec == 0x0C00u || vec == 0x1000u)) {
        uint64_t pte = 0;
        if (lookup_pte(g_current_aspace, frame->ifa, &pte)) {
            if (vec == 0x0C00u) tlb_insert_i(frame->ifa, pte);
            else tlb_insert_d(frame->ifa, pte);
            return g_current_task ? g_current_task : frame;
        }
        // Unmapped user page: let kernel demand-page or fault the task.
        if (g_callbacks && g_callbacks->on_user_fault) {
            g_callbacks->on_user_fault(vec, frame->iip, frame->ifa & ~0xFFFULL);
            if (g_current_task) return g_current_task;
        }
        halt();
    }

    // External Interrupt (ITC Timer or IOSAPIC IRQ).
    if (vec == 0x3000u) {
        const uint64_t ivr = read_ivr() & 0xFFu;
        if (ivr != 0x0Fu) { // 0x0F = spurious
            if (ivr == kTimerVec) {
                write_eoi();
                if (g_callbacks && g_callbacks->on_timer_tick) g_callbacks->on_timer_tick();
            } else if (ivr >= kIrqVecBase && ivr < kIrqVecBase + 24u) {
                const uint32_t irq = static_cast<uint32_t>(ivr - kIrqVecBase);
                write_eoi();
                mmio_w32(kIosapicBase + 0x40u, static_cast<uint32_t>(ivr));
                if (g_callbacks && g_callbacks->on_irq) g_callbacks->on_irq(irq);
            } else {
                write_eoi();
            }
        }
        return (from_user && g_current_task) ? g_current_task : frame;
    }

    // Syscall: break 0x80000 (vec == 0x2C00 && iim == 0x80000).
    if (from_user && vec == 0x2C00u && frame->iim == 0x80000u) {
        // Advance past the break instruction slot in the 3-slot bundle.
        const uint64_t ri = (frame->ipsr >> 41) & 3u;
        if (ri < 2u) {
            frame->ipsr = (frame->ipsr & ~(3ULL << 41)) | ((ri + 1u) << 41);
        } else {
            frame->ipsr &= ~(3ULL << 41);
            frame->iip += 16u;
        }
        if (g_callbacks && g_callbacks->on_syscall) {
            const intptr_t res = g_callbacks->on_syscall(frame->r[15], frame->r[16], frame->r[17], frame->r[18]);
            if (g_current_task == frame) frame->r[8] = static_cast<uint64_t>(res);
        } else if (g_current_task == frame) {
            frame->r[8] = static_cast<uint64_t>(-1);
        }
        return g_current_task ? g_current_task : frame;
    }

    if (!from_user) {
        console_write("[ia64] KERNEL TRAP vec=0x", 25);
        print_hex64(vec);
        console_write(" iip=0x", 7);
        print_hex64(frame->iip);
        console_write(" b0=0x", 6);
        print_hex64(frame->b[0]);
        console_write(" ifa=0x", 7);
        print_hex64(frame->ifa);
        console_write(" isr=0x", 7);
        print_hex64(frame->isr);
        console_write(" iim=0x", 7);
        print_hex64(frame->iim);
        console_putc('\n');
        halt();
    }

    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(vec, frame->iip, frame->ifa & ~0xFFFULL);
        if (g_current_task) return g_current_task;
    }
    halt();
}

extern "C" [[noreturn]] void hal_main() {
    g_kern_trap_frame.rse_buf_pa = reinterpret_cast<uintptr_t>(g_kern_rse_buf);
    init_uart();
    write_tpr(0);           // Accept all interrupt priorities
    write_itv(1ULL << 16);  // Mask timer until kernel arms it
    write_rr0(0);

    // Read RAM size from QEMU ia64-vpc firmware handoff struct at 0xFF000.
    uint64_t ram_size = 256ULL * 1024 * 1024;
    if (mmio_r64(kFwHandoffAddr) == kFwHandoffMagic) {
        const uint64_t reported = mmio_r64(kFwHandoffAddr + 16u);
        if (reported >= 64ULL * 1024 * 1024) ram_size = reported;
    }
    if (ram_size > 0x80000000ULL) ram_size = 0x80000000ULL; // Low RAM cap (2 GiB)

    const uint64_t k_end = (reinterpret_cast<uint64_t>(_kernel_end) + 0xFFFFFULL) & ~0xFFFFFULL;
    g_mem_regions[0] = hal::MemRegion{
        .base = k_end,
        .size = ram_size - k_end,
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
        .register_callbacks = register_callbacks,
        .irq_enable = irq_enable,
        .aspace_create = aspace_create,
        .aspace_destroy = aspace_destroy,
        .aspace_map_page = aspace_map_page,
        .aspace_switch = aspace_switch,
        .phys_write = phys_write,
        .phys_zero = phys_zero,
        .icache_sync = icache_sync,
        .copy_from_user = copy_from_user,
        .copy_to_user = copy_to_user,
        .task_init_context = task_init_context,
        .ctx_get_retval = ctx_get_retval,
        .ctx_set_retval = [](hal::TaskContext* ctx, hal::Word value) {
            reinterpret_cast<TrapFrame64*>(ctx->storage)->r[8] = value;
        },
        .ctx_set_tls = ctx_set_tls,
        .ctx_get_tls = ctx_get_tls,
        .ctx_store = ctx_store,
        .ctx_load = ctx_load,
        .ctx_reg = ctx_reg,
        .ctx_set_reg = ctx_set_reg,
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
        .rtc_unix_secs = rtc_read_epoch,
        .wait_for_interrupt = wait_for_interrupt,
    };

    const hal::BootInfo boot{
        .abi_version = hal::kAbiVersion,
        .word_bits = 64,
        .boot_cpu_id = 0,
        .page_size = kPageSize,
        .platform_blob = 0,
        .timer_freq_hz = 1000000ULL, // timer_now() is in microseconds
        .user_vbase = kUserVirtBase,
        .user_vsize = kUserVirtSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = 1,
        .modules = g_boot_modules,
        .module_count = mod_count,
        .cpu_count = 1,
        .idle_ticks = true,
        .console_kind = abi::kConsole16550Mmio,
        .console_io_port = 0,
        .console_irq = 4u,
        .reserved_pad = 0,
        .console_phys = kUartBase,
        .blk_mmio_phys = 0,
        .net_mmio_phys = 0,
        .blk_io_port = 0,
        .net_io_port = 0,
        .blk_irq = 0,
        .net_irq = 0,
        .arch_name = "ia64",
        .platform_name = "vpc",
        .call_frame = 16,
    };

    kern_main(ops, boot);
    halt();
}
