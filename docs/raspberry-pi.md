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
