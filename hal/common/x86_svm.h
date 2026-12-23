// AMD SVM (AMD-V) VMCB, Nested Page Tables (NPT), and vCPU execution helper
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/vm.h"
#include "hal/hal.h"
#include "hw/x86_regs.h"

namespace hal::x86 {

struct SvmGuestRegs {
    uint64_t rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
};

extern "C" void hal_svm_vmenter(uint64_t vmcb_pa, SvmGuestRegs* regs, uint64_t host_vmcb_pa);

struct __attribute__((packed)) SvmSegReg {
    uint16_t selector;
    uint16_t attrib;
    uint32_t limit;
    uint64_t base;
};

struct __attribute__((packed, aligned(4096))) SvmVmcb {
    // Control Area (0x000..0x3FF)
    uint32_t intercept_cr;       // 0x000
    uint32_t intercept_dr;       // 0x004
    uint32_t intercept_exc;      // 0x008
    uint32_t intercept_misc1;    // 0x00C
    uint32_t intercept_misc2;    // 0x010
    uint8_t  pad0[0x040 - 0x014];
    uint64_t iopm_base_pa;       // 0x040
    uint64_t msrpm_base_pa;      // 0x048
    uint64_t tsc_offset;         // 0x050
    uint32_t guest_asid;         // 0x058
    uint8_t  tlb_control;        // 0x05C
    uint8_t  pad1[3];
    uint64_t v_tpr_irq;          // 0x060
    uint64_t interrupt_shadow;   // 0x068
    uint64_t exitcode;           // 0x070
    uint64_t exitinfo1;          // 0x078
    uint64_t exitinfo2;          // 0x080
    uint64_t exitintinfo;        // 0x088
    uint64_t np_enable;          // 0x090
    uint8_t  pad2[0x0A8 - 0x098];
    uint64_t eventinj;           // 0x0A8
    uint64_t n_cr3;              // 0x0B0
    uint64_t lbr_virt_enable;    // 0x0B8
    uint32_t clean_bits;         // 0x0C0
    uint32_t pad3;
    uint64_t next_rip;           // 0x0C8
    uint8_t  pad4[0x400 - 0x0D0];

    // State Save Area (0x400..0xFFF)
    SvmSegReg es;                // 0x400
    SvmSegReg cs;                // 0x410
    SvmSegReg ss;                // 0x420
    SvmSegReg ds;                // 0x430
    SvmSegReg fs;                // 0x440
    SvmSegReg gs;                // 0x450
    SvmSegReg gdtr;              // 0x460
    SvmSegReg ldtr;              // 0x470
    SvmSegReg idtr;              // 0x480
    SvmSegReg tr;                // 0x490
    uint8_t   pad5[0x4CB - 0x4A0];
    uint8_t   cpl;               // 0x4CB
    uint32_t  pad6;
    uint64_t  efer;              // 0x4D0
    uint8_t   pad7[0x548 - 0x4D8];
    uint64_t  cr4;               // 0x548
    uint64_t  cr3;               // 0x550
    uint64_t  cr0;               // 0x558
    uint64_t  dr7;               // 0x560
    uint64_t  dr6;               // 0x568
    uint64_t  rflags;            // 0x570
    uint64_t  rip;               // 0x578
    uint8_t   pad8[0x5D8 - 0x580];
    uint64_t  rsp;               // 0x5D8
    uint8_t   pad9[0x5F8 - 0x5E0];
    uint64_t  rax;               // 0x5F8
    uint64_t  star;              // 0x600
    uint64_t  lstar;             // 0x608
    uint64_t  cstar;             // 0x610
    uint64_t  sfmask;            // 0x618
    uint64_t  kernel_gs_base;    // 0x620
    uint64_t  sysenter_cs;       // 0x628
    uint64_t  sysenter_esp;      // 0x630
    uint64_t  sysenter_eip;      // 0x638
    uint64_t  cr2;               // 0x640
    uint8_t   pad10[0x668 - 0x648];
    uint64_t  g_pat;             // 0x668
    uint8_t   pad11[0x1000 - 0x670];
};

static_assert(sizeof(SvmVmcb) == 4096, "VMCB must be 4 KiB");
static_assert(__builtin_offsetof(SvmVmcb, intercept_misc1) == 0x00C, "VMCB intercept_misc1 offset");
static_assert(__builtin_offsetof(SvmVmcb, guest_asid) == 0x058, "VMCB guest_asid offset");
static_assert(__builtin_offsetof(SvmVmcb, exitcode) == 0x070, "VMCB exitcode offset");
static_assert(__builtin_offsetof(SvmVmcb, np_enable) == 0x090, "VMCB np_enable offset");
static_assert(__builtin_offsetof(SvmVmcb, n_cr3) == 0x0B0, "VMCB n_cr3 offset");
static_assert(__builtin_offsetof(SvmVmcb, next_rip) == 0x0C8, "VMCB next_rip offset");
static_assert(__builtin_offsetof(SvmVmcb, cs) == 0x410, "VMCB cs offset");
static_assert(__builtin_offsetof(SvmVmcb, efer) == 0x4D0, "VMCB efer offset");
static_assert(__builtin_offsetof(SvmVmcb, cr0) == 0x558, "VMCB cr0 offset");
static_assert(__builtin_offsetof(SvmVmcb, rip) == 0x578, "VMCB rip offset");
static_assert(__builtin_offsetof(SvmVmcb, rsp) == 0x5D8, "VMCB rsp offset");
static_assert(__builtin_offsetof(SvmVmcb, rax) == 0x5F8, "VMCB rax offset");
static_assert(__builtin_offsetof(SvmVmcb, g_pat) == 0x668, "VMCB g_pat offset");

struct AmdSvm {
    static constexpr size_t   kMaxVms        = 8u;
    static constexpr uint32_t kMsrVmCr       = 0xC0010114u;
    static constexpr uint32_t kMsrVmHsavePa  = 0xC0010117u;
    static constexpr size_t   kIopmBytes     = 12288u;
    static constexpr size_t   kMsrpmBytes    = 8192u;

    // Intercept misc1 bits (0x00C)
    static constexpr uint32_t kIntIntr       = 1u << 0;
    static constexpr uint32_t kIntNmi        = 1u << 1;
    static constexpr uint32_t kIntVintr      = 1u << 4;
    static constexpr uint32_t kIntRdpmc      = 1u << 15;
    static constexpr uint32_t kIntCpuid      = 1u << 18;
    static constexpr uint32_t kIntInvd       = 1u << 22;
    static constexpr uint32_t kIntHlt        = 1u << 24;
    static constexpr uint32_t kIntInvlpga    = 1u << 26;
    static constexpr uint32_t kIntIoio       = 1u << 27;
    static constexpr uint32_t kIntMsr        = 1u << 28;
    static constexpr uint32_t kIntFerrFreeze = 1u << 30;
    static constexpr uint32_t kIntShutdown   = 1u << 31;

    // Intercept misc2 bits (0x010): VMRUN, VMMCALL, VMLOAD, VMSAVE, STGI, CLGI, SKINIT; MONITOR, both MWAITs, XSETBV
    static constexpr uint32_t kIntSvmInsns   = 0x7Fu;
    static constexpr uint32_t kIntMonitor    = 0xFu << 10;

    static constexpr uint32_t kIntDr0to3     = 0x000F000Fu; // reads and writes

    // v_tpr_irq (0x060)
    static constexpr uint64_t kVirq          = 1ULL << 8;
    static constexpr uint64_t kVirqIgnoreTpr = 1ULL << 20;
    static constexpr uint64_t kVintrMasking  = 1ULL << 24; // the host's IF masks host interrupts, not the guest's

    static constexpr uint64_t kShadow        = 1u; // interrupt_shadow: after STI and MOV SS
    static constexpr uint64_t kIoString      = 1u << 2;

    enum ExitCode : uint64_t {
        kExitReadDr0 = 0x20, kExitWriteDr0 = 0x30, kExitDr3 = 0x33, kExitExc0 = 0x40, kExitExcEnd = 0x60,
        kExitIntr = 0x60, kExitNmi = 0x61, kExitVintr = 0x64, kExitRdpmc = 0x6F, kExitCpuid = 0x72, kExitInvd = 0x76,
        kExitHlt = 0x78, kExitInvlpga = 0x7A, kExitIoio = 0x7B, kExitMsr = 0x7C, kExitFerrFreeze = 0x7E, kExitShutdown = 0x7F, kExitVmrun = 0x80,
        kExitVmmcall = 0x81, kExitSkinit = 0x86, kExitMonitor = 0x8A, kExitXsetbv = 0x8D, kExitNpf = 0x400,
    };

    // NPT page table bits (standard x86_64 4-level paging; NPT requires US=1)
    static constexpr uint64_t kNptP          = 1ULL << 0;
    static constexpr uint64_t kNptRw         = 1ULL << 1;
    static constexpr uint64_t kNptUs         = 1ULL << 2;
    static constexpr uint64_t kNptAddrMask   = 0x000FFFFFFFFFF000ULL;

    struct Vm {
        bool         used = false;
        uint32_t     asid = 0;
        uint64_t     vmcb_pa = 0;
        uint64_t     npt_root_pa = 0;
        int32_t      iommu_dom = -1;
        uint64_t     fpu_pa = 0;           // guest FPU state, as in TaskContext
        uint32_t     last_cpu = ~0u;       // its TLB may hold entries of this guest
        bool         uses_dr = false;      // the guest has touched DR0-DR3
        uint64_t     pending = 0;          // event whose delivery an exit interrupted, as for EVENTINJ
        uint64_t     dr[4]{};
        SvmGuestRegs regs{};
    };

    bool     available = false;
    bool     npt_available = false;
    bool     next_rip = false;
    uint32_t svm_rev = 0;
    uint32_t max_asid = 0;
    uint64_t iopm_pa = 0;  // I/O permission map, all ports intercepted
    uint64_t msrpm_pa = 0; // MSR permission map: only what VMLOAD and the VMCB switch is the guest's
    Vm       vms[kMaxVms]{};

    PhysAddr (*alloc_page)() = nullptr;
    void (*free_page)(PhysAddr) = nullptr;

    static inline uint64_t rdmsr(uint32_t msr) {
        uint32_t lo = 0, hi = 0;
        asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
        return (static_cast<uint64_t>(hi) << 32) | lo;
    }
    static inline void wrmsr(uint32_t msr, uint64_t v) {
        asm volatile("wrmsr" : : "c"(msr), "a"(static_cast<uint32_t>(v)), "d"(static_cast<uint32_t>(v >> 32)));
    }
    static inline void cpuid(uint32_t leaf, uint32_t& a, uint32_t& b, uint32_t& c, uint32_t& d) {
        asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(0u));
    }

    void init_cpu(uint64_t hsave_pa) {
        if (!available || !hsave_pa) return;
        wrmsr(hw::kMsrEfer, rdmsr(hw::kMsrEfer) | hw::kEferSvme);
        wrmsr(kMsrVmHsavePa, hsave_pa);
    }

    static void pass_msr(uint8_t* msrpm, uint32_t msr) {
        const uint32_t at = (msr >= 0xC0000000u ? 0x2000u : 0u) + (msr & 0x1FFFu);
        msrpm[at / 4u] &= static_cast<uint8_t>(~(3u << (at % 4u * 2u)));
    }

    // iopm and msrpm: physically contiguous, kIopmBytes and kMsrpmBytes
    void init(uint8_t* iopm, uint8_t* msrpm, uint64_t bsp_hsave_pa, PhysAddr (*alloc_fn)(), void (*free_fn)(PhysAddr)) {
        alloc_page = alloc_fn;
        free_page = free_fn;
        available = false;
        npt_available = false;
        svm_rev = 0;
        max_asid = 0;
        if (!iopm || !msrpm || !bsp_hsave_pa) return;

        uint32_t a = 0, b = 0, c = 0, d = 0;
        cpuid(0x80000000u, a, b, c, d);
        if (a < 0x8000000Au) return;
        cpuid(0x80000001u, a, b, c, d);
        if ((c & (1u << 2)) == 0u) return; // CPUID Fn8000_0001_ECX[SVM]

        const uint64_t vm_cr = rdmsr(kMsrVmCr);
        if ((vm_cr & (1ULL << 4)) != 0ULL) return; // VM_CR.SVMDIS locked by BIOS

        cpuid(0x8000000Au, a, b, c, d);
        svm_rev = a & 0xFFu;
        max_asid = b;
        npt_available = (d & 1u) != 0u;
        next_rip = (d & (1u << 3)) != 0u;
        if (max_asid < 2u || !npt_available) return;

        memset(iopm, 0xFF, kIopmBytes);
        memset(msrpm, 0xFF, kMsrpmBytes);
        const uint32_t passed[] = {hw::kMsrSysenterCs, hw::kMsrSysenterEsp, hw::kMsrSysenterEip, hw::kMsrPat, hw::kMsrStar, hw::kMsrLstar,
                                   hw::kMsrCstar, hw::kMsrSfmask, hw::kMsrFsBase, hw::kMsrGsBase, hw::kMsrKernelGsBase};
        for (const uint32_t msr : passed) {
            pass_msr(msrpm, msr);
        }
        iopm_pa = reinterpret_cast<uintptr_t>(iopm);
        msrpm_pa = reinterpret_cast<uintptr_t>(msrpm);
        available = true;
        init_cpu(bsp_hsave_pa);
    }

    int32_t create_vm() {
        if (!available || !alloc_page) return -1;
        for (size_t i = 0; i < kMaxVms; ++i) {
            if (vms[i].used) continue;
            const PhysAddr vmcb_pa = alloc_page();
            const PhysAddr npt_pa = alloc_page();
            const PhysAddr fpu_pa = alloc_page();
            if (!vmcb_pa || !npt_pa || !fpu_pa) {
                const PhysAddr pas[] = {vmcb_pa, npt_pa, fpu_pa};
                for (const PhysAddr pa : pas) if (pa && free_page) free_page(pa);
                return -1;
            }
            auto* vmcb = reinterpret_cast<SvmVmcb*>(static_cast<uintptr_t>(vmcb_pa));
            memset(vmcb, 0, sizeof(SvmVmcb));
            memset(reinterpret_cast<void*>(static_cast<uintptr_t>(npt_pa)), 0, 4096u);

            vmcb->intercept_dr = kIntDr0to3;
            // Delivery of #AC and #DB can loop in the CPU forever; a machine check is the host's.
            vmcb->intercept_exc = (1u << hw::kVecDb) | (1u << hw::kVecAc) | (1u << hw::kVecMc);
            vmcb->intercept_misc1 = kIntIntr | kIntNmi | kIntRdpmc | kIntCpuid | kIntInvd | kIntHlt | kIntInvlpga | kIntIoio | kIntMsr | kIntFerrFreeze | kIntShutdown;
            vmcb->intercept_misc2 = kIntSvmInsns | kIntMonitor;
            vmcb->v_tpr_irq = kVintrMasking;
            vmcb->msrpm_base_pa = msrpm_pa;
            vmcb->iopm_base_pa = iopm_pa;
            vmcb->guest_asid = static_cast<uint32_t>(i + 1u);
            vmcb->np_enable = 1ULL;
            vmcb->n_cr3 = static_cast<uint64_t>(npt_pa);

            // Default guest state: clean 16-bit real mode at CS:IP = 0000:0000
            vmcb->cs = SvmSegReg{0x0000, hw::kSegCode16, 0x0000FFFFu, 0};
            vmcb->ds = SvmSegReg{0x0000, hw::kSegData16, 0x0000FFFFu, 0};
            vmcb->es = SvmSegReg{0x0000, hw::kSegData16, 0x0000FFFFu, 0};
            vmcb->ss = SvmSegReg{0x0000, hw::kSegData16, 0x0000FFFFu, 0};
            vmcb->fs = SvmSegReg{0x0000, hw::kSegData16, 0x0000FFFFu, 0};
            vmcb->gs = SvmSegReg{0x0000, hw::kSegData16, 0x0000FFFFu, 0};
            vmcb->gdtr = SvmSegReg{0, 0, 0xFFFFu, 0};
            vmcb->idtr = SvmSegReg{0, 0, 0xFFFFu, 0};
            vmcb->ldtr = SvmSegReg{0, hw::kSegLdt, 0xFFFFu, 0};
            vmcb->tr   = SvmSegReg{0, hw::kSegTss32, 0xFFFFu, 0};
            vmcb->cr0 = hw::kCr0Et; // real mode
            vmcb->efer = hw::kEferSvme;    // AMD SVM requires EFER.SVME=1 in VMCB
            vmcb->rflags = hw::kEflagsFixed;
            vmcb->dr6 = 0xFFFF0FF0ULL;
            vmcb->dr7 = 0x00000400ULL;
            vmcb->g_pat = 0x0007040600070406ULL;

            vms[i] = Vm{};
            vms[i].used = true;
            vms[i].asid = static_cast<uint32_t>(i + 1u);
            vms[i].vmcb_pa = vmcb_pa;
            vms[i].npt_root_pa = npt_pa;
            vms[i].fpu_pa = fpu_pa;
            return static_cast<int32_t>(i + 1u);
        }
        return -1;
    }

    void free_npt_rec(uint64_t pa, int level) {
        if (!pa || !free_page) return;
        if (level > 1) {
            const auto* entries = reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(pa));
            for (size_t i = 0; i < 512u; ++i) {
                if (entries[i] & kNptP) free_npt_rec(entries[i] & kNptAddrMask, level - 1);
            }
        }
        free_page(static_cast<PhysAddr>(pa));
    }

    void destroy_vm(int32_t vm_id) {
        if (vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used) return;
        if (vm.vmcb_pa && free_page) free_page(static_cast<PhysAddr>(vm.vmcb_pa));
        if (vm.fpu_pa && free_page) free_page(static_cast<PhysAddr>(vm.fpu_pa));
        if (vm.npt_root_pa) free_npt_rec(vm.npt_root_pa, 4);
        vm = Vm{};
    }

    bool map_npt_page(int32_t vm_id, uint64_t gpa, uint64_t hpa, bool writable) {
        if (!available || !alloc_page || vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return false;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used || !vm.npt_root_pa) return false;

        uint64_t tbl = vm.npt_root_pa;
        for (int level = 4; level > 1; --level) {
            const uint32_t idx = static_cast<uint32_t>((gpa >> (12 + (level - 1) * 9)) & 511u);
            auto* entries = reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(tbl));
            if ((entries[idx] & kNptP) == 0) {
                const PhysAddr next = alloc_page();
                if (!next) return false;
                memset(reinterpret_cast<void*>(static_cast<uintptr_t>(next)), 0, 4096u);
                entries[idx] = (static_cast<uint64_t>(next) & kNptAddrMask) | kNptP | kNptRw | kNptUs;
            }
            tbl = entries[idx] & kNptAddrMask;
        }
        const uint32_t idx = static_cast<uint32_t>((gpa >> 12) & 511u);
        auto* leaf = reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(tbl));
        leaf[idx] = hpa ? (hpa & kNptAddrMask) | kNptP | kNptUs | (writable ? kNptRw : 0ULL) : 0ULL;
        vm.last_cpu = ~0u;
        return true;
    }

    bool get_regs(int32_t vm_id, abi::VmRegs* out) const {
        if (!out || vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return false;
        const Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used) return false;
        const auto* vmcb = reinterpret_cast<const SvmVmcb*>(static_cast<uintptr_t>(vm.vmcb_pa));
        out->rax = vmcb->rax; out->rbx = vm.regs.rbx; out->rcx = vm.regs.rcx; out->rdx = vm.regs.rdx;
        out->rsi = vm.regs.rsi; out->rdi = vm.regs.rdi; out->rbp = vm.regs.rbp; out->rsp = vmcb->rsp;
        out->r8  = vm.regs.r8;  out->r9  = vm.regs.r9;  out->r10 = vm.regs.r10; out->r11 = vm.regs.r11;
        out->r12 = vm.regs.r12; out->r13 = vm.regs.r13; out->r14 = vm.regs.r14; out->r15 = vm.regs.r15;
        out->rip = vmcb->rip; out->rflags = vmcb->rflags;
        out->cr0 = vmcb->cr0; out->cr3 = vmcb->cr3; out->cr4 = vmcb->cr4; out->efer = vmcb->efer & ~hw::kEferSvme;
        auto cp = [](const SvmSegReg& s) { return abi::VmSeg{s.selector, s.attrib, s.limit, s.base}; };
        out->cs = cp(vmcb->cs); out->ds = cp(vmcb->ds); out->es = cp(vmcb->es); out->ss = cp(vmcb->ss);
        out->fs = cp(vmcb->fs); out->gs = cp(vmcb->gs); out->ldtr = cp(vmcb->ldtr); out->tr = cp(vmcb->tr);
        out->gdtr = cp(vmcb->gdtr); out->idtr = cp(vmcb->idtr);
        return true;
    }

    bool set_regs(int32_t vm_id, const abi::VmRegs& in) {
        if (vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return false;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used) return false;
        auto* vmcb = reinterpret_cast<SvmVmcb*>(static_cast<uintptr_t>(vm.vmcb_pa));
        vmcb->rax = in.rax; vm.regs.rbx = in.rbx; vm.regs.rcx = in.rcx; vm.regs.rdx = in.rdx;
        vm.regs.rsi = in.rsi; vm.regs.rdi = in.rdi; vm.regs.rbp = in.rbp; vmcb->rsp = in.rsp;
        vm.regs.r8  = in.r8;  vm.regs.r9  = in.r9;  vm.regs.r10 = in.r10; vm.regs.r11 = in.r11;
        vm.regs.r12 = in.r12; vm.regs.r13 = in.r13; vm.regs.r14 = in.r14; vm.regs.r15 = in.r15;
        vmcb->rip = in.rip; vmcb->rflags = in.rflags | hw::kEflagsFixed;
        vmcb->cr0 = in.cr0; vmcb->cr3 = in.cr3; vmcb->cr4 = in.cr4;
        vmcb->efer = in.efer | hw::kEferSvme;
        auto cp = [](const abi::VmSeg& s) { return SvmSegReg{s.selector, s.attrib, s.limit, s.base}; };
        vmcb->cs = cp(in.cs); vmcb->ds = cp(in.ds); vmcb->es = cp(in.es); vmcb->ss = cp(in.ss);
        vmcb->fs = cp(in.fs); vmcb->gs = cp(in.gs); vmcb->ldtr = cp(in.ldtr); vmcb->tr = cp(in.tr);
        vmcb->gdtr = cp(in.gdtr); vmcb->idtr = cp(in.idtr);
        vmcb->cpl = static_cast<uint8_t>((in.ss.attrib >> 5) & 3u);
        vmcb->interrupt_shadow = 0;
        return true;
    }

    // Moves the guest behind the instruction that caused the exit, which ends the shadow of an STI before it.
    uint8_t finish_insn(SvmVmcb* vmcb, uint32_t bytes) const {
        const uint64_t len = next_rip && vmcb->next_rip > vmcb->rip ? vmcb->next_rip - vmcb->rip : bytes;
        vmcb->rip += len;
        vmcb->interrupt_shadow &= ~kShadow;
        return static_cast<uint8_t>(len);
    }

    static void load_dr(const uint64_t* v) { asm volatile("mov %0, %%dr0; mov %1, %%dr1; mov %2, %%dr2; mov %3, %%dr3" : : "r"(v[0]), "r"(v[1]), "r"(v[2]), "r"(v[3])); }
    static void save_dr(uint64_t* v) { asm volatile("mov %%dr0, %0; mov %%dr1, %1; mov %%dr2, %2; mov %%dr3, %3" : "=r"(v[0]), "=r"(v[1]), "=r"(v[2]), "=r"(v[3])); }

    // Runs the guest up to an exit for the caller. Host interrupts stay pending until the host enables them.
    bool run(int32_t vm_id, uint32_t cpu, uint64_t host_vmcb_pa, abi::VmRun* io) {
        if (!available || !io || !host_vmcb_pa || vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return false;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used) return false;
        auto* vmcb = reinterpret_cast<SvmVmcb*>(static_cast<uintptr_t>(vm.vmcb_pa));
        auto irq_ready = [&] { return (vmcb->rflags & hw::kEflagsIf) != 0 && (vmcb->interrupt_shadow & kShadow) == 0 && vm.pending == 0; };

        if (io->flags & abi::kVmRunGprs) {
            vmcb->rax = io->rax; vm.regs.rbx = io->rbx; vm.regs.rcx = io->rcx; vm.regs.rdx = io->rdx;
            vmcb->rip = io->rip;
        }
        if (io->event & abi::kVmEventValid) {
            if (vm.pending != 0 || ((io->event & 0x700u) == 0 && !irq_ready())) return false;
            vm.pending = io->event | (static_cast<uint64_t>(io->event_error) << 32);
        }
        abi::VmExit* out = &io->exit;
        for (bool again = true; again;) {
            again = false;
            vmcb->clean_bits = 0;
            vmcb->eventinj = vm.pending;
            vm.pending = 0;
            const bool window = (io->flags & abi::kVmRunIrqWindow) != 0;
            vmcb->intercept_misc1 = window ? vmcb->intercept_misc1 | kIntVintr : vmcb->intercept_misc1 & ~kIntVintr;
            vmcb->v_tpr_irq = (vmcb->v_tpr_irq & 0xFFu) | kVintrMasking | (window ? kVirq | kVirqIgnoreTpr : 0u);
            vmcb->tlb_control = vm.last_cpu != cpu ? 1u : 0u;
            vm.last_cpu = cpu;
            if (vm.uses_dr) load_dr(vm.dr);
            hal_svm_vmenter(vm.vmcb_pa, &vm.regs, host_vmcb_pa);
            if (vm.uses_dr) save_dr(vm.dr);
            if (vmcb->exitintinfo & abi::kVmEventValid) vm.pending = vmcb->exitintinfo & 0xFFFFFFFF80000FFFULL;
            again = resume_after(vm, vmcb, out);
        }
        io->rax = vmcb->rax; io->rbx = vm.regs.rbx; io->rcx = vm.regs.rcx; io->rdx = vm.regs.rdx;
        io->rip = vmcb->rip; io->rflags = vmcb->rflags;
        out->irq_ready = irq_ready() ? 1u : 0u;
        return true;
    }

private:
    // Fills in the exit; true if it needs nothing from the caller.
    bool resume_after(Vm& vm, SvmVmcb* vmcb, abi::VmExit* out) {
        const uint64_t code = vmcb->exitcode, info = vmcb->exitinfo1;
        *out = abi::VmExit{};
        out->vendor_code = code;
        out->vendor_info1 = info;
        out->vendor_info2 = vmcb->exitinfo2;
        out->reason = abi::kVmExitVendor;
        if (code < kExitExc0) { // DR0-DR3
            vm.uses_dr = true;
            vmcb->intercept_dr = 0;
            return true;
        }
        if (code < kExitExcEnd) {
            const uint32_t vector = static_cast<uint32_t>(code - kExitExc0);
            if (vector == hw::kVecMc) asm volatile("int $18");
            else vm.pending = abi::kVmEventFault | vector | (vector == hw::kVecAc ? abi::kVmEventError | (info << 32) : 0u);
            return true;
        }
        if ((code >= kExitVmrun && code <= kExitSkinit && code != kExitVmmcall) || (code >= kExitMonitor && code <= kExitXsetbv) || code == kExitInvlpga) {
            vm.pending = abi::kVmEventFault | hw::kVecUd; // CPUID does not report them
            return true;
        }
        switch (code) {
        case kExitIntr:
        case kExitNmi:
        case kExitVintr:
            out->reason = abi::kVmExitIntr;
            break;
        case kExitRdpmc:
            vm.pending = abi::kVmEventFault | abi::kVmEventError | hw::kVecGp;
            return true;
        case kExitInvd: // would drop dirty lines of the host
            (void)finish_insn(vmcb, 2u);
            return true;
        case kExitCpuid:
            out->reason = abi::kVmExitCpuid;
            out->insn_len = finish_insn(vmcb, 2u);
            break;
        case kExitHlt:
            out->reason = abi::kVmExitHlt;
            out->insn_len = finish_insn(vmcb, 1u);
            break;
        case kExitIoio:
            if (info & kIoString) break;
            out->reason = abi::kVmExitIo;
            out->io_is_in = static_cast<uint8_t>(info & 1u);
            out->io_size = (info & (1u << 6)) ? 4u : (info & (1u << 5)) ? 2u : 1u;
            out->io_port = static_cast<uint32_t>((info >> 16) & 0xFFFFu);
            out->io_data = static_cast<uint32_t>(vmcb->rax);
            out->insn_len = static_cast<uint8_t>(vmcb->exitinfo2 - vmcb->rip);
            vmcb->rip = vmcb->exitinfo2;
            vmcb->interrupt_shadow &= ~kShadow;
            break;
        case kExitMsr:
            out->reason = abi::kVmExitMsr;
            out->io_is_in = info == 0 ? 1u : 0u;
            out->mmio_gpa = vm.regs.rcx & 0xFFFFFFFFu;
            out->insn_len = finish_insn(vmcb, 2u);
            break;
        case kExitFerrFreeze:
            out->reason = abi::kVmExitFpu;
            break;
        case kExitShutdown:
            out->reason = abi::kVmExitShutdown;
            break;
        case kExitVmmcall:
            out->reason = abi::kVmExitVmmcall;
            out->insn_len = finish_insn(vmcb, 3u);
            break;
        case kExitNpf:
            out->reason = abi::kVmExitMmio;
            out->mmio_gpa = vmcb->exitinfo2;
            out->io_is_in = (info & 2u) ? 0u : 1u;
            break;
        default:
            break;
        }
        return false;
    }
};

} // namespace hal::x86
