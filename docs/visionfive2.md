# VisionFive 2 (StarFive JH7110) Port

Copyright (C) 2026 René Rebe <rene@exactco.de>
SPDX-License-Identifier: GPL-2.0-only

The first board port beyond QEMU `virt`. It brings up the microkernel, user space, SMP and
the real-time scheduler on the 4× SiFive U74 cores, with Ethernet, microSD/FAT, USB/PCIe,
HDMI display and SSH/SCP access.

## Shared HAL

All RISC-V boards use `hal/riscv64/common/`: boot entry, traps, linker script, page tables,
SBI, PLIC, UART and PCIe ECAM. `platform.h` reads the board from the device tree: RAM, timer
frequency, the UART with `reg-shift` and `reg-io-width`, and the PLIC with the supervisor
context of the boot hart from `interrupts-extended`. A board adds

- `hal/riscv64/<board>/board.cc`: name, values for a missing device tree, board-only devices
  and hooks (VisionFive 2: HDMI reconfigure/splash, PCIe ECAM/quirks, GMAC and microSD
  platform addresses, watchdog reset), and its `KRNL_BASE` in the `Makefile`.

## Hardware

| | |
|---|---|
| CPU | 4× SiFive U74 (RV64GC, Sv39, `Zba`/`Zbb`) on harts 1..4; S7 hart 0 is `status = "disabled"` and runs OpenSBI in M-mode |
| RAM | 2/4/8 GiB from `0x40000000` (from the device tree) |
| Console | UART0 at `0x10000000`, Synopsys DW-APB UART (`snps,dw-apb-uart`, `reg-shift = 2`, `reg-io-width = 4`), IRQ 32, 115200 8N1 |
| Interrupts | PLIC at `0x0c000000`, `sifive,plic-1.0.0`, 136 sources. `interrupts-extended` has cpu0 M at context 0, then M/S pairs for harts 1..4; the U74 S-mode context is `2 * hw_hart` |
| Timer | `/cpus/timebase-frequency = <4000000>` (250 ns) |
| Display | DC8200/HDMI TX initialized by U-Boot at 1920×1080; kernel reconfigures it to native 1280×1024@60 (108 MHz pixel clock) and draws the `assets/jauria_logo_splash.png` boot splash (`hal/riscv64/visionfive2/boot_logo.S`); U-Boot's BMPs use the same Jauria logo at 120×160, while the kernel splash is pre-scaled to 80×152 so both appear the same physical size/aspect when the monitor scales the two video modes |
| GPU | PowerVR BXE-4-32 (Rogue) at `0x18000000` (1 MiB), IRQ 82, BVNC 36.50.54.182; opt-in behind the `vf2.gpu=1` / `vf2.gpu` kernel command line (and `gpu-srv`), with firmware boot running GPUInit, TQ_3D clears, hardware raster colour/depth clears and scanout present, linear RGBA8/BGRA8 programmable rasterization, FBO texture targets, hardware scissor/clipping, negated/absolute shader operands, depth/stencil test/write/clear, 2D RGBA8/BGRA8 and packed 16-bit texture sampling (up to two sampler units), fixed-function blending/colour mask and perspective-correct multi-varying/constant fragment shaders in a raster tier; scanout and unsupported GL/Vulkan state still stay on boot-fb and the software fallback, and no unsupported GL/Vulkan caps are advertised; see `docs/pvr-rogue.md` |
| Storage | microSD on SDIO1 (`0x16020000`, IRQ 75) with the DesignWare MSHC block driver in `blk/drivers/starfive-mmc`; GPT partitions appear as `/dev/blk0p*`, and partition 3 (the FAT boot volume) is auto-mounted at `/fat` rw |
| Ethernet | GMAC0 at `0x16030000`, IRQ 7, external YT8531 PHY (RGMII, vendor tuning and PCB-rev-B TX clock mux), DHCP via `net-srv` |
| USB/PCIe | pcie0 ECAM at `0x9_40000000` (pcie1 unused); U-Boot `pci enum` brings up the VL805 xHCI controller before `go` |
| SPI | SPI0 PL022 at `0x10060000` exposed as `/dev/spi0`, on the 40-pin header: pin 19 MOSI (GPIO52), pin 21 MISO (GPIO53), pin 23 SCLK (GPIO48), pin 24 CS0 (GPIO49), SPI mode 0, ~1 MHz |
| Reboot | `/dev/power` `reboot` resets via the JH7110 watchdog; `poweroff` uses SBI SRST shutdown (AXP15060 PMIC) |
| Not supported yet | eMMC, PWM, RTC (the clock-free `/dev/rtc` stays at the default epoch), GPU scanout/DRI and full GL/Vulkan acceleration (the opt-in Rogue raster tier handles linear programmable draws, depth/stencil and clears, FBO texture targets, 2D RGBA8/BGRA8 and packed 16-bit texture sampling with up to two samplers, fixed-function blending/colour mask, hardware scissor/clipping and negated/absolute operands; >2 samplers, logic/dual-source blending and non-linear texture formats still fall back to software on boot-fb; `glgears` runs at ~9 fps in the raster tier, with the remaining cost in per-draw TA/3D job execution and full-screen clear/present draws) |

## Building

```sh
make ARCH=riscv64 PLATFORM=visionfive2 INTERACTIVE=1 all
```

If `cnc_rivr` is not a sibling directory at `../cnc/cnc_rivr`, pass `CNC_DIR=/path/to/cnc_rivr`.

Outputs:

- `build/riscv64-visionfive2/krnl.elf` — linked at `0x48000000`
- `build/riscv64-visionfive2/krnl.bin` — flat kernel image
- `build/riscv64-visionfive2/visionfive2.dtb` — board device tree, built with `dtc` from the
  vendored mainline JH7110 sources in `hal/riscv64/visionfive2/dts/`, so the build needs no
  Linux tree. The memory node says 8 GiB; U-Boot is expected to enter the real size. Compare
  `usable_kib` in the boot log on 2 and 4 GiB boards, and adjust `visionfive2.dts` if it is wrong
- `build/riscv64-visionfive2/vf2go.bin` — small U-Boot `go` trampoline at `0x47000000` that
  keeps the DC8200/HDMI scanout alive, sets `a0`/`a1` and jumps to the kernel
- `build/riscv64-visionfive2/vf2.itb` — U-Boot FIT image with kernel (`load`/`entry`
  `0x48000000`) and FDT (`load` `0x46000000`), built by `scripts/mkfit.py` from
  `scripts/vf2.its.in` with `dtc`

The splash bitmap is generated from `assets/jauria_logo_splash.png` by `scripts/mk_boot_logo.py` and
linked into the kernel as `boot_logo.o`. `scripts/mk_uboot_logo.py` patches the two
StarFive logo BMPs embedded in the U-Boot firmware payload (`visionfive2_fw_payload.img`)
to the same Jauria logo without changing their dimensions, headers or the FIT layout;
`scripts/mk_vf2_sd.sh` applies this automatically when writing the boot partitions.

`make ... run` refuses to launch QEMU for this platform and prints the image path.
The QEMU `virt` target (`PLATFORM=qemu-virt`, the default) is unchanged.

## Booting

The card uses a GPT layout: p1 `spl`, p2 `uboot`, p3 FAT (`BOOT`) holding `krnl.bin`,
`visionfive2.dtb`, `vf2go.bin` and `vf2_uEnv.txt`. Stock U-Boot reads `vf2_uEnv.txt` from
partition 3 and runs:

```
boot2=pci enum; fatload ${bootdev} ${devnum}:${bootpart} 0x48000000 krnl.bin; \
      fatload ${bootdev} ${devnum}:${bootpart} 0x46000000 visionfive2.dtb; \
      fatload ${bootdev} ${devnum}:${bootpart} 0x47000000 vf2go.bin; go 0x47000000
```

The kernel is entered in S-mode with `a0` = boot hart id and `a1` = FDT address. OpenSBI
stays resident in low DRAM; the HAL reserves everything from `0x40000000` through the
aligned kernel end plus the DTB and `/reserved-memory` nodes, so only the remaining RAM
reaches the page allocator.

`scripts/mk_vf2_sd.sh DEVICE [BUILD_DIR] [FIRMWARE_DIR]` recreates the whole GPT SD card
(downloading the StarFive SPL/U-Boot payloads if needed) and copies `krnl.bin`,
`visionfive2.dtb`, `vf2go.bin`, `vf2_uEnv.txt` and `vf2.itb` to the FAT partition.

## What the HAL/board does

- Reads the platform and the CPUs from the device tree, and the kernel command line from
  `/chosen/bootargs`, which U-Boot sets from its `bootargs` variable.
- Reserves the RAM up to the end of the kernel image, the device tree, its memory reservation
  block and all ranges of `/reserved-memory`.
- Maps `[0, 0x40000000)` and a PCIe ECAM slot above the first GiB as supervisor MMIO in the
  identity map, maps DRAM from `0x40000000` with 2 MiB pages, and maps all RAM into the kernel
  direct map (Sv48 if supported, Sv39 otherwise; the U74 uses Sv39).  The JH7110 uncached
  DRAM alias (`pa + 0x4_00000000`) is mapped alongside it so `kMapWc` pages (framebuffer and
  Rogue system BOs) can use the uncached view without L2 cache flushes.
- Reconfigures the DC8200 pixel clock/PLL and HDMI timing to 1280×1024@60, flushes the SiFive
  L2 cache lines covering the framebuffer and paints the boot logo.
- Enables the PLIC IRQs and delegates device MMIO through `/dev/bus`/`kDevMap`.
- Registers GMAC0 and SDIO1 as platform devices in `BootInfo` so `net-srv`/`blk-srv` can map
  their MMIO windows without PCI.
- Implements the VF2 board reset hook by enabling the JH7110 watchdog clocks and triggering
  its reset output; SBI cold reboot on this firmware set both PMIC power-off and reset bits
  and powered the board off instead.
- Enables `scounteren.TM` on all harts so user mode can read `rdtime`.

The microSD driver (`blk/drivers/starfive-mmc/driver.cc`) resets the DesignWare MSHC
controller, enumerates the SD card at 400 kHz (CMD0/CMD8/ACMD41/CMD2/CMD3/CMD7/CMD16/ACMD6),
uses the 4-bit bus at 25 MHz and transfers blocks through the controller FIFO (no DMA).
`fat-srv` mounts `/fat` read-write; `sync` flushes the FAT and block caches to the card.

## Networking, SSH and SCP

`net-srv` configures the GMAC0 interface by DHCP; the board obtains e.g. `192.168.10.210`
on a local `192.168.10.0/24` LAN. `sshd` is started by `init` as a boot module and listens on
TCP port 2222 with `none` authentication unless `-w`/`SSHPASS` enables a password.
It supports both command execution and interactive PTY sessions (`pty-req`/`shell`
allocate a `/dev/pts/N` pseudo-terminal and run the shell with the PTY as stdio, with LF
translated to CRLF; the server handles one connection at a time). Example:

```sh
ssh -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
    -o PreferredAuthentications=none root@192.168.10.210 'echo hi'
```

For an interactive shell:

```sh
ssh -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
    -o PreferredAuthentications=none root@192.168.10.210
```

`sshd` implements the legacy SCP server modes (`scp -t`/`scp -f`) in the `scp` boot module;
it does not implement the SFTP subsystem. OpenSSH 9+ defaults `scp` to SFTP, so pass `-O`
to use the legacy protocol:

```sh
scp -O -q -P 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
    -o PreferredAuthentications=none build/riscv64-visionfive2/krnl.bin \
    root@192.168.10.210:/fat/krnl.new
```

Update the kernel/DTB/trampoline over the network without moving the SD card:

```sh
# upload to a temporary name on the FAT boot partition
scp -O -P 2222 ... build/riscv64-visionfive2/krnl.bin root@<board>:/fat/krnl.new
# optionally verify by downloading it back and comparing hashes
scp -O -P 2222 ... root@<board>:/fat/krnl.new /tmp/krnl.check
# replace the old boot file, flush the FAT + block caches, then reboot
ssh -p 2222 ... root@<board> 'rm /fat/krnl.bin; mv /fat/krnl.new /fat/krnl.bin'
ssh -p 2222 ... root@<board> 'sync'
ssh -p 2222 ... root@<board> 'reboot'
```

The same pattern works for `visionfive2.dtb` and `vf2go.bin` (keep a working copy until the
new files are verified). `/fat` is FAT32 and case-insensitive; U-Boot loads `krnl.bin`.

## SPI header and riocore FPGA

SPI0 is the PL022/PrimeCell SSP at `0x10060000` (IRQ 38), available on the 40-pin
GPIO header as SPI0: MOSI=GPIO52 (pin 19), MISO=GPIO53 (pin 21), SCLK=GPIO48 (pin 23)
and CS0=GPIO49 (pin 24). The kernel driver (`kern/jh7110_spi.cc`) enables SYSCRG
clock id 131 (APB0-gated) and resets only reset id 69 (SPI0), configures the sys_iomux
pins and the PL022 in Motorola SPI mode 0, 8-bit, ~1 MHz. CS is driven as a GPIO so
it stays low for a whole multi-byte frame instead of pulsing per word.

The SPI driver is compiled only when `VF2_SPI=1`; `make` enables it automatically for
`PLATFORM=visionfive2` (`-DKRNL_VF2_SPI=1`) and defaults it to `0` for other boards.
Override explicitly with `VF2_SPI=0` or `VF2_SPI=1`.

Opening `/dev/spi0` initializes the controller and runs an internal loopback self-test
(logged as `[kern] vf2: SPI0 ready (GPIO48/49/52/53)`). A `write()` performs one
full-duplex transaction with CS held low and caches the received bytes; the following
`read()` returns them, so the `rio` component in `cnc_rivr` (via
`plat_spi_open`/`plat_spi_trx` in `src/arch/rv64-krnl/plat.rv`) drives riocore SPI
gateware directly. The `TangNano9K/config-spi.json` gateware works over this header; a copy is embedded
as `/boot/config-spi.json` and the default `/boot/cnc_machine.json` loads `librio.so`
on `servo_thread` with `config=/boot/config-spi.json ... autoconnect=1`, so
`/boot/cnc start` drives the FPGA continuously while the CNC stack runs. The rio
component frame is 21 bytes (`tirw` TX header, `atad` + timestamp RX header, stepdir
positions/velocities, PWM, bit in/out). The current wiring is TangNano9K MOSI=37,
MISO=39, SCLK=36, SEL=38 (not the old 38/37/39 mapping).

## CNC apps

The reworked CNC realtime host, framebuffer panel and G-code feeder are embedded as
`/boot/cnc_host`, `/boot/cnc_panel` and `/boot/feed` together with
`/boot/cnc_machine.json`, `/boot/cnc_arc.ngc` and `/boot/config-spi.json`. A small `/boot/cnc` controller starts,
inspects and stops all three (from the serial shell or over SSH):

```sh
cnc start            # start cnc_host (HAL), feed and cnc_panel
cnc start hal        # start only cnc_host / the HAL region
cnc start panel      # start only cnc_panel (can start offline)
cnc start feed       # start only the G-code feeder (needs the HAL)
cnc status [hal|panel|feed]
cnc stop [hal|panel|feed|all]
cnc restart [hal|panel|feed|all]
```

`cnc start hal` launches `cnc_host /boot/cnc_machine.json --region cnc_hal` and waits
for the HAL region; `cnc start panel` launches
`cnc_panel --gcode /boot/cnc_arc.ngc --region cnc_hal`; `cnc start feed` launches
`feed /boot/cnc_arc.ngc cnc_hal`. With no component argument, `start`/`stop`/`restart`
apply to all. Child stdio is `/dev/null` so the apps do not keep a serial/SSH session
alive. `cnc stop hal` sets the HAL `stop` flag so the realtime workers exit and the host
unlinks the region, then signals the panel/feeder when stopping them. The panel keeps
looking for the HAL while offline and reconnects automatically when `cnc start hal` is
run (also across `cnc restart hal`).

`motion_0` interpolates the live tool position (`motion_0_x/y/z` double pins) along
G0/G1 lines and G2/G3 arcs at the commanded feed rate/override or rapid rate. Internal
machine coordinates are millimetres; both the toolpath preview and `motion_0` convert
G20 inch coordinates/I/J/R and feed rates to millimetres (G21 is the default). The panel
draws the tool marker and X/Y/Z readout from those pins while `motion_0_line_nr` still
tracks the active G-code block. The panel's second `GCODE` tab views and edits the loaded
program (arrows/PageUp/PageDown/mouse wheel scroll, click to place the cursor, typing,
Enter/Backspace/Delete, `Ctrl+S` saves the current file and rebuilds the preview;
`Tab`/`Esc` returns to the toolpath). The editor syntax-highlights only the visible
rows each frame (comments/`(...)`/`;` green, G/M codes amber, axis words blue,
F/S/T/etc. cyan) and re-tokenizes as the view scrolls. On the next `cnc start` the controller prefers
`/fat/cnc_arc.ngc` over the built-in `/boot/cnc_arc.ngc` if the saved file exists.

The panel header has always-visible `ESTOP`, `STOP` and `POWER` machine controls.
`ESTOP` latches `motion_0_estop`, cuts `machine_power`, spindle and coolant, and
immediately freezes the active move; `STOP` aborts the current program, turns off
the spindle/coolant, and prepares a fresh reload for the next `RUN`; `POWER`
toggles `machine_power` (turning it back on also releases the e-stop latch and
reloads the current program). `motion_0` refuses to advance while e-stop is set
or machine power is off.

The right-hand panel also has always-visible vertical `FEED` and `SPINDLE`
sliders (wired to `motion_0_feed_rate` and `motion_0_spindle_rpm`, sharing the
Settings values) and a `SPINDLE ON`/`SPINDLE OFF` toggle wired to
`motion_0_spindle_on`; drag the slider thumb or click anywhere on its track.
`motion_0` derives `motion_0_spindle_dty` (0..100% from 0..24000 RPM) and the
default machine config connects `motion_0_spindle_dty` / `motion_0_spindle_on`
to riocore's `board0.pwmout0.dty` / `board0.pwmout0.enable`, driving the
TangNano9K spindle LED outputs (L1 PWM/speed, L2 direction, L3 enable).

The GCODE tab header has `LOAD`, `SAVE` and `SAVE AS` buttons (`Ctrl+O`,
`Ctrl+S`, `Ctrl+Shift+S`). `LOAD` opens a modal directory browser starting at the
current file's directory (`/fat` by default) with `..`, subdirectory navigation,
mouse/keyboard selection (`Up`/`Down`, `PageUp`/`PageDown`, `Home`/`End`, wheel,
click, `Enter` to open a directory or load a file, `Esc` to cancel). `SAVE AS` uses
the same browser with a file name field (type to edit, `Ctrl+U` clears, fresh-name
typing replaces the prefilled name, `Enter`/`SAVE AS` commits, `Esc` cancels);
an existing target asks for a second confirmation before overwriting. Directory
listings from the filesystem servers are NUL-delimited, so file and directory names
with spaces are shown, navigated and loaded as single entries. After a load or
Save As the panel updates its active save path and previews the selected program. When the HAL is online the panel also cancels any pending `feed`
stream, flushes `motion_0`'s queued program, and streams the selected/edited
file itself, so pressing `RUN` executes exactly the program shown in the plot.

The rv64-krnl HAL registry lives in `/ext2/cnc_hal.<region>` (the former KPFS `/fs`
path is gone); `cnc` uses `/boot/cnc` from the shared boot image. The in-memory ext2
fallback used on boards without a root disk is 4 MiB so the registry and CNC test files
fit comfortably.

## Testing without hardware

- `hal/riscv64/test/run.sh` checks on the host what `platform.h` reads from the device trees
  of this board, QEMU and Milk-V Duo S.
- `scripts/test.sh riscv64` runs the full QEMU `virt` check (only `board.cc`, the link
  address and the UART configuration differ).
- `bench_rt` is embedded in `/boot` (and `/ext2/bin`) to measure the RT loop as soon as the
  board boots.
- `latency-histogram` is embedded in `/boot` (and `/ext2/bin`). It runs LinuxCNC-style base
  and servo test threads with absolute-deadline sleeps and keeps a histogram plus a 2D
  latency-over-time plot: `latency-histogram --once --seconds 10` prints a static report,
  while the default live mode redraws the histogram and plot every interval. Useful options
  are `--base 20000 --servo 1000000 --base-cpu 0 --servo-cpu 1` to match the machine config,
  `--nobase`/`--noservo` for one thread, `--time 100` for 100 ms history bins,
  `--bbinsize`/`--sbinsize` for the histogram resolution, and `--nox` for plain periodic
  `min/max/sdev` lines. `--gui` draws the same dashboard full screen on the boot
  framebuffer (including both 2D plots, min/avg/max/sdev and tail counts) using the
  embedded PSF font, so it works without `gpu-srv`; `q`/ESC quits, `--seconds N` exits
  automatically, and `--fb-out FILE` saves the final screen as a PPM image (for example
  `latency-histogram --gui --time 250 --width 20 --seconds 30`). Its histogram spans
  `-range..+range` with zero centered. With two test threads the UI runs on a third CPU
  when one is available so rendering does not perturb the RT measurement; pinned RT CPUs
  are reserved from nice scheduling and each CPU keeps its own next timer deadline.

## Real-time support

See `docs/scheduling.md`. In short: `kSetSched` (opcode 62) sets FIFO real-time priority
1..8 on a task (uid 0 or `kCapSuper`), `kSetAffinity` pins it to a CPU, and `kSleepAbs`
(opcode 63) blocks to an absolute deadline in raw timer ticks (read with `rdtime`, which
is 4 MHz = 250 ns on this board). `/dev/time` reports `freq_hz` and `now` for conversion.
