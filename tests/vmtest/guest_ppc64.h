// Self-test of the VM interface on PowerPC: a supervisor that calls, uses devices with and without translation, takes interrupts and spins
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

constexpr uint32_t kGuestCap = abi::kVmCapNative;
constexpr uint64_t kGuestBase = 0;            // its interrupts enter at 0x500 and 0x900
constexpr uint64_t kDevice = 0x10000000;      // nothing is mapped there
constexpr uint64_t kRom = 0x20000000;         // the guest's memory once more, read-only
constexpr uint64_t kTables = 0x10000;         // the tree of its process (64 KiB), its process table and a directory
constexpr uint64_t kTree = 0, kProcessTable = 0x10000, kDirectory = 0x11000, kTablesBytes = 0x12000; // in kTables
constexpr uint64_t kGiga = 1ull << 30;
constexpr uint64_t kFar = 4 * kGiga;          // a device again, which the tree has at 1 GiB; at 2 GiB it has the memory
constexpr uint64_t kTbOffset = 1ull << 36;

// r3 of the guest's calls: 1 = put the character r4, 2 = the interrupt of vector r4 came, 3 = done with r4, 4 = idle.
// The image begins at the real address 0 and has the vectors of the guest.
asm(R"(
    .pushsection .rodata
    .balign 8
    .global vm_guest_start
    .global vm_guest_data
    .global vm_guest_end
vm_guest_start:
    b       0f
    .org vm_guest_start + 0x500
    li      %r20, 0x500
    b       9f
    .org vm_guest_start + 0x900
    li      %r20, 0x900
    lis     %r19, 0x7fff
    ori     %r19, %r19, 0xffff
    mtdec   %r19
9:  mfsrr0  %r22
    mfsrr1  %r23
    mr      %r24, %r3
    mr      %r25, %r4
    li      %r3, 2
    mr      %r4, %r20
    sc      1
    addi    %r21, %r21, 1
    mr      %r3, %r24
    mr      %r4, %r25
    mtsrr0  %r22
    mtsrr1  %r23
    rfid
0:  li      %r14, 3f - vm_guest_start
1:  lbz     %r4, 0(%r14)
    cmpwi   %r4, 0
    beq     2f
    li      %r3, 1
    sc      1
    addi    %r14, %r14, 1
    b       1b
2:  li      %r15, vm_guest_data - vm_guest_start
    lis     %r5, 0xCAFE
    ori     %r5, %r5, 0xBABE
    stw     %r5, 0(%r15)
    lis     %r9, 0x1000
    stw     %r5, 0(%r9)
    lbz     %r6, 4(%r9)
    std     %r6, 8(%r15)
    lha     %r6, 8(%r9)
    std     %r6, 16(%r15)
    std     %r6, 16(%r9)
    li      %r7, 0x20
    lwbrx   %r6, %r9, %r7
    std     %r6, 24(%r15)
    mr      %r8, %r9
    stwu    %r6, 0x30(%r8)
    std     %r8, 32(%r15)
    li      %r7, 0x38
    sthbrx  %r6, %r9, %r7
    lis     %r10, 0x2000
    addi    %r10, %r10, vm_guest_data - vm_guest_start
    lwz     %r6, 0(%r10)
    std     %r6, 40(%r15)
    stw     %r6, 4(%r10)
    fadd    %f3, %f1, %f2
    stfd    %f3, 48(%r15)
    mftb    %r6
    std     %r6, 56(%r15)
    li      %r21, 0
    li      %r3, 4
    sc      1
    mfmsr   %r6
    ori     %r6, %r6, 0x8000
    mtmsrd  %r6
4:  cmpwi   %r21, 1
    blt     4b
    lis     %r6, 0x10
    mtdec   %r6
5:  cmpwi   %r21, 2
    blt     5b
    li      %r3, 4
    sc      1
6:  cmpwi   %r21, 3
    blt     6b
    li      %r6, 7f - vm_guest_start
    oris    %r6, %r6, 0x8000
    mtsrr0  %r6
    mfmsr   %r7
    ori     %r7, %r7, 0x30
    mtsrr1  %r7
    rfid
7:  lis     %r9, 0x4000
    stw     %r5, 0x40(%r9)
    lhz     %r6, 0x44(%r9)
    std     %r6, 64(%r15)
    li      %r3, 3
    li      %r4, 0x1337
    sc      1
8:  b       8b
3:  .asciz "Hi from VM!\n"
    .balign 8
vm_guest_data:
    .quad 0, 0, 0, 0, 0, 0, 0, 0, 0
vm_guest_end:
    .popsection
)");
extern "C" const uint8_t vm_guest_start[], vm_guest_data[], vm_guest_end[];

struct GuestStore {
    uint64_t gpa, size, data;
};

inline uint64_t timebase() {
    uint64_t tb;
    asm volatile("mftb %0" : "=r"(tb));
    return tb;
}

inline bool run_guest(abi::IoRing& ring, int32_t vm_fd, uint8_t* guest_mem, uint32_t shm_id) {
    using namespace hw::ppc;
    static constexpr char kMsg[] = "Hi from VM!\n";
    const uint64_t data_at = static_cast<uint64_t>(vm_guest_data - vm_guest_start);
    const GuestStore expected[] = {
        {kDevice, 4, 0xCAFEBABE},          {kDevice + 0x10, 8, 0xFFFFFFFFFFFF8001}, {kDevice + 0x30, 4, 0x12345678},
        {kDevice + 0x38, 2, 0x7856},       {kRom + data_at + 4, 4, 0xCAFEBABE},     {kFar + 0x40, 4, 0xCAFEBABE},
    };
    memcpy(guest_mem, vm_guest_start, static_cast<size_t>(vm_guest_end - vm_guest_start));
    abi::VmMapReq rom{};
    rom.gpa = kRom;
    rom.shm_id = shm_id;
    if (vm_op(ring, vm_fd, abi::kVmMapMem, &rom) != 0) {
        printf("[vmtest] kVmMapMem failed for read-only memory\n");
        return false;
    }

    const int32_t tables_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kTablesBytes, 0, 303));
    auto* tables = tables_id > 0 ? reinterpret_cast<uint8_t*>(usr::shm_map(ring, static_cast<uint32_t>(tables_id), kTablesBytes)) : nullptr;
    abi::VmMapReq map{};
    map.gpa = kTables;
    map.shm_id = static_cast<uint32_t>(tables_id);
    map.flags = abi::kVmMapWritable;
    if (!tables || vm_op(ring, vm_fd, abi::kVmMapMem, &map) != 0) {
        printf("[vmtest] no memory for the guest's tables\n");
        return false;
    }
    memset(tables, 0, kTablesBytes);
    const uint64_t leaf = kRadixValid | kRadixLeaf | kRadixReferenced | kRadixChanged | kRadixPrivileged | kRadixRead | kRadixReadWrite | kRadixExecute;
    const uint64_t real_of[] = {0, kFar, 0}; // of the first three GiB
    abi::wr_be64(tables + kProcessTable, radix_tree_size(kRadixBits) | (kTables + kTree) | kRadixRootBits);
    abi::wr_be64(tables + kTree, kRadixValid | (kTables + kDirectory) | kRadixLevelBits);
    for (size_t i = 0; i < sizeof(real_of) / sizeof(real_of[0]); ++i) abi::wr_be64(tables + kDirectory + i * sizeof(uint64_t), leaf | real_of[i]);

    const double addends[] = {1.5, 2.25};
    const uint64_t began = timebase();
    abi::VmRegs regs{};
    if (vm_op(ring, vm_fd, abi::kVmGetRegs, &regs) != 0 || static_cast<int64_t>(regs.dec_expiry - began) <= 0) {
        printf("[vmtest] kVmGetRegs failed, or the decrementer has expired\n");
        return false;
    }
    regs.nia = kGuestBase;
    regs.msr = kMsrSf | kMsrMe | kMsrFp | kMsrRi | (abi::is_big_endian() ? 0 : kMsrLe);
    regs.lpcr = abi::is_big_endian() ? 0 : kLpcrIle;
    regs.tb_offset = kTbOffset;
    regs.process_table = kTables + kProcessTable; // of 4 KiB
    memcpy(&regs.vsr[1].high, &addends[0], sizeof(double));
    memcpy(&regs.vsr[2].high, &addends[1], sizeof(double));
    if (vm_op(ring, vm_fd, abi::kVmSetRegs, &regs) != 0) {
        printf("[vmtest] kVmSetRegs failed\n");
        return false;
    }

    char serial_out[64]{};
    size_t serial_len = 0;
    GuestStore stored[sizeof(expected) / sizeof(expected[0])]{};
    uint64_t vectors[3]{}, result = 0;
    uint32_t stores = 0, interrupts = 0, idles = 0, exits = 0, slices = 0;
    bool done = false, limited = false;
    abi::VmRun run{};
    for (uint32_t step = 0; step < 128u && !limited; ++step) {
        const abi::VmExit& ex = run.exit;
        if (vm_op(ring, vm_fd, abi::kVmRun, &run) != 0) {
            printf("[vmtest] kVmRun failed at step %u\n", step);
            return false;
        }
        ++exits;
        run.flags = 0;
        if (ex.reason == abi::kVmExitVmmcall && run.r[0] == 1 && serial_len + 1u < sizeof(serial_out)) {
            serial_out[serial_len++] = static_cast<char>(run.r[1]);
        } else if (ex.reason == abi::kVmExitVmmcall && run.r[0] == 2 && interrupts < sizeof(vectors) / sizeof(vectors[0])) {
            vectors[interrupts++] = run.r[1];
            run.flags = abi::kVmRunIrqs;
            run.irq_set = 0, run.irq_clear = run.r[1] == kVecExternal ? abi::kVmIrqExt : 0;
        } else if (ex.reason == abi::kVmExitVmmcall && run.r[0] == 3) {
            result = run.r[1];
            done = true;
            run.limit_us = 20'000; // it spins now
        } else if (ex.reason == abi::kVmExitVmmcall && run.r[0] == 4) {
            run.flags = abi::kVmRunIrqs;
            run.irq_set = idles++ == 0 ? abi::kVmIrqExt : abi::kVmIrqDec, run.irq_clear = 0;
        } else if (ex.reason == abi::kVmExitMmio && ex.mmio_size && ex.mmio_write && stores < sizeof(stored) / sizeof(stored[0])) {
            stored[stores++] = {ex.mmio_gpa, ex.mmio_size, ex.mmio_data};
            run.flags = abi::kVmRunMmio;
        } else if (ex.reason == abi::kVmExitMmio && ex.mmio_size && !ex.mmio_write) {
            run.load = ex.mmio_gpa == kDevice + 4 && ex.mmio_size == 1 ? 0x80 : ex.mmio_gpa == kDevice + 8 && ex.mmio_size == 2 ? 0x8001 :
                       ex.mmio_gpa == kDevice + 0x20 && ex.mmio_size == 4 ? 0x78563412 : ex.mmio_gpa == kFar + 0x44 && ex.mmio_size == 2 ? 0xBEEF : 0;
            run.flags = abi::kVmRunMmio;
        } else if (ex.reason == abi::kVmExitIntr) {
            limited = done;
            slices += !done;
        } else {
            printf("[vmtest] unexpected exit reason=%u trap=0x%llx nia=0x%llx msr=0x%llx hdar=0x%llx hdsisr=0x%llx asdr=0x%llx size=%u r3=0x%llx r4=0x%llx\n",
                   ex.reason, static_cast<unsigned long long>(ex.trap), static_cast<unsigned long long>(ex.nia),
                   static_cast<unsigned long long>(ex.msr), static_cast<unsigned long long>(ex.hdar), static_cast<unsigned long long>(ex.hdsisr),
                   static_cast<unsigned long long>(ex.asdr), ex.mmio_size, static_cast<unsigned long long>(run.r[0]),
                   static_cast<unsigned long long>(run.r[1]));
            return false;
        }
    }

    const uint64_t ended = timebase();
    const bool got = vm_op(ring, vm_fd, abi::kVmGetRegs, &regs) == 0;
    uint32_t magic;
    uint64_t data[9];
    double sum;
    memcpy(&magic, guest_mem + data_at, sizeof(magic));
    memcpy(data, guest_mem + data_at, sizeof(data));
    memcpy(&sum, &data[6], sizeof(sum));
    bool stores_ok = stores == sizeof(expected) / sizeof(expected[0]);
    for (uint32_t i = 0; i < stores; ++i) {
        stores_ok &= stored[i].gpa == expected[i].gpa && stored[i].size == expected[i].size && stored[i].data == expected[i].data;
        printf("[vmtest] store %u: %llu bytes 0x%llx at 0x%llx\n", i, static_cast<unsigned long long>(stored[i].size),
               static_cast<unsigned long long>(stored[i].data), static_cast<unsigned long long>(stored[i].gpa));
    }
    printf("[vmtest] exits=%u slices=%u limited=%u result=0x%llx vectors=0x%llx,0x%llx,0x%llx magic=0x%x loads=0x%llx,0x%llx,0x%llx,0x%llx "
           "updated=0x%llx rom=0x%llx sum=%u/100 tb_ahead=%u nia=0x%llx msr=0x%llx r21=%llu serial=\"%s\"\n", exits, slices, limited,
           static_cast<unsigned long long>(result), static_cast<unsigned long long>(vectors[0]), static_cast<unsigned long long>(vectors[1]),
           static_cast<unsigned long long>(vectors[2]), magic, static_cast<unsigned long long>(data[1]), static_cast<unsigned long long>(data[2]),
           static_cast<unsigned long long>(data[3]), static_cast<unsigned long long>(data[8]), static_cast<unsigned long long>(data[4]),
           static_cast<unsigned long long>(data[5]), static_cast<unsigned>(sum * 100), data[7] >= began + kTbOffset && data[7] <= ended + kTbOffset,
           static_cast<unsigned long long>(regs.nia), static_cast<unsigned long long>(regs.msr), static_cast<unsigned long long>(regs.gpr[21]),
           serial_out);
    (void)usr::shm_unmap(ring, static_cast<uint32_t>(tables_id));
    return got && stores_ok && limited && result == 0x1337 && vectors[0] == kVecExternal && vectors[1] == kVecDecrementer &&
           vectors[2] == kVecDecrementer && magic == 0xCAFEBABE && data[1] == 0x80 && data[2] == 0xFFFFFFFFFFFF8001 && data[3] == 0x12345678 &&
           data[8] == 0xBEEF && data[4] == kDevice + 0x30 && data[5] == 0xCAFEBABE && sum == 3.75 &&
           data[7] >= began + kTbOffset && data[7] <= ended + kTbOffset && regs.gpr[21] == 3 && (regs.msr & kMsrIr) &&
           regs.nia >= 2 * kGiga && regs.nia < 2 * kGiga + data_at && strcmp(serial_out, kMsg) == 0;
}
