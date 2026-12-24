# 32-bit MIPS: `mipsel` and `mips`

`ARCH=mipsel` (little endian) and `ARCH=mips` (big endian) build krnl for MIPS32r2 with the o32
ABI. Both share one HAL, `hal/mips`: the CPU part in `hal/mips/common`, one directory per
board next to it. `PLATFORM=malta` is the default and the one that runs in QEMU.

| Platform | Machine | State |
|---|---|---|
| `malta` | MIPS Malta, GT-64120 system controller, PIIX4 | self-test passes in QEMU for both byte orders |

## Build and run

    make ARCH=mipsel run          # QEMU malta, 24Kf, virtio-blk and pcnet on PCI
    make ARCH=mips run            # the same, big endian (qemu-system-mips)
    bash scripts/test.sh mipsel   # self-test

The kernel is built with `-msoft-float`, user programs with `-mhard-float` (FR=0: 16 doubles in
the even registers). rivr compiles the tools on the disk with the targets `mipsel-krnl` and
`mips-krnl`, and the shader JIT uses the same backend.

## Memory layout

| Range | Use |
|---|---|
| 0x00100000 – 0x7fffefff | user window; programs link at 0x10000000 (`user/user32.ld`) |
| 0x80000000 – 0x9fffffff | KSEG0: kernel and direct map of RAM (`phys_map_base`) |
| 0xa0000000 – 0xbfffffff | KSEG1: devices, uncached |

Only RAM below 512 MiB is used: the kernel reaches physical memory through KSEG0 alone. Device
memory above that range gets no mapping in the kernel; user drivers map it through their page
tables.

## CPU handling

- **Page tables**: a directory of 1024 pointers to tables of 1024 words in EntryLo format. The TLB
  refill handler at the vector 0x80000000 loads the pair for the faulting address from the
  current directory; an invalid entry leads to the general handler, which reports the fault to
  the kernel. After a change of a mapping the HAL probes the TLB and rewrites that entry.
- **Address spaces**: 8-bit ASIDs with a generation; a new generation flushes the TLB.
- **Traps**: one frame layout (`frame.h`) for all exceptions. A trap from user mode switches to
  the kernel stack of the task; interrupts are only enabled in the kernel inside `wait`, and one
  that arrives just before `wait` moves the EPC back so that the idle loop looks again.
- **Timer**: CP0 Count and Compare on IP7 where the platform says so. Count has 32 bits; the HAL
  extends it and never programs more than half a wrap ahead. A Compare value that Count has
  passed during the write is set again, further ahead.
- **FPU**: saved and restored with the task. Operations the FPU does not implement end the task
  with a fault; there is no emulator.
- **Thread pointer**: the UserLocal register where Config3 has it; else `rdhwr $3, $29` traps and
  the HAL returns the value. This also runs in a delay slot.
- **Caches**: line sizes from Config1 and Config2. A data cache with ways larger than a page can
  alias; the HAL only reports this at boot and does not colour pages.
- **Single CPU**: more cores are not started.

## Dynamic linking

A MIPS shared object has no relocation entries for its GOT. `ld.so` adds the load address to the
local entries and resolves one entry for each dynamic symbol from `DT_MIPS_GOTSYM` on
(`relocate_mips_got` in `user/ldso/main.cc`); mips64 uses the same code. All symbols are bound at
load time. ld.lld starts MIPS programs at `__start` by default, so dynamic programs are linked
with `-e _start`.

## Malta

- **PCI**: GT-64120 at 0x1be00000, configuration through its address and data registers. Memory
  windows 0x10000000 – 0x17ffffff and 0x18200000 – 0x1bdfffff map 1:1, I/O ports appear at
  0x18000000. The kernel assigns memory BARs; the HAL assigns I/O BARs from port 0x2000 on,
  as the firmware is not run in QEMU.
- **Interrupts**: the i8259 pair of the PIIX4 on IP2; the acknowledge cycle is a read of the
  GT-64120 register 0xc34. PCI interrupts are level triggered (ELCR) and routed as Linux does in
  `arch/mips/pci/fixup-malta.c`.
- **Timer rate**: measured against channel 0 of the i8254 at boot.
- **Console**: the 16550 at port 0x3f8, interrupt 4. Clock: MC146818.
- **Boot**: `-kernel` passes the YAMON arguments: `argc`, `argv`, and an environment of name and
  value pairs with `memsize`.
- **Reset and power off**: SOFTRES register, PIIX4 power management.

## Byte order

The registers of the GT-64120 are little endian. Its PCI command register selects the byte swap
of the PCI windows: off on the little-endian build, on for the big-endian one, as Linux sets it.
Device memory and ports then read in PCI (little-endian) order through the helpers of
`include/abi`, which the drivers use on every architecture. Configuration data of the
controller itself (bus 0, device 0) comes in little-endian order, that of all other devices in
CPU order; `pci_read32` and `pci_write32` in `hal/mips/malta/hal.cc` hold the two cases.
