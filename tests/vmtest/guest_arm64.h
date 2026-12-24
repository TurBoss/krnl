// Self-test of the VM interface on AArch64: a kernel in EL1 that calls, uses a device, takes interrupts and spins
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

constexpr uint32_t kGuestCap = abi::kVmCapNative;
constexpr uint64_t kGuestBase = 0x40000000;
constexpr uint64_t kDevice = 0x10000000; // nothing is mapped there
constexpr uint64_t kRom = 0x48000000;    // the guest's memory once more, read-only
constexpr uint64_t kActlr = 0x5A17;      // what the guest reads from ACTLR_EL1, which traps

// x7 of the guest's calls: 1 = put the character x0, 2 = an interrupt came (x0 = ISR_EL1, x1 = CNTV_CTL_EL0),
// 3 = done with x0. The image begins with the vectors of the guest.
asm(R"(
    .pushsection .rodata
    .balign 2048
    .global vm_guest_start
    .global vm_guest_data
    .global vm_guest_end
vm_guest_start:
    b 0f
    .org vm_guest_start + 0x280
    mrs x0, isr_el1
    mrs x1, cntv_ctl_el0
    msr cntv_ctl_el0, xzr
    add x21, x21, #1
    mov x7, #2
    hvc #0
    eret
0:  adr x19, 3f
1:  ldrb w0, [x19], #1
    cbz w0, 2f
    mov x7, #1
    hvc #0
    b 1b
2:  adr x20, vm_guest_data
    mrs x0, cntvct_el0
    str x0, [x20, #24]
    mov x1, #0xBABE
    movk x1, #0xCAFE, lsl #16
    str w1, [x20]
    mov x3, #0x10000000
    str w1, [x3]
    ldrsb x4, [x3, #4]
    str x4, [x20, #8]
    ldrsh w5, [x3, #8]
    str x5, [x20, #16]
    str x5, [x3, #16]
    mov x8, #0x48000000
    add x8, x8, #(vm_guest_data - vm_guest_start)
    ldr w9, [x8]
    str x9, [x20, #40]
    str w9, [x8, #4]
    mrs x6, id_aa64pfr0_el1
    str x6, [x20, #32]
    mrs x6, actlr_el1
    str x6, [x20, #48]
    adr x0, vm_guest_start
    msr vbar_el1, x0
    mov x21, #0
    msr daifclr, #2
    wfi
    mrs x0, cntfrq_el0
    lsr x0, x0, #9
    mrs x1, cntvct_el0
    add x0, x0, x1
    msr cntv_cval_el0, x0
    mov x0, #1
    msr cntv_ctl_el0, x0
4:  cmp x21, #2
    b.ne 4b
    mov x0, #0x1337
    mov x7, #3
    smc #0
5:  b 5b
3:  .asciz "Hi from VM!\n"
    .balign 8
vm_guest_data:
    .quad 0, 0, 0, 0, 0, 0, 0
vm_guest_end:
    .popsection
)");
extern "C" const uint8_t vm_guest_start[], vm_guest_data[], vm_guest_end[];

inline uint64_t virtual_count() {
    uint64_t count;
    asm volatile("mrs %0, cntvct_el0" : "=r"(count));
    return count;
}

inline bool run_guest(abi::IoRing& ring, int32_t vm_fd, uint8_t* guest_mem, uint32_t shm_id) {
    static constexpr char kMsg[] = "Hi from VM!\n";
    static constexpr uint64_t kEcSmc = 0x17, kIssRegister = 0x3FFC1E, kIssActlr = 0x320400; // ESR_EL2 of the exits
    // ID_AA64PFR0_EL1 comes from the kernel: EL0 and EL1 in AArch64, and nothing of EL2, EL3, GIC, RAS, SVE, SEL2, MPAM, AMU and RME
    static constexpr uint64_t kPfr0El1 = 0xF0, kPfr0El1Aarch64 = 0x10, kPfr0El0 = 0xF, kPfr0Hidden = 0x00F0'FFFF'FF00'FF00;
    const uint64_t data_at = static_cast<uint64_t>(vm_guest_data - vm_guest_start);
    memcpy(guest_mem, vm_guest_start, static_cast<size_t>(vm_guest_end - vm_guest_start));
    abi::VmMapReq rom{};
    rom.gpa = kRom;
    rom.shm_id = shm_id;
    if (vm_op(ring, vm_fd, abi::kVmMapMem, &rom) != 0) {
        printf("[vmtest] kVmMapMem failed for read-only memory\n");
        return false;
    }
    uint64_t second;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(second));
    const uint64_t began = virtual_count();
    abi::VmRegs regs{};
    regs.pc = kGuestBase;
    regs.pstate = 0x3c5;        // EL1h, interrupts masked
    regs.sctlr_el1 = 0x30d00800; // RES1: no MMU
    regs.cntvoff = began;
    if (vm_op(ring, vm_fd, abi::kVmSetRegs, &regs) != 0) {
        printf("[vmtest] kVmSetRegs failed\n");
        return false;
    }

    char serial_out[64]{};
    size_t serial_len = 0;
    static constexpr struct {
        uint64_t gpa;
        uint32_t size;
    } kStores[] = {{kDevice, 4}, {kDevice + 16, 8}, {kRom + 4, 4}}; // the last one at data_at
    constexpr uint32_t kStoreCount = sizeof(kStores) / sizeof(kStores[0]);
    uint64_t stored[kStoreCount]{}, isr[2]{}, timer_ctl[2]{}, result = 0, msr_iss = 0;
    uint32_t stores = 0, exits = 0, interrupts = 0, timer_exits = 0;
    bool waited = false, done = false, limited = false, by_smc = false;
    abi::VmRun run{};
    for (uint32_t step = 0; step < 256u && !limited; ++step) {
        const abi::VmExit& ex = run.exit;
        if (vm_op(ring, vm_fd, abi::kVmRun, &run) != 0) {
            printf("[vmtest] kVmRun failed at step %u\n", step);
            return false;
        }
        ++exits;
        run.flags = 0;
        if (ex.reason == abi::kVmExitVmmcall && run.x[7] == 1 && serial_len + 1u < sizeof(serial_out)) {
            serial_out[serial_len++] = static_cast<char>(run.x[0]);
        } else if (ex.reason == abi::kVmExitVmmcall && run.x[7] == 2 && interrupts < 2) {
            isr[interrupts] = run.x[0], timer_ctl[interrupts++] = run.x[1];
            run.flags = abi::kVmRunIrqs;
            run.irq_set = 0, run.irq_clear = abi::kVmIrqIrq;
        } else if (ex.reason == abi::kVmExitVmmcall && run.x[7] == 3) {
            result = run.x[0];
            by_smc = ex.esr >> 26 == kEcSmc;
            done = true;
            run.limit_us = 20'000; // it spins now
        } else if (ex.reason == abi::kVmExitMmio && ex.mmio_size && ex.mmio_write && stores < kStoreCount) {
            const uint64_t gpa = kStores[stores].gpa + (stores + 1 == kStoreCount ? data_at : 0);
            if (ex.mmio_gpa == gpa && ex.mmio_size == kStores[stores].size) stored[stores] = ex.mmio_data;
            ++stores;
            run.flags = abi::kVmRunMmio;
        } else if (ex.reason == abi::kVmExitMmio && ex.mmio_size) {
            run.load = ex.mmio_gpa == kDevice + 4 && ex.mmio_size == 1 ? 0x80 : ex.mmio_gpa == kDevice + 8 && ex.mmio_size == 2 ? 0x8765 : 0;
            run.flags = abi::kVmRunMmio;
        } else if (ex.reason == abi::kVmExitMsr && !ex.mmio_write) {
            msr_iss = ex.esr & kIssRegister;
            run.load = kActlr;
            run.flags = abi::kVmRunMmio;
        } else if (ex.reason == abi::kVmExitHlt) {
            waited = true;
            run.flags = abi::kVmRunIrqs;
            run.irq_set = abi::kVmIrqIrq, run.irq_clear = 0;
        } else if (ex.reason == abi::kVmExitIntr) {
            limited = done;
            if (run.timer_fired) {
                ++timer_exits;
                run.flags = abi::kVmRunIrqs;
                run.irq_set = abi::kVmIrqIrq, run.irq_clear = 0;
            }
        } else {
            printf("[vmtest] unexpected exit reason=%u esr=0x%llx far=0x%llx hpfar=0x%llx pc=0x%llx\n", ex.reason,
                   static_cast<unsigned long long>(ex.esr), static_cast<unsigned long long>(ex.far),
                   static_cast<unsigned long long>(ex.hpfar), static_cast<unsigned long long>(run.pc));
            return false;
        }
    }

    const uint64_t ended = virtual_count();
    uint64_t data[7];
    memcpy(data, guest_mem + data_at, sizeof(data));
    printf("[vmtest] exits=%u waited=%u limited=%u by_smc=%u timer_exits=%u result=0x%llx isr=0x%llx,0x%llx timer=0x%llx,0x%llx "
           "magic=0x%llx,0x%llx loads=0x%llx,0x%llx id=0x%llx actlr=0x%llx stores=0x%llx,0x%llx,0x%llx serial=\"%s\"\n", exits, waited, limited, by_smc, timer_exits,
           static_cast<unsigned long long>(result), static_cast<unsigned long long>(isr[0]), static_cast<unsigned long long>(isr[1]),
           static_cast<unsigned long long>(timer_ctl[0]), static_cast<unsigned long long>(timer_ctl[1]),
           static_cast<unsigned long long>(data[0]), static_cast<unsigned long long>(data[5]),
           static_cast<unsigned long long>(data[1]), static_cast<unsigned long long>(data[2]),
           static_cast<unsigned long long>(data[4]), static_cast<unsigned long long>(data[6]), static_cast<unsigned long long>(stored[0]),
           static_cast<unsigned long long>(stored[1]), static_cast<unsigned long long>(stored[2]), serial_out);
    // The guest's count began at 0, and the host's own went on
    const bool counts = data[3] < 10 * second && ended >= began && ended - began < 100 * second;
    if (!counts)
        printf("[vmtest] counts: guest=0x%llx host=0x%llx,0x%llx\n", static_cast<unsigned long long>(data[3]),
               static_cast<unsigned long long>(began), static_cast<unsigned long long>(ended));
    return waited && limited && by_smc && timer_exits && result == 0x1337 && isr[0] == 0x80 && isr[1] == 0x80 && timer_ctl[0] == 0 &&
           timer_ctl[1] == 5 && counts && data[0] == 0xCAFEBABE && data[1] == ~0x7Full && data[2] == 0xFFFF8765 &&
           (data[4] & kPfr0El1) == kPfr0El1Aarch64 && (data[4] & kPfr0El0) && !(data[4] & kPfr0Hidden) && data[6] == kActlr && msr_iss == kIssActlr && stored[0] == 0xCAFEBABE && stored[1] == 0xFFFF8765 &&
           data[5] == 0xCAFEBABE && stored[2] == 0xCAFEBABE &&
           strcmp(serial_out, kMsg) == 0;
}
