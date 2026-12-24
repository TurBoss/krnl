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
| cg.h/.cc | Shader compiler: shared IR to GC instructions, per-generation limits (`ShaderLimits`) |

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

## Unverified on hardware

- Split layouts: tile rows alternate between the two pipe halves. Also the RS dual-pipe window (pipe 1 at Y = h/2).
- SUPER_TILED_NEW on CACHE128B256BPERLINE cores (GC7000) is not handled.
- TS status values: only "cleared" (01 / 0001) is used.
- Shader PMODE (bit 34, set for ALU ops as the blob does) and RMODE outside the rtz transcendental factors: not modeled.
- MMUv1 accesses beyond a 1 MiB table. Whether the FE in MMUv1 uses only the linear window.
- Not implemented:
  - the BLT engine (GC7000 copies and clears; these cores have no RS and are not attached yet);
  - the PPU flop reset of some cores;
  - dynamic frequency scaling clocks.
