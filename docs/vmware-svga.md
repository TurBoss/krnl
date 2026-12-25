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
  `hw_status` then shows ` cap2= dx=1 dx3d=` (objects set up). `gb_init` runs at probe on such a device and attaches
  the pipe hooks; `hw_info` then reads "DX 3D".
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
  rows of whole blocks without padding. One surface per description and BO. Multisampled ones: `DEFINE_GB_SURFACE_V3`
  with the MULTISAMPLE flag (bit 32), the standard pattern at full quality as Mesa's vmw_screen_svga.c:529-535, one
  level, the bytes of a single-sampled surface per sample (vmw_surface_cache.h:174-188).
- **Formats** (`format.h`, T:143-328): besides 8-bit, float, depth and compressed ones, `kPipeFeatFmtWide` (GL 3.0
  and 3.1): 16-bit unorm and snorm, 8-bit snorm, half float, R11G11B10 and RGB9E5 (sampled only, D3D10 renders to
  none), R10G10B10A2 and the 8-, 16- and 32-bit integer formats. What each one does comes from the device's
  `DXFMT` devcaps. Integer targets never blend: GL skips blending for them (GL 4.6 section 17.3.6), D3D leaves it
  undefined, so the blend state turns it off per target.
- **Cube maps without seamless filtering** (`kPipeFeatCubeFaces`): D3D10 filters cube maps across their faces only.
  GL's other mode (GL 4.6 section 8.13.1) samples a 2D array view of the faces (`Sm4Key::cube_faces`, the unit's own
  sampler and wrap modes): the shader picks the face and s, t by table 8.19 with ties as the software pipe, the layer
  6 cube + face (the cube rounded and clamped), gradients on the face by the quotient rule from `deriv_rtx`/`deriv_rty`
  (by differences for given gradients, times 2^bias for a bias) into `sample_d`, `sample_l` for levels; sizes of cube
  arrays divide the view's layers by 6. Declined: shadow cube maps in that mode.
- **Buffer textures:** a buffer shader resource view from the element where the texture starts in its BO (D:852-874),
  up to 2^27 elements (D3D10_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP); a start inside an element is declined.
- **Multisampling:** with SM4.1 and `SVGA_CAP2_DX2` the devcaps `MULTISAMPLE_2X` and `_4X` (V:326-328), with SM5 and
  `CAP2_DX3` also `_8X`, give `sample_counts` (Mesa's svga_screen.c:909-920); formats with `DXFMT_MULTISAMPLE` (V:365)
  get `kFmtCapMultisample`. The standard pattern is D3D's standard sample positions, which `gpu::pipe::sample_positions`
  has. Draws: targets of one sample count, `multisampleEnable` from `kPipeRsMultisample`, the sample mask and alpha to
  coverage of the blend state, sample shading (`Multisample::min_shading` above one sample) as an FS variant whose
  varyings, point coordinate and position (the stipples' too) are interpolated per sample and that declares
  `SV_SampleIndex`, so the device runs it per sample; the caps leave out `kPipeFeat2SampleShading`, whose interpolation
  ops are SM5. Without multisample rasterization sample shading has no effect (GL 4.6 section 14.3.1.1): the variant
  (`Sm4Key::center`) gives sample index 0 and interpolates sample inputs at the pixel centre, where D3D would still run
  the FS per sample. Shaders fetch from multisampled textures (`ld2dms`, SM4.1, `kPipeFeatTexMs`) through 2D views. Declined:
  alpha to one (D3D has none), multisampled draws without targets (`forcedSampleCount` is SM5), and with multisample
  rasterization round points (circles over the samples, GL 2.1 section 3.3.3: smooth points and points without
  `kPipeRsPointSprite`) and lines the driver's GS stipples (by
  pixels, not samples). Smooth lines draw as other lines there (GL 4.6 section 14.5.4), as the software pipe does.
- **`pipe_blit_region`:** resolves of multisampled colour (GL 4.6 section 18.3.2: rectangles of one size, unmirrored):
  whole surfaces of one non-integer format with `DX_RESOLVE_COPY` (D:677-683), others by a draw whose FS averages
  the samples with `ld2dms` (sample 0 of integers); depth and everything else returns false.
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

- **Pipe** (`pipe.cc`): one DX context for all gpu-srv clients. Blend, depth/stencil, rasterizer and sampler states,
  render target, depth and shader resource views, element layouts and shaders are defined once per description and
  reused (found in a hash map by a hash of the description, ids from pools that grow the context tables by doubling).
  Element layouts, blend, depth-stencil, rasterizer and sampler states are bounded per table at 4096, D3D11's limit
  of state objects of a type per device (`D3D11_REQ_*_OBJECT_COUNT_PER_DEVICE`), shader variants at 4096 for their
  MOBs: beyond, the least recently used one goes (a driver GS with its variant) unless the next draw uses it, unbound
  first where the context binds it (as vmwgfx scrubs bindings); its id is defined again by the next description that
  needs one, an evicted description again when it comes back. Views and
  bindings of a surface are dropped before it goes (as vmwgfx unbinds), cached views of an id would name a new surface
  otherwise.
  Small data (driver constants, translated indices and vertices, uniform blocks given by pointer) goes into a 1 MiB
  ring BO in halves, one fence per half.
- **Shaders** (`sm4.cc`): the shared IR (`gpu/core/shader/ir.h`) becomes SM4 tokens (VGPU10ShaderTokens.h layout,
  written from Microsoft's D3D10/11 token documents): typeless registers, so the IR's temporaries map one to one and no
  register allocation (`webs.h`) is needed. Driver constants in cb15 (`sm4.h`): VS y sign, z scale and bias, the
  SV_VertexID bias and the clip-plane masks, then the rows of the driver's GS; FS the FragCoord y scale and offset, the
  line stipple pattern and factor and the 32 rows of the polygon stipple. The IR's ops without an SM4 one are lowered there
  (`rcp` as `div`, `pow` as `log`/`mul`/`exp`, double ops by the IR's own lowering).
- **`pipe_draw`:** GL's y-down viewport with ysign, D3D's `provokingVertexLast` from the flat convention, DX
  topologies directly; quads, quad strips, polygons, line loops, byte indices and restart other than the all-ones index
  of strips are translated into whole primitives in the ring, GL's provoking vertex first or last in each (GL 3.2
  table 2.12); line loops and translated line strips stay strips cut at the all-ones index, so a line stipple goes on
  over their segments. Culling with both faces leaves points and lines. D3D's SV_PrimitiveID counts the triangles of
translated quads, quad strips and polygons: where the FS reads the primitive id they are translated as for the GS of
the polygon modes (below) and the FS takes GL's primitive from the triangle's word (unit `kSm4WordsUnit`, the first
word in cb15).
  D3D10 has one stencil reference, one read and write mask and one fill mode for both faces: triangles whose GL state
  differs per face (and are not culled) are drawn twice, the front faces with a rasterizer state culling back faces and
  the front stencil, then the back faces the other way round, each pass with the shaders of its polygon mode.
  That runs the vertices twice and draws all front fragments of a draw before its back fragments, which changes the
  result where front and back faces overlap with an order-dependent stencil op, blending or depth test (GL draws them in
  primitive order); points and lines face front.
  Line mode goes to D3D's wireframe only where that is GL's: whole triangles without edge flags (D3D draws every edge)
  and lines the device draws as GL does; point mode and the other line modes go through the driver's GS.
  `pipe_draw_supported` declines: tessellation stages, stream output of vertex streams other than 0 or of more than
  64 entries, multiview, polygon modes whose GS would write more than 1024 scalars (85 per vertex), depth bounds.
- **Geometry shaders** (`kPipeFeatGeometry`): a GL program's GS through `sm4.cc` (D3D10's limits: 1024 vertices and
  scalars of output, no instancing); the VS before it passes position and distances unconverted, the GS converts them
  at each emit. It takes GL's input primitive (GL 4.6 section 11.3.1) with the adjacency topologies T:1145-1157; fans
  and triangle strips under the first vertex convention go as lists in GL's vertex order (`expand()`), which D3D's strip
  order has with the last convention only. Declined: quads and polygons, edge flags, output the device does not
  rasterize as GL (`expansion()` of its points, line strips or triangle strips: no driver GS after it), adjacency
  without a GS, adjacency lists needing restart or byte indices. Stream output then captures the GS's output (its raw
  copies), `kPrimsGenerated` counts geometryShaderPrimitives in device intervals of their own.
- **Layered targets**: render and depth views of all layers of the targets (D:939-947, one layer count per draw as
  D3D10's views); the GS's layer goes to `SV_RenderTargetArrayIndex`, nowhere without layered targets
  (`Sm4Key::no_layer`, GL 4.6 section 9.8). Clears: each layer's view, rectangles on each layer where masked.
- **Stream output** (`kPipeFeatStreamOut`): GL's transform feedback of the VS as `DX_DEFINE_STREAMOUTPUT` (D:1466-1503,
  one entry per declaration, the strides of the buffers; gaps inside a vertex need SM5, entries without a register as
  Mesa's svga_pipe_streamout.c:181-201) and `DX_SET_SOTARGETS` (D:521-533) at the range's start, or offset ~0 to go on
  where the last draw ended (`StreamOut::append`, Mesa's svga_pipe_streamout.c:452); a draw that writes nothing sets
  the targets again so an append starts from there. The VS variant (`Sm4Key::so_raw`) copies position, clip and cull
  distances and point size as written into plain registers after the others: its own are transformed for D3D or
  system values, which the model streams only from plain registers. Buffers carry
  `BIND_STREAM_OUTPUT` with the other bindings in one surface (Mesa's svga_resource_buffer_upload.c:304-321).
  GL captures and counts primitives before culling, polygon mode and rasterizer discard (GL 4.6 sections 13.3, 14.1):
  where the driver's GS changes the primitives, both faces are culled, the faces take two passes or discard is on,
  a captured pass of its own comes first, without driver GS and with an empty scissor rectangle.
- **Queries** (`query.cc`): `kSamplesPassed` as `OCCLUSION64`, `kPrimsGenerated` as `PIPELINESTATS`
  inputAssemblyPrimitives (geometryShaderPrimitives with a GS), `kPrimsWritten` as `SOSTATS` (T:1293-1311, D:437-479), `kFence` by the command buffer's
  sequence number. A pipe query sums device intervals: `query_sync` ends or begins them before each draw command by
  what the draw counts (`count_samples`, `count_prims`), so clears, blits, resolves and the driver's own passes count
  nothing. Device queries are defined once per type and reused once their result is in; their slots (state, then the
  result 8-byte aligned, Mesa's svga_pipe_query.c:483-484) lie in 4 KiB MOBs, set to `NEW` before each begin as
  Mesa's vmw_query.c:73-75; a slot not yet written at completion is asked for once by `READBACK_QUERY`. Timer queries
  are left to gpu-srv's CPU clock. Conditional rendering is libGL's: it reads the samples query's result on the CPU
  (waiting in the WAIT modes) and skips the draws.
- **Driver GS** (`expand.cc`): points of any size, point sprites and lines wider than `MAX_LINE_WIDTH` or stippled
  without `LINE_STIPPLE` (devcaps 88-90) become triangle strips of a GS the driver builds as IR and emits through
  `sm4.cc`, following the rules of the shared software pipe (GL 3.2 sections 3.4 and 3.5): the VS before it passes
  position, clip and cull distances and point size unconverted; the GS clips lines against the view volume, near, far
  and the enabled clip planes, drops points by their centre, culls by cull distances, builds the square (without
  `kPipeRsPointSprite` of an integer width centred on GL's pixel grid, GL 2.1 section 3.4.1, with GL's y against the rows
  under `kPipeRsWindowLowerLeft`; points of width 1 stay D3D's, whose square differs only at centres on pixel edges) or the
  parallelogram in window coordinates (lines one sub-pixel back along the major axis), and gives the vertices in D3D's
  clip space over a viewport of the whole target. Values without perspective are taken at the clipped ends' window
  parameter, flat ones from the provoking vertex. Such draws use a rasterizer state without culling, bias or depth
  clip, back-face stencil operations equal to the front ones, and an FS whose front-facing is true. The line stipple of
  `GL_LINES` restarts in each line: the GS passes the centre of the first pixel the rasterizer lights along the major
  axis (`geom_rules.h` `line_span`, one count per fragment) and the FS discards by the pattern. Strips and loops go on
  counting over their segments (GL 2.1 section 3.4.2), only over the drawn ones as the software pipe: they become line
  lists in the ring with the segment's number in its strip as word (a loop's closing segment last), then
  1. a GS of the driver (`kExpandLineCount`) clips each segment as above and writes its advance, `line_span`'s count
     of fragments or the length of a smooth line, 0 when nothing is drawn, as one point of stream output (no FS, no
     targets) into a buffer, instances one after the other;
  2. VS passes of point lists (`kExpandScan`, stream output only) sum radix 4: element i plus i - d, i - 2d, i - 3d
     where those lie in its strip (word >= k d), for d = 1, 4, 16, ... below the longest strip, between two buffers
     (stream output targets unbound before the other buffer becomes a view);
  3. the draw's GS starts each segment at the sum before it (0 for the first of a strip), at instance times segments
     plus SV_PrimitiveID; instanced draws take a copy of the VS that passes SV_InstanceID on.
  The polygon stipple is an FS discard by
  SV_Position over the 32 rows in cb15 (filled polygons only). SM4's `discard` keeps the pixel running for the
  derivatives of the others (Microsoft's "discard (sm4 - asm)"), as GL's helper pixels of the stipple. Samplers
  without mipmaps clamp the LOD to 0.25, which keeps level 0 and D3D's choice of minification or magnification.
  Smooth points (D3D has none) and the smooth lines the device does not draw (wider than `MAX_AA_LINE_WIDTH`, stippled
  without `LINE_STIPPLE`, those of the GS's line modes) get GL's coverage (GL 2.1 sections 3.3.2 and 3.4.2, the
  software pipe's `line_coverage` and `point_coverage`): the GS grows the rectangle of the unrounded width around the
  segment by a pixel all round (the square of the point already holds every pixel centre the circle covers) and
  passes flat the line's start, direction, length, half width and stipple counter (the lengths drawn before it in the
  triangle), or the point's centre and radius; the FS computes the coverage of the pixel at SV_Position, box filtered
  for lines with the counter ranges of set pattern bits, discards fragments without any and multiplies the alpha of
  each colour output by it.
  Triangles in polygon mode point or line (GL 3.2 section 3.6.4) go to a GS of triangle input in the software pipe's
  order (provoking vertex first or last), translated to lists with a word per triangle in the ring (boundary edges
  without the diagonals of split primitives and with the edge flags of triangles, quads and polygons, and the GL
  primitive id), which the GS reads by SV_PrimitiveID through one R32_UINT view of the whole ring. The GS takes the
  facing from det(x, y, w) of the clip positions (the sign of the area of any visible part), culls by face and cull
  distances, and emits each boundary edge as a line (clipped as above, one stipple counter over the edges from vertex 0)
  or each vertex starting one as a point, as strips whose winding is the triangle's facing: D3D then picks the stencil
  face and SV_IsFrontFace. The polygon offset of these modes is the GS's: m from the snapped window positions where all
  w > 0, else from the plane through the three positions (|dz/dx| = |sz / sx| |det(y, z, w) / det(x, y, w)|), r 2
  steps of fixed-point depth or 2^(e - 23) of the largest depth exponent of the vertices in front of the eye, clipped
  to near and far. GS draws set D3D's depth range to GL's clamp range ([0, 1], or the depth range under depth
  clamping) and give the window depth in it, so the offset is clamped as GL clamps it.
- **`pipe_clear`:** `DX_CLEAR_RENDERTARGET_VIEW` / `DX_CLEAR_DEPTHSTENCIL_VIEW` per layer when unscissored and
  unmasked, else a rectangle drawn by internal shaders (stencil replace, masks and scissor kept; integer targets get
  their bits).
- **`pipe_blit`:** same format, unscaled and unmirrored: `PRED_COPY_REGION`. Else a textured rectangle: linear filters
  sample, nearest ones fetch the texel of each pixel centre computed in integers (exact at texel edges). Sources: 2D and
  2D array surfaces, faces of cube maps and cube map arrays through a 2D array view of them, slices of 3D textures (a
  filter samples the slice's centre); others return false. `pipe_copy`: `DX_BUFFER_COPY` between BOs, the CPU within one.

The host test checks every command against the model, which walks the page tables through separately mapped pages
(reversed and between inaccessible pages), keeps MOB records and the view table in guest memory, refuses commands in the
wrong buffer or order, holds three buffers before it answers `QUEUE_FULL`, reads buffers only when the driver yields,
checks that a queued buffer stays unchanged, runs the FIFO commands found in buffers through the 2D model, halts the
context at a refused command until it is preempted and started again.

The DX part of the model (`test/emu_dx.h`) keeps the object tables, decodes every shader at `BIND_SHADER` with its own
SM4 decoder (`test/sm4_decode.h`, written from the token documents, translating back to the IR), and runs draws on the
shared software pipe (`gpu::sw::sw_pipe_draw`) over copies of its surfaces, D3D's viewport and conventions converted
back. `svga_test.cc` draws random scenes (targets of several formats, depth/stencil, mipmapped 2D textures by every
texture op, 2D array, cube, 3D and shadow textures on a second unit, swizzles, random states, primitives, indices,
restart, instances (some moved by the instance id), clears, point sizes from the state and the VS, PointCoord, wide and
stippled lines, polygon stipple, stencil reference and masks and fill modes per face, which the reference draws as the
driver's two face passes, polygon modes line and point per face on every triangle primitive, edge flags with strides 0,
1 and 4, polygon offset with integer units up to 2048 and half of them with depth writes, clip and cull distances,
matrices whose w goes through 0 or whose z is constant, FS reading the front face and the primitive id, smooth lines and
points, stippled strips and loops) through the driver and the model and the same scenes straight on the software pipe. A
fifth of the scenes place their vertices on, or a sub-pixel beside, pixel centres of a viewport over the target, many of
them stippled lines, strips and loops. Each scene runs once with a device without line widths and stipple (the driver's
GS draws them) and once with `LINE_STIPPLE` and `MAX_LINE_WIDTH` 6, and once more with bounds of 3 state objects per
table (1 sampler) and 1 shader variant (`dx-evict`: something is destroyed, never more is defined, nothing bound is
destroyed, no driver shader listed after its destruction), and once on a device with SM4.1, `CAP2_DX2` and 2x and 4x
multisampling (`dx-msaa`: every scene on 2x or 4x targets, a quarter on a later layer of an array, cleared first, with
multisample rasterization in three of four draws, random sample masks, alpha to coverage and sample shading (its FS at
the sample with every interpolated input), each target resolved whole or as a rectangle elsewhere into a texture of
random content and compared with the software pipe's per-sample planes resolved by it; depth is not compared). A side
generator adds stream output to a third of the scenes (`dx-xfb`: interleaved or one output per buffer, position, clip,
cull and point size among the outputs, ranges cut short, draws from the start, appended or without stream output,
rasterizer discard) and samples and primitive queries over another third; buffers are compared byte for byte with the
bytes around them, primitive counts exactly, samples within the pixels the driver's GS moves; a fourth one gives a
quarter of the scenes a buffer texture (`dx-texbuf`: 12 formats, float, integer and normalized, at an element offset
in its BO, fetched by the FS), and a fifth one a GL program's GS to a quarter of the draws (`dx-gs`: the primitive,
its vertices and centre as points, its outline as a line strip, or the primitive and a moved copy; a fourth on
adjacency topologies, a third writing a layer to targets without layers; three in four with the raster state the
device draws its output with); unit 1 samples by tex, txb, txl or txd, its cube maps without seamless filtering in
half the scenes (`dx-faces`). Then random blits and copies the same way, half of them through the GL 3.0 and 3.1
formats (`dx-formats`: from and to the norm, snorm, float and packed float ones, between integer formats of one kind;
one unit in the last place of the target apart, filtered ones 1/255), a draw to an integer target with blending
asked for, a 2D array target of three layers cleared whole, cleared through a colour mask and drawn by a GS to the
layer of each primitive, a mipmapped cube map (and a cube array with SM4.1) without seamless filtering sampled by tex,
txb, txl and txd in the FS and tex in the VS over directions through all faces (each byte within 2), and random vertex
programs through emitter, decoder and interpreter. The model fails resource declarations of another dimension than
their views. Mutation sample of the GL 3.x code (`run_svga.sh 200 5` per mutant, ASan reports count as kills):
`sm4.cc` 22 of 23 killed (one equivalent: a masked component), `pipe.cc` 16 of 22 (left: error paths, multiview and
stores never generated, targets of different layer counts), `query.cc` 11 of 25 (left: pending results, fence queries
and device failures; the model completes every query at submission). A draw the driver leaves out (no
whole primitive) must leave the reference unchanged. Draws with smooth lines write no depth: their lines overlap by
a pixel's fringe at shared vertices and crossings, at depths that differ in the last bits in either pipeline.
`test/run_sm4.sh` tests the decoder alone (1252 checks, 16000 fuzzed streams, a GS run on the interpreter).
`run_svga.sh 3000 5` (71187 checks): 750 scenes, 1876 draws (1037 through the driver's GS, 55 in two face passes, 244
stippled strips and loops), 749 exact, 4 of 3.3 M pixels apart; 263 scenes with stream output (482 draws, 86 appended,
97 discarded, 193 filling a buffer), 251 with queries (1303 device intervals), all samples alike; 187 scenes with the line
devcaps, 448 draws (121 through the GS, 14 in two face passes, 57 stippled strips), all 0.8 M pixels the same; 187
scenes under eviction (1911 objects and shaders destroyed for others), all exact; 187 multisampled scenes (43 on a layer
of an array), 390 draws (92 declined, nearly all for smooth lines and points, 81 shaded per sample), 239 resolves (65
by `DX_RESOLVE_COPY`), 186 exact, 1 pixel apart; 1311 blits (543 from cube map faces, cube array faces and 3D slices),
none differ; 3000 programs the same. Seeds 1 and 11 pass as well; seed 7 fails a scene whose fragment shader turns the
GS's polygon offset of a line mode (1e-5 from the reference's) into 0.01 of a float colour. Other seeds may flip a depth
test of equal depths by an ulp of a polygon offset. Depth compares allow a few steps of 24-bit z and 4e-6 of float z
(other order of operations) plus 1/64 of the step to a neighbour pixel (a vertex of the driver's GS a sub-pixel
elsewhere after the way through D3D's clip space): the steeper step along the flatter axis, so along a thin line, or the
steepest in scenes with a polygon offset factor on unfilled triangles (the GS's m of clipped triangles, times 1 + 4
factor), plus a step of the float depth's r times the units; a scene fails above 16 differing pixels (a wide line's end
column), all scenes together above 2 in 10000; blits none (the reference takes nearest texels exactly in integers,
floor(s0 + q) or floor(s1 - q)).

UNVERIFIED (only the model answers them):

- SV_VertexID without BaseVertexLocation and StartVertexLocation; SV_Position.w as the clip w;
- clip distances numbered by register rank; GL_CLAMP taken as clamp to edge; texel buffer views at an element;
- layered views and `SV_RenderTargetArrayIndex`; adjacency topologies; geometryShaderPrimitives of the pipeline
  statistics; translated draws over 512 KiB (declined);
- destroying state objects and shaders the context binds after unbinding them in the same buffer;
- 2D array shader resource views of cube map surfaces (blit sources, cube maps without seamless filtering; D3D11
  allows them), and the device's `deriv_rtx` (fine or coarse) in their level of detail;
- multisampling: `DEFINE_GB_SURFACE_V3` and `DX_RESOLVE_COPY` (layouts C:1189-1200, D:677-683), that
  `multisampleEnable` 0 gives every sample the pixel centre's coverage as GL's MULTISAMPLE off (D3D11 applies it to
  lines only; the model takes GL's meaning), the standard pattern's positions, how the device averages in a resolve
  (the model as the software pipe's resolve), `SV_SampleIndex` without use for per-sample shading;
- the rasterizer state's line width and stipple (`lineStippleFactor` sent as GL's factor minus one, as Mesa's svga
  does) and how the host rasterizes them; that a strip cut restarts the stipple counter;
- stream output: the layouts of `DX_DEFINE_STREAMOUTPUT` and `DX_SET_SOTARGETS` (svga3d_dx.h:1466-1527, 521-533),
  `registerIndex` as the output register of the last stage, a VS as that stage (Mesa's svga streams VS outputs too),
  `rasterizedStream` 0 with neither FS nor targets, a GS that writes no SV_Position then, vertices in the order of
  primitives and instances, every SET_SOTARGETS writing from its offset, offset ~0 going on at the filled size the
  surface keeps (also across other targets bound in between), the size of an appending target counted from the range's
  start; the buffer surfaces of `BIND_STREAM_OUTPUT | BIND_SHADER_RESOURCE`; that an empty scissor rectangle stops
  rasterization but not stream output;
- queries: the slot layouts (state, results 8-byte aligned), that the device writes the slot at completion, that
  inputAssemblyPrimitives counts the triangles of translated quads and polygons and is not changed by a GS, that
  `SOSTATS` counts the primitives that fitted as GL's PRIMITIVES_WRITTEN, query ids reused after their result;
- the driver's GS on the device: D3D's rasterization of its triangles is taken as the software pipe's; the ring
  bound as index buffer and as R32_UINT shader resource of the triangle words in one draw (GS or FS);
  SV_PrimitiveID counting the triangles of the list from 0 in each instance; a host compiler that contracts the GS's
  mul and add (the facing of triangles with w <= 0 relies on det(p0, p1 - p0, p2 - p0) being 0 for two equal
  positions);
- USCALED/SSCALED and three-component vertex formats; integer clears through float values;
- that the device rasterizes lines like GL, as the model does, smooth ones within `MAX_AA_LINE_WIDTH` included;
- the host's sqrt and division in the coverage of the GS's smooth lines and points (the model computes them in float);
- the LOD clamp for samplers without mipmaps (the model emulates D3D's threshold at 0);
- the decoder's own list: resinfo past the last level, rcp of 0, the sample_b clamp, integer neg as two's complement,
  movc modifiers, ld on a comparison sampler, separate comparison and default samplers.

Not supported by the decoder yet (the emitter does not produce them): umul/umad, imul high, immediate constant buffers,
`dcl_index_range`, relatively indexed inputs.

Deviations: D3D's depth bias is an integer, so fractional polygon offset units of filled triangles are truncated (the
GS's modes keep them). The GS takes m of the polygon offset from the snapped triangle where all w > 0, else from the
plane of the clip positions, and r for float depth from the vertices in front of the eye, their depth clipped to near
and far; the software pipe takes both from the snapped clipped polygon, so they differ for triangles that the view
volume or clip planes cut. The facing of triangles with a vertex at w <= 0 comes from det(x, y, w), not from the
snapped clipped polygon (slivers only). The stipple counter of smooth strips is a float sum in the scan's order, not
the software pipe's from the first segment on (last bits).

Performance deviations of polygon modes line and point, kept since the GS draws each triangle within D3D10's 1024
output values: polygons that cross a clip plane get no edges along it (GL 2.1 section 2.14.8 flags edges introduced by
clipping as boundary edges; drawing them needs the clipped polygon in the GS), and a quad or polygon is drawn as its
triangles, so the line stipple counter restarts at each triangle and each triangle has its own facing and polygon
offset slope (GL 4.6 compatibility sections 10.1.13 to 10.1.15 make it one polygon). Strictly convex planar quads and
polygons without stipple give the same pixels. `svga_test` fills the draws of these cases (`dx-unfilled`), and quads
and polygons that are not strictly convex, which GL 4.6 section 14.6.1 leaves undefined.

Next:

1. Depth bounds stay off: SVGA3D has no devcap for them (D3D11 has no depth bounds test), and an FS discard by the
   stored depth needs the depth surface as a shader resource beside a read-only depth view
   (`SVGA3D_DXDSVIEW_CREATE_READ_ONLY_DEPTH`), which holds without depth writes only, while a later fragment of the
   same draw must see the depth an earlier one wrote. Without `kPipeFeat2DepthBounds` the stack exposes nothing:
   Vulkan reports `depthBounds` VK_FALSE (vk_device.cc), libGL has no EXT_depth_bounds_test, gpu-srv refuses
   `kPipeDsDepthBounds` (pipe_srv.cc), and `pipe_draw_supported` declines the flag.
2. GL 3.x: libGL on the SM4.1 caps (`SVGA_CAPS_OUT=file svga_test`, then `gl_glsl_test caps file`, run by
   tests/host/run_tests.sh as `svga_caps`) give GL 3.3 with GLSL 3.30, checked with EXT_transform_feedback,
   NV_conditional_render, ARB_occlusion_query2, ARB_timer_query, EXT_texture_integer, EXT_packed_float,
   EXT_texture_shared_exponent, EXT_gpu_shader4, ARB_texture_buffer_object, EXT_texture_snorm and
   ARB_seamless_cube_map. 4.0 waits for tessellation, sample shading and texture gather (SM5).
   Multisampled round points and stippled lines (coverage per sample in the FS through `SV_Coverage`).
3. The shared `fixed_driver.h` rig does not apply: the driver has no fixed-function hooks, libGL's generated shaders
   take that path.
