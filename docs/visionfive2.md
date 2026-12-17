# VisionFive 2 (StarFive JH7110) Port

Copyright (C) 2026 René Rebe <rene@exactco.de>
SPDX-License-Identifier: GPL-2.0-only

`hal/riscv64/visionfive2/` is the first board port beyond QEMU `virt`. It brings up the
microkernel, user space, SMP and the real-time scheduler on the 4× SiFive U74 cores and
has not been run on a board yet.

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
- `build/riscv64-visionfive2/vf2.itb` — U-Boot FIT image (`load`/`entry` `0x48000000`), built by
  `scripts/mkfit.py` from `scripts/vf2.its.in` with `dtc`

`make ... run` refuses to launch QEMU for this platform and prints the image path.
The QEMU `virt` target (`PLATFORM=qemu-virt`, the default) is unchanged.

## Booting

1. Copy `vf2.itb` to the FAT partition of the boot SD card (e.g. `/boot/vf2.itb`).
2. From U-Boot (serial console 115200 8N1):

```
fatload mmc 0:1 0x84000000 vf2.itb
bootm 0x84000000
```

`bootm` loads the kernel to `load` (`0x48000000`) and enters it in S-mode with `a0` = boot
hart id and `a1` = U-Boot's device tree, as `start.S` expects. OpenSBI stays resident in the
low DRAM; the HAL reserves everything from `0x40000000` through the aligned kernel end plus
the DTB and any `/reserved-memory` nodes, so only the remaining RAM reaches the page
allocator.

## What the HAL does

- Parses the device tree with `include/hal/fdt.h`: memory ranges, `timebase-frequency`,
  DW-APB UART and PLIC base/IRQ, and disabled CPUs (via `hal/common/fdt_cpus.h`).
- Maps `[0, 0x40000000)` as supervisor MMIO in the identity map, DRAM from `0x40000000`
  with 2 MiB pages, and all RAM into the kernel direct map (Sv48 if supported, Sv39
  otherwise; the U74 uses Sv39).
- Drives the DW-APB UART with 32-bit accesses at stride 4 (THR `+0x00`, LSR `+0x14`) and
  advertises `kConsoleDwApbMmio` to `cons-srv`.
- Routes PLIC IRQs with the JH7110 S-mode context (`2 * hw_hart` of the boot hart); all
  external IRQs stay on logical CPU 0 for now.
- Enables `scounteren.TM` on all harts so user mode can read `rdtime`.
- Disables PCIe and VirtIO; there is no Goldfish RTC, so `/dev/rtc` and the real-time clock
  stay at the epoch until an RTC driver exists.

## Testing without hardware

- Host device-tree check: compile `include/hal/fdt.h` with a host compiler and parse a
  mainline VisionFive 2 DTB (from Linux `arch/riscv/boot/dts/starfive` via `dtc`). Expected:
  memory `0x40000000`/size, `/cpus` timebase 4000000, UART `0x10000000` IRQ 32, PLIC
  `0x0c000000` ndev 136, 4 CPUs (hw ids 1..4).
- `scripts/test.sh riscv64` runs the full QEMU `virt` check (the QEMU HAL shares the
  kernel and user space).
- `bench_rt` is embedded in `/boot` (and `/ext2/bin`) to measure the RT loop as soon as the
  board boots.

## Real-time support

See `docs/scheduling.md`. In short: `kSetSched` (opcode 62) sets FIFO real-time priority
1..8 on a task (uid 0 or `kCapSuper`), `kSetAffinity` pins it to a CPU, and `kSleepAbs`
(opcode 62) blocks to an absolute deadline in raw timer ticks (read with `rdtime`, which
is 4 MHz = 250 ns on this board). `/dev/time` reports `freq_hz` and `now` for conversion.
