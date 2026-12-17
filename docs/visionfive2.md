# VisionFive 2 (StarFive JH7110) Port

Copyright (C) 2026 René Rebe <rene@exactco.de>
SPDX-License-Identifier: GPL-2.0-only

The first board port beyond QEMU `virt`. It brings up the microkernel, user space, SMP and
the real-time scheduler on the 4× SiFive U74 cores.

## Shared HAL

All RISC-V boards use `hal/riscv64/common/`: boot entry, traps, linker script, page tables,
SBI, PLIC, UART and PCIe ECAM. `platform.h` reads the board from the device tree: RAM, timer
frequency, the 16550 compatible UART with `reg-shift` and `reg-io-width`, and the PLIC with
the supervisor context of the boot hart from `interrupts-extended`. A board adds

- `hal/riscv64/<board>/board.cc`: name, values for a missing device tree, and devices only it
  has, such as the VirtIO slots and the Goldfish RTC of QEMU,
- its link address `KRNL_BASE` in the `Makefile`.

## Hardware

| | |
|---|---|
| CPU | 4× SiFive U74 (RV64GC, Sv39, `Zba`/`Zbb`) on harts 1..4; S7 hart 0 is `status = "disabled"` and runs OpenSBI in M-mode |
| RAM | 2/4/8 GiB from `0x40000000` (from the device tree) |
| Console | UART0 at `0x10000000`, Synopsys DW-APB UART (`snps,dw-apb-uart`, `reg-shift = 2`, `reg-io-width = 4`), IRQ 32, 115200 8N1 |
| Interrupts | PLIC at `0x0c000000`, `sifive,plic-1.0.0`, 136 sources. `interrupts-extended` has cpu0 M at context 0, then M/S pairs for harts 1..4; the U74 S-mode context is `2 * hw_hart` |
| Timer | `/cpus/timebase-frequency = <4000000>` (250 ns) |
| Not supported yet | SD/eMMC, GMAC Ethernet, USB, PCIe (ECAM at `0x9_40000000` is outside the milestone-1 map), display/GPU, GPIO/PWM, RTC |

## Building

```sh
make ARCH=riscv64 PLATFORM=visionfive2 all
```

Outputs:

- `build/riscv64-visionfive2/krnl.elf` — linked at `0x48000000`
- `build/riscv64-visionfive2/krnl.bin` — flat kernel image
- `build/riscv64-visionfive2/visionfive2.dtb` — board device tree, built with `dtc` from the
  vendored mainline JH7110 sources in `hal/riscv64/visionfive2/dts/`, so the build needs no
  Linux tree. The memory node says 8 GiB; U-Boot is expected to enter the real size. Compare
  `usable_kib` in the boot log on 2 and 4 GiB boards, and adjust `visionfive2.dts` if it is wrong
- `build/riscv64-visionfive2/vf2.itb` — U-Boot FIT image with kernel (`load`/`entry`
  `0x48000000`) and FDT (`load` `0x46000000`), built by `scripts/mkfit.py` from
  `scripts/vf2.its.in` with `dtc`

`make ... run` refuses to launch QEMU for this platform and prints the image path.
The QEMU `virt` target (`PLATFORM=qemu-virt`, the default) is unchanged.

## Booting

The stock U-Boot bootcmd looks for partition 3 (`vf2_uEnv.txt`/extlinux), so with a plain
FAT card boot it manually. Boot mode pins (RGPIO_1, RGPIO_0): QSPI flash = 0, 0 (both jumpers
installed/on), SDIO 3.0 = 0, 1, eMMC = 1, 0, UART = 1, 1. Use QSPI flash mode.

1. Copy `vf2.itb` to the FAT partition of the microSD card (root of the partition).
2. From the stock U-Boot prompt (serial console 115200 8N1):

```
mmc list
fatload mmc 1:1 0x84000000 vf2.itb
bootm 0x84000000
```

Stock U-Boot numbers the SD card as `mmc 1` (`sdio1@16020000: 1 (SD)`) and eMMC as `mmc 0`;
`mmc list` shows which is current. `bootm` loads the kernel to `0x48000000` and the FDT to
`0x46000000`, then enters the kernel in S-mode with `a0` = boot hart id and `a1` = FDT
address, as `start.S` expects. OpenSBI stays resident in the low DRAM; the HAL reserves
everything from `0x40000000` through the aligned kernel end plus the DTB and any
`/reserved-memory` nodes, so only the remaining RAM reaches the page allocator.

## What the HAL does

- Reads the platform and the CPUs from the device tree, and the kernel command line from
  `/chosen/bootargs`, which U-Boot sets from its `bootargs` variable.
- Reserves the RAM up to the end of the kernel image, the device tree, its memory reservation
  block and all ranges of `/reserved-memory`.
- Maps `[0, 0x40000000)` as supervisor MMIO in the identity map, DRAM from `0x40000000`
  with 2 MiB pages, and all RAM into the kernel direct map (Sv48 if supported, Sv39
  otherwise; the U74 uses Sv39).
- Drives the DW-APB UART with 32-bit accesses at stride 4 (THR `+0x00`, LSR `+0x14`) and
  advertises `kConsoleDwApbMmio` to `cons-srv`.
- Routes PLIC IRQs with the JH7110 S-mode context (`2 * hw_hart` of the boot hart); all
  external IRQs stay on logical CPU 0 for now.
- Enables `scounteren.TM` on all harts so user mode can read `rdtime`.
- Has no PCIe yet, and no clock: `/dev/rtc` stays at 2026-01-01 until an RTC driver exists.

## Testing without hardware

- `hal/riscv64/test/run.sh` checks on the host what `platform.h` reads from the device trees of
  this board and of QEMU.
- `scripts/test.sh riscv64` runs the full QEMU `virt` check (only
  `board.cc`, the link address and the 32-bit UART accesses differ).
- `bench_rt` is embedded in `/boot` (and `/ext2/bin`) to measure the RT loop as soon as the
  board boots.

## Real-time support

See `docs/scheduling.md`. In short: `kSetSched` (opcode 62) sets FIFO real-time priority
1..8 on a task (uid 0 or `kCapSuper`), `kSetAffinity` pins it to a CPU, and `kSleepAbs`
(opcode 63) blocks to an absolute deadline in raw timer ticks (read with `rdtime`, which
is 4 MHz = 250 ns on this board). `/dev/time` reports `freq_hz` and `now` for conversion.
