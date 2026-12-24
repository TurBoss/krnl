// Self-test of the VM interface on RISC-V: a supervisor that calls, uses a device, takes an interrupt and spins
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

constexpr uint32_t kGuestCap = abi::kVmCapNative;
constexpr uint64_t kGuestBase = 0x80000000;
constexpr uint64_t kDevice = 0x10000000; // nothing is mapped there

// a7 of the guest's calls: 1 = put the character a0, 2 = the interrupt of cause a0 came, 3 = done with a0
asm(R"(
    .pushsection .rodata
    .option push
    .option rvc
    .balign 8
    .global vm_guest_start
    .global vm_guest_data
    .global vm_guest_end
vm_guest_start:
    lla t0, 3f
1:  lbu a0, 0(t0)
    beqz a0, 2f
    li a7, 1
    ecall
    addi t0, t0, 1
    j 1b
2:  li t1, 0xCAFEBABE
    lla t2, vm_guest_data
    sw t1, 0(t2)
    li a3, 0x10000000
    sw t1, 0(a3)
    lb t4, 4(a3)
    sd t4, 8(t2)
    c.lw a5, 8(a3)
    sd a5, 16(t2)
    c.sd a5, 16(a3)
    lla t0, 4f
    csrw stvec, t0
    li t0, 0x20
    csrw sie, t0
    csrsi sstatus, 2
    wfi
    li a0, 0x1337
    li a7, 3
    ecall
5:  j 5b
    .balign 4
4:  csrr a0, scause
    li a7, 2
    ecall
    sret
3:  .asciz "Hi from VM!\n"
    .balign 8
vm_guest_data:
    .quad 0, 0, 0
vm_guest_end:
    .option pop
    .popsection
)");
extern "C" const uint8_t vm_guest_start[], vm_guest_data[], vm_guest_end[];

inline bool run_guest(abi::IoRing& ring, int32_t vm_fd, uint8_t* guest_mem, uint32_t /*shm_id*/) {
    static constexpr char kMsg[] = "Hi from VM!\n";
    memcpy(guest_mem, vm_guest_start, static_cast<size_t>(vm_guest_end - vm_guest_start));
    abi::VmRegs regs{};
    regs.pc = kGuestBase;
    regs.supervisor = 1;
    if (vm_op(ring, vm_fd, abi::kVmSetRegs, &regs) != 0) {
        printf("[vmtest] kVmSetRegs failed\n");
        return false;
    }

    char serial_out[64]{};
    size_t serial_len = 0;
    uint64_t stored[2]{}, cause = 0, result = 0;
    uint32_t stores = 0, exits = 0, by_tinst = 0;
    bool waited = false, done = false, limited = false;
    abi::VmRun run{};
    for (uint32_t step = 0; step < 64u && !limited; ++step) {
        const abi::VmExit& ex = run.exit;
        if (vm_op(ring, vm_fd, abi::kVmRun, &run) != 0) {
            printf("[vmtest] kVmRun failed at step %u\n", step);
            return false;
        }
        ++exits;
        run.flags = 0;
        by_tinst += ex.reason == abi::kVmExitMmio && ex.tinst != 0;
        if (ex.reason == abi::kVmExitVmmcall && run.a[7] == 1 && serial_len + 1u < sizeof(serial_out)) {
            serial_out[serial_len++] = static_cast<char>(run.a[0]);
        } else if (ex.reason == abi::kVmExitVmmcall && run.a[7] == 2) {
            cause = run.a[0];
            run.flags = abi::kVmRunIrqs;
            run.irq_set = 0, run.irq_clear = abi::kVmIrqTimer;
        } else if (ex.reason == abi::kVmExitVmmcall && run.a[7] == 3) {
            result = run.a[0];
            done = true;
            run.limit_us = 20'000; // it spins now
        } else if (ex.reason == abi::kVmExitMmio && ex.mmio_size && ex.mmio_write && stores < 2) {
            if (ex.mmio_gpa == kDevice + stores * 16u && ex.mmio_size == 4u + stores * 4u) stored[stores] = ex.mmio_data;
            ++stores;
            run.flags = abi::kVmRunMmio;
        } else if (ex.reason == abi::kVmExitMmio && ex.mmio_size) {
            run.load = ex.mmio_gpa == kDevice + 4 && ex.mmio_size == 1 ? 0x80 : ex.mmio_gpa == kDevice + 8 && ex.mmio_size == 4 ? 0x12345678 : 0;
            run.flags = abi::kVmRunMmio;
        } else if (ex.reason == abi::kVmExitHlt) {
            waited = true;
            run.flags = abi::kVmRunIrqs;
            run.irq_set = abi::kVmIrqTimer, run.irq_clear = 0;
        } else if (ex.reason == abi::kVmExitIntr) {
            limited = done;
        } else {
            printf("[vmtest] unexpected exit reason=%u cause=0x%llx tval=0x%llx tval2=0x%llx tinst=0x%llx pc=0x%llx\n", ex.reason,
                   static_cast<unsigned long long>(ex.cause), static_cast<unsigned long long>(ex.tval),
                   static_cast<unsigned long long>(ex.tval2), static_cast<unsigned long long>(ex.tinst),
                   static_cast<unsigned long long>(run.pc));
            return false;
        }
    }

    uint64_t data[3];
    memcpy(data, guest_mem + (vm_guest_data - vm_guest_start), sizeof(data));
    printf("[vmtest] exits=%u by_htinst=%u waited=%u limited=%u result=0x%llx cause=0x%llx magic=0x%llx loads=0x%llx,0x%llx stores=0x%llx,0x%llx "
           "serial=\"%s\"\n", exits, by_tinst, waited, limited, static_cast<unsigned long long>(result), static_cast<unsigned long long>(cause),
           static_cast<unsigned long long>(data[0]), static_cast<unsigned long long>(data[1]),
           static_cast<unsigned long long>(data[2]), static_cast<unsigned long long>(stored[0]),
           static_cast<unsigned long long>(stored[1]), serial_out);
    return waited && limited && result == 0x1337 && cause == ((1ull << 63) | 5) && data[0] == 0xCAFEBABE && data[1] == ~0x7Full &&
           data[2] == 0x12345678 && stored[0] == 0xCAFEBABE && stored[1] == 0x12345678 && strcmp(serial_out, kMsg) == 0;
}
