// Intel VT-x (VMX) + EPT + Unrestricted Guest hardware virtualization helper
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/vm.h"
#include "hal/hal.h"
#include "hw/x86_regs.h"

namespace hal::x86 {

struct VmxGuestRegs {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
};

struct alignas(16) VmxMsr {
    uint32_t index, reserved;
    uint64_t value;
};

extern "C" bool hal_vmx_vmenter(VmxGuestRegs* regs, uint32_t launched);
extern "C" void hal_vmx_vmexit_entry();

struct IntelVmx {
    static constexpr size_t   kMaxVms                = 8u;
    static constexpr uint32_t kMsrVmxBasic           = 0x00000480u;
    static constexpr uint32_t kMsrVmxPinCtls         = 0x00000481u;
    static constexpr uint32_t kMsrVmxProcCtls        = 0x00000482u;
    static constexpr uint32_t kMsrVmxExitCtls        = 0x00000483u;
    static constexpr uint32_t kMsrVmxEntryCtls       = 0x00000484u;
    static constexpr uint32_t kMsrVmxCr0Fixed0       = 0x00000486u;
    static constexpr uint32_t kMsrVmxCr0Fixed1       = 0x00000487u;
    static constexpr uint32_t kMsrVmxCr4Fixed0       = 0x00000488u;
    static constexpr uint32_t kMsrVmxCr4Fixed1       = 0x00000489u;
    static constexpr uint32_t kMsrVmxProcCtls2       = 0x0000048Bu;
    static constexpr uint32_t kMsrVmxEptCap          = 0x0000048Cu;
    static constexpr uint32_t kMsrVmxTruePinCtls     = 0x0000048Du;
    static constexpr uint32_t kMsrVmxTrueProcCtls    = 0x0000048Eu;
    static constexpr uint32_t kMsrVmxTrueExitCtls    = 0x0000048Fu;
    static constexpr uint32_t kMsrVmxTrueEntryCtls   = 0x00000490u;

    // VMCS field encodings
    static constexpr uint64_t kVmcsGuestEsSel        = 0x0800u;
    static constexpr uint64_t kVmcsGuestCsSel        = 0x0802u;
    static constexpr uint64_t kVmcsGuestSsSel        = 0x0804u;
    static constexpr uint64_t kVmcsGuestDsSel        = 0x0806u;
    static constexpr uint64_t kVmcsGuestFsSel        = 0x0808u;
    static constexpr uint64_t kVmcsGuestGsSel        = 0x080Au;
    static constexpr uint64_t kVmcsGuestLdtrSel      = 0x080Cu;
    static constexpr uint64_t kVmcsGuestTrSel        = 0x080Eu;
    static constexpr uint64_t kVmcsHostEsSel         = 0x0C00u;
    static constexpr uint64_t kVmcsHostCsSel         = 0x0C02u;
    static constexpr uint64_t kVmcsHostSsSel         = 0x0C04u;
    static constexpr uint64_t kVmcsHostDsSel         = 0x0C06u;
    static constexpr uint64_t kVmcsHostFsSel         = 0x0C08u;
    static constexpr uint64_t kVmcsHostGsSel         = 0x0C0Au;
    static constexpr uint64_t kVmcsHostTrSel         = 0x0C0Cu;
    static constexpr uint64_t kVmcsMsrBitmap         = 0x2004u;
    static constexpr uint64_t kVmcsExitMsrStore      = 0x2006u;
    static constexpr uint64_t kVmcsExitMsrLoad       = 0x2008u;
    static constexpr uint64_t kVmcsEntryMsrLoad      = 0x200Au;
    static constexpr uint64_t kVmcsEptp              = 0x201Au;
    static constexpr uint64_t kVmcsGuestPhysAddr     = 0x2400u;
    static constexpr uint64_t kVmcsLinkPtr           = 0x2800u;
    static constexpr uint64_t kVmcsGuestPat          = 0x2804u;
    static constexpr uint64_t kVmcsGuestPdpte0       = 0x280Au;
    static constexpr uint64_t kVmcsGuestEfer         = 0x2806u;
    static constexpr uint64_t kVmcsHostPat           = 0x2C00u;
    static constexpr uint64_t kVmcsHostEfer          = 0x2C02u;
    static constexpr uint64_t kVmcsPinCtls           = 0x4000u;
    static constexpr uint64_t kVmcsProcCtls          = 0x4002u;
    static constexpr uint64_t kVmcsExcBitmap         = 0x4004u;
    static constexpr uint64_t kVmcsExitCtls          = 0x400Cu;
    static constexpr uint64_t kVmcsExitMsrStoreCount = 0x400Eu;
    static constexpr uint64_t kVmcsExitMsrLoadCount  = 0x4010u;
    static constexpr uint64_t kVmcsEntryCtls         = 0x4012u;
    static constexpr uint64_t kVmcsEntryMsrLoadCount = 0x4014u;
    static constexpr uint64_t kVmcsEntryIntInfo      = 0x4016u;
    static constexpr uint64_t kVmcsEntryIntError     = 0x4018u;
    static constexpr uint64_t kVmcsEntryInstrLen     = 0x401Au;
    static constexpr uint64_t kVmcsProcCtls2         = 0x401Eu;
    static constexpr uint64_t kVmcsInstrErr          = 0x4400u;
    static constexpr uint64_t kVmcsExitReason        = 0x4402u;
    static constexpr uint64_t kVmcsExitIntInfo       = 0x4404u;
    static constexpr uint64_t kVmcsExitIntError      = 0x4406u;
    static constexpr uint64_t kVmcsIdtVecInfo        = 0x4408u;
    static constexpr uint64_t kVmcsIdtVecError       = 0x440Au;
    static constexpr uint64_t kVmcsExitInstrLen      = 0x440Cu;
    static constexpr uint64_t kVmcsGuestEsLim        = 0x4800u;
    static constexpr uint64_t kVmcsGuestCsLim        = 0x4802u;
    static constexpr uint64_t kVmcsGuestSsLim        = 0x4804u;
    static constexpr uint64_t kVmcsGuestDsLim        = 0x4806u;
    static constexpr uint64_t kVmcsGuestFsLim        = 0x4808u;
    static constexpr uint64_t kVmcsGuestGsLim        = 0x480Au;
    static constexpr uint64_t kVmcsGuestLdtrLim      = 0x480Cu;
    static constexpr uint64_t kVmcsGuestTrLim        = 0x480Eu;
    static constexpr uint64_t kVmcsGuestGdtrLim      = 0x4810u;
    static constexpr uint64_t kVmcsGuestIdtrLim      = 0x4812u;
    static constexpr uint64_t kVmcsGuestEsAr         = 0x4814u;
    static constexpr uint64_t kVmcsGuestCsAr         = 0x4816u;
    static constexpr uint64_t kVmcsGuestSsAr         = 0x4818u;
    static constexpr uint64_t kVmcsGuestDsAr         = 0x481Au;
    static constexpr uint64_t kVmcsGuestFsAr         = 0x481Cu;
    static constexpr uint64_t kVmcsGuestGsAr         = 0x481Eu;
    static constexpr uint64_t kVmcsGuestLdtrAr       = 0x4820u;
    static constexpr uint64_t kVmcsGuestTrAr         = 0x4822u;
    static constexpr uint64_t kVmcsGuestIntState     = 0x4824u;
    static constexpr uint64_t kVmcsGuestActState     = 0x4826u;
    static constexpr uint64_t kVmcsGuestSysenterCs   = 0x482Au;
    static constexpr uint64_t kVmcsHostSysenterCs    = 0x4C00u;
    static constexpr uint64_t kVmcsCr0Mask           = 0x6000u;
    static constexpr uint64_t kVmcsCr4Mask           = 0x6002u;
    static constexpr uint64_t kVmcsCr0Shadow         = 0x6004u;
    static constexpr uint64_t kVmcsCr4Shadow         = 0x6006u;
    static constexpr uint64_t kVmcsExitQual          = 0x6400u;
    static constexpr uint64_t kVmcsGuestCr0          = 0x6800u;
    static constexpr uint64_t kVmcsGuestCr3          = 0x6802u;
    static constexpr uint64_t kVmcsGuestCr4          = 0x6804u;
    static constexpr uint64_t kVmcsGuestEsBase       = 0x6806u;
    static constexpr uint64_t kVmcsGuestCsBase       = 0x6808u;
    static constexpr uint64_t kVmcsGuestSsBase       = 0x680Au;
    static constexpr uint64_t kVmcsGuestDsBase       = 0x680Cu;
    static constexpr uint64_t kVmcsGuestFsBase       = 0x680Eu;
    static constexpr uint64_t kVmcsGuestGsBase       = 0x6810u;
    static constexpr uint64_t kVmcsGuestLdtrBase     = 0x6812u;
    static constexpr uint64_t kVmcsGuestTrBase       = 0x6814u;
    static constexpr uint64_t kVmcsGuestGdtrBase     = 0x6816u;
    static constexpr uint64_t kVmcsGuestIdtrBase     = 0x6818u;
    static constexpr uint64_t kVmcsGuestDr7          = 0x681Au;
    static constexpr uint64_t kVmcsGuestRsp          = 0x681Cu;
    static constexpr uint64_t kVmcsGuestRip          = 0x681Eu;
    static constexpr uint64_t kVmcsGuestRflags       = 0x6820u;
    static constexpr uint64_t kVmcsGuestSysenterEsp  = 0x6824u;
    static constexpr uint64_t kVmcsGuestSysenterEip  = 0x6826u;
    static constexpr uint64_t kVmcsHostCr0           = 0x6C00u;
    static constexpr uint64_t kVmcsHostCr3           = 0x6C02u;
    static constexpr uint64_t kVmcsHostCr4           = 0x6C04u;
    static constexpr uint64_t kVmcsHostFsBase        = 0x6C06u;
    static constexpr uint64_t kVmcsHostGsBase        = 0x6C08u;
    static constexpr uint64_t kVmcsHostTrBase        = 0x6C0Au;
    static constexpr uint64_t kVmcsHostGdtrBase      = 0x6C0Cu;
    static constexpr uint64_t kVmcsHostIdtrBase      = 0x6C0Eu;
    static constexpr uint64_t kVmcsHostSysenterEsp   = 0x6C10u;
    static constexpr uint64_t kVmcsHostSysenterEip   = 0x6C12u;
    static constexpr uint64_t kVmcsHostRsp           = 0x6C14u;
    static constexpr uint64_t kVmcsHostRip           = 0x6C16u;

    // EPT page table bits
    static constexpr uint64_t kEptR                  = 1ULL << 0;
    static constexpr uint64_t kEptW                  = 1ULL << 1;
    static constexpr uint64_t kEptX                  = 1ULL << 2;
    static constexpr uint64_t kEptMemWb              = 6ULL << 3;
    static constexpr uint64_t kEptAddrMask           = 0x000FFFFFFFFFF000ULL;
    static constexpr uint64_t kIdentityPdGpa         = 0xFFFFF000ULL; // page directory of guests that run unpaged

    // Control bits
    static constexpr uint32_t kPinIntr = 1u << 0, kPinNmi = 1u << 3;
    static constexpr uint32_t kProcIntrWindow = 1u << 2, kProcHlt = 1u << 7, kProcMwait = 1u << 10, kProcRdpmc = 1u << 11, kProcCr3 = 3u << 15, kProcCr8 = 3u << 19,
                              kProcMovDr = 1u << 23, kProcIo = 1u << 24, kProcMsrBitmap = 1u << 28, kProcMonitor = 1u << 29, kProcSecondary = 1u << 31;
    static constexpr uint32_t kProc2Ept = 1u << 1, kProc2Unrestricted = 1u << 7;
    static constexpr uint32_t kExitDebug = 1u << 2, kExitHost64 = 1u << 9, kExitSavePat = 1u << 18, kExitLoadPat = 1u << 19, kExitSaveEfer = 1u << 20,
                              kExitLoadEfer = 1u << 21;
    static constexpr uint32_t kEntryDebug = 1u << 2, kEntryGuest64 = 1u << 9, kEntryLoadPat = 1u << 14, kEntryLoadEfer = 1u << 15;
    static constexpr uint64_t kShadow = 3u; // kVmcsGuestIntState: after STI and MOV SS
    static constexpr uint32_t kExcBitmap = (1u << hw::kVecDb) | (1u << hw::kVecAc) | (1u << hw::kVecMc); // as in AmdSvm
    static constexpr uint64_t kEventMask = 0x80000FFFu;

    enum ExitReason : uint32_t {
        kExitException = 0, kExitExtInt = 1, kExitTripleFault = 2, kExitIntrWindow = 7, kExitCpuid = 10, kExitGetsec = 11, kExitHlt = 12,
        kExitInvd = 13, kExitRdpmc = 15, kExitVmcall = 18, kExitVmxFirst = 19, kExitVmxLast = 27, kExitCr = 28, kExitDr = 29, kExitIo = 30,
        kExitRdmsr = 31, kExitWrmsr = 32, kExitMwaitInsn = 36, kExitMonitorInsn = 39, kExitEpt = 48, kExitInvept = 50, kExitInvvpid = 53,
        kExitXsetbv = 55,
    };

    // MSRs of SYSCALL and SWAPGS: switched by the VMCS lists, first the guest's, then from kHostMsrs the host's
    static constexpr uint32_t kSwitched[] = {hw::kMsrStar, hw::kMsrLstar, hw::kMsrCstar, hw::kMsrSfmask, hw::kMsrKernelGsBase};
    static constexpr size_t   kSwitchedCount = sizeof(kSwitched) / sizeof(kSwitched[0]);

    struct Vm {
        bool         used = false;
        bool         vm86_emul = false; // Pre-Westmere VT-x: running real-mode via guest VM86
        bool         unpaged = false;   // so is a guest without paging: it runs on an identity map
        bool         vif = false;       // Virtual IF while vm86_emul is active
        uint64_t     vmcs_pa = 0;
        uint64_t     ept_root_pa = 0;
        uint64_t     identity_pd_pa = 0;
        uint64_t     cr3 = 0, efer = 0;    // of the guest, while unpaged
        int32_t      iommu_dom = -1;
        uint64_t     fpu_pa = 0;           // guest FPU state, as in TaskContext
        uint64_t     msrs_pa = 0;          // VmxMsr[2][kSwitchedCount]
        uint64_t     bitmap_pa = 0;        // MSR bitmap
        uint64_t     cr2 = 0, cr8 = 0;
        uint32_t     last_cpu = ~0u;       // it may cache translations of this guest
        bool         uses_dr = false;      // the guest has touched the debug registers
        uint64_t     pending = 0;          // event whose delivery an exit interrupted: info, error code in the upper half
        uint64_t     dr[4]{};
        VmxGuestRegs regs{};
    };

    bool     available = false;
    bool     ept_available = false;
    bool     unrestricted_guest = false;
    bool     true_ctls = false;
    uint32_t vmcs_rev = 0;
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
    static inline bool vmxon(uint64_t pa) {
        uint8_t err = 0;
        asm volatile("vmxon %1; setna %0" : "=rm"(err) : "m"(pa) : "cc", "memory");
        return err == 0;
    }
    static void leave_cpu() {
        uint64_t cr4;
        asm volatile("vmxoff; mov %%cr4, %0" : "=r"(cr4) : : "cc", "memory");
        asm volatile("mov %0, %%cr4" : : "r"(cr4 & ~(1ULL << 13)) : "memory");
    }
    static inline bool vmclear(uint64_t pa) {
        uint8_t err = 0;
        asm volatile("vmclear %1; setna %0" : "=rm"(err) : "m"(pa) : "cc", "memory");
        return err == 0;
    }
    static inline bool vmptrld(uint64_t pa) {
        uint8_t err = 0;
        asm volatile("vmptrld %1; setna %0" : "=rm"(err) : "m"(pa) : "cc", "memory");
        return err == 0;
    }
    static inline bool vmwrite(uint64_t field, uint64_t val) {
        uint8_t err = 0;
        asm volatile("vmwrite %2, %1; setna %0" : "=rm"(err) : "r"(field), "r"(val) : "cc");
        return err == 0;
    }
    static inline uint64_t vmread(uint64_t field) {
        uint64_t val = 0;
        asm volatile("vmread %1, %0" : "=r"(val) : "r"(field) : "cc");
        return val;
    }
    static inline uint32_t adjust_ctl(uint32_t desired, uint32_t msr) {
        const uint64_t v = rdmsr(msr);
        const uint32_t lo = static_cast<uint32_t>(v);
        const uint32_t hi = static_cast<uint32_t>(v >> 32);
        return (desired | lo) & hi;
    }

    static void invept_all() {
        const uint64_t desc[2] = {0, 0};
        const uint64_t cap = rdmsr(kMsrVmxEptCap);
        if ((cap & (1ULL << 20)) && (cap & (1ULL << 26))) asm volatile("invept %0, %1" : : "m"(desc), "r"(2ULL) : "cc", "memory");
    }

    static inline uint32_t seg_to_vmx_ar(uint16_t attrib) {
        if (attrib == 0) return 0x10000u; // unusable
        return static_cast<uint32_t>(attrib & 0xFFu) | (static_cast<uint32_t>(attrib & 0x0F00u) << 4);
    }
    static inline uint16_t vmx_ar_to_seg(uint32_t ar) {
        if (ar & 0x10000u) return 0;
        return static_cast<uint16_t>((ar & 0xFFu) | ((ar >> 4) & 0x0F00u));
    }

    bool init_cpu(uint64_t vmxon_pa) {
        if (!available || !vmxon_pa) return false;
        uint64_t fc = rdmsr(hw::kMsrFeatureControl);
        if ((fc & 1ULL) == 0ULL) {
            wrmsr(hw::kMsrFeatureControl, fc | 5ULL); // lock + enable VMXON outside SMX
            fc = rdmsr(hw::kMsrFeatureControl);
        }
        if ((fc & 4ULL) == 0ULL) return false;

        uint64_t cr0 = 0, cr4 = 0;
        asm volatile("mov %%cr0, %0; mov %%cr4, %1" : "=r"(cr0), "=r"(cr4));
        cr0 = (cr0 | rdmsr(kMsrVmxCr0Fixed0)) & rdmsr(kMsrVmxCr0Fixed1);
        cr4 = ((cr4 | (1ULL << 13)) | rdmsr(kMsrVmxCr4Fixed0)) & rdmsr(kMsrVmxCr4Fixed1);
        asm volatile("mov %0, %%cr0; mov %1, %%cr4" : : "r"(cr0), "r"(cr4) : "memory");

        auto* region = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(vmxon_pa));
        memset(region, 0, 4096u);
        *reinterpret_cast<uint32_t*>(region) = vmcs_rev;
        return vmxon(vmxon_pa);
    }

    void init(uint64_t bsp_vmxon_pa, PhysAddr (*alloc_fn)(), void (*free_fn)(PhysAddr)) {
        alloc_page = alloc_fn;
        free_page = free_fn;
        available = false;
        ept_available = false;
        unrestricted_guest = false;
        vmcs_rev = 0;
        if (!bsp_vmxon_pa) return;

        uint32_t a = 0, b = 0, c = 0, d = 0;
        cpuid(1u, a, b, c, d);
        if ((c & (1u << 5)) == 0u) return; // CPUID.01H:ECX[VMX]

        const uint64_t basic = rdmsr(kMsrVmxBasic);
        vmcs_rev = static_cast<uint32_t>(basic & 0x7FFFFFFFu);
        true_ctls = ((basic >> 55) & 1ULL) != 0ULL;

        const uint64_t proc = rdmsr(true_ctls ? kMsrVmxTrueProcCtls : kMsrVmxProcCtls);
        if (((proc >> 32) & (1ULL << 31)) != 0ULL) {
            const uint64_t proc2 = rdmsr(kMsrVmxProcCtls2);
            const uint32_t allowed1 = static_cast<uint32_t>(proc2 >> 32);
            ept_available = (allowed1 & (1u << 1)) != 0u;
            unrestricted_guest = (allowed1 & (1u << 7)) != 0u;
        }
        if (!ept_available) return;

        available = true;
        if (!init_cpu(bsp_vmxon_pa)) {
            available = false;
            ept_available = false;
            unrestricted_guest = false;
        }
    }

    void write_host_state() {
        uint64_t cr0 = 0, cr3 = 0, cr4 = 0;
        asm volatile("mov %%cr0, %0; mov %%cr3, %1; mov %%cr4, %2" : "=r"(cr0), "=r"(cr3), "=r"(cr4));
        struct __attribute__((packed)) DescPtr { uint16_t limit; uint64_t base; };
        DescPtr gdtr{}, idtr{};
        asm volatile("sgdt %0; sidt %1" : "=m"(gdtr), "=m"(idtr));
        uint16_t cs = 0, ss = 0, ds = 0, es = 0, fs = 0, gs = 0, tr = 0;
        asm volatile("mov %%cs, %0; mov %%ss, %1; mov %%ds, %2; mov %%es, %3; mov %%fs, %4; mov %%gs, %5; str %6"
                     : "=r"(cs), "=r"(ss), "=r"(ds), "=r"(es), "=r"(fs), "=r"(gs), "=r"(tr));

        // Decode 64-bit TSS base from GDT entry for TR
        uint64_t tr_base = 0;
        const uint16_t tr_idx = static_cast<uint16_t>(tr & ~7u);
        if (tr_idx + 15u <= gdtr.limit) {
            const auto* desc = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(gdtr.base + tr_idx));
            const uint64_t b0 = static_cast<uint64_t>(desc[2]) | (static_cast<uint64_t>(desc[3]) << 8) |
                                (static_cast<uint64_t>(desc[4]) << 16) | (static_cast<uint64_t>(desc[7]) << 24);
            const uint64_t b1 = *reinterpret_cast<const uint32_t*>(desc + 8);
            tr_base = b0 | (b1 << 32);
        }

        vmwrite(kVmcsHostCr0, cr0);
        vmwrite(kVmcsHostCr3, cr3);
        vmwrite(kVmcsHostCr4, cr4);
        vmwrite(kVmcsHostCsSel, cs & 0xF8u);
        vmwrite(kVmcsHostSsSel, ss & 0xF8u);
        vmwrite(kVmcsHostDsSel, ds & 0xF8u);
        vmwrite(kVmcsHostEsSel, es & 0xF8u);
        vmwrite(kVmcsHostFsSel, fs & 0xF8u);
        vmwrite(kVmcsHostGsSel, gs & 0xF8u);
        vmwrite(kVmcsHostTrSel, tr & 0xF8u);
        vmwrite(kVmcsHostFsBase, rdmsr(hw::kMsrFsBase));
        vmwrite(kVmcsHostGsBase, rdmsr(hw::kMsrGsBase));
        vmwrite(kVmcsHostTrBase, tr_base);
        vmwrite(kVmcsHostGdtrBase, gdtr.base);
        vmwrite(kVmcsHostIdtrBase, idtr.base);
        vmwrite(kVmcsHostSysenterCs, rdmsr(hw::kMsrSysenterCs));
        vmwrite(kVmcsHostSysenterEsp, rdmsr(hw::kMsrSysenterEsp));
        vmwrite(kVmcsHostSysenterEip, rdmsr(hw::kMsrSysenterEip));
        vmwrite(kVmcsHostEfer, rdmsr(hw::kMsrEfer));
        vmwrite(kVmcsHostPat, rdmsr(hw::kMsrPat));
        vmwrite(kVmcsHostRip, reinterpret_cast<uint64_t>(&hal_vmx_vmexit_entry));
    }

    bool ept_translate(const Vm& vm, uint64_t gpa, uint64_t* out_hpa) const {
        if (!vm.ept_root_pa) return false;
        uint64_t tbl = vm.ept_root_pa;
        for (int level = 3; level >= 0; --level) {
            const uint32_t idx = static_cast<uint32_t>((gpa >> (12 + level * 9)) & 511u);
            const auto* entries = reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(tbl));
            if ((entries[idx] & kEptR) == 0ULL) return false;
            tbl = entries[idx] & kEptAddrMask;
        }
        *out_hpa = tbl | (gpa & 0xFFFu);
        return true;
    }

    bool ept_read_u8(const Vm& vm, uint64_t gpa, uint8_t* out) const {
        uint64_t hpa = 0;
        if (!ept_translate(vm, gpa, &hpa)) return false;
        *out = *reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(hpa));
        return true;
    }

    bool ept_read_u16(const Vm& vm, uint64_t gpa, uint16_t* out) const {
        uint8_t lo = 0, hi = 0;
        if (!ept_read_u8(vm, gpa, &lo) || !ept_read_u8(vm, gpa + 1u, &hi)) return false;
        *out = static_cast<uint16_t>(lo) | (static_cast<uint16_t>(hi) << 8);
        return true;
    }

    bool ept_write_u16(const Vm& vm, uint64_t gpa, uint16_t val) const {
        uint64_t hpa0 = 0, hpa1 = 0;
        if (!ept_translate(vm, gpa, &hpa0) || !ept_translate(vm, gpa + 1u, &hpa1)) return false;
        *reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(hpa0)) = static_cast<uint8_t>(val & 0xFFu);
        *reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(hpa1)) = static_cast<uint8_t>(val >> 8);
        return true;
    }

    // The registers as the guest sees them
    uint64_t guest_cr0(const Vm&) const {
        const uint64_t mask = vmread(kVmcsCr0Mask);
        return (vmread(kVmcsGuestCr0) & ~mask) | (vmread(kVmcsCr0Shadow) & mask);
    }
    uint64_t guest_cr3(const Vm& vm) const { return vm.unpaged ? vm.cr3 : vmread(kVmcsGuestCr3); }
    uint64_t guest_cr4(const Vm&) const {
        const uint64_t mask = vmread(kVmcsCr4Mask);
        return (vmread(kVmcsGuestCr4) & ~mask) | (vmread(kVmcsCr4Shadow) & mask);
    }
    uint64_t guest_efer(const Vm& vm) const { return vm.unpaged ? vm.efer : vmread(kVmcsGuestEfer); }
    uint64_t guest_rflags(const Vm& vm) const {
        const uint64_t v = vmread(kVmcsGuestRflags);
        return vm.vm86_emul ? (v & ~(hw::kEflagsIf | hw::kEflagsVm)) | (vm.vif ? hw::kEflagsIf : 0u) : v;
    }

    // Puts the guest into the mode of these registers. Without unrestricted guest the CPU keeps PE and PG set: real mode
    // is VM86 mode then, and without paging the guest runs on an identity map.
    void set_mode(Vm& vm, uint64_t cr0, uint64_t cr3, uint64_t cr4, uint64_t efer, uint64_t rflags) {
        const uint64_t f0 = rdmsr(kMsrVmxCr0Fixed0), f4 = rdmsr(kMsrVmxCr4Fixed0);
        constexpr uint64_t kModeBits = hw::kCr0Pe | hw::kCr0Pg;
        const bool paged = (cr0 & hw::kCr0Pg) != 0;
        vm.vm86_emul = !unrestricted_guest && (cr0 & hw::kCr0Pe) == 0;
        vm.unpaged = !unrestricted_guest && !paged;
        vm.cr3 = cr3;
        efer = paged && (efer & hw::kEferLme) ? efer | hw::kEferLma : efer & ~hw::kEferLma;
        vm.efer = efer;

        const uint64_t mask = unrestricted_guest ? f0 & ~kModeBits : f0 | kModeBits;
        vmwrite(kVmcsCr0Mask, mask);
        vmwrite(kVmcsCr0Shadow, cr0);
        vmwrite(kVmcsGuestCr0, (cr0 | mask) & rdmsr(kMsrVmxCr0Fixed1));
        vmwrite(kVmcsCr4Mask, vm.unpaged ? ~0ULL : f4);
        vmwrite(kVmcsCr4Shadow, cr4);
        if (vm.unpaged) {
            cr4 = (cr4 & ~(hw::kCr4Pae | hw::kCr4Pcide | hw::kCr4Smep | hw::kCr4Smap)) | hw::kCr4Pse;
            efer &= ~hw::kEferLme;
        }
        vmwrite(kVmcsGuestCr4, (cr4 | f4) & rdmsr(kMsrVmxCr4Fixed1));
        vmwrite(kVmcsGuestCr3, vm.unpaged ? kIdentityPdGpa : cr3);
        vmwrite(kVmcsGuestEfer, efer);
        vmwrite(kVmcsEntryCtls, entry_ctls(efer));
        const uint32_t proc = static_cast<uint32_t>(vmread(kVmcsProcCtls)) & ~kProcCr3;
        vmwrite(kVmcsProcCtls, adjust_ctl(proc | (vm.unpaged ? kProcCr3 : 0u), true_ctls ? kMsrVmxTrueProcCtls : kMsrVmxProcCtls));
        if (paged && (cr4 & hw::kCr4Pae) && !(efer & hw::kEferLma)) load_pdptes(vm, cr3);

        vmwrite(kVmcsExcBitmap, kExcBitmap | (vm.vm86_emul ? 1u << hw::kVecGp : 0u) | (cr0 & hw::kCr0Ne ? 0u : 1u << hw::kVecMf));
        if (!vm.vm86_emul) {
            vmwrite(kVmcsGuestRflags, (rflags & ~hw::kEflagsVm) | hw::kEflagsFixed);
            return;
        }
        vm.vif = (rflags & hw::kEflagsIf) != 0;
        vmwrite(kVmcsGuestRflags, (rflags & 0xCD5u) | hw::kEflagsVm | hw::kEflagsIf | hw::kEflagsFixed); // IOPL 0
        set_seg_attribs(0xF3u, 0xF3u); // what VM entry wants for VM86
    }
    static void set_seg_attribs(uint32_t code, uint32_t data) {
        for (uint32_t i = 0; i < 6u; ++i) { // ES CS SS DS FS GS
            vmwrite(kVmcsGuestEsAr + i * 2u, i == 1u ? code : data);
            vmwrite(kVmcsGuestEsLim + i * 2u, 0xFFFFu);
        }
    }
    // The CPU does so only if it executes the MOV to a control register itself.
    void load_pdptes(const Vm& vm, uint64_t cr3) const {
        for (uint32_t i = 0; i < 4u; ++i) {
            uint64_t pa = 0;
            const bool ok = ept_translate(vm, (cr3 & 0xFFFFFFE0u) + i * 8u, &pa);
            vmwrite(kVmcsGuestPdpte0 + i * 2u, ok ? *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(pa)) : 0u);
        }
    }

    int32_t create_vm() {
        if (!available || !alloc_page) return -1;
        for (size_t i = 0; i < kMaxVms; ++i) {
            if (vms[i].used) continue;
            const uint64_t vmcs_pa = alloc_page();
            const uint64_t ept_pa  = alloc_page();
            const uint64_t fpu_pa = alloc_page(), msrs_pa = alloc_page(), bitmap_pa = alloc_page();
            const uint64_t identity_pd = unrestricted_guest ? 0ULL : alloc_page();
            auto discard = [&] {
                const uint64_t pas[] = {vmcs_pa, ept_pa, fpu_pa, msrs_pa, bitmap_pa, identity_pd};
                for (const uint64_t pa : pas) if (pa && free_page) free_page(pa);
                return -1;
            };
            if (!vmcs_pa || !ept_pa || !fpu_pa || !msrs_pa || !bitmap_pa || (!unrestricted_guest && !identity_pd)) return discard();
            memset(reinterpret_cast<void*>(static_cast<uintptr_t>(vmcs_pa)), 0, 4096u);
            memset(reinterpret_cast<void*>(static_cast<uintptr_t>(ept_pa)), 0, 4096u);
            if (identity_pd) {
                auto* pd = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(identity_pd));
                for (uint32_t e = 0; e < 1024u; ++e) pd[e] = e << 22 | 0xE7u; // 4 MiB page: present, writable, user, accessed, dirty
            }
            *reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(vmcs_pa)) = vmcs_rev;

            auto* bitmap = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(bitmap_pa));
            memset(bitmap, 0xFF, 4096u);
            auto* msrs = reinterpret_cast<VmxMsr*>(static_cast<uintptr_t>(msrs_pa));
            for (size_t m = 0; m < kSwitchedCount; ++m) {
                pass_msr(bitmap, kSwitched[m]);
                msrs[m] = {kSwitched[m], 0, 0};
                msrs[kSwitchedCount + m] = {kSwitched[m], 0, 0};
            }
            const uint32_t passed[] = {hw::kMsrSysenterCs, hw::kMsrSysenterEsp, hw::kMsrSysenterEip, hw::kMsrFsBase, hw::kMsrGsBase};
            for (const uint32_t msr : passed) pass_msr(bitmap, msr);

            if (!vmclear(vmcs_pa) || !vmptrld(vmcs_pa)) return discard();

            const uint32_t pin = adjust_ctl(kPinIntr | kPinNmi, true_ctls ? kMsrVmxTruePinCtls : kMsrVmxPinCtls);
            const uint32_t proc = adjust_ctl(kProcHlt | kProcMwait | kProcRdpmc | kProcCr8 | kProcMovDr | kProcIo | kProcMsrBitmap | kProcMonitor | kProcSecondary,
                                             true_ctls ? kMsrVmxTrueProcCtls : kMsrVmxProcCtls);
            const uint32_t proc2 = adjust_ctl(kProc2Ept | (unrestricted_guest ? kProc2Unrestricted : 0u),
                                              kMsrVmxProcCtls2);
            const uint32_t exitc = adjust_ctl(kExitDebug | kExitHost64 | kExitSavePat | kExitLoadPat | kExitSaveEfer | kExitLoadEfer,
                                              true_ctls ? kMsrVmxTrueExitCtls : kMsrVmxExitCtls);
            const uint32_t entryc = entry_ctls(0);
            if ((exitc & kExitSavePat) && (exitc & kExitLoadPat) && (entryc & kEntryLoadPat)) pass_msr(bitmap, hw::kMsrPat);

            vmwrite(kVmcsPinCtls, pin);
            vmwrite(kVmcsProcCtls, proc);
            vmwrite(kVmcsProcCtls2, proc2);
            vmwrite(kVmcsExitCtls, exitc);
            vmwrite(kVmcsEntryCtls, entryc);
            vmwrite(kVmcsMsrBitmap, bitmap_pa);
            vmwrite(kVmcsExitMsrStore, msrs_pa);
            vmwrite(kVmcsExitMsrStoreCount, kSwitchedCount);
            vmwrite(kVmcsEntryMsrLoad, msrs_pa);
            vmwrite(kVmcsEntryMsrLoadCount, kSwitchedCount);
            vmwrite(kVmcsExitMsrLoad, msrs_pa + kSwitchedCount * sizeof(VmxMsr));
            vmwrite(kVmcsExitMsrLoadCount, kSwitchedCount);
            vmwrite(kVmcsGuestPat, 0x0007040600070406ULL);
            // EPTP: WB (6) | 4-level walk ((4-1) << 3 = 0x18)
            vmwrite(kVmcsEptp, (ept_pa & kEptAddrMask) | 0x1Eu);
            vmwrite(kVmcsLinkPtr, 0xFFFFFFFFFFFFFFFFULL);

            // Default 16-bit real-mode guest state
            vmwrite(kVmcsGuestDr7, 0x400u);
            vmwrite(kVmcsGuestRflags, 0x2u);
            vmwrite(kVmcsGuestRip, 0);
            vmwrite(kVmcsGuestRsp, 0x7000u);
            vmwrite(kVmcsGuestEfer, 0);
            vmwrite(kVmcsGuestIntState, 0);
            vmwrite(kVmcsGuestActState, 0);
            vmwrite(kVmcsGuestSysenterCs, 0);
            vmwrite(kVmcsGuestSysenterEsp, 0);
            vmwrite(kVmcsGuestSysenterEip, 0);

            vmwrite(kVmcsGuestCsSel, 0); vmwrite(kVmcsGuestCsBase, 0); vmwrite(kVmcsGuestCsLim, 0xFFFFu); vmwrite(kVmcsGuestCsAr, 0x9Bu);
            vmwrite(kVmcsGuestDsSel, 0); vmwrite(kVmcsGuestDsBase, 0); vmwrite(kVmcsGuestDsLim, 0xFFFFu); vmwrite(kVmcsGuestDsAr, 0x93u);
            vmwrite(kVmcsGuestEsSel, 0); vmwrite(kVmcsGuestEsBase, 0); vmwrite(kVmcsGuestEsLim, 0xFFFFu); vmwrite(kVmcsGuestEsAr, 0x93u);
            vmwrite(kVmcsGuestSsSel, 0); vmwrite(kVmcsGuestSsBase, 0); vmwrite(kVmcsGuestSsLim, 0xFFFFu); vmwrite(kVmcsGuestSsAr, 0x93u);
            vmwrite(kVmcsGuestFsSel, 0); vmwrite(kVmcsGuestFsBase, 0); vmwrite(kVmcsGuestFsLim, 0xFFFFu); vmwrite(kVmcsGuestFsAr, 0x93u);
            vmwrite(kVmcsGuestGsSel, 0); vmwrite(kVmcsGuestGsBase, 0); vmwrite(kVmcsGuestGsLim, 0xFFFFu); vmwrite(kVmcsGuestGsAr, 0x93u);
            vmwrite(kVmcsGuestLdtrSel, 0); vmwrite(kVmcsGuestLdtrBase, 0); vmwrite(kVmcsGuestLdtrLim, 0); vmwrite(kVmcsGuestLdtrAr, 0x10000u);
            vmwrite(kVmcsGuestTrSel, 0); vmwrite(kVmcsGuestTrBase, 0); vmwrite(kVmcsGuestTrLim, 0xFFFFu); vmwrite(kVmcsGuestTrAr, 0x8Bu);
            vmwrite(kVmcsGuestGdtrBase, 0); vmwrite(kVmcsGuestGdtrLim, 0xFFFFu);
            vmwrite(kVmcsGuestIdtrBase, 0); vmwrite(kVmcsGuestIdtrLim, 0xFFFFu);

            vms[i] = Vm{};
            vms[i].used = true;
            vms[i].fpu_pa = fpu_pa;
            vms[i].msrs_pa = msrs_pa;
            vms[i].bitmap_pa = bitmap_pa;
            vms[i].vmcs_pa = vmcs_pa;
            vms[i].ept_root_pa = ept_pa;
            vms[i].identity_pd_pa = identity_pd;
            vms[i].iommu_dom = -1;
            if (identity_pd) (void)map_ept_page(static_cast<int32_t>(i + 1u), kIdentityPdGpa, identity_pd, false);
            set_mode(vms[i], hw::kCr0Et, 0, 0, 0, hw::kEflagsFixed);
            (void)vmclear(vmcs_pa);
            return static_cast<int32_t>(i + 1u);
        }
        return -1;
    }

    static void pass_msr(uint8_t* bitmap, uint32_t msr) {
        const uint32_t at = (msr >= 0xC0000000u ? 0x2000u : 0u) + (msr & 0x1FFFu);
        const uint8_t bit = static_cast<uint8_t>(1u << (at & 7u));
        bitmap[at / 8u] &= static_cast<uint8_t>(~bit);         // RDMSR
        bitmap[2048u + at / 8u] &= static_cast<uint8_t>(~bit); // WRMSR
    }

    uint32_t entry_ctls(uint64_t efer) const {
        return adjust_ctl(kEntryDebug | kEntryLoadPat | kEntryLoadEfer | ((efer & hw::kEferLma) ? kEntryGuest64 : 0u),
                          true_ctls ? kMsrVmxTrueEntryCtls : kMsrVmxEntryCtls);
    }

    void free_ept(uint64_t table, int level) {
        const auto* entries = reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(table));
        for (size_t i = 0; level > 0 && i < 512u; ++i) if (entries[i] & kEptR) free_ept(entries[i] & kEptAddrMask, level - 1);
        free_page(table);
    }

    void destroy_vm(int32_t vm_id) {
        if (vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used) return;
        if (free_page) {
            free_ept(vm.ept_root_pa, 3);
            const uint64_t pas[] = {vm.vmcs_pa, vm.fpu_pa, vm.msrs_pa, vm.bitmap_pa, vm.identity_pd_pa};
            for (const uint64_t pa : pas) if (pa) free_page(pa);
        }
        vm = Vm{};
    }

    bool map_ept_page(int32_t vm_id, uint64_t gpa, uint64_t hpa, bool writable) {
        if (vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms || !alloc_page) return false;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used || !vm.ept_root_pa) return false;
        uint64_t tbl = vm.ept_root_pa;
        for (int level = 3; level >= 1; --level) {
            const uint32_t idx = static_cast<uint32_t>((gpa >> (12 + level * 9)) & 511u);
            auto* entries = reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(tbl));
            if ((entries[idx] & kEptR) == 0ULL) {
                const uint64_t next = alloc_page();
                if (!next) return false;
                memset(reinterpret_cast<void*>(static_cast<uintptr_t>(next)), 0, 4096u);
                entries[idx] = (next & kEptAddrMask) | kEptR | kEptW | kEptX;
            }
            tbl = entries[idx] & kEptAddrMask;
        }
        const uint32_t idx = static_cast<uint32_t>((gpa >> 12) & 511u);
        auto* leaf = reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(tbl));
        leaf[idx] = hpa ? (hpa & kEptAddrMask) | kEptR | (writable ? kEptW : 0ULL) | kEptX | kEptMemWb : 0ULL;
        vm.last_cpu = ~0u;
        return true;
    }

    bool get_regs(int32_t vm_id, abi::VmRegs* out) {
        if (!out || vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return false;
        const Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used || !vmptrld(vm.vmcs_pa)) return false;
        out->rax = vm.regs.rax; out->rbx = vm.regs.rbx; out->rcx = vm.regs.rcx; out->rdx = vm.regs.rdx;
        out->rsi = vm.regs.rsi; out->rdi = vm.regs.rdi; out->rbp = vm.regs.rbp; out->rsp = vmread(kVmcsGuestRsp);
        out->r8  = vm.regs.r8;  out->r9  = vm.regs.r9;  out->r10 = vm.regs.r10; out->r11 = vm.regs.r11;
        out->r12 = vm.regs.r12; out->r13 = vm.regs.r13; out->r14 = vm.regs.r14; out->r15 = vm.regs.r15;
        out->rip = vmread(kVmcsGuestRip);
        out->rflags = guest_rflags(vm);
        out->cr0 = guest_cr0(vm);
        out->cr3 = guest_cr3(vm);
        out->cr4 = guest_cr4(vm);
        out->efer = guest_efer(vm);
        for_segs(*out, [](uint32_t i, abi::VmSeg& seg) {
            seg = {static_cast<uint16_t>(vmread(kVmcsGuestEsSel + i * 2u)), vmx_ar_to_seg(static_cast<uint32_t>(vmread(kVmcsGuestEsAr + i * 2u))),
                   static_cast<uint32_t>(vmread(kVmcsGuestEsLim + i * 2u)), vmread(kVmcsGuestEsBase + i * 2u)};
        });
        out->gdtr = {0, 0, static_cast<uint32_t>(vmread(kVmcsGuestGdtrLim)), vmread(kVmcsGuestGdtrBase)};
        out->idtr = {0, 0, static_cast<uint32_t>(vmread(kVmcsGuestIdtrLim)), vmread(kVmcsGuestIdtrBase)};
        return vmclear(vm.vmcs_pa); // the next CPU may be another one
    }

    // In the order of the VMCS fields
    template <class Regs, class F> static void for_segs(Regs& r, F f) {
        uint32_t i = 0;
        decltype(&r.es) segs[] = {&r.es, &r.cs, &r.ss, &r.ds, &r.fs, &r.gs, &r.ldtr, &r.tr};
        for (auto* seg : segs) f(i++, *seg);
    }

    bool set_regs(int32_t vm_id, const abi::VmRegs& in) {
        if (vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return false;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used || !vmptrld(vm.vmcs_pa)) return false;
        vm.regs.rax = in.rax; vm.regs.rbx = in.rbx; vm.regs.rcx = in.rcx; vm.regs.rdx = in.rdx;
        vm.regs.rsi = in.rsi; vm.regs.rdi = in.rdi; vm.regs.rbp = in.rbp; vmwrite(kVmcsGuestRsp, in.rsp);
        vm.regs.r8  = in.r8;  vm.regs.r9  = in.r9;  vm.regs.r10 = in.r10; vm.regs.r11 = in.r11;
        vm.regs.r12 = in.r12; vm.regs.r13 = in.r13; vm.regs.r14 = in.r14; vm.regs.r15 = in.r15;
        vmwrite(kVmcsGuestRip, in.rip);
        vmwrite(kVmcsGuestIntState, 0);
        for_segs(in, [](uint32_t i, const abi::VmSeg& seg) {
            vmwrite(kVmcsGuestEsSel + i * 2u, seg.selector);
            vmwrite(kVmcsGuestEsBase + i * 2u, seg.base);
            vmwrite(kVmcsGuestEsLim + i * 2u, seg.limit);
            vmwrite(kVmcsGuestEsAr + i * 2u, seg_to_vmx_ar(seg.attrib));
        });
        vmwrite(kVmcsGuestGdtrBase, in.gdtr.base);
        vmwrite(kVmcsGuestGdtrLim, in.gdtr.limit);
        vmwrite(kVmcsGuestIdtrBase, in.idtr.base);
        vmwrite(kVmcsGuestIdtrLim, in.idtr.limit);
        set_mode(vm, in.cr0, in.cr3, in.cr4, in.efer, in.rflags);
        return vmclear(vm.vmcs_pa);
    }

    static uint64_t VmxGuestRegs::* gpr(uint32_t i) { // not RSP
        static constexpr uint64_t VmxGuestRegs::* kRegs[] = {
            &VmxGuestRegs::rax, &VmxGuestRegs::rcx, &VmxGuestRegs::rdx, &VmxGuestRegs::rbx, nullptr, &VmxGuestRegs::rbp, &VmxGuestRegs::rsi, &VmxGuestRegs::rdi,
            &VmxGuestRegs::r8, &VmxGuestRegs::r9, &VmxGuestRegs::r10, &VmxGuestRegs::r11, &VmxGuestRegs::r12, &VmxGuestRegs::r13, &VmxGuestRegs::r14, &VmxGuestRegs::r15};
        return kRegs[i & 15u];
    }
    uint64_t read_gpr(const Vm& vm, uint32_t i) const { return (i & 15u) == 4u ? vmread(kVmcsGuestRsp) : vm.regs.*gpr(i); }
    void write_gpr(Vm& vm, uint32_t i, uint64_t v) {
        if ((i & 15u) == 4u) (void)vmwrite(kVmcsGuestRsp, v);
        else vm.regs.*gpr(i) = v;
    }

    // Moves the guest behind the instruction that caused the exit, which ends the shadow of an STI before it.
    static uint8_t finish_insn() {
        const uint64_t len = vmread(kVmcsExitInstrLen);
        vmwrite(kVmcsGuestRip, vmread(kVmcsGuestRip) + len);
        vmwrite(kVmcsGuestIntState, vmread(kVmcsGuestIntState) & ~kShadow);
        return static_cast<uint8_t>(len);
    }

    bool irq_ready(const Vm& vm) const {
        const bool enabled = vm.vm86_emul ? vm.vif : (vmread(kVmcsGuestRflags) & hw::kEflagsIf) != 0;
        return enabled && (vmread(kVmcsGuestIntState) & kShadow) == 0 && vm.pending == 0;
    }

    // Runs the guest up to an exit for the caller. Host interrupts stay pending until the host enables them.
    bool run(int32_t vm_id, uint32_t cpu, abi::VmRun* io) {
        if (!available || !io || vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return false;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used || !vmptrld(vm.vmcs_pa)) return false;
        TablePtr gdt, idt;
        asm volatile("sgdt %0; sidt %1" : "=m"(gdt), "=m"(idt));
        const bool ok = run_current(vm, cpu, io);
        (void)vmclear(vm.vmcs_pa); // the next CPU may be another one
        restore_tables(gdt, idt);
        return ok;
    }

private:
    struct [[gnu::packed]] TablePtr {
        uint16_t limit;
        uint64_t base;
    };
    // A VM exit sets fixed limits; that of TR cuts off the I/O permission bitmap (SDM 3C, 28.5.2).
    static void restore_tables(const TablePtr& gdt, const TablePtr& idt) {
        asm volatile("lgdt %0; lidt %1" : : "m"(gdt), "m"(idt));
        uint16_t tr = 0;
        asm volatile("str %0" : "=r"(tr));
        reinterpret_cast<volatile uint8_t*>(gdt.base)[(tr & ~7u) + 5u] &= static_cast<uint8_t>(~2u); // LTR takes no busy TSS
        asm volatile("ltr %0" : : "r"(tr) : "memory");
    }

    bool run_current(Vm& vm, uint32_t cpu, abi::VmRun* io) {
        if (io->flags & abi::kVmRunGprs) {
            vm.regs.rax = io->rax; vm.regs.rbx = io->rbx; vm.regs.rcx = io->rcx; vm.regs.rdx = io->rdx;
            vmwrite(kVmcsGuestRip, io->rip);
        }
        if (io->event & abi::kVmEventValid) {
            if (vm.pending != 0 || ((io->event & 0x700u) == 0 && !irq_ready(vm))) return false;
            vm.pending = io->event | (static_cast<uint64_t>(io->event_error) << 32);
        }
        if (vm.last_cpu != cpu) invept_all();
        vm.last_cpu = cpu;
        write_host_state();
        auto* host = reinterpret_cast<VmxMsr*>(static_cast<uintptr_t>(vm.msrs_pa)) + kSwitchedCount;
        for (size_t m = 0; m < kSwitchedCount; ++m) host[m].value = rdmsr(host[m].index);
        const bool window = (io->flags & abi::kVmRunIrqWindow) != 0;
        bool launched = false;
        do {
            uint32_t proc = static_cast<uint32_t>(vmread(kVmcsProcCtls)) & ~(kProcIntrWindow | kProcMovDr);
            if (window && !vm.vm86_emul) proc |= kProcIntrWindow;
            if (!vm.uses_dr) proc |= kProcMovDr;
            vmwrite(kVmcsProcCtls, proc);
            if (vm.pending != 0 && vm.vm86_emul && !reflect(vm)) return false;
            vmwrite(kVmcsEntryIntInfo, vm.pending & kEventMask);
            vmwrite(kVmcsEntryIntError, vm.pending >> 32);
            vm.pending = 0;
            asm volatile("mov %0, %%cr2" : : "r"(vm.cr2));
            if (vm.uses_dr) asm volatile("mov %0, %%dr0; mov %1, %%dr1; mov %2, %%dr2; mov %3, %%dr3" : : "r"(vm.dr[0]), "r"(vm.dr[1]), "r"(vm.dr[2]), "r"(vm.dr[3]));
            const bool ok = hal_vmx_vmenter(&vm.regs, launched ? 1u : 0u);
            asm volatile("mov %%cr2, %0" : "=r"(vm.cr2));
            if (vm.uses_dr) asm volatile("mov %%dr0, %0; mov %%dr1, %1; mov %%dr2, %2; mov %%dr3, %3" : "=r"(vm.dr[0]), "=r"(vm.dr[1]), "=r"(vm.dr[2]), "=r"(vm.dr[3]));
            if (!ok) {
                io->exit = abi::VmExit{};
                io->exit.reason = abi::kVmExitVendor;
                io->exit.vendor_code = ~0ULL;
                io->exit.vendor_info1 = vmread(kVmcsInstrErr);
                break;
            }
            launched = true;
            const uint64_t vectoring = vmread(kVmcsIdtVecInfo);
            if (vectoring & abi::kVmEventValid) {
                vm.pending = (vectoring & kEventMask) | ((vectoring & abi::kVmEventError) ? vmread(kVmcsIdtVecError) << 32 : 0u);
                vmwrite(kVmcsEntryInstrLen, vmread(kVmcsExitInstrLen)); // for software interrupts
            }
        } while (resume_after(vm, &io->exit));
        io->rax = vm.regs.rax; io->rbx = vm.regs.rbx; io->rcx = vm.regs.rcx; io->rdx = vm.regs.rdx;
        io->rip = vmread(kVmcsGuestRip);
        io->rflags = guest_rflags(vm);
        io->exit.irq_ready = irq_ready(vm) ? 1u : 0u;
        return true;
    }

    // Guest-VM86: enters the guest's real-mode handler of the pending event.
    bool reflect(Vm& vm) {
        const uint32_t vector = static_cast<uint32_t>(vm.pending & 0xFFu);
        vm.pending = 0;
        uint16_t ip = 0, cs = 0;
        const uint32_t ss = static_cast<uint32_t>(vmread(kVmcsGuestSsSel)) << 4;
        const uint16_t sp = static_cast<uint16_t>(vmread(kVmcsGuestRsp) - 6u);
        const uint16_t flags = static_cast<uint16_t>((vmread(kVmcsGuestRflags) & 0x0DD5u) | (vm.vif ? 0x200u : 0u) | 2u);
        if (!ept_read_u16(vm, vector * 4u, &ip) || !ept_read_u16(vm, vector * 4u + 2u, &cs) || !ept_write_u16(vm, ss + sp, static_cast<uint16_t>(vmread(kVmcsGuestRip))) ||
            !ept_write_u16(vm, ss + ((sp + 2u) & 0xFFFFu), static_cast<uint16_t>(vmread(kVmcsGuestCsSel))) || !ept_write_u16(vm, ss + ((sp + 4u) & 0xFFFFu), flags)) return false;
        vmwrite(kVmcsGuestRsp, sp);
        vmwrite(kVmcsGuestRip, ip);
        vmwrite(kVmcsGuestCsSel, cs);
        vmwrite(kVmcsGuestCsBase, static_cast<uint64_t>(cs) << 4);
        vm.vif = false;
        return true;
    }

    // Fills in the exit; true if it needs nothing from the caller.
    bool resume_after(Vm& vm, abi::VmExit* out) {
        const uint32_t raw_reason = static_cast<uint32_t>(vmread(kVmcsExitReason) & 0xFFFFu);
        const uint64_t qual = vmread(kVmcsExitQual);
        *out = abi::VmExit{};
        out->vendor_code = raw_reason;
        out->vendor_info1 = qual;
        out->vendor_info2 = vmread(kVmcsGuestPhysAddr);

        // Pre-Westmere VT-x: handle #GP in guest-VM86 real-mode emulation
        if (raw_reason == kExitException && vm.vm86_emul && (vmread(kVmcsExitIntInfo) & 0xFFu) == hw::kVecGp) {
            vm.pending = 0; // at most the INT n emulated here, all others go through reflect()
            const uint32_t ip = static_cast<uint32_t>(vmread(kVmcsGuestRip) & 0xFFFFu);
            const uint32_t cs_base = static_cast<uint32_t>(vmread(kVmcsGuestCsSel) & 0xFFFFu) << 4;
            uint8_t op = 0;
            if (!ept_read_u8(vm, cs_base + ip, &op)) {
                out->reason = abi::kVmExitMmio;
                out->mmio_gpa = cs_base + ip;
                return false;
            }
            if (op == 0xFAu) { vm.vif = false; vmwrite(kVmcsGuestRip, (ip + 1u) & 0xFFFFu); return true; } // CLI
            if (op == 0xFBu) { vm.vif = true;  vmwrite(kVmcsGuestRip, (ip + 1u) & 0xFFFFu); return true; } // STI
            if (op == 0xF4u) { // HLT
                vmwrite(kVmcsGuestRip, (ip + 1u) & 0xFFFFu);
                out->reason = abi::kVmExitHlt;
                out->insn_len = 1;
                return false;
            }
            if (op == 0x9Cu) { // PUSHF
                const uint16_t sp = static_cast<uint16_t>((vmread(kVmcsGuestRsp) - 2u) & 0xFFFFu);
                const uint16_t fl = static_cast<uint16_t>((vmread(kVmcsGuestRflags) & 0x0DD5u) | (vm.vif ? 0x200u : 0u) | 2u);
                const uint32_t ss_base = static_cast<uint32_t>(vmread(kVmcsGuestSsSel) & 0xFFFFu) << 4;
                if (!ept_write_u16(vm, ss_base + sp, fl)) { out->reason = abi::kVmExitMmio; return false; }
                vmwrite(kVmcsGuestRsp, sp);
                vmwrite(kVmcsGuestRip, (ip + 1u) & 0xFFFFu);
                return true;
            }
            if (op == 0x9Du) { // POPF
                const uint16_t sp = static_cast<uint16_t>(vmread(kVmcsGuestRsp) & 0xFFFFu);
                const uint32_t ss_base = static_cast<uint32_t>(vmread(kVmcsGuestSsSel) & 0xFFFFu) << 4;
                uint16_t fl = 0;
                if (!ept_read_u16(vm, ss_base + sp, &fl)) { out->reason = abi::kVmExitMmio; return false; }
                vmwrite(kVmcsGuestRsp, (sp + 2u) & 0xFFFFu);
                vm.vif = (fl & 0x200u) != 0u;
                vmwrite(kVmcsGuestRflags, (static_cast<uint64_t>(fl) & 0x00000CD5ULL) | 0x00020202ULL);
                vmwrite(kVmcsGuestRip, (ip + 1u) & 0xFFFFu);
                return true;
            }
            if (op == 0xCFu) { // IRET
                const uint16_t sp = static_cast<uint16_t>(vmread(kVmcsGuestRsp) & 0xFFFFu);
                const uint32_t ss_base = static_cast<uint32_t>(vmread(kVmcsGuestSsSel) & 0xFFFFu) << 4;
                uint16_t nip = 0, ncs = 0, nfl = 0;
                if (!ept_read_u16(vm, ss_base + sp, &nip) ||
                    !ept_read_u16(vm, ss_base + ((sp + 2u) & 0xFFFFu), &ncs) ||
                    !ept_read_u16(vm, ss_base + ((sp + 4u) & 0xFFFFu), &nfl)) {
                    out->reason = abi::kVmExitMmio;
                    return false;
                }
                vmwrite(kVmcsGuestRsp, (sp + 6u) & 0xFFFFu);
                vmwrite(kVmcsGuestRip, nip);
                vmwrite(kVmcsGuestCsSel, ncs);
                vmwrite(kVmcsGuestCsBase, static_cast<uint64_t>(ncs) << 4);
                vm.vif = (nfl & 0x200u) != 0u;
                vmwrite(kVmcsGuestRflags, (static_cast<uint64_t>(nfl) & 0x00000CD5ULL) | 0x00020202ULL);
                return true;
            }
            if (op == 0xCDu) { // INT imm8
                uint8_t vec = 0;
                if (!ept_read_u8(vm, cs_base + ((ip + 1u) & 0xFFFFu), &vec)) {
                    out->reason = abi::kVmExitMmio;
                    return false;
                }
                vmwrite(kVmcsGuestRip, (ip + 2u) & 0xFFFFu);
                out->reason = abi::kVmExitInt;
                out->mmio_gpa = vec;
                out->insn_len = 2;
                return false;
            }
            out->reason = abi::kVmExitVendor;
            out->vendor_info1 = op;
            out->vendor_info2 = cs_base + ip;
            return false;
        }

        if (vmread(kVmcsExitReason) & (1u << 31)) { // failed VM entry
            out->reason = abi::kVmExitVendor;
            return false;
        }
        switch (raw_reason) {
        case kExitException: {
            const uint32_t info = static_cast<uint32_t>(vmread(kVmcsExitIntInfo)), vector = info & 0xFFu;
            if (vector == hw::kVecMf) { // the CPU itself runs with NE set
                out->reason = abi::kVmExitFpu;
                return false;
            }
            if (vector == hw::kVecNmi) asm volatile("int $2");
            else if (vector == hw::kVecMc) asm volatile("int $18");
            else vm.pending = (info & kEventMask) | ((info & abi::kVmEventError) ? vmread(kVmcsExitIntError) << 32 : 0u);
            return true;
        }
        case kExitExtInt:
        case kExitIntrWindow:
            out->reason = abi::kVmExitIntr;
            return false;
        case kExitTripleFault:
            out->reason = abi::kVmExitShutdown;
            return false;
        case kExitCpuid:
            out->reason = abi::kVmExitCpuid;
            out->insn_len = finish_insn();
            return false;
        case kExitHlt:
            out->reason = abi::kVmExitHlt;
            out->insn_len = finish_insn();
            return false;
        case kExitVmcall:
            out->reason = abi::kVmExitVmmcall;
            out->insn_len = finish_insn();
            return false;
        case kExitInvd: // would drop dirty lines of the host
            (void)finish_insn();
            return true;
        case kExitRdpmc:
            vm.pending = abi::kVmEventFault | abi::kVmEventError | hw::kVecGp;
            return true;
        case kExitCr:
            if (!cr_access(vm, qual)) break;
            (void)finish_insn();
            return true;
        case kExitDr:
            vm.uses_dr = true;
            return true;
        case kExitIo:
            if (qual & (1u << 4)) break; // string instruction
            out->reason = abi::kVmExitIo;
            out->io_size = static_cast<uint8_t>((qual & 7u) + 1u);
            out->io_is_in = static_cast<uint8_t>((qual >> 3) & 1u);
            out->io_port = static_cast<uint32_t>((qual >> 16) & 0xFFFFu);
            out->io_data = static_cast<uint32_t>(vm.regs.rax);
            out->insn_len = finish_insn();
            return false;
        case kExitRdmsr:
        case kExitWrmsr:
            out->reason = abi::kVmExitMsr;
            out->io_is_in = raw_reason == kExitRdmsr ? 1u : 0u;
            out->mmio_gpa = vm.regs.rcx & 0xFFFFFFFFu;
            out->insn_len = finish_insn();
            return false;
        case kExitEpt:
            out->reason = abi::kVmExitMmio;
            out->mmio_gpa = out->vendor_info2;
            out->io_is_in = (qual & 2u) ? 0u : 1u;
            return false;
        default:
            if ((raw_reason >= kExitVmxFirst && raw_reason <= kExitVmxLast) || raw_reason == kExitGetsec || raw_reason == kExitMwaitInsn ||
                raw_reason == kExitMonitorInsn || raw_reason == kExitInvept || raw_reason == kExitInvvpid || raw_reason == kExitXsetbv) {
                vm.pending = abi::kVmEventFault | hw::kVecUd; // CPUID does not report them
                return true;
            }
            break;
        }
        out->reason = abi::kVmExitVendor;
        return false;
    }

    // MOV to CR0 and CR4 that changes a bit VMX operation wants set, and all of CR8
    bool cr_access(Vm& vm, uint64_t qual) {
        const uint32_t cr = static_cast<uint32_t>(qual & 15u), access = static_cast<uint32_t>((qual >> 4) & 3u), reg = static_cast<uint32_t>((qual >> 8) & 15u);
        constexpr uint32_t kTo = 0, kFrom = 1, kLmsw = 3;
        if (access == kFrom && (cr == 8u || cr == 3u)) {
            write_gpr(vm, reg, cr == 8u ? vm.cr8 : guest_cr3(vm));
            return true;
        }
        if (access != kTo && access != kLmsw) return false;
        uint64_t v = read_gpr(vm, reg), cr0 = guest_cr0(vm), cr3 = guest_cr3(vm), cr4 = guest_cr4(vm);
        if (access == kLmsw) cr0 = (cr0 & ~0xEULL) | (qual >> 16 & 15u);
        else if (cr == 8u) {
            vm.cr8 = v & 15u;
            return true;
        } else if (cr == 0u) cr0 = v;
        else if (cr == 3u) cr3 = v & ~(1ULL << 63);
        else if (cr == 4u) cr4 = v;
        else return false;
        const bool was_vm86 = vm.vm86_emul;
        set_mode(vm, cr0, cr3, cr4, guest_efer(vm), guest_rflags(vm));
        if (was_vm86 && !vm.vm86_emul) set_seg_attribs(0x9Bu, 0x93u); // the segments of real mode stay loaded
        return true;
    }
};

} // namespace hal::x86
