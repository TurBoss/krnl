// Shared ARMv6/v7 (32-bit ARM) HAL core: MMU (TTBCR.N=2), VFP, TLS, TrapFrame32
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"
#include "../../common/aspace_registry.h"

extern "C" {
extern char hal_vectors[];
extern char hal_mode_scratch[];
[[noreturn]] void hal_enter_user_mode_asm(uint32_t entry, uint32_t user_sp, uint32_t arg0, uint32_t cpsr);
}

namespace hal::arm {

constexpr uint32_t kKernVirtBase = 0xC0000000u;
constexpr uint32_t kMmioVirtBase = 0xF0000000u;
constexpr uint32_t kUserVirtBase = 0x10000000u;
constexpr size_t   kUserVirtSize = 0x30000000u; // 768 MiB ([0x10000000, 0x40000000) in TTBR0)

constexpr uint32_t kCpsrUser     = 0x00000010u; // USR mode, IRQ/FIQ enabled
constexpr uint32_t kCpsrIrqMask  = 0x00000080u;

struct TrapFrame32 {
    uint32_t r[13];
    uint32_t sp;
    uint32_t lr;
    uint32_t pc;
    uint32_t cpsr;
    uint32_t vector; // 0=und, 1=svc, 2=pabt, 3=dabt, 4=irq
    uint32_t fsr;
    uint32_t far;
};
static_assert(sizeof(TrapFrame32) == 80, "TrapFrame32 must be 80 bytes");
static_assert(sizeof(TrapFrame32) <= sizeof(hal::TaskContext::storage), "TaskContext too small for ARM32");

// Portable ARMv6 + ARMv7 CP15 barriers & cache/TLB maintenance.
inline void dsb() {
    uint32_t zero = 0;
    asm volatile("mcr p15, 0, %0, c7, c10, 4" : : "r"(zero) : "memory");
}

inline void dmb() {
    uint32_t zero = 0;
    asm volatile("mcr p15, 0, %0, c7, c10, 5" : : "r"(zero) : "memory");
}

inline void isb() {
    uint32_t zero = 0;
    asm volatile("mcr p15, 0, %0, c7, c5, 4" : : "r"(zero) : "memory");
}

inline void dccmvac(uintptr_t va) {
    asm volatile("mcr p15, 0, %0, c7, c10, 1" : : "r"(va) : "memory");
}

inline void iciallu() {
    uint32_t zero = 0;
    asm volatile("mcr p15, 0, %0, c7, c5, 0" : : "r"(zero) : "memory");
}

inline void tlbiall() {
    uint32_t zero = 0;
    asm volatile("mcr p15, 0, %0, c8, c7, 0" : : "r"(zero) : "memory");
    dsb();
    isb();
}

inline void tlbiasid(uint32_t asid) {
    asm volatile("mcr p15, 0, %0, c8, c7, 2" : : "r"(asid & 0xFFu) : "memory");
    dsb();
    isb();
}

inline void tlbimva(uint32_t va, uint32_t asid) {
    const uint32_t val = (va & ~0xFFFu) | (asid & 0xFFu);
    asm volatile("mcr p15, 0, %0, c8, c7, 1" : : "r"(val) : "memory");
    dsb();
    isb();
}

inline void set_tpidruro(uint32_t tp) {
    asm volatile("mcr p15, 0, %0, c13, c0, 3" : : "r"(tp) : "memory");
}

// Board-provided physical RAM base and IRQ handler hook.
struct PlatformHooks {
    uint32_t ram_phys_base;
    void (*on_irq)();
};

struct State {
    PlatformHooks hooks{};
    const hal::KernelCallbacks* callbacks = nullptr;

    struct AspaceRec {
        hal::PhysAddr l1_pa = 0; // 4 KiB (1024 entries covering [0, 1 GiB))
        uint8_t asid = 0;
    };
    hal::AspaceRegistry<AspaceRec> aspaces;
    uint8_t next_asid = 1;

    TrapFrame32*      current_task   = nullptr;
    hal::TaskContext* current_ctx    = nullptr;
    hal::AspaceId     current_aspace = 0;

    bool has_vfp = false;
    alignas(16) uint8_t zero_fpu[544]{};
};

inline State g_state{};

inline uintptr_t phys_to_virt(hal::PhysAddr pa) {
    return static_cast<uintptr_t>(kKernVirtBase + (static_cast<uint32_t>(pa) - g_state.hooks.ram_phys_base));
}

inline uint32_t virt_to_phys(uintptr_t va) {
    return g_state.hooks.ram_phys_base + (static_cast<uint32_t>(va) - kKernVirtBase);
}

inline void enable_vfp() {
    uint32_t cpacr = 0;
    asm volatile("mrc p15, 0, %0, c1, c0, 2" : "=r"(cpacr));
    cpacr |= (0xFu << 20); // CP10 & CP11 full access (EL0 + EL1)
    asm volatile("mcr p15, 0, %0, c1, c0, 2" : : "r"(cpacr));
    isb();
    asm volatile("mrc p15, 0, %0, c1, c0, 2" : "=r"(cpacr));
    if ((cpacr & (0xFu << 20)) == (0xFu << 20)) {
        const uint32_t fpexc = 0x40000000u; // EN=1
        asm volatile(".fpu vfpv2\n vmsr fpexc, %0" : : "r"(fpexc));
        isb();
        g_state.has_vfp = true;
    }
}

inline void fpu_save(uint8_t* buf) {
    if (!g_state.has_vfp) return;
    uint32_t fpscr = 0;
    asm volatile(
        ".fpu vfpv2\n"
        "vstmia %[p], {d0-d15}\n"
        "vmrs %[fpscr], fpscr\n"
        : [fpscr] "=r"(fpscr)
        : [p] "r"(buf)
        : "memory");
    *reinterpret_cast<uint32_t*>(buf + 128) = fpscr;
}

inline void fpu_restore(const uint8_t* buf) {
    if (!g_state.has_vfp) return;
    const uint32_t fpscr = *reinterpret_cast<const uint32_t*>(buf + 128);
    asm volatile(
        ".fpu vfpv2\n"
        "vldmia %[p], {d0-d15}\n"
        "vmsr fpscr, %[fpscr]\n"
        :
        : [p] "r"(buf), [fpscr] "r"(fpscr)
        : "memory");
}

inline void register_callbacks(const hal::KernelCallbacks* cb) {
    g_state.callbacks = cb;
    g_state.aspaces.init(cb, phys_to_virt, 256u);
}

inline hal::AspaceId aspace_create() {
    if (!g_state.callbacks || !g_state.callbacks->alloc_pt_page) return hal::kInvalidAspace;
    const hal::AspaceId id = g_state.aspaces.alloc();
    if (id == hal::kInvalidAspace) return hal::kInvalidAspace;
    const hal::PhysAddr l1_pa = g_state.callbacks->alloc_pt_page();
    if (!l1_pa) {
        g_state.aspaces.release(id);
        return hal::kInvalidAspace;
    }
    auto* l1 = reinterpret_cast<uint32_t*>(phys_to_virt(l1_pa));
    for (size_t i = 0; i < 1024; ++i) l1[i] = 0;
    for (size_t off = 0; off < 4096; off += 32) dccmvac(reinterpret_cast<uintptr_t>(l1) + off);
    dsb();

    if (g_state.next_asid == 0) {
        tlbiall();
        g_state.next_asid = 1;
    }
    State::AspaceRec* r = g_state.aspaces.get(id);
    r->l1_pa = l1_pa;
    r->asid = g_state.next_asid++;
    return id;
}

inline void aspace_destroy(hal::AspaceId id) {
    State::AspaceRec* r = g_state.aspaces.get(id);
    if (!r || !r->l1_pa) return;
    auto* l1 = reinterpret_cast<uint32_t*>(phys_to_virt(r->l1_pa));
    for (size_t i = 0; i < 1024; ++i) {
        if ((l1[i] & 0x3u) == 0x1u) {
            const hal::PhysAddr l2_pa = l1[i] & ~0xFFFu;
            if (g_state.callbacks && g_state.callbacks->free_pt_page) g_state.callbacks->free_pt_page(l2_pa);
        }
    }
    tlbiasid(r->asid);
    if (g_state.callbacks && g_state.callbacks->free_pt_page) g_state.callbacks->free_pt_page(r->l1_pa);
    r->l1_pa = 0;
    g_state.aspaces.release(id);
}

inline bool aspace_map_page(hal::AspaceId id, hal::VirtAddr va, hal::PhysAddr pa, uint32_t flags) {
    State::AspaceRec* r = g_state.aspaces.get(id);
    if (!r || !r->l1_pa) return false;
    const uint32_t v = static_cast<uint32_t>(va);
    if (v >= 0x40000000u) return false; // Must live in TTBR0 [0, 1 GiB)

    auto* l1 = reinterpret_cast<uint32_t*>(phys_to_virt(r->l1_pa));
    const uint32_t l1_idx = v >> 20;
    const uint32_t l2_idx = (v >> 12) & 0xFFu;

    uint32_t* l2 = nullptr;
    if ((l1[l1_idx] & 0x3u) != 0x1u) {
        if (flags == 0) return true;
        if (!g_state.callbacks || !g_state.callbacks->alloc_pt_page) return false;
        const hal::PhysAddr l2_pa = g_state.callbacks->alloc_pt_page();
        if (!l2_pa) return false;
        l2 = reinterpret_cast<uint32_t*>(phys_to_virt(l2_pa));
        for (size_t i = 0; i < 256; ++i) l2[i] = 0;
        for (size_t off = 0; off < 1024; off += 32) dccmvac(reinterpret_cast<uintptr_t>(l2) + off);
        dsb();
        l1[l1_idx] = (static_cast<uint32_t>(l2_pa) & ~0x3FFu) | 0x1u;
        dccmvac(reinterpret_cast<uintptr_t>(&l1[l1_idx]));
        dsb();
    } else {
        l2 = reinterpret_cast<uint32_t*>(phys_to_virt(l1[l1_idx] & ~0xFFFu));
    }

    if (flags == 0) {
        l2[l2_idx] = 0;
    } else {
        // ARMv6/v7 small page with SCTLR.XP=1:
        // bit 0: XN, bit 1: 1, bits 3:2: C,B, bits 5:4: AP[1:0], bit 11: nG
        uint32_t desc = (static_cast<uint32_t>(pa) & ~0xFFFu) | 0x2u | (1u << 11);
        desc |= (flags & hal::kMapDevice) ? 0x4u : 0xCu; // Device (B=1) vs WB (C=1,B=1)
        desc |= (flags & hal::kMapWrite) ? (3u << 4) : (2u << 4); // AP=011 (URW) vs AP=010 (URO)
        if (!(flags & hal::kMapExec)) desc |= 1u; // XN=1
        l2[l2_idx] = desc;
    }
    dccmvac(reinterpret_cast<uintptr_t>(&l2[l2_idx]));
    dsb();
    tlbimva(v, r->asid);
    return true;
}

inline bool aspace_query_page(hal::AspaceId id, hal::VirtAddr va, hal::PhysAddr* out_pa, uint32_t* out_flags) {
    const State::AspaceRec* r = g_state.aspaces.get(id);
    if (!r || !r->l1_pa || va >= 0x40000000u) return false;
    const auto* l1 = reinterpret_cast<const uint32_t*>(phys_to_virt(r->l1_pa));
    const uint32_t l1e = l1[va >> 20];
    if ((l1e & 0x3u) != 0x1u) return false;
    const auto* l2 = reinterpret_cast<const uint32_t*>(phys_to_virt(l1e & ~0xFFFu));
    const uint32_t l2e = l2[(va >> 12) & 0xFFu];
    if ((l2e & 0x2u) == 0) return false;
    if (out_pa) *out_pa = l2e & ~0xFFFu;
    if (out_flags) {
        uint32_t f = hal::kMapRead;
        if (((l2e >> 4) & 3u) == 3u) f |= hal::kMapWrite;
        if ((l2e & 1u) == 0) f |= hal::kMapExec;
        if ((l2e & 0xCu) == 0x4u) f |= hal::kMapDevice;
        *out_flags = f;
    }
    return true;
}

inline void aspace_switch(hal::AspaceId id) {
    const State::AspaceRec* r = g_state.aspaces.get(id);
    if (!r || !r->l1_pa) return;
    g_state.current_aspace = id;
    const uint32_t zero = 0;
    const uint32_t ttbr0 = static_cast<uint32_t>(r->l1_pa);
    const uint32_t asid = r->asid;
    // ARMv6/v7 safe ASID + TTBR0 switch: set ASID=0, switch TTBR0, set new ASID.
    dsb();
    asm volatile("mcr p15, 0, %0, c13, c0, 1" : : "r"(zero) : "memory");
    isb();
    asm volatile("mcr p15, 0, %0, c2, c0, 0" : : "r"(ttbr0) : "memory");
    isb();
    asm volatile("mcr p15, 0, %0, c13, c0, 1" : : "r"(asid) : "memory");
    isb();
}

inline void phys_write(hal::PhysAddr pa, const void* src, size_t len) {
    auto* d = reinterpret_cast<uint8_t*>(phys_to_virt(pa));
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) d[i] = s[i];
}

inline void phys_zero(hal::PhysAddr pa, size_t len) {
    auto* d = reinterpret_cast<uint8_t*>(phys_to_virt(pa));
    for (size_t i = 0; i < len; ++i) d[i] = 0;
}

inline void icache_sync(hal::PhysAddr pa, size_t len) {
    const uintptr_t start = phys_to_virt(pa) & ~uintptr_t{31};
    const uintptr_t end = phys_to_virt(pa) + len;
    for (uintptr_t p = start; p < end; p += 32) dccmvac(p);
    dsb();
    iciallu();
    dsb();
    isb();
}

inline bool copy_from_user(void* dst, hal::VirtAddr src_va, size_t len) {
    const hal::AspaceId id = g_state.current_aspace;
    auto* out = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < len) {
        const hal::VirtAddr va = src_va + done;
        hal::PhysAddr pa = 0;
        if (!aspace_query_page(id, va, &pa, nullptr)) return false;
        const size_t page_off = va & 0xFFFu;
        size_t chunk = 4096u - page_off;
        if (chunk > len - done) chunk = len - done;
        const auto* src = reinterpret_cast<const uint8_t*>(phys_to_virt(pa + page_off));
        for (size_t i = 0; i < chunk; ++i) out[done + i] = src[i];
        done += chunk;
    }
    return true;
}

inline bool copy_to_user(hal::VirtAddr dst_va, const void* src, size_t len) {
    const hal::AspaceId id = g_state.current_aspace;
    const auto* in = static_cast<const uint8_t*>(src);
    size_t done = 0;
    while (done < len) {
        const hal::VirtAddr va = dst_va + done;
        hal::PhysAddr pa = 0;
        uint32_t flags = 0;
        if (!aspace_query_page(id, va, &pa, &flags) || !(flags & hal::kMapWrite)) return false;
        const size_t page_off = va & 0xFFFu;
        size_t chunk = 4096u - page_off;
        if (chunk > len - done) chunk = len - done;
        auto* dst = reinterpret_cast<uint8_t*>(phys_to_virt(pa + page_off));
        for (size_t i = 0; i < chunk; ++i) dst[i] = in[done + i];
        done += chunk;
    }
    return true;
}

inline void task_init_context(hal::TaskContext* ctx, hal::VirtAddr entry, hal::VirtAddr user_sp, hal::Word arg0) {
    auto* tf = reinterpret_cast<TrapFrame32*>(ctx);
    *tf = TrapFrame32{};
    tf->r[0] = static_cast<uint32_t>(arg0);
    tf->sp = static_cast<uint32_t>(user_sp);
    tf->pc = static_cast<uint32_t>(entry);
    tf->cpsr = kCpsrUser;
    ctx->fpu_valid = 0;
    ctx->step = false;
    ctx->tls = 0;
}

inline hal::Word ctx_get_retval(const hal::TaskContext* ctx) {
    return reinterpret_cast<const TrapFrame32*>(ctx)->r[0];
}
inline void ctx_set_retval(hal::TaskContext* ctx, hal::Word val) {
    reinterpret_cast<TrapFrame32*>(ctx)->r[0] = static_cast<uint32_t>(val);
}
inline void ctx_set_tls(hal::TaskContext* ctx, hal::Word tp) {
    ctx->tls = tp;
    if (ctx == g_state.current_ctx) set_tpidruro(static_cast<uint32_t>(tp));
}
inline hal::Word ctx_get_tls(const hal::TaskContext* ctx) { return ctx->tls; }

constexpr hal::RegDesc kRegs[] = {
    {"pc",   offsetof(TrapFrame32, pc),    4, hal::RegRole::kPc},
    {"sp",   offsetof(TrapFrame32, sp),    4, hal::RegRole::kSp},
    {"lr",   offsetof(TrapFrame32, lr),    4, hal::RegRole::kRa},
    {"fp",   offsetof(TrapFrame32, r[11]), 4, hal::RegRole::kFp},
    {"r0",   offsetof(TrapFrame32, r[0]),  4, hal::RegRole::kGp},
    {"r1",   offsetof(TrapFrame32, r[1]),  4, hal::RegRole::kGp},
    {"r2",   offsetof(TrapFrame32, r[2]),  4, hal::RegRole::kGp},
    {"r3",   offsetof(TrapFrame32, r[3]),  4, hal::RegRole::kGp},
    {"r4",   offsetof(TrapFrame32, r[4]),  4, hal::RegRole::kGp},
    {"r5",   offsetof(TrapFrame32, r[5]),  4, hal::RegRole::kGp},
    {"r6",   offsetof(TrapFrame32, r[6]),  4, hal::RegRole::kGp},
    {"r7",   offsetof(TrapFrame32, r[7]),  4, hal::RegRole::kGp},
    {"r8",   offsetof(TrapFrame32, r[8]),  4, hal::RegRole::kGp},
    {"r9",   offsetof(TrapFrame32, r[9]),  4, hal::RegRole::kGp},
    {"r10",  offsetof(TrapFrame32, r[10]), 4, hal::RegRole::kGp},
    {"r12",  offsetof(TrapFrame32, r[12]), 4, hal::RegRole::kGp},
    {"cpsr", offsetof(TrapFrame32, cpsr),  4, hal::RegRole::kStatus, 0xF0000000ULL},
};

inline bool ctx_reg(const hal::TaskContext* ctx, uint32_t idx, hal::CtxReg& out) {
    return hal::ctx_reg_from_table(kRegs, sizeof(kRegs) / sizeof(kRegs[0]), ctx, idx, out);
}
inline bool ctx_set_reg(hal::TaskContext* ctx, uint32_t idx, hal::Word val) {
    return hal::ctx_set_reg_from_table(kRegs, sizeof(kRegs) / sizeof(kRegs[0]), ctx, idx, val);
}
inline void ctx_set_step(hal::TaskContext* ctx, bool on) { ctx->step = on; }
inline void task_grant_io(hal::TaskContext*) {}

inline void ctx_store(hal::TaskContext* ctx) {
    if (!ctx || g_state.current_ctx != ctx) return;
    fpu_save(ctx->fpu);
    ctx->fpu_valid = 1;
}

inline void ctx_load(const hal::TaskContext* ctx) {
    if (!ctx || g_state.current_ctx != ctx) return;
    fpu_restore(ctx->fpu_valid ? ctx->fpu : g_state.zero_fpu);
    set_tpidruro(static_cast<uint32_t>(ctx->tls));
}

inline void task_set_current(hal::TaskContext* ctx, hal::AspaceId aspace) {
    const bool changed = g_state.current_ctx != ctx;
    if (changed) ctx_store(g_state.current_ctx);
    g_state.current_ctx = ctx;
    if (changed) ctx_load(ctx);
    g_state.current_task = ctx ? reinterpret_cast<TrapFrame32*>(ctx) : nullptr;
    g_state.current_aspace = aspace;
    aspace_switch(aspace);
}

[[noreturn]] inline void task_run_current() {
    aspace_switch(g_state.current_aspace);
    hal_enter_user_mode_asm(g_state.current_task->pc, g_state.current_task->sp,
                            g_state.current_task->r[0], g_state.current_task->cpsr);
}

inline void wait_for_interrupt() {
    uint32_t zero = 0;
    asm volatile(
        "cpsie i\n"
        "mcr p15, 0, %0, c7, c0, 4\n" // ARMv6/v7 WFI
        "cpsid i\n"
        : : "r"(zero) : "memory");
}

[[noreturn]] inline void halt() {
    uint32_t zero = 0;
    asm volatile("cpsid if" ::: "memory");
    for (;;) asm volatile("mcr p15, 0, %0, c7, c0, 4" : : "r"(zero) : "memory");
}

inline void trap_dispatch(TrapFrame32* frame) {
    const bool from_user = (frame->cpsr & 0x1Fu) == 0x10u;
    if (from_user && g_state.current_task) *g_state.current_task = *frame;
    TrapFrame32* caller = from_user ? g_state.current_task : nullptr;

    if (frame->vector == 4u) { // IRQ
        if (g_state.hooks.on_irq) g_state.hooks.on_irq();
        if (from_user && g_state.current_task) *frame = *g_state.current_task;
        return;
    }

    if (frame->vector == 1u) { // SVC (syscall)
        if (g_state.callbacks && g_state.callbacks->on_syscall) {
            const intptr_t res = g_state.callbacks->on_syscall(frame->r[7], frame->r[0], frame->r[1], frame->r[2]);
            if (caller && g_state.current_task == caller) caller->r[0] = static_cast<uint32_t>(res);
            else if (!caller) frame->r[0] = static_cast<uint32_t>(res);
        } else if (caller && g_state.current_task == caller) {
            caller->r[0] = static_cast<uint32_t>(-1);
        }
        if (from_user && g_state.current_task) *frame = *g_state.current_task;
        return;
    }

    if (!from_user) halt();

    // Prefetch abort with IFSR status == 0x2 (debug event / bkpt #0)
    if (frame->vector == 2u && (frame->fsr & 0x40Fu) == 2u && caller && g_state.callbacks &&
        g_state.callbacks->on_debug_trap(hal::DebugTrap::kBreakpoint)) {
        *frame = *g_state.current_task;
        return;
    }

    if (g_state.callbacks && g_state.callbacks->on_user_fault) {
        const hal::VirtAddr fault_addr = (frame->vector == 2u) ? frame->pc : frame->far;
        g_state.callbacks->on_user_fault(frame->vector, frame->pc, fault_addr);
        if (g_state.current_task) {
            *frame = *g_state.current_task;
            return;
        }
    }
    halt();
}

} // namespace hal::arm
