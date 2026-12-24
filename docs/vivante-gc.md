# Vivante GC (vivante-gc)

Render engine of SoCs such as the i.MX6 (GC2000, GC3000 as "GC2000+"), i.MX8M (GC7000) and others.
The driver is in `gpu/drivers/vivante-gc/`. It is krnl's own code. Linux etnaviv, Mesa etnaviv and their rnndb
headers serve as documentation only; register numbers and the hwdb rows cite them by file:line.
It links into gpu-srv on arm and aarch64 only (`VIVANTE_GC_OBJS`).

No krnl board has a Vivante core yet, so nothing calls `attach_vivante_gc()` so far. A board needs its HAL to switch on the
core's clocks and power domain, plus a platform device kind for devicetree `vivante,gc`.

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

## Host tests

`gpu/drivers/vivante-gc/test/run_core.sh [-v]` runs the core test against `test/model.h`. The model has its own
register numbers and layout formulas and does not use the driver's encoders. It covers:

- FE parser with WAIT/LINK/STALL/EVENT;
- MMUv1/v2 walks;
- RS copies and clears in all layouts with 1 and 2 pixel pipes;
- tile status reads;
- identification cases.

## Unverified on hardware

- Split layouts: tile rows alternate between the two pipe halves. Also the RS dual-pipe window (pipe 1 at Y = h/2).
- SUPER_TILED_NEW on CACHE128B256BPERLINE cores (GC7000) is not handled.
- TS status values: only "cleared" (01 / 0001) is used.
- MMUv1 accesses beyond a 1 MiB table. Whether the FE in MMUv1 uses only the linear window.
- Not implemented:
  - the BLT engine (GC7000 copies and clears; these cores have no RS and are not attached yet);
  - the PPU flop reset of some cores;
  - dynamic frequency scaling clocks.
