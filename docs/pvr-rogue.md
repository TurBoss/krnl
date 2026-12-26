# PowerVR Rogue / BXE on VisionFive 2

Copyright (C) 2026 René Rebe <rene@exactco.de>
SPDX-License-Identifier: GPL-2.0-only

This page collects the JH7110 GPU facts and describes the opt-in Phase 0
identification probe, Phase 1 MIPS firmware boot bring-up, the Phase 2
GPU MMU / TQ shader-memory foundation, the Phase 3 client-context job
submission proof, the Phase 4 TQ_3D clear proof, the Phase 5 blit proof,
the Phase 6 persistent runtime and the programmable hardware rasterization
path (including depth and perspective-correct multi-varying shading).
The driver still does not expose scanout, DRM/KMS or GL/Vulkan capability
advertising beyond its raster tier; the DC8200 boot framebuffer remains the
display. State the hardware path does not take is refused with a reason
(`pipe_native_only`), never drawn in software: see "Refused state" below.

## Hardware

| | |
|---|---|
| GPU | Imagination PowerVR Rogue BXE-4-32 (StarFive JH7110) |
| MMIO | `0x18000000`, 1 MiB aperture (`0x100000`) |
| IRQ | PLIC source 82 |
| BVNC | 36.50.54.182 (`B=36, V=50, N=54, C=182`) |
| Packed BVNC | `0x00240032003600B6` |
| PBVNC registers | little-endian 32-bit words at `+0x20` (low) and `+0x24` (high); expected `lo=0x003600B6`, `hi=0x00240032` |
| Clocks | StarFive SYSCRG at `0x13020000`: GPU APB, AXI/NOC bus, RTC toggle, core and system clock gates (`0xC0`, `0xC8`, `0xC4`, `0xB8`, `0xBC`; enable is bit 31) |
| Resets | StarFive SYSCRG reset assert/status (`0x2F8` / `0x308`), GPU APB/DOMA bits 21 and 22; deasserted together after the clocks are enabled, and the status bits (`0x308`) are polled until set (released) |
| Power | StarFive PMU at `0x17030000`, GPU power domain bit 2 (`1 << 2`) in the power control/status registers; the GPU requires this domain on before register access |
| Firmware | `rgx.fw.36.50.54.182` (MIPS firmware for the GPU's on-chip controller, 126976 bytes) and `rgx.sh.36.50.54.182` (companion TQ shader firmware, 383136 bytes); both are required before any Phase 2 work |

`hal/riscv64/visionfive2/board.cc` contains `vf2_gpu_probe()`, which snapshots and
then sequences the PMU power-domain request, the SYSCRG clock gates and the reset
deassertion, rolling everything back if the PMU handshake or reset release times out.
`vf2_devices()` exposes the result as one platform device with
`kind = abi::kPlatformPvrRogue` (`include/abi/platform.h`), MMIO `0x18000000`, size
`0x100000` and IRQ 82. This is gated by the kernel command line:

- `vf2.gpu=1`, or the bare `vf2.gpu` token, opts in to the probe and boot.
- Without either token the GPU is neither powered nor mapped, the platform-device
  list stays empty, and boot behavior is unchanged.

## Phase 0 probe

`gpu/drivers/pvr-rogue/regs.h` holds the register offsets and the expected BVNC;
`gpu/drivers/pvr-rogue/driver.cc` implements
`fb::attach_pvr_rogue(abi::IoRing&, FbDev&)`. On the boot-framebuffer path
`gpu/drivers/probe.cc` calls it after `attach_mali400()`. The probe:

1. Iterates `kDevMapPlatform` slots (`aux[0] = i`, `aux[1] = kPlatformPvrRogue`)
   starting at 0, stops silently on `abi::kErrNoEnt`, and skips slots that fail or
   report another device kind. With no `vf2.gpu` opt-in this is a no-op.
2. Requires a nonzero `mmio_va` and `mmio_size >= 0x28` (through `PBVNC` high).
3. Issues `fence iorw, iorw` before touching MMIO, then reads the two PBVNC words
   from a `volatile uint32_t*` with `abi::le32_to_cpu()`.
4. Logs the raw words, assembled BVNC and expected value with `usr::KlogLine`.
   The match is accepted only for `36.50.54.182` (`0x00240032003600B6`).
5. On a match sets `display.hw_info = "pvr-rogue-detected"` and proceeds to the
   Phase 1 firmware boot path below. On a mismatch sets
   `display.hw_info = "pvr-rogue-unknown"` and logs the mismatch without crashing.
   `display.hw_status = status` reports cached probe/boot values via
   `/dev/fb0/ctl`; `status()` never performs live MMIO reads.

The probe deliberately does not modify the scanout, geometry, `name`, `pixels`,
`fb_bytes`, `hw_present` or any acceleration/pipe hook. If the probe is disabled,
missing, fails or sees an unexpected BVNC, the boot framebuffer and software
GL/Vulkan pipe continue to work exactly as before.

## Phase 1 firmware boot

`gpu/drivers/pvr-rogue/fw_image.h` parses the StarFive DDK 1.19 firmware footer
(`FW_INFO_VERSION 2`, 4 KiB footer, six layout entries, BVNC
`0x00240032003600B6`, page size 4096, PVR 1.19 build 6345021) and loads the
32-bit little-endian MIPS ELF segments into the code/data heap buffers.
`gpu/drivers/pvr-rogue/fw_defs.h` carries the exact DDK 1.19-32-bit layouts for
the BXE-4-32 build: 32 MiB firmware heap at MIPS `0xc0000000`, 192 KiB config heap
at offset `0x1fd0000` (`CONNECTION_CTL` at +0, `OSINIT` at +`0x10000`, `SYSINIT`
at +`0x20000`), a 32 KiB MIPS page table mapped as two 16 KiB chunks
(`pt_log2_page_size=14`), and the interface structure offsets/sizes. Host tests
check every transcribed constant and reject malformed footer/ELF/shader inputs.

`gpu/drivers/pvr-rogue/boot.cc` implements `pvr::rogue::boot_firmware()`:

1. Reads `rgx.fw.36.50.54.182` (and validates `rgx.sh.36.50.54.182` when present)
   from the VFS search paths `/lib/firmware`, `/fat/firmware`, `/fat`,
   `/ext2/lib/firmware`, `/ext2/firmware` and `/ext2`.
2. Allocates contiguous cached DMA blocks through `kDmaAlloc`: 26 pages for code
   at heap offset 0, 5 pages for private/boot data at `0x32000`, 128 KiB of
   auxiliary structures at `0x100000`, the 48-page config heap at `0x1fd0000`,
   and an 11-page block aligned down to a 16 KiB boundary for the 32 KiB page
   table.
3. Populates the page table with uncached/dirty/valid/global PTEs (`0x17`),
   writes `RGXMIPSFW_BOOT_DATA` (stack physical address, GPU register base
   `0x18000000`, PT physical chunks, `pt_log2_page_size=14`, `pt_num_pages=2`),
   initializes `CONNECTION_CTL`, `OSINIT` (KCCB/return slots/FWCCB/HWR/Trace/OS
   data pointers plus layout-version-3 compatibility blocks), `SYSINIT` (MIPS
   state, fault page, fixed heaps, runtime/trace/sysdata/GPU-util addresses,
   clock speed 594 MHz, marker), `OSDATA`, `SYSDATA`, `RUNTIME_CFG`, CCB controls,
   and a `0xDEADBEE0` fault page.
4. Flushes all DMA blocks (mapped uncached with `abi::kDmaWc`, so the flush is
   an `iorw` fence) and runs the vendor MIPS start sequence: `SYS_BUS_SECURE=0`, soft-reset assert/release, SLC
   `PVR_HASH1` + bypass burst combiner, `MIPS_WRAPPER_CONFIG` for the register
   bank and microMIPS boot, boot/data/code remaps plus the BRN 63553 remap5,
   GARTEN idle metadata, MIPS debug config, AXI-ACE Lite config, then release
   `SOFT_RESET` and wait.
5. Polls `SYSINIT.bFirmwareStarted` (cleaning/invalidating the cache line on each
   sample), waits briefly for the compatibility block, and records/logs the
   firmware processor version, DDK version/build, hardware and firmware BVNCs,
   power/connection states and fault-stage registers. On timeout it logs the
   bootloader stage, boot error state, MIPS state and wrapper error registers.

Hardware validation with opt-in `vf2.gpu=1` boot and the hot-reloaded
`gpu-srv`:

```
[pvr-rogue] pbvnc lo=0x003600b6 hi=0x00240032 bvnc=0x00240032003600b6 expected=0x00240032003600b6
[pvr-rogue] detected BXE-4-32
[pvr-rogue] fw /fat/rgx.fw.36.50.54.182 version=1.19 build=6345021 bvnc=0x00240032003600b6 code=0x0001a000 data=0x00005000 data_off=0x00032000
[pvr-rogue] shader /fat/rgx.sh.36.50.54.182 version=0x00010113 bytes=383136
[pvr-rogue] boot: starting MIPS fw code_pa=0x000000004a258000 data_pa=0x000000004a25c000 pt_pa=0x000000004a2b0000
[pvr-rogue] firmware boot ok ts=01104ce5 comp=1 fwproc=0x00000001 ddk=0x00010013 build=6345021 hw_bvnc=0x00240032003600b6 fw_bvnc=0x00240032003600b6 pow=1 fw_state=2 os_state=0 irq=82
```

After the firmware reports `bFirmwareStarted`, `boot.cc` runs
`runtime_health_check()`: it claims IRQ 82, records
`MIPS_WRAPPER_IRQ_ENABLE` and `MTS_DM0_INTERRUPT_ENABLE`, clears any pending
wrapper interrupt, writes a `RGXFWIF_KCCB_CMD_HEALTH_CHECK` (`0x2abc006f`)
command into the kernel CCB, advances the KCCB write offset, kicks
`MTS_SCHEDULE` for DM_GP, and polls the CCB read offset/return slot and wrapper
IRQ status. HEALTH_CHECK is fire-and-forget in the DDK firmware: completion may
be signalled by the KCCB read-offset advance (and/or wrapper IRQ) without a
return-slot bit, so the driver accepts either.

On VisionFive 2 with opt-in `vf2.gpu=1` boot the runtime check logs:

```
[pvr-rogue] runtime irq=82 claim=ok enable=0x00000001 mts_dm0=0x00089200 irq_before=0x00000000 irq_after=0x00000000 health=ok consumed=1 slot=0 rtn=0x00000000 rd=1 wr=1 fired=0 polls=0 poll_ms=0
```

`/dev/fb0/ctl` reports `drv=boot-fb info=pvr-rogue-fw-booted pvr_boot=booted
pvr_fw_major=1 pvr_fw_minor=19 pvr_fw_build=6345021 pvr_fw_started=1
pvr_comp_updated=1 pvr_fw_bvnc_hi=0x00240032 pvr_fw_bvnc_lo=0x003600b6
pvr_shader_ok=1 pvr_irq_claimed=1 pvr_irq_enable=0x00000001 pvr_mts_dm0_irq=0x00089200 pvr_kccb_rd=1 pvr_kccb_wr=1 pvr_health=ok pvr_kccb_consumed=1`
alongside the probe fields; the scanout remains `boot-fb` and no acceleration
hooks are exposed. With the normal command line the probe does not run and
`/dev/fb0/ctl` stays on `drv=boot-fb` with no `pvr_*` fields.

## Phase 2 GPU MMU and TQ shader memory

`gpu/drivers/pvr-rogue/mmu.h` carries the DDK 1.19 Rogue GPU MMU layout:
40-bit device virtual addresses with a 4-byte page catalogue (1024 entries),
8-byte page-directory and page-table entries (512 entries each), and 4 KiB
data pages.  Host tests cover the index extraction, PC/PD/PTE encodings and
the protection bits (`SLC bypass`, cache coherent, read-only, PM/FW protect).

After the Phase 1 health check, `boot.cc` runs `runtime_phase2()`:

1. The `rgx.sh` TQ shader image is split into the client section
   (`size_client`, 167568 bytes / 41 DMA pages) and the fragment/USC section
   (`size_fragment`, 215568 bytes / 53 DMA pages), matching the DDK page
   rounding `(size / 4096) + 1`, copied into separate cached DMA blocks and
   flushed.
2. Three 4 KiB DMA pages hold the client GPU page catalogue, page directory
   and page table.  A fourth page is a test buffer.  The client page table
   maps the CLI block at GPU VA `0x100000000`, the USC block at `0x100040000`
   and the test page at `0x100080000` (95 mapped pages in one 2 MiB PD
   window) with valid + SLC-bypass PTEs.
3. A `RGXFWIF_FWMEMCONTEXT` (32 bytes) is written into the free tail of the
   auxiliary firmware heap at `0xC0110000`, with the page-catalogue physical
   address and `uiPageCatBaseRegSet = 0xFFFFFFFF`.  The unused tail also
   reserves space for the TDM firmware context, client CCB control and an
   8 KiB client CCB for the next Phase 2 step.
4. All page tables, the test page and the firmware memory context are flushed
   (uncached `kDmaWc` DMA mappings; cached mappings still use
   `kAdvise(kAdvCacheFlush)`).  The driver writes `0xFFFFFFF6` to the
   MMU-cache sync primitive at `0xC010F100` and submits
   `RGXFWIF_KCCB_CMD_MMUCACHE` (`0x2abc0066`, flags `PC|PD|PT|TLB = 0x1f`,
   update value `0xFFFFFFF7`) through the kernel CCB.  Completion is verified
   both by the KCCB read offset advancing and by the firmware updating the
   sync primitive to `0xFFFFFFF7`.

Hardware validation on VisionFive 2 with opt-in `vf2.gpu=1` boot and
hot-reloaded `/fat/gpu-srv.elf` produced:

```
[pvr-rogue] runtime irq=82 claim=ok enable=0x00000001 mts_dm0=0x00089200 irq_before=0x00000000 irq_after=0x00000000 health=ok consumed=1 slot=0 rtn=0x00000000 rd=1 wr=1 fired=1 polls=1 poll_ms=0
[pvr-rogue] phase2 shader_cli=167568/41 shader_usc=215568/53 mmu_pages=95 pc=0x000000004aa81000 cache=ok sync=0xfffffff7 consumed=1 slot=1 rtn=0x00000000 rd=2 wr=2 poll_ms=0 submit_ms=0
```

`/dev/fb0/ctl` then reports `pvr_shader_mem=1`,
`pvr_shader_cli_bytes=167568`, `pvr_shader_usc_bytes=215568`,
`pvr_mmu_ready=1`, `pvr_mmu_pages=95`, `pvr_mmu_pc=0x...`,
`pvr_mmu_test_pa=0x...`, `pvr_mmu_cache=ok`, `pvr_mmu_sync=0xfffffff7`,
`pvr_mmu_cache_consumed=1` alongside the Phase 0/1 fields; the scanout still
reports `drv=boot-fb` and no acceleration hooks are exposed.  With the normal
command line the probe does not run and `/dev/fb0/ctl` stays on `drv=boot-fb`
with no `pvr_*` fields.

## Phase 3 client context and KICK submission

The BXE-4-32 DDK build has neither `RGX_FEATURE_FASTRENDER_DM` nor
`RGX_FEATURE_TLA`, so the first client transfer context uses the 3D data
master (`eDM = 3`) and TQ_3D commands rather than TDM/2D.  `boot.cc` now runs
`runtime_phase3()` after the Phase 2 setup:

1. It zeroes the TQ context-state page at `aux+0x14000` and a 176-byte
   `RGXFWIF_FWTRANSFERCONTEXT` at `aux+0x10100` (common context: client CCB
   control at `0xC0110200`, CCB at `0xC0110400`, context state at
   `0xC0114000`, priority 1, `HAS_DEFER_COUNT` misc flag, eDM = 3, max
   deadline 40000 ms, memory context at `0xC0110000`).
2. It initializes the 24-byte client `RGXFWIF_CCCB_CTL` at `aux+0x10200`
   with wrap mask `0x1FFF` and zero write/read/dep/second-read offsets.  The
   normal DDK path leaves the ctl write offset at zero and passes the host
   write offset in the KICK command.
3. It writes a 40-byte client CCB stream at `aux+0x10400`: a NULL task
   (`0x2abc80d2`, size 0) followed by an UPDATE (`0x2abc00d5`, size 8) with
   one UFO entry writing `0x12345678` to the aux UFO word at `0xC011F000`
   (pre-filled with `0xDEADBEEF` as a sentinel).
4. It flushes the context/CCB/ctl state, submits `RGXFWIF_KCCB_CMD_KICK`
   (`0x2abc0065`: context, write offset 40, wrap `0x1FFF`, no cleanup
   controls), drains the firmware CCB (logging and advancing the read offset
   when firmware posts notifications), and polls the client CCB read/dep
   offsets and the UFO word with cache clean/invalidate before each sample.

Hardware validation on VisionFive 2 with opt-in `vf2.gpu=1` boot and
hot-reloaded `/fat/gpu-srv.elf`:

```
[pvr-rogue] phase3 ctx=0xc0110100 kick=ok submitted=1 consumed=1 slot=2 rtn=0x00000000 cco_rd=40 cco_dep=40 ufo=0x12345678 poll_ms=0 fwccb=0
```

`/dev/fb0/ctl` additionally reports `pvr_kick=ok`, `pvr_kick_submitted=1`,
`pvr_kick_consumed=1`, `pvr_kick_slot=2`, `pvr_kick_cco_rd=40`,
`pvr_kick_cco_dep=40`, `pvr_kick_ufo=0x12345678`, `pvr_kick_ms=0` and
`pvr_fwccb_drained=0` while scanout remains `drv=boot-fb`.  This proves
firmware context scheduling, client CCB consumption and UFO/fence writeback;
the actual TQ_3D/3D command payload and shader/PDS mappings are next.

Host checks run on the build host:

```sh
sh gpu/drivers/pvr-rogue/test/probe_test.sh
sh gpu/drivers/pvr-rogue/test/fw_test.sh
```

`sh scripts/test.sh riscv64` and the VisionFive 2 build also pass.

## Phase 4 TQ_3D clear

The BXE-4-32 DDK has no 2D/TDM fast-render path, so `runtime_phase4()`
validates the 3D data master with a shader-independent TQ_3D solid-color
clear:

1. Allocates DMA pages for the PDS program and the USC EOT program plus their
   page tables; maps the PDS page at `kPdsExecHeapBase + 0x10000` and the USC
   EOT page at `kUscExecHeapBase + 0x11000` into the client page catalogue
   built in Phase 2, then cycles the MMU cache sync primitive (`0xFFFFFFF7` to
   `0xFFFFFFF8`).  Both pages are also aliased at their 32-bit heap-relative
   offsets through page-catalogue entry 0 (see "Firmware context resets and
   recovery").
2. Writes a 10-dword PDS clear/EOT kick program and a 20-dword vendor USC EOT
   blob (`kTq3dClearEotCode`) plus NOPs at the USC page.
3. Appends a 160-byte TQ_3D CCB record at client CCB offset `0x28` (frame
   header at `+0x38`, the 144-byte `sTransRegs` block at `+0x40` with
   `BGOBJVALS`, `USC_PIXEL_OUTPUT_CTRL=0x1ff8`, `CLEAR_REGISTER0=0xff4080ff`,
   `ISP_MTILE_SIZE=0x00010001`, `ISP_CTL=0x00023000`, `EVENT_PIXEL_PDS_*`
   offsets, `ISP_RENDER=3`, `FRAG_SCREEN=0x000f000f`, and
   `PBE_WORDX_MRTY`), followed by an UPDATE command with a `0x55aa1234` UFO
   at `0xD8`.  The KICK carries client CCB write offset `0xF0`.
4. Waits for the UPDATE completion and checks the 16x16 RGBA8 target buffer
   (GPU VA `0x100080000`): all 256 words must equal `0xff4080ff`.

`RGXFWIF_SYSDATA.ui32ConfigFlags` must enable `RGXFWIF_INICFG_POW_RASCALDUST`
(`0x10`) together with the DDK default `CTXSWITCH_PROFILE_MEDIUM` (`0x20000`,
so `0x20010`).  With the flags left clear the firmware does not bring up the
RASCAL/DUST GPU core: the GPU core registers read back as zero, the Phase 4
clear fails with a context reset (`fwccb ctxreset id=1`, `fault=0x10000`) and
the runtime self-test disables the hardware pipe.  The firmware timeout
tracker fields are at SYSDATA offsets `0xdd4`/`0xdd8`/`0xddc`.

Hardware validation on VisionFive 2 (hot-reloaded `gpu-srv`, opt-in
`vf2.gpu=1` boot):

```
[pvr-rogue] phase4 kick p4v=1 cfg=0x008d7000 ok=1 consumed=1 slot=4 rtn=0x00000000 ms=0 irq=0
[pvr-rogue] phase4 clear=ok dest_va=0x0000000100080000 pds=0x000000004a327000 usc=0x000000004a326000 mmu=ok sync=0xfffffff8 submitted=1 consumed=1 slot=4 rtn=0x00000000 cco_rd=240 cco_dep=240 ufo=0x55aa1234 word=0xff4080ff mismatch=0 poll_ms=0
```

`/dev/fb0/ctl` reports `pvr_clear=ok`, `pvr_clear_mismatch=0`,
`pvr_clear_word=0xff4080ff`, `pvr_clear_ufo=0x55aa1234`,
`pvr_clear_cco_rd=240`, `pvr_clear_cco_dep=240`, `pvr_clear_ms=0` and
`pvr_pow_state=1`, while scanout remains `drv=boot-fb`.

## Phase 5 TQ_3D blit / RGBA8 copy

The vendor `TQ_3DCopyBlitCore` payload was reversed under qemu-riscv64
(`/tmp/opencode/pvr/blit_capture/`): a 16x16 linear RGBA8 blit uses the
precompiled USC fragment from `rgx.sh.36.50.54.182` (shader index 372 at
USC offset `0xb888`, mapped at `0xE00004b000`) plus a PDS page containing:

- `+0x000` texture-state DMA descriptor pointing at a General-heap image
  state block (`0x1000c0000` for the test),
- `+0x100` PDS shader task referencing the USC fragment,
- `+0x200` pixel-event program referencing the EOT page at `0xE000010040`,
- `+0x300` static 2-word PDS UniTex program.

The General state block holds the source surface address/format/stride; the
destination surface is programmed through `PBE_WORDX_MRTY` and the pixel-event
program words 2/3.  The test copies a 16x16 pattern from
`0x100080000` to `0x100090000`.

**PDS/USC execution bases:** with the config flags clear, the firmware's
`GPUInit` routine runs and writes `RGX_CR_PDS_EXEC_BASE` (`0x610`) and the
three USC code-base registers (`0x4008`, `0x4010`, `0x4028`) from SYSINIT
`sPDSExecBase`/`sUSCExecBase`.  The TDM context switch still leaves them
cleared between jobs on this minimal bring-up, so the host programs them
immediately before each TQ_3D or TA/3D KICK; when zero, PDS/USC fetches fault
at their 32-bit offsets (`0x10000`, `0x4b880`, ...).

Hardware validation on VisionFive 2 (hot-reloaded `gpu-srv`):

```
[pvr-rogue] phase4 clear=ok dest_va=0x0000000100080000 ... word=0xff4080ff mismatch=0
[pvr-rogue] phase5 blit=ok dst_va=0x0000000100090000 mmu=ok sync=0xfffffff9 submitted=1 slot=6 rtn=0x00000000 cco_rd=440 cco_dep=440 ufo=0x55aa1234 word=0xa5000000 mismatch=0 poll_ms=0
```

`/dev/fb0/ctl` reports `pvr_blit=ok`, `pvr_blit_mismatch=0`,
`pvr_blit_word=0xa5000000`.  Scanout still remains `drv=boot-fb`.

## Phase 6 persistent runtime and gpu-srv pipe integration

`runtime_selftest()` in `boot.cc` creates system BOs through the persistent
runtime (`rt.cc`), clears four RGBA8 targets (16x16, 64x64, 256x128 with a
320-texel stride, and 1280x1024) with the TQ_3D solid-clear path and verifies
every pixel:

```
[pvr-rogue] phase6 clear=ok w=16 h=16 stride=16 ... mismatch=0
[pvr-rogue] phase6 clear=ok w=64 h=64 stride=64 ... mismatch=0
[pvr-rogue] phase6 clear=ok w=256 h=128 stride=320 ... mismatch=0
[pvr-rogue] phase6 clear=ok w=1280 h=1024 stride=1280 ... mismatch=0
```

The system-BO arena maps SHM pages through a dedicated client GPU VA window
(PC slot `0x100`, base `0x4000000000`, 512 MiB) with per-page `kPteSlcBypass`.
VisionFive 2 has no RISC-V MAE attribute bits, so CPU caches are not coherent
with the GPU.  JH7110 exposes an uncached DRAM alias at `pa + 0x4_00000000`
(the `uncached-offset` in the `cache-controller@2010000` device-tree node; the
framebuffer path already uses it).  The kernel direct/identity map includes
that alias, maps `kMapWc` user SHM pages in the alias range, and maps
`kDmaAlloc` buffers requested with `abi::kDmaWc` through the same alias.  The
PVR DMA and system-BO flush hooks then only issue the `iorw` fence instead of
`kAdvCacheFlush`; cached mappings still take the `kAdvCacheFlush` path.
Because SHM pages are zeroed through the cached direct map (`phys_zero`) and
may still be dirty in L1/L2, the map path cleans and invalidates each
contiguous base-physical run once before returning the `kMapWc` mapping;
without that clean, sparse dirty lines wrote back over GPU clears (for example
48/32768 and 3232/1310720 mismatches).  The GPU sees the base physical address
and the CPU sees the uncached view.

Without the uncached mapping the flush cost dominates: `vf2_cache_clean`
(512 KiB L1 evict plus one MMIO `FLUSH64` per 64 bytes) takes roughly a second
per 5 MiB, giving ~69.2 s for `gltest` and ~4.3 s per `glgears` frame.  With
the uncached alias and base-page clean, `gltest` reports `29 passed, 0 failed`
and `glgears 10` takes ~1.1 s (~110 ms/frame, ~9.1 fps) after busy-polling the
firmware completion loops and moving the clear and scanout present to the
GPU.  The remaining time is dominated by the per-draw TA/3D firmware job
execution (~8 ms/draw), the GPU present copy (~13 ms/frame) and colour clear
(~9 ms/frame).

The client CCB wraps with a `RGXFWIF_CCB_CMD_TYPE_PADDING` header whose size is
the remaining bytes minus the 16-byte header, followed by the next command at
offset 0; the TQ_3D clear block is `0xB0` bytes plus a `0x18`-byte UPDATE.

`pipe.cc` installs the gpu-srv raster-tier hooks only after the runtime
self-test passes:

- `hw_sys_take/give` hand out system BOs with `sys_used` accounting and
  `sys_reach = 512 MiB`; OOM is declined before writes.
- `pipe_raster_clear` accepts single-sample 16-aligned linear targets of the
  render formats without a partial scissor.  It prefers one hardware raster
  draw for colour clear, depth/stencil clear or combined colour+depth clear
  (one clear program per colour mask: without `kPipeClearNoMasks` the
  channels the mask leaves out keep the loaded target; before, the clear
  wrote all four, `prim_test` "target format clear" checks it), and keeps
  the synchronous TQ_3D colour clear plus CPU packed depth/stencil clear as
  fallbacks for surfaces or masks the raster clear cannot cover.  Anything
  else returns `kDeclined` with a reason and gpu-srv refuses the clear.
- `pipe_raster_present` maps the scanout framebuffer into the PVR MMU and
  copies the presented surface to it with a full-screen textured GPU draw when
  the surface is a full-screen linear 32-bit image; other presents use the
  2D copy path.
- `pipe_raster` accepts programmable draws for the supported shader subset
  (below); gpu-srv refuses what it declines (`pipe_native_only`).
- `pipe_caps` reports `kSm3` with `kPipeFeatHw` and conservative limits,
  without `kPipeFeatFallback`, stream output, multisampling or compute.

The runtime selftest also runs 45 consecutive 16x16 clears to cross the 8 KiB
client CCB wrap (`phase6 wrap=ok`).  With `GPUInit` active the firmware still
finishes a post-job context switch after the UFO write.  The host busy-polls
the UFO, both client CCB read/dependency cursors and the firmware cleanup
counter instead of sleeping 1 ms per iteration, and re-programs the execution
bases immediately before each kick.  Clear and raster submissions retry a job
up to four times when a transient context reset is observed; `/dev/fb0/ctl`
reports the counters as `pvr_rt_clear_retry` and `pvr_raster_retry`.  In
`glsuite` this produced `pvr_rt_clear_fail=0` with no retries on the final
GPUInit path.

Hardware validation via `gltest.elf` and `glsuite.elf` over gpu-srv:

```
[gltest] SUMMARY: 29 passed, 0 failed
[glsuite] SUMMARY: 100 passed, 5 failed, 96 skipped
```

The five remaining `glsuite` failures are also present on the pre-FBO build:
stencil, S3TC RGB DXT1, cube-map edge filtering and a sticky client
`GL_INVALID_OPERATION` in `stream_replacement` (its pixel checks pass).
`gltest` runs its window clears on the legacy path, while `glsuite` exercised
`pipe_raster_clear` and hardware draws (`/dev/fb0/ctl` reported
`pvr_rt_clears=137 pvr_rt_clear_fail=0 pvr_rt_clear_retry=12`,
`pipe_hw=277 pipe_sw=132` and `pvr_sys_used_kib=0` after the client exits;
the 49 boot clears are included in the count).  `/dev/fb0/ctl` reports
`info=pvr-rogue-raster` and `pvr_sys_limit_kib=524288`.
The synchronous driver leaves `hw_fence/hw_fence_passed` null: with
synchronous completion there is no pending GPU work, and omitting them lets
`gem_close` release system BOs immediately instead of deferring them until a
reap that needs `hw_rest`.

## Phase 7 programmable 3D rasterization

`gpu/drivers/pvr-rogue/tri.cc` (alias `raster::selftest`) initializes the
programmable render tier after the Phase 6 clears pass.  The renderer builds
and submits TA/3D jobs from host-addressed linear BOs:

- `raster.cc` owns the per-draw general state page (`0x200000000`): VDM state
  at `+0x34000`, TA state at `+0x35000`, index/vertex buffer pages, region
  headers, TPC array, PM freelists and PPP state at `+0x17000`; the PDS code
  page is at `kPdsExecHeapBase + 0x4000`, the USC code page at
  `kUscExecHeapBase + 0x18000` (vertex program at +0, fragment program at
  +0x1000).  The static capture fixtures in `tri_capture.cc` / `cs_data.cc`
  provide the vendor context-switch, VDM state, PPP baseline, index/vertex
  state and terminate blobs; per-draw code fills in the dynamic fields.
- `pds.cc` builds the PDS programs: vertex passthrough attribute fetch from
  the per-draw vertex buffer, triangle pixel-kick, pixel-event/EOT target
  state and the generic varying coefficient program.
- `usc.cc` compiles the supported fragment subset (one `kColor0` output, zero
  to four vec4 varying inputs, up to two 2D/rectangle float samplers,
  `Mov`/`Max`/`Min`/`Mul`/`Add`/`Mad`/`Fma`/`Dp2`/`Dp3`/`Dp4`,
  `Rcp`/`Rsq`/`Sqrt`/`Log2`/`Exp2`/`Floor`/`Fract`/`Div`/`Pow` and
  `Tex`/`Txp`, swizzles, immediates, `kConst` constant-buffer sources, masked
  and saturated texture destinations and saturate), lowers fixed-function
  blending/colour mask into the fragment program, and emits
  `DITR`/pixel-output code.  Dot products are lowered to a `mul` plus `fma`
  chain and replicated to the destination mask; `Txp` divides coordinates by
  `w` with `rcp`+`mul` before sampling; single-source `sngl` ops use the
  compact 8-byte PCO form (or the extended register form), `Floor` uses the
  `fmul` source-0 floor modifier and `Fract`/`Sqrt`/`Pow`/`Div` are lowered
  with those primitives.  Negated/absolute source operands are lowered by
  `apply_src_modifiers()`: immediate operands use the instruction modifier
  bits when present, while register neg/abs uses cached 1.0/0.0 scratch temps
  and a single FMA with source-0 modifier bits (`byte2 |= 0x04` for abs and
  `0x08` for neg, verified against the vendor disassembler).
- `sw_pipe` prepares host vertices, triangles, clipping and up to four
  varying inputs (or one zero dummy varying when the fragment shader has no
  inputs).  User clip distances are clipped there too, all eight
  (`PipeCaps::max_clip_distances` 8, set explicitly); the hardware has
  eight user planes as well (PPP `OUTPUT_SEL` `cullplane0..7`, Mesa
  `PVR_MAX_USER_PLANES`), for the future hardware vertex stage.
  prim_test "clip distances" draws with up to eight enabled.
  `Sem::kFragCoord` inputs are synthesized as a non-perspective
  varying from the interpolated window coordinates (`win.x`, `fc`-mapped
  `win.y`, `win.z`, `inv_w`); hardware batch vertices are shifted by (-0.5,
  -0.5) because the coefficient interpolator evaluates at integer pixel
  coordinates while GL/Vulkan fragments are specified at pixel centres.
  `pipe.cc::hook_raster` validates the target/depth surfaces and state, then
  calls `raster::submit`.  FBO colour textures created by `gpu-srv` are
  GPU-addressable through `FbDev::pipe_tex_sys` (texture BOs are allocated via
  `hw_sys_take` and PVR MMU mappings even when created sample-only), so FBO
  clears and draws stay on hardware.

### Vertex/output layout and state

The vertex shader is constructed per draw at USC+0.  It copies the input
`vi0..viN` (vertex-buffer dwords `x, y, z, inv_w`, then each vec4 varying) to
logical output dwords `0..`, using the 12-byte template
`66 60 08 <out> d0 3f 87 <0x80|input> 04 00 00 00`, and appends the original
`usc.cpu[0x48..0x68]` tail (output 1, padding and output 0 END).  Outputs
`0..3` are the clip position; perspective draws add `inv_w` at output 4 and
put the N varying inputs at `5+4j`; non-perspective draws put them at
`4+4j`.  Input/vertex stride is `16 + 16*N` bytes and
`out_count = 4 + 4*N + (perspective ? 1 : 0)`.

The dynamic state fields are:

- VDM state 0 `0x4c000000 | (cam_size << 7)`; state 4 is `out_count`; state 5
  packs `max_inst`, `unified = (4 + 4*N + 3) / 4`, and the phase word, using
  the Mesa pvr_calculate_common_geometry_state sizing for the output count.
- PPP `OUTPUT_SEL` at `kGenPppOff + 0x40` is `out_count << 24`;
  `TA_STATE_VARYING0` at `+0x44` is `out_count - 4` (`f32_linear`); the
  varying-size word at `+0x28` carries `pds_varyingsize` and `usc_varyingsize`;
  `ppp_terminate()` supplies `+0x5c`/`+0x60`; PDS data +0x08/+0x0c and USC
  +0x486/+0x498 carry the PBE target address; USC +0x550/+0x558 carry the
  target texture state used by the background/load-op program.
- For perspective draws, the generic PDS coefficient program emits a W
  iterator (`0x03000000`, destination 0) and one 4D Gouraud perspective
  iterator per input (`0x030d0000 | (off << 8) | off`, `off = 2 + 8*j`,
  destination `1 + 4*j`).  Non-perspective draws use
  `0x030c0000 | (off << 8) | off`, `off = 8*j`, destination `4*j`; the data
  block is rounded to `ALIGN(2 * niter, 4)` dwords.  USC coefficients map
  input `j` component `c` to `4 + 16*j + 4*c` for perspective (the
  `DITR` mode is 2 for component 0 and 3 for the other components) or
  `16*j + 4*c` for non-perspective; PPP `usc_varyingsize =
  ceil(((perspective ? 4 : 0) + 16*N) / 16)` and `pds_varyingsize =
  coeff_dwords / 4`.

### Depth testing, clears and render state

Depth targets are linear, 16-aligned `width`/`height` buffers with tight
`pitch == width * bpp` and the same size as the colour target.  The supported
formats are Z24S8 (low 24 bits depth, high 8 bits stencil), Z16 and Z32F.
The TQ_3D clear path programs `ISP_ZLSCTL` with the tile extents
`((w/16 - 1) << 3) | ((h/16 - 1) << 27)`, load/store format bits 23/25
(1 = 24BITINT, 2 = 16BITINT, 0 = F32Z), load/store enables bits 15/19 and
`forcezload`/`forcezstore` bits 1/2; twiddled bits 13/17 stay zero for
linear memory and `RENDERFLAGS_DEPTHBUFFER` (`ui32Flags = 0x80`) enables the
depth buffer.  The per-draw PPP ISPA words at `kGenPppOff + 0x0c` (front)
and `+0x14` (back) encode the depth compare and write-disable mask as
`(cmp << 17) | (write ? 0 : 1 << 21)`; the TA compare order matches
`abi::PipeCompare`.  The Z24 clear conversion computes `depth * 16777215 + 0.5`
in double precision: doing it in float rounds `16777215.5f` to `2^24` and masks
to zero, which previously made depth clears not match fragment depth.

Hardware scissor/clipping uses the IPF scissor table at General+`0x17100`
(`scissor_word0/1`, inclusive min / exclusive max pixels), the per-job
`ISP_SCISSOR_BASE` in the 3D CCB payload, `TA_STATE_ISPCTL.scenable`,
`TA_STATE_ISPDBSC` (`scindex=0`, inserting one word into the PPP baseline so
the main VDM update is 21 words) and `TA_REGION_CLIP0/1` in 16-pixel blocks
(`region_clip0/1`).  `pipe.cc` passes the render-area clip rectangle into
`raster::Target` and declines out-of-target clips before submission.

### Depth/stencil, textures and background load-op

Stencil uses packed Z24S8: `ISP_ZLSCTL` sets `sloaden`/`sstoreen` and uses the
same base address with stencil enable zero, `RENDERFLAGS` is `0x180`, PPP
front ISPA/ISPB carry the stencil reference/compare/ops, and the CPU packed
clear preserves the opposite aspect (depth or stencil) while updating only
the selected mask.  Only single-sided front stencil state is advertised.

Textures are linear STRIDE image state descriptors for RGBA8/BGRA8, 16-bit
R5G6B5 (alpha read as one), A4R4G4B4 and A1R5G5B5, with the hardware swizzle
mapping the memory field order (low field first) to logical RGBA and
`alpha_msb`/`stride` set per format.  Mipmapped 2D textures support tight
linear chains of up to 15 levels: `STRIDE_IMAGE_WORD1` carries
`mipmaps_present` and the accessible level count, the base-level address and
stride come from `Texture::base_level`, and the sampler word carries the
6-bit fractional `minlod`/`maxlod` clamps, nearest/linear `mipfilter` and the
5.8 signed `dadjust` LOD bias (zero encoded as 4095).  Multi-level layouts
with padded rows or custom pitch are declined because the hardware derives
successive level offsets from the base stride and dimensions.  GL rectangle
textures (`PipeTexTarget::kRect`, single-level) map to the same linear STRIDE
image state with `non_normalized_coords` in the sampler word and the `nncoords`
bit in the `smp2d` instruction, so texel-unit coordinates sample directly.

Layers and texture views (`FbDev::pipe_tex_views` set):
- **Twiddled layout** (`pipe_tex_size`; single-sample 2D arrays, cubes and
  3D textures, compressed ones included, and 1D textures and 1D arrays with
  mipmaps): every layer or cube face holds its own mip chain, with
  power-of-two level extents from the rounded-up level 0 in elements (texels
  or 4x4 blocks). With mipmaps the chain runs down to 1x1, and layers are
  4 KiB aligned when there is more than one. This is the layer stride the
  TPU derives itself (Mesa `pvr_image.c:76-90, 146-196`, `mipmaps_present`
  in `texstate.xml`).
  - Typed image state takes layer `first_layer` of level 0 as `texaddr`,
    the level 0 extent and `baselevel`.
  - A 2D view of one layer uses `TEXTYPE_2D`, a cube view of six layers
    `TEXTYPE_CUBE`.
  - 3D textures use Mesa's 3D twiddle (`PVR_MEMLAYOUT_3DTWIDDLED`,
    `pvr_image.c:49-71`): each level a power of two per axis, aligned to 4,
    in 4x4x4 cubes in Morton order (bits y, x, z), within a cube 16 texels
    per slice, each slice a twiddled 4x4 square (`morton_3d` in `target.h`
    after `pco/usclib/tex.cl:153-212`).
  - Compressed layered textures twiddle their 4x4 blocks like texels.
  - 1D textures without mipmaps stay linear: one row is the same in both
    layouts, and it stays a render target. With mipmaps the TPU walks
    power-of-two levels, which the tight linear chain does not have.
- **Linear layout:** a view takes `linear_offset(level, first_layer)`.
  Arrays keep the layers of a level together, so a layer of a mipmapped
  linear array is sampled one level at a time; since mipmapped arrays are
  twiddled, that decline is only reached for multisampled, tiled or
  depth/stencil storage. Typed cube and 3D state reads twiddled texels: cube
  maps and 3D textures always get the twiddled layout at creation, the
  linear decline is only reached for storage gpu-srv made without
  `pipe_tex_size`.
- **2D and 1D array targets:** BXE-4-32 has no `tpu_array_textures`, so the
  compiler turns the layer into the image address, like Mesa's
  `pco_nir_tex.c:656-690` (own code): `clamp(floor(layer + 0.5), 0,
  layers - 1)` (GL 4.6 8.14.2) from `fma`, `max`, `min` and `pck.u32.rtz`,
  then `imadd64` gives `base + index * stride` as the 64-bit texture
  address override (`tao`) of the general `smp`. The image state is typed
  2D or 1D of the view's first layer with depth = layers. TAO needs a
  per-pixel LOD word (`pplod`), so plain sampling passes LOD bias 0.
- **Per-unit shader data (`usc::TexMeta`):** units whose arrays,
  `texelFetch` or `textureSize` the shader uses get 12 more shared dwords
  behind the image/sampler state of all units it declares
  (`tex_meta_reg`): layer maximum (float), layer stride, base address
  lo/hi, base level width and height (+0.5, float), layer count (3D: base level depth + 0.5), level
  count, and a point sampler with all levels and clamp-to-edge for
  `texelFetch`. `raster::build_shared_state` fills them; the shared state
  block moved to General heap `0x17500` (640 bytes, inside the PPP region),
  `usc_sharedsize` and the DOUTD count follow `frag_shared_dwords`.
- **General `smp`:** besides the hardware-verified 2D form, the compiler
  emits the `smp` backend for 1D, 2D, rectangle and the arrays with LOD
  bias (`Txb`), replace (`Txl`), gradients (`Txd`, two words per
  coordinate), `texelFetch` (float texel coordinates with `nncoords` and
  LOD replace, `pco_nir_tex.c:727-730`) and `textureSize` (shader math on
  the meta words: `max(1, trunc((w + 0.5) * 2^-lod))`). Data words follow
  `pco_nir_tex.c:230-350`: coordinates, LOD, TAO address, in that order.
  3D and cube maps are drawn like Mesa (`smp` of dimension 3, the image
  state type picks the cube face); not yet run on the board or in the model.
  Constant texel offsets (`textureOffset`, `texelFetchOffset` and the
  other offset forms of GLSL 1.30, -8..7 on BXE, Mesa
  `pvr_physical_device.c:780`) go into the lookup word behind the other
  data words (u bits 0..5, v 6..11, w 12..15, `pco_nir_tex.c:302-336`,
  `rogue_hw_defs.h:198-205`) with the `soo` flag of `smp` (byte 2 bit 1,
  `pco_isa.py:1945`); `kPipeFeatTexOffset` is advertised, so the GLSL
  and SPIR-V frontends pass the offsets instead of shifting coordinates.
  Gather is declined and not advertised. Since round 4 `textureSize` of
  3D textures reads the base level depth (+0.5, float) from the layer word
  of the meta block, and projective lookups of arrays and cube maps divide
  the coordinates by q, not the layer (GLSL 4.60 section 8.9.2); the 3D
  size and the projective arrays are checked against `sw_tex` in
  `tpu_test`, projective cube maps only compile (no cube `smp` in the model).
- **Conversions:** `F2I`/`F2U` use `pck.s32`/`pck.u32` with round toward
  zero, `I2F`/`U2F` `unpck.s32`/`unpck.u32` (`pco_trans_nir.c:3711-3734`).
  The group assembler (`Group` in `usc.cc`) packs the operand variants of
  `pco_isa.py`; see "Shader instruction encodings" for the cross-check of
  every encoder against the generated Mesa packers.
- **Sampler LOD clamp:** without a mipmap filter the clamp is
  `[min(min_lod, 0.25), min(max_lod, 0.25)]` instead of `[0, 0]`: the TPU
  picks the minification filter by the sign of the clamped LOD (Mesa
  `pvr_arch_sampler.c:93-110`), and 0.25 still rounds to the base level.
- **Cube face spacing:** faces are 4 KiB apart like any layers.
  `CR_TPU.TAG_CEM_4K_FACE_PACKING_EN` (bit 5, `cr.xml:1289-1320`) is not
  written: Mesa only sets it for BRN 49927 (`pvr_arch_job_render.c:806-816`,
  `pvr_arch_job_compute.c:164-171`), which BXE-4-32 does not have
  (`bxe-4-32.h`), and the register's MMIO offset is neither in Linux nor
  Mesa. Mesa aligns faces to 4 KiB regardless (`pvr_device.c:1105-1112`,
  `pvr_image.c:189-196`), so the layout matches both settings for faces of
  4 KiB or more.
- **Render targets and blit destinations** may be any level or layer of a
  linear texture, since gpu-srv's surface starts there. Twiddled layers are
  not render targets.
- **Blit sources** in the twiddled layout are sampled as a 2D view of their
  level and layer.

Host tests: `test/tpu_test.sh` compiles fragment shaders with `usc.cc`,
builds the texture state, layout and shared registers with the driver code
and runs them on a USC/TPU model (`test/rogue_model.h`: group decoder after
`pco_isa.py`, operand routing after `pco_map.py`, sampling after
`texstate.xml`), compared with the software pipe's sampling of a linear copy:
random 1D/2D textures and arrays (layers, views, base/max level, levels,
nearest/linear/mipmap filters, wraps, bias), with `texture`, `textureLod`,
`texture` with bias, `textureGrad`, `texelFetch` and `textureSize`, the
same lookups with texel offsets (fetches kept inside the level), plus GL
layer rounding at every half. Mutation check of the offset code in
`usc.cc` against `tpu_test`: 34 of 40 killed (85.0 %; survivors: the w field of 3D textures, which the model does not sample, a lookup word of zero offsets added to lookups without offsets, the cube decline and an encoder failure no lookup reaches). `test/tex_test.sh` checks layouts and state
words.

UNVERIFIED on hardware (host model and Mesa sources only):
- `smp` with `tao` + `pplod`, LOD replace, gradients, `nncoords` for
  `texelFetch`, 1D `smp`, and the TAO address as a full byte address.
- Texel offsets in the lookup word (`soo`): the model adds them to the
  texel coordinates of every level before wrapping, as GL; the w offset
  of 3D textures and offsets with projection are not in the model.
- TPU level extents of twiddled non-power-of-two textures: the allocation
  uses `pow2(w) >> l` (Mesa `pvr_image.c`), Mesa's usclib twiddle
  `pow2(w >> l)`; they differ for non-power-of-two mipmapped textures. The
  driver and model follow the allocation.
- LOD from base level texel space with `baselevel` and level 0 extents in
  the image state.
- The 3D twiddle and 4x4-block twiddling of compressed layered textures.
- `pck`/`unpck` integer conversions, `imadd64`, and `exp2` being exact for
  integer arguments (`textureSize`).
- The relocated shared state block at `0x17500` and `usc_sharedsize` above
  16 dwords.
- The 0.25 LOD clamp of single-level samplers.
- Cube faces 4 KiB apart without `TAG_CEM_4K_FACE_PACKING_EN`.
- Already before this: STRIDE textures with a tight linear mip chain.
- 3D and cube map draws (compiler and layouts from Mesa, no model run).
- Every instruction group built by the assembler rather than captured from
  the vendor compiler: integer ALU (`imadd32`, `add64_32`, `imadd64`,
  logical, shift, integer `min`/`max`, `bcmp`, `bcsel`), `tstz`, `fceil`,
  `fdsxf`/`fdsyf`, `movi32` in Mesa's form, control flow (`cndst`, `cndef`,
  `cndsm`, `cndlt`, `cndend`, `br`, control `nop`), `ld`/`st`/`atomic`
  for compute, `alphaf` discard with the ISPA punch through pass type,
  `pck`/`unpck`. They match Mesa's packers bit for bit and run in the
  model; see below.
- Polygon offset through the ISP depth bias, and draws above
  `raster::kMaxVertices` as consecutive passes.

Texture destinations may be partial-masked, `kColor0` output or saturated:
the compiler applies `max`/`min` clamps before writing the output/register.
Up to two fragment sampler units are supported: each unit's sampler/image state occupies eight shared dwords (sh0..3
sampler and sh4..7 image for unit 0, sh8..15 for unit 1), followed by the TexMeta words, loaded by the PDS
texture-state DOUTD program at `TA_STATE_PDS_TEXUNICODEBASE` /
`TA_STATE_PDS_TEXTUREDATABASE` (PPP `pres_pds_state_ptr2` and
`pds_texturestatesize`).  The PPP `usc_sharedsize` field must cover all loaded
shared dwords (value 16 for textured draws); smaller values corrupt the sampler
state when the background/load-op shader is active.  Non-textured draws keep
`usc_sharedsize`/`pds_texturestatesize` zero.

Target preservation uses the captured background/load-op program: PDS_PR_BGND
is mirrored into PDS_BGND, `ISP_BGOBJVALS` enables the background tag
(`0x300`), and the target image descriptor is patched at USC +0x550/+0x558 so
background pixels load the old target contents instead of the clear register.
Without it background pixels get `USC_CLEAR_REGISTER[0]` (`0xff214161`) rather
than preserving the target.

Fragment shaders may source `kConst` values from `st.cb[1]` inline constant
buffers: `pipe.cc` passes the CPU-mapped bytes as `usc::FragConsts` and the
compiler materializes each referenced scalar as an immediate (with source
negate/abs applied).  Constant buffers without a CPU mapping (large bound BO
uniform blocks) are still declined as unsupported sources.

Fixed-function blending and colour mask are lowered into the fragment program
rather than using the vendor PFO linker (BXE-4-32 has no fixed PBE/PPP blend
registers).  Before packing the colour, the compiler emits the repeat-4
`unpck.u8888.scale` from PIXOUT `o0` into a 4-aligned temporary group to read
the preserved destination, computes each component with scalar `mul`/`fma`
(and `min`/`max` for min/max equations), and copies the unpacked destination
for masked-off channels.  Supported blend factors are Zero, One, SrcColor,
OneMinusSrcColor, DstColor, OneMinusDstColor, SrcAlpha, OneMinusSrcAlpha,
DstAlpha, OneMinusDstAlpha, ConstColor, OneMinusConstColor, ConstAlpha,
OneMinusConstAlpha, SrcAlphaSaturate and the second colour factors
Src1Color, OneMinusSrc1Color, Src1Alpha and OneMinusSrc1Alpha with Add,
Subtract, ReverseSubtract, Min and Max equations and separate RGB/alpha
factors/equations; blend constants are materialized as immediates.

Dual-source blending (round 4) needs no hardware state: blending runs in
the epilogue, so the second colour (`Sem::kColor1`) is one more vec4 of
temps after the colour targets, read by the factors 15..18 and clamped
to [0, 1] with the source colour on fixed point targets (GL 4.6
17.3.6.1). `kPipeFeatDualSrc` is advertised with one dual-source draw
buffer (GL_MAX_DUAL_SOURCE_DRAW_BUFFERS 1); a second colour factor with
more than one target is declined ("blending or colour mask"), and the
compiler refuses a dual-source blend without one target and a written
second colour. Mesa sets dualSrcBlend false, so nothing of the hardware
is involved beyond the plain epilogue.

The compiler places the colour outputs by their semantic index, not by
the order of the declarations: before round 4, colour 0 declared after
colour 1 drew each into the other's target (prim_test "colour targets
declared in reverse" draws two to four targets declared from the last
down). A repeated declaration of a target or of the second colour is
refused.

The render context, HWRTDATA, HWRTDATA_COMMON, freelists and context-switch
state are initialized once and persist across draws; only the per-draw CCB
controls/payloads, CCB commands, target HWRTDATA_COMMON fields, PPP/VDM/PDS/USC
state and geometry buffers are rewritten.  Firmware-owned fields in HWRTDATA
(PM page-catalogue bases, stack pointers, HWRTData flags/state, cleanup
counters, freelist cursors and the `sLastFailedUFO` context state) must not be
cleared per draw.  Freelist IDs are 1..3 (0 is the "none" sentinel).

With `GPUInit` active the firmware allocates new PM page-catalogue bases into
PM bank 0 (`0x1248`/`0x1250`/`0x1260`) after each TA job, but does not copy
them into the 3D `HWRTDATA` (`0x15408`/`0x15418`/`0x15428`) or PM bank 1
(`0x1268`/`0x1270`/`0x1280`).  The second 3D job then faults through PM-TE1 at
GPU VA 0.  `sync_ta_pm_state()` copies the bank-0 PM catalogue bases into
HWRTDATA and PM bank 1 after each TA kick, which fixes repeated 3D jobs.

`GPUInit` also leaves `0xc78=0x88`, `0x708=1` and `0xfa0=0x88`, placing the
rasterizer at a half-pixel offset relative to the pipeline's pixel centres;
`raster::init()` clears those three sampling control registers.  The host
busy-polls the UFO, CCB cursors and cleanup counter rather than sleeping
between reads, and waits for the cleanup counter after each kick.  Render
target clipping is narrowed to the generated vertex bounding box (with a
small guard band) so the rasterizer only walks the affected tiles; this is
required for correct background preservation on multi-draw scenes such as
`glgears`.

BXE-4-32 (36.50.54.182) does not advertise SLC_VIVT, but the GPU SLC is not
coherent with CPU writes and stale lines persist across service loads.  A
`RGXFWIF_KCCB_CMD_SLCFLUSHINVAL` (`0x2abc0068`) is therefore issued before the
first raster job and before every raster submit; target/rgn/TPC/General/PDS/USC
PTEs use SLC bypass.  The same SLC flush/invalidate is required around TQ_3D
clears and pixel draws.

`hook_resolve` waits for the GPU to go idle and flushes the GPU range before
CPU reads; `hook_discard` flushes CPU writes before the GPU reads them.
`pipe_srv` calls `discard_host_targets()` after a software draw or clear so
the next hardware operation sees the CPU result in the alias/DRAM view.

### Shader instruction encodings

Two kinds of encoders build the USC code in `usc.cc`:

- **Captured templates**, hardware verified with the vendor compiler's
  output: `enc_end_frag` (control `nop.end`), `enc_end_vert`
  (`uvsw.emit.endtask`), `enc_wdf` (with alignment padding), `enc_smp2d`,
  `enc_ditr`, `enc_max`, `enc_min`, `enc_pack_u8888`, `enc_unpck_u8888`,
  `enc_mov`, `enc_mov_imm`, `enc_fma`, `enc_mul` and the hand assembled
  `enc_sngl`. Their operand forms are fixed; operands outside the field
  widths are refused (they were truncated before). The unused
  `enc_pixiter_w` (DRC in a coefficient bit, count off by one) and
  `enc_nop` are gone.
- **Assembled groups** (`Group`): header, phases, sources, ISS and
  destinations packed field by field after `pco_isa.py`, with the operand
  routing and ISS selects of Mesa's group maps (`pco_map.py`): `mbyp`,
  `movi32`, `fdsxf`/`fdsyf`, `imadd32`, `add64_32`, `imadd64`, integer and
  float `min`/`max`, `fceil`, `bcmp`, `bcsel`, `tstz`, logical, shift,
  `ld`, `st32`, `atomic`, `alphaf`, `pck`, `unpck`, `smp`, control `nop`,
  `br` and `cnd*`.

The encoders of e529a6a38 that were not derived from the ISA description
(alpha/depth feedback, ld/st, barrier, compute end, control flow, integer
ALU, `tst`, `sel`, derivatives, 3D `smp`, `nop`) were replaced.

**Cross-check against Mesa's packers.** A host tool outside the tree
composes each group with the packers Mesa 26.3.1 generates from
`pco_isa.py` (`pco_isa.h`), the source and destination variant selection
of `pco_map.h` (`pco_igrp_src_variant`, `pco_igrp_dest_variant`), lengths
and decode assist of `pco_group_instrs.c:26-118` and the byte order and
alignment padding of `pco_binary.c:25-105`, with the operands of the group
maps, and compares the bytes with the driver encoder for random operands
(all register banks, 6/8/11 bit indices, every op, type, condition and
burst length). Results:

- Assembled groups: 23 encoders, 460000 groups, 402396 compared, 0
  differences; the other 57604 operand sets the driver refuses
  (coefficient, shared or pixel output registers in `s1`/`s4`,
  `ref_src_map_valid` in `pco_internal.h`).
- Templates, composed from their decoded fields in the vendor's operand
  forms: all equal except `enc_mov_imm`, whose phase 0 byte is `0x91`
  where Mesa writes `0x13` (bit 7 `ph0` set, count op CBS instead of BYP;
  the count result is unused).
- Where the vendor compiler and Mesa choose different encodings, both
  decode alike in the model: the vendor uses the 2 byte main header for
  `rpt` 1 (Mesa's `pco_igrp_hdr_variant` tests `!hdr.rpt` with `rpt`
  1..4 and always writes 3 bytes; the assembler follows the vendor), the
  2 byte `fmad` form without its extra fields, `max`/`min` in one phase
  with the second operand through `is0`/`fte` (Mesa: phases 0 and 1), and
  `pck` sources through `s0` (Mesa and `enc_pck`: `s2`).
- Found and fixed: `cndend` carried the predicate field (Mesa writes 0;
  the driver always passed 0).

**Host model.** `test/rogue_model.h` decodes and executes all of these
groups from the ISA description, independent of the encoders: control
groups (branches, conditional ops with per instance execution state,
`wdf`, `nop`, `ditr`), bitwise phases, main ALU phases with tests, moves,
packs and the integer unit, and the backend (`vistest.atst`, `uvsw`,
`smp`, `ld`/`st`/`atomic` on a memory map). `test/isa_test.sh` compiles
random IR programs (if/else, loops with break and continue, discard,
float and integer arithmetic, conversions, derivatives, compute loads,
stores and atomics) as fragment, vertex and compute programs and compares
the model with the IR interpreter: 3000 programs each, 0 failed, about a
third with a taken branch, 651 fragment programs with discards, 1.6
million groups. It found the `min`/`max` ISS select (`0x13` instead of
`0x10`), destinations overlapping later sources in all three compilers,
neg/abs applied to `F2I`/`F2U`, lost `-0` in negations and `Ceil`, and
values cached inside sections that a branch skips.

Mutation checks, integer literals of the encoders (`Piece` tables to
`enc_alphaf`) and of the model's decoder and executor toggled one at a
time (host tool outside the tree):

- Encoders, all 759 literals: 1511 compiling mutants, 1362 killed by the
  Mesa packer comparison (with the decline counts of the unmutated
  encoders), none more by `isa_test`, 149 survived (90.1 %). The
  survivors are equivalent (zeroing of already cleared buffers, bits that
  a later field overwrites or that are not emitted, the `end`/`atom`
  header flags no assembled group sets, `s3` constant 0 that encodes as
  Mesa's empty `s3`), refusal limits the random operands never reach
  (`chans` 0/17, `drc` 2, `dim` 0/4, odd branch offsets) and variant
  limits for operand shapes no encoder emits.
- Model, every fourth literal (`isa_test` 150 programs per stage, failure
  or changed statistics): 491 compiling mutants, 290 killed, 201 survived
  (59.1 %). 31 survivors are in checks for malformed groups that the
  driver never emits, 50 in the decoding of register index bits 8-10 and
  bank bit 2 (the compilers use temps below 256), the rest in forms the
  compilers do not emit (source modifiers of the extended ALU forms,
  `madd64`, unused conversion formats, burst lengths).
- `test/form_test.sh` runs the integer and move groups of the encoders
  (`mbyp`, `imadd32`, logical, shift, `min`/`max`, `bcsel`) with sources
  over the whole register range (vertex inputs and shared registers up
  to 2047, coefficients) on the model against the host's results; the
  model's register files hold 2048 vertex inputs and shared registers.
  Operand decoding (`rd` to `dsts`), every third literal mutant: 168
  compiling, `isa_test` alone kills 103 (61.3 %), with the form test 127
  (75.6 %). The survivors are mostly in the destination forms (two
  destinations, index bits 8-10 of destinations: the compilers write
  temps below 256 only) and range limits no test reaches.

Interpretations the model makes (not checked on hardware):

- `cndlt`: the pseudocode in the ISA notes lacks a negation; read as "the
  test fails" (`!cond && S0 == 0`), as Mesa's loops (`pco_cf.c`) need.
- `br` with `allinst` is taken when no instance has its execution
  predicate set.
- Atomics of the instances of a group run in instance order.

**Control flow** follows `pco_cf.c`: an execution mask counter temp,
`if` as `tstz` + `cndst` (P0 false) + `br allinst` over the section,
`else` as `cndef`, `endif` as `cndend 1`; loops as `cndst 2` + `br`,
`continue`/`break` as `cndsm` with nesting + 1/+ 2, the loop end as
`cndend 1`, `cndst 1`, `cndlt 2` and `br e1_z1` back. Caches of
immediates, constants and iterated inputs are filled outside control flow
only. **Discard** collects a kill flag in a temp; the program ends with
`tstz` to P0 and `alphaf` (`vistest.atst`) under `pe && p0`, and the PPP
ISPA words select the punch through pass type (`ppp.xml:115-123,252`,
`pvr_arch_pipeline.c`).

**Code size:** the USC buffer at `kUscCapVa` (`+0x18000` of the USC heap)
has 8 pages up to the context-switch page at `kUscCsVa` (`+0x20000`):
page 0 holds the vertex passthrough and the EOT program of the capture,
the fragment program follows at `+0x1000` (the DOUTU address of the pixel
kick) and takes up to 28 KiB; larger programs are refused ("fragment code
too large"). Splitting a program instead would need a second USC task
with the state in registers that survive it, which the PDS pixel kick
cannot express. Compute code moved to `+0x8000` of the CDM arena and may
take 32 KiB; the vertex compiler (no hardware vertex stage yet) keeps
4 KiB. Program code and the PDS program segments are `gpu::Vec`s
(`FragProgram` is move-only, `copy_from` duplicates it), and the PDS
builders refuse operands outside their instruction fields instead of
truncating them. Branch offsets of the control flow encoders are byte
offsets and reach across 28 KiB.

Longer programs need temps that are reused: the fragment and compute
compilers return every temp that holds neither an IR value nor a cached
value (immediates, inputs, blend constants, the discard flag) to the
pool after each IR instruction (`recycle_scratch`), and contiguous groups
(sampler results, coordinates) take the lowest free run first. Before,
immediates inside control flow and scratch temps were never freed and
programs of a few KiB ran out of the 240 temps. `test/isa_test.sh` runs
1/30 of its program count again as long random programs (fragment and
compute, all above 4 KiB, up to about 20 KiB) against the interpreter;
`test/usc_test.sh` checks the refusal above 28 KiB and the free run
search. Mutation check of the run search, the code sink and both
recycling paths (`isa_test` 150 and `usc_test`): 76 compiling, 62 killed
(81.6 %); the survivors are equivalent (padding array size, single temps
through the run search, range guards of the pin lists, a run start that
yields the same refusal) or limits no test reaches exactly (code at
exactly 28 KiB, exactly 240 temps; the sink limit sits behind the
per-instruction "fragment code too large" check).

**Colour target formats:** the fragment program always ends with one
packed U8 output per target (`pck.u8888`); the PBE converts it to the
target format (`target.h` `rt_format`, after Mesa's
`pvr_pbe_format_table`, accumulation format U8,
`pvr_arch_formats.c:197-206`, 8-bit source
`pvr_arch_job_common.c:71-79`): packmode in STATE_WORD1 bits 7..12 with
the 8-bit normalised source, PBE_WORD0 swizzle per memory channel
(channel 0 in the low bits, util_format order as Mesa's swizzles,
`pvr_arch_job_common.c:179-260`), line stride in pixels of the format.
The background load-op samples the target in its own texture format
(R5G6B5, A4R4G4B4, A1R5G5B5, U8, U8U8; alpha MSB as
`vk_format_is_alpha_on_msb`), so blending and the colour mask see the
stored values. Logic ops work on the packed U8 value and are exact only
for 8-bit channels; narrower targets decline them. `test/prim_test.sh`
draws plain, blended, masked and logic op triangles, lines and clears in
each format through the model's load-op (`Usc::load_texel`, TPU decode
of the driver's image words) and PBE (`pbe_write`, decode of the
driver's PBE and state words) against the software pipe's format
conversion, within one step of the target format (4 to 6 bit
channels; exact for the 1-bit alpha, 8-bit channels as before). The
model checks the alpha MSB flag of four channel formats, the levels of
STRIDE images and the PBE clip rectangle.

Mutation checks against `prim_test` and `target_test`: the format table
and layout check of `target.h` 87 of 92 killed (94.6 %; survivors: two
array sizes, the alpha MSB flag of formats without alpha, which the
model does not interpret), the `raster.h` target words 10 of 10, the
format and layout paths of `pipe.cc` 57 of 122 (46.7 %, before the
unsupported format and odd pitch declines were added; survivors: the
surface size and memory limits no case reaches, the colour target
checks, the TQ clear fallback).

**RGB10A2, F16, sRGB and R32F targets** (round 4) take the output
format Mesa chooses (`pvr_arch_job_common.c:38-79`, `usc::FragOut`,
`raster.h` `target_output`): RGB10A2 (packmode A2R10B10G10, wider than 8
bits), R16F/RG16F/RGBA16F (packmodes F16, F16F16, F16F16F16F16) and
sRGB8_A8 (U8U8U8U8 with PBE_WORD0 gamma, bit 4) read F16 per channel,
two channels per output register, channel 0 in the low half
(`pck.f16f16` with rtz clear, `pco_nir_pvfio.c` `pack_to_format`; the
model rounds to nearest even, UNVERIFIED); STATE_WORD1 source format 0 (F16) with norm for RGB10A2 and sRGB
and without for the half floats. R32F reads the raw F32 output register
(packmode F32, source format 1, norm 0). Four F16 channels take two
output registers. The encode to sRGB is the PBE's (the gamma bit of
`pbestate.xml`, F16 source as Mesa's `pvr_arch_job_common.c:56-60`);
the epilogue clamps the sRGB colour to [0, 1] before the F16 pack as
`to_pbe_format` does. These targets always use the generated load-op,
which samples the target in its own texture format (A2R10G10B10 with
alpha MSB, F16 formats, F32, U8U8U8U8 with the texture gamma) and packs
it like the epilogue. `kPipeFeat2SrgbRender` is advertised again, with
Render, Blend, Filter and Texture caps on all seven formats.

Blending reads the destination back from the output registers in the
target's output format (`unpck.f16f16`, the F32 register as is; missing
channels read 0, alpha 1). GL 4.6 section 17.3.6.1 clamps the source
colour and the constant colour to [0, 1] on fixed point targets
(including sRGB) before blending; the epilogue now saturates the source
with blending on such targets and `frag_blend` clamps the constants
(both missing before round 4, also for the 8-bit formats; `prim_test`
"target formats" draws colours in [-0.5, 1.5] with constant colour
blending and fails without either clamp). A logic op has no effect on
float and sRGB targets and blending stays disabled there (GL 4.6
section 17.3.9, as `sw_pipe`); RGB10A2 declines logic ops like the
other channels wider or narrower than 8 bits.

Rounding of the sRGB encode: GL 4.6 section 17.3.9 asks for the
linear-to-sRGB conversion of equation 17.1. An exhaustive check of all
floats in [0, 1] against a long double reference finds `sw_pipe`'s
`srgb_encode8` (float `pow`) off by one code at 387 inputs (for example
0.00106234441 gives 4, correct 3). The PBE starts from F16: 527426
floats round to F16 values that encode to another code than the float
would, so the hardware can be exact only relative to its F16 input; the
model encodes the F16 value correctly rounded. Every sRGB code survives
decode to float, F16 and encode unchanged, so untouched pixels of the
load-op keep their value. `prim_test` compares sRGB targets within two
codes in draws and one code in clears. The `sw_pipe` misrounding is
shared code and left as is.

`test/prim_test.sh` "target formats" runs all fourteen formats through
the model's load-op (TPU decode of A2R10G10B10, F16 formats and the
sRGB gamma) and PBE (F16 source pairs, norm, gamma, the new packmodes):
plain, blended, constant colour, masked and logic op triangles, lines
and clears with colours outside [0, 1]; float targets within 2/255
relative, fixed point fields within 2/255 of 8 bits and more and one
step of 2 to 6 bits, clears to one step and floats exact.

UNVERIFIED on hardware: the 8 to N bit rounding of the PBE (the model
rounds to nearest), the load-op of 16-bit and one or two channel
targets, the packmodes other than U8U8U8U8; for round 4: the F16 source
pairs (channel 0 in the low half, the second register for channels 2
and 3), the rounding of the F16 to 10-bit and 2-bit packs and of the
PBE gamma encode (correctly rounded from F16 in the model), the
`pck.f16f16`/`unpck.f16f16` repeat forms (one destination from two
sources and two destinations from one register, as Mesa's rpt 2), the
texture gamma decode of the load-op (exact in the model).

**Several colour targets:** blending, colour mask and logic op run per
target in the fragment epilogue (`usc::compile_fragment` with a
`FragBlend` per target, `pipe.cc` `frag_blend`): the destination of
target t comes from output register o t (`unpck` from `o t`, the
encoding of `enc_unpck` for o0..o3), the source from temps 4 t..4 t+3;
`kPipeFeatIndepBlend` is advertised. The captured load-op fills o0
only, so with several targets the driver generates its own
(`usc::compile_background`, after Mesa `pvr_uscgen_loadop`): per target
the pixel centre from the special registers `x_p`/`y_p`
(`pco_isa.py:68-71`), an unnormalised `smp` of the target with sampler
and image words in shared registers 8 t and 8 t+4 (`raster.h`
`background_state`), `pck.u8888` into o t. The program sits at USC
+0x700 and its shared words at +0x600 of page 0, the captured DOUTU
(PDS +0x40) and DOUTD (PDS +0x80) data words point at them and
`PDS_BGRND3_SIZEINFO.usc_sharedsize` covers 8 dwords per target
(`cr.xml:543-546`). Before, the EOT of three or four targets at +0x480
ran over the captured load-op at +0x4d0, the extra targets were never
loaded (background pixels undefined) and their PBE state words selected
the F16 source format; the state words now carry the 8-bit source,
output register and MRT index of the target (`target_pbe_state_word1`,
`pbestate.xml:354-363`). `test/prim_test.sh` "colour targets" draws two
to four RGBA8/BGRA8 targets, since round 4 also of random mixed formats,
with blend kinds, masks and logic ops per target through the generated
load-op on the model and the PBE per target from the output register
its state word names.

Mutation checks against `prim_test` "colour targets" (`usc_test` for the
load-op's target count): the load-op program, the `unpck` source and the
per-target selection in `usc.cc` 42 of 71 killed (59.2 %; survivors:
fixed encoding bits, the `wdf` padding and `olchk` flag the model does
not decode, error returns), the `raster.h` target words 43 of 49
(87.8 %; survivors: the MRT index field, which the model does not use,
and clamps of target counts no draw has), `pipe.cc` 37 of 60 (61.7 %;
survivors: the compiled program cache key, which no case reuses with
other state, array sizes, untested factor and size limits).

Round 4: targets of mixed formats, also 16-bit, F16, sRGB and R32F, take
output registers first fit in target order, two-register targets on an
even register (Mesa `pvr_arch_mrt.c:56-80`, `target.h` `rt_out_regs`);
BXE-4-32 has four (no `eight_output_registers`), so for example three
RGBA16F targets are declined ("colour targets beyond the output
registers"). The epilogue, the destination read of blending, the
load-op and STATE_WORD1 source position use that register
(`usc::out_regs` checks range and overlap again). The PDS pixel event
carries the state word 1 of each target. `USC_PIXEL_OUTPUT_CTRL` was
written as `0x1ff8 | num_rt` since round 3, which gives widths 2REG,
8REG and 1REG for two to four targets (width field bits 0..1:
0 2REG, 1 4REG, 2 8REG, 3 1REG); it is now always the captured
`0x1ff9` (4REG, `usc_pixel_output_ctrl`). Overlapping triangles of a
tile blend in the output registers (U8 for narrow formats), where the
software pipe re-reads the stored target; the mixed format cases allow
four pixels one step beyond the tolerance for this.

The group header `olchk` (byte 1 bit 3) was set on the last output
register write of a program only. Mesa sets it on every group that reads
or writes an output register (`pco_trans_nir.c` output stores and loads,
`pco_legalize.c` `ref_needs_olchk`), so with several targets, blending
or logic ops earlier writes and the reads of the destination went
without it. Since round 4 every output register access of the epilogue
and the load-op carries it (`usc::with_olchk`, `enc_mov` with olchk);
the model fails an output register access without it (the captured
load-op is not run on the model). UNVERIFIED on hardware: what the hardware
does with an access without `olchk` (Mesa's convention, not a
documented requirement).

UNVERIFIED on hardware: the generated load-op (`x_p`/`y_p` as the
pixel centre, the PDS words patched into the captured background
program, the shared size), PBE state words with MRT index and output
register, the per-target epilogue on the board; for round 4 the output
register layout of mixed targets (Mesa's allocation, not a capture) and
the 4REG width with four F16 channels in two registers.

UNVERIFIED on hardware: fragment programs above 4 KiB (USC pages 2..7 of
the buffer, the instruction cache across them) and compute code at
`+0x8000` of the arena.

### Integer samplers and wrap modes (round 4)

Integer textures (R, RG and RGBA in 8, 16 and 32 bits, signed and
unsigned, and RGB10A2UI) use the TPU formats U8 0, S8 1, U8U8 7, S8S8 8,
U16 9, S16 10, U8U8U8U8 12, S8S8S8S8 13, A2R10B10G10 14, U16U16 15,
S16S16 16, U32 24, S32 25, U16x4 29, S16x4 30, U32U32 35, S32S32 36,
U32x4 62 and S32x4 63 (Mesa `pvr_arch_formats.c:93-150`,
`texstate.xml:155-204`), four channel ones with `alpha_msb`. The shader
clears `fcnorm` in the smp of an integer sampler (`TexRet::kInt` and
`kUint`, Mesa `pco_nir_tex.c:236`), so the results are the raw values,
signed ones sign extended. Integer textures are not filtered (GL 4.6
section 8.17): the sampler state forces point magnification and
minification, the nearest mipmap level and no anisotropy, as `sw_tex`
samples them. `pipe_fmt_caps` reports them as texture without the
filter capability.

`tpu_test` "integer format" draws 300 lookups (implicit LOD, bias, LOD,
gradients and texelFetch on 2D, 1D and 2D array textures, linear
filters requested) and compares the four raw components, written through
four R32F outputs, exactly with `sw_tex`. `usc_test` checks that the
integer programs differ from the float one in the fcnorm bit alone.

UNVERIFIED on the board:
- the constant one of absent channels (`SRC_ONE`) is an integer 1 with
  fcnorm clear; Mesa relies on it, the model assumes it;
- A2R10B10G10 returns the four raw fields with fcnorm clear (Mesa
  samples R10G10B10A2_UINT that way);
- signed 8 and 16 bit formats are sign extended into the 32 bit result.

Wrap modes: no border colour table is programmed, so clamp to border
and GL_CLAMP with linear filtering are declined ("border colour"); they
reached the TPU before round 4. GL_CLAMP with nearest filtering is clamp
to edge (the pipe ABI's definition). With texel offsets the two differ:
`sw_tex` clamps the coordinate to [0, size] before adding the offset,
the hardware clamps the texel after it; which one GL wants for the
compatibility-only GL_CLAMP is not settled here (GL 2.1 had no
offsets). Wrap modes a target does not use (t of 1D, r of 2D, all of
cube maps) are programmed as clamp to edge and never declined.
`tex_test` checks the declines and the clamp to edge state, `tpu_test`
samples GL_CLAMP with nearest filtering against `sw_tex`.

### Integer render targets (round 4)

Integer targets (R, RG and RGBA in 8, 16 and 32 bits, signed and
unsigned, and RGB10A2UI) use the PBE pack modes of their layout (U8 to
S32S32S32S32, A2R10B10G10 for RGB10A2UI; Mesa `pvr_arch_formats.c:93-150`)
with the 8 bits per channel source and norm clear
(`pvr_arch_job_common.c:50`). The program packs the fields in memory
order into the output registers (`usc::OutFmt::kInt`, Mesa
`pco_nir_pvfio.c:177-191`): narrower fields with and, shift and or,
32-bit fields as they are; RGBA16 takes two registers, RGBA32 all four.
The low bits of each value are kept, as the software pipe does. The
load-op reads the target raw through U8, U16, U32, U32U32 or U32x4 with
`fcnorm` clear and moves the words into the output registers.

Blending does not apply to integer targets (GL 4.6 section 17.3.6):
the blend state is ignored, as in the software pipe. Logic ops work on
the packed words (bitwise, so exact per field) against the output
registers; colour masks keep the masked fields of the destination,
unpacked by shifts. Clears of integer targets compile a program with the
colour words as immediates (one cache entry per value), saturated to the
fields like `sw_pack_clear`. `pipe_fmt_caps` reports render and texture,
neither blend nor filter.

`prim_test` "integer target formats" draws every format plain, with
blending enabled, logic ops and colour masks, lines and clears (with
masks), and "integer and float targets" mixes an RGBA8 or RGBA16F target
with up to three integer ones; the integer values come from flat inputs
(F2I of generic 0 scaled into the 32-bit range), compared bit-exact.
`usc_test` checks the register counts and the refusals.

UNVERIFIED on hardware: the PBE stores the packed words raw for the
integer pack modes with the identity swizzle (Mesa's arrangement, the
model's assumption); A2R10B10G10 with norm clear stores the four raw
fields; U32U32 and U32x4 load-op reads return the words with `fcnorm`
clear.

### Mutation checks of round 4

Operators and integer literals of the changed lines of each commit:
- Render target formats (`prim_test`, `usc_test`): `target.h` 78 of 89,
  `raster.h` 18 of 27, `pipe.cc` 31 of 63, `usc.cc` 105 of 191. Spot
  checks after the added tests (blend equation mutants, the sRGB clamp
  loop, `out_regs`) are killed; the clear program cache flag survives
  as an equivalent mutant (the program is rebuilt either way). The other
  survivors were not classified one by one.
- Dual-source blending (`prim_test`, `usc_test`): `usc.h` and `usc.cc` 77
  of 77, `pipe.cc` 17 of 17.
- Integer samplers (`tex_test`, `tpu_test`, `usc_test`): `pipe.cc` 51 of
  58, `usc.cc` 7 of 7. The survivors, the anisotropy steps and the wrap
  modes of 1D and cube textures, are killed by the `tex_test` checks of
  the next commit.
- 3D sizes and projective lookups (`tpu_test`, `usc_test`): `usc.cc` 18
  of 18, `pipe.cc` 1 of 2; the survivor (a base level depth of 0 in
  place of 1) is equivalent, `textureSize` takes `max(1, ...)` anyway.
- Integer render targets (`prim_test -t`, `usc_test`): `usc.cc` 127 of
  149, `pipe.cc` 63 of 63, `raster.h` 3 of 3, `usc.h` 5 of 5, the pack
  mode constants of `target.h` 5 of 5. Survivors: 18 error returns of
  failed emits and temp allocations, and 4 equivalent mutants (loop
  bounds one channel further and a divisor of 31 for 32, whose extra
  bits lie beyond the bytes the PBE stores). The `rt_format` table rows
  of the integer formats were not mutated (each mutant rebuilds the
  whole test, about 300 of them); every row is drawn by `prim_test`.

### Converted primitives

Points, lines, polygon modes point and line, line stipple, smooth lines and
points and the polygon stipple are drawn as triangles, as Mesa's drivers
convert them (no software rasterization). The shared frontend
(`sw_pipe` `RasterBatch::prims`) emits them as the software rasterizer
draws them (GL 4.6 sections 14.4 to 14.6), on the card's grid of 1/16
pixel (`rs.subpixel_bits = 4`: `simple_internal_parameter_format`, Mesa
`pvr_physical_device.c:628-629`, `bxe-4-32.h:42`):

- Aliased lines: rectangles over the pixels `line_span` lights, one per
  run of the same minor extent and set stipple bits, edges on pixel
  borders, so neither the fill rule nor the grid of the card decides a
  pixel. Inputs come from the line's plane along the major axis.
- Aliased points: the square's pixels as one rectangle; `PointCoord` is a
  vertex input (`0.5 + (centre - p) / size`, flipped for a lower-left
  origin).
- Smooth lines and points: quads one pixel beyond the primitive with the
  coverage variants of `prim_aa.h` (`line_aa_fs` with the generic
  `kLineVarying` input and stipple constants from `line_aa_params`,
  `point_aa_fs` from the `PointCoord` derivative) on the alpha.
- Polygon stipple (filled faces only): `prim_aa.h` `poly_stipple_fs`
  discards where a 32x32 R8 texture (twiddled system BO, one per
  pattern, repeat/nearest) at `FragCoord.xy / 32` reads below 0.5; the
  texture takes the first sampler unit the shader leaves free; without
  one, or with early fragment tests (depth and stencil would be written
  before the discard), the draw is declined.
- Polygon offset of line and point modes is in the vertex depth
  (`offset_baked`); the ISP depth bias stays for filled triangles only.
- Inputs mix flat, perspective and noperspective interpolation in one draw:
  the coefficient program uses the non-perspective DOUTI (`0x030c`) for
  noperspective inputs of a perspective draw (Mesa `pds.xml:224`), and the
  fragment program's `ditr` uses `persp_ctl` 2 (iterate and store 1/W)
  then 3 (multiply by the stored W), Mesa `pco_isa.py:1739`.

Front facing is a vertex input of 1.0 / 0.0 per primitive (the CPU
decides the facing, the card culls nothing); the compiler turns it into
the IR's bool with a `tst` (`bcmp`, not equal 0) after `ditr`. Logic ops (GL 4.6
section 17.3.9; the targets are UNORM8) run in the fragment epilogue on
the packed colour: the target is unpacked and packed again (exact for
UNORM8), combined with the 16 operations through `or`/`and`/`xor`/
`nor`/`nand`/`xnor`, the colour mask applied by bytes.

`test/prim_test.sh` draws 528 random cases (points, sprites, smooth
points with blending, lines, stippled, smooth and axis lines, polygon
modes, polygon stipple, all 16 logic ops with colour masks, front facing
on faces and polygon modes, mixed interpolation, blended triangles,
`FragCoord` on lines) through `hook_raster` and runs the submitted
triangles on the USC model (coverage with the top-left rule on the 1/16
grid, planes from the snapped vertices), compared with `sw_pipe_draw`
(+/-2 per channel, +/-3 for smooth lines). Without the conversion 389 of
the cases are declined or wrong.

Mutation checks against `prim_test` (operators and integer literals, one
at a time): the batch conversion of `sw_pipe_geom.cc` (`line()` batch
paths to `point()`) 460 compiling, 331 killed (72.0 %);
`poly_stipple_fs` and `stipple_texels` 40, 23 killed (57.5 %); front
facing and `persp_ctl` 18, 11 killed (61.1 %); the logic op epilogue 47,
27 killed (57.4 %). The survivors of the conversion are mostly
equivalent (array sizes, the orientation test after a zero area check,
run merging that lights the same pixels), the winding of the quads (the
card culls nothing and the facing is the CPU's) and the vertex depth:
the model has no ISP, so the interpolated depth and the baked polygon
offset of lines and points are checked by construction only. The other
survivors are register range checks and temp group sizes no program
reaches and `persp_ctl` 2 against 3 (the same values in the model).
The stipple texture on a textured program (units 0 and 1, or unit 1
alone, user textures in the model's memory), a program with samplers on
all eight units and one with early fragment tests (both declined) are
cases of their own since; the free unit search in `poly_stipple_fs`
then kills 21 of 34 (61.8 %), the survivors are equivalent (swizzle and
immediate components the program never reads, limits behind the unit
count).

UNVERIFIED on hardware: the 1/16 vertex grid and the top-left fill rule
of the ISP, coefficients from the snapped positions, `persp_ctl` 2/3 and
the mixed DOUTI iterators, the R8 stipple texture, the logic op chain
on the packed colour, and that the interpolators reach the rectangles'
pixel centres exactly enough.

### Design: hardware vertex stage and compute

Today the CPU frontend (`sw_pipe`) runs vertex programs, clipping and the
viewport; the card gets window positions through a passthrough USC
vertex program, and `kPipeFeatVertexHw` is not set. The hardware vertex
stage would take:

- VDM: index list and primitive topology from the draw instead of the
  CPU's triangle list (`csbgen/rogue/vdm.xml:373` INDEX_LIST0..; Mesa
  `pvr_arch_cmd_buffer.c` `pvr_emit_vdm_index_list`), instancing through
  the VDM instance count.
- PDS vertex program: one DOUTD per vertex buffer binding to fetch
  attributes into the USC vertex input registers, the vertex and instance
  index by DOUTW (Mesa `vulkan/pds/pvr_pds.c:705` `pvr_pds_vertex_shader`), then DOUTU of
  the USC vertex program.
- USC vertex program: `compile_vertex` (encoders on main, model tested)
  writing clip position and varyings to the output registers in the
  layout of "Vertex/output layout and state"; the TA clips, culls and
  applies the viewport (TA_STATE_* viewport and clip words, Mesa
  `pvr_arch_cmd_buffer.c:6981` `pvr_setup_isp_faces_and_control`,
  `pvr_setup_output_select`).
- Points and lines as TA primitives where GL allows it (aliased, no
  stipple, width 1 or point sizes from the program); line stipple,
  smooth lines and points, polygon modes and polygon stipple keep the
  CPU path of "Converted primitives" (the conversion runs after the
  vertex program, there is no geometry stage), so those draws stay on
  the CPU frontend.

Compute needs a PDS input program writing the workgroup ID and local
invocation IDs into USC registers (`vulkan/pds/pvr_pds.c:1756`
`pvr_pds_compute_shader`: DOUTW of the
workgroup ID from the CDM, the local IDs from the PDS instance registers)
in front of `submit_cdm`.

Checked again in round 4 against Mesa: `INDEX_LIST0` at `vdm.xml:373`,
the vertex program's DOUTD per stream element (`pvr_pds.c:1406-1521`)
and DOUTW of the vertex and instance index (`pvr_pds.c:1611-1656`) ahead
of the DOUTU, `pvr_setup_isp_faces_and_control` and
`pvr_setup_output_select` in `pvr_arch_cmd_buffer.c`; the design stands.

The host model covers the USC only; the VDM control stream, PDS programs
and TA clipping cannot be checked against it, so nothing of this is
implemented yet: it needs captures of the vendor driver or runs on the
board, PDS encodings checked against Mesa's `pvr_pds.c` as the USC ones
are against `pco_isa.py`.

### Refused state

gpu-srv runs nothing of this driver in software (`pipe_native_only`): a
declined draw, clear or dispatch fails with the driver's reason in the
pipe notices, never silently. Refused today, with the reason given:

- Depth clamp, geometry and tessellation shaders, stream output,
  multisampling, alpha to coverage, shader stores, smooth line strips and
  loops with line stipple ("vertex or primitive setup"); polygon stipple
  together with polygon modes line or point ("polygon stipple with line or
  point polygon modes"); polygon stipple when the program uses all eight
  sampler units or early fragment tests ("polygon stipple fragment
  shader"); smooth lines and points in one draw. Points,
  lines and the rest are converted to triangles (see "Converted
  primitives").
- Draws with an active primitive or statistics query ("primitive or
  statistics queries").
- Dual-source blending into more than one target ("blending or colour
  mask"), depth bounds,
  separate stencil surfaces
  (the ISP has two-sided stencil state; only a Z24S8 surface is drawn),
  minimum sample shading (no multisampling).
- Render targets other than single-sample linear RGBA8, BGRA8, B5G6R5,
  B4G4R4A4, B5G5R5A1, R8, RG8, RGB10A2, R16F, RG16F, RGBA16F, sRGB8_A8
  (RGBA and BGRA), R32F and the integer formats of R, RG and RGBA in
  8, 16 and 32 bits and RGB10A2UI up to 4096x4096 ("target layout or
  format"; 16-bit fixed point, RG32F, RGBA32F, R11G11B10F and RGB9E5
  targets are not offered in `pipe_fmt_caps`), colour targets beyond the
  four output registers ("colour targets beyond the output registers"),
  logic ops on fixed point targets with channels other than 8 bits,
  depth targets of another size.
- Fragment inputs other than generic, colour, texture coordinate, fog,
  fragment and point coordinate and front facing, non-finite varyings or
  positions ("varying or vertex range").
- Clamp to border, and GL_CLAMP with linear filtering ("border
  colour"): no border colour table is programmed
  (`CR_TPU_BORDER_COLOUR_TABLE_PDM`, Mesa `pvr_arch_border.c`), so
  these were sent to the TPU before round 4 and read an unprogrammed
  table. Integer textures in 1 or 2 byte formats whose layers or levels
  are not 4 byte aligned ("texture mapping").
- Gather: the hardware returns the four raw texels with `smp` sbmode rawdata (Mesa
  `pco_nir_tex.c` TG4_SEL), but `PipeCaps::max_gather_comps` also asks for LOD queries on every
  target; neither is done yet. Cube `textureGrad` (Mesa lowers it to a level with
  `nir_lower_txd_cube_map`) and cube `texelFetch` (GLSL has no such overload): the model has no
  cube `smp`, so neither could be tested.
- Fragment storage buffers, images and arrays; relative addressing;
  `return` inside control flow; fragment programs above 28 KiB, compute
  programs above 32 KiB, programs out of temps.
- Compute is not advertised: invocation IDs need a PDS input program;
  images, arrays, shared memory, compare-and-exchange and barriers over
  32 invocations are refused.

### Hardware validation and current limits

The raster selftest in `raster.cc` validates (all on hardware):

```
[pvr-rogue] raster case=0..2 ok ...
[pvr-rogue] raster big small=ok px=0xff404080 full=ok px=0x80008000
[pvr-rogue] raster depth=ok sub=111 ...
[pvr-rogue] raster stencil=ok sub=111 ...
[pvr-rogue] raster persp=ok sub=ok grad=0xffd41515 want=0xffd51515 cnst=0xff407fbf wantc=0xff4080bf bbox=8,4-119,55
[pvr-rogue] raster persp2=ok sub=ok got=0xff1515d4 want=0xff1515d5
[pvr-rogue] raster persp2n=ok sub=ok got=0xff20409f want=0xff20409f
[pvr-rogue] raster tex=ok sub=ok bad=0
[pvr-rogue] raster noinput=ok sub=ok got=0xffbf8040 want=0xffbf8040
[pvr-rogue] raster cbuf=ok sub=ok got=0xffbf8040 want=0xffbf8040
[pvr-rogue] raster dot=ok sub=ok got=0x40404040 want=0x40404040
[pvr-rogue] raster alu=ok sub=ok got=0x40bf8080 want~0x40bf8080
[pvr-rogue] raster txp=ok sub=ok bad=0
[pvr-rogue] raster rect=ok sub=ok bad=0
[pvr-rogue] raster tex16=ok sub=ok cases=3 bad=0
[pvr-rogue] raster mtex=ok sub=ok bad=0
[pvr-rogue] raster mip lod=0..3 ok bad=0
[pvr-rogue] raster mip=ok sub=ok bad=0
[pvr-rogue] raster blend=ok cases=12 bad=0
[pvr-rogue] raster selftest=ok draws=44 fail=0
```

The texture selftest scans all 64x64 target pixels against the four 8x8
quadrants after a full-screen textured quad and requires zero mismatches; the
16-bit format selftest checks full-target quadrant colours for R5G6B5,
A4R4G4B4 and A1R5G5B5, the mipmap selftest samples a four-level 8x8 chain at
explicit LOD clamps 0..3 and checks every target pixel, the projective-texture
and rectangle-texture selftests scan every target pixel, the ALU selftest
checks `Rcp`/`Sqrt`/`Fract`/`Log2` via `exp2`/`rcp`/`floor`/`fract` lowering
within +/-2 LSB, the two-sampler selftest multiplies two textures through
units 0 and 1 with a +/-2 LSB tolerance, the no-input selftest draws a
constant-colour fragment shader, the constant-buffer selftest draws the same
colour from a `kConst` source, the dot-product selftest checks a replicated
DP4 result, and the blend selftest checks alpha-over, additive,
multiplicative 2x, subtract, reverse-subtract, min, max, constant factors,
source-alpha-saturate, colour mask only, blending with a partial mask and an
all-masked draw against a CPU reference (within +/-2 LSB); the first two
perspective lines are within +/-1 LSB of the software reference.

Before the software routing was removed (`pipe_native_only`),
`gltest.elf` reported `29 passed, 0 failed`; `glsuite.elf` reported
`104 passed, 1 failed, 96 skipped` with only the pre-existing `cube_edge`
failure (an earlier run also hit `stream_replacement` and `cube_edge`;
S3TC DXT1 remains a pre-existing limit), and `glgears --verify` passes
(`verify=PASS frames=3`, 9-10 tolerance pixels per frame).  `glgears 10`
renders at ~110 ms/frame (~9.1 fps).  Counters after `glsuite`:
`pvr_rt_clears=142`, `pvr_rt_clear_fail=0`, `pvr_rt_clear_retry=0`,
`pvr_raster_retry=0`, `pvr_sys_used_kib=0`.  The software fallbacks
then were `unsupported_shader_op=17`, `fragment_shader_inputs=6`,
`vertex_or_primitive_setup=11`, `fragment_sampler_target_or_return_type=4`,
`fragment_code_too_large=1` and the colour-format clear cases; the remaining
`fragment_shader_inputs` draws are the point-sprite tests
(`kPointCoord`/`kFrontFace`); the remaining `unsupported_shader_op` draws are
alpha test/discard/loops requiring comparisons and control flow.  Comparisons,
control flow and discard are compiled now; the other cases are refused (see
"Refused state"), so these runs have to be repeated on the board.

To check on the board after the primitive conversion: rerun `gltest.elf`
and `glsuite.elf` (points, lines, wide and stippled lines, polygon modes,
polygon stipple, smooth lines and points, point sprites, logic ops, front
facing) and compare with the runs above; the decline counters
`vertex_or_primitive_setup` and `fragment_shader_inputs` should drop to
the cases of "Refused state".

Several colour targets: piglit `fbo-mrt-alphatest`,
`fbo-drawbuffers-blend-add`, `fbo-drawbuffers2-blend` and
`fbo-drawbuffers2-colormask` (two to four RGBA8 targets,
blending and masks per target, a partly covered target) read back
against the software pipe; the untouched pixels of every target must
keep their contents (the generated load-op).

Render target formats: `glsuite`/piglit draws into B5G6R5, B4G4R4A4,
B5G5R5A1, R8 and RG8 framebuffers (plain, blended, masked, cleared), read
back against the software pipe; a 565 framebuffer on the board's
display would show it at once.

After the code growth: a fragment program above 4 KiB (the `isa_test`
large programs, or a long shader of `glsuite`) against the software
result, and a compute dispatch with code at `+0x8000` of the arena.

Blending and colour mask stay on hardware for the supported factors and
equations; logic ops run in the fragment program, per colour target as
blending; dual-source factors with one colour target.  Texture support covers float and integer samplers of 1D,
2D, rectangle, 3D, cube, 1D array and 2D array targets, with texel
offsets except on cube maps; gather is refused and not advertised.
The layered twiddled layout, array sampling, cube and layer views and the
level/layer targets are host tested only (`test/tex_test.sh`,
`test/tpu_test.sh`), not yet on the board; see the UNVERIFIED list above.

The driver does not advertise GL/Vulkan capabilities it cannot execute:
`pipe_caps` reports level `kSm3`, `kPipeFeatHw` and conservative limits
(`max_tex_size=4096`, 16 attributes/varyings, 256 cbuf vec4s, 32 temps,
sample count 1, no vertex shader units, no stream output and no compute),
and unsupported states are declined before any GPU write; gpu-srv then
refuses the operation with the driver's reason.  Scanout remains
`drv=boot-fb`.
The remaining frame time is dominated by the per-draw TA/3D job execution and
the full-screen GPU present/clear passes; further speedups need batching or a
more direct present path rather than per-frame full-target draws.

## VisionFive 2 scanout page flips and 60 fps `glgears`

On the VisionFive 2 the DC8200 display controller scans out the padded
double-buffered spare frames directly.  `gpu/drivers/boot-fb/dc8200.h`
validates the active plane and installs `hw_set_scanout`; each flip updates
`DC_FRAMEBUFFER_ADDRESS` with the shadow-register toggle sequence and waits
for the next `AQ_INTR_ACKNOWLEDGE` vertical-blank edge before returning, so
the next frame renders into a buffer that is no longer displayed.  The
PVR runtime maps the spare frames into the GPU MMU and the raster presenter
keeps small non-scanout BOs in system memory (`pipe_bo_sys`).

Full-screen `TQ_3D` colour and depth clears are posted asynchronously and
overlapped with software vertex/geometry preparation instead of blocking
before the draw.  `pipe_raster_present_sync` and `hook_resolve` complete a
pending clear only at presentation or when host code actually touches the
cleared target; unrelated vertex/uniform resolves keep the overlap.  The
depth clear is still deferred behind the colour clear because both share the
PDS page, and is submitted at the start of `flush_pending` so `raster::submit`
waits for it just before its TA/3D kick.

On the board (`gpu-srv` hot-loaded from the final build), `glgears --verify`
passes with `verify=PASS frames=3` (same hash `467d5bb7`, 9 tolerance
pixels), and `glgears 30/120/400` renders at 56-59.7 fps (`400` frames in
6.70 s, 59.7 fps, 16.75 ms/frame) with vsync enabled.  Counters over 400
frames show `flips` advancing by 401, `copies=0`, `pvr_rt_clear_fail=0`,
`pvr_raster_retry=0` and `timeout=0`.

## Firmware context resets and recovery

A `TQ_3D` clear KICK can race the firmware's post-job context restore, which
clears the global PDS/USC execution-base registers after the host programmed
them.  The clear job then faults at `0x10000`, produces a context-reset
notification and is retried; these resets were the only reset notifications
seen during long `glgears` runs.  `rt.cc` reprograms the execution bases
immediately after posting the clear KICK and every 16 polls while waiting for
its UFO, mirroring the TA/3D kick path, but because the clear is asynchronous
the firmware restore can still happen before the job starts.  The runtime
therefore also maps every PDS/USC execution-heap page at its 32-bit
heap-relative offset through page-catalogue entry 0: the clear PDS page at
`+0x10000`, the USC EOT page moved to `+0x11000` (formerly also `+0x10000`),
the raster PDS pages at `+0x4000`, context-switch pages at `+0x8000`, USC
code pages at `+0x18000`, USC context-switch page at `+0x20000`, and a
combined PDS-halt/USC-static alias page at `+0`.  If a context restore leaves
the execution-base registers zero, the relative fetches resolve to the same
physical pages instead of faulting.  On hardware, `glgears` runs of 40,000
frames with this change keep `pvr_rt_clear_retry=0`, `pvr_rt_clear_fail=0` and
emit no context-reset notifications.

When a real 3D page fault does happen, the firmware's HWR path leaves the data
masters unable to complete new TA/3D kicks (even with fresh server context
IDs).  Raster recovery therefore reboots the GPU firmware through
`boot_firmware(..., selftest=false)`, re-attaches the preserved system-BO page
directory at page-catalogue slot `0x100` in the new firmware page catalogue,
resynchronises the MMU and SLC caches, releases the old raster General-heap
page-catalogue slot and maps fresh raster DMA tables.  Existing client BOs
keep their GPU virtual addresses and contents across the reboot.  This was
validated with a deliberate unmapped 3D target: one context reset and one
firmware reboot later, `glgears --verify` still produces the same hashes and
`verify=PASS frames=3`.  Failure diagnostics record the faulting
virtual address, the live/recycled mapping that contains it and the recent
BO map history.
