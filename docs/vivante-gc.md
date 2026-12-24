# Vivante GC (vivante-gc)

Render engine of SoCs such as the i.MX6 (GC2000, GC3000 as "GC2000+"), i.MX8M (GC7000) and others.
The driver is in `gpu/drivers/vivante-gc/`. It is krnl's own code. Linux etnaviv, Mesa etnaviv and their rnndb
headers serve as documentation only; register numbers and the hwdb rows cite them by file:line.
It links into gpu-srv on arm and aarch64 only (`FB_PLATFORM_arm`, `FB_PLATFORM_aarch64`). probe.cc calls
`attach_vivante_gc()` on platform and boot framebuffers. The driver finds its core by the devicetree compatible
`vivante,gc`. No krnl board exposes one yet: the HAL has to list the node and switch on its clocks and power domain.

## Files

| File | Contents |
|------|----------|
| regs.h | Host, power, MMUv2, memory controller and FE registers, opcodes, RS/TS/BLT states |
| hwdb.h/.cc | Feature bits, the identity registers, the Linux hwdb rows as data, specs decoding and model fixups |
| cmd.h | Command encoder (`Cmds`), kernel ring (`Ring`): WAIT/LINK loop, tail with flushes, event and the next WAIT |
| mmu.h | MMUv1 (flat table from 0x80000000) and MMUv2 (4 KiB pages, 1024 MTLB × 1024 STLB, 40-bit addresses) |
| tiling.h | Linear, tiled, supertiled and split (multi-pipe) layouts, TS sizes, CPU tile/untile |
| rs.h | Resolve engine: copies between layouts, clears, resolves through the tile status, TS clears |
| device.h/.cc | Reset, clock gating and AXI setup, MMU setup, FE start, submits with events, hang recovery |
| mem.h/.cc | Buffers of DMA pages mapped write-combining by the CPU and through the GPU MMU (zero copy) |
| batch.h/.cc | Command chunks reused once their submit has passed |
| selftest.cc | Start-up check: clear, linear→tiled copy, fast clear resolve |
| isa.h | 128-bit shader instruction encoding (Mesa etnaviv.xml bit positions) |
| pipe.h/.cc | Pipe hooks: sys BOs, display mapping, fences, render target layouts with tile status, clears, CPU views, RS copies |
| cg.h/.cc | Shader compiler: shared IR to GC instructions, per-generation limits (`ShaderLimits`), the clip range and R/B swap of the pipe (`CgOptions`) |

## Submits and fences

The FE loops on WAIT + LINK in the ring. A submit:

- writes a tail after the commands (cache and TS flush, FE←PE stall, the event, a new WAIT/LINK);
- links the commands to the tail;
- then patches the old WAIT into a LINK to the commands.

When mappings changed, a TLB flush (GL_FLUSH_MMU, or the MMUv2 configuration flush) goes ahead of the commands.

Submit n raises event n % 30, so at most 30 submits are in flight. INTR_ACKNOWLEDGE is read-to-clear. When the FE
address stops moving for 5 s while work is queued, the core is reset and restarted.

## Memory

- MMUv1: the FE reads commands through the linear window (bus − memory_base, below 2 GiB). Buffers are mapped
  from 0x80000000. The table is limited by kDmaAllocMaxPages to 1 MiB (1 GiB of GPU addresses).
- MMUv2: the master table is loaded by a command stream at the physical ring address before the MMU is enabled. After
  that the ring and the chunks are MMU-mapped. Secure-mode cores (BIT_SECURITY and SECURITY_AHB) are refused.

## Pipe hooks

GPU addresses: the display memory (FbDev::vram_bytes) is mapped at the lowest free address `va_base` and nothing is
handed out below its end, so every hw_sys_take BO lies above it and offsets are `GPU address − va_base`. The display
memory is remapped when vram_bus changes (display_sync). Commands go into the batch of the pipe; BOs the open batch uses
take its submit number, and CPU access to a BO waits for that submit only. Fences are submit numbers.

Render targets (color_layout for kTexUseTarget BOs, pipe_zs_size for D16 and D24S8) use the native layout:
supertiled where the core has SUPER_TILED, split between two pixel pipes unless SINGLE_BUFFER. ColorSurf::tiling is
0x100 plus the `Tiling` value. Behind the pixels, a BO holds:

- the tile status, on cores with FAST_CLEAR that have an RS (not on BLT engine cores);
- `TsMeta`: whether any tile is in the cleared state, and the clear value.

A new BO is zero and so reads as "no cleared tiles". Everything that reads or writes the pixels outside a draw first
resolves the cleared tiles in place (an RS copy of the surface onto itself through its tile status) and marks it clean.

- pipe_clear: whole targets with all byte lanes become a tile status clear. Otherwise the RS clears the pixels with
  byte lanes: component masks of 32-bit colour, depth (0xeeee) and stencil (0x1111) of D24S8. It declines a scissor
  inside the target, component masks of 16-bit targets, partial stencil write masks, separate stencil targets and
  layered clears.
- CPU views (color_cpu_begin/end, color_read, pipe_tex_read/write of depth BOs) wait for the BO, then tile and untile
  on the CPU. Depth converts between the ABI's kZ24UnormS8Uint (depth in bits 0-23) and the PE's D24S8 (bits 8-31).
- color_2d: RS copies of a whole tiled BO to linear rows or to the same layout, through its tile status, and RS fills
  of whole tiled BOs. The window has to be a multiple of 16 × 4. Split sources only at their padded height.
- Display BOs get the native layout too (FbDev::tile_scanout): the display shows linear rows only, so presenting is
  a color_2d copy to the screen, or a CPU copy when the RS cannot take the window.

## Shader compiler

The GC shader cores are vec4 machines with swizzles, write masks and neg/abs modifiers, close to the shared IR. After
`compact_temps` IR temps map 1:1 to GC temps. The register layout is:

- inputs first: vertex attributes from t0; in fragment shaders t0 is the position and the varyings start at t1;
- then the outputs, the module's temps and scratch registers;
- uniforms: the constant buffers, then the immediates and the compiler's constants.

Per generation (`shader_limits()` from the feature bits):

- HALTI2 and later have integers, booleans 0/~0 (CMP with -1) and inline immediates. Earlier cores keep booleans as
  1.0/0.0 (SET) that only select, branch and kill; modules that do arithmetic with them are declined.
- Without SIGN_FLOOR_CEIL: floor = x − frc(x), ceil = x + frc(−x), sign from two SETs.
- Without SQRT_TRIG: sqrt = 1/rsq, sin/cos declined.
- SIN/COS take x·2/π, or x/π on cores with fast transcendentals. With fast transcendentals LOG/SIN/COS return two
  factors whose product is the result (Mesa etnaviv_nir.c).
- One distinct uniform per instruction unless SH_NO_ONECONST_LIMIT: the others go through a MOV to scratch.
- Division is rcp·mul, pow is exp2(b·log2 a), round half to even from floor and frc.

Not yet compiled (declined with a reason): textures, relative addressing, integer division, system values (vertex
and instance id, front face, point coordinate), more than one render target, doubles, memory, the other stages.

## Host tests

`gpu/drivers/vivante-gc/test/run_core.sh [-v]` runs the core test against `test/model.h`. The model has its own
register numbers and layout formulas and does not use the driver's encoders. It covers:

- FE parser with WAIT/LINK/STALL/EVENT;
- MMUv1/v2 walks;
- RS copies and clears in all layouts with 1 and 2 pixel pipes;
- tile status reads;
- identification cases.

`gpu/drivers/vivante-gc/test/run_cg.sh [-v] [modules]` compiles random IR modules for four core generations. Each one
runs on the instruction simulator `test/gc_sim.h` and on the IR interpreter, and the results are compared. The
simulator is written from etnaviv.xml without the driver's encoder. A mutation check flips one bit of the compiled
code and expects the comparison or the simulator's strict decoding to notice. It flips only bits the hardware reads in
instructions and lanes that a probe proves live (NOP-ing the instruction or clearing a mask bit changes a result), so
equivalent mutants are left out. At least 80% must be caught; about 90% are.

`gpu/drivers/vivante-gc/test/run_pipe.sh` runs the pipe hooks on the core model, with the device functions replaced
by stubs: a submit runs the batch on the model at once, BOs are host memory at their GPU addresses. It covers
sys BOs and offsets, fences, CPU views of all colour formats checked against the model's own pixel addresses, fast and
masked clears, depth and stencil clears with their masks, and RS copies to linear display memory. Cores: GC2000 (two
pipes, split supertiled), GC880 (tiled), GC3000 (single buffer), GC600 (no fast clear).

`gpu/drivers/vivante-gc/test/run_model3d.sh` runs directed scenes on the 3D pipe model `test/model3d.h`: fill rule
(meshes, strips with restart, edges through pixel centres), scissor, culling, perspective-correct and flat varyings,
depth (D16, D24S8), two-sided stencil, all blend equations and factors, tiled and supertiled targets, and a fast-cleared
target resolved through its tile status.

## 3D pipe model

`test/model3d.h` executes draws on the state array of the model, written from the rnndb (state.xml, state_3d.xml,
cmdstream.xml) and Mesa's documented use of the states, not from the driver. Masked fields (the `*_MASK` bits of the
PA and PE states) keep their old value. A draw goes through:

- FE: DRAW_PRIMITIVES and DRAW_INDEXED_PRIMITIVES (start, count, index offset added to each index), 8/16/32-bit
  indices with primitive restart; vertex elements from FE_VERTEX_ELEMENT_CONFIG (byte, short, int, their unsigned
  forms, normalized or not, float, half), streams at 0x064c (one stream), 0x0680 (several) or 0x14600 (HALTI2).
  A stretch of NONCONSECUTIVE-terminated elements must lie within its END bytes.
- VS on `gc_sim.h`, four vertices a run; code at 0x4000, or 0xc000 with VS_RANGE on cores with more than 256
  instructions (NEWRANGE on instruction cache cores); uniforms at 0x5000, or 0x30000 from VS_UNIFORM_BASE (HALTI1).
- PA: clipping against −w ≤ x, y ≤ w, 0 ≤ z ≤ w (the D3D range; GL's is converted in the VS, as Mesa does) and
  w ≥ PA_W_CLIP_LIMIT; viewport in 16.16 (x, y) and float (z); cull of CW or CCW triangles.
- SE/RA: 1/16 pixel positions, top-left fill rule at pixel centres (HALF_PIXEL_CENTER), scissor and clip rectangle
  (16.16, integer part exclusive on the right and bottom), depth offset (SE_DEPTH_SCALE × the larger depth slope +
  SE_DEPTH_BIAS), perspective-correct varyings, flat varyings from the provoking vertex when the shade model is flat
  and PA_SHADER_ATTRIBUTES has no BYPASS_FLAT.
- PS on `gc_sim.h` per 2×2 quad: t0 = (x + ½, y + ½, z, 1/w), varyings from t1; colour from PS_OUTPUT_REG,
  clamped with PS_CONTROL SATURATE_RT0; killed lanes are dropped.
- PE: D16 or D24S8 (stencil in bits 7:0), depth = z × PE_DEPTH_NORMALIZE rounded, stencil one- or two-sided (back
  states for CCW triangles), blending with separate alpha and the constant colour, logic op, component mask, colour
  formats X4R4G4B4 to A8R8G8B8, tiled, supertiled and split (two pixel pipes) layouts, colour and depth tile status.

Not modelled (the model reports an error): points and lines, fill modes other than solid, W depth, dithering,
vertex endian swaps, SIGN_EXTEND normalization, fixed-point vertices, instanced draws, textures.

## Unverified on hardware

- Split layouts: tile rows alternate between the two pipe halves. Also the RS dual-pipe window (pipe 1 at Y = h/2).
- SUPER_TILED_NEW on CACHE128B256BPERLINE cores (GC7000) is not handled.
- TS status values: only "cleared" (01 / 0001) is used.
- The RS resolving a surface onto itself through its tile status (Mesa does this for TS flushes).
- RS clear byte lanes: bit (address & 15) of RS_CLEAR_CONTROL's mask enables that byte (Mesa clears D24S8 depth with 0xeeee).
- Shader PMODE (bit 34, set for ALU ops as the blob does) and RMODE outside the rtz transcendental factors: not modeled.
- MMUv1 accesses beyond a 1 MiB table. Whether the FE in MMUv1 uses only the linear window.
- 3D pipe model choices (GL's behaviour where nothing documents the hardware):
  - 4 subpixel bits; the top-left rule; positive area with y down counts as CW for culling and two-sided stencil
    (Mesa swaps front and back by the rasterizer's winding, so the hardware has a fixed notion);
  - the scissor and clip rectangle exclude their integer right and bottom edge (Mesa's margins of 0x1119 / 0xffff
    keep that integer);
  - depth is z × PE_DEPTH_NORMALIZE rounded to nearest, z clamped to [0, 1] after the depth offset;
  - FragCoord in t0 holds (x + ½, y + ½, z, 1/w); components of a varying past GL_VARYING_NUM_COMPONENTS read 0;
  - blending in float on the stored precision, rounded to nearest; the 8-bit PE_ALPHA_BLEND_COLOR is used;
  - a tile written through the tile status gets the clear value in its other pixels and status 0;
  - RA_CONTROL LAST_VARYING_2X has to match a last varying of one or two components (Mesa sets it so);
  - PS output without SATURATE_RT0 outside [0, 1] is an error, as is OVERWRITE with blending or a partial mask;
  - TRIANGLE_FAN and TRIANGLE_STRIP provoking vertices as in GL.
- Not implemented:
  - the BLT engine (GC7000 copies and clears; these cores have no RS and are not attached yet);
  - the PPU flop reset of some cores;
  - dynamic frequency scaling clocks.
