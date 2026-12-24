# vmware-svga

Copyright (C) 2026 René Rebe <rene@exactco.de>

Driver of the VMware SVGA II virtual GPU (PCI 15ad:0405) in `gpu/drivers/vmware-svga/`, linked into gpu-srv. Linux
vmwgfx (`device_include/svga_reg.h`, `svga3d_*.h`), Mesa `gallium/drivers/svga` and QEMU `hw/display/vmware_vga.c` are
its documentation; numbers taken from them carry the file and line.

## Device

| BAR | Contents |
|---|---|
| 0 | I/O ports: index (+0) and value (+1) of the registers, 32 bits wide |
| 1 | Frame buffer (VRAM, `SVGA_REG_VRAM_SIZE`) |
| 2 | FIFO memory (`SVGA_REG_MEM_SIZE`): FIFO registers, then the command ring |

The driver writes `SVGA_ID_2` to `SVGA_REG_ID` and takes the device only if it reads back.

## Modes

`SVGA_REG_WIDTH`, `HEIGHT` and, with `SVGA_CAP_8BIT_EMULATION`, `BITS_PER_PIXEL` set a mode; `SVGA_REG_ENABLE` shows it.
The pitch is `SVGA_REG_BYTES_PER_LINE`, or what the driver locks with `SVGA_REG_PITCHLOCK` / `SVGA_FIFO_PITCHLOCK`.

| FbDev depth | bpp | `SVGA_REG_DEPTH` | masks |
|---|---|---|---|
| 32 | 32 | 24 | ff0000 ff00 ff |
| 24 | 24 | 24 | ff0000 ff00 ff |
| 16 | 16 | 16 | f800 7e0 1f |
| 15 | 16 | 15 | 7c00 3e0 1f |
| 8 | 8 | 8 | pseudocolour, palette registers loaded with the 3/3/2 ramps |

Without 8-bit emulation the host's own depth is the only one; with it, every row whose registers read back is offered.
The frame buffer must start at offset 0 of BAR 1 (`SVGA_REG_FB_OFFSET`).

## FIFO

- `MIN` lies past the FIFO registers (`SVGA_REG_MEM_REGS` words with `SVGA_CAP_EXTENDED_FIFO`, else 4), at least one page;
  `MAX` is the FIFO size; then `SVGA_REG_CONFIG_DONE`.
- With `SVGA_FIFO_CAP_RESERVE` a command is written in place, wrapping at `MAX`, under `SVGA_FIFO_RESERVED` and published
  with one `NEXT_CMD` write. Without it every word is published by itself, as vmwgfx does.
- A command must fit into the ring (`MAX - MIN - 4` bytes): the device reads only whole commands.
- After each command the device is asked to read with `SVGA_REG_SYNC`, unless `SVGA_FIFO_BUSY` says it reads already.
- Idle: `SVGA_REG_SYNC`, then `SVGA_REG_BUSY` until 0.
- Fences: `SVGA_CMD_FENCE` and `SVGA_FIFO_FENCE` with `SVGA_FIFO_CAP_FENCE`; without it a token passes when a sync finds
  the device idle.
- The display shows what `SVGA_CMD_UPDATE` names: `hw_flush` updates the whole screen after each batch of gpu-srv.

## 2D

`hw_fill_rect` (`SVGA_CMD_RECT_FILL`, `SVGA_CAP_RECT_FILL`) and `hw_blit_2d` (`SVGA_CMD_RECT_COPY`, `SVGA_CAP_RECT_COPY`)
on the visible frame buffer at its own pitch; everything else is the generic 2D path of gpu-srv. Rect fill is an old
command that `svga_reg.h` no longer lists (number and layout from QEMU).

QEMU checks rect commands against its console surface, which follows a mode change only at its next screen refresh, and
drops what lies outside without notice (`vmsvga_verify_rect`, `vmsvga_check_size`); without a display it never
refreshes. After each mode set the driver therefore fills the last pixel of the screen with a changed value and reads it
back; until that arrives (tried at most every 50 ms) fills and copies are left to the CPU.

## Cursor

`SVGA_CMD_DEFINE_ALPHA_CURSOR` (64x64 ARGB) with `SVGA_CAP_ALPHA_CURSOR`, else `SVGA_CMD_DEFINE_CURSOR` with a 1 bpp AND
mask and an XOR image at the screen's depth (pixels with alpha below 128 are transparent; defined again after a mode
change). Position through the `SVGA_FIFO_CURSOR_*` registers with `SVGA_FIFO_CAP_CURSOR_BYPASS_3`, else
`SVGA_REG_CURSOR_X/Y/ON`.

## Tests

- **Host:** `gpu/drivers/vmware-svga/test/run_svga.sh [ops [seed]]` runs the driver against `test/emu.h`, a model written
  from the documents: a QEMU-like device (32 bpp, rect fill and copy, the stale console surface), a Workstation-like one
  (8-bit emulation, alpha cursor, extended FIFO with fences, reservations and cursor bypass 3, a slow host) and an old
  one (depth 15, packed 24 bpp, padded pitch, a minimal FIFO). Random fills, copies and CPU writes are compared with a
  reference image; FIFO wrap-around, commands larger than the ring, palettes, both cursor forms and fences are checked.
- **QEMU:** `-vga vmware` (2D only). The selftest's `fb_gfx` line reports `drv=vmware-svga` and ` svga_caps= fifo_caps=
  rects=` (rect commands sent).

## Not verified on a VMware host

Everything beyond QEMU's subset: 8-bit emulation, pitch lock, the extended FIFO, reservations, fences, cursor bypass 3,
the alpha cursor.

## SVGA3D plan

QEMU has no SVGA3D; this part rests on the host model until a VMware host is at hand.

1. Device capabilities through `SVGA_REG_DEV_CAP` (`svga3d_devcaps.h`), command buffers (`SVGA_CAP_COMMAND_BUFFERS`,
   `SVGACBHeader` in DMA memory, `SVGA_REG_COMMAND_HIGH/LOW`), the device context for `SVGA_DC_CMD_*`.
2. Guest-backed objects: object tables (`SVGA_3D_CMD_SET_OTABLE_BASE64`), MOBs with page tables of depth 0 to 2
   (`DEFINE_GB_MOB64`), GB surfaces (`DEFINE_GB_SURFACE_V4`, `BIND_GB_SURFACE`) placed in gpu-srv memory so that BOs
   are the device's surfaces without copies.
3. Screen targets (`DEFINE_GB_SCREENTARGET`, `BIND_GB_SCREENTARGET`, `UPDATE_GB_SCREENTARGET`) for the display, page
   flips through `hw_set_scanout`.
4. A DX context (`DX_DEFINE_CONTEXT`, `DX_BIND_CONTEXT`, the cotables of `svga3d_dx.h`), views, state objects.
5. Shaders: SM4 tokens (`svga3d_shaderdefs.h`, the DX bytecode of `DX_DEFINE_SHADER`) generated from the shared IR in
   `gpu/core/shader`; `pipe_draw` first, fixed function through libGL's generated shaders.
6. Host model: the same commands in `test/emu.h`, then the shared `fixed_driver.h` rig and the programmable pipe tests.
