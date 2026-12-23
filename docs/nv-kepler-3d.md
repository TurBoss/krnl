# NVIDIA Kepler (GK104-GK208) programmable pipeline: 3D, compute, uploads and channel order

Copyright (C) 2026 René Rebe <rene@exactco.de>

Scope: the `gpu::pipe` backend of `gpu/drivers/nv-kepler` (`pipe.{h,cc}`, `prog.cc`, `compute.cc`), the copy engine
and channel code it uses (`ce.cc`, `fifo.cc`), and the GF100 code it shares with nv-fermi in `gpu/drivers/nv-common`.
Classes: KEPLER_A 0xa097 and KEPLER_COMPUTE_A 0xa0c0 (GK104/GK106/GK107), KEPLER_B 0xa197 and KEPLER_COMPUTE_B
0xa1c0 (GK110/GK110B/GK208/GK208B), inline-to-memory 0xa040/0xa140, FERMI_TWOD_A 0x902d, KEPLER_DMA_COPY_A 0xa0b5.

Sources, in this order: NVIDIA's `open-gpu-doc` class headers (`cla097.h`, `cla197.h`, `cla097tex.h`, `cla0c0.h`,
`cla1c0.h`, `cla0c0qmd.h`, `cla1c0qmd.h`, `cla040.h`, `cla0b5.h`, `cla06f.h`), envytools, then Mesa (`nvc0_screen.c`
NVE4 branches, `nve4_compute.c`, `nvc0_tex.c`) and NVK as guidance. **Open** marks what neither NVIDIA's headers nor
envytools establish; check it on the hardware.

## 1. Shared with nv-fermi, and what stays per driver

`nv-common/gf100_3d.h` holds the GF100 3D state both drivers emit: formats and format caps, TIC (`make_tic`, the
TEXHEADV2 layout), render targets and zeta, viewport, rasterizer, blend, depth/stencil, multisample, vertex arrays,
stream output, clears, 2D blits and the multisample blit plan, constant buffer uploads, storage buffer and image
tables, query constants, caps, the 3D, 2D and fixed-function object defaults (`emit_3d_defaults(pb, areas,
kepler)`), and the TLS size formula. `gf100_layout.h` is the block-linear layout, `seg_ring.h` the segment ring of
CPU-visible scratch memory, `pipe_query.h` the query logic.

Per driver, because the hardware differs:

| | nv-fermi (GF100) | nv-kepler |
|---|---|---|
| texture binding | BIND_TIC/BIND_TSC per stage, TEX_MISC and per-seam program variants for cube filtering | bindless handles in c[0] (`SET_BINDLESS_TEXTURE` 0x2608 = 0), seamless cube filtering per TSC |
| compute launch | compute class methods (grid, CB, launch) | QMD in CPU-visible memory, SEND_PCAS_A / SEND_SIGNALING_PCAS_B |
| uploads | M2MF 0x9039 on the one channel | inline-to-memory on GR for small linear writes, copy engine channel for the rest |
| code placement | 0x40 aligned | graphics SPH at 0x30 mod 0x80, so the first instruction is 0x80 aligned (kep_cg.h) |
| TLS | 48 warps per MP | 64 warps per MP, compute local memory set per SM (non-throttled and throttled) |
| defaults | CSAA 0x15b4, TEX_MISC 0x1664, TEX_LIMITS 0x2200 | not in cla097.h, dropped; 0x0308 L1 split = 3, 0x07fc = 1 |

## 2. Textures

TIC and TSC pools share one 128 KiB CPU-visible area (`txc`, TIC at 0, TSC at 0x10000, 2048 entries each), set on
3D and compute (TEX_HEADER_POOL 0x1574, TEX_SAMPLER_POOL 0x155c). Each sampler unit k of a program reads its handle
from c[0][0x20 + 4k]: TIC index in bits 19:0, TSC index in bits 31:20. One entry index holds the TIC and the TSC of
a binding, so both halves are equal. An entry rewritten since the last draw invalidates the header and sampler
caches (0x1334, 0x1330); a texture written by the copy engine, a render target sampled or a shader store makes the
next draw WAIT_FOR_IDLE and invalidate the texture data cache (0x1338). Dispatches set all six QMD INVALIDATE bits.

TSC differences from GF100 (`cla097tex.h`): TEXSAMP0 bits 19:14 are RESERVED0A/0B (the FONT_FILTER fields of
`cl9097tex.h`) and stay 0; CUBEMAP_INTERFACE_FILTERING (TEXSAMP1 9:8) is AUTO_SPAN_SEAM unless the sampler asks for
the old per-face behaviour; FLOAT_COORD_NORMALIZATION (25) forces unnormalized coordinates.

Textures are block-linear, written and read through the copy engine (`ce_copy`) via a staging ring of 8 x 256 KiB.
Lines wider than 32 KiB are split. ORIGIN X has 16 bits, so a block-linear origin further right moves the base by
whole one-GOB-wide blocks (envytools, GF100 surface layout); the surface width, and with it the row stride, stays.

## 3. Uploads and code

`pipe_write` of up to 4096 bytes goes inline on the GR channel: LINE_LENGTH_IN, LINE_COUNT 1, OFFSET_OUT,
LAUNCH_DMA = PITCH | COMPLETION_TYPE FLUSH_ONLY, then LOAD_INLINE_DATA (cla040.h), after a WAIT_FOR_IDLE when GR
had work. Larger writes and `pipe_copy` use the copy engine. Shader code (2 MiB, grows to 8 MiB by a copy engine
copy and a new SET_PROGRAM_REGION) is uploaded inline, followed by INVALIDATE_SHADER_CACHES 0x021c = 0x1011 before
the next draw. Programs come from `kep_compile` for the chip's SM (30 or 35).

## 4. Compute

`emit_cp_setup` (Mesa `nve4_screen_compute_setup`): local memory address, per-SM size for the non-throttled and
throttled cases with MAX_SM_COUNT 0xff, the local (0xff << 24) and shared (0xfe << 24) windows, program region,
SET_SPA_VERSION (0x400 on COMPUTE_B, 0x300 on COMPUTE_A, as Mesa), the texture pools, bindless textures and a
shader cache invalidation. COMPUTE_B also sets the 64 CWD reference counters (0x0248, value 0x380 each) and waits
for idle, as Mesa does on GK110.

Each dispatch writes a 256-byte QMD and its c[0] (driver words, texture handles, storage buffer table, image info)
into a CPU-visible launch ring, followed by the user constant buffers, which become QMD constant buffers 1-7.
QMD V00_06 on COMPUTE_A and V01_07 on COMPUTE_B (as NVK); the fields written have the same positions in both:
grid and block size, PROGRAM_OFFSET, SHARED_MEMORY_SIZE with L1_CONFIGURATION (16/32/48 KiB), REGISTER_COUNT,
BARRIER_COUNT, SHADER_LOCAL_MEMORY_LOW_SIZE, CRS size 0x800, SASS_VERSION 0x30, RELEASE and CWD membar types, and
the constant buffers. Launch: SEND_PCAS_A = QMD address >> 8, SEND_SIGNALING_PCAS_B = INVALIDATE | SCHEDULE, then
WAIT_FOR_IDLE.

## 5. Channel order

GR and the copy engine run on their own channels. `push_reserve(t)` first looks at every other channel s that
queued work since t last waited for it (`Device::synced`, by `Chan::work_count`), emits a fence on s if s has
unfenced work, and, unless that fence has landed, writes a host acquire into t's ring: SEMAPHOREA-D with
ACQ_GEQ and ACQUIRE_SWITCH (cla06f.h). The acquire goes straight into the ring, so `push_reserve` does not recurse.
Every acquire names a fence that was emitted before it, so the channels never wait for each other in a circle. A
push buffer writer must not be open on one channel while another channel is pushed to. `hw_wait_idle` waits for
every live channel with outstanding work.

## 6. Open

- QMD version and SASS_VERSION per chip (V01_07 and 0x30 on GK110/GK208 follow NVK and Mesa).
- SET_SPA_VERSION values and the GK110 CWD reference counter setup come from Mesa only.
- The ACQ_GEQ compare when the 32-bit fence sequence wraps.
- Inline-to-memory packing of multi-line and block-linear uploads; until then textures always use the copy engine.
- The copy engine line and row limit of 32768 is this driver's own, not a documented one.
- Whether CPU writes through BAR1 (QMDs, TIC/TSC, staging) are visible to the engines without a flush.
- Copy engine reads of render targets rely on the GR fence (a release after WAIT_FOR_IDLE) to have the ROP writes
  in memory.
- Compute constant buffers above slot 7 are refused; Mesa NVE4 reads them through global memory, which needs
  compiler support.
