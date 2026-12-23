# PowerVR KYRO / KYRO II (STG4000 / STG4500)

Driver: `gpu/drivers/powervr-kyro`, PCI `104a:0010`. Revisions below 5 are KYRO, 5 and later KYRO II.
Host test: `gpu/drivers/powervr-kyro/test/run_kyro.sh [rounds [seed [test]]]`.

Sources: KYRO-Architecture-Notes (powervr/series1/Documentation) §§3, 18, 22, 37; René Rebe's KYRO DRM and
Gallium drivers (ported in `kyro_uapi.h`, `kyro_scene.h`, `kyro_state.h`); the Linux fbdev STG4000 files are
cited for tables only.

## Device

- BAR0: local memory, 16 to 64 MiB. The size comes from an alias test at size - 1 MiB + 0x40 against half the size lower.
- BAR1: registers, 0x4000 bytes. It is mapped uncached; only BAR0 is write-combined.
- Core clock and SDRAM (SetCoreClockPLL order):
  - The SDRAM words are selected by fields of the subsystem device id: memory type in bits 6:4, speed in bits 8:7.
  - The core PLL is written through PCI configuration word 0x70, one byte per strobe, with a pause after each word.
  - It starts at 100 MHz (0x00db). KYRO II then moves to 175 MHz (0x00bd, refresh 0x38), with the SDRAM clock stopped
    around the change. On failure it rolls back to 100 MHz.
  - Boards with subsystem 1681:c010 first load the five SDRAM words captured from their VBIOS.
- VGA is turned off by pulsing SoftwareReset bit 8. The display has no VGA CRTC, so the shared `vga_crtc` and
  `vga_io` code does not apply.

## Display

- Timing generator (§22.3): six absolute positions per axis. Counter zero is the leading edge of sync, borders are zero.
  - `0x1460` = sync width << 16 | total
  - `0x1464` = (sync + back porch), in both halves
  - `0x1468` = (sync + back porch + active), in both halves
  - Vertical: the same layout at `0x146c` to `0x1474`.
  - All fields are 12 bits. The registers are not latched: the generator is stopped while they are written.
- Mode register order follows crt2.o WriteCRT2ModeRegs: DAC reset, scanout, cursor, format, timing, PLL, LUT,
  burst `0x10a`, stream, and sync control `0x147c` last.
- Pixel PLL (§22.5):
  - Reference 14.318181 MHz; R 2..33; F 2..513; output divider /2, /4, /1; VCO 100 to 500 MHz; accepted within f/256.
  - Word: `(R-2) << 11 | (F-2) << 2 | code`, where code is 1 for /2, 3 for /4, 0 for /1.
  - Limits: 350 MHz and 650 MB/s of scanout.
- Pixel formats: 8, 15, 16, 24 and 32 bpp, code in `0x144c` bits 2:0. LUT use is `2 << 8`.
- Pitch: 128-byte multiples, so the ISP background load can read the screen.
- Stride field: `0x1404` is (width bytes / 16 - 1) << 23 | (height - 1) << 12 | stride / 16.
- LUT: the index `0x1484` is written before every data word `0x1488`.
- Scanout base `0x1400` (address / 16) is not latched. It is written in the vertical blanking, which is read from
  line counter `0x14a0` (line >= vdisplay and < vtotal), then read back.
- DPMS on `0x147c`, available as the `dpms` key of `/dev/fb0/ctl`:
  - standby: | 0x401
  - suspend: | 0x404, after 5 ms
  - off: | 0x405, VTG enable cleared
- Cursor (32 x 32, RGB 3:3:2):
  - Code 0x04 is transparent and 0x20 inverts. Colours that land on those codes become 0x08 and 0x40.
  - The DAC has no hot spot and no clipping. Positions above or left of the screen shift the image inside the other
    of two 4 KiB slots.
  - Slots change in the blanking, with the control word `0x140c` written before the address `0x1408`.
  - Shapes larger than 32 x 32 keep the part around the hot spot.

## Outputs

- I2C ports are 16 bits wide. Bit 0 drives SDA and bit 1 drives SCL; bit 2 reads SDA and bit 3 reads SCL. Writes keep
  bits 7:2.
  - `0x084`: CRT DDC.
  - `0x064`: the CH7009 / CH7010 TMDS encoder at 0x75 (id register 0x4a) and the DDC of the DVI panel.
- DVI is selected when the encoder answers and a panel EDID reads on `0x064`, otherwise CRT. The `dvi` key switches
  between them.
- Encoder writes:
  - On (ch7009.o CH7009LCDGo): DigVidPortCtrl `0x1700` = 2, then `48h` 00/18, `49h` ff, `0x1700` = 0xc02, `49h` de,
    `1Ch`-`1Fh` 04 c6 30 98, sync control `0x8000000a`, `15h` 00, `31h`-`37h` 00 2d 07 26 30 e0 00, `00h` 00.
  - Off: `21h`, `1Ch` 00, `49h` 01.
- Output mux `0x054`:
  - Panel: & ~0x600000, | 0x110200.
  - CRT: & ~0x150200, with `0x1700` = 0.

## Memory layout

- Cursor slots: 8 KiB at the top of the first 16 MiB, so the 21-bit address fields reach them.
- The VRAM heap: the range from the screen up to the cursor slots (`vram_low_end`), and everything above 16 MiB.
