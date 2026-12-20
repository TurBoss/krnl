// PowerPC 64-bit POWER8 pseries (PAPR) HAL — supports both ppc64 (BE) and ppc64le (LE)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "hal/hal.h"
#include "hal/fdt.h"
#include "abi/endian.h"
#include "../../common/aspace_registry.h"
#include "../../common/boot_mods.h"
#include "../../common/soft_page_table.h"

extern "C" {
extern char _kernel_end[];
extern char _trap_stack_top[];

void hal_vec_dsi();
void hal_vec_dslb();
void hal_vec_isi();
void hal_vec_islb();
void hal_vec_prog();
void hal_vec_dec();
void hal_vec_sc();
void hal_vec_trace();
[[noreturn]] void hal_enter_user_mode_asm(uint64_t entry, uint64_t user_sp, uint64_t arg0, uint64_t srr1);
}

namespace {

// PAPR hypercall numbers
constexpr uint64_t kHRemove       = 0x04u;
constexpr uint64_t kHEnter        = 0x08u;
constexpr uint64_t kHRead         = 0x0Cu;
constexpr uint64_t kHPutTermChar  = 0x58u;
constexpr uint64_t kHCede         = 0xE0u;
constexpr uint64_t kHSetMode      = 0x31Cu;

constexpr int64_t  kHSuccess      = 0;
constexpr int64_t  kHBusy         = -2;
constexpr int64_t  kHPtegFull     = -6;
constexpr uint64_t kHAvpn         = 1ULL << 61;

inline int64_t hcall(uint64_t op, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0, uint64_t a4 = 0,
                     uint64_t* out1 = nullptr, uint64_t* out2 = nullptr) {
    register uint64_t r3 asm("r3") = op;
    register uint64_t r4 asm("r4") = a1;
    register uint64_t r5 asm("r5") = a2;
    register uint64_t r6 asm("r6") = a3;
    register uint64_t r7 asm("r7") = a4;
    asm volatile("sc 1"
                 : "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                 :
                 : "r0", "r8", "r9", "r10", "r11", "r12", "cr0", "ctr", "xer", "memory");
    if (out1) *out1 = r4;
    if (out2) *out2 = r5;
    return static_cast<int64_t>(r3);
}

void console_write(const char* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        const size_t chunk = (n - i > 16u) ? 16u : (n - i);
        uint64_t hi = 0, lo = 0;
        for (size_t k = 0; k < chunk; ++k) {
            const uint64_t b = static_cast<uint8_t>(s[i + k]);
            if (k < 8u) hi |= b << (56u - k * 8u);
            else        lo |= b << (56u - (k - 8u) * 8u);
        }
        int64_t rc;
        do { rc = hcall(kHPutTermChar, 0, chunk, hi, lo); } while (rc == kHBusy);
        i += chunk;
    }
}

void console_putc(char c) { console_write(&c, 1); }

// QEMU pseries default timebase frequency (overridden by FDT if present).
uint64_t g_timebase_hz = 512'000'000ULL;
uint64_t g_htab_mask   = (1ULL << (24u - 7u)) - 1ULL; // default 16 MiB HPT
uint32_t g_evict_slot  = 0;

constexpr uint64_t kUserVirtBase = 0x0000001000000000ULL; // ESID = 0x100
constexpr size_t   kUserVirtSize = 1024ULL * 1024 * 1024; // 1 GiB (4 x 256 MiB SLB segments)
constexpr size_t   kUserSlbSegs  = 4u;

// Monotonic VSID allocation per created address space (POWER8 has 50-bit VSIDs).
uint64_t g_next_vsid = 0x1000ULL;
constexpr uint32_t kMaxAspaces = 4096u;

struct AspaceRec {
    hal::SoftPageTable pt;
    uint64_t vsid_base = 0;
};
static_assert(kUserVirtSize / 4096 <= hal::SoftPageTable::kMaxPages);
hal::AspaceRegistry<AspaceRec> g_aspaces;

hal::MemRegion  g_mem_regions[1];
hal::BootModule g_boot_modules[hal::kMaxBootModules];
char            g_cmdline[256]{};

uint64_t timer_now() {
    uint64_t tb = 0;
    asm volatile("mftb %0" : "=r"(tb));
    return tb;
}

void timer_set_next(uint64_t deadline_ticks) {
    const uint64_t now = timer_now();
    uint64_t delta = (deadline_ticks > now) ? (deadline_ticks - now) : 1u;
    if (delta > 0x7FFFFFFFULL) delta = 0x7FFFFFFFULL;
    const uint32_t dec = static_cast<uint32_t>(delta);
    asm volatile("mtdec %0" : : "r"(dec));
}

void install_vector(uintptr_t vec_addr, void (*handler)()) {
    const uint64_t addr = reinterpret_cast<uint64_t>(handler);
    auto* dst = reinterpret_cast<volatile uint32_t*>(vec_addr);
    dst[0] = 0x7C1043A6u;                             // mtsprg 0, r0
    dst[1] = 0x7C0902A6u;                             // mfctr  r0
    dst[2] = 0x7C1143A6u;                             // mtsprg 1, r0
    dst[3] = 0x3C000000u | ((addr >> 16) & 0xFFFFu);  // lis    r0, addr@h
    dst[4] = 0x60000000u | (addr & 0xFFFFu);          // ori    r0, r0, addr@l
    dst[5] = 0x7C0903A6u;                             // mtctr  r0
    dst[6] = 0x4E800420u;                             // bctr

    for (size_t i = 0; i < 32; i += 4) {
        asm volatile("dcbf 0, %0; sync; icbi 0, %0" : : "r"(vec_addr + i) : "memory");
    }
    asm volatile("isync" ::: "memory");
}

const hal::KernelCallbacks* g_callbacks = nullptr;

struct TrapFrame64 {
    uint64_t r[32];
    uint64_t lr;
    uint64_t ctr;
    uint64_t cr;
    uint64_t xer;
    uint64_t srr0;
    uint64_t srr1;
    uint64_t vector;
    uint64_t pad;
};
static_assert(sizeof(TrapFrame64) == 320, "TrapFrame64 must be 320 bytes");
static_assert(sizeof(TrapFrame64) <= sizeof(hal::TaskContext), "TaskContext too small for PPC64");

TrapFrame64*      g_current_task   = nullptr;
hal::TaskContext* g_current_ctx    = nullptr;
hal::AspaceId     g_current_aspace = 0;

uintptr_t phys_ptr(hal::PhysAddr pa) { return static_cast<uintptr_t>(pa); }

void register_callbacks(const hal::KernelCallbacks* cb) {
    g_callbacks = cb;
    g_aspaces.init(cb, phys_ptr, kMaxAspaces);
}

bool irq_enable(hal::IrqId) { return false; }
uint64_t rtc_read_epoch() { return 0; }

hal::AspaceId aspace_create() {
    const hal::AspaceId id = g_aspaces.alloc();
    if (id == hal::kInvalidAspace) return id;
    AspaceRec* r = g_aspaces.get(id);
    if (!r->pt.init(g_callbacks, phys_ptr)) {
        g_aspaces.release(id);
        return hal::kInvalidAspace;
    }
    r->vsid_base = g_next_vsid;
    g_next_vsid += kUserSlbSegs;
    return id;
}

inline uint64_t make_vsid(const AspaceRec& r, uint64_t va) {
    const uint64_t seg = (va - kUserVirtBase) >> 28;
    return r.vsid_base + (seg & 3ULL);
}

void load_user_slb(hal::AspaceId id) {
    asm volatile("isync; slbia; isync" ::: "memory");
    const AspaceRec* r = g_aspaces.get(id);
    if (!r) return;
    for (uint64_t seg = 0; seg < kUserSlbSegs; ++seg) {
        const uint64_t seg_va = kUserVirtBase + (seg << 28);
        const uint64_t vsid = make_vsid(*r, seg_va);
        const uint64_t slb_rs = (vsid << 12) | (1ULL << 10);
        const uint64_t slb_rb = (seg_va & ~0xFFFFFFFULL) | (1ULL << 27) | seg;
        asm volatile("slbmte %0, %1" : : "r"(slb_rs), "r"(slb_rb) : "memory");
    }
    asm volatile("isync" ::: "memory");
}

void hpt_remove_va(const AspaceRec& r, uint64_t va) {
    const uint64_t vsid = make_vsid(r, va);
    const uint64_t pidx = (va >> 12) & 0xFFFFULL;
    const uint64_t hash = (vsid ^ pidx) & g_htab_mask;
    const uint64_t pteg_idx = hash * 8ULL;
    const uint64_t avpn = (vsid << 12) | ((pidx >> 11) << 7);
    for (uint64_t s = 0; s < 8u; ++s) {
        hcall(kHRemove, kHAvpn, pteg_idx + s, avpn);
    }
}

void aspace_destroy(hal::AspaceId id) {
    AspaceRec* r = g_aspaces.get(id);
    if (!r) return;
    r->pt.release(g_callbacks, phys_ptr);
    g_aspaces.release(id);
    load_user_slb(g_current_aspace);
}

bool aspace_map_page(hal::AspaceId id, hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    AspaceRec* r = g_aspaces.get(id);
    if (!r || va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;
    const uint32_t idx = static_cast<uint32_t>((va - kUserVirtBase) >> 12);
    if (r->pt.get(idx, phys_ptr)) hpt_remove_va(*r, va);
    return r->pt.set(idx, (pa & ~0xFFFULL) | (flags & 0x7u) | 0x800u, g_callbacks, phys_ptr);
}

bool aspace_query_page(hal::AspaceId id, hal::VirtAddr va, hal::PhysAddr* out_pa, uint32_t* out_flags) {
    const AspaceRec* r = g_aspaces.get(id);
    if (!r || va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;
    const uint64_t e = r->pt.get(static_cast<uint32_t>((va - kUserVirtBase) >> 12), phys_ptr);
    if (!e) return false;
    if (out_pa) *out_pa = e & ~0xFFFULL;
    if (out_flags) *out_flags = static_cast<uint32_t>(e & 0x7u);
    return true;
}

void aspace_switch(hal::AspaceId id) {
    g_current_aspace = id;
    load_user_slb(id);
}

bool htab_refill(uint64_t va, uint64_t status, bool is_dsi) {
    const AspaceRec* r = g_aspaces.get(g_current_aspace);
    if (!r || va < kUserVirtBase || va >= kUserVirtBase + kUserVirtSize) return false;
    const uint64_t e = r->pt.get(static_cast<uint32_t>((va - kUserVirtBase) >> 12), phys_ptr);
    if (!e) return false;
    const uint32_t flags = static_cast<uint32_t>(e & 0x7u);
    if (is_dsi && (status & (1ULL << 25)) && !(flags & hal::kMapWrite)) return false; // store to RO page
    if (!is_dsi && !(flags & hal::kMapExec)) return false; // instruction fetch from NX page
    const uint64_t pa = e & ~0xFFFULL;
    const uint64_t vsid = make_vsid(*r, va);
    const uint64_t pidx = (va >> 12) & 0xFFFFULL;
    const uint64_t hash = (vsid ^ pidx) & g_htab_mask;
    const uint64_t pteg_idx = hash * 8ULL;
    const uint64_t pte_hi = (vsid << 12) | ((pidx >> 11) << 7) | 1ULL;
    const uint64_t pp = (flags & hal::kMapWrite) ? 2ULL : 3ULL;
    const uint64_t noexec = (flags & hal::kMapExec) ? 0ULL : (1ULL << 2);
    const uint64_t pte_lo = pa | (1ULL << 8) | (1ULL << 7) | (1ULL << 4) | noexec | pp;

    int64_t rc = hcall(kHEnter, 0, pteg_idx, pte_hi, pte_lo);
    if (rc == kHPtegFull) {
        const uint64_t victim = pteg_idx + (g_evict_slot++ & 7u);
        hcall(kHRemove, 0, victim, 0);
        rc = hcall(kHEnter, 0, pteg_idx, pte_hi, pte_lo);
    }
    return rc == kHSuccess;
}

void phys_write(hal::PhysAddr pa, const void* src, size_t len) {
    auto* d = reinterpret_cast<uint8_t*>(pa);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) d[i] = s[i];
}

void phys_zero(hal::PhysAddr pa, size_t len) {
    auto* d = reinterpret_cast<uint8_t*>(pa);
    for (size_t i = 0; i < len; ++i) d[i] = 0;
}

void icache_sync(hal::PhysAddr pa, size_t len) {
    const uintptr_t start = static_cast<uintptr_t>(pa) & ~127ULL;
    const uintptr_t end = static_cast<uintptr_t>(pa) + len;
    for (uintptr_t p = start; p < end; p += 128u) {
        asm volatile("dcbst 0, %0" : : "r"(p) : "memory");
    }
    asm volatile("sync" ::: "memory");
    for (uintptr_t p = start; p < end; p += 128u) {
        asm volatile("icbi 0, %0" : : "r"(p) : "memory");
    }
    asm volatile("isync" ::: "memory");
}

bool copy_from_user(void* dst, hal::VirtAddr src, size_t len) {
    auto* out = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < len) {
        hal::PhysAddr pa = 0;
        if (!aspace_query_page(g_current_aspace, src + done, &pa, nullptr)) return false;
        const size_t off = (src + done) & 4095u;
        const size_t chunk = (len - done < 4096u - off) ? (len - done) : (4096u - off);
        const auto* s = reinterpret_cast<const uint8_t*>(pa + off);
        for (size_t i = 0; i < chunk; ++i) out[done + i] = s[i];
        done += chunk;
    }
    return true;
}

bool copy_to_user(hal::VirtAddr dst, const void* src, size_t len) {
    const auto* in = static_cast<const uint8_t*>(src);
    size_t done = 0;
    while (done < len) {
        hal::PhysAddr pa = 0;
        uint32_t flags = 0;
        if (!aspace_query_page(g_current_aspace, dst + done, &pa, &flags) || !(flags & hal::kMapWrite)) return false;
        const size_t off = (dst + done) & 4095u;
        const size_t chunk = (len - done < 4096u - off) ? (len - done) : (4096u - off);
        auto* d = reinterpret_cast<uint8_t*>(pa + off);
        for (size_t i = 0; i < chunk; ++i) d[i] = in[done + i];
        done += chunk;
    }
    return true;
}

constexpr uint64_t kMsrVec = 1ULL << 25;
constexpr uint64_t kMsrSe  = 0x400ULL;
constexpr uint64_t kMsrEe  = 1ULL << 15;
#ifdef __LITTLE_ENDIAN__
constexpr uint64_t kMsrLe  = 1ULL << 0;
#else
constexpr uint64_t kMsrLe  = 0ULL;
#endif

void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* f = reinterpret_cast<TrapFrame64*>(ctx);
    *f = TrapFrame64{};
    ctx->fpu_valid = 0;
    ctx->altivec.valid = 0;
    ctx->step = false;
    f->r[1]  = user_sp;
    f->r[3]  = arg0;
    f->r[12] = entry; // ELFv2 global entry point address for TOC (r2) setup
    f->srr0  = entry;
    f->srr1  = (1ULL << 63) | kMsrVec | 0xF030ULL | kMsrLe; // SF | VEC | EE | PR | FP | ME | IR | DR | (LE)
}

constexpr hal::RegDesc kCtxRegs[] = {
    {"pc", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, srr0)), 8, hal::RegRole::kPc},
    {"sp", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, r[1])), 8, hal::RegRole::kSp},
    {"lr", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, lr)), 8, hal::RegRole::kRa},
    {"r0", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, r[0])), 8, hal::RegRole::kGp},
    {"r2", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, r[2])), 8, hal::RegRole::kGp},
    {"r3", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, r[3])), 8, hal::RegRole::kGp},
    {"r12", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, r[12])), 8, hal::RegRole::kGp},
    {"r13", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, r[13])), 8, hal::RegRole::kGp},
    {"ctr", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, ctr)), 8, hal::RegRole::kGp},
    {"cr", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, cr)), 8, hal::RegRole::kStatus, 0xFFFFFFFF},
    {"xer", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, xer)), 8, hal::RegRole::kStatus, 0xFFFFFFFF},
    {"msr", static_cast<uint16_t>(__builtin_offsetof(TrapFrame64, srr1)), 8, hal::RegRole::kStatus, 0},
};
bool ctx_reg(const hal::TaskContext* ctx, uint32_t idx, hal::CtxReg& out) {
    return hal::ctx_reg_from_table(kCtxRegs, sizeof(kCtxRegs) / sizeof(kCtxRegs[0]), ctx, idx, out);
}
bool ctx_set_reg(hal::TaskContext* ctx, uint32_t idx, hal::Word value) {
    return hal::ctx_set_reg_from_table(kCtxRegs, sizeof(kCtxRegs) / sizeof(kCtxRegs[0]), ctx, idx, value);
}

void ctx_set_step(hal::TaskContext* ctx, bool on) {
    auto* f = reinterpret_cast<TrapFrame64*>(ctx);
    f->srr1 = on ? f->srr1 | kMsrSe : f->srr1 & ~kMsrSe;
    ctx->step = on;
}

hal::Word ctx_get_retval(const hal::TaskContext* ctx) { return reinterpret_cast<const TrapFrame64*>(ctx)->r[3]; }
void ctx_set_retval(hal::TaskContext* ctx, hal::Word value) { reinterpret_cast<TrapFrame64*>(ctx)->r[3] = value; }
void task_grant_io(hal::TaskContext*) {}
void ctx_set_tls(hal::TaskContext* ctx, hal::Word tls) { reinterpret_cast<TrapFrame64*>(ctx->storage)->r[13] = tls; }
hal::Word ctx_get_tls(const hal::TaskContext* ctx) {
    return static_cast<hal::Word>(reinterpret_cast<const TrapFrame64*>(ctx->storage)->r[13]);
}

alignas(16) const uint8_t g_zero_fpu[544]{};
alignas(16) const hal::TaskContext::AltiVecState g_zero_altivec{};

void fpu_save(uint8_t* p) {
    uint64_t msr = 0, msr_fp = 0;
    asm volatile(
        "mfmsr %[msr]\n"
        "ori %[msr_fp], %[msr], 0x2000\n"
        "mtmsrd %[msr_fp]\nisync\n"
        "stfd 0,   0(%[p])\n"  "stfd 1,   8(%[p])\n"  "stfd 2,  16(%[p])\n"  "stfd 3,  24(%[p])\n"
        "stfd 4,  32(%[p])\n"  "stfd 5,  40(%[p])\n"  "stfd 6,  48(%[p])\n"  "stfd 7,  56(%[p])\n"
        "stfd 8,  64(%[p])\n"  "stfd 9,  72(%[p])\n"  "stfd 10, 80(%[p])\n"  "stfd 11, 88(%[p])\n"
        "stfd 12, 96(%[p])\n"  "stfd 13,104(%[p])\n"  "stfd 14,112(%[p])\n"  "stfd 15,120(%[p])\n"
        "stfd 16,128(%[p])\n"  "stfd 17,136(%[p])\n"  "stfd 18,144(%[p])\n"  "stfd 19,152(%[p])\n"
        "stfd 20,160(%[p])\n"  "stfd 21,168(%[p])\n"  "stfd 22,176(%[p])\n"  "stfd 23,184(%[p])\n"
        "stfd 24,192(%[p])\n"  "stfd 25,200(%[p])\n"  "stfd 26,208(%[p])\n"  "stfd 27,216(%[p])\n"
        "stfd 28,224(%[p])\n"  "stfd 29,232(%[p])\n"  "stfd 30,240(%[p])\n"  "stfd 31,248(%[p])\n"
        "mffs 0\nstfd 0, 256(%[p])\nlfd 0, 0(%[p])\n"
        "mtmsrd %[msr]\nisync\n"
        : [msr] "=&r"(msr), [msr_fp] "=&r"(msr_fp)
        : [p] "b"(p)
        : "memory");
}

void fpu_restore(const uint8_t* p) {
    uint64_t msr = 0, msr_fp = 0;
    asm volatile(
        "mfmsr %[msr]\n"
        "ori %[msr_fp], %[msr], 0x2000\n"
        "mtmsrd %[msr_fp]\nisync\n"
        "lfd 0, 256(%[p])\nmtfsf 0xFF, 0\n"
        "lfd 0,   0(%[p])\n"  "lfd 1,   8(%[p])\n"  "lfd 2,  16(%[p])\n"  "lfd 3,  24(%[p])\n"
        "lfd 4,  32(%[p])\n"  "lfd 5,  40(%[p])\n"  "lfd 6,  48(%[p])\n"  "lfd 7,  56(%[p])\n"
        "lfd 8,  64(%[p])\n"  "lfd 9,  72(%[p])\n"  "lfd 10, 80(%[p])\n"  "lfd 11, 88(%[p])\n"
        "lfd 12, 96(%[p])\n"  "lfd 13,104(%[p])\n"  "lfd 14,112(%[p])\n"  "lfd 15,120(%[p])\n"
        "lfd 16,128(%[p])\n"  "lfd 17,136(%[p])\n"  "lfd 18,144(%[p])\n"  "lfd 19,152(%[p])\n"
        "lfd 20,160(%[p])\n"  "lfd 21,168(%[p])\n"  "lfd 22,176(%[p])\n"  "lfd 23,184(%[p])\n"
        "lfd 24,192(%[p])\n"  "lfd 25,200(%[p])\n"  "lfd 26,208(%[p])\n"  "lfd 27,216(%[p])\n"
        "lfd 28,224(%[p])\n"  "lfd 29,232(%[p])\n"  "lfd 30,240(%[p])\n"  "lfd 31,248(%[p])\n"
        "mtmsrd %[msr]\nisync\n"
        : [msr] "=&r"(msr), [msr_fp] "=&r"(msr_fp)
        : [p] "b"(p)
        : "memory");
}

void altivec_save(hal::TaskContext::AltiVecState& v) {
    uint64_t msr = 0, msr_v = 0;
    uint32_t vrsave = 0;
    uint8_t* p = v.regs;
    asm volatile(
        ".machine push\n.machine altivec\n"
        "mfmsr %[msr]\n"
        "oris %[msr_v], %[msr], 0x0200\n"
        "mtmsrd %[msr_v]\nisync\n"
        "stvx 0, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 1, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 2, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 3, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 4, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 5, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 6, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 7, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 8, 0, %[p]\naddi %[p], %[p], 16\n"  "stvx 9, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 10, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 11, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 12, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 13, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 14, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 15, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 16, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 17, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 18, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 19, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 20, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 21, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 22, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 23, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 24, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 25, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 26, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 27, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 28, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 29, 0, %[p]\naddi %[p], %[p], 16\n"
        "stvx 30, 0, %[p]\naddi %[p], %[p], 16\n" "stvx 31, 0, %[p]\n"
        "mfvscr 0\nstvx 0, 0, %[vscr]\n"
        "lvx 0, 0, %[v0]\n"
        "mfspr %[vrsave], 256\n"
        "mtmsrd %[msr]\nisync\n.machine pop\n"
        : [p] "+&b"(p), [msr] "=&r"(msr), [msr_v] "=&r"(msr_v), [vrsave] "=&r"(vrsave)
        : [vscr] "b"(v.vscr), [v0] "b"(v.regs)
        : "memory");
    v.vrsave = vrsave;
    v.valid = 1;
}

void altivec_restore(const hal::TaskContext::AltiVecState& v) {
    uint64_t msr = 0, msr_v = 0;
    const uint8_t* p = v.regs;
    asm volatile(
        ".machine push\n.machine altivec\n"
        "mfmsr %[msr]\n"
        "oris %[msr_v], %[msr], 0x0200\n"
        "mtmsrd %[msr_v]\nisync\n"
        "mtspr 256, %[vrsave]\n"
        "lvx 0, 0, %[vscr]\nmtvscr 0\n"
        "lvx 0, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 1, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 2, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 3, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 4, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 5, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 6, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 7, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 8, 0, %[p]\naddi %[p], %[p], 16\n"  "lvx 9, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 10, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 11, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 12, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 13, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 14, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 15, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 16, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 17, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 18, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 19, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 20, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 21, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 22, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 23, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 24, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 25, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 26, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 27, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 28, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 29, 0, %[p]\naddi %[p], %[p], 16\n"
        "lvx 30, 0, %[p]\naddi %[p], %[p], 16\n" "lvx 31, 0, %[p]\n"
        "mtmsrd %[msr]\nisync\n.machine pop\n"
        : [p] "+&b"(p), [msr] "=&r"(msr), [msr_v] "=&r"(msr_v)
        : [vscr] "b"(v.vscr), [vrsave] "r"(v.vrsave)
        : "memory");
}

void ctx_store(hal::TaskContext* ctx) {
    if (!ctx || g_current_ctx != ctx) return;
    fpu_save(ctx->fpu);
    ctx->fpu_valid = 1;
    altivec_save(ctx->altivec);
}

void ctx_load(const hal::TaskContext* ctx) {
    if (!ctx || g_current_ctx != ctx) return;
    fpu_restore(ctx->fpu_valid ? ctx->fpu : g_zero_fpu);
    altivec_restore(ctx->altivec.valid ? ctx->altivec : g_zero_altivec);
}

void task_set_current(hal::TaskContext* ctx, hal::AspaceId aspace) {
    const bool changed = g_current_ctx != ctx;
    if (changed) ctx_store(g_current_ctx);
    g_current_ctx = ctx;
    if (changed) ctx_load(ctx);
    g_current_task = ctx ? reinterpret_cast<TrapFrame64*>(ctx) : nullptr;
    g_current_aspace = aspace;
    aspace_switch(aspace);
}

[[noreturn]] void task_run_current() {
    aspace_switch(g_current_aspace);
    hal_enter_user_mode_asm(g_current_task->srr0, g_current_task->r[1], g_current_task->r[3], g_current_task->srr1);
}

hal::CpuId current_cpu_id() { return 0; }
const char* cpu_start(hal::CpuId, void (*)(hal::CpuId)) { return "single CPU platform"; }
void ipi_send(hal::CpuId) {}
[[noreturn]] void halt() { for (;;) hcall(kHCede); }
[[noreturn]] void cpu_idle() { halt(); }
void shutdown() { halt(); }
void reboot() { halt(); }

void wait_for_interrupt() {
    // Move r1 past the ELFv2 288-byte red zone before enabling interrupts.
    uint64_t msr = 0;
    asm volatile("mfmsr %0" : "=r"(msr));
    asm volatile("addi 1, 1, -512\n sync\n mtmsrd %0, 1\n isync\n mtmsrd %1, 1\n isync\n addi 1, 1, 512"
                 : : "r"(msr | kMsrEe), "r"(msr & ~kMsrEe) : "memory");
}

uint32_t pci_read32(uint8_t, uint8_t, uint8_t, uint16_t) { return 0xFFFFFFFFu; }
void pci_write32(uint8_t, uint8_t, uint8_t, uint16_t, uint32_t) {}

} // namespace

extern "C" void hal_trap_handler(TrapFrame64* frame) {
    const bool from_user = (frame->srr1 & (1ULL << 14)) != 0; // MSR.PR
    if (from_user && g_current_task) *g_current_task = *frame;
    TrapFrame64* caller = from_user ? g_current_task : nullptr;

    if (frame->vector == 0x900) { // Decrementer timer interrupt
        if (!from_user) frame->srr1 &= ~kMsrEe;
        if (g_callbacks && g_callbacks->on_timer_tick) g_callbacks->on_timer_tick();
        if (from_user && g_current_task) *frame = *g_current_task;
        return;
    }

    if (frame->vector == 0xC00) { // System Call (sc)
        if (g_callbacks && g_callbacks->on_syscall) {
            const intptr_t res = g_callbacks->on_syscall(frame->r[0], frame->r[3], frame->r[4], frame->r[5]);
            if (caller && g_current_task == caller) caller->r[3] = static_cast<uint64_t>(res);
            else if (!caller) frame->r[3] = static_cast<uint64_t>(res);
        } else if (caller && g_current_task == caller) {
            caller->r[3] = static_cast<uint64_t>(-1);
        }
        if (from_user && g_current_task) *frame = *g_current_task;
        return;
    }

    if (!from_user) halt();

    const bool step = frame->vector == 0xD00;
    const bool brk = frame->vector == 0x700 && (frame->srr1 & 0x20000u) != 0;
    if ((step || brk) && caller && g_callbacks &&
        g_callbacks->on_debug_trap(step ? hal::DebugTrap::kStep : hal::DebugTrap::kBreakpoint)) {
        *frame = *g_current_task;
        return;
    }

    uint64_t dar = 0, status = 0;
    asm volatile("mfdar %0; mfdsisr %1" : "=r"(dar), "=r"(status));
    if (frame->vector == 0x400) dar = frame->srr0, status = frame->srr1;
    if ((frame->vector == 0x300 || frame->vector == 0x400) && htab_refill(dar, status, frame->vector == 0x300)) return;
    if (g_callbacks && g_callbacks->on_user_fault) {
        g_callbacks->on_user_fault(frame->vector, frame->srr0, dar);
        if (g_current_task) {
            *frame = *g_current_task;
            return;
        }
    }
    halt();
}

extern "C" [[noreturn]] void hal_main(uintptr_t dtb_pa) {
    // Set hypervisor exception endianness (ILE=1 for ppc64le, ILE=0 for ppc64 BE) and AIL=0.
    hcall(kHSetMode, 0, 2, 0, 0); // AIL = 0 (vectors at 0x0000)
#ifdef __LITTLE_ENDIAN__
    hcall(kHSetMode, 1, 4, 0, 0); // H_SET_MODE_RESOURCE_LE = 1 (little-endian interrupts)
#endif

    const uint64_t trap_sp = reinterpret_cast<uint64_t>(_trap_stack_top);
    asm volatile("mtsprg 2, %0" : : "r"(trap_sp));

    install_vector(0x300, hal_vec_dsi);
    install_vector(0x380, hal_vec_dslb);
    install_vector(0x400, hal_vec_isi);
    install_vector(0x480, hal_vec_islb);
    install_vector(0x500, hal_vec_prog);
    install_vector(0x600, hal_vec_prog);
    install_vector(0x700, hal_vec_prog);
    install_vector(0x800, hal_vec_prog);
    install_vector(0x900, hal_vec_dec);
    install_vector(0xC00, hal_vec_sc);
    install_vector(0xD00, hal_vec_trace);

    // Probe the exact hypervisor-allocated HPT size via H_READ (works with or without FDT).
    uint64_t hpt_ptes = 1ULL << 14; // 256 KiB minimum (16384 PTEs)
    while (hpt_ptes < (1ULL << 30) && hcall(kHRead, 0, hpt_ptes) == kHSuccess) hpt_ptes <<= 1;
    g_htab_mask = (hpt_ptes / 8u) - 1u;

    uint64_t ram_end = 256ULL << 20;
    if (dtb_pa) {
        hal::fdt::FdtView fdt;
        if (hal::fdt::FdtView::parse(dtb_pa, fdt)) {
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
                    if (n.get_reg(0, base, size) && base == 0 && size >= (64ULL << 20)) ram_end = size;
                }
                if (n.device_type && hal::fdt::detail::str_eq(n.device_type, "cpu")) {
                    g_timebase_hz = n.prop_u32("timebase-frequency", static_cast<uint32_t>(g_timebase_hz));
                    uint32_t len = 0;
                    if (const auto* pft = n.prop("ibm,pft-size", &len); pft && len >= 8) {
                        const uint32_t pft_shift = abi::rd_be32(pft + 4);
                        if (pft_shift >= 18 && pft_shift <= 46) g_htab_mask = (1ULL << (pft_shift - 7u)) - 1ULL;
                    }
                }
            });
        }
    }

    const uint64_t kern_end = (reinterpret_cast<uint64_t>(_kernel_end) + 0xFFFFFu) & ~0xFFFFFULL;
    const uint64_t usable_base = (kern_end > 0x02000000ULL) ? kern_end : 0x02000000ULL;
    // Keep the top 16 MiB clear of the FDT / SLOF / RTAS area.
    const uint64_t usable_end = (ram_end > usable_base + (32ULL << 20)) ? (ram_end - (16ULL << 20)) : ram_end;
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
        .ctx_set_retval = ctx_set_retval,
        .ctx_set_tls = ctx_set_tls,
        .ctx_get_tls = ctx_get_tls,
        .ctx_store = ctx_store,
        .ctx_load = ctx_load,
        .ctx_reg = ctx_reg,
        .ctx_set_reg = ctx_set_reg,
        .ctx_set_step = ctx_set_step,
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
        .page_size = 4096,
        .platform_blob = dtb_pa,
        .timer_freq_hz = g_timebase_hz,
        .user_vbase = kUserVirtBase,
        .user_vsize = kUserVirtSize,
        .mem_regions = g_mem_regions,
        .mem_region_count = 1,
        .modules = g_boot_modules,
        .module_count = mod_count,
        .cpu_count = 1,
        .idle_ticks = true,
        .console_kind = 0, // HAL console (PAPR vterm)
        .console_io_port = 0,
        .console_irq = 0,
        .reserved_pad = 0,
        .console_phys = 0,
        .blk_mmio_phys = 0,
        .net_mmio_phys = 0,
        .blk_io_port = 0,
        .net_io_port = 0,
        .blk_irq = 0,
        .net_irq = 0,
#ifdef __LITTLE_ENDIAN__
        .arch_name = "ppc64le",
#else
        .arch_name = "ppc64",
#endif
        .platform_name = "pseries",
        .pci_io_phys = 0,
        .call_frame = 32, // back chain, CR, link register and TOC
        .cmdline = g_cmdline,
    };

    kern_main(ops, boot);
}
