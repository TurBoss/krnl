// Intel VT-x (VMX) for 32 and 64-bit hosts, with EPT and Unrestricted Guest where the CPU has them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/vm.h"
#include "hal/hal.h"
#include "hw/x86_regs.h"
#include "x86_shadow.h"
#include "x86_vm86.h"
#include "x86_vmcs.h"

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

struct IntelVmx : Vmcs {
    static constexpr size_t kMaxVms = 8u;
    static constexpr bool   kHost64 = sizeof(uintptr_t) == 8;
    // MSRs of SYSCALL and SWAPGS: switched by the VMCS lists, first the guest's, then the host's
    static constexpr uint32_t kSwitched[] = {hw::kMsrStar, hw::kMsrLstar, hw::kMsrCstar, hw::kMsrSfmask, hw::kMsrKernelGsBase};
    static constexpr size_t   kSwitchedCount = kHost64 ? sizeof(kSwitched) / sizeof(kSwitched[0]) : 0;

    struct [[gnu::packed]] TablePtr {
        uint16_t  limit;
        uintptr_t base;
    };
    static constexpr uint64_t kPatReset = 0x0007040600070406ull;

    struct Vm {
        bool         used = false;
        bool         vm86_emul = false; // Pre-Westmere VT-x: running real-mode via guest VM86
        bool         unpaged = false;   // so is a guest without paging: it runs on an identity map
        bool         vif = false;       // Virtual IF while vm86_emul is active
        uint32_t     kept = 0;          // and kVm86Kept
        uint64_t     vmcs_pa = 0;
        uint64_t     ept_root_pa = 0;      // without EPT only the kernel's map from guest to host pages
        ShadowTables shadow{};             // without EPT: what the CPU runs on
        uint64_t     identity_pd_pa = 0;
        uint64_t     cr3 = 0, efer = 0;    // of the guest, while the CPU has others
        uint64_t     pat = kPatReset;      // of the guest, if the CPU does not switch it
        int32_t      iommu_dom = -1;
        uint64_t     fpu_pa = 0;           // guest FPU state, as in TaskContext
        uint64_t     msrs_pa = 0;          // VmxMsr[2][kSwitchedCount]
        uint64_t     bitmap_pa = 0;        // MSR bitmap
        uint64_t     cr2 = 0, cr8 = 0;
        uint32_t     last_cpu = ~0u;       // it may cache translations of this guest
        bool         uses_dr = false;      // the guest has touched the debug registers
        uint64_t     pending = 0;          // event whose delivery an exit interrupted: info, error code in the upper half
        uintptr_t    dr[4]{};
        VmxGuestRegs regs{};
    };

    bool     available = false;
    bool     ept_available = false;
    bool     unrestricted_guest = false;
    bool     true_ctls = false;
    uint32_t vmcs_rev = 0;
    Vm       vms[kMaxVms]{};

    uintptr_t phys_base = 0; // where the host maps physical memory
    PhysAddr (*alloc_page)() = nullptr;
    void (*free_page)(PhysAddr) = nullptr;

    template <class T> T* at(uint64_t pa) const { return reinterpret_cast<T*>(phys_base + static_cast<uintptr_t>(pa)); }

    static uintptr_t word(uint64_t v) { return static_cast<uintptr_t>(v); } // a 32-bit guest has no upper halves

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

        uintptr_t cr0 = 0, cr4 = 0;
        asm volatile("mov %%cr0, %0; mov %%cr4, %1" : "=r"(cr0), "=r"(cr4));
        cr0 = static_cast<uintptr_t>((cr0 | rdmsr(kMsrVmxCr0Fixed0)) & rdmsr(kMsrVmxCr0Fixed1));
        cr4 = static_cast<uintptr_t>((cr4 | hw::kCr4Vmxe | rdmsr(kMsrVmxCr4Fixed0)) & rdmsr(kMsrVmxCr4Fixed1));
        asm volatile("mov %0, %%cr0; mov %1, %%cr4" : : "r"(cr0), "r"(cr4) : "memory");

        auto* region = at<uint8_t>(vmxon_pa);
        memset(region, 0, 4096u);
        *reinterpret_cast<uint32_t*>(region) = vmcs_rev;
        return vmxon(vmxon_pa);
    }

    void init(uint64_t bsp_vmxon_pa, PhysAddr (*alloc_fn)(), void (*free_fn)(PhysAddr), uintptr_t phys_map = 0) {
        phys_base = phys_map;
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
        if (!ept_available && kHost64) return; // the shadow tables reach 4 GiB of host memory

        available = true;
        if (!init_cpu(bsp_vmxon_pa)) {
            available = false;
            ept_available = false;
            unrestricted_guest = false;
        }
    }

    void write_host_state() {
        uintptr_t cr0 = 0, cr3 = 0, cr4 = 0;
        asm volatile("mov %%cr0, %0; mov %%cr3, %1; mov %%cr4, %2" : "=r"(cr0), "=r"(cr3), "=r"(cr4));
        TablePtr gdtr{}, idtr{};
        asm volatile("sgdt %0; sidt %1" : "=m"(gdtr), "=m"(idtr));
        uint16_t cs = 0, ss = 0, ds = 0, es = 0, fs = 0, gs = 0, tr = 0;
        asm volatile("mov %%cs, %0; mov %%ss, %1; mov %%ds, %2; mov %%es, %3; mov %%fs, %4; mov %%gs, %5; str %6"
                     : "=rm"(cs), "=rm"(ss), "=rm"(ds), "=rm"(es), "=rm"(fs), "=rm"(gs), "=rm"(tr));

        // The base of the TSS from its descriptor, which has 16 bytes in long mode
        uint64_t tr_base = 0;
        const uint16_t tr_idx = static_cast<uint16_t>(tr & ~7u);
        if (tr_idx + (kHost64 ? 15u : 7u) <= gdtr.limit) {
            const auto* desc = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(gdtr.base + tr_idx));
            const uint64_t b0 = static_cast<uint64_t>(desc[2]) | (static_cast<uint64_t>(desc[3]) << 8) |
                                (static_cast<uint64_t>(desc[4]) << 16) | (static_cast<uint64_t>(desc[7]) << 24);
            const uint64_t b1 = kHost64 ? *reinterpret_cast<const uint32_t*>(desc + 8) : 0u;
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
        vmwrite(kVmcsHostFsBase, kHost64 ? rdmsr(hw::kMsrFsBase) : 0u); // a 32-bit kernel runs on flat segments
        vmwrite(kVmcsHostGsBase, kHost64 ? rdmsr(hw::kMsrGsBase) : 0u);
        vmwrite(kVmcsHostTrBase, tr_base);
        vmwrite(kVmcsHostGdtrBase, gdtr.base);
        vmwrite(kVmcsHostIdtrBase, idtr.base);
        vmwrite(kVmcsHostSysenterCs, rdmsr(hw::kMsrSysenterCs));
        vmwrite(kVmcsHostSysenterEsp, rdmsr(hw::kMsrSysenterEsp));
        vmwrite(kVmcsHostSysenterEip, rdmsr(hw::kMsrSysenterEip));
        vmwrite(kVmcsHostEfer, rdmsr(hw::kMsrEfer));
        vmwrite(kVmcsHostPat, rdmsr(hw::kMsrPat));
        vmwrite(kVmcsHostRip, reinterpret_cast<uintptr_t>(&hal_vmx_vmexit_entry));
    }

    const uint64_t* ept_leaf(const Vm& vm, uint64_t gpa) const {
        if (!vm.ept_root_pa || gpa >> 48 != 0) return nullptr;
        uint64_t tbl = vm.ept_root_pa;
        for (int level = 3;; --level) {
            const uint64_t* entry = at<const uint64_t>(tbl) + ((gpa >> (12 + level * 9)) & 511u);
            if ((*entry & kEptR) == 0ULL) return nullptr;
            if (level == 0) return entry;
            tbl = *entry & kEptAddrMask;
        }
    }

    bool ept_translate(const Vm& vm, uint64_t gpa, uint64_t* out_hpa) const {
        const uint64_t* leaf = ept_leaf(vm, gpa);
        if (leaf) *out_hpa = (*leaf & kEptAddrMask) | (gpa & 0xFFFu);
        return leaf != nullptr;
    }

    struct ShadowMemory { // for ShadowTables
        const IntelVmx& vmx;
        const Vm&       vm;
        uint64_t translate(uint64_t gpa) const {
            uint64_t hpa = 0;
            return vmx.ept_translate(vm, gpa, &hpa) ? hpa : 0;
        }
        bool writable(uint64_t gpa) const { return (*vmx.ept_leaf(vm, gpa) & kEptW) != 0; }
        template <class T> T* at(uint64_t hpa) const { return vmx.at<T>(hpa); }
        uint64_t alloc() const { return vmx.alloc_page(); }
        void free(uint64_t hpa) const { vmx.free_page(hpa); }
    };

    void flush_shadow(Vm& vm, bool global) {
        ShadowMemory memory{*this, vm};
        vm.shadow.flush(memory, global);
    }

    struct Vm86Memory { // for Vm86Monitor
        const IntelVmx& vmx;
        const Vm&       vm;
        bool read(uint32_t gpa, uint8_t& v) const {
            uint64_t hpa = 0;
            if (!vmx.ept_translate(vm, gpa, &hpa)) return false;
            v = *vmx.at<const uint8_t>(hpa);
            return true;
        }
        bool write(uint32_t gpa, uint8_t v) const {
            const uint64_t* leaf = vmx.ept_leaf(vm, gpa);
            if (!leaf || !(*leaf & kEptW)) return false;
            vmx.at<uint8_t>(*leaf & kEptAddrMask)[gpa & 0xFFFu] = v;
            return true;
        }
    };
    static uint32_t low(uint32_t field) { return static_cast<uint32_t>(vmread(field) & 0xFFFFu); }
    Vm86Monitor<Vm86Memory> monitor(const Vm& vm, const Vm86Memory& memory) const {
        return {memory, low(kVmcsGuestRip), low(kVmcsGuestCsSel), low(kVmcsGuestSsSel), low(kVmcsGuestRsp), static_cast<uint32_t>(vmread(kVmcsGuestRflags)) & kVm86Flags,
                vm.kept, vm.vif, static_cast<uint32_t>(vm.regs.rax), static_cast<uint32_t>(vm.regs.rdx)};
    }
    static void put_back(Vm& vm, const Vm86Monitor<Vm86Memory>& m) {
        vm.kept = m.kept;
        vm.vif = m.vif;
        vmwrite(kVmcsGuestRip, m.ip);
        vmwrite(kVmcsGuestCsSel, m.cs);
        vmwrite(kVmcsGuestCsBase, m.cs << 4);
        vmwrite(kVmcsGuestRsp, m.sp);
        vmwrite(kVmcsGuestRflags, m.flags | hw::kEflagsVm | hw::kEflagsIf | hw::kEflagsFixed);
    }

    // The registers as the guest sees them
    uint64_t guest_cr0(const Vm&) const {
        const uint64_t mask = vmread(kVmcsCr0Mask);
        return (vmread(kVmcsGuestCr0) & ~mask) | (vmread(kVmcsCr0Shadow) & mask);
    }
    uint64_t guest_cr3(const Vm& vm) const { return vm.unpaged || vm.shadow.root ? vm.cr3 : vmread(kVmcsGuestCr3); }
    uint64_t guest_cr4(const Vm&) const {
        const uint64_t mask = vmread(kVmcsCr4Mask);
        return (vmread(kVmcsGuestCr4) & ~mask) | (vmread(kVmcsCr4Shadow) & mask);
    }
    uint64_t guest_efer(const Vm& vm) const { return vm.unpaged || vm.shadow.root ? vm.efer : vmread(kVmcsGuestEfer); }
    uint64_t guest_rflags(const Vm& vm) const {
        const uint64_t v = vmread(kVmcsGuestRflags);
        return vm.vm86_emul ? (v & ~(hw::kEflagsIf | hw::kEflagsVm)) | (vm.vif ? hw::kEflagsIf : 0u) | vm.kept : v;
    }

    // Puts the guest into the mode of these registers. Without unrestricted guest the CPU keeps PE and PG set: real mode
    // is VM86 mode then, and without paging the guest runs on an identity map. Without EPT the CPU pages by the shadow tables.
    void set_mode(Vm& vm, uint64_t cr0, uint64_t cr3, uint64_t cr4, uint64_t efer, uint64_t rflags) {
        const uint64_t f0 = rdmsr(kMsrVmxCr0Fixed0), f4 = rdmsr(kMsrVmxCr4Fixed0);
        constexpr uint64_t kModeBits = hw::kCr0Pe | hw::kCr0Pg;
        constexpr uint64_t kPagingCr4 = hw::kCr4Pse | hw::kCr4Pae | hw::kCr4Pge;
        const bool paged = (cr0 & hw::kCr0Pg) != 0, shadowed = vm.shadow.root != 0;
        if (shadowed) {
            const bool same = ((cr0 ^ guest_cr0(vm)) & (hw::kCr0Pg | hw::kCr0Wp)) == 0 && ((cr4 ^ guest_cr4(vm)) & kPagingCr4) == 0;
            if (!same || cr3 != vm.cr3) flush_shadow(vm, !same);
        }
        if (!kHost64) efer &= ~hw::kEferLme;
        vm.vm86_emul = !unrestricted_guest && (cr0 & hw::kCr0Pe) == 0;
        vm.unpaged = !unrestricted_guest && !paged;
        vm.cr3 = cr3;
        efer = paged && (efer & hw::kEferLme) ? efer | hw::kEferLma : efer & ~hw::kEferLma;
        vm.efer = efer;

        const uint64_t mask = unrestricted_guest ? f0 & ~kModeBits : f0 | kModeBits | (shadowed ? hw::kCr0Wp : 0u);
        vmwrite(kVmcsCr0Mask, mask);
        vmwrite(kVmcsCr0Shadow, cr0);
        vmwrite(kVmcsGuestCr0, (cr0 | mask) & rdmsr(kMsrVmxCr0Fixed1));
        vmwrite(kVmcsCr4Mask, vm.unpaged ? ~0ULL : shadowed ? f4 | kPagingCr4 : f4);
        vmwrite(kVmcsCr4Shadow, cr4);
        if (shadowed) {
            cr4 &= ~(kPagingCr4 | hw::kCr4Pcide);
        } else if (vm.unpaged) {
            cr4 = (cr4 & ~(hw::kCr4Pae | hw::kCr4Pcide | hw::kCr4Smep | hw::kCr4Smap)) | hw::kCr4Pse;
            efer &= ~hw::kEferLme;
        }
        vmwrite(kVmcsGuestCr4, (cr4 | f4) & rdmsr(kMsrVmxCr4Fixed1));
        vmwrite(kVmcsGuestCr3, shadowed ? vm.shadow.root : vm.unpaged ? kIdentityPdGpa : cr3);
        vmwrite(kVmcsGuestEfer, efer);
        vmwrite(kVmcsEntryCtls, entry_ctls(efer));
        const uint32_t proc = static_cast<uint32_t>(vmread(kVmcsProcCtls)) & ~kProcCr3;
        vmwrite(kVmcsProcCtls, adjust_ctl(proc | (vm.unpaged || shadowed ? kProcCr3 : 0u), true_ctls ? kMsrVmxTrueProcCtls : kMsrVmxProcCtls));
        if (!shadowed && paged && (cr4 & hw::kCr4Pae) && !(efer & hw::kEferLma)) load_pdptes(vm, cr3);

        vmwrite(kVmcsExcBitmap, kExcBitmap | (shadowed ? 1u << hw::kVecPf : 0u) | (vm.vm86_emul ? 1u << hw::kVecGp : 0u) | (cr0 & hw::kCr0Ne ? 0u : 1u << hw::kVecMf));
        if (!vm.vm86_emul) {
            vmwrite(kVmcsGuestRflags, (rflags & ~hw::kEflagsVm) | hw::kEflagsFixed);
            return;
        }
        vm.vif = (rflags & hw::kEflagsIf) != 0;
        vm.kept = static_cast<uint32_t>(rflags) & kVm86Kept;
        vmwrite(kVmcsGuestRflags, (rflags & kVm86Flags) | hw::kEflagsVm | hw::kEflagsIf | hw::kEflagsFixed); // IOPL 0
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
            vmwrite(kVmcsGuestPdpte0 + i * 2u, ok ? *at<const uint64_t>(pa) : 0u);
        }
    }

    int32_t create_vm() {
        if (!available || !alloc_page) return -1;
        for (size_t i = 0; i < kMaxVms; ++i) {
            if (vms[i].used) continue;
            const uint64_t vmcs_pa = alloc_page();
            const uint64_t ept_pa = alloc_page();
            const uint64_t fpu_pa = alloc_page(), msrs_pa = alloc_page(), bitmap_pa = alloc_page();
            const uint64_t shadow_pd = ept_available ? 0ULL : alloc_page(), identity_pd = unrestricted_guest || !ept_available ? 0ULL : alloc_page();
            auto discard = [&] {
                const uint64_t pas[] = {vmcs_pa, ept_pa, fpu_pa, msrs_pa, bitmap_pa, shadow_pd, identity_pd};
                for (const uint64_t pa : pas) if (pa && free_page) free_page(pa);
                return -1;
            };
            if (!vmcs_pa || !ept_pa || !fpu_pa || !msrs_pa || !bitmap_pa || (ept_available ? !unrestricted_guest && !identity_pd : !shadow_pd)) return discard();
            memset(at<void>(vmcs_pa), 0, 4096u);
            memset(at<void>(ept_pa), 0, 4096u);
            if (shadow_pd) memset(at<void>(shadow_pd), 0, 4096u);
            if (identity_pd) {
                auto* pd = at<uint32_t>(identity_pd);
                for (uint32_t e = 0; e < 1024u; ++e) pd[e] = e << 22 | 0xE7u; // 4 MiB page: present, writable, user, accessed, dirty
            }
            *at<uint32_t>(vmcs_pa) = vmcs_rev;

            auto* bitmap = at<uint8_t>(bitmap_pa);
            memset(bitmap, 0xFF, 4096u);
            auto* msrs = at<VmxMsr>(msrs_pa);
            for (size_t m = 0; m < kSwitchedCount; ++m) {
                pass_msr(bitmap, kSwitched[m]);
                msrs[m] = {kSwitched[m], 0, 0};
                msrs[kSwitchedCount + m] = {kSwitched[m], 0, 0};
            }
            const uint32_t passed[] = {hw::kMsrSysenterCs, hw::kMsrSysenterEsp, hw::kMsrSysenterEip, hw::kMsrFsBase, hw::kMsrGsBase};
            for (const uint32_t msr : passed) pass_msr(bitmap, msr);

            if (!vmclear(vmcs_pa) || !vmptrld(vmcs_pa)) return discard();

            const uint32_t pin = adjust_ctl(kPinIntr | kPinNmi, true_ctls ? kMsrVmxTruePinCtls : kMsrVmxPinCtls);
            const uint32_t proc = adjust_ctl(kProcHlt | kProcMwait | kProcRdpmc | kProcCr8 | kProcMovDr | kProcIo | kProcMsrBitmap | kProcMonitor | kProcSecondary | (ept_available ? 0u : kProcInvlpg),
                                             true_ctls ? kMsrVmxTrueProcCtls : kMsrVmxProcCtls);
            const uint32_t proc2 = !(proc & kProcSecondary) ? 0u : adjust_ctl((ept_available ? kProc2Ept : 0u) | (unrestricted_guest ? kProc2Unrestricted : 0u), kMsrVmxProcCtls2);
            const uint32_t exitc = adjust_ctl(kExitDebug | (kHost64 ? kExitHost64 : 0u) | kExitSavePat | kExitLoadPat | kExitSaveEfer | kExitLoadEfer,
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
            vmwrite(kVmcsGuestPat, kPatReset);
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
            vms[i].shadow.root = shadow_pd;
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
        const auto* entries = at<const uint64_t>(table);
        for (size_t i = 0; level > 0 && i < 512u; ++i) if (entries[i] & kEptR) free_ept(entries[i] & kEptAddrMask, level - 1);
        free_page(table);
    }

    void destroy_vm(int32_t vm_id) {
        if (vm_id < 1 || static_cast<size_t>(vm_id) > kMaxVms) return;
        Vm& vm = vms[static_cast<size_t>(vm_id - 1)];
        if (!vm.used) return;
        if (free_page) {
            flush_shadow(vm, true);
            free_ept(vm.ept_root_pa, 3);
            const uint64_t pas[] = {vm.vmcs_pa, vm.fpu_pa, vm.msrs_pa, vm.bitmap_pa, vm.identity_pd_pa, vm.shadow.root};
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
            auto* entries = at<uint64_t>(tbl);
            if ((entries[idx] & kEptR) == 0ULL) {
                const uint64_t next = alloc_page();
                if (!next) return false;
                memset(at<void>(next), 0, 4096u);
                entries[idx] = (next & kEptAddrMask) | kEptR | kEptW | kEptX;
            }
            tbl = entries[idx] & kEptAddrMask;
        }
        const uint32_t idx = static_cast<uint32_t>((gpa >> 12) & 511u);
        auto* leaf = at<uint64_t>(tbl);
        if (leaf[idx] != 0) flush_shadow(vm, true);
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
        vm.regs.rax = word(in.rax); vm.regs.rbx = word(in.rbx); vm.regs.rcx = word(in.rcx); vm.regs.rdx = word(in.rdx);
        vm.regs.rsi = word(in.rsi); vm.regs.rdi = word(in.rdi); vm.regs.rbp = word(in.rbp); vmwrite(kVmcsGuestRsp, in.rsp);
        vm.regs.r8  = word(in.r8);  vm.regs.r9  = word(in.r9);  vm.regs.r10 = word(in.r10); vm.regs.r11 = word(in.r11);
        vm.regs.r12 = word(in.r12); vm.regs.r13 = word(in.r13); vm.regs.r14 = word(in.r14); vm.regs.r15 = word(in.r15);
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
            vm.regs.rax = word(io->rax); vm.regs.rbx = word(io->rbx); vm.regs.rcx = word(io->rcx); vm.regs.rdx = word(io->rdx);
            vmwrite(kVmcsGuestRip, io->rip);
        }
        if (io->event & abi::kVmEventValid) {
            if (vm.pending != 0 || ((io->event & 0x700u) == 0 && !irq_ready(vm))) return false;
            vm.pending = io->event | (static_cast<uint64_t>(io->event_error) << 32);
        }
        if (vm.last_cpu != cpu && ept_available) invept_all();
        vm.last_cpu = cpu;
        write_host_state();
        auto* host = at<VmxMsr>(vm.msrs_pa) + kSwitchedCount;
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
            asm volatile("mov %0, %%cr2" : : "r"(word(vm.cr2)));
            if (vm.uses_dr) asm volatile("mov %0, %%dr0; mov %1, %%dr1; mov %2, %%dr2; mov %3, %%dr3" : : "r"(vm.dr[0]), "r"(vm.dr[1]), "r"(vm.dr[2]), "r"(vm.dr[3]));
            const bool ok = hal_vmx_vmenter(&vm.regs, launched ? 1u : 0u);
            vm.cr2 = read_cr2();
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

    static uintptr_t read_cr2() {
        uintptr_t v = 0;
        asm volatile("mov %%cr2, %0" : "=r"(v));
        return v;
    }

    // Raises a page fault; one during the delivery of another becomes a double fault, then a triple fault (SDM 3A, 6.15).
    static bool raise_page_fault(Vm& vm, uint64_t va, uint32_t error) {
        constexpr uint32_t kFault = static_cast<uint32_t>(abi::kVmEventFault);
        const uint32_t during = static_cast<uint32_t>(vm.pending) & ~abi::kVmEventError;
        if (during == (kFault | hw::kVecDf)) return false;
        const bool twice = during == (kFault | hw::kVecPf);
        vm.cr2 = va;
        vm.pending = abi::kVmEventFault | abi::kVmEventError | (twice ? hw::kVecDf : hw::kVecPf) | static_cast<uint64_t>(twice ? 0u : error) << 32;
        return true;
    }

    // A page fault on the shadow tables; true if it needs nothing from the caller
    bool page_fault(Vm& vm, uint32_t va, uint32_t code, abi::VmExit* out) {
        ShadowMemory memory{*this, vm};
        const GuestPaging paging{guest_cr0(vm), vm.cr3, guest_cr4(vm)};
        const uint32_t access = code & (ShadowTables::kWrite | ShadowTables::kUser);
        uint32_t error = 0;
        uint64_t gpa = 0;
        ShadowTables::Fill fill = vm.shadow.fill(memory, paging, va, access, error, gpa);
        if (fill == ShadowTables::Fill::kNoMemory) {
            flush_shadow(vm, true);
            fill = vm.shadow.fill(memory, paging, va, access, error, gpa);
        }
        switch (fill) {
        case ShadowTables::Fill::kDone:
            return true;
        case ShadowTables::Fill::kGuestFault:
            if (raise_page_fault(vm, va, error)) return true;
            out->reason = abi::kVmExitShutdown;
            return false;
        case ShadowTables::Fill::kMmio:
            out->reason = abi::kVmExitMmio;
            out->mmio_gpa = gpa;
            out->io_is_in = access & ShadowTables::kWrite ? 0u : 1u;
            return false;
        case ShadowTables::Fill::kNoMemory:
            break;
        }
        out->reason = abi::kVmExitVendor;
        return false;
    }

    // MSRs that the CPU has in the VMCS or switches by itself, on one without the controls for that
    bool msr_access(Vm& vm, bool read) {
        const uint32_t msr = static_cast<uint32_t>(vm.regs.rcx);
        const uint32_t field = msr == hw::kMsrSysenterCs ? kVmcsGuestSysenterCs : msr == hw::kMsrSysenterEsp ? kVmcsGuestSysenterEsp : msr == hw::kMsrSysenterEip ? kVmcsGuestSysenterEip : 0u;
        if (field == 0 && msr != hw::kMsrPat) return false;
        const uint64_t in = (vm.regs.rax & 0xFFFFFFFFu) | vm.regs.rdx << 32;
        if (read) {
            const uint64_t v = field ? vmread(field) : vm.pat;
            vm.regs.rax = v & 0xFFFFFFFFu;
            vm.regs.rdx = v >> 32;
        } else if (field) vmwrite(field, in);
        else vm.pat = in;
        return true;
    }

    // Guest-VM86: enters the guest's real-mode handler of the pending event.
    bool reflect(Vm& vm) {
        const Vm86Memory memory{*this, vm};
        auto m = monitor(vm, memory);
        if (!m.interrupt(static_cast<uint32_t>(vm.pending & 0xFFu))) return false;
        vm.pending = 0;
        put_back(vm, m);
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
            const Vm86Memory memory{*this, vm};
            auto m = monitor(vm, memory);
            const bool done = m.emulate(out);
            put_back(vm, m);
            return done;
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
            if (vector == hw::kVecPf) return page_fault(vm, static_cast<uint32_t>(qual), static_cast<uint32_t>(vmread(kVmcsExitIntError)), out);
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
        case kExitInvlpg: {
            ShadowMemory memory{*this, vm};
            vm.shadow.invalidate(memory, static_cast<uint32_t>(qual));
            (void)finish_insn();
            return true;
        }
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
            if (msr_access(vm, raw_reason == kExitRdmsr)) {
                (void)finish_insn();
                return true;
            }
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
        if (cr == 3u && vm.shadow.root) {
            vm.cr3 = cr3;
            flush_shadow(vm, false);
            return true;
        }
        const bool was_vm86 = vm.vm86_emul;
        set_mode(vm, cr0, cr3, cr4, guest_efer(vm), guest_rflags(vm));
        if (was_vm86 && !vm.vm86_emul) set_seg_attribs(0x9Bu, 0x93u); // the segments of real mode stay loaded
        return true;
    }
};

} // namespace hal::x86
