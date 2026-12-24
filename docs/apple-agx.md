# Apple AGX shader compiler and ISA layer

Copyright (C) 2026 René Rebe <rene@exactco.de>

The shader side of `gpu/drivers/apple-agx` (G13, M1 / M2): an instruction encoder, a compiler from the shared
shader IR (`gpu/core/shader`) and a host test that runs compiled programs on an independent interpreter. Platform,
UAT and firmware queues are in `driver.cc`, `regs.h`, `uat.h` (see `docs/apple-silicon.md`).

## Sources

- Encodings: Dougall Johnson's applegpu, <https://github.com/dougallj/applegpu> (`applegpu.py`, rendered at
  <https://dougallj.github.io/applegpu/docs.html>), BSD-3. `isa.cc` cites `applegpu.py:<line>` per instruction
  (revision of 2026-12-24).
- Conventions applegpu leaves open come from Mesa's early asahi compiler (`src/asahi/compiler/agx_compile.c`,
  `agx_pack.c`), used as documentation only. Values taken from there are marked UNVERIFIED in the code.

## Files

| File | Contents |
| :--- | :--- |
| `isa.h`, `isa.cc` | `fb::agx::isa::Emitter`: byte encoder, short/long forms by the length bit |
| `compiler.h` | `compile(Module, Key, Program)`: shader ABI, uniforms, varyings, keys |
| `cg_lir.h`, `cg.cc` | Selection to a scalar LIR of 32-bit virtual registers, constants and uniform layout |
| `cg_ra.cc` | Per-lane CFG liveness, linear scan over r1-r127 (groups consecutive), encoding |
| `test/agx_sim.h` | Interpreter written from the applegpu pseudocode, own field tables |
| `test/isa_test.cc`, `run_isa.sh` | Hand-assembled encodings, encoder runs on the interpreter |
| `test/cg_test.cc`, `run_cg.sh` | Compiled shaders against `gpu/core/shader/interp`, random IR, mutation check |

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

## Coverage

All IR ALU ops of vertex and fragment shaders except doubles; If/Else/Loop/Break/Cont/Kill/Ret; relative temps
(select chains) and constants (bounded load); Tex/Txb/Txl/Txp/Txf (with offsets)/Txs on 1D, 2D, 3D, cube,
arrays, shadow and rect targets; FragCoord, FrontFace, Depth output, up to 8 render targets, `color0_all`.
Integer division by reciprocal with two corrections; min/max with the IR's NaN rule by two `fcmpsel`;
sin/cos by `sin_pt_1`/`sin_pt_2` after reduction to [0, 4).

Refused with an error: Txd, Tg4, Lodq, offsets of sampled lookups, multisampled and buffer textures, memory,
images, atomics, VoteAny, interpolation ops, per-sample inputs, clip/cull distance, layer and viewport outputs,
geometry/tessellation/compute stages, and register pressure past 127 registers (no spilling yet).

## UNVERIFIED

- Float condition codes 3, 5, 6, 7 have contradictory descriptions: only eq, lt, gt are used.
- `sin_pt_1`/`sin_pt_2` split, `rsqrt_special` special cases, `rint` rounding, saturation of NaN and -0.
- Denormals: the interpreter flushes 32-bit float sources and results.
- Texture: q3 = 12, LOD modes 5 (bias) / 6 (lod) as fp16 halves, layer as a rounded u16 half, texture_load LOD as
  a 16-bit integer, shadow reference register, cube array layer units.
- `st_var` bit 31, `st_tile` bit 55 (blob values), `wait_pix` semantics, `sample_mask` live 0 as discard,
  `zs_emit` ordering against `st_tile`.
- How vertex shader slots meet fragment coefficient registers (the driver's varying records), whether r5/r6 hold
  base vertex / base instance, iter centre vs centroid.
