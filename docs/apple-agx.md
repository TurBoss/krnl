# Apple AGX shader compiler, ISA, descriptor and draw encoder layers

Copyright (C) 2026 René Rebe <rene@exactco.de>

The GPU side of `gpu/drivers/apple-agx` (G13, M1 / M2): an instruction encoder, a compiler from the shared
shader IR (`gpu/core/shader`), encoders of the descriptors and command words, image layouts, a draw encoder from
`gpu::pipe::State`, the pipe hooks over it, and host tests. Platform, UAT and firmware queues are in `driver.cc`,
`regs.h`, `uat.h` (see `docs/apple-silicon.md`).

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
| `cg_ra.cc` | Per-lane CFG liveness, linear scan over r1-r127 (groups consecutive), encoding |
| `desc.h`, `desc.cc` | Texture, render target (PBE), sampler, border, scissor, depth bias, varying (CF) bindings, PPP state, VDM stream (state, draws, barrier, link, terminate), USC words |
| `format.h`, `format.cc` | `abi::PipeFmt` to hardware channels, type, sampling and store swizzles, tile buffer format |
| `layout.h`, `layout.cc` | GPU tiled, twiddled and linear miptrees, compression metadata, CPU tile/detile, tile buffer layout |
| `encode.h`, `encode.cc` | Draw encoder: program variants per key, uniforms, texture/sampler state, CF bindings, USC words, PPP state, VDM draws; passes with scissor/depth bias arrays, end-of-tile and clear background programs |
| `hooks.h`, `hooks.cc` | `attach_pipe(FbDev, Backend)`: pipe hooks (caps, formats, shaders, draw, clear, fences, twiddled texture upload/readback) over a render submission backend |
| `test/encode_test.cc`, `run_encode.sh` | Draws encoded into mock GPU memory, decoded by hand from cmdbuf.xml; the referenced vertex, fragment, end-of-tile and background programs run on the interpreter with the inputs the decoded bindings select |
| `test/desc_test.cc`, `run_desc.sh` | Encoders against hand-decoded fields and bytes; layouts against Mesa's tables measured on Metal |
| `test/agx_sim.h` | Interpreter written from the applegpu pseudocode, own field tables; registers past r0 start as a pattern, not zeros; a probe that skips one instruction's effect |
| `test/isa_test.cc`, `run_isa.sh` | Hand-assembled encodings, encoder runs on the interpreter |
| `test/cg_test.cc`, `run_cg.sh` | Compiled shaders against `gpu/core/shader/interp`, random IR, mutation check (below) |

## Mutation check

`cg_test` flips single bits of executed instructions and requires changed results or a fault. Equivalent mutants are
left out: instructions whose skipped effect changes nothing, bits outside the fields the interpreter decodes, and flips
under which the instruction alone computes the same on eight register files (four from a small value pool, so that
equal operands occur, four random). Random programs fold every temp and the array into the outputs. Gates: 85% of
the directed and 80% of the random flips; at 2026-12-24 92% (303/330) and 88% (2587/2929). Before, counting every
bit of every executed instruction: 72% (236/330) and 46% (1139/2500).

## Shader ABI

- r0l is the execution mask stack (applegpu "Execution Masking"): `if_icmp`/`else_icmp`/`pop_exec` for If,
  `if_fcmp` (n 2) / `while_icmp` / `jmp_exec_any` / `pop_exec 2` for loops. Break sets r0l to the ifs inside the
  loop + 2, continue + 1, return the whole depth + 1 (a final `pop_exec 1` reactivates those lanes for the outputs),
  discard `sample_mask 0xff, 0` and r0l 0x4000.
- Vertex shaders: vertex index in r5, instance index in r6 (agx_compile.c:155), attributes loaded with
  `device_load` from uniform address pairs (the base reaches uniform words 0-127, address pairs go first).
  Outputs with `st_var`: position slots 0-3, 4 slots per varying in link order, point size last.
- Fragment shaders: coefficient register 0 is 1/w, 1 is z, inputs from 2 on, 4 each in link order; smooth inputs
  `iterproj` by cf 0, flat ones `ldcf` (value in the third register). Colour to the tile buffer with `st_tile`
  after `wait_pix` 0x200/3 and 0xc (agx_compile.c writeout 0xC200, 0x000C; 0x0004 for further targets).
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
- Register counts of the USC and stage words are in 16-bit halves. USC code, pipeline and CF binding addresses
  are 32-bit offsets from the shader heap base of the render command (Mesa `agx_usc_addr`).

## Draw encoder

- Varyings are linked from the fragment shader's inputs, grouped smooth, flat, linear (the order of the varying
  counts, agx_nir_lower_uvs.c:258), and both stages compile with that link list. CF bindings: W (slot 0) and Z
  (slot 1, frag coord Z source) always, then each input at slot 2 + (vertex slot - 4).
- Clip z is [0, w] on the hardware: GL depth is converted in the vertex shader (`Key::clip_z_minus_one`), the
  viewport is then tz = near, sz = far - near (agx_state.c:1013-1020). GL flat shading makes colour inputs flat
  (`Key::flat_colors`); the provoking vertex goes to the CF shade model, cull word and VDM state.
- Every draw sends the full PPP state; scissors (viewport bounds clipped to the target and scissor) and depth bias
  entries accumulate per pass for the render command. Program variants are cached per key, compile errors too.
- End-of-tile program: per target the tile buffer offset into r1 and `image_write_block` through the target's PBE
  descriptor (texture state register = target), USC unk 2 = 0 and registers unk 4 = 0 as Mesa's background/EOT
  programs (agx_state.c:3209-3221). A colour clear at the start of a pass is a background program storing the clear
  value with `st_tile`; depth and stencil clears are recorded in the pass for the firmware's ZLS setup.
- The pipe hooks are installed by `attach_pipe` once a `Backend` submits render commands; until then gpu-srv keeps
  its software pipeline (`driver.cc` leaves `hw_3d_accel` off).

## Coverage

All IR ALU ops of vertex and fragment shaders except doubles; If/Else/Loop/Break/Cont/Kill/Ret; relative temps
(select chains) and constants (bounded load); Tex/Txb/Txl/Txp/Txf (with offsets)/Txs on 1D, 2D, 3D, cube,
arrays, shadow and rect targets; FragCoord, FrontFace, Depth output, up to 8 render targets, `color0_all`.
Integer division by reciprocal with two corrections; min/max with the IR's NaN rule by two `fcmpsel`;
sin/cos by `sin_pt_1`/`sin_pt_2` after reduction to [0, 4).

Refused with an error: Txd, Tg4, Lodq, offsets of sampled lookups, multisampled and buffer textures, memory,
images, atomics, VoteAny, interpolation ops, per-sample inputs, clip/cull distance, layer and viewport outputs,
geometry/tessellation/compute stages, and register pressure past 127 registers (no spilling yet).

## Open before attach_pipe

- Firmware render command (TA + 3D) with the pass words: VDM stream, scissor and depth bias arrays, tile size,
  background/end-of-tile USC (Mesa ORs 4, or 8 for four targets and more, into the background USC address),
  ZLS (depth/stencil load, store, clear), tiled vertex buffer and buffer manager; the backend memory model
  (pass memory, shader heap window, gpu-srv buffers in the UAT).
- Load background program (texture load of the previous contents for passes without a full clear), blending and
  colour masks in the fragment shader (`ld_tile`), occlusion queries (visibility buffer), sampler LOD bias,
  custom border colours (extended samplers), depth/stencil textures and targets in the driver layout, compression.

## UNVERIFIED

- All descriptor and command fields are Mesa's reverse-engineered layouts and are not checked on hardware here;
  fields named unknown there stay zero, except the fixed values Mesa sets (fragment control bit 9).
- Which barrier bits a draw needs per chip (Mesa sets unknown bits 4-26 by chip in `agx_vdm_barrier`), PPP
  fragment control 2 and varying word 2, extended (custom border) sampler tables.

- Float condition codes 3, 5, 6, 7 have contradictory descriptions: only eq, lt, gt are used.
- `sin_pt_1`/`sin_pt_2` split, `rsqrt_special` special cases, `rint` rounding, saturation of NaN and -0.
- Denormals: the interpreter flushes 32-bit float sources and results.
- Texture: q3 = 12, LOD modes 5 (bias) / 6 (lod) as fp16 halves, layer as a rounded u16 half, texture_load LOD as
  a 16-bit integer, shadow reference register, cube array layer units.
- `st_var` bit 31, `st_tile` bit 55 (blob values), `wait_pix` semantics, `sample_mask` live 0 as discard,
  `zs_emit` ordering against `st_tile`.
- CF binding slot space (W 0, Z 1, varyings from 2) and the UVS grouping as Mesa uses them; whether r5/r6 hold
  base vertex / base instance, iter centre vs centroid.
- `image_write_block` fields Mesa sets without explanation (bit 31, 9 at bit 43, bit 67), the background program's
  `wait_pix` sequence, front face winding with the framebuffer's y down, PPP fragment face 2 as a disable ANDed with
  the face word (agx_helpers.h:180).
