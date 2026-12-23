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

- PMX2 firmware: 0xf80000 to 16 MiB, always kept free so the CCB path can start at any time (kyro_ucode.c heaps:
  pool 1 to 0xff0000, pool 2 to 0xff8000, pool 3 to 16 MiB; the CCB rings and TA status come out of pool 1).
- Cursor slots: 8 KiB below the firmware, so the 21-bit address fields reach them.
- ISP scene, below the cursor slots and 64 KiB aligned: region array (64 KiB, 63 x 127 tiles of 8 bytes), then the
  parameter block, 448 KiB on 16 MiB boards and 2 MiB above (`scene_bytes`).
- The VRAM heap: the range from the screen up to the scene (`vram_low_end`), and everything above 16 MiB.

## Firmware (CCB path)

Optional, off by default: `set ccb 1` on `/dev/fb0/ctl` starts it, `set ccb 0` stops it; direct start (`0x680`) stays the
default, as in Linux (`pmx2_ucode=0`). `kyro_ucode.cc` ports René Rebe's kyro_ucode.c without its TA probes.

- Images, read at runtime from /nfs/firmware/powervr/kyro/, then /lib/firmware/powervr/kyro/:
  pbPMX2_T1Boot.bin (thread 1), pbPMX2_T0Boot.bin (thread 0), pbPMX2RT3DCode.bin (thread 1), pbPMX2BG3DCode.bin
  (thread 0), linked in this order. Without them the direct start stays.
- Container: header (type <= 2, flag <= 1, string table), register banks (shared and private registers, private
  flag 0x20000000), register exports, sections (kind 1 code, 2 data, 3 uninitialised; pool 1-3), fixup groups,
  import groups (fixup records of 28 bytes: section, dword, mask, right shift, left shift, keep, mode 0), exports,
  thread fixups, register imports, an API table (4 entries in RT3D, 20 in BG3D) and the module name.
- Linking: sections are placed in their pool, code words get their register operands renumbered per bank
  (`ucode_operands`), device addresses are BAR0's bus address plus the offset, so both BARs must be below 4 GiB.
- Set-up before the boot: TA status (0xa0 bytes), PB ring of 8 blocks from 0x880000, the three COMIF blocks (+0x08 the
  doorbell `0x040` or `0x050`), two CCB rings of 0x11000 bytes with their read cursor pages, and the event table of
  T1Boot spliced: 0x001 and 0x400 to RT3D, 0x800 to the CCB kicker.
- Boot: `0x130` = 0xffff, `0x080` = 0xfffffb82, `0xc00` = BAR0 & 0xfc000000, `0x020` = T0BootCode.Init - 4, 1 ms,
  `0x080` = 0x7fff, `0x000` = 1; both DataSection.dwStatus words get bit 0 within 250 ms; then `0x3000` = 0.
  T1BootCode.SetEventMask(~0x800) through the T1 COMIF (doorbell 0x8001), read back with T0BootCode.DumpTh1EventMsk.
- Rendering: the render registers (`0x608`-`0x67c`), the fog table (`0x400`-`0x5fc`) and `0xc04`, `0xbfc`, `0xc08`,
  `0xc30` go into a 0x5c0-byte packet of 162 register pairs at +0x60 (flag 0x40, +0x20 the PB ring, +0x24 the
  status) on CCB 0 instead of the registers; host writes of `0x080` are left out, as BG3D resets the ISP itself.
  The scene is done when status +0x10 has bit 1, failed with any of 0xf0.

## 3D

`kyro_3d.cc` turns pipe state into René Rebe's chain scenes; `kyro_render.cc` builds them with `kyro_merged_build`
into one ISP scene and starts it directly, or through the firmware. Level: `kFixed`, two texture units.

- Scenes: draws append items (state, stage, combiners, textures) and triangles to the open scene of the target. It
  renders on a target change, a full parameter block (`scene_room` simulates the merged layout), `hw_flush`,
  `hw_wait_idle`, CPU access to its memory and a flip to the target. The next scene is built in system memory while
  the last one renders; the upload waits for it.
- Start (kyro_render.c chain path): `0x610` with Xtiles - 1 in bits 12:7, `0x674` = 0, 3D unit in reset (SoftwareReset
  bit 4) over the RA/PB upload, out of reset, render registers (`0xc08`-`0xc5c`, `0x608`-`0x67c` as Linux sets them),
  depth load/store bits and `0x674`, then `0x680` = 1.
- Completion: there is no fence on the direct path. `0xce4` becomes nonzero within 100 ms, then `0xce4`, `0xcc0`,
  `0xccc`, `0xcc8`, `0xcd4` hold still for 2 ms (within 500 ms); the 3D unit goes back into reset.
- Background: every tile list starts with it. A full colour clear makes it the clear colour; otherwise it loads the
  target as a linear texture of up to 1024 x 1024 texels, so larger targets get one background per block, listed in
  place of the first in its tiles. A full depth and stencil clear is the background's ALWAYS/REPLACE (§43.5); else
  each tile loads D28S4 and stores it again.
- Targets: BGRA8, 565, 1555, 4444 at 128-byte addresses, pitch a multiple of 32 texels, stride field <= 63, up to
  2016 x 2032. Pack mode `0x650`: 6 / 1 / 0 / 2.
- Depth: Z16, Z24S8 and Z32F live as D28S4 (`kyro_depth_pack`) with rows of align(width, 32) words and
  align(height, 16) + 16 rows; the depth buffer has the target's tile columns. The CPU converts on read and write;
  a pending depth clear is written by the CPU first. Without a colour target the ISP cannot render, so the CPU clears such a depth buffer. Four stencil bits, one face; alpha test and stencil exclude each
  other (ISP class).
- Textures: power-of-two 8 to 512 texels, ARGB8888 (BGRA8, RGBA8 swapped), 565, 1555, 4444, DXT1. Twiddled by
  default (§47.5): it samples fastest and expands short channels by replication; with levels the chain goes to 1x1.
  Single-level textures of target use are linear (rows of 32-texel units) so they can be drawn to; sampling a linear
  16-bit texture shifts its channels (HANDOVER.md) and is noted. Sides below 8 texels are stored stretched. A base
  level of at least 8x8 at a 128-byte offset is a texture of its own.
- Samplers: repeat, mirror, clamp to edge (GL_CLAMP as edge); one filter for both directions; level of detail bias in
  quarter levels from -1.75 to 2, with 0.5 added for nearest mipmaps; no LOD clamps.
- Texture environments: per stage c0(S0) c1(S1) + c2(S2) c3(S3) with complements, bias and x1/x2/x4/invert (§58).
  The solver is René Rebe's Gallium one (REPLACE, MODULATE, ADD, ADD_SIGNED, INTERPOLATE, SUBTRACT), with three exact
  rewrites the host test found by searching every combine word: interpolations of equal arguments, of two equal terms
  (the next scale) and a a + (1 - a)(1 - a) = 2 (a a + (1 - a) - 1/2). PREVIOUS of the first stage is taken as the
  primary colour. One constant colour (A6R5G5B5) for both stages; each stage samples only its own texture.
- Fog: the hardware's fog colour does not latch (only toward black), so linear vertex fog is folded into the colours
  of one-stage scenes: the primary colour scaled by the factor (REPLACE becomes MODULATE by it), the offset colour
  spec x f + (1 - f) x fog colour. Exact with one factor per triangle and colour sums below one; other cases are
  noted, as is RGB_SCALE above one (GL fogs the clamped scaled result, the fold would scale the fog factor too).
- Why not the fog unit (control bits 25:24, LUT 0x400-0x5fc, scale 0x640): its blend works, but not for GL fog:
  - Fog colour: there is no register; the vendor latches it with a class-01 object, which the card accepts and
    ignores in every form tried, so fog blends toward black only (René's HANDOVER item 20, FEATURES "Hardware fog",
    notes 20.13.16, 60.4).
  - Factor: table fog indexes 128 byte pairs by 1/w on minifloat breakpoints (notes 3.3.2), not by GL's fog
    coordinate. For per-vertex mode 01, HANDOVER item 12 reads the offset colour as the factor, but notes 20.13.20
    measure a saturating add of it (0x808080: 0x30c0ff to 0xb0ffff), so the factor source is not established.
  - Order: no measurement places the fog blend after the scaled, clamped combiner result or relative to the offset
    colour add.
  To check on hardware: the fog colour latch through the TA; mode 01's factor source; fog of a scaled environment
  (REPLACE x2 of 0xc0 texels with factor 0x80: 0x80 when fogged after the clamp, 0xc1 inside the scale) and of fog
  with an offset colour. With these, a black fog colour would already cover scaled environments.
- Offset colour (control bit 22): secondary colour, saturating add; not with two stages.
- Geometry: triangles are clipped to scissor and target in software, positions 16.16, 1/w scaled to at most 1,
  texture coordinates shifted by whole periods and rounded to the 16-bit format (kyro_uv_half).
- Blend factors: ZERO, ONE, the other colour and its inverse, source alpha and its inverse; destination alpha only
  for targets without alpha. Equation ADD.
