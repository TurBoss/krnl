# Raspberry Pi

## 32 bit: Raspberry Pi 0, 1, 2 (and 3 in 32-bit mode)

`make ARCH=arm PLATFORM=raspi0 INTERACTIVE=1` builds one kernel for all of them. It tells the chips apart by the CPU: ARM1176
is a BCM2835, Cortex-A7 a BCM2836, Cortex-A53 a BCM2837. `PLATFORM=raspi1` and `raspi2` build the same kernel, only `make run`
starts another QEMU machine.

Boot partition (FAT), next to the files of the Raspberry Pi firmware (`bootcode.bin`, `start.elf`, `fixup.dat` and the device
trees):

- `kernel.img` (Pi 0, 1) and `kernel7.img` (Pi 2, 3), both from `build/arm-raspi0/`, the same file twice.
- `config.txt` with `enable_uart=1` for the serial console, and on models with Bluetooth `dtoverlay=disable-bt`: the kernel
  prints to the PL011 on GPIO 14 and 15, 115200 baud.
- `cmdline.txt` with the kernel command line, such as `root=/dev/blk0p2`.

What the kernel expects at the start:

- The image may be loaded anywhere; it moves itself to 1 MiB. The firmware loads it at 0x8000, QEMU at 0x10000.
- r2 points to a device tree or to ATAGs. Without either it uses the RAM that the mailbox reports, the SDHCI and the USB port.
- HYP or SVC mode. The other cores wait for an address in their mailbox 3, as in the firmware.

RAM is mapped at 0x80000000, not at 0xC0000000 as on the other ARM boards, so that all of the 1 GiB of a Pi 2 fits. The
mapping ends where the memory of the VideoCore starts.

| | BCM2835 | BCM2836, BCM2837 |
|---|---|---|
| Peripherals | 0x20000000 | 0x3F000000 |
| Clock | system timer, compare 1 | timer of each core |
| Interrupts | BCM2835 controller | the same behind the controller of the cores at 0x40000000 |
| Interrupts between cores | none | mailbox 0 |

QEMU: `make ARCH=arm PLATFORM=raspi0|raspi1|raspi2 run`. QEMU passes no device tree unless told to with `-dtb`.

## 64 bit: Raspberry Pi 3 and 4 (and Pi 2 revision 1.2, Zero 2 W, 3A+, 3B+)

`make ARCH=aarch64 PLATFORM=raspi3b INTERACTIVE=1` builds one kernel for all of them. It tells the chips apart by the CPU:
Cortex-A53 is a BCM2837, Cortex-A72 a BCM2711. `PLATFORM=raspi4b` builds the same kernel, only `make run` starts another QEMU
machine. A single image is possible as everything else comes from the device tree, and a card then works in each board.

Boot partition (FAT), next to `bootcode.bin`, `start*.elf`, `fixup*.dat`, the device trees and `overlays/` of the firmware:

- `kernel8.img` from `build/aarch64-raspi3b/`.
- `config.txt` with `arm_64bit=1` and `enable_uart=1`. The latter also fixes the core clock, which the mini UART and the
  bus of the SD card derive their speeds from.
- `cmdline.txt` with the kernel command line, such as `root=/dev/blk0p2`.

The console is on GPIO 14 and 15, 115200 baud: the UART that `stdout-path` or `serial0` of the device tree names. On models with
Bluetooth that is the mini UART, as the PL011 is wired to the wireless chip.

What the kernel expects at the start:

- The image may be loaded anywhere; it moves itself to 0x80000, where the firmware loads it.
- x0 points to a device tree. Without one, or with one that has no `simple-bus` such as `hal/aarch64/raspi/qemu.dts`, it uses
  a built-in list of the devices.
- EL2 or EL1. The other cores wait for an address in the table that `cpu-release-addr` names.

| | BCM2837 | BCM2711 |
|---|---|---|
| Peripherals | 0x3F000000 | 0xFE000000 |
| Interrupts | BCM2835 controller behind the one of the cores at 0x40000000 | GIC-400 |
| Interrupts between cores | mailbox 0 of each core | GIC |
| SD card | `bcm-sdhost` at 0x202000 | `sdhci` (EMMC2) at 0x340000 |
| Wireless | SDHCI at 0x300000, BCM43430 or BCM43455 | the same, BCM43455 |

Peripherals and RAM share the first GiB of the BCM2837, so that one is mapped in blocks of 2 MiB; the RAM of the VideoCore is
in no mapping but that of the framebuffer.

Firmware of the wireless chip goes to `/lib/firmware/brcm/`: `brcmfmac43430-sdio.bin` (3B, Zero 2 W; some have a chip that takes
`brcmfmac43430b0-sdio.bin`) or `brcmfmac43455-sdio.bin` (3A+, 3B+, 4B), with the `.txt` of the board, such as
`brcmfmac43430-sdio.raspberrypi,3-model-b.txt`, and the `.clm_blob`.

QEMU: `make ARCH=aarch64 PLATFORM=raspi3b|raspi4b run`, `RASPI_MACHINE=raspi3ap` for the 3A+. QEMU hands the command line over
only in a device tree, so `make run` passes the minimal `qemu.dtb`; `RASPI_DTB=` takes another one. With the tree of Linux the
console is the second serial port of QEMU, and the card of a Raspberry Pi 3 moves from the SDHCI to the SDHOST, because the
kernel then applies the pin functions of the tree.
