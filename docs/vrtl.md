# vrtl: Virtual Machines

`vrtl` runs DOS programs, Linux and krnl in virtual machines, on the kernel's VM interface (`OpCode::kVm`,
`include/abi/vm.h`). Only root may create virtual machines.

```
vrtl [-m MiB] -kernel FILE [-append ARGS] [-initrd FILE] [-disk FILE[,ro]]... [-net user]
vrtl FILE.com [ARGS]
```

`-kernel` takes a Linux bzImage (boot protocol 2.02 or later, entered in 32-bit protected mode), which krnl's own bzImage
is too, or a 32-bit Multiboot ELF file. The guest's first serial port is the terminal:

```
vrtl -m 64 -kernel bzImage -append 'console=ttyS0'
vrtl -m 128 -kernel krnl.bzImage -disk root.img -append root=/dev/blk0
```

`-disk` takes an image or a block device of the host, with `,ro` read-only.
`-net user` connects the guest to the network of the host, see below.

Ctrl-A x ends the guest, Ctrl-A Ctrl-A sends a Ctrl-A. `vrtl` returns the exit code of a DOS program.

## Backends

| Backend | Kernel | Guests |
|---------|--------|--------|
| VM86 | `x86` | DOS programs: real mode, up to 1 MiB + 64 KiB |
| AMD SVM + NPT | `x86_64` | all, 64-bit krnl included |
| Intel VT-x + EPT | `x86_64` | all; without unrestricted guest (before Westmere) real mode runs as VM86, and unpaged protected mode on an identity map |

The CPU runs all guest code; `vrtl` decodes only the `MOV` instructions that access addresses without a device. A
backend for hosts without such a CPU mode has to translate the code: it shall lower it to RIR and use rivr's native JIT.

## The machine

One CPU, RAM from address 0, two 8259A, the 8254 with port 0x61, a 16550 at COM1, the CMOS clock and an 8042 without a
keyboard. The register definitions are those of krnl's drivers (`include/hw/`). There is no local APIC or ACPI, and
CPUID tells so. Each disk is a legacy VirtIO device on the PCI bus (configuration mechanism #1, I/O ports from 0xC000,
level-triggered interrupts 11, 10, 9 and 5). A request is carried out while the guest waits at its notification. Ports and addresses without a device read as ones. CPUID leaf 0x40000010 has the TSC frequency in
kHz. A guest ends the VM by a reset (8042, port 0xCF9 or 0x92, triple fault), by HLT with interrupts off, or by a write of
0x2000 to port 0x604.

DOS programs get a PSP with the command line and the functions of INT 10h, 16h, 1Ah, 20h, 21h and 29h that console
programs use; there are no file functions. Each vector points to a stub of an `OUT` and `IRET`, and `vrtl` performs the
service at that `OUT`: the same way on every backend.

## Network

`-net user` adds a VirtIO network card on a network of its own, 10.0.3.0/24. `vrtl` is the router there (10.0.3.2) and
gives the guest the address 10.0.3.15 and the name server 10.0.3.3 by DHCP. It ends the guest's TCP connections and UDP
flows and carries their data over sockets of the host, which needs neither rights nor configuration there. 10.0.3.2 also
stands for the host itself (its 127.0.0.1), 10.0.3.3 for the name server of the host.

Nobody can connect to the guest. ICMP echo is answered by the router only, and there is no IPv6. The card takes checksums
and segmentation (TSO) off the guest. The network is not the usual 10.0.2.0/24 as krnl itself often runs in it.

## Interrupts and time

`kVmRun` returns with every exit, whether the guest can take an interrupt (`irq_ready`). `vrtl` injects the PIC's vector
then, and asks for an exit as soon as it can take one otherwise (`kVmRunIrqWindow`). `limit_us` ends a run at the next
tick of the guest's timer. HLT waits in `poll()` for that tick or for input of
the terminal and the network. While the guest runs, input is looked for each 10 ms, and each 200 us as long as some comes.

Each exit reads the kernel's clock. With the HPET under an emulator that alone costs some 50 us, and a guest that reads
the PIT in each tick makes no progress. Give the outer krnl the option `tsc` there.

## Test

```
make ARCH=x86_64 INTERACTIVE=1 build/x86_64-efi/krnl.bzImage build/x86_64/user/ext2_{vrtl,cat,fetch,ping}.elf
scripts/test-vrtl.py --linux bzImage                     # SVM in QEMU, nested in KVM
scripts/test-vrtl.py --linux bzImage --accel tcg --cpu max   # SVM emulated by QEMU
scripts/test-vrtl.py --linux bzImage --bochs .../bin/bochs   # VT-x emulated by Bochs
scripts/test-vrtl.py --linux bzImage --bochs .../bin/bochs --bochs-cpu corei5_lynnfield_750   # no unrestricted guest
make ARCH=x86 INTERACTIVE=1 build/x86-pc-bios/krnl.elf build/x86/user/ext2_{vrtl,cat}.elf
scripts/test-vrtl.py --arch x86                          # VM86
```

Bochs has to be configured with `--enable-x86-64 --enable-cpu-level=6 --enable-pci --enable-avx --enable-vmx=2
--with-nogui`. VT-x has not run on a real Intel CPU yet.

`tests/vrtl/mk_linux.sh LINUX-SOURCE OBJECT-DIR` builds the Linux guest: a small i386 kernel with
`tests/vrtl/init.c` as its only program.
