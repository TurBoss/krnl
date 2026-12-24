# Apple Silicon (M1 / M2) Support

Copyright (C) 2026 René Rebe <rene@exactco.de>

Clean-room `krnl` HAL and multi-server driver suite for Apple Silicon platforms (M1 `t8103`, M1 Pro/Max/Ultra `t6000`/`t6001`/`t6002`, M2 `t8112`, M2 Pro/Max/Ultra `t6020`/`t6021`/`t6022`), booting under `m1n1` + U-Boot with Devicetree discovery.

## Building

```sh
make ARCH=aarch64 PLATFORM=apple-silicon all
```

`PLATFORM=apple-silicon` compiles the shared AArch64 HAL with `-DKRNL_APPLE_SILICON` alongside the full user-space server set (including `apple-smc-hwmon-drv` and `apple-smc-power-drv`).

## Architecture & Driver Map

| Subsystem | Compatible(s) | Implementation |
| :--- | :--- | :--- |
| **Interrupt Controller** | `apple,aic`, `apple,aic2` | `hal/common/apple_aic.h` (AIC v1, multi-die AIC v2, Fast IPI MSRs, FIQ timer) |
| **Serial Console** | `apple,s5l-uart` | `hal/common/apple_s5l_uart.h`, `srv/cons-srv/main.cc` (`kConsoleAppleS5lMmio`) |
| **IOMMU (DART)** | `apple,t8103-dart`, `apple,t6000-dart`, `apple,t8110-dart` | `hal/common/apple_dart.h` (t8020 4K/16K, t6000 42-bit PA, t8110 256-stream) |
| **PMGR & Watchdog** | `apple,pmgr`, `apple,wdt` | `hal/aarch64/apple-silicon/platform.h` (power domains, hardware reboot) |
| **PCIe Root Complex** | `apple,pcie` | `hal/aarch64/apple-silicon/pcie.h` (ECAM, LTSSM bring-up, RID2SID, MSI doorbell) |
| **RTKit IPC & Mailbox** | `apple,asc-mailbox-v4`, `apple,m3-mailbox-v2` | `user/common/apple_rtkit.h` (shared across ANS2, MacSMC, DCP, AGX) |
| **SART DMA Filter** | `apple,t6000-sart`, `apple,t8112-sart` | `user/common/apple_sart.h` (SART v2 36-bit & SART v3 42-bit) |
| **Storage (ANS2 NVMe)** | `apple,nvme-ans2` | `blk/drivers/apple-ans/driver.cc` (128B NVMMU TCBs, Linear SQ, SART DMA) |
| **System Management (SMC)** | `apple,smc` | `user/common/apple_smc.h`, `hwmon/drivers/apple-smc/`, `power/drivers/apple-smc/` |
| **I2C Master** | `apple,t8103-i2c`, `apple,i2c` | `i2c/busses/apple_i2c.cc` (PASemi-derived FIFO engine + unjam recovery) |
| **SPI & Keyboard/Trackpad** | `apple,t8103-spi`, `apple,spi` | `spi/apple_spi.{h,cc}`, `hid/drivers/apple-spi-hid/driver.cc` (CRC16 framing, Type-4 MT) |
| **USB Type-C (DWC3/xHCI)** | `apple,t8103-dwc3`, `snps,dwc3` | `usb/hcd/dwc3.cc` handing off to shared `usb/hcd/xhci.cc` (`probe_xhci_mmio`) |
| **Audio (MCA + ADMAC)** | `apple,t8103-mca`, `apple,t8103-admac` | `snd/drivers/apple-mca/driver.cc` (I2S/TDM syncgen/SERDES + cyclic ADMAC ring) |
| **Wi-Fi (Broadcom PCIe)** | PCI `14e4:4418/4425/4433/4434` | `net/drivers/brcmfmac/driver.cc` (BCM4377/4378/4387/4388 MsgBuf + Apple DT NVRAM/CLM) |
| **Display (DCP)** | `apple,dcp` | `gpu/drivers/apple-dcp/{dcp.h,driver.cc}` (AFK/EPIC swap/backlight + boot-fb fallback) |
| **GPU (AGX G13/G14)** | `apple,agx-t8103..t6022` | `gpu/drivers/apple-agx/{regs.h,uat.h,driver.cc}` (16 KiB 3-level UAT, TTBAT, ASC queues) |

## Boot & Display Notes

- **m1n1 + U-Boot**: `m1n1` brings up the framebuffer (`simple-framebuffer`), PSCI secondary CPUs, and passes the flattened Devicetree in `x0`. `hal/aarch64/qemu-virt/hal.cc` detects `apple,aic`/`apple,aic2` and `apple,s5l-uart` directly from the DTB and installs `hal_apple_vectors` so ARM Generic Timer and Fast-IPI FIQs are serviced cleanly.
- **Display & 3D**: `apple-dcp` attaches over RTKit AFK/EPIC for atomic flips and backlight control, falling back seamlessly to `boot-fb` if DCP firmware handshake is not active. `apple-agx` initializes the chip table, 64-context 16 KiB UAT page tables, and ASC work-queue descriptors, keeping `hw_3d_accel` off until a validated ASC GPU firmware image is present so `gpu-srv` renders reliably through the software 3D pipeline.
- **Host Verification**: Run `g++ -std=c++20 -O2 -Wall -Wextra -Werror -DKRNL_HOST_TEST -Iinclude -Iuser -Ihal/common -Igpu -Ispi tests/apple_drivers_test.cc spi/apple_spi.cc -o /tmp/apple_drivers_test && /tmp/apple_drivers_test`.
