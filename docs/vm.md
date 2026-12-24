# Virtual machines: the kernel interface

`OpCode::kVm` ([include/abi/vm.h](../include/abi/vm.h)) is one interface for the hardware virtualization of each
architecture. What all share: a VM is a descriptor, its memory are shared memory objects mapped at guest physical
addresses (`kVmMapMem`, lazily filled ones without an exit), vCPUs are numbered (`kVmCreateVcpu`), a thread runs one with
`kVmRun` until it exits with a reason, and another thread ends that run with `kVmKick`. `kVmQuery` tells the backend and
its capabilities.

The registers (`VmRegs`), the exits (`VmExit`) and the block of `kVmRun` (`VmRun`) are those of the host's architecture
alone: a guest is of the architecture of its host, and no structure describes another one's registers.
`vm_x86.h` and `vm_riscv.h` define them. The kernel's common code (`kern/ipc.cc`) uses of them only the reason, the
address of an access to absent memory and whether it writes.

| Architecture | Backend | Guests | Tables |
|---|---|---|---|
| `x86` | VM86, VT-x | real mode, ring 3 for DPMI; with VT-x protected mode | shadow or EPT |
| `x86_64` | AMD SVM, VT-x | real, protected and long mode | NPT, EPT |
| `riscv64` | H extension | supervisor and user mode (VS, VU) | Sv39x4 |

`vmtest` runs a small guest of the host's architecture through all of it and prints `PASS` or, without a backend, `SKIP`.

## x86

See [vrtl.md](vrtl.md#backends), which is the user of all of it.

## RISC-V

The kernel runs in HS mode where the device tree names the `h` extension for all harts
([hal/common/riscv_hyp.h](../hal/common/riscv_hyp.h)). A guest hart is in VS or VU mode with its own supervisor CSRs, its
exceptions and its three supervisor interrupts delegated to it. The second stage is Sv39x4 (41 bits of guest physical
address) with pages of 4 KiB and 2 MiB. All guests share VMID 0: a hart flushes its guest translations when another vCPU
ran on it last, when the vCPU ran elsewhere, or when the tables changed.

| Exit | When | What the caller does |
|---|---|---|
| `kVmExitVmmcall` | `ecall` of the guest's supervisor, with `a[]` = x10 .. x17 | the SBI call; results in `a[]` with `kVmRunGprs` |
| `kVmExitMmio` | a load or store where nothing is mapped | `mmio_size`, `mmio_write`, `mmio_data` tell it; `kVmRunMmio` completes it (`load` for a load) and steps over the instruction |
| `kVmExitHlt` | `wfi` | waits for what it would inject |
| `kVmExitIntr` | a host interrupt, `limit_us`, `kVmKick` | runs again |
| `kVmExitVendor` | all else | `cause`, `tval`, `tval2`, `tinst` |

The kernel decodes the access from `htinst`, or where that is 0 from the instruction, which it reads with `hlvx.hu` as the
guest would execute it (compressed loads and stores included); other instructions that reach a device, as floating-point
loads, exit with `mmio_size` 0. Interrupts are levels: `irq_set` and `irq_clear` with `kVmRunIrqs` change `hvip`
(`kVmIrqSoft`, `kVmIrqTimer`, `kVmIrqExt`), and `sip` returns it, since the guest clears its software interrupt itself.
The timer of a guest is the caller's: it serves the SBI timer call with `limit_us` and the timer interrupt. `time` of
the guest is the host's plus `time_delta`, and `VmCaps::counter_hz` its rate. `VmRun::sie` returns what the guest has
enabled, in the bits of `sip`, for the wait of a `wfi`. `kVmRunFlush` makes the hart forget its translations before it
runs, for the SBI calls of a remote fence.

[vrtl's RISC-V machine](vrtl.md#the-risc-v-machine) is the user of it: SBI, PLIC and devices in user space.

Not there yet: the vector unit in guests (`sstatus.VS` stays off), Sstc and AIA guest interrupt files, VMIDs, PCI
passthrough, and hosts described by ACPI alone (no ISA string is read there). Tested in QEMU (TCG) only, which gave
`htinst` for every access of the test (`by_htinst` of its output): the path that reads the guest's instruction has not
run.
