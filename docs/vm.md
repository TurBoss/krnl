# Virtual machines: the kernel interface

`OpCode::kVm` ([include/abi/vm.h](../include/abi/vm.h)) is one interface for the hardware virtualization of each
architecture. What all share: a VM is a descriptor, its memory are shared memory objects mapped at guest physical
addresses (`kVmMapMem`, lazily filled ones without an exit), vCPUs are numbered (`kVmCreateVcpu`), a thread runs one with
`kVmRun` until it exits with a reason, and another thread ends that run with `kVmKick`. `kVmQuery` tells the backend and
its capabilities.

The registers (`VmRegs`), the exits (`VmExit`) and the block of `kVmRun` (`VmRun`) are those of the host's architecture
alone: a guest is of the architecture of its host, and no structure describes another one's registers.
`vm_x86.h`, `vm_riscv.h` and `vm_arm64.h` define them. The kernel's common code (`kern/ipc.cc`) uses of them only the reason, the
address of an access to absent memory and whether it writes.

| Architecture | Backend | Guests | Tables |
|---|---|---|---|
| `x86` | VM86, VT-x | real mode, ring 3 for DPMI; with VT-x protected mode | shadow or EPT |
| `x86_64` | AMD SVM, VT-x | real, protected and long mode | NPT, EPT |
| `riscv64` | H extension | supervisor and user mode (VS, VU) | Sv39x4 |
| `aarch64` | EL2 | EL1 and EL0 | stage 2, 4 KiB granule |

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

## AArch64

The kernel stays in EL1 (no VHE, so that Cortex-A53, A57 and A72 run guests as well). Where the firmware enters a CPU in
EL2, the boot code leaves a stub there before it drops to EL1 ([hal/aarch64/qemu-virt/trap.S](../hal/aarch64/qemu-virt/trap.S)),
and the kernel calls it with HVC to run a guest ([hal/common/arm_el2.h](../hal/common/arm_el2.h)). A kernel that is
entered in EL1 has no backend, and neither have machines with the Apple interrupt controller. `kexec` passes EL2 on:
its trampoline goes on in EL2 and enters the new kernel there.

The stub has no MMU and no stack. It switches the EL1 system registers, the virtual timer and the general registers
between the host and the guest in a block of the vCPU, which it reads and writes past the data cache; the kernel
cleans that block before the call and drops its cached copy afterwards. FP and SIMD registers are switched by the kernel.
While a guest runs, `HCR_EL2` routes the host's interrupts to EL2 (they end the run and stay pending for the host)
and traps WFI, SMC, the ID registers, `ACTLR_EL1`, IMPLEMENTATION DEFINED registers and cache instructions by set and
way; `MDCR_EL2` traps the debug and PMU registers, `CNTHCTL_EL2` the physical timer, which is the host's. The guest
reads the physical counter (`CNTPCT_EL0`) without an exit: it is the host's count, and `VmCaps::counter_hz` its rate.

The kernel answers reads of the ID registers itself (op0 3, op1 0, CRn 0, CRm 1 to 7), as a caller cannot read those of
the host: the guest gets the host's value of the fields in the list of
[hal/common/arm_guest_id.h](../hal/common/arm_guest_id.h), and zero for all other fields and registers. So it sees
what the CPU has of instructions, FP and SIMD, of the memory model (granules, ASIDs, PAN, hardware access flags; the
physical address range is that of the second stage) and the number of breakpoints, but not what the stub does not
switch or EL1 would need EL2 for: EL2 and EL3, AArch32 at EL1, the system registers of a GIC, RAS, SVE, SME, MPAM, AMU,
MTE, pointer authentication, LS64, the PMU, SPE, trace, LORegions, WFxT, MOPS and the extended control registers.

The second stage has a granule of 4 KiB with pages of 4 KiB and 2 MiB, three levels from level 1, and as many bits of
guest physical address as the CPU has of physical address, at most 40. The host's translations are those of VMID 0 and
all guests share VMID 1: a CPU flushes it when another vCPU ran on it last, when the vCPU ran elsewhere, or when the
tables changed. Pages are mapped without the right to execute; the first execution of one makes the instruction cache
drop what it has (all of it, on all CPUs) and then permits it. Code that the caller writes into a page the guest has
executed already needs the caller's own cache maintenance.

| Exit | When | What the caller does |
|---|---|---|
| `kVmExitVmmcall` | HVC and SMC, with `x[]` = x0 .. x7; `esr` tells which | the call (PSCI of the guest); results in `x[]` with `kVmRunGprs` |
| `kVmExitMmio` | a load or store where nothing is mapped, or a store to read-only memory | `mmio_size`, `mmio_write`, `mmio_data` tell it; `kVmRunMmio` completes it (`load` for a load) and steps over the instruction |
| `kVmExitMsr` | MRS, MSR or a system instruction that traps, but no read of an ID register (`esr` has the register, `mmio_write` and `mmio_data` an MSR) | emulates it; `kVmRunMmio` completes it (`load` for MRS). For an undefined instruction it sets the registers of the exception instead (`kVmSetRegs`) |
| `kVmExitHlt` | WFI | waits for what it would inject |
| `kVmExitIntr` | a host interrupt, `limit_us`, `kVmKick`, the guest's virtual timer | looks at `timer_fired`, runs again |
| `kVmExitVendor` | all else (an SError as well) | `esr`, `far`, `hpfar` |

The access of `kVmExitMmio` is what the syndrome describes (ISV: size, register, sign extension, 32 or 64 bits of the
register). Accesses it does not describe, as those with writeback, pairs and FP registers, exit with `mmio_size` 0; the
kernel does not read the guest's instruction. The address of a store to read-only memory comes from a translation of
the faulting address by the guest's own first stage (`AT S1E1R`), since `HPFAR_EL2` does not hold it.

Interrupts are the two lines of the CPU as levels: `irq_set` and `irq_clear` with `kVmRunIrqs` change `kVmIrqIrq` and
`kVmIrqFiq` (`HCR_EL2.VI`, `VF`). The interrupt controller of a guest is the caller's: nothing is mapped where the guest
has its GIC, so its accesses exit. A guest uses the virtual timer (`cntv_ctl_el0`, `cntv_cval_el0` and `cntvoff` of
`VmRegs`). Its interrupt, PPI 27 of the host, ends the run, and `timer_fired` of every exit tells whether the timer's
output is high; as long as it is, the host keeps PPI 27 disabled so that the guest can run and lower it. The host
itself uses the physical timer and reads the virtual count with an offset of 0, which the stub restores. While the
caller does not run the guest (WFI), the virtual timer does not interrupt: the caller takes its registers
(`kVmGetRegs`) and waits itself. A guest that uses the physical timer has it from the caller: its registers
(`CNTP_CTL_EL0`, `CNTP_CVAL_EL0`, `CNTP_TVAL_EL0`) exit with `kVmExitMsr`.

[vrtl's AArch64 machine](vrtl.md#the-aarch64-machine) is the user of it: PSCI, a GICv2 and devices in user space.

Test it in QEMU with `make ARCH=aarch64 run QEMU_EXTRA='-machine virt,virtualization=on'` (also with
`gic-version=3`); without the option the kernel starts in EL1 and `vmtest` prints `SKIP`.
`scripts/test-kexec.py --arm64 2 --el2` runs the guest again after each `kexec`.

Not there yet: a GIC for guests in the kernel (list registers, the virtual CPU interface), VMIDs per VM, SVE, pointer
authentication and memory tagging in guests (the ID registers hide them), AArch32 at EL1, more than 40 bits of guest physical address, device memory in a
guest, PCI passthrough, guests on Apple hosts, and a CPU that comes back from a PSCI power-down state (the stub is
not installed again, and `kVmRun` fails on that CPU from then on). Tested in QEMU (TCG) only, with `-cpu cortex-a57` and `-cpu max`, GICv2 and GICv3 (vrtl's
machine with up to four vCPUs on GICv2 only). QEMU has no caches and no TLB conflicts, so these parts have not been tested: the cache maintenance around the
stub and for executed pages, the answer to a TLB conflict abort (flush and run again) after a page of 2 MiB became a
table, and the start of a secondary CPU in EL2 through the Raspberry Pi 4 spin table. The boot code now also sets up
`ICC_SRE_EL2`, `MDCR_EL2`, `HSTR_EL2`, `SCTLR_EL2` and `VTTBR_EL2` when it starts in EL2, which QEMU does not need.
