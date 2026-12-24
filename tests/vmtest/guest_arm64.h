// Self-test of the VM interface on AArch64: guests in EL1 without and with the interrupt controller of the kernel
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

// The guest of a VM with the kernel's interrupt controller, a GICv2 or GICv3 (x0 = 2 or 3): it takes SGI 1 that it sends
// to itself, the interrupt of its timer (27) out of WFI and the shared interrupt 33, which it lets the caller lower
// (x7 = 5) before it ends it. x7 = 4: it waits for 33 now, 3: done.
asm(R"(
    .pushsection .rodata
    .balign 2048
    .global vm_gic_start
    .global vm_gic_data
    .global vm_gic_end
vm_gic_start:
    b 0f
    .org vm_gic_start + 0x280
    cmp x28, #3
    b.eq 1f
    ldr w0, [x10, #0xC]              // GICC_IAR
    b 2f
1:  mrs x0, s3_0_c12_c12_0           // ICC_IAR1_EL1
2:  and w1, w0, #0x3ff
    str w1, [x20, x21, lsl #2]
    add x21, x21, #1
    cmp w1, #27
    b.ne 3f
    msr cntv_ctl_el0, xzr
3:  cmp w1, #33
    b.ne 4f
    mov x7, #5
    hvc #0
4:  cmp x28, #3
    b.eq 5f
    str w0, [x10, #0x10]             // GICC_EOIR
    eret
5:  msr s3_0_c12_c12_1, x0           // ICC_EOIR1_EL1
    eret
0:  mov x28, x0
    adr x20, vm_gic_data
    adr x0, vm_gic_start
    msr vbar_el1, x0
    mov x21, #0
    mov x9, #0x08000000              // the distributor
    mov x10, #0x08010000             // the CPU interface of a GICv2
    mov w2, #0x0002
    movk w2, #0x0800, lsl #16        // SGI 1 and interrupt 27
    mov w3, #2                       // interrupt 33
    cmp x28, #3
    b.eq 6f
    mov w4, #1
    str w4, [x9]                     // GICD_CTLR
    str w2, [x9, #0x100]             // GICD_ISENABLER
    str w3, [x9, #0x104]
    strb w4, [x9, #0x821]            // GICD_ITARGETSR of 33
    mov w5, #0xF0
    str w5, [x10, #4]                // GICC_PMR
    str w4, [x10]                    // GICC_CTLR
    mov w5, #0x0001
    movk w5, #0x0200, lsl #16
    msr daifclr, #2
    str w5, [x9, #0xF00]             // GICD_SGIR: SGI 1 to this CPU
    b 7f
6:  mrs x4, s3_0_c12_c12_5           // ICC_SRE_EL1
    str x4, [x20, #24]
    mov w4, #2
    str w4, [x9]                     // GICD_CTLR: group 1
    add x11, x9, #0xB0000            // the frame of the private interrupts in the first redistributor
    mov w5, #-1
    str w5, [x11, #0x80]             // GICR_IGROUPR0
    str w2, [x11, #0x100]            // GICR_ISENABLER0
    str w3, [x9, #0x84]              // GICD_IGROUPR
    str w3, [x9, #0x104]
    add x12, x9, #0x6000
    str xzr, [x12, #0x108]           // GICD_IROUTER of 33: the first CPU
    mov x5, #0xF0
    msr s3_0_c4_c6_0, x5             // ICC_PMR_EL1
    mov x5, #1
    msr s3_0_c12_c12_7, x5           // ICC_IGRPEN1_EL1
    isb
    movk x5, #0x0100, lsl #16
    msr daifclr, #2
    msr s3_0_c12_c11_5, x5           // ICC_SGI1R_EL1: SGI 1 to the first CPU
7:  cmp x21, #1
    b.ne 7b
    mrs x2, cntfrq_el0
    lsr x2, x2, #6
    mrs x3, cntvct_el0
    add x2, x2, x3
    msr cntv_cval_el0, x2
    mov x4, #1
    msr cntv_ctl_el0, x4
    msr daifset, #2                  // an interrupt before WFI is seen, as it wakes WFI masked too
8:  cmp x21, #2
    b.eq 11f
    wfi
    msr daifclr, #2
    msr daifset, #2
    b 8b
11: mrs x4, cntvct_el0
    sub x4, x4, x3
    str x4, [x20, #16]
    mov x7, #4
    hvc #0
9:  cmp x21, #3
    b.eq 12f
    wfi
    msr daifclr, #2
    msr daifset, #2
    b 9b
12: mrs x6, id_aa64pfr0_el1
    str x6, [x20, #32]
    mov x7, #3
    hvc #0
10: wfi
    b 10b
    .balign 8
vm_gic_data:
    .quad 0, 0, 0, 0, 0
vm_gic_end:
    .popsection
)");
extern "C" const uint8_t vm_gic_start[], vm_gic_data[], vm_gic_end[];

inline uint64_t virtual_count() {
    uint64_t count;
    asm volatile("mrs %0, cntvct_el0" : "=r"(count));
    return count;
}

// A VM of its own with the controller of the kernel: no exit for WFI, the timer or what the guest does with its controller
inline bool run_gic_guest(abi::IoRing& ring, uint8_t* guest_mem, uint32_t shm_id, bool v3) {
    static constexpr uint64_t kDistributor = 0x08000000, kCpuInterface = 0x08010000, kRedistributors = 0x080A0000;
    static constexpr uint32_t kLines = 64, kSgi = 1, kTimer = 27, kShared = 33, kHeldUs = 20'000, kStuckUs = 5'000'000;
    static constexpr uint64_t kSre = 7, kPfr0Gic = 0xF00'0000, kPfr0GicV3 = 0x100'0000;
    const auto chip_op = [&ring](int32_t fd, abi::VmOp op, uint64_t a0, uint64_t a1, uint64_t a2) {
        abi::Sqe s = usr::make_sqe(abi::OpCode::kVm, static_cast<uint32_t>(fd), 0, 0, static_cast<uint32_t>(op), 303);
        s.aux[0] = a0, s.aux[1] = a1, s.aux[2] = a2;
        return usr::ring_call(ring, s);
    };
    const int32_t fd = vm_op(ring, -1, abi::kVmCreate);
    abi::VmMapReq map{};
    map.gpa = kGuestBase;
    map.shm_id = shm_id;
    map.flags = abi::kVmMapWritable;
    const uint64_t data_at = static_cast<uint64_t>(vm_gic_data - vm_gic_start);
    memcpy(guest_mem, vm_gic_start, static_cast<size_t>(vm_gic_end - vm_gic_start));
    uint64_t second;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(second));
    abi::VmRegs regs{};
    regs.pc = kGuestBase;
    regs.pstate = 0x3c5;
    regs.sctlr_el1 = 0x30d00800;
    regs.mpidr_el1 = 1u << 31 | abi::vm_gic_affinity(0);
    regs.cntvoff = virtual_count();
    regs.x[0] = v3 ? 3 : 2;
    if (fd < 0 || vm_op(ring, fd, abi::kVmMapMem, &map) != 0 || chip_op(fd, abi::kVmCreateIrqChip, kDistributor, v3 ? kRedistributors : kCpuInterface, kLines) != 0 ||
        vm_op(ring, fd, abi::kVmSetRegs, &regs) != 0) {
        printf("[vmtest] no VM with an interrupt controller\n");
        return false;
    }
    // A second controller, and interrupts that are not the caller's
    const bool refused = chip_op(fd, abi::kVmCreateIrqChip, kDistributor, kCpuInterface, kLines) != 0 && chip_op(fd, abi::kVmSetIrq, kSgi, 1, 0) != 0 &&
                         chip_op(fd, abi::kVmSetIrq, kTimer, 1, 0) != 0 && chip_op(fd, abi::kVmSetIrq, kLines, 1, 0) != 0;

    uint32_t exits = 0, raised = 0, lowered = 0;
    uint64_t began = 0, held = 0;
    bool done = false, limited = false;
    abi::VmRun run{};
    run.limit_us = kStuckUs;
    for (uint32_t step = 0; step < 16u && !limited; ++step) {
        const abi::VmExit& ex = run.exit;
        if (vm_op(ring, fd, abi::kVmRun, &run) != 0) {
            printf("[vmtest] kVmRun failed at step %u\n", step);
            return false;
        }
        ++exits;
        run.flags = 0;
        if (ex.reason == abi::kVmExitVmmcall && run.x[7] == 4) {
            raised += chip_op(fd, abi::kVmSetIrq, kShared, 1, 0) == 0;
        } else if (ex.reason == abi::kVmExitVmmcall && run.x[7] == 5) {
            lowered += chip_op(fd, abi::kVmSetIrq, kShared, 0, 0) == 0;
        } else if (ex.reason == abi::kVmExitVmmcall && run.x[7] == 3) {
            done = true;
            run.limit_us = kHeldUs; // it waits for an interrupt that does not come
            began = virtual_count();
        } else if (ex.reason == abi::kVmExitIntr && done) {
            limited = true;
            held = virtual_count() - began;
        } else {
            (void)vm_op(ring, fd, abi::kVmGetRegs, &regs);
            printf("[vmtest] unexpected exit reason=%u esr=0x%llx far=0x%llx pc=0x%llx x7=%llu after %llu interrupts\n", ex.reason,
                   static_cast<unsigned long long>(ex.esr), static_cast<unsigned long long>(ex.far), static_cast<unsigned long long>(run.pc),
                   static_cast<unsigned long long>(run.x[7]), static_cast<unsigned long long>(regs.x[21]));
            return false;
        }
    }
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 304));
    uint32_t ids[4];
    uint64_t data[5];
    memcpy(ids, guest_mem + data_at, sizeof(ids));
    memcpy(data, guest_mem + data_at, sizeof(data));
    printf("[vmtest] gic=v%u exits=%u refused=%u raised=%u lowered=%u limited=%u interrupts=%u,%u,%u,%u waited=%llu ms held=%llu ms sre=0x%llx id=0x%llx\n",
           v3 ? 3 : 2, exits, refused, raised, lowered, limited, ids[0], ids[1], ids[2], ids[3], static_cast<unsigned long long>(data[2] * 1000 / second),
           static_cast<unsigned long long>(held * 1000 / second), static_cast<unsigned long long>(data[3]), static_cast<unsigned long long>(data[4]));
    // The exits: the two calls around interrupt 33, the last call, and the limit of the wait after it
    return exits == 4 && refused && raised == 1 && lowered == 1 && limited && ids[0] == kSgi && ids[1] == kTimer && ids[2] == kShared && ids[3] == 0 &&
           data[2] >= second / 64 && data[2] < 10 * second && held >= second / (1'000'000 / kHeldUs) && held < 10 * second &&
           (!v3 || (data[3] == kSre && (data[4] & kPfr0Gic) == kPfr0GicV3));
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
    abi::VmCaps caps{};
    (void)vm_op(ring, -1, abi::kVmQuery, &caps);
    if ((caps.caps & (abi::kVmCapGicV2 | abi::kVmCapGicV3)) && !run_gic_guest(ring, guest_mem, shm_id, caps.caps & abi::kVmCapGicV3)) return false;
    return waited && limited && by_smc && timer_exits && result == 0x1337 && isr[0] == 0x80 && isr[1] == 0x80 && timer_ctl[0] == 0 &&
           timer_ctl[1] == 5 && counts && data[0] == 0xCAFEBABE && data[1] == ~0x7Full && data[2] == 0xFFFF8765 &&
           (data[4] & kPfr0El1) == kPfr0El1Aarch64 && (data[4] & kPfr0El0) && !(data[4] & kPfr0Hidden) && data[6] == kActlr && msr_iss == kIssActlr && stored[0] == 0xCAFEBABE && stored[1] == 0xFFFF8765 &&
           data[5] == 0xCAFEBABE && stored[2] == 0xCAFEBABE &&
           strcmp(serial_out, kMsg) == 0;
}
