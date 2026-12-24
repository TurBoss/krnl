// Self-test of the VM interface on x86: a real-mode guest
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

constexpr uint32_t kGuestCap = abi::kVmCapRealMode;
constexpr uint64_t kGuestBase = 0;

inline bool run_guest(abi::IoRing& ring, int32_t vm_fd, uint8_t* guest_mem, uint32_t /*shm_id*/) {
    // 16-bit real-mode guest at GPA 0x1000:
    //   Prints "Hi from VM!\n" to COM1 (0x3F8), writes 0xCAFEBABE to [0x2000],
    //   loads AX = 0x1337, and executes HLT.
    static constexpr uint8_t kGuestCode[] = {
        0xBE, 0x40, 0x10,                               // mov si, 0x1040
        0xBA, 0xF8, 0x03,                               // mov dx, 0x03F8
        0xAC,                                           // .loop: lodsb
        0x84, 0xC0,                                     // test al, al
        0x74, 0x03,                                     // jz .done
        0xEE,                                           // out dx, al
        0xEB, 0xF8,                                     // jmp .loop
        0x66, 0xC7, 0x06, 0x00, 0x20, 0xBE, 0xBA, 0xFE, 0xCA, // .done: mov dword [0x2000], 0xCAFEBABE
        0xB8, 0x37, 0x13,                               // mov ax, 0x1337
        0xF4,                                           // hlt
    };
    static constexpr char kMsg[] = "Hi from VM!\n";
    memcpy(guest_mem + 0x1000, kGuestCode, sizeof(kGuestCode));
    memcpy(guest_mem + 0x1040, kMsg, sizeof(kMsg));

    abi::VmRegs regs{};
    if (vm_op(ring, vm_fd, abi::kVmGetRegs, &regs) != 0) {
        printf("[vmtest] kVmGetRegs failed\n");
        return false;
    }
    regs.rip = 0x1000ULL;
    regs.rsp = 0x7000ULL;
    regs.rflags = 0x2ULL;
    if (vm_op(ring, vm_fd, abi::kVmSetRegs, &regs) != 0) {
        printf("[vmtest] kVmSetRegs failed\n");
        return false;
    }

    char serial_out[64]{};
    size_t serial_len = 0;
    uint32_t exits = 0;
    bool halted = false;
    for (uint32_t step = 0; step < 64u; ++step) {
        abi::VmRun run{};
        const abi::VmExit& ex = run.exit;
        if (vm_op(ring, vm_fd, abi::kVmRun, &run) != 0) {
            printf("[vmtest] kVmRun failed at step %u\n", step);
            return false;
        }
        ++exits;
        if (ex.reason == abi::kVmExitIo) {
            if (!ex.io_is_in && ex.io_port == 0x3F8u && serial_len + 1u < sizeof(serial_out)) {
                serial_out[serial_len++] = static_cast<char>(ex.io_data & 0xFFu);
                serial_out[serial_len] = '\0';
            }
            continue;
        }
        if (ex.reason == abi::kVmExitHlt) {
            halted = true;
            break;
        }
        if (ex.reason == abi::kVmExitIntr) {
            continue;
        }
        printf("[vmtest] unexpected VMEXIT reason=%u vendor=0x%llx info1=0x%llx info2=0x%llx\n",
               ex.reason,
               static_cast<unsigned long long>(ex.vendor_code),
               static_cast<unsigned long long>(ex.vendor_info1),
               static_cast<unsigned long long>(ex.vendor_info2));
        return false;
    }

    abi::VmRegs end_regs{};
    (void)vm_op(ring, vm_fd, abi::kVmGetRegs, &end_regs);
    uint32_t magic = 0;
    memcpy(&magic, guest_mem + 0x2000, sizeof(magic));

    printf("[vmtest] exits=%u halted=%u ax=0x%x magic=0x%x serial=\"%s\"\n",
           exits, halted ? 1u : 0u, static_cast<unsigned>(end_regs.rax & 0xFFFFu),
           magic, serial_out);

    return halted && (end_regs.rax & 0xFFFFu) == 0x1337u && magic == 0xCAFEBABEu && strcmp(serial_out, kMsg) == 0;
}
