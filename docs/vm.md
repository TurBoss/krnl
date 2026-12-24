# Virtual machines: the kernel interface

`OpCode::kVm` ([include/abi/vm.h](../include/abi/vm.h)) is one interface for the hardware virtualization of each
architecture. What all share: a VM is a descriptor, its memory are shared memory objects mapped at guest physical
addresses (`kVmMapMem`, lazily filled ones without an exit), vCPUs are numbered (`kVmCreateVcpu`), a thread runs one with
`kVmRun` until it exits with a reason, and another thread ends that run with `kVmKick`. `kVmQuery` tells the backend and
its capabilities.

The registers (`VmRegs`), the exits (`VmExit`) and the block of `kVmRun` (`VmRun`) are those of the host's architecture
alone: a guest is of the architecture of its host, and no structure describes another one's registers.
`vm_x86.h`, `vm_riscv.h`, `vm_arm64.h` and `vm_ppc64.h` define them. The kernel's common code (`kern/ipc.cc`) uses of them only the reason, the
address of an access to absent memory and whether it writes.

| Architecture | Backend | Guests | Tables |
|---|---|---|---|
| `x86` | VM86, VT-x | real mode, ring 3 for DPMI; with VT-x protected mode | shadow or EPT |
| `x86_64` | AMD SVM, VT-x | real, protected and long mode | NPT, EPT |
| `riscv64` | H extension | supervisor and user mode (VS, VU) | Sv39x4 |
| `aarch64` | EL2 | EL1 and EL0 | stage 2, 4 KiB granule |
| `ppc64` (`pseries`) | nested PAPR | privileged and problem state, real mode or radix | partition-scoped radix tree |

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
switch or EL1 would need EL2 for: EL2 and EL3, AArch32 at EL1, the system registers of a GIC (but for a guest with the
kernel's GICv3, below), RAS, SVE, SME, MPAM, AMU,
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
| `kVmExitHlt` | WFI; not with the kernel's interrupt controller | waits for what it would inject |
| `kVmExitIntr` | a host interrupt, `limit_us`, `kVmKick`, the guest's virtual timer; with the kernel's interrupt controller `limit_us` and `kVmKick` alone | looks at `timer_fired`, runs again |
| `kVmExitVendor` | all else (an SError as well) | `esr`, `far`, `hpfar` |

The access of `kVmExitMmio` is what the syndrome describes (ISV: size, register, sign extension, 32 or 64 bits of the
register). Accesses it does not describe, as those with writeback, pairs and FP registers, exit with `mmio_size` 0; the
kernel does not read the guest's instruction. The address of a store to read-only memory comes from a translation of
the faulting address by the guest's own first stage (`AT S1E1R`), since `HPFAR_EL2` does not hold it.

Without the kernel's interrupt controller, interrupts are the two lines of the CPU as levels: `irq_set` and `irq_clear` with `kVmRunIrqs` change `kVmIrqIrq` and
`kVmIrqFiq` (`HCR_EL2.VI`, `VF`). The interrupt controller of a guest is the caller's: nothing is mapped where the guest
has its GIC, so its accesses exit. A guest uses the virtual timer (`cntv_ctl_el0`, `cntv_cval_el0` and `cntvoff` of
`VmRegs`). Its interrupt, PPI 27 of the host, ends the run, and `timer_fired` of every exit tells whether the timer's
output is high; as long as it is, the host keeps PPI 27 disabled so that the guest can run and lower it. The host
itself uses the physical timer and reads the virtual count with an offset of 0, which the stub restores. While the
caller does not run the guest (WFI), the virtual timer does not interrupt: the caller takes its registers
(`kVmGetRegs`) and waits itself. A guest that uses the physical timer has it from the caller: its registers
(`CNTP_CTL_EL0`, `CNTP_CVAL_EL0`, `CNTP_TVAL_EL0`) exit with `kVmExitMsr`.

### The interrupt controller

`kVmQuery` offers a GIC of the version of the host's with `kVmCapGicV2` or `kVmCapGicV3`
([hal/common/arm_vgic.h](../hal/common/arm_vgic.h)). A GICv3 host always has one; a GICv2 host where the device tree
(the third and fourth `reg` and `interrupts` of the GIC's node) or the MADT tells the virtual interface control block (GICH), the
virtual CPU interface (GICV) and the maintenance interrupt.

| Operation | Arguments | |
|---|---|---|
| `kVmCreateIrqChip` | `aux[0]` distributor, `aux[1]` CPU interface (GICv2) or redistributors (GICv3, two frames of 64 KiB for each vCPU, in the order of the vCPUs), `aux[2]` interrupts | once for a VM, before or after its vCPUs. Addresses of pages; the interrupts include the 32 private ones of a CPU and are a multiple of 32, 64 to 992. `kErrNotImpl` without the capability, `kErrExists`, `kErrInval` |
| `kVmSetIrq` | `aux[0]` interrupt, `aux[1]` level, `aux[2]` vCPU of a private interrupt (16 to 31) | from any thread: the level of a line. SGIs, the virtual timer's interrupt 27 and interrupts the controller does not have are `kErrInval` |

The distributor, and the redistributors of a GICv3, are emulated in the kernel: an access to them is no exit to the
caller. The CPU interface is the hardware's. On a GICv2 host the second stage maps GICV where the guest has its CPU
interface (device memory), and the kernel copies `GICH_HCR`, `GICH_VMCR`, `GICH_APR` and the list registers around
each run; on a GICv3 host the guest uses `ICC_*_EL1`, which the CPU turns to the virtual interface (`HCR_EL2.IMO`,
`FMO`), and the stub switches `ICH_HCR_EL2`, `ICH_VMCR_EL2`, `ICH_AP0R<n>_EL2`, `ICH_AP1R<n>_EL2` and `ICH_LR<n>_EL2`,
as many as `ICH_VTR_EL2` tells. A GICv3 guest has no memory-mapped CPU interface: `ICC_SRE_EL1` reads as 7 and ignores
writes (the stub clears `ICC_SRE_EL2.Enable` while a guest runs, so the register traps), `ID_AA64PFR0_EL1.GIC` is 1,
and `ICC_SGI1R_EL1` and `ICC_SGI0R_EL1` trap to the kernel, which sends the SGIs. `GICD_CTLR` has `ARE` and `DS` set;
vCPU `n` is the CPU with `Aff0 = n % 16`, `Aff1 = n / 16` (`abi::vm_gic_affinity()`), which the caller puts into
`mpidr_el1`. So a GICv3 guest has as many vCPUs as `max_vcpus` says, a GICv2 guest 8.

The state of an interrupt (enabled, group, priority, edge or level, target or route, the level of its line, a latched
edge, active, the senders of a GICv2's SGI) is the kernel's, under a lock of the VM. Before each entry the kernel fills
the list registers of the vCPU from it: what is active there, then what is pending for this vCPU by priority; after
each exit it takes back what they have become. A level-triggered interrupt has the EOI maintenance bit: when the guest
ends it, the maintenance interrupt ends the run and the line is looked at again (IHI 0048B, 5.2.2). Where more is
pending than there are list registers, all of them have that bit. A change that another vCPU has to see (a line, an
SGI, a write to the distributor) ends its run with an interrupt between the host's CPUs, or lets its thread go on.
SPIs go to the first CPU of `GICD_ITARGETSR` or to that of `GICD_IROUTER` (no 1 of N), private interrupts are levels,
and the priority has as many bits as the host's virtual interface.

The virtual timer's interrupt 27 is the kernel's: its output is the level of that line, at each entry and while the
vCPU waits. With the controller a caller sees neither WFI nor the host's interrupts. After WFI the kernel holds the
thread in `kVmRun` (it waits; it does not run) until the vCPU has an interrupt that its CPU interface would signal,
its virtual timer is due, `limit_us` has passed (`kVmExitIntr`) or `kVmKick` names it; `kVmRunWait` of a `kVmRun` starts
with such a wait (PSCI `CPU_SUSPEND`). After a host interrupt the call is repeated in place. The physical timer stays
the caller's, which tells its interrupt 30 with `kVmSetIrq`. `kVmRunIrqs` has no effect on such a VM.

[vrtl's AArch64 machine](vrtl.md#the-aarch64-machine) is the user of it: PSCI and devices in user space.

Test it in QEMU with `make ARCH=aarch64 run QEMU_EXTRA='-machine virt,virtualization=on'` (also with
`gic-version=3`); without the option the kernel starts in EL1 and `vmtest` prints `SKIP`.
`scripts/test-kexec.py --arm64 2 --el2` runs the guest again after each `kexec`.

Not there yet in the interrupt controller: its state in `VmRegs` (no way to save or set it), `ICC_ASGI1R_EL1` (exits
with `kVmExitMsr`), 1 of N routing, `GICR_WAKER` and `GICR_CTLR` (read as zero), LPIs and an ITS, a GICv2 guest on a
GICv3 host, the running priority in the decision to wait after WFI (a pending interrupt of any priority below the
mask ends the wait), list registers that keep the timer's interrupt without the maintenance exit at its end
(`ICH_LR.HW`), and more than 16 list registers of a GICv2 host (the others stay unused).

Not there yet: VMIDs per VM, SVE, pointer
authentication and memory tagging in guests (the ID registers hide them), AArch32 at EL1, more than 40 bits of guest physical address, device memory in a
guest, PCI passthrough, guests on Apple hosts, and a CPU that comes back from a PSCI power-down state (the stub is
not installed again, and `kVmRun` fails on that CPU from then on). Tested in QEMU (TCG) only, with `-cpu cortex-a57` and `-cpu max`, GICv2 and GICv3 (vrtl's
machine with four vCPUs on both, with 18 on GICv3; QEMU has four list registers). QEMU has no caches and no TLB conflicts, so these parts have not been tested: the cache maintenance around the
stub and for executed pages, the answer to a TLB conflict abort (flush and run again) after a page of 2 MiB became a
table, and the start of a secondary CPU in EL2 through the Raspberry Pi 4 spin table. The boot code now also sets up
`ICC_SRE_EL2`, `MDCR_EL2`, `HSTR_EL2`, `SCTLR_EL2` and `VTTBR_EL2` when it starts in EL2, which QEMU does not need.

## PowerPC

On `pseries` the kernel is a guest itself, in privileged state without MSR[HV]. Where its hypervisor offers the nested
PAPR interface (the `H_GUEST_*` hypercalls, "API v2" of Linux' `Documentation/arch/powerpc/kvm-nested.rst`), the kernel
runs guests through it ([hal/common/papr_nested.h](../hal/common/papr_nested.h)): at boot it asks with
`H_GUEST_GET_CAPABILITIES` and takes the processor modes both sides have with `H_GUEST_SET_CAPABILITIES`. The hypervisor
above keeps the registers of a vCPU and switches the world in `H_GUEST_RUN_VCPU`; the kernel passes registers in guest
state buffers, which it builds element by element (`kVmGetRegs` and `kVmSetRegs` are one hypercall for all of
`VmRegs`, an exit returns the few registers of its kind).

A guest has a partition-scoped radix tree of the kernel, in the layout of Power ISA 3.0 Book III: 52 bits of guest
real address, a root of 2^13 entries and three levels of 2^9, leaves of 4 KiB and 2 MiB, entries big endian.
[hal/common/ppc_radix_guest.h](../hal/common/ppc_radix_guest.h) has the tree, the walk of a guest's own
process-scoped tree, the decoder and the classification of exits, without any hypercall: a world switch by `hrfid` on
PowerNV can use it as it is. The guest starts in real mode at address 0 with the registers of `kVmSetRegs`; with
`VmRegs::process_table` (the value a guest passes to `H_REGISTER_PROC_TBL`) it turns its translation on.

| Exit | When | What the caller does |
|---|---|---|
| `kVmExitVmmcall` | `sc 1` (trap 0xc00), with `r[]` = r3 .. r12 | the hypercall of the guest; results in `r[]` with `kVmRunGprs`. `nia` is behind the instruction already |
| `kVmExitMmio` | a load or store where nothing is mapped, or a store to read-only memory (0xe00); an instruction fetch there (0xe20, size 0) | `mmio_size`, `mmio_write`, `mmio_data` tell it; `kVmRunMmio` completes it (`load` for a load) and steps over the instruction |
| `kVmExitIntr` | the hypervisor's decrementer (0x980): a host interrupt, `limit_us`, `kVmKick` | runs again |
| `kVmExitVendor` | all else, as an instruction the hypervisor has to emulate (0xe40, `heir`) or a facility that is off (0xf80, `hfscr`) | `trap`, `nia`, `msr`, `hdar`, `hdsisr`, `asdr` |

No hypercall reads the memory of a guest (QEMU answers `H_GUEST_CAPABILITIES_COPY_MEM` with "not supported"), so for an
access the kernel reads the instruction itself: it walks the guest's process table and tree for the address in `nia`
(or takes it as real with MSR[IR] off), reads the word through the partition-scoped tree, and decodes the integer
loads and stores of the D, DS and X forms: `lbz` .. `ld`, `stb` .. `std`, the algebraic `lha` and `lwa`, the forms with
update and the byte-reversed ones. `mmio_data` is the value of the register (reversed for a byte-reversed store) and
`load` the value read, as numbers: MSR[LE] of the guest tells the order of their bytes in memory. The kernel completes
the access with the update of the base register and the sign extension. Other instructions that reach a device
(floating point, vector, `lmw`, string and atomic ones) and an access whose address does not match the decoded one exit
with `mmio_size` 0.

Interrupts are levels, changed by `irq_set` and `irq_clear` with `kVmRunIrqs`. `kVmIrqExt` is the external interrupt:
the kernel delivers it itself, as the CPU would (SRR0, SRR1, MSR and the vector at 0x500 by LPCR[AIL]), when a run
starts with MSR[EE] on. While the guest has it masked, LPCR[MER] asks the hypervisor for it, and since QEMU never
delivers a mediated interrupt, such a run also ends after a millisecond for another look. `kVmIrqDec` is the guest's
own decrementer: set makes it negative, which interrupts the guest as long as it does not load DEC again (ISA 3.0: a
level), clear loads its largest value. The guest's DEC runs by itself otherwise, also while the vCPU does not run:
`VmRegs::dec_expiry` is the timebase value at which it becomes negative, for the wait of an idle guest, and
`tb_offset` the difference of the guest's timebase to the host's (`VmCaps::counter_hz` is its rate).

There is no instruction of an idle guest that exits: a guest calls its hypervisor (`H_CEDE`), which is the caller.

Test it in QEMU with `make ARCH=ppc64 PLATFORM=pseries NESTED=1 run` (`-machine pseries,cap-nested-papr=on -cpu
power10`); without it (`-cpu power8`) `vmtest` prints `SKIP`. The test guest
([tests/vmtest/guest_ppc64.h](../tests/vmtest/guest_ppc64.h)) prints through a hypercall, stores to its RAM, to a device
and to read-only memory with `stw`, `std`, `stwu` and `sthbrx`, loads with `lbz`, `lha`, `lwbrx` and `lhz`, adds
floating-point numbers, takes an external interrupt that was raised while it had it masked, its own decrementer and an
injected one, turns its translation on (a process table and tree which the test builds) and reaches a device at 4 GiB
through it, and spins until `limit_us` ends the run.

What QEMU 11.1 does, as read in its source and seen in the test:

- Its nested PAPR needs `-cpu power9` or later with TCG. The partition table must have 52 bits and the process table
  4 KiB or 16 MiB, vCPU ids must be consecutive, the run buffers at most 16 KiB; some other values end QEMU with an
  assertion. The size of the output buffer (element 0x0002) is guest-wide but answered for an existing vCPU only.
- At an exit it stores the timebase minus DEC as the expiry of DEC, for the guest and for the host, so both come back
  with DEC negated. The kernel finds that out with one run of a guest of its own (ended by the hypervisor's decrementer
  at once) and then keeps the guest's expiry itself, read after each exit and set before each run; the host's
  decrementer is loaded again after each run.
- It forgets all translations at each entry and exit and refuses `H_RPT_INVALIDATE` ("no support in TCG").

Not there yet: a hypercall that invalidates the translations of a guest after its tree changed (its arguments could not
be checked against a specification, and QEMU needs none: on another hypervisor a page that was unmapped or made
read-only may stay usable), more than one CPU (the `pseries` port starts one), an interrupt controller for guests
(XICS or XIVE are the caller's hypercalls), transactional memory, hashed page tables in guests, prefixed loads and
stores to devices, and the deletion of guests a kernel before `kexec` left. PowerNV (`hrfid`, PTCR, LPIDR) has no
backend yet. Book3E hypervisors (e5500, e6500) are not planned as long as nothing emulates them: QEMU has none of the
guest registers (LPIDR, MSRP, GSRR0, GIVPR are invalid SPRs there) and `ehpriv` is an illegal instruction. Tested in
QEMU (TCG) only, with `-cpu power9` and `-cpu power10`, big endian, one vCPU; which real hypervisors offer the
interface has not been verified.
