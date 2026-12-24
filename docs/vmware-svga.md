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
  A fourth device adds SVGA3D (see below).
- **QEMU:** `-vga vmware` (2D only). The selftest's `fb_gfx` line reports `drv=vmware-svga` and ` svga_caps= fifo_caps=
  rects=` (rect commands sent).

## Not verified on a VMware host

Everything beyond QEMU's subset: 8-bit emulation, pitch lock, the extended FIFO, reservations, fences, cursor bypass 3,
the alpha cursor, and all of SVGA3D. UNVERIFIED in particular, as only the model answers them:

- `QUEUE_FULL` written during the `COMMAND_LOW` write (taken from vmwgfx_cmdbuf.c:317, which only warns about it);
- that a refused command halts the context until `PREEMPT` and `START_STOP_CONTEXT`, and that `PREEMPTED` buffers can
  be sent again unchanged;
- FIFO commands (`UPDATE`, cursors) inside command buffers on a host without screen targets;
- `UPDATE_GB_SURFACE` / `READBACK_GB_SURFACE` as the only transfers, buffers as `SVGA3D_BUFFER` surfaces of one row;
- screen target 0 at the screen's size over a surface of that size, and `SVGA_REG_ENABLE_HIDE` while it shows.

## SVGA3D

QEMU has no SVGA3D: this part runs against the host model (`test/emu3d.h`) only, until a VMware host is at hand.
`svga3d_regs.h` holds the numbers with their header lines; `gb.cc` the code.

Done, host-tested, not verified on VMware:

- **Probe:** a DX context needs `SVGA_CAP_GBOBJECTS`, `COMMAND_BUFFERS`, `DX`, `CAP2_REGISTER` and the `DXCONTEXT` devcap
  (vmwgfx_drv.c:1086). The driver reads `SVGA_REG_CAP2` and all devcaps through `SVGA_REG_DEV_CAP` at probe;
  `hw_status` then shows ` cap2= dx=1 dx3d=` (objects set up). The objects wait for a first user of `gb_init`.
- **Command buffers:** with `SVGA_CAP_COMMAND_BUFFERS` every command goes through them, the FIFO ones too
  (vmwgfx_cmd.c `vmw_cmd_reserve`); without it (QEMU) the FIFO stays. A 64-byte `SVGACBHeader` in front of the
  commands in contiguous memory, started with `SVGA_REG_COMMAND_HIGH` then `COMMAND_LOW` (address | queue). Queue 0 is
  started at probe with `SVGA_DC_CMD_START_STOP_CONTEXT` on the device queue (0x3f). DX commands go in buffers with
  `SVGA_CB_FLAG_DX_CONTEXT` and the context id, all others without.
- **Ring and fences:** eight buffers (below `SVGA_CB_MAX_QUEUED_PER_CONTEXT`) are filled in turn and stay in flight;
  commands are written in place. A buffer goes out at `hw_flush`, at a fence, when the kind changes or when it is full.
  `hw_fence` is the sequence number of the last buffer sent, `hw_fence_passed` retires finished buffers in order from
  their status words; waits are on those, never on the FIFO. `QUEUE_FULL` comes back during the register write and the
  buffer is sent again once older ones are done.
- **Refused commands:** as vmwgfx_cmdbuf.c:515-620: the command at `errorOffset` is skipped, the context preempted
  (`SVGA_DC_CMD_PREEMPT`, queued buffers come back `PREEMPTED`) and started again, then the rest of the buffer and the
  preempted ones are sent again in order. `hw_status` shows ` cb= cb_err= cb_err_cmd= cb_full=`.
- **Object tables:** the six tables up to the DX contexts, sized as vmwgfx_drv.h:62-71 and bounded by the
  `MAX_SURFACE_IDS` and `MAX_CONTEXT_IDS` devcaps (one MOB per other object), each in pages anywhere with its page table.
- **MOBs:** pages anywhere, PT64 tables of 512 page numbers: depth 0 for one page, 1 up to 512 pages, 2 up to 1 GiB.
  The device keeps MOB records in the MOB table.
- **Memory of gpu-srv** (`mem.cc`): every BO is a MOB in system memory. `hw_sys_take` allocates pages anywhere,
  `hw_sys_map` takes the pages of a shared buffer as they are (larger pages split into 4 KiB), no copies either way.
  Offsets start 64 KiB past the end of BAR 1 and stay below 4 GiB (`sys_reach`), at 64 KiB alignment; `hw_bo_place`
  refuses every BO, so the VRAM heap of gpu-srv stays empty and only the boot frame buffer lives in BAR 1;
  `pipe_tex_vram`. `sys_used` counts what `hw_sys_take` holds. These hooks are attached with the pipe hooks.
- **Surfaces:** `DEFINE_GB_SURFACE_V2` over the pages of a BO from their start, any number of levels, layers (cube
  faces count) or depth: the layout of vmw_surface_cache.h `vmw_surface_get_image_offset`, per layer every level,
  rows of whole blocks without padding. One surface per description and BO.
- **Coherency:** the device works on a copy of each surface. A generation number of the pages changes with every CPU
  write; a surface whose copy is older gets `UPDATE_GB_SURFACE` before the device uses it. After the device wrote a
  surface its copy is the newest: another surface over the same pages, or a CPU read, first gets
  `READBACK_GB_SURFACE`, in order with the commands. Before the CPU writes, the device must have run every command
  that reads or writes the pages (their fence is kept per BO); a partial write reads the device's copy back first.
  `mem_read_all` writes every newer copy back and waits (for `hw_wait_idle`); at the end of a submission shared pages
  are written back if the device changed them and count as changed by their clients (docs/gpu-shared-memory.md).
- **Display** (`display.cc`): gpu-srv hands only VRAM offsets to `hw_set_scanout`, so BOs in system memory reach the
  display as colour BOs in the layout of the device (`color_layout`: tiling 1, linear rows of the surface layout,
  `shows` for 32-bit formats within `SVGA_REG_SCREENTARGET_MAX_WIDTH/HEIGHT`). `color_show` defines screen target 0
  at the size of the screen (`SVGA_STFLAG_PRIMARY`), hides the frame buffer with `SVGA_REG_ENABLE_HIDE`
  (vmwgfx_drv.c:427), binds the BO's surface (flag `SCREENTARGET`) and updates the whole target; the screen shows the
  device's copy, so what the device drew needs no readback. `hw_set_scanout(0)` and mode sets destroy the target and
  show BAR 1 again; `hw_flush` updates the frame buffer only then. `color_cpu_begin/end` and `color_read` give the
  CPU the pages after a readback where needed. Attached with the pipe hooks.
- **DX context:** defined, bound to an 8 KiB MOB, a render target view table that grows by doubling (read back,
  copied, set again with its valid size, as vmwgfx_cotable.c:270-300), views of 2D surfaces, `DX_CLEAR_RENDERTARGET_VIEW`.
- **Teardown:** BOs with their surfaces, views, the context, its tables, the object tables; queue 0 when command
  buffers go.

The host test checks every command against the model, which walks the page tables through separately mapped pages
(reversed and between inaccessible pages), keeps MOB records and the view table in guest memory, refuses commands in the
wrong buffer or order, holds three buffers before it answers `QUEUE_FULL`, reads buffers only when the driver yields,
checks that a queued buffer stays unchanged, runs the FIFO commands found in buffers through the 2D model, halts the
context at a refused command until it is preempted and started again.

Next:

1. The remaining view, state object and shader tables; `DX_DEFINE_SHADER` with SM4 tokens (`svga3d_shaderdefs.h`)
   generated from the shared IR in `gpu/core/shader`; input layouts, vertex and index buffers; `pipe_draw`, then
   `pipe_clear` and `pipe_blit`; fixed function through libGL's generated shaders.
2. The model grows with each command; then the shared `fixed_driver.h` rig and the programmable pipe tests.
