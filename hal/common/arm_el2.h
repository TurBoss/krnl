// AArch64 guests of a kernel in EL1: the switch through a stub in EL2 and the second-stage tables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/arm_el2.h"

// Calls of the kernel to the stub, in x16
#define KRNL_EL2_RUN  0x4b520000 // x0 = physical address of a Hyp::Switch; returns with KRNL_EL2_EXIT_* at its next exception
#define KRNL_EL2_STAY 0x4b530000 // returns to the caller in EL2

#define KRNL_EL2_EXIT_SYNC   0
#define KRNL_EL2_EXIT_IRQ    1
#define KRNL_EL2_EXIT_FIQ    2
#define KRNL_EL2_EXIT_SERROR 3

// Offsets in Hyp::Switch
#define KRNL_EL2_PC   248
#define KRNL_EL2_SYS  264
#define KRNL_EL2_ESR  520
#define KRNL_EL2_HOST 544

// The EL1 registers of a guest and of the host, in the order of Hyp::Switch::sys
#define KRNL_EL2_SYS_REGS                                                                                              \
    sp_el0, sp_el1, elr_el1, spsr_el1, sctlr_el1, cpacr_el1, ttbr0_el1, ttbr1_el1, tcr_el1, esr_el1, far_el1,         \
    afsr0_el1, afsr1_el1, mair_el1, amair_el1, vbar_el1, contextidr_el1, tpidr_el0, tpidrro_el0, tpidr_el1, par_el1, \
    cntkctl_el1, csselr_el1, mdscr_el1, vmpidr_el2

#ifndef __ASSEMBLER__
#include "abi/vm.h"
#include "arm_guest_id.h"
#include "hal/hal.h"
#include "stage2.h"

extern "C" uint64_t hal_guest_enter(uint64_t switch_pa);

namespace hal::arm {

// A descriptor of the second stage (DDI 0487, "Translation table descriptor formats"). Pages are not executable until the guest executes them.
struct GuestDesc {
    static constexpr unsigned kLevels = 3;
    static bool valid(uint64_t e) { return e & hw::arm::kS2Valid; }
    static bool is_leaf(uint64_t e) { return (e & (hw::arm::kS2Valid | hw::arm::kS2Table)) == hw::arm::kS2Valid; }
    static PhysAddr phys(uint64_t e) { return e & hw::arm::kS2Address; }
    static uint64_t table(PhysAddr pa) { return pa | hw::arm::kS2Valid | hw::arm::kS2Table; }
    static uint64_t leaf(PhysAddr pa, bool writable, bool page) {
        using namespace hw::arm;
        return pa | kS2Valid | (page ? kS2Table : 0) | kS2MemNormal | kS2Read | (writable ? kS2Write : 0) | kS2Inner | kS2Af | kS2Xn;
    }
    static uint64_t part(uint64_t e, size_t n) { return (e | hw::arm::kS2Table) + n * 4096; }
};

struct Hyp : hal::Stage2<GuestDesc> {
    static constexpr size_t kSysRegs = 25;
    static constexpr unsigned kMaxIpaBits = 40; // two root tables
    static constexpr uint64_t kGuestVmid = 1;   // the host's translations are those of VMID 0

    // The stub knows this by KRNL_EL2_*. EL2 has no MMU: it reads and writes it past the data cache.
    struct Switch {
        uint64_t x[31], pc, pstate, sys[kSysRegs], cntv_ctl, cntv_cval, cntvoff; // as abi::VmRegs begins
        uint64_t hcr, vttbr, vtcr, flush;                                        // in
        uint64_t esr, far, hpfar;                                                // out
        uint64_t host[kSysRegs + 3]; // sys, the return of the call (ELR_EL2, SPSR_EL2), MDCR_EL2
    };
    static_assert(__builtin_offsetof(Switch, pc) == KRNL_EL2_PC && __builtin_offsetof(Switch, sys) == KRNL_EL2_SYS);
    static_assert(__builtin_offsetof(Switch, esr) == KRNL_EL2_ESR && __builtin_offsetof(Switch, host) == KRNL_EL2_HOST);
    static constexpr size_t kRegsBytes = __builtin_offsetof(Switch, hcr);
    static_assert(__builtin_offsetof(abi::VmRegs, irq) == kRegsBytes && __builtin_offsetof(abi::VmRegs, mpidr_el1) == kRegsBytes - 32);
    static constexpr size_t kSctlr = (__builtin_offsetof(abi::VmRegs, sctlr_el1) - __builtin_offsetof(abi::VmRegs, sp_el0)) / 8;

    struct Vcpu : hal::Vcpu {
        alignas(64) Switch sw{};
        alignas(16) uint8_t fpu[544]{}; // v0 .. v31, FPCR, FPSR
        Vm* vm = nullptr;
        Vcpu* next = nullptr;
        uint64_t irq = 0; // kVmIrq*
        uint32_t seen = 0, cpu = ~0u;
        struct Access { // the load, store or register access that exited last
            uint8_t size = 0, reg = 0, len = 0;
            bool write = false, sign = false, wide = false;
        } access;
    };
    static_assert(sizeof(abi::VmRegs) - __builtin_offsetof(abi::VmRegs, v) <= sizeof(Vcpu::fpu));

    bool available = false;
    unsigned ipa_bits = 0;
    uint64_t vtcr = 0, pa_range = 0; // pa_range: ipa_bits as ID_AA64MMFR0_EL1 tells them
    uint64_t (*now)() = nullptr;                    // the physical count
    void (*sync_code)(PhysAddr, size_t) = nullptr;  // the instruction cache gives up what it has of this memory
    void (*timer_irq)(bool enable) = nullptr;       // PPI 27 of the calling CPU

    // el2: this CPU was started in EL2 and left the stub there
    void init(bool el2) {
        using namespace hw::arm;
        uint64_t mmfr0;
        asm volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
        const unsigned gran = (mmfr0 >> kMmfr0TGran4Shift) & 15, gran2 = (mmfr0 >> kMmfr0TGran4_2Shift) & 15;
        const size_t last = sizeof(kPaRangeBits) / sizeof(kPaRangeBits[0]) - 1, range = mmfr0 & 15, ps = range < last ? range : last;
        ipa_bits = kPaRangeBits[ps] < kMaxIpaBits ? kPaRangeBits[ps] : kMaxIpaBits;
        for (pa_range = ps; kPaRangeBits[pa_range] > ipa_bits;) --pa_range;
        vtcr = kVtcrRes1 | (ps << kVtcrPsShift) | kVtcrWalkCached | kVtcrSl0Level1 | (64 - ipa_bits);
        available = el2 && (gran2 >= 2 || (gran2 == 0 && gran != 15)); // TGran4_2, or TGran4 for it
    }

    uint64_t max_gpa() const { return 1ull << ipa_bits; }
    size_t root_pages() const { return max_gpa() / (512 * kGiga) ? max_gpa() / (512 * kGiga) : 1; }

    Vm* create_vm() const { return available ? Stage2::create_vm(root_pages()) : nullptr; }
    void destroy_vm(Vm& vm) const { Stage2::destroy_vm<Vcpu>(vm, root_pages()); }

    Vcpu* create_vcpu(Vm& vm) const {
        Vcpu* v = Stage2::create_vcpu<Vcpu>(vm);
        if (v) v->sw.pstate = KRNL_SPSR_EL1H, v->sw.sys[kSctlr] = KRNL_SCTLR_EL1;
        return v;
    }

    bool map(Vm& vm, uint64_t gpa, PhysAddr hpa, size_t pages, bool writable, bool zap_on_oom) const {
        return Stage2::map(vm, max_gpa(), gpa, hpa, pages, writable, zap_on_oom);
    }

    void get_regs(const Vcpu& v, abi::VmRegs* out) const {
        __builtin_memcpy(out, &v.sw, kRegsBytes);
        out->irq = v.irq;
        __builtin_memcpy(out->v, v.fpu, sizeof(*out) - __builtin_offsetof(abi::VmRegs, v));
    }

    // Not a pstate of EL2 or EL3
    bool set_regs(Vcpu& v, const abi::VmRegs& in) const {
        using namespace hw::arm;
        const uint64_t mode = in.pstate & kSpsrMode;
        if (mode != kSpsrEl0t && mode != kSpsrEl1t && mode != kSpsrEl1h && mode != kSpsrUser32) return false;
        __builtin_memcpy(&v.sw, &in, kRegsBytes);
        v.irq = in.irq & (kHcrVi | kHcrVf);
        __builtin_memcpy(v.fpu, in.v, sizeof(in) - __builtin_offsetof(abi::VmRegs, v));
        v.access = Vcpu::Access{};
        v.cpu = ~0u; // the TLB may hold what the old registers said
        return true;
    }

    bool timer_high(const Switch& s) const {
        using namespace hw::arm;
        return (s.cntv_ctl & (kTimerEnable | kTimerMask)) == kTimerEnable && now() - s.cntvoff >= s.cntv_cval;
    }

    // The entry that maps gpa becomes executable, once the instruction cache has nothing old of its memory.
    // False where nothing is mapped.
    bool make_executable(Vm& vm, uint64_t gpa) const {
        if (gpa >= max_gpa()) return false;
        uint64_t* e = &table(vm.root)[gpa / kGiga];
        uint64_t d = __atomic_load_n(e, __ATOMIC_ACQUIRE), size = kMega;
        if (!GuestDesc::valid(d)) return false;
        e = &table(GuestDesc::phys(d))[(gpa / kMega) & 511];
        d = __atomic_load_n(e, __ATOMIC_ACQUIRE);
        if (GuestDesc::valid(d) && !GuestDesc::is_leaf(d)) {
            e = &table(GuestDesc::phys(d))[(gpa / kPage) & 511];
            d = __atomic_load_n(e, __ATOMIC_ACQUIRE), size = kPage;
        }
        if (!GuestDesc::valid(d)) return false;
        if (d & hw::arm::kS2Xn) {
            sync_code(GuestDesc::phys(d), size);
            // Lost against a change of the tables, the guest comes here again
            __atomic_compare_exchange_n(e, &d, d & ~hw::arm::kS2Xn, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        }
        return true;
    }

    // The stub's accesses do not pass the data cache (DDI 0487: with a stage 1 off, data accesses are of Device memory): it gets what the cache holds, and
    // the cache forgets what it has of the block afterwards.
    uint64_t enter(Switch& s) const {
        uint64_t ctr;
        asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
        const uintptr_t line = 4u << ((ctr >> 16) & 15u), begin = reinterpret_cast<uintptr_t>(&s) & ~(line - 1), end = reinterpret_cast<uintptr_t>(&s + 1);
        for (uintptr_t a = begin; a < end; a += line) asm volatile("dc cvac, %0" : : "r"(a) : "memory");
        asm volatile("dsb sy" ::: "memory");
        const uint64_t kind = hal_guest_enter(reinterpret_cast<uintptr_t>(&s) - phys_ptr(0));
        for (uintptr_t a = begin; a < end; a += line) asm volatile("dc ivac, %0" : : "r"(a) : "memory");
        asm volatile("dsb sy" ::: "memory");
        return kind;
    }

    // With interrupts off, and the guest's FP and SIMD registers in the CPU
    void run(Vcpu& v, uint32_t cpu, void*& last, abi::VmRun* run) const {
        using namespace hw::arm;
        Switch& s = v.sw;
        if (run->flags & abi::kVmRunGprs) {
            for (size_t i = 0; i < 8; ++i) s.x[i] = run->x[i];
            s.pc = run->pc;
        }
        if ((run->flags & abi::kVmRunMmio) && v.access.len) {
            const unsigned unused = 64 - v.access.size * 8u;
            uint64_t value = v.access.sign ? static_cast<uint64_t>(static_cast<int64_t>(run->load << unused) >> unused) : run->load << unused >> unused;
            if (!v.access.wide) value = static_cast<uint32_t>(value);
            if (!v.access.write && v.access.reg < 31) s.x[v.access.reg] = value;
            s.pc += v.access.len;
        }
        v.access = Vcpu::Access{};
        if (run->flags & abi::kVmRunIrqs) v.irq = ((v.irq & ~run->irq_clear) | run->irq_set) & (kHcrVi | kHcrVf);

        abi::VmExit& e = run->exit;
        for (;;) {
            s.hcr = kHcrGuest | v.irq;
            s.vttbr = v.vm->root | (kGuestVmid << kVttbrVmidShift);
            s.vtcr = vtcr;
            s.flush = stale(v, cpu, last);
            // A timer that is high would end every run: its interrupt comes again once the guest has lowered it.
            timer_irq(!timer_high(s));
            const uint64_t kind = enter(s);

            e = abi::VmExit{};
            e.reason = abi::kVmExitVendor;
            if (kind == KRNL_EL2_EXIT_IRQ || kind == KRNL_EL2_EXIT_FIQ) e.reason = abi::kVmExitIntr;
            if (kind != KRNL_EL2_EXIT_SYNC) break;
            e.esr = s.esr, e.far = s.far, e.hpfar = s.hpfar;
            const uint32_t ec = (s.esr >> kEsrEcShift) & 63, fsc = s.esr & kFscMask;
            const uint8_t len = s.esr & kEsrIl ? 4 : 2;
            const auto reg = [&s](uint64_t n) { return n < 31 ? s.x[n] : 0; };
            if (ec == kEcHvc) {
                e.reason = abi::kVmExitVmmcall, e.insn_len = len;
            } else if (ec == kEcSmc) {
                e.reason = abi::kVmExitVmmcall;
                s.pc += e.insn_len = len;
            } else if (ec == kEcWfx && !(s.esr & kIssWfe)) {
                e.reason = abi::kVmExitHlt;
                s.pc += e.insn_len = len;
            } else if (ec == kEcSys && (s.esr & kSysIdSpaceMask) == kSysIdSpace && (s.esr & kIssSysRead) && ((s.esr >> kIssSysCrmShift) & 15)) {
                // An ID register: the guest reads what it may use, and goes on
                const uint64_t rt = (s.esr >> kIssSysRtShift) & 31;
                if (rt < 31) s.x[rt] = guest_id(hw::arm::id::reg((s.esr >> kIssSysCrmShift) & 15, (s.esr >> kIssSysOp2Shift) & 7), pa_range);
                s.pc += len;
                continue;
            } else if (ec == kEcSys) {
                e.reason = abi::kVmExitMsr;
                v.access.size = e.mmio_size = 8, v.access.len = e.insn_len = len, v.access.wide = true;
                v.access.reg = (s.esr >> kIssSysRtShift) & 31;
                v.access.write = e.mmio_write = !(s.esr & kIssSysRead);
                if (v.access.write) e.mmio_data = reg(v.access.reg);
            } else if (ec == kEcInsnAbort || ec == kEcDataAbort) {
                const bool permission = (fsc & ~kFscLevels) == kFscPermission, walk = s.esr & kIssS1Ptw;
                const uint64_t gpa = ((s.hpfar & kHpfarFipa) << 8) | (walk ? 0 : s.far & (kPage - 1));
                // Two sizes of an entry met in the TLB, the stub found no address (the guest's tables changed),
                // or the guest executes a page for the first time: once more
                if (fsc == kFscTlbConflict || s.hpfar == kHpfarNone || (ec == kEcInsnAbort && permission && !walk && make_executable(*v.vm, gpa))) {
                    v.cpu = ~0u;
                    continue;
                }
                if (!permission && (fsc & ~kFscLevels) != kFscTranslation) break;
                e.reason = abi::kVmExitMmio;
                e.mmio_gpa = gpa;
                if (ec == kEcInsnAbort || walk) {
                    e.mmio_write = walk && permission;
                } else {
                    e.mmio_write = (s.esr & (kIssWnr | kIssCm)) == kIssWnr;
                    if (!(s.esr & kIssIsv)) break;
                    v.access.size = e.mmio_size = static_cast<uint8_t>(1u << ((s.esr >> kIssSasShift) & 3));
                    v.access.len = e.insn_len = len;
                    v.access.reg = (s.esr >> kIssSrtShift) & 31;
                    v.access.write = e.mmio_write, v.access.sign = s.esr & kIssSse, v.access.wide = s.esr & kIssSf;
                    if (v.access.write) e.mmio_data = reg(v.access.reg) << (64 - v.access.size * 8u) >> (64 - v.access.size * 8u);
                }
            }
            break;
        }
        for (size_t i = 0; i < 8; ++i) run->x[i] = s.x[i];
        run->pc = s.pc, run->timer_fired = timer_high(s);
    }
};

} // namespace hal::arm
#endif
