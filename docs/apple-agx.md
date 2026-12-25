# Apple AGX shader compiler, ISA, descriptor and draw encoder layers

Copyright (C) 2026 René Rebe <rene@exactco.de>

The GPU side of `gpu/drivers/apple-agx` (G13, M1 / M2): an instruction encoder, a compiler from the shared
shader IR (`gpu/core/shader`), encoders of the descriptors and command words, image layouts, a draw encoder from
`gpu::pipe::State`, the pipe hooks over it, and host tests. Platform, UAT and the firmware command interface are in
`driver.cc`, `regs.h`, `uat.h`, `fwmem.*`, `fw.*`, `submit.cc` (section "Firmware interface", `docs/apple-silicon.md`).

## Sources

- Encodings: Dougall Johnson's applegpu, <https://github.com/dougallj/applegpu> (`applegpu.py`, rendered at
  <https://dougallj.github.io/applegpu/docs.html>), BSD-3. `isa.cc` cites `applegpu.py:<line>` per instruction
  (revision of 2026-12-24).
- Descriptor and command layouts: Mesa's `src/asahi/genxml/cmdbuf.xml` (Mesa 26.2.7), cited as `cmdbuf.xml:<line>`;
  word order from `agx_ppp.h`, `libagx_dgc.h`, `agx_state.c`; image layouts from `src/asahi/layout/layout.c`,
  pixel formats from `formats.c`, tile buffer allocation from `agx_tilebuffer.c`.
- Conventions applegpu leaves open come from Mesa's early asahi compiler (`src/asahi/compiler/agx_compile.c`,
  `agx_pack.c`), used as documentation only. Values taken from there are marked UNVERIFIED in the code.

## Files

| File | Contents |
| :--- | :--- |
| `isa.h`, `isa.cc` | `fb::apple_agx::isa::Emitter`: byte encoder, short/long forms by the length bit |
| `compiler.h` | `compile(Module, Key, Program)`: shader ABI, uniforms, varyings, keys |
| `cg_lir.h`, `cg.cc` | Selection to a scalar LIR of 32-bit virtual registers, constants and uniform layout |
| `cg_ra.cc` | Per-lane CFG liveness, linear scan over r1-r127 (groups consecutive), spilling to the stack, encoding |
| `desc.h`, `desc.cc` | Texture, render target (PBE), sampler, border, scissor, depth bias, varying (CF) bindings, PPP state, VDM stream (state, draws, barrier, link, terminate), USC words |
| `format.h`, `format.cc` | `abi::PipeFmt` to hardware channels, type, sampling and store swizzles, tile buffer format |
| `layout.h`, `layout.cc` | GPU tiled, twiddled and linear miptrees, compression metadata, CPU tile/detile, tile buffer layout |
| `encode.h`, `encode.cc` | Draw encoder: program variants per key, uniforms, texture/sampler state, CF bindings, USC words, PPP state, VDM draws; passes with scissor/depth bias arrays, end-of-tile and background (clear, load) programs, ZLS words, depth/stencil layout |
| `scratch.h`, `scratch.cc` | Spill stacks: per-core scratch buffer layout and block words (agx_scratch.c), the helper program that hands the blocks out (libagx helper.cl) |
| `hooks.h`, `hooks.cc` | `attach_pipe(FbDev, Backend)`: pipe hooks (caps, formats, shaders, draw, stream output, clear, fences, occlusion, primitive and fence queries, twiddled texture upload/readback) over a render submission backend |
| `gs.h`, `gs.cc` | Geometry shaders lowered to a compute step and the vertex shader of a strip draw (Geometry shaders below) |
| `test/gs_test.cc`, `run_gs.sh` | The lowered geometry programs on the IR interpreter against the shader itself and sw_pipe's strip assembly |
| `test/encode_test.cc`, `run_encode.sh` | Draws encoded into mock GPU memory, decoded by hand from cmdbuf.xml; the referenced vertex, fragment, end-of-tile and background programs run on the interpreter with the inputs the decoded bindings select; queries through the pipe hooks over a fake backend whose "hardware" adds known counts to stale slot memory (two queries in one pass, across passes, fences, losses, destroy while queued, slot reuse); hand mutations of the query code 12/12 |
| `test/desc_test.cc`, `run_desc.sh` | Encoders against hand-decoded fields and bytes; layouts against Mesa's tables measured on Metal |
| `test/agx_sim.h` | Interpreter written from the applegpu pseudocode, own field tables; registers past r0 start as a pattern, not zeros; a probe that skips one instruction's effect |
| `test/isa_test.cc`, `run_isa.sh` | Hand-assembled encodings, encoder runs on the interpreter |
| `test/cg_test.cc`, `run_cg.sh` | Compiled shaders against `gpu/core/shader/interp`, random IR, mutation check (below); spilled programs take their stack from the helper program |
| `test/scratch_test.cc`, `run_scratch.sh`, `test/scratch_rig.h` | Spill stack sizes and layout, block words, the helper program's protocol on the interpreter with its own mutation check, a spilling program on handed-out blocks |
| `test/blend_test.cc`, `run_blend.sh` | Blending, logic ops and colour masks on the interpreter's tile buffer against `gpu::sw::sw_pipe_draw` of the same state: every factor and equation per format, all logic ops, all masks, 400 random one- and two-target states, 400 random coverage states on 1, 2 and 4 samples (sample mask, alpha to coverage and one, per-sample blending) against the per-sample planes |
| `test/blit_test.cc`, `run_blit.sh` | Blit passes (resolves, sample copies, broadcasts, plain copies; mirrored and clipped) on the interpreter against `gpu::sw::sw_pipe_blit_region`; blits as draws (scaled colour nearest and bilinear, depth with conversion and filtering, stencil per bit): scissor, vertex positions, depth and stencil state of each draw, the programs on the interpreter. Tolerances: bilinear float targets 1e-5 relative and Z24 64 LSB (the coordinate in float), nearest pixels on an exact texel edge skipped (the reference rounds it in double); shares the objects of `run_blend.sh` |

## Mutation check

`cg_test` flips single bits of executed instructions and requires changed results or a fault. Equivalent mutants are
left out: instructions whose skipped effect changes nothing, bits outside the fields the interpreter decodes, and flips
under which the instruction alone computes the same on eight register files (four from a small value pool, so that
equal operands occur, four random). Random programs fold every temp and the array into the outputs. Gates: 85% of
the directed and 80% of the random flips; at 2026-12-24 94% (421/450, with spilled programs) and 88% (2589/2929),
after multisampling 93% (530/570) and 89% (2578/2912), after texture ops 92% (562/610), after storage buffers
91% (996/1090; the survivors left are mostly select conditions at bounds no test value hits), after images 90%
(1250/1390), after compute 88% (1622/1835) and 89% (2578/2912), after cull distances 88% (1703/1925), after the LIR handle fix 88% (1694/1925),
after buffer textures 88% (1746/1985).
Hand mutations of the encoder (`encode_test`): two-sided colour, clamping, polygon stipple, smooth points,
separate stencil and layered depth textures 24/24 (one equivalent mutant left out, its line removed); blit draws
(`blit_test`) 20/20 (UDiv/IDiv on non-negative values equivalent; a dead sampler setup removed); blit routing and
the program cache across backends in the hooks (`encode_test`) 4/4; integer textures and targets 9/9 and the GL 3.0
caps 4/4 (`encode_test`); stream output 44/45 (`encode_test` t_so_order, t_stream_out, t_so_hooks: the vertex order,
store addressing and index fetch in `cg.cc` 20/21, room, launch size, key and uniforms in `encode.cc` 15/15, ordering,
discard and queries in `hooks.cc` 9/9; the survivor forces the store enable of the padding threads, which repeat the
last primitive's stores with the same values for a shader without side effects); buffer textures 12/15 (`cg_test` fs tex
buffer, `encode_test` t_tex_buffer: the index mapping and outside selects in `cg.cc` 5/6, descriptor, tail and outside
values in `encode.cc` 7/9; equivalent: the inside select of the coordinate at i = n, whose texel the result select
drops, a type test of a mutant that does not compile, and the target test of a unit gpu-srv binds as a buffer only); primitive restart with stream output and queries 30/32 (`encode_test` t_stream_out, t_so_hooks,
t_restart_index: run search and assembly in `cg.cc` 10/10, runs, key and restart index in `encode.cc` 10/11, write
tracking in `hooks.cc` 10/11; equivalent: runs without primitives left in the table, which the search skips, and
dropping passed write records, which only bounds the list); geometry shaders 34/34 (`gs_test`: the lowering in `gs.cc` 25/25, `encode_test`
t_gs_hooks: the steps, draw, bindings and memory in `hooks.cc` 9/9); timer queries 48/49 (`fw_iface_test`
test_timestamps: the operations, user pointers and sizes in `submit.cc` 16/16, decoded with m1n1's TimestampCmd;
`encode_test` t_timers: intervals, timestamps, memory and lifetime in `hooks.cc` 32/33; equivalent: the latest
end as a maximum, as submissions complete in order; an unreachable guard removed); geometry completeness 68/71
(`encode_test` t_so_order, t_stream_out, t_adjacency_draws, t_gs_hooks, t_gs_capture, `gs_test`: adjacency patterns,
strip fixups and the remap variant in `cg.cc` 20/22, the remap draw in `encode.cc` 6/7, count words, `static_prims`
and the capture step in `gs.cc` 25/25, gives, prefix sums, room, queries and settling in `hooks.cc` 17/17, four of
them killed after tests for instanced adjacency draws, threads without vertices, discarded draws and adjacency index
reads were added; equivalent: the pivot test on strip adjacency entries (-2, never the -1 a pivot takes; the test
now names -1), the stage of the remap variant (it only reserves the id registers, which the variant reads), the
list draw's base instance (the uniforms come from the source draw)); layered targets 32/35 (`isa_test`,
`encode_test` t_layered and t_gs_hooks, `fw_iface_test` test_layers: the coordinate field 2/2, descriptors, tile
programs, pass layers and the vertex key in `encode.cc` 25/28, the layer slot in `cg.cc` 3/3, the render command
in `submit.cc` 2/2, four killed after the descriptor dimension check, garbage registers, the coordinate half and a
fragment shader without inputs were added; equivalent: the linear test of the PBE (the background descriptor
declines the same targets), the register count of the end-of-tile program (allocated in groups of 8 halves), and
the page alignment check of layered depth, removed as layouts of more than one layer are page aligned); smooth and
stippled lines 38/38 (`encode_test` t_lines and t_so_hooks: the list vertex mapping and end fetches in `cg.cc`,
the line draw state, keys, clip flags, flat outputs and declines in `encode.cc`, the index settling in `hooks.cc`).
At the introduction 92% (303/330) and 88% (2587/2929); before, counting every
bit of every executed instruction: 72% (236/330) and 46% (1139/2500).

## Shader ABI

- r0l is the execution mask stack (applegpu "Execution Masking"): `if_icmp`/`else_icmp`/`pop_exec` for If,
  `if_fcmp` (n 2) / `while_icmp` / `jmp_exec_any` / `pop_exec 2` for loops. Break sets r0l to the ifs inside the
  loop + 2, continue + 1, return the whole depth + 1 (a final `pop_exec 1` reactivates those lanes for the outputs),
  discard `sample_mask 0xff, 0` and r0l 0x4000.
- Vertex shaders: vertex index in r5, instance index in r6 (agx_compile.c:155), attributes loaded with
  `device_load` from uniform address pairs (the base reaches uniform words 0-127, address pairs go first).
  Outputs with `st_var`: position slots 0-3, 4 slots per varying in link order, point size last. Vertex shaders
  of point draws (also polygons in point mode) always write it: the shader's size at least 1, or the rasterizer's
  size from `UniformKind::kPointSize` when the shader has none or per-vertex size is off
  (agx_nir_lower_point_size.c:18-60, agx_state.c:5075), clamped to 1-511.95 (agx_pipe.c:2195-2203).
  Clip distances follow (agx_uvs.h:15-21): one slot per plane from 0 to the highest enabled one (variant key
  `clip_planes`), disabled or unwritten planes 0; the output select enables those planes (agx_nir_lower_uvs.c:210).
- Fragment shaders: coefficient register 0 is 1/w, 1 is z, inputs from 2 on, 4 each in link order; smooth inputs
  `iterproj` by cf 0, flat ones `ldcf` (value in the third register). Colour to the tile buffer with `st_tile`
  after `wait_pix` 0x200/3 and 0xc (agx_compile.c writeout 0xC200, 0x000C; 0x0004 for further targets), one
  register per enabled component (agx_compile.c:678-693), components of the format only.
- Blending (the hardware has none, Mesa lowers it in agx_nir_lower_tilebuffer.c): per target `wait_pix` 0x8 and
  `ld_tile` (agx_compile.c:730), GL factors and equations in float, norm sources and the blend constant clamped as
  `sw_pipe` does, dual source from `Sem::kColor1`. F16 tile formats are read as 16-bit integers and widened, norm
  formats among them clamped on load and after blending. Logic ops (unorm and integer targets, GL 4.6 17.3.9: no
  blending with a logic op) use `bitop` on the channel bits; tables of the destination alone are swapped. Colour
  masks are the `st_tile` mask; RGB10A2, RG11B10F and RGB9E5 cannot be masked (layout.h) and are written whole
  from the loaded value. Reading or keeping tile contents makes the pass type translucent (agx_linker.c:219-226).
  Unorm logic ops convert to the channel bits exactly as `sw_fmt.h` unorm() (rounded product, corrected by the fma
  remainder): one fma with 0.5 rounds 16-bit channels up early.
- sRGB (`kPipeFeatSrgb`): R8G8B8A8/B8G8R8A8 sRGB targets use the SRGBA8 tile format, so blending, clears and
  resolves see linear values and the tile buffer encodes; texture and PBE descriptors set their sRGB bits, so
  filtering is linear and the end of tile stores the tile bytes as they are.
  The blend constant is `UniformKind::kBlendColor`, clamped to the target's kind.
- Coverage (variant key `samples`, `sample_mask`, alpha to coverage and one): sample s is covered when it is in
  the API mask and colour 0 alpha >= (s + 0.5) / n as `sw_pipe` decides it (no dither, NaN none; one `fcmpsel` per
  sample builds the prefix mask). The others are killed by `sample_mask kill, 0` before the depth output and
  blending, then every colour alpha becomes 1. A shader that kills runs the tests of the remaining samples once:
  `zs_emit` does it with a depth output, otherwise `sample_mask 0xff, 0xff` before the first `st_tile`
  (agx_nir_lower_sample_mask.c:36-66, 155-176; also after `discard`). The interpreter enforces those rules.
- Multisampled targets: `st_tile` with sample mask 0xff writes every live sample. A target that is read (blending,
  logic ops, packed formats under a mask) is blended once per sample with `ld_tile`/`st_tile` sample masks 1 << s
  (agx_nir_lower_tilebuffer.c:149-158). The background program loads each sample with `texture_load` of a 2D MS
  descriptor and stores it with mask 1 << s; `PassWords::samples`, `sample_bytes` and `sample_ctl` (standard
  positions 0x88, 0x44cc, 0xeaa26e26, agx_state.c:3258) are for the render command (agx_pipe.c:1381-1385).
  Txf of k2DMS/k2DMSArray passes x, y and a word with the sample index in the low and the layer in the high half,
  LOD mode auto (agx_compile.c:1152-1172). Multisampled depth/stencil textures use the depth/stencil layout with
  samples through `pipe_tex_size` (`zs_ms_layout`).
- Sampler LOD bias (GL 4.6 eq. 8.6): units whose sampler has a bias and that the shader samples are part of the
  variant key; the bias (`UniformKind::kLodBias`, clamped to +-16 as agx_state.c:511) is added to the `txb` and
  `txl` LOD and is the register bias (LOD mode 5) of implicit lookups, the explicit LOD of vertex shader lookups.
- Texture ops (agx_compile.c:2164-2377): Txd passes 32-bit d/dx, d/dy pairs per coordinate (LOD mode 4), scaled
  by 2^bias for a sampler LOD bias (nir_lower_tex.c lower_sampler_lod_bias); cube maps take the LOD of
  nir_lower_tex.c lower_gradient_cube_map (major axis, quotient rule, -1 + 0.5 log2(L^2 max(|dx|^2, |dy|^2))) as
  Txl, as Mesa lowers them. Tg4 sets the gather component (bits 87-89: r 1, g 3, b 5, a 7; shadow targets gather
  r with the compare) with automatic LOD and all four results. Lodq sets query_lod (bits 30-31 = 2) for x
  clamped, y unclamped, with the sampler bias as LOD bias; z and w are 0. Texel offsets of sampled lookups are
  4-bit fields per coordinate in a 16-bit register (bit 91), the half after the shadow reference
  (agx_nir_lower_texture.c), so both form one register group.
- Spilling: when the linear scan runs out of registers, the single registers live there with the farthest interval
  end get 4-byte stack slots; defs store after them (loads and texture results after their wait), uses load into
  new registers before them, and allocation runs again. Groups read as a whole stay in registers. The program starts
  with `stack_adjust` of the slots plus 40 bytes in dwords aligned to 4 (agx_compile.c:3415-3418), the USC registers
  word carries the spill size bucket (agx_linker.c:195), passes report the largest stack per stage
  (`PassWords::scratch_vs/fs`, `ComputePass::scratch`).
- Spill stacks (`scratch.cc`): the first `stack_adjust` of a SIMD group makes the hardware ask the command's helper
  program for stack memory (request 0 with the size class), the end of the group gives it back (request 1). The
  helper (one thread, libagx helper.cl as documentation) reads the request from SR 144 and its argument from SR 146,
  the buffer from SR 146/147 at start and the core from SR 20, takes the core's next block list entry into the four
  stack slots (`stack_map`) or stores them back (`stack_unmap`), and answers with doorbell 48 (done) or 49 (refused);
  requests 4/5 (threadgroup memory for preemption) are refused, 15 ends it, others fault at 0xdead0000 | op << 8.
  The buffer per stage: a header of SIMD groups per core and one 88-byte entry per core index (block list pointer,
  in use, most in use, refusals, counts per size class), the block lists (16 bytes per SIMD group), then the
  blocks, each 32 threads x 4 x (8 << 2 log4) bytes, up to four per group; the first block word holds the address
  >> 8 with log4 + 1 low bits set, the others address >> 8 | 1 (agx_scratch.c:31-70, 97-168). Core indices place
  clusters at powers of two of the cores per cluster; absent cores (the per-cluster core masks) get no list. 128
  SIMD groups per core (Mesa's figure).
- Storage buffers (LdG/StG/AtomG): per dword a select of the binding's address and word index, or of 16 scratch
  bytes and index 0 when the byte address is misaligned or past `limit` = size - 3 (sw_compute.cc dword()); loads
  and atomic results out of range read 0. Stores are `device_store` i32, atomics the `atomic` instruction
  (applegpu.py:5685, Mesa constants agx_opcodes.py:311-314, bit 45 the multi-cluster coherency bit left 0; cmpxchg
  takes the new value then the comparand). Fragment helper invocations: the hardware drops their plain stores
  (agx_nir_lower_frag_sidefx.c:67-71), atomics are sent to the scratch bytes when `get_sr 63` is 0. MemBar and
  Barrier: wait, then memory_barrier and image_barrier_1-4 around the threadgroup barrier (agx_compile.c:1509-1556).
- Images (LdImg/StImg/AtomImg; 1D, 2D, 3D and arrays, cube faces arrive as 2D arrays): unit u reads through
  texture state `tex_units + 2u` (its level as a texture, `texture_load` with sampler 0 and q3 bit 43 for written
  images, agx_pack.c:879-892) and stores through the PBE at `+ 1` (`image_write`, agx_pack.c:946-987), as
  agx_nir_lower_bindings.c:62-83 orders them. The shader tests the coordinates against `kImgSize`: loads outside
  select 0 (w 1 for formats without alpha, sw_compute.cc), stores outside are skipped by an `if`. A slice of a 3D
  texture binds the whole level as 3D with the slice as z (`Key::img_slice`). Atomics go to the texel address
  (as Mesa's libagx texture.cl:126-205): level base + z layer stride + tile row, tile and Morton offset in 4-byte
  elements from `kImgAtom` (layout.cc offset()), only for R32 integer formats and R32 float exchange; helpers and
  texels outside go to the scratch bytes.
  Stores and atomics on an image the shader also loads are followed by Mesa's fences (image_barrier_1-4, for
  atomics memory_barrier and flush_memory_to_texture around them, agx_compile.c:1558-1579).
- Fragment memory writes: without `early_depth` a depth output of the interpolated Z forces late tests
  (agx_nir_lower_frag_sidefx.c), under depth func NEVER a NaN with ALWAYS in the face words (hk_cmd_draw.c:2417,
  2684). With `early_depth` and writes, kills or a depth output, `sample_mask 0xff, 0xff` runs the tests at the start
  (agx_nir_lower_sample_mask.c:182-206); later discards only exit, sample mask and alpha to coverage mask the
  `st_tile` samples, the depth output is ignored (GL 4.6 15.2.4). Tri merging is off for writing shaders.
- Instruction selection refers to emitted LIR instructions by index (`Isel::At`), never by reference: a later emit
  may grow the code. Operands that emit moves are selected before the instruction that reads them (`t_lir_growth`
  stores immediates at every capacity boundary).
- Buffer textures (Txf and Txs of `kBuffer`): the texture state is a linear 2D texture `kTexBufWidth` (16384) texels
  wide at the 16-byte aligned address below the first element, as many rows as the elements need (agx_state.c:687-697,
  hk_buffer_view.c:89-123). The shader adds the elements between that address and the first one (`kTexBuf` b 0) to
  index i, fetches (x % 16384, x / 16384) with `texture_load` at LOD 0, and selects for i >= size (`kTexSize` b 0) the
  outside values `kTexBuf` b 1-4: 0, or 1 (1.0 for non-integer formats) where the view swizzle selects one, as
  `sw_tex.cc` tex_fetch; the coordinate of such an index is 0, so no fetch leaves the view (agx_nir_lower_texture.c:
  137-155 maps it to -1 for the hardware's robustness instead). Txs is the size from `kTexSize`. `max_texel_buffer`
  is 16384 x 16384 elements (agx_nir_texture.h:15-18). Declined: the RGB32 formats (GL 4.0; Mesa reads them with
  device loads), buffer images (storage texel buffers).
- Uniforms: `Program::uniforms` names each 32-bit word (constant, constant buffer word, buffer address, texture
  size). Past 256 words the compiler loads constant buffer words, then materialises constants with moves.

## Descriptors and layouts

- Packed formats are named from the least significant bit in krnl and Mesa alike, so `formats.c` carries over:
  B8G8R8A8 is the R8G8B8A8 channel layout with a B, G, R, A sampling swizzle. The render target (PBE) swizzle names
  the shader component stored in each memory channel. Z24 is kept as Z32F with a separate S8 plane.
- GPU tiling: one 16 KiB page per tile (128x128 elements of 1 byte down to 16x16 of 64), tiles row by row,
  Morton order inside a tile (x bits on even, y bits on odd address bits). Levels smaller than a tile use the
  largest square power-of-two tile that fits. Lossless compression keeps 8 bytes of metadata per 16x16 samples.
- `run_desc.sh` reads Mesa's layout tables (allocation sizes and level offsets measured on Metal) from the Mesa
  source tarball of the T2 mirror at run time: 33792 rows, all equal.
- Samplers: black and white borders use the compact form. A custom border makes every sampler of the stage 24
  bytes, followed by the border in the format's memory channels and their types (unorm and snorm rounded to even,
  integers clamped, 16-bit floats as halves; agx_border.c), with the sampler state count "8/16 extended"
  (agx_state.c:2797-2838, agx_helpers.h:20-40). The F11/F10/F9 channels of R11G11B10F and RGB9E5 take halves as
  Mesa's float channels of up to 16 bits (u_format.yaml:829-840, agx_border.c:139-141), the exponent 0. The colour
  channels of sRGB formats take 12 bits (agx_border.c:114), compressed formats their decoded precision
  (agx_border.c:33-84): EAC 11 bits, RGTC 14, BPTC float halves, the others unorm 8 (sRGB colour 12).
- Depth/stencil textures: BOs in the driver layout (`Texture::driver_zs`) sample their depth plane as R16 unorm or
  R32 float (Z24 kept as Z32F) and the S8 plane of a stencil view as R8 uint, GPU tiled, single level, with the
  R001 swizzle of the ZS rows (formats.c); custom borders follow Mesa's `fixup_border_zs` (Z24 clamped). Format
  caps report depth formats as render targets with filtering and kS8Uint as texture.
- Register counts of the USC and stage words are in 16-bit halves. USC code, pipeline and CF binding addresses
  are 32-bit offsets from the shader heap base of the render command (Mesa `agx_usc_addr`).

## Draw encoder

- Varyings are linked from the fragment shader's inputs, grouped smooth, flat, linear (the order of the varying
  counts, agx_nir_lower_uvs.c:258), and both stages compile with that link list. CF bindings: W (slot 0) and Z
  (slot 1, frag coord Z source) always, then each input at slot 2 + (vertex slot - 4).
- Cull distances (agx_nir_lower_cull_distance.c): the vertex shader writes d >= 0 (NaN false) as 1.0 or 0.0 for
  each written distance into linear varyings (`Key::cull_mask`, kCullDist index 2 and 3, linked after the linear
  inputs); the fragment shader loads their coefficients with `ldcf` and discards where every coefficient of one flag
  is 0, i.e. the distance is negative or NaN at all vertices. Fragment shaders read the distances themselves as
  linear varyings.
- Clip z is [0, w] on the hardware: GL depth is converted in the vertex shader (`Key::clip_z_minus_one`), the
  viewport is then tz = near, sz = far - near (agx_state.c:1013-1020). GL flat shading makes colour inputs flat
  (`Key::flat_colors`); the provoking vertex goes to the CF shade model, cull word and VDM state.
- Every draw sends the full PPP state; scissors (viewport bounds clipped to the target and scissor) and depth bias
  entries accumulate per pass for the render command. Program variants are cached per key, compile errors too.
- End-of-tile program: per target the tile buffer offset into r1 and `image_write_block` through the target's PBE
  descriptor (texture state register = target), USC unk 2 = 0 and registers unk 4 = 0 as Mesa's background/EOT
  programs (agx_state.c:3209-3221).
- Background program (agx_bg_eot.c:65-130, agx_state.c:3053-3247): cleared colour targets get the clear value, the
  others their previous contents: `texture_load` at `get_sr` 80/81 (LOD register 0) through a texture descriptor of
  the target's level and layer (texture state register = target, one clamped pixel-coordinate sampler), then
  `st_tile` with the target's tile format. Counts set the "Unknown" bits 16-31 as Mesa does for background programs.
  A second program loads every target for partial renders (`PassWords::partial_bg_usc`); the end of tile is shared.
- Depth/stencil: BOs in the driver layout only (`pipe_zs_size`): a GPU-tiled Z16 or Z32F plane (Z24 stored as
  Z32F, z24 / (2^24 - 1), exact both ways), then a page-aligned S8 plane. `PassWords::zls` carries the ZLS control
  (load unless cleared, store always), plane addresses and strides, ZLS pixels, clear depth (Z16 as unorm with the
  integer flag) and 0x300 | clear stencil. A pass with a clear processes empty tiles. `zs_copy` converts between
  packed rows and the planes for `pipe_tex_read/write`, at any layer and level.
- Depth/stencil textures with layers or levels (`pipe_tex_size` = `zs_tex_size`: mipmapped, array, cube and cube
  array 2D, multisampled 2D) use `zs_layout` with every layer and level; single-level single-sample 2D stays with
  `pipe_zs_size`. Targets of one layer and level get the plane address there and the stride of the whole texture
  (`((layer stride pages - 1) << 14) | 1`, agx_pipe.c:1270-1330); views start at the first layer's planes, cube
  views take depth = layers / 6.
- Separate stencil targets (`kPipeFeat2StencilTarget`): the stencil target's S8 plane replaces that of the depth
  target in the ZLS words; both must be in the driver layout with the same samples, the pass is the smaller extent.
- Two-sided colour (`Key::two_side`): fragment colour inputs whose `kBackColor` the vertex shader writes get that
  varying linked after the colour and select it where `get_sr` 62 (backfacing) is set, as st_nir_lower_two_sided
  (the hardware has no back colour). Fragment colour clamping (`Key::clamp_color`) clamps colour outputs to [0, 1]
  before targets other than integer ones.
- Polygon stipple (`Key::poly_stipple`, per face that is filled): the fragment shader loads row y & 31 of a
  32-word pattern (`UniformKind::kStippleAddr`, rows flipped for a lower-left origin) and drops pixels whose bit
  31 - (x & 31) is clear, as agx's polygon stipple prolog (agx_nir_lower_poly_stipple.c). Dropped and culled pixels
  discard before the early test trigger so they are not counted.
- Smooth points (single-sample, points or both faces as points): the fragment shader is replaced by
  `core/util/prim_aa.cc` `point_aa_fs` (coverage from the point coordinate and its derivatives, as on GCN).
- Blits (`pipe_blit_region`): unscaled colour blits as a pass without draws that processes empty tiles. Its
  background program reads the source at sx = a + x (a - x mirrored) inside the clipped rectangle and the previous
  destination outside: the average of the samples when resolving (sample 0 of integers, the sum times 0.5 or 0.25
  as `sw_pipe_blit_region` divides), sample s for copies between equal counts, the one sample to every sample of a
  multisampled destination.
- Scaled colour, depth and stencil blits (single-sampled) are draws of internal programs (`pass_blit_draws`, as
  u_blitter): a triangle over the target from the vertex index, scissored to the clipped destination rectangle
  (`pipe::blit_span`). Nearest blits fetch texel first + (|p - origin| x step + rest) / div per axis in integers
  (`pipe::blit_steps`), bilinear ones the four texels around a + scale x FragCoord - 0.5, clamped to the edge,
  weighted as `sw_pipe_blit_region`. Depth is the depth output under ALWAYS (bilinear when converting alone);
  stencil, which programs cannot write, is a zeroing draw and one REPLACE draw per bit with that bit as write mask,
  the program discarding where the source bit is clear (util_blitter_stencil_fallback). Overlapping blits are
  declined. The programs are cached per pipe (`BlitProgs`).
- Smooth lines (on single-sampled rasterization; multisampled ones are the rasterizer's, GL 4.6 14.5.4) and
  stippled separate lines draw through core/util/line_vs (`line_draw`): the segments of lines, strips and loops,
  indexed with restart, become a list of 6 vertices (two triangles of the quad, `Key::line_vs` 6) or 2 (the
  rasterizer's line for aliased stipple) per segment. The vertex variant (`line_ids` in `cg.cc`) maps list vertex t
  to segment t / 6 or t / 2 and fetches the inputs of both ends through the stream output pattern of the source
  topology (`so_ids`, the adjacency remap machinery) and the corner number, the code of `line_vs()` places the
  corners on the grid of 1/256 pixel; `line_fs()` covers or kills from FragCoord and the segment's flat window
  ends. Parameters go in the first free constant buffer of each stage. The line draws are not culled, fill both
  faces, take the front stencil state and no two-sided colours or polygon stipple, and are offset by
  `kPipeRsOffsetLine`; flat outputs of the user's shader take the provoking end's value at every corner. Declined:
  stippled strips and loops (`line_fs()` restarts the counter per segment, GL carries it along a strip, which needs
  a prefix of the segments' pixel counts), smooth or stippled polygon edges, lines from geometry shaders (their
  vertex step reads memory, which `line_vs()` refuses); Mesa asahi ignores both flags. Depth
  bounds is not reachable: libGL has no EXT_depth_bounds_test and Vulkan reports `depthBounds` only with
  `kPipeFeat2DepthBounds`, which is not offered (no documented ISP depth bounds state; Honeykrisp reports false).
- Occlusion queries: draws with `count_samples` set visibility mode "counting" and the FRAGMENT_OCCLUSION_QUERY
  index of a 64-bit slot (agx_state.c:3565-3700); consecutive counting draws share a slot, a non-counting draw or
  `pass_query_boundary()` (to be called at query begin and end) starts the next one. `PassWords::oq_slots` sizes
  the zeroed visibility buffer of the render command (`isp_oclqry_base`, agx_pipe.c:1393); a query sums its slots.
- Query objects (`hooks.cc`, kSamplesPassed and kFence; other types stay with gpu-srv): when the `Backend` offers
  `mem_take`/`mem_give`/`losses`, each submitted pass gets its slots from 64 KiB chunks of gpu-srv memory
  (`PassWords::oq_base`, zeroed by the CPU before the submit, 256-byte granules), and the query records the slot
  ranges between its begin and end (`pass_query_boundary()`, the rest of a pass when it ends while the query is
  open). Once a pass passed its slots are added to the queries and the range is reused. A result flushes the open
  pass if it holds the query's slots, waits for the last pass with its slots, and is lost when the backend's loss
  count (failed commands, device lost) moved since the first unsummed range. Mesa uses one slot per query that the
  hardware adds to across passes (agx_query.c); per-pass slots work whether the hardware adds or stores.
  `samples_bits` 64 (64-bit slots, mesa/main/queryobj.c:1333).
- Multisampling caps: `PipeCaps::sample_counts` is the GPU's (`Backend::sample_counts`, from `regs.h`
  `sample_counts(Gen)`: 1, 2 and 4 on G13 and G14, agx_pipe.c:2227-2228) limited to the counts the encoder places
  and resolves. The render command carries the count in the utile configuration, tile buffer blocks, sample size
  and PPP multisample control of both commands (render.rs:384-403).
- Compute (`pipe_dispatch`, offered when the `Backend` has `submit_compute`): each dispatch appends a CDM launch to
  the open `ComputePass` (the stream starts with barrier 0x168, every launch ends with the full barrier 0xfffff
  and a terminate that the next dispatch rewrites into a stream link, libagx_dgc.h:223-412). Launch word 0 is the
  counts word without CF bindings, mode 1 for indirect dispatches with the address of the three workgroup counts.
  USC words: textures, samplers, uniforms, threadgroup memory (layout 0x24, `Program::local_bytes` in 256-byte
  groups), shader stage 3, registers with unk 4 = 0 as gallium's compute path, no preshader. `kNumGroups` reads
  the grid words through `kGridAddr`: an uploaded copy for direct dispatches, the indirect buffer itself. Draws
  flush the dispatches before them and dispatches the open render pass; the backend runs commands in submit order.
- Stream output (transform feedback, `kPipeFeatStreamOut` with `submit_compute`): the command stream has none, so
  the vertex shader compiles a second time as a compute variant (`Key::so`, `SoKey`) that `enc::stream_out` queues
  as one CDM launch ahead of the draw: (P vpp rounded to 64, instances, 1) threads, thread (t, i) shades vertex
  j = t % vpp of primitive p = t / vpp in the decomposition of `sw_pipe_geom.cc` put() (strip parity, fan and
  polygon pivots, quads split through the provoking vertex, `kPipeRsFlatFirst` orders), the vertex id from the
  first vertex or the index buffer plus base vertex, and stores the declared components at vertex
  (i P + p) vpp + j after each buffer's start. Primitives written are counted on the CPU: whole primitives while
  they fit in every buffer after `StreamOut::vertices`, so append and pause/resume need no counter in device
  memory and `PrimsGenerated`/`PrimsWritten` queries are exact at once. The hooks flush the open pass first (it may
  read the buffers), skip the render draw under rasterizer discard, and advance `StreamOut::vertices`. Adjacency
  primitives (GL 3.2 2.6.1, table 2.4 for strips) are captured as the triangles or lines they draw. Declined:
  vertex streams other than 0 and patches.
- Adjacency draws without a geometry shader: the adjacent vertices are only shader inputs, so the draw becomes a
  non-indexed line or triangle list of P vpp vertices whose vertex shader is a variant (`SoKey::vpp` set, no
  buffers, vertex stage) that maps the hardware vertex id through the same decomposition, index buffer and restart
  runs (`Remap` in `encode.cc`). Strip adjacency rows (0-based from 2i, even {0, -2, 2, 6, 4, 3}, odd
  {2, -2, 0, 3, 4, 6}) take the first and last primitive fixups of the table in the IR. UNVERIFIED on hardware:
  the vertex and instance id registers of the variant.
- Primitive restart with stream output or primitive queries (GL 3.1 2.8): each run between restart indices
  assembles on its own (`sw_pipe_geom.cc` restart()), so the counts need the indices. `enc::restart_runs` reads
  the index buffer in place through `Gpu::cpu` (no copy) and builds a table of the runs with primitives (first
  primitive, first position, positions; 16 bytes each) in pass memory; the compute variant finds its run with a
  branchless binary search (`SoKey::run_steps`, one load per step, variants per power of two of runs) and assembles
  within it. The restart index is compared in the index size as `sw_pipe_geom.cc` does, in the VDM state too.
  Before the CPU reads, the hooks wait for GPU writes overlapping the indices: they record the ranges written by
  captures, storage buffers and images that the shaders declare written (gfx and compute), flush queued ones and
  wait for the last overlapping submission; others are pruned once passed. The vertex shader runs twice for captured draws that are also drawn, which GL
  allows (vertex shader invocations are implementation dependent).
- Layered targets (GL 3.2 4.4.7): a pass renders `Pass::layers` layers, the fewest of its attachments (up to 2048,
  agx_pipe.c:2098). The render command gets them with its tilemap and TPC per layer, layer metadata after the heap
  metadata, tile config bit 0 and 0xe000 | (layers - 1) in unk_28 (the layered fields of queue/render.rs that
  `submit.cc` already followed). The tile programs take the layer from threadgroup z (SR 2, agx_compile.c:1506):
  the end-of-tile program stores through 2D array PBEs of the pass's layers from the attachment's first layer
  with the layer as 16-bit coordinate after a 0 for multisampled targets (agx_bg_eot.c:142-183,
  agx_compile.c:898-911), the background program loads 2D array texels (the layer half after the sample half).
  Depth and stencil step layers in pages (agx_pipe.c:1281-1284); linear layered colour targets are declined.
  Vertex shaders (and the draw of a geometry shader) write layer | viewport 0 << 16 to the UVS slot after the
  point size with both output select bits (agx_nir_lower_uvs.c:119-130, 205-217) only when the targets are
  layered (`Key::layered`); otherwise the layer output is dropped, as GL ignores it. UNVERIFIED on hardware: the
  render command's layered fields, the out-of-range layers (GL leaves them undefined), the layer coordinate of
  `block_image_store`.
- The pipe hooks are installed by `attach_pipe` once a `Backend` submits render commands; until then gpu-srv keeps
  its software pipeline (`driver.cc` leaves `hw_3d_accel` off).

## Coverage

All IR ALU ops of vertex and fragment shaders except doubles; If/Else/Loop/Break/Cont/Kill/Ret; relative temps
(select chains) and constants (bounded load); Tex/Txb/Txl/Txp/Txf (with offsets)/Txs on 1D, 2D, 3D, cube,
arrays, shadow and rect targets; FragCoord, FrontFace, Depth output, up to 8 render targets, `color0_all`;
blending, dual source, logic ops and colour masks per target (sRGB and float targets are written unchanged by a
logic op and unblended, GL 4.6 17.3.9 and Vulkan 29.2); sampler LOD bias, custom border colours, points
without a shader point size, up to 8 clip and 8 cull distances, 2 and 4 samples with sample mask, alpha to coverage and
one, Txf/Txs of multisampled textures, unscaled blits and resolves, depth and stencil textures in the driver layout.
Txd/Tg4/Lodq and texel offsets of sampled lookups. Storage buffer loads, stores and atomics in both stages
(16 bindings each), storage images (16 units each), MemBar, early fragment tests. Compute shaders: local, group
and global ids and the local index from special registers (48-51, 0-2, 80-82), group counts, shared memory with
loads, stores and atomics (`threadgroup_load/store/atomic`, one dword each with the bounds rule of `sw_compute`:
accesses outside the shared bytes go to 16 scratch bytes after them), Barrier as Mesa's sequence around
`threadgroup_barrier`, 32 storage buffers and 32 images, workgroups up to 1024 threads and 32 KiB shared memory.
Integer division by reciprocal with two corrections; min/max with the IR's NaN rule by two `fcmpsel`;
sin/cos by `sin_pt_1`/`sin_pt_2` after reduction to [0, 4).

Refused with an error: buffer images, multisampled images, VoteAny, interpolation ops, per-sample inputs and sample shading, clip distances as fragment
inputs, layer fragment inputs, viewport outputs,
geometry/tessellation stages, compute input sets (`lower_cs_sets`). Primitive, statistics and timer queries are
not offered (the hooks count samples and fences only).

Caps: 3D, cube, array and cube array textures (GPU tiled, views at their first layer), seamful cube maps
(`kPipeSamplerCubeFaces`), shadow samplers and depth clamp are offered; encode_test checks their descriptors, the
sampler bit and the cull word (hand mutations 6/6). GL 3.0 formats: integer textures and targets
(`kPipeFeatInteger`), snorm, 16-bit norm and packed float formats (`kPipeFeatFmtWide`), float filtering
(`kPipeFeatTexFloat`, agx_pipe.c:2054-2055), Z32F with and without S8 (`kPipeFeatDepthFloat`), BC4/BC5
(`kPipeFeatTexRgtc`) and gathers (`max_gather_comps` 4, agx_pipe.c:2141). RGB9E5 is sampled but not reported as
renderable, as Mesa (agx_pipe.c:2265-2267). encode_test `t_integer` runs integer texel fetches into integer targets
of 8, 16 and 32-bit channels and RGB10A2UI on the interpreter (raw words in the tile, blending ignored, XOR logic
op applied, descriptor and PBE type, end-of-tile store format against formats.c:87-135), `t_gl30_formats` the
float depth layouts; hand mutations of the integer paths 9/9. Block-compressed formats are claimed as Mesa does
(`kPipeFeatTexCompressed` BC1-3, `kPipeFeatTexRgtc`, `kPipeFeat2TexBptc`, `kPipeFeat2TexEtc2` with EAC): encode_test
`t_compressed` checks every one's descriptor (channels against formats.c:204-275, type, swizzle, size in texels,
sRGB bit), its caps, and `pipe_tex_write`/`pipe_tex_read` of sub-rectangles in texels landing as whole blocks where a
read of the full level finds them (partial edge blocks, two levels); `t_border` their custom borders; hand
mutations of the border precision 6/6 and the claims 3/3.

## Conformance gaps (2026-12-24)

What libGL and Vulkan need beyond the caps, by the level they would open.
The caps as libGL sees them: `tests/host/run_tests.sh agx_caps` (with `gl_glsl_test` built) writes them with
`AGX_CAPS_OUT=<file> gpu/drivers/apple-agx/test/run_encode.sh` and checks the GL version and extensions with
`gl_glsl_test caps`.
On 2026-12-24, with stream output, it reports GL 3.0 with GLSL 1.30 and GL_EXT_transform_feedback; with buffer
textures GL 3.1 with GLSL 1.40; with timer queries also GL_ARB_timer_query; with geometry shaders, adjacency,
layered targets and their primitive queries (`kPipeFeatGeometry`, limits of agx_pipe.c: 256 output vertices, 256
output vec4s over all of them, 32 vec4s per input and output vertex) GL 3.3 with GLSL 3.30, which
`tests/host/run_tests.sh agx_caps` requires (`-v33`). The claim needs compute submissions and the query hooks'
memory (`mem_take`, `mem_give`, `losses`).

- GL 3.0: reached with transform feedback (Draw encoder, stream output). Conditional rendering
  (NV_conditional_render) is offered with the occlusion queries: libGL waits for the result in the WAIT modes and
  draws while it is unknown in the NO_WAIT modes, as asahi does on the CPU (agx_query.c:609-626); there is no
  documented predication state in the command stream.
- GL 3.1: reached with buffer textures (Shader ABI); the caps dump also meets the 3.1 limits (uniform blocks of 64
  KiB, 12 per stage and 24 combined, rectangle textures of 16384, 2^28 texel buffer elements, 4087 uniform components,
  64 varying components, 16 texture units per stage), instancing, copy buffer and snorm formats; primitive restart
  also with transform feedback and primitive queries (Shader ABI).
- GL 3.2: reached with geometry shaders (Geometry shaders below), layered targets and layer outputs (Draw
  encoder); seamless cube maps, depth clamp, multisample textures, provoking vertex, fragment coordinate
  conventions and sync objects were in before. Vertex streams above 0 stay declined (GL 4.0).
- GL 3.3: reached with 3.2: dual source blending, RGB10_A2UI, sampler objects, explicit attribute locations,
  instanced arrays (attribute divisors in the vertex fetch), texture swizzles, boolean occlusion queries and timer
  queries (GL_ARB_timer_query, `timer_bits` 64) were in. While a
  kTimeElapsed or kTimestamp query exists, every render and compute command carries `Timestamp` operations
  (microseq.rs:117-123, 153-170): after the start and after the wait for idle in the vertex, fragment and compute
  microsequences (queue/render.rs:1025-1061, 514-551; queue/compute.rs:153-190), with the command's
  `user_timestamp_pointers` at 32 bytes of the hooks (vertex start and end, fragment start and end; compute start
  and end). The firmware writes user stamps in its own VM (drm/asahi maps them with KernelMapping, fw/job.rs:146-159),
  so the stamps come from `Firmware::stamp_take` (shared firmware heap), not from gpu-srv memory. An interval
  submits the open work at its begin and end, so a pass is either in it or not, and adds the earliest start to the
  latest end of its submissions (asahi takes the batch span as well, agx_query.c:410-418); intervals since the
  query's creation add up. A kTimestamp is the end stamp of the last submission, or the clock if there is none or
  it passed; a submission queued before the first timer query has no stamps, then the result is the clock once it
  passed (late by the polling). The clock (`pipe_timestamp`) is cntvct_el0 in ns at cntfrq_el0, as drm/asahi
  converts CNTPCT (file.rs:1108-1130); drm/asahi reports user stamps in ns (`command_timestamp_frequency_hz` 1 GHz,
  file.rs:332). UNVERIFIED: the ns unit, the time base shared with cntvct_el0 (CNTVOFF 0), and that the firmware
  writes through `user_timestamp_pointers` without other setup.
- GL 4.0: sample shading and interpolation ops, tessellation, doubles; `max_gather_comps` (Tg4 is compiled; libGL
  needs the integer claim for gathers, so it is set with that).
- Declined draws that a 2.1 context can reach: stippled line strips and loops, smooth or stippled polygon edges
  (see Draw encoder), smooth points
  on one polygon face drawn as points, scaled multisampled blits and overlapping blits. gpu-srv takes these to
  software only where software reaches the driver's layouts.

## Geometry shaders (on the compute path)

`gs.h`/`gs.cc` lower a geometry shader to two programs, `hooks.cc` runs them in three steps on one buffer from
`Backend::mem_take` (given back once the draw's submission passed):

1. The vertex shader as the stream output variant (with its primitive decomposition and restart runs) stores every
   varying the geometry shader reads: vertex (i P + p) vpp + j. Strip parity and provoking orders are those of
   `sw_pipe_geom.cc` put(), which also hands its primitives to the geometry shader.
2. The geometry shader as compute, thread (t, i) for t = p inv + q: inputs become loads (relative vertex indices
   included), the primitive and invocation ids come from t, outputs become temps. It zeroes its index region of
   2 maxv entries (rounded to 4) first, so that `return` anywhere is safe; EmitVertex below max_vertices stores the
   outputs to vertex slot t maxv + n and slot + 1 to the next index entry; EndPrimitive after a vertex skips one
   entry, which stays 0.
3. One indexed strip draw (points, line strip, triangle strip) of all regions with u32 indices and restart index 0;
   its vertex shader loads vertex index - 1 from the buffer. The hardware strips are GL's, so the primitives and
   their order match `sw_pipe_geom.cc` emit().

No count pass, prefix sum or indirect draw: the regions have a fixed size and restart entries fill the gaps
(asahi's count and prefix-sum programs, poly_nir_lower_gs.c:488-525, avoid that waste; documentation only).

The geometry step also stores the primitives each thread emitted to a count word (`gs::Param::kCntOff`).
`gs::static_prims` finds shaders whose count is fixed (every Emit and EndPrimitive at the top level, no return or
kill before the last one); then the counts are g x k and no one waits. Otherwise:
- Primitive queries alone: the counts are summed on the CPU once the draw's submission passed (`reclaim`), and a
  result waits for it (`query_result`).
- Stream output: the CPU waits for the geometry step, turns the counts into exclusive prefix sums in place and
  limits the primitives written to the room in every buffer (`so_room`) before the capture step runs.
- The capture step (`gs::lower_capture`, one thread per geometry thread) walks its index region, assembles the
  strips as `sw_pipe_geom.cc` emit() (odd triangles in the provoking order), and stores the declared components of
  primitive prefix + n at (prim vpp + j) stride + offset after `StreamOut::vertices`; primitives past the room are
  not stored. Adjacency inputs read the 4 or 6 vertices of the primitive (`Layout::adj`).
Declined: vertex streams above 0 (GL 4.0), tessellation. Tests: `gs_test` (the lowered
programs on `gpu/core/shader/interp` against the shader itself with sw_pipe's strip assembly: triangle strips with
invocations and both provoking orders, line strips from a loop with relative vertex indices, EndPrimitive inside it
and twice in a row, early return, points beyond max_vertices, adjacency inputs, the count words, `static_prims`, the
capture step against the reference order with odd strip triangles in both provoking orders and dynamic prefixes)
and `encode_test` t_gs_hooks (the steps as one compute submission on the simulator, the draw words, the regions in
memory, the memory given back and when) and t_gs_capture (static and dynamic captures with the CPU prefix, queries
alone). UNVERIFIED on hardware: the wait for the geometry step before the capture.

## Tessellation, and asahi's geometry programs (design, not implemented)

The hardware has vertex, fragment and compute stages only. Mesa emulates the others with compute programs over
device memory (src/poly, shared with Honeykrisp); the plan follows its structure on the compute path of this driver
(CDM dispatches, storage buffers, atomics, barriers):

- Vertex shaders before a geometry or control shader compile as compute variants: invoked as (count, instances, 1),
  the vertex id pulled from the index buffer without the topology, outputs stored to a vertex output buffer
  (poly_nir_lower_gs.c:1448-1504, geometry.cl:226-245). The IR's per-vertex input arrays (`vertex_arrays()`) of the
  next stage become loads from that buffer with the topology applied (geometry.cl:65-170).
- Geometry shaders become up to four programs (poly_nir_lower_gs.c): a count program writing the emitted vertices,
  primitives and stream-out primitives per input primitive (488-525), skipped when they are static; a prefix sum
  over those counts; a 1x1x1 pre-GS kernel that writes the indirect draw words and stream-out offsets and counts
  the primitive queries (969-1005, geometry.cl:295); the geometry program as compute writing an index buffer with
  restart (`EmitVertex`/`EndPrimitive` as stores, 33-62); and a hardware vertex program that shades each output
  vertex by running the geometry program for that vertex only (664-888). Static topologies skip the index buffer
  and often the compute pass (1167-1225); instancing is a loop in the program (1017-1070).
- Tessellation: control shaders run as compute, one workgroup per patch, outputs and levels in a patch buffer
  (poly_nir_lower_tess.c:94-215, tessellation.cl:22-70); the tessellator is a compute kernel sized by a count pass
  (tessellator.h:121-215); evaluation shaders run as the hardware vertex program reading the domain point and patch
  data (poly_nir_lower_tess.c:221-300, tessellation.cl:91-116), or as compute when a geometry shader follows.
  `gpu/core/util/sw_tess.cc` (Vulkan chapter 21 rules) is the reference for the tessellator kernel on the
  interpreter, `sw_pipe_geom.cc` for geometry shader output order.
- Memory: a per-pass heap with a bump allocator for the variable outputs (geometry.h:111-143), sized from the
  counts, so no fixed limits on emitted vertices beyond the shader's declared maximum.
- Transform feedback: the command stream has no stream-out state (cmdbuf.xml) and Metal has none; asahi layers it
  on the geometry emulation, adding a passthrough geometry program whenever the last vertex stage has outputs for
  bound targets (agx_state.c:4293-4302). The pre-GS kernel gets per buffer the base, size, the offset counter and
  the generated/overflow query slots (agx_state.c:3931-3975) and writes whole primitives only; buffers written are
  flushed from their readers before the next draw (agx_state.c:4840-4860); direct draws without geometry stages
  count generated primitives on the CPU (agx_streamout.c:146-176). Without geometry shaders this driver captures
  with the vertex shader's compute variant (Draw encoder, stream output); a geometry shader would store from its
  own program with the counts of the pre-GS kernel.
- Missing pieces before this can run: VDM indirect (indexed) draws consuming the pre-GS draw words, the firmware
  compute commands ordered before the render command of the same pass with a barrier, layered targets and layer
  outputs.

## Open before attach_pipe

- Lossless compression of targets and depth (kept off while the CPU copies tile and detile).
- Statistics queries, and primitive queries of geometry stages (those of vertex-only draws are counted on the
  CPU, see stream output): Mesa counts them
  into query memory with shader atomics (fragment invocations in the FS prolog), a compute kernel over the draw
  parameters for the input assembly and vertex counts and the geometry emulation for clipping primitives
  (agx_state.c:3835-3870, 4930-4960, agx_query.c:256-330).

## Firmware interface

Sources: drm/asahi (Linux `drivers/gpu/drm/asahi`, cited as `<file>.rs:<line>`), m1n1 `proxyclient/m1n1/fw/agx`
for the structure layouts of the host model, the Asahi GPU documentation; documentation only, no code copied. The
firmware is loaded and started by the bootloader (m1n1 with its reserved-memory regions and the UAT handoff);
nothing is embedded.

Supported firmware (driver.rs:181-196), read from the DT property `apple,firmware-compat` (falling back to
`apple,firmware-version`) and selected by `fw::select_ver` (`fwlayout.h`):

| Firmware | GPUs |
| :--- | :--- |
| 12.3 | G13 (t8103, t6000-t6002) |
| 12.4 | G14G (t8112) |
| 13.5 | G13, G14G, G14X (t6020-t6022) |

Other versions and G15 and later refuse to boot the firmware (`agx=failed:<reason>` in the status). The
structures are data-driven per version and GPU (`fwstructs.h` schemas, `fwlayout.h` offsets per (V, G)).

| File | Contents |
| :--- | :--- |
| `uat.h` | UAT page tables (16 KiB pages, 3 levels), protections (pgtable.rs:72-134), handoff lock, TTB slots |
| `regs.h`, `hwcfg.h` | Chip table, ID registers, mailbox/ASC constants, firmware MMIO windows, preemption sizes per chip |
| `fwmem.h`, `fwmem.cc` | DMA buffers in contiguous 16 KiB groups, firmware/GPU IOVA heaps with garbage lists |
| `fw.h`, `fw.cc` | Boot (VMs, heaps, channels, InitData), device control, events (fault, timeout, GrowTVB, channel error), stamps, retire, recover |
| `submit.cc` | Work queues, barriers, TVB/buffer manager, render (TA + 3D) and compute commands, gpu-srv memory |
| `driver.cc` | DT/RTKit platform side, backend callbacks for `hooks.cc`, status |
| `test/fw_model.*`, `run_fw_model.sh` | m1n1 structure model: layouts by name per (V, G), microsequence and command decoders |
| `test/fw_cross_test.cc`, `run_fw_cross.sh` | `fwstructs.h` offsets against the m1n1 model for every version and GPU |
| `test/uat_mem_test.cc`, `run_uat_mem.sh` | Page tables, handoff, heaps |
| `test/fw_iface_test.cc`, `run_fw_iface.sh` | Fake firmware over the real `fw.cc`/`submit.cc` (below) |

Memory: the firmware VM (TTB slot 0, the bootloader's upper tables plus our lower half) holds the firmware
structures; gpu-srv's VM is slot 1 with the code window [4 GiB, 6 GiB) above `usc_base` = 4 GiB, USC pass memory
[6, 8) GiB, pass memory [8, 16) GiB, the display carveout at 16 GiB (page phase kept), system memory at 32 GiB.
Pass memory and code are allocated in the driver and mapped once (zero copy for the encoder); gpu-srv's buffers
are mapped from their own pages in contiguous 16 KiB groups. CPU views of driver memory are write-combined,
`agx.cached=1` maps the gpu-srv side cached.

Ordering: one work queue per pipe (vertex, fragment, compute) on priority 2; the fragment command waits for its
vertex stamp (internal barrier), compute waits for the last fragment, vertex for the last compute (queue
barriers, uuid 0xffffbbbb). At most 127 submissions are outstanding (workqueue.rs:64). Events are drained in
`submit`, `passed` and `wait`, and while gpu-srv is idle with commands outstanding through `Firmware::service()`
from the chained `FbDev::hw_rest` (every 50 ms, kRestMs in gpu-srv), so a GrowTVB request (+10 blocks) of a long
frame is answered without a further submit. The HAL gives the GPU device its ASC mailbox's "recv-not-empty" AIC
line (`resolve_aic_irqs`); the driver claims it and sets `FbDev::wake_irq`/`hw_irq`, so gpu-srv's blocking receive
also ends on that interrupt (`kIpcRecvWakeIrq`) and `agx_irq` services the firmware at once. Draining the mailbox
lowers the level-triggered line; more than one service's worth of messages keeps it raised for the next wake.
`hw_rest` stays as the fallback poll; `/dev/fb0/ctl` shows `irq=` (0 without the line) and `irqs=`.
fw_iface_test models the mailbox line (raised by events, lowered by the drain).

Spilling: the helper program is built once into the code heap; each stage (vertex, fragment, compute) keeps one
spill stack buffer in gpu-srv's VM, sized for the largest stack seen and replaced when a larger one comes (the old
one is freed when the submission that replaced it retires). The commands carry `helper_program` = code offset from
`usc_base` | 1, `helper_arg` = the buffer, `helper_cfg` 0 (no preamble spills; compute leaves 0x40 off as gallium
does), and the vertex command `uses_scratch` (agx_pipe.c:1412-1421, 1530-1536, render.rs:1329-1331); on G14X the
registers 0x11801/0x11809/0x11f71, 0x11821/0x11829/0x11f79 and 0x11841/0x11849/0x11f81.

Faults halt the firmware: the pending stamps name the failed slot and value, the submission is marked failed
(`gpu_reset` with `guilty`), and `halted`/`resume` restart it (gpu.rs:1005-1105). A wait over 5 s or a firmware
crash declares the device lost (`hw_lost`); all outstanding work then counts as passed and submits are refused.

### Host test

`run_fw_iface.sh` boots `fw.cc` and `submit.cc` for 12.3/G13, 12.4/G14, 13.5/G13, 13.5/G14 and 13.5/G14X
against a fake firmware written from m1n1's layouts, which walks the UAT itself and executes the work queues:
boot messages and Initialize tag, TTB slots, InitData UAT level info, HwDataB io mappings and the G14X SRAM
window, buffer manager control at both addresses; every `PassWords` field in its firmware field by m1n1 name (the
register lists on G14X), attachments resolving to video memory, the zeroed occlusion slots, microsequences
(start, wait, finalize with the branch back, end), with `ts_base` the `Timestamp` operations around the wait,
whose user stamps the fake firmware writes into the firmware VM; compute encoder and end address; pass, code, video memory and
system memory resolving to their pages; barriers, stamp steps of 0x100, `passed`/`wait` and
`pending_submissions`; GrowTVB ack and the new blocks, also for a held frame served by `service()` alone; spilling renders and compute: helper fields or registers,
the helper program in the code heap; 2- and 4-sample renders (utile configuration, tile buffer blocks, sample
size and PPP control in the structures or registers of both commands, 8 samples refused; hand mutations of these
fields in `submit.cc` 5/5); and per present core (24 of 4 clusters on G14X with gaps) a stack from the
helper program run on the interpreter against the buffer in GPU memory, its blocks mapped inside the buffer, given
back, the counts written to GPU memory; stacks replaced when larger, reused when smaller; a fault with pending stamps; a timeout; the blob checks (also another TTB region);
DestroyContext at teardown; the visibility slots of the pipe hooks (`PassWords::oq_base`) in the command. At
2026-12-24 1495 checks, 3670 with spilling, 3711 with the query slots, 3864 with multisampling, 3924 with
`service()` (its mutations 2/2); mutation check of `fw.cc`/`submit.cc`/`fwmem.cc` 38/38
killed (first run 32/34: the survivors led to the doorbell routing check and the refusal reasons in the blob test)
and of `uat.h`/`fwmem.cc` against `run_uat_mem.sh` 9/9.

### First hardware run

1. Boot with `agx.fw=1` only. `cat /dev/fb0/ctl` must show `agx=ready` with the expected `fw=`, `clusters=` and
   `cores=`; `agx=failed:<reason>` names the step. Check the log for firmware log lines (`fwlog=` counts them).
2. Then `agx.fw=1 agx.3d=1`: `agx=3d`, `hw_3d_accel` set. Run one clear-only pass, then a triangle, then a
   compute dispatch; `submits=` and `done=` must match, `faults=`, `timeouts=` and `chan_err=` stay 0.
3. A resolution increase (TPC regrow) and a scene large enough for `tvb_grow=` to count; `irq=` must name the
   mailbox line (578 on t8103) and `irqs=` count during rendering, not stay at 0 (then the 50 ms poll serves).
4. A program that spills (more live values than registers, in the vertex, fragment and compute stage): the result
   must match the software path; a fault at 0xdead00xx means the helper got an unknown request.
5. Occlusion queries (piglit occlusion_query, arb_occlusion_query2) with draws in one pass and across passes, and
   2x/4x multisampled targets with resolves (ext_framebuffer_multisample): counts and resolved pixels against the
   software path.
6. GL 2.1 conversions against the software path: piglit two-sided colour (vp-two-side, glsl-gl_FrontColor and
   back colour tests), clamping (arb_color_buffer_float clamp), polygon stipple (gl-1.0-polygon-stipple, with a
   window y flip), point smooth (point-sprite and smooth point tests), depth cube and array textures
   (fbo-depth-array, texture shadow cube), separate stencil attachments (fbo-stencil, fbo-depthstencil), scaled
   and depth/stencil blits (fbo-blit-stretch, fbo-depthstencil blit, fbo-blit-d24s8).
7. GL 3.0 formats: piglit ext_texture_integer (fbo-integer, texture-integer-glsl130, fbo-blending-formats
   GL_EXT_texture_integer), arb_texture_float and arb_color_buffer_float filtering, ext_packed_float,
   ext_texture_shared_exponent (sampling only), arb_depth_buffer_float (fbo-depth-formats, depthstencil-render-miplevels
   with 32F_8), ext_texture_compression_rgtc and arb_texture_gather tests: against the software path.
   Compressed formats: piglit ext_texture_compression_s3tc (s3tc-texsubimage, s3tc-teximage), arb_texture_compression_bptc
   (bptc-modes, bptc-float-modes), oes_compressed_etc2_texture (etc2 miptree), texture border colour tests of
   compressed and sRGB formats (texwrap formats-s3tc, texwrap GL_EXT_texture_sRGB).
8. Transform feedback against the software path: piglit ext_transform_feedback (order, interleaved, separate,
   tessellation for the strip, fan and quad decompositions, overflow-edge-cases, primgen, discard-drawarrays,
   discard-bitmap, intervening-read, immediate-reuse, generatemipmap, max-varyings), arb_transform_feedback2
   (pause-counting, draw-auto); a compute command queued before the render command that reads its buffers must
   see the stores.
9. Buffer textures against the software path: piglit arb_texture_buffer_object (formats float, formats integer,
   texture-buffer-size-clamp, render-no-bo, max-size with 2^28 elements of 1 byte) and ARB_texture_buffer_range at
   offsets that are not a multiple of 16 bytes; an index past the size must read 0 (1 where the swizzle selects one).
10. Primitive restart with transform feedback and primitive queries: piglit ext_transform_feedback primgen with
   restart, arb_transform_feedback2 draw-auto after an indexed restart draw, glsuite restart counts on strips, fans
   and loops; indices written by a compute shader or a capture just before must be waited for (stale counts show
   an ordering fault). Check the VDM restart index with an 8- and 16-bit index buffer and index 0xffffffff.
11. Geometry shaders once claimed (not before adjacency and layered targets): the compute step's stores and the
   strip draw against the software path (piglit glsl-1.50 geometry tests, emit and end-primitive counts beyond
   max_vertices, invocations); stale vertices from a previous draw show the region reuse is wrong.
12. Timer queries: piglit arb_timer_query (timestamp-get, time-elapsed, query-lifetime) and
   ext_timer_query time-elapsed; nonzero increasing stamps in the 32 bytes of a pass mean the firmware writes the
   user pointers; a GL_TIMESTAMP query compared with glGetInteger64v(GL_TIMESTAMP) checks the shared time base
   (an offset or a factor of 24e6/1e9 shows the unit or CNTVOFF is wrong).
13. If renders show stale data, retry with `agx.cached=1` to tell coherency from command errors.
14. Without the options the firmware is not touched and gpu-srv renders in software.

### Firmware UNVERIFIED (nothing here has run on hardware)

- All firmware structures, values and the boot order are drm/asahi's; only the layouts are cross-checked
  against m1n1. ver_info of 13.5, the RuntimePointers buffer sizes, preemption buffer sizes and the G14X SRAM
  window come from drm/asahi tables.
- The bootloader handoff: m1n1's page tables adopted as the firmware's upper half, the TTB slot page and the
  handoff region from reserved-memory; the copied hw-cal-a/b and globals blobs are only checked for their size,
  chip id, `unk_30`, the timestamp area and hw-cal-b's TTB base (m1n1 `gpu_region_base` at chip_id + 0x108, +
  0x110 from 13.0b4, cross-checked against the m1n1 model) against the uat-ttbs region; a mismatch refuses the
  boot with "hw-cal-b blob does not match the TTB region".
- Write-combined CPU views of uncached GPU mappings as the coherency model; cached firmware heaps flushed by
  DestroyContext with `ctx_0 = ctx_1 = 0xff` before freed memory is reused.
- The display carveout mapped as whole 16 KiB pages: the partial pages around it are reachable by the GPU at
  addresses the driver never hands out.
- Fault address `<< 6`, pending-stamp slot field (`>> 4` on 13.5, `>> 3` before), `halted`/`resume` handshake
  with a 100 ms wait; timeouts of 1 s (Initialize, ring full, device control) and 5 s (wait).
- GrowTVB answered from the mailbox interrupt (as drm/asahi); with the line missing, at the next
  `submit`/`passed`/`wait` or within 50 ms by `hw_rest` polling. That the firmware sends a mailbox message for every
  event it posts (gpu.rs:363-378) and that the line drops once the AP drains the mailbox.
- The 127-job limit counted over all queues (Asahi counts per queue; ours is stricter).
- `Timestamp` operations: the start flag in bit 31, `update_ts` at the command's own pointer, `unk_ts` at the
  render commands' `unk_ts` and the compute command's `context_store_req` from 13.0b4 (as drm/asahi), uuid 0; the
  user stamps in the shared firmware heap.
- Spilling: `helper_program` as the offset from `usc_base` (Mesa passes the low 32 bits of the address; equal
  here), `helper_cfg` 0, one buffer per stage shared by the vertex work of one render and the fragment work of the
  previous, 128 SIMD groups per core, block alignment to the block size (Mesa's; the words need only 2^(9 + log4)).

## UNVERIFIED

- All descriptor and command fields are Mesa's reverse-engineered layouts and are not checked on hardware here;
  fields named unknown there stay zero, except the fixed values Mesa sets (fragment control bit 9).
- Which barrier bits a draw needs per chip (Mesa sets unknown bits 4-26 by chip in `agx_vdm_barrier`), PPP
  fragment control 2 and varying word 2, extended (custom border) sampler tables: the stride of 24 bytes and the
  channel order; whether sRGB textures decode the border (GL keeps it linear), quantisation of norm borders.

- Float condition codes 3, 5, 6, 7 have contradictory descriptions: only eq, lt, gt are used.
- `sin_pt_1`/`sin_pt_2` split, `rsqrt_special` special cases, `rint` rounding, saturation of NaN and -0.
- Denormals: the interpreter flushes 32-bit float sources and results.
- Texture: q3 = 12, LOD modes 5 (bias) / 6 (lod) as fp16 halves, layer as a rounded u16 half, texture_load LOD as
  a 16-bit integer, shadow reference register, cube array layer units.
- `st_var` bit 31, `st_tile` bit 55 (blob values), `wait_pix` semantics, `sample_mask` live 0 as discard,
  `zs_emit` ordering against `st_tile`.
- CF binding slot space (W 0, Z 1, varyings from 2) and the UVS grouping as Mesa uses them; whether r5/r6 hold
  base vertex / base instance (instanced attributes add `kBaseInstance` to r6, as the VDM index list has no base
  instance field, cmdbuf.xml:865-899; only tessellation draws have one), iter centre vs centroid.
- Background loads with 32-bit pixel coordinates (Mesa reads 16-bit ones) and texture_load LOD 0 relative to the
  descriptor's first level; the depth/stencil layer stride field for single layers (pages - 1 clamped at 0, Mesa
  computes it unclamped); ZLS without compression; the interpreter's tile buffer format conversions (norm formats
  round to nearest even, integers keep their low bits).
- `image_write_block` fields Mesa sets without explanation (bit 31, 9 at bit 43, bit 67), the background program's
  `wait_pix` sequence, front face winding with the framebuffer's y down, PPP fragment face 2 as a disable ANDed with
  the face word (agx_helpers.h:180).
- Blending: `wait_pix` 0x8 before `ld_tile` next to the older store sequence, `ld_tile` into 32-bit registers
  (16-bit integers zero-extended for F16 targets), `fadd` with a 16-bit source as the f16 to f32 conversion, the
  translucent pass types, `bitop` truth tables 0x3 and 0xc as undefined; float targets with a logic op stay unblended
  (GL), where `sw_pipe` blends them.
- Spilling: `stack_store`/`stack_load` offsets in bytes (agx_lower_spill.c:41; applegpu counts memory indices in
  elements elsewhere), their constants i1 1, i2 0, i5 4, `stack_adjust` in dwords with Mesa's 40 extra bytes and its
  constants, the spill size bucket of the USC registers word, unwritten stack slots (the interpreter returns a
  pattern; registers read before written start as 0, so their slots are stored 0 first).
- Helper program: the doorbell sequence and `stack_map`/`stack_unmap` with Mesa's unexplained constants (q4, q5 16,
  bits 24, 26, 47), the SR numbers 20, 144, 146, 147, `jmp_if_skipping_doorbell` taken without active threads, the
  fence before exit; the interpreter's model of the hardware side (one request per group at its first
  `stack_adjust`, freed at `stop`; dword i of lane l at block i / bd, byte ((i % bd) x 32 + l) x 4) is this driver's
  own reading, not documented anywhere. Helper mutation check 84% (3354/3952, all decoded bits, no equivalence
  filter).
- Clip distances: the hardware clipping against the clip group slots is not exercised by the interpreter (only
  the slots the vertex shader writes and the output select bits are tested); whether sparse plane bits compact
  the slots (planes up to the highest enabled one are always selected here, as Mesa does).
- Occlusion: whether the hardware adds to the slot or stores the pass count (the slots are zeroed before each
  pass, which is right for both), the slot size of 8 bytes, the counting mode values, CPU reads of the slots
  through the write-combined gpu-srv mapping after the pass passed (with `agx.cached=1` they rely on coherency).
- Texture ops: gradient order (Mesa's collect), query_lod results against GL's textureQueryLod (x for mipmap
  filters none and nearest), gather texel order (GL's (i0,j1), (i1,j1), (i1,j0), (i0,j0) assumed), the offset
  nibbles and their register after the reference, cube gradients done in the shader (Mesa notes that native cube
  gradients did not work).
- sRGB: the SRGBA8 tile format's conversions (the interpreter encodes and decodes as GL 4.6 eq. 8.17 and 17.1)
  and that the PBE sRGB bit does not encode again.
- Multisampling: the `st_tile`/`ld_tile` sample mask field and its register form, `sample_mask` with register
  operands, the test trigger `sample_mask 0xff, 0xff` without depth output, the MS texture_load coordinate word,
  ZLS of multisampled depth (the layout with samples, no sample count in the ZLS words), the blit pass without
  draws (Mesa resolves with a draw, u_blitter), texture_load of a sRGB source as linear before averaging.
- Images: `image_write` fields (applegpu's dim bit 3 at 55, Mesa's coherency 9), the PBE of a storage image with
  layers for arrays and 3D, `texture_load` of coordinates outside under sampler 0 (the result is discarded; its
  wrap mode keeps the read inside), image writes of helper invocations dropped by the hardware as plain stores.
- Storage: the `atomic` encoding (applegpu models bits 45-46 as one field that selects 64-bit min/max with
  cmpxchg; Mesa's reading is used), the hardware dropping helper stores, NaN depth under ALWAYS for NEVER, the
  barrier sequence, and that writes of a pass are visible to later passes without more than the pass end.
- Stream output: device stores of a compute command visible to the render and compute commands submitted after
  it (the CDM full barrier and submit order, as for dispatches), `device_load` of 8 and 16-bit indices
  zero-extended, the grid position SRs 80/81 as the thread's (t, i).
- Compressed formats: decoding of BC1-7, ETC2 and EAC by the texture unit as Mesa claims it, the border precisions
  of agx_border.c (12-bit sRGB colour, 14-bit RGTC, 11-bit EAC) and that BC1 three-colour blocks read alpha 0.
- GL 3.0 formats: texture_load of integer formats returning 32-bit words (sint sign-extended, assumed by the
  integer test's texel model), the PBE packing RGB10A2UI from I16 tile channels and truncating 8 and 16-bit
  integers, BC4/BC5 decoding and 32-bit float filtering as Mesa claims them.
- Blit draws: the stencil REPLACE per bit under the write mask, depth output of converted formats, texture_load
  of depth and stencil planes in the blit programs.
- GL 2.1 conversions: `get_sr` 62 as backfacing with the PPP winding (two-sided colour), the polygon stipple
  `device_load` from the pattern upload with the window y flip, discards ahead of the early test trigger for
  culled and stippled pixels, smooth point coverage from point coordinate derivatives, ZLS addresses and the layer
  stride at a texture's layer and level (Mesa's agx_pipe.c), the S8 plane of a separate stencil target in place
  of the depth target's.
- Smooth and stippled lines: the rasterizer's subpixel grid that `line_vs()` snaps the segment ends to (1/256
  assumed), triangles of the quads without seams along their shared diagonal, flat window ends interpolated
  exactly as `ldcf` returns them.
- Compute: the CDM block layouts and barrier bits, registers unk 4 (0 in gallium's compute path, 1 in the linked
  path), which SIMD group a thread index lands in (x fastest, 32 threads each assumed by the interpreter),
  threadgroup memory starting undefined, `threadgroup_atomic` bit 40 for cmpxchg (applegpu 0x81, Mesa 0x80 is
  used), the local memory index register form (Mesa's half index), the SR numbers of the compute positions.
- Cull distances: that `ldcf` of a linear varying returns three coefficients that are all 0 exactly when the value
  is 0 at every vertex (Mesa's test); packed float borders as halves on the hardware.
- Buffer textures: a linear 2D view wider than any texture Mesa samples linearly (16384 texels, Mesa's own figure),
  `texture_load` of linear rows at a stride of 16384 x the texel size, constant one swizzles reading an integer 1 for
  integer formats (encode_test's texture model assumes it).
- Primitive restart: the VDM restart index compared with the index masked to its size (GL and sw_pipe semantics; Mesa
  writes gallium's value, agx_state.c:5210), device loads of the run table from the compute variant; CPU reads of index buffers that
  the GPU wrote rely on the write-combined view after the wait (as every CPU read of GPU results).
- Depth/stencil textures: sampling the ZS planes with the colour texture descriptor (Mesa samples them through the
  same ail layouts, but the zs flag of the layout is not checked against the descriptor here).
- Geometry: adjacency draws through the remap vertex variant (the hardware vertex and instance id registers as
  its inputs), the CPU wait for the geometry step before a dynamic capture, `device_load` of the count words
  written by the step before in the same compute submission.
