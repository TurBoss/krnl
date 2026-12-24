// MIPS32 HAL core for both byte orders: TLB from two-level tables, traps, FPU, thread pointer, caches, CP0 timer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "abi/ring.h"
#include "frame.h"
#include "hal/hal.h"
#include "../../common/aspace_registry.h"
#include "../../common/boot_mods.h"
#include "../../common/percpu.h"
#include "../../common/rtc.h"
#include "../../common/usercopy.h"

extern "C" {
extern char _kernel_start[], _kernel_end[];
extern char hal_wait_begin[], hal_wait_end[];

void hal_tlb_refill();
void hal_vec_general();
void hal_wait_for_interrupt();
[[noreturn]] void hal_enter_user_mode_asm(const TrapFrame* frame);

// Tables of the loaded address space, read by hal_tlb_refill: 1024 pointers to 1024 EntryLo words each.
uint32_t** g_cur_pgd;
}

static_assert(sizeof(TrapFrame) <= sizeof(hal::TaskContext::storage), "TaskContext too small");

#define MIPS_MFC0(reg, sel) ({ uint32_t v_; asm volatile("mfc0 %0, $" #reg ", " #sel : "=r"(v_)); v_; })
#define MIPS_MTC0(reg, sel, v) asm volatile("mtc0 %0, $" #reg ", " #sel "; ehb" : : "r"(static_cast<uint32_t>(v)) : "memory")

namespace mips_hal {

constexpr uint32_t kPageSize  = 4096u;
constexpr uint32_t kKseg0Base = 0x80000000u;
constexpr uint32_t kKseg1Base = 0xA0000000u;
constexpr uint32_t kKsegSize  = 0x20000000u; // physical memory that KSEG0 and KSEG1 reach

// KUSEG without its first megabyte and its last page
constexpr uint32_t kUserVirtBase = 0x00100000u;
constexpr uint32_t kUserVirtEnd  = 0x7FFFF000u;
constexpr uint32_t kUserVirtSize = kUserVirtEnd - kUserVirtBase;
constexpr uint32_t kPgdEntries   = 1024u, kPtEntries = 1024u;

constexpr uint32_t kStatusIe = 1u << 0, kStatusExl = 1u << 1, kStatusUser = 1u << 4, kStatusCu1 = 1u << 29;
constexpr uint32_t kCauseBd = 1u << 31, kCauseIp7 = 1u << 15;
constexpr uint32_t kIpShift = 8u, kIpMask = 0xFF00u;

// EntryLo: PFN from bit 6, cache attribute in bits 5:3, dirty (writable), valid, global
constexpr uint32_t kLoValid = 1u << 1, kLoDirty = 1u << 2, kLoCacheShift = 3u, kLoPfnShift = 6u;
constexpr uint32_t kCacheUncached = 2u, kCacheCached = 3u;
constexpr uint32_t kAsidMask = 0xFFu;

enum Exc : uint32_t {
    kExcInt = 0, kExcMod = 1, kExcTlbL = 2, kExcTlbS = 3, kExcAdEL = 4, kExcAdES = 5, kExcSys = 8, kExcBp = 9,
    kExcRi = 10, kExcCpU = 11, kExcFpe = 15,
};

struct Platform {
    uint32_t status_im = kCauseIp7;   // interrupt lines enabled in Status
    bool cp0_timer = true;            // Count/Compare on IP7 give the tick
    uint32_t cca_write_combine = kCacheUncached;
    bool icache_vtag = false;         // instruction cache tagged with virtual address and ASID (XBurst)
    void (*irq)(uint32_t pending) = nullptr; // lines of Cause that are pending and enabled
    void (*console_write)(const char* s, size_t len) = nullptr;
};

struct AspaceRec {
    uint32_t** pgd;
    uint32_t asid; // generation above the 8 bits of EntryHi
};

struct Caches {
    uint32_t iline = 0, dline = 0, sline = 0; // line sizes in bytes, 0 without that cache
    uint32_t dway = 0;                        // bytes of one way of the data cache
    uint32_t isize = 0;                       // bytes of the instruction cache
};

struct State {
    Platform plat{};
    uint32_t tlb_entries = 0;
    bool fpu = false;
    bool user_local = false; // the CPU has the UserLocal register for rdhwr $29
    Caches cache{};

    uint32_t last_count = 0;
    uint64_t count_hi = 0;
    uint32_t compare_target = 0;

    hal::AspaceRegistry<AspaceRec> aspaces;
    uint32_t asid_gen = kAsidMask + 1u;
    uint32_t asid_next = 1;
    hal::AspaceId loaded_aspace = hal::kInvalidAspace;

    const hal::KernelCallbacks* callbacks = nullptr;
    TrapFrame* current_task = nullptr;
    hal::TaskContext* current_ctx = nullptr;
    hal::AspaceId current_aspace = hal::kInvalidAspace;
};

inline State g_state;
alignas(4096) inline uint32_t* g_no_pgd[kPgdEntries]{};
alignas(16) inline const uint8_t g_zero_fpu[sizeof(hal::TaskContext::fpu)]{};

#define MIPS_GP(name, n) {name, static_cast<uint16_t>(offsetof(TrapFrame, gpr[n])), 4, hal::RegRole::kGp}
constexpr hal::RegDesc kCtxRegs[] = {
    {"pc", static_cast<uint16_t>(offsetof(TrapFrame, epc)), 4, hal::RegRole::kPc},
    {"sp", static_cast<uint16_t>(offsetof(TrapFrame, gpr[29])), 4, hal::RegRole::kSp},
    {"s8", static_cast<uint16_t>(offsetof(TrapFrame, gpr[30])), 4, hal::RegRole::kFp},
    {"ra", static_cast<uint16_t>(offsetof(TrapFrame, gpr[31])), 4, hal::RegRole::kRa},
    MIPS_GP("at", 1), MIPS_GP("v0", 2), MIPS_GP("v1", 3), MIPS_GP("a0", 4), MIPS_GP("a1", 5), MIPS_GP("a2", 6),
    MIPS_GP("a3", 7), MIPS_GP("t0", 8), MIPS_GP("t1", 9), MIPS_GP("t2", 10), MIPS_GP("t3", 11), MIPS_GP("t4", 12),
    MIPS_GP("t5", 13), MIPS_GP("t6", 14), MIPS_GP("t7", 15), MIPS_GP("s0", 16), MIPS_GP("s1", 17), MIPS_GP("s2", 18),
    MIPS_GP("s3", 19), MIPS_GP("s4", 20), MIPS_GP("s5", 21), MIPS_GP("s6", 22), MIPS_GP("s7", 23), MIPS_GP("t8", 24),
    MIPS_GP("t9", 25), MIPS_GP("k0", 26), MIPS_GP("k1", 27), MIPS_GP("gp", 28),
    {"lo", static_cast<uint16_t>(offsetof(TrapFrame, lo)), 4, hal::RegRole::kGp},
    {"hi", static_cast<uint16_t>(offsetof(TrapFrame, hi)), 4, hal::RegRole::kGp},
    {"status", static_cast<uint16_t>(offsetof(TrapFrame, status)), 4, hal::RegRole::kStatus, 0},
    {"cause", static_cast<uint16_t>(offsetof(TrapFrame, cause)), 4, hal::RegRole::kStatus, 0},
    {"badva", static_cast<uint16_t>(offsetof(TrapFrame, badvaddr)), 4, hal::RegRole::kStatus, 0},
};
#undef MIPS_GP

inline bool ctx_reg(const hal::TaskContext* ctx, uint32_t idx, hal::CtxReg& out) {
    return hal::ctx_reg_from_table(kCtxRegs, sizeof(kCtxRegs) / sizeof(kCtxRegs[0]), ctx, idx, out);
}
inline bool ctx_set_reg(hal::TaskContext* ctx, uint32_t idx, hal::Word value) {
    return hal::ctx_set_reg_from_table(kCtxRegs, sizeof(kCtxRegs) / sizeof(kCtxRegs[0]), ctx, idx, value);
}

inline uintptr_t direct_ptr(hal::PhysAddr pa) { return pa < kKsegSize ? kKseg0Base + static_cast<uint32_t>(pa) : 0; }
inline uintptr_t device_ptr(hal::PhysAddr pa) { return pa < kKsegSize ? kKseg1Base + static_cast<uint32_t>(pa) : 0; }
inline hal::PhysAddr virt_to_phys(uintptr_t va) { return va - kKseg0Base; }

inline void* map_mmio(hal::PhysAddr pa, size_t len) {
    return pa < kKsegSize && len <= kKsegSize - pa ? reinterpret_cast<void*>(device_ptr(pa)) : nullptr;
}

inline void print(const char* s) {
    size_t n = 0;
    while (s[n]) ++n;
    if (g_state.plat.console_write) g_state.plat.console_write(s, n);
}

inline void print_hex(uint32_t v) {
    char buf[9];
    for (int i = 0; i < 8; ++i) buf[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 0xFu];
    buf[8] = 0;
    print(buf);
}

[[noreturn]] inline void halt() {
    MIPS_MTC0(12, 0, MIPS_MFC0(12, 0) & ~kStatusIe);
    for (;;) asm volatile("wait");
}

[[noreturn]] inline void die(const char* what, const TrapFrame* f) {
    print("[mips] ");
    print(what);
    print("\nepc ");
    print_hex(f->epc);
    print(" status ");
    print_hex(f->status);
    print(" cause ");
    print_hex(f->cause);
    print(" badvaddr ");
    print_hex(f->badvaddr);
    for (uint32_t i = 0; i < 32; ++i) {
        print(i % 4 ? " " : "\n");
        print_hex(f->gpr[i]);
    }
    print("\n");
    halt();
}

// =========================================================================
// CP0 Count/Compare timer: Count runs at a rate the platform measures
// =========================================================================
inline uint32_t cp0_count() { return MIPS_MFC0(9, 0); }

inline void cp0_write_compare(uint32_t v) {
    g_state.compare_target = v;
    MIPS_MTC0(11, 0, v);
}

// The kernel reads the time at least once per wrap of the 32 bits.
inline uint64_t timer_now() {
    const uint32_t cur = cp0_count();
    if (cur < g_state.last_count) g_state.count_hi += 1ULL << 32;
    g_state.last_count = cur;
    return g_state.count_hi | cur;
}

// Count can pass a near Compare value before it is written: the match would then come a whole wrap later.
inline void timer_set_next(uint64_t deadline_ticks) {
    constexpr uint64_t kMinDelta = 2000u, kMaxDelta = 0x7FFFFFFFu;
    const uint64_t now = timer_now();
    uint64_t delta = deadline_ticks > now ? deadline_ticks - now : kMinDelta;
    if (delta < kMinDelta) delta = kMinDelta;
    if (delta > kMaxDelta) delta = kMaxDelta;
    for (uint32_t step = static_cast<uint32_t>(delta);; step = step < kMaxDelta / 2u ? step * 2u : step) {
        const uint32_t target = cp0_count() + step;
        cp0_write_compare(target);
        if (static_cast<int32_t>(cp0_count() - target) < 0) break;
    }
}

// =========================================================================
// Caches: line sizes from Config1 and Config2, hit operations through KSEG0
// =========================================================================
inline void cache_probe() {
    const uint32_t config = MIPS_MFC0(16, 0);
    if (!(config >> 31)) return;
    const uint32_t c1 = MIPS_MFC0(16, 1);
    if (const uint32_t il = c1 >> 19 & 7u) {
        g_state.cache.iline = 2u << il;
        g_state.cache.isize = (64u << (c1 >> 22 & 7u)) * g_state.cache.iline * ((c1 >> 16 & 7u) + 1u);
    }
    if (const uint32_t dl = c1 >> 10 & 7u) {
        g_state.cache.dline = 2u << dl;
        g_state.cache.dway = (64u << (c1 >> 13 & 7u)) * g_state.cache.dline;
    }
    g_state.tlb_entries = (c1 >> 25 & 63u) + 1u;
    g_state.fpu = c1 & 1u;
    if (!(c1 >> 31)) return;
    const uint32_t c2 = MIPS_MFC0(16, 2);
    if (const uint32_t sl = c2 >> 4 & 15u) g_state.cache.sline = 2u << sl;
    if (c2 >> 31) g_state.user_local = MIPS_MFC0(16, 3) >> 13 & 1u;
}

#define MIPS_CACHE_RANGE(op, line, start, end)                                                             \
    for (uintptr_t a_ = (start) & ~static_cast<uintptr_t>((line) - 1u); (line) && a_ < (end); a_ += (line)) \
        asm volatile("cache " #op ", 0(%0)" : : "r"(a_) : "memory")

inline void icache_invalidate_all() {
    MIPS_CACHE_RANGE(0x00, g_state.cache.iline, kKseg0Base, kKseg0Base + g_state.cache.isize); // Index_Invalidate_I
}

// Code written through KSEG0 reaches memory and the instruction cache drops its copy.
// A virtually tagged cache holds user code under addresses a hit operation here cannot name.
inline void icache_sync(hal::PhysAddr pa, size_t len) {
    const uintptr_t start = direct_ptr(pa), end = start + len;
    if (!start || !len) return;
    MIPS_CACHE_RANGE(0x19, g_state.cache.dline, start, end); // Hit_Writeback_D
    if (g_state.plat.icache_vtag) icache_invalidate_all();
    else MIPS_CACHE_RANGE(0x10, g_state.cache.iline, start, end); // Hit_Invalidate_I
    asm volatile("sync" ::: "memory");
}

// For devices that do not see the caches: the lines go to memory and are dropped.
inline void cache_clean(hal::PhysAddr pa, size_t len) {
    const uintptr_t start = direct_ptr(pa), end = start + len;
    if (!start || !len) return;
    MIPS_CACHE_RANGE(0x15, g_state.cache.dline, start, end); // Hit_Writeback_Inv_D
    MIPS_CACHE_RANGE(0x17, g_state.cache.sline, start, end); // Hit_Writeback_Inv_SD
    asm volatile("sync" ::: "memory");
}

// =========================================================================
// TLB and address spaces
// =========================================================================
inline void tlb_write_indexed(uint32_t idx, uint32_t hi, uint32_t lo0, uint32_t lo1) {
    asm volatile("mtc0 %0, $10; mtc0 %1, $2; mtc0 %2, $3; mtc0 %3, $0; ehb; tlbwi; ehb"
                 : : "r"(hi), "r"(lo0), "r"(lo1), "r"(idx) : "memory");
}

// An entry that matches nothing: a KSEG0 address, one per index so that no two entries are equal.
inline uint32_t tlb_unused_hi(uint32_t idx) { return kKseg0Base + (idx << 13); }

inline void tlb_flush_all() {
    const uint32_t hi = MIPS_MFC0(10, 0);
    for (uint32_t i = 0; i < g_state.tlb_entries; ++i) tlb_write_indexed(i, tlb_unused_hi(i), 0, 0);
    MIPS_MTC0(10, 0, hi);
}

inline void tlb_flush_asid(uint32_t asid) {
    const uint32_t saved = MIPS_MFC0(10, 0);
    for (uint32_t i = 0; i < g_state.tlb_entries; ++i) {
        uint32_t hi;
        asm volatile("mtc0 %1, $0; ehb; tlbr; ehb; mfc0 %0, $10" : "=&r"(hi) : "r"(i) : "memory");
        if (hi < kKseg0Base && (hi & kAsidMask) == asid) tlb_write_indexed(i, tlb_unused_hi(i), 0, 0);
    }
    MIPS_MTC0(10, 0, saved);
}

// Replaces the pair of va in the TLB if it is there.
inline void tlb_update(uint32_t va, uint32_t asid, uint32_t lo0, uint32_t lo1) {
    const uint32_t saved = MIPS_MFC0(10, 0);
    int32_t idx;
    asm volatile("mtc0 %1, $10; ehb; tlbp; ehb; mfc0 %0, $0" : "=&r"(idx) : "r"((va & ~0x1FFFu) | asid) : "memory");
    if (idx >= 0) asm volatile("mtc0 %0, $2; mtc0 %1, $3; ehb; tlbwi; ehb" : : "r"(lo0), "r"(lo1) : "memory");
    MIPS_MTC0(10, 0, saved);
}

inline void tlb_init() {
    MIPS_MTC0(5, 0, 0); // PageMask: 4 KiB pages
    MIPS_MTC0(6, 0, 0); // Wired
    MIPS_MTC0(10, 0, 0);
    tlb_flush_all();
    g_cur_pgd = g_no_pgd;
}

inline bool asid_live(const AspaceRec* r) { return r->asid != 0 && (r->asid & ~kAsidMask) == g_state.asid_gen; }

inline uint32_t asid_get(AspaceRec* r) {
    if (!asid_live(r)) {
        if (g_state.asid_next > kAsidMask) {
            g_state.asid_gen += kAsidMask + 1u;
            g_state.asid_next = 1;
            tlb_flush_all();
            if (g_state.plat.icache_vtag) icache_invalidate_all(); // its tags hold the ASIDs handed out anew
        }
        r->asid = g_state.asid_gen | g_state.asid_next++;
    }
    return r->asid & kAsidMask;
}

inline bool user_va(hal::VirtAddr va) { return va >= kUserVirtBase && va < kUserVirtEnd; }

inline void* alloc_table() {
    if (!g_state.callbacks || !g_state.callbacks->alloc_pt_page) return nullptr;
    const hal::PhysAddr pa = g_state.callbacks->alloc_pt_page();
    auto* p = reinterpret_cast<uint32_t*>(pa ? direct_ptr(pa) : 0);
    if (!p) {
        if (pa && g_state.callbacks->free_pt_page) g_state.callbacks->free_pt_page(pa);
        return nullptr;
    }
    for (uint32_t i = 0; i < kPageSize / 4u; ++i) p[i] = 0;
    return p;
}

inline void free_table(void* p) {
    if (p && g_state.callbacks && g_state.callbacks->free_pt_page)
        g_state.callbacks->free_pt_page(virt_to_phys(reinterpret_cast<uintptr_t>(p)));
}

inline hal::AspaceId aspace_create() {
    auto** pgd = static_cast<uint32_t**>(alloc_table());
    if (!pgd) return hal::kInvalidAspace;
    const hal::AspaceId id = g_state.aspaces.alloc();
    if (id == hal::kInvalidAspace) {
        free_table(pgd);
        return id;
    }
    *g_state.aspaces.get(id) = AspaceRec{pgd, 0};
    return id;
}

inline void aspace_destroy(hal::AspaceId aspace) {
    AspaceRec* r = g_state.aspaces.get(aspace);
    if (!r) return;
    if (g_state.loaded_aspace == aspace) {
        g_state.loaded_aspace = hal::kInvalidAspace;
        g_cur_pgd = g_no_pgd;
    }
    if (g_state.current_aspace == aspace) g_state.current_aspace = hal::kInvalidAspace;
    if (asid_live(r)) tlb_flush_asid(r->asid & kAsidMask);
    for (uint32_t i = 0; i < kPgdEntries; ++i) free_table(r->pgd[i]);
    free_table(r->pgd);
    r->pgd = nullptr;
    g_state.aspaces.release(aspace);
}

inline bool aspace_map_page(hal::AspaceId aspace, hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    AspaceRec* r = g_state.aspaces.get(aspace);
    if (!r || !r->pgd || !user_va(va)) return false;
    uint32_t*& pt = r->pgd[va >> 22];
    if (!pt) {
        if (flags == 0) return true;
        if (!(pt = static_cast<uint32_t*>(alloc_table()))) return false;
    }
    const uint32_t idx = va >> 12 & (kPtEntries - 1u);
    if (flags == 0) {
        pt[idx] = 0;
    } else {
        uint32_t cca = kCacheCached;
        if (flags & hal::kMapDevice) cca = flags & hal::kMapWriteCombine ? g_state.plat.cca_write_combine : kCacheUncached;
        pt[idx] = static_cast<uint32_t>(pa >> 12) << kLoPfnShift | cca << kLoCacheShift |
                  (flags & hal::kMapWrite ? kLoDirty : 0u) | kLoValid;
    }
    if (asid_live(r)) tlb_update(va, r->asid & kAsidMask, pt[idx & ~1u], pt[idx | 1u]);
    return true;
}

inline bool aspace_query_page(hal::AspaceId aspace, hal::VirtAddr va, hal::PhysAddr* out_pa, uint32_t* out_flags) {
    const AspaceRec* r = g_state.aspaces.get(aspace);
    if (!r || !r->pgd || !user_va(va)) return false;
    const uint32_t* pt = r->pgd[va >> 22];
    const uint32_t lo = pt ? pt[va >> 12 & (kPtEntries - 1u)] : 0;
    if (!(lo & kLoValid)) return false;
    if (out_pa) *out_pa = static_cast<hal::PhysAddr>(lo >> kLoPfnShift) << 12;
    if (out_flags) {
        *out_flags = hal::kMapRead | hal::kMapExec | (lo & kLoDirty ? hal::kMapWrite : 0u) |
                     ((lo >> kLoCacheShift & 7u) != kCacheCached ? hal::kMapDevice : 0u);
    }
    return true;
}

inline void aspace_switch(hal::AspaceId aspace) {
    AspaceRec* r = g_state.aspaces.get(aspace);
    if (!r || !r->pgd) return;
    g_state.current_aspace = aspace;
    if (g_state.loaded_aspace == aspace && asid_live(r)) return;
    g_state.loaded_aspace = aspace;
    const uint32_t asid = asid_get(r);
    g_cur_pgd = r->pgd;
    MIPS_MTC0(10, 0, asid);
}

inline void phys_write(hal::PhysAddr pa, const void* src, size_t len) { hal::phys_write_bytes(pa, src, len, direct_ptr); }
inline void phys_zero(hal::PhysAddr pa, size_t len) { hal::phys_zero_bytes(pa, len, direct_ptr); }

inline bool translate_user_page(hal::VirtAddr va, bool write, hal::PhysAddr* pa_out) {
    uint32_t flags = 0;
    if (!aspace_query_page(g_state.current_aspace, va & ~static_cast<hal::VirtAddr>(kPageSize - 1u), pa_out, &flags)) return false;
    return !write || (flags & hal::kMapWrite);
}

inline bool copy_from_user(void* dst, hal::VirtAddr src_user, size_t len) {
    return hal::user_range_valid(src_user, len, kUserVirtBase, kUserVirtSize) &&
           hal::copy_from_user_pages<kPageSize>(dst, src_user, len, translate_user_page, direct_ptr);
}

inline bool copy_to_user(hal::VirtAddr dst_user, const void* src, size_t len) {
    return hal::user_range_valid(dst_user, len, kUserVirtBase, kUserVirtSize) &&
           hal::copy_to_user_pages<kPageSize>(dst_user, src, len, translate_user_page, direct_ptr);
}

inline void register_callbacks(const hal::KernelCallbacks* callbacks) {
    g_state.callbacks = callbacks;
    g_state.aspaces.init(callbacks, direct_ptr, 0);
}

// =========================================================================
// Task contexts. The FPU runs with FR = 0: sixteen doubles in the even registers.
// =========================================================================
inline void fpu_save(uint8_t* p) {
    uint32_t fcsr;
    asm volatile(
        ".set push\n.set hardfloat\n"
        "sdc1 $f0,   0(%[p])\n" "sdc1 $f2,   8(%[p])\n" "sdc1 $f4,  16(%[p])\n" "sdc1 $f6,  24(%[p])\n"
        "sdc1 $f8,  32(%[p])\n" "sdc1 $f10, 40(%[p])\n" "sdc1 $f12, 48(%[p])\n" "sdc1 $f14, 56(%[p])\n"
        "sdc1 $f16, 64(%[p])\n" "sdc1 $f18, 72(%[p])\n" "sdc1 $f20, 80(%[p])\n" "sdc1 $f22, 88(%[p])\n"
        "sdc1 $f24, 96(%[p])\n" "sdc1 $f26,104(%[p])\n" "sdc1 $f28,112(%[p])\n" "sdc1 $f30,120(%[p])\n"
        "cfc1 %[fcsr], $31\nsw %[fcsr], 128(%[p])\n.set pop\n"
        : [fcsr] "=&r"(fcsr) : [p] "r"(p) : "memory");
}

inline void fpu_restore(const uint8_t* p) {
    uint32_t fcsr;
    asm volatile(
        ".set push\n.set hardfloat\n"
        "ldc1 $f0,   0(%[p])\n" "ldc1 $f2,   8(%[p])\n" "ldc1 $f4,  16(%[p])\n" "ldc1 $f6,  24(%[p])\n"
        "ldc1 $f8,  32(%[p])\n" "ldc1 $f10, 40(%[p])\n" "ldc1 $f12, 48(%[p])\n" "ldc1 $f14, 56(%[p])\n"
        "ldc1 $f16, 64(%[p])\n" "ldc1 $f18, 72(%[p])\n" "ldc1 $f20, 80(%[p])\n" "ldc1 $f22, 88(%[p])\n"
        "ldc1 $f24, 96(%[p])\n" "ldc1 $f26,104(%[p])\n" "ldc1 $f28,112(%[p])\n" "ldc1 $f30,120(%[p])\n"
        "lw %[fcsr], 128(%[p])\nctc1 %[fcsr], $31\n.set pop\n"
        : [fcsr] "=&r"(fcsr) : [p] "r"(p) : "memory");
}

inline TrapFrame* frame_of(hal::TaskContext* ctx) { return reinterpret_cast<TrapFrame*>(ctx->storage); }
inline const TrapFrame* frame_of(const hal::TaskContext* ctx) { return reinterpret_cast<const TrapFrame*>(ctx->storage); }

inline void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    TrapFrame* f = frame_of(ctx);
    *f = {};
    ctx->fpu_valid = 0;
    ctx->step = false;
    ctx->tls = 0;
    f->gpr[4] = arg0;
    f->gpr[25] = entry; // $t9, as position-independent code expects it
    f->gpr[29] = user_sp;
    f->epc = entry;
    f->status = (g_state.fpu ? kStatusCu1 : 0u) | g_state.plat.status_im | kStatusUser | kStatusExl | kStatusIe;
}

inline hal::Word ctx_get_retval(const hal::TaskContext* ctx) { return frame_of(ctx)->gpr[2]; }
inline void ctx_set_retval(hal::TaskContext* ctx, hal::Word value) { frame_of(ctx)->gpr[2] = value; }
inline void task_grant_io(hal::TaskContext*) {}

inline void ctx_store(hal::TaskContext* ctx) {
    if (!ctx || g_state.current_ctx != ctx || !g_state.fpu) return;
    fpu_save(ctx->fpu);
    ctx->fpu_valid = 1;
}

inline void ctx_load(const hal::TaskContext* ctx) {
    if (!ctx || g_state.current_ctx != ctx) return;
    if (g_state.fpu) fpu_restore(ctx->fpu_valid ? ctx->fpu : g_zero_fpu);
    if (g_state.user_local) MIPS_MTC0(4, 2, ctx->tls);
}

// rdhwr $29 reads the thread pointer: from UserLocal, or the trap handler supplies it.
inline void ctx_set_tls(hal::TaskContext* ctx, hal::Word tls) {
    ctx->tls = tls;
    if (g_state.current_ctx == ctx && g_state.user_local) MIPS_MTC0(4, 2, tls);
}
inline hal::Word ctx_get_tls(const hal::TaskContext* ctx) { return ctx->tls; }

inline void task_set_current(hal::TaskContext* ctx, hal::AspaceId aspace) {
    if (g_state.current_ctx != ctx) {
        ctx_store(g_state.current_ctx);
        g_state.current_ctx = ctx;
        ctx_load(ctx);
    }
    g_state.current_task = ctx ? frame_of(ctx) : nullptr;
    if (aspace != hal::kInvalidAspace) aspace_switch(aspace);
}

[[noreturn]] inline void task_run_current() {
    if (!g_state.current_task) {
        print("[mips] no task to run\n");
        halt();
    }
    hal_enter_user_mode_asm(g_state.current_task);
}

inline hal::CpuId current_cpu_id() { return 0; }
inline const char* cpu_start(hal::CpuId, void (*)(hal::CpuId)) { return "single CPU"; }
inline void ipi_send(hal::CpuId) {}
inline void cpu_idle() {}
inline void wait_for_interrupt() { hal_wait_for_interrupt(); }

// =========================================================================
// Traps
// =========================================================================
inline uint32_t fcsr_read() {
    uint32_t v;
    asm volatile(".set push\n.set hardfloat\ncfc1 %0, $31\n.set pop" : "=r"(v));
    return v;
}

// Where the branch at pc goes, with the registers of f. False for anything that is no branch or jump.
inline bool branch_target(const TrapFrame* f, uint32_t pc, uint32_t insn, uint32_t* next) {
    const uint32_t op = insn >> 26, rs = insn >> 21 & 31u, rt = insn >> 16 & 31u;
    const int32_t a = static_cast<int32_t>(f->gpr[rs]), b = static_cast<int32_t>(f->gpr[rt]);
    const uint32_t rel = pc + 4u + (static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(insn))) << 2);
    bool taken;
    switch (op) {
    case 0: // SPECIAL: jr, jalr
        if ((insn & 0x3Eu) != 0x08u) return false;
        *next = f->gpr[rs];
        return true;
    case 1: // REGIMM: bltz, bgez, their link and likely forms
        if ((rt & 0x0Cu) != 0u) return false;
        taken = (rt & 1u) ? a >= 0 : a < 0;
        break;
    case 2: case 3: // j, jal
        *next = ((pc + 4u) & 0xF0000000u) | (insn & 0x03FFFFFFu) << 2;
        return true;
    case 4: case 20: taken = a == b; break;
    case 5: case 21: taken = a != b; break;
    case 6: case 22: taken = a <= 0; break;
    case 7: case 23: taken = a > 0; break;
    case 17: { // COP1: bc1f, bc1t and their likely forms
        if (rs != 8u || !g_state.fpu) return false;
        const uint32_t cc = insn >> 18 & 7u;
        const bool cond = fcsr_read() >> (cc ? 24u + cc : 23u) & 1u;
        taken = cond == ((insn >> 16 & 1u) != 0u);
        break;
    }
    default:
        return false;
    }
    *next = taken ? rel : pc + 8u;
    return true;
}

// Moves the frame past the instruction that trapped, which may sit in the delay slot of a branch.
inline bool skip_instruction(TrapFrame* f) {
    if (!(f->cause & kCauseBd)) {
        f->epc += 4u;
        return true;
    }
    uint32_t insn = 0, next = 0;
    if (!copy_from_user(&insn, f->epc, sizeof(insn)) || !branch_target(f, f->epc, insn, &next)) return false;
    f->epc = next;
    return true;
}

inline bool trapped_instruction(const TrapFrame* f, uint32_t* insn) {
    return copy_from_user(insn, f->epc + (f->cause & kCauseBd ? 4u : 0u), sizeof(*insn));
}

inline void timer_tick() {
    if (g_state.callbacks && g_state.callbacks->on_timer_tick) g_state.callbacks->on_timer_tick();
}

inline void interrupts(const TrapFrame* f) {
    const uint32_t pending = f->cause & f->status & kIpMask;
    if (g_state.plat.cp0_timer && (pending & kCauseIp7)) {
        cp0_write_compare(g_state.compare_target); // drops the request
        timer_tick();
    }
    const uint32_t rest = g_state.plat.cp0_timer ? pending & ~kCauseIp7 : pending;
    if (rest && g_state.plat.irq) g_state.plat.irq(rest);
}

inline void user_fault(const TrapFrame* f, uint32_t exc) {
    if (!g_state.callbacks || !g_state.callbacks->on_user_fault) die("user fault without a kernel", f);
    g_state.callbacks->on_user_fault(exc, f->epc, f->badvaddr);
}

inline void user_trap(TrapFrame* f, uint32_t exc) {
    uint32_t insn = 0;
    switch (exc) {
    case kExcSys: {
        const uint32_t nr = f->gpr[2], a0 = f->gpr[4], a1 = f->gpr[5], a2 = f->gpr[6];
        if (!skip_instruction(f)) return user_fault(f, kExcRi);
        const intptr_t res = g_state.callbacks->on_syscall(nr, a0, a1, a2);
        if (g_state.current_task == f) f->gpr[2] = static_cast<uint32_t>(res);
        return;
    }
    case kExcBp:
        if (g_state.callbacks->on_debug_trap && g_state.callbacks->on_debug_trap(hal::DebugTrap::kBreakpoint)) return;
        break;
    case kExcRi:
        // rdhwr rt, $29 on CPUs without UserLocal
        if (trapped_instruction(f, &insn) && (insn & 0xFFE0FFFFu) == 0x7C00E83Bu && g_state.current_ctx) {
            const uint32_t rt = insn >> 16 & 31u, tls = g_state.current_ctx->tls;
            if (!skip_instruction(f)) break;
            if (rt) f->gpr[rt] = tls;
            return;
        }
        break;
    default:
        break;
    }
    user_fault(f, exc);
}

inline void init_common(const Platform& plat) {
    g_state.plat = plat;
    cache_probe();
    tlb_init();
    // lui $k0, hi; ori $k0, $k0, lo; jr $k0; nop
    auto vector = [](uint32_t at, void (*handler)()) {
        const uint32_t addr = reinterpret_cast<uintptr_t>(handler);
        auto* dst = reinterpret_cast<uint32_t*>(kKseg0Base + at);
        dst[0] = 0x3C1A0000u | addr >> 16;
        dst[1] = 0x375A0000u | (addr & 0xFFFFu);
        dst[2] = 0x03400008u;
        dst[3] = 0;
        icache_sync(at, 16);
    };
    vector(0x000, hal_tlb_refill);
    vector(0x180, hal_vec_general);
    vector(0x200, hal_vec_general); // interrupts, should Cause.IV be set
    if (g_state.user_local) MIPS_MTC0(7, 0, MIPS_MFC0(7, 0) | 1u << 29); // HWREna: rdhwr $29 in user mode
    if (plat.cp0_timer) MIPS_MTC0(11, 0, 0);
    // release 2 and later: a boot loader may have moved the vectors
    if (MIPS_MFC0(16, 0) >> 10 & 7u) MIPS_MTC0(15, 1, kKseg0Base);
    MIPS_MTC0(12, 0, (g_state.fpu ? kStatusCu1 : 0u) | plat.status_im);
}

} // namespace mips_hal

extern "C" TrapFrame* hal_trap_handler(TrapFrame* frame) {
    using namespace mips_hal;
    const uint32_t exc = frame->cause >> 2 & 31u;
    if (!(frame->status & kStatusUser)) {
        if (exc != kExcInt) die("kernel exception", frame);
        interrupts(frame);
        const uintptr_t pc = frame->epc;
        if (pc >= reinterpret_cast<uintptr_t>(hal_wait_begin) && pc < reinterpret_cast<uintptr_t>(hal_wait_end))
            frame->epc = reinterpret_cast<uintptr_t>(hal_wait_end);
        return frame;
    }
    TrapFrame* f = g_state.current_task;
    if (!f) die("trap from user mode without a task", frame);
    *f = *frame;
    if (exc == kExcInt) interrupts(f);
    else user_trap(f, exc);
    if (!g_state.current_task) die("no task to return to", frame);
    return g_state.current_task;
}
