# Intel DG1 (Gen12 Xe-LP) driver: requirements review

Research notes for a new krnl `intel-dg1` driver. Citations point at Linux i915
(`drivers/gpu/drm/i915`) and Mesa (`src/intel`) in the read-only reference trees.

## Platform

- **PCI IDs:** 8086:4905–4909 (`include/drm/intel/pciids.h:650`). 4905 is Iris Xe MAX, 4907 is SG1, 4908 is the desktop DG1.
- **Configuration:** GEN12 + DGFX. No LLC, snooped, local memory (LMEM), 47-bit PPGTT.
- **Engines:** RCS, BCS, VCS0, VCS2, VECS (`i915_pci.c:631-670`).
- **xe driver:** lists DG1 only behind force_probe (`xe/xe_pci.c:288-300`).
- **Firmware** (present in `/lib/firmware/i915`):

  | Blob | Version | Needed for |
  |---|---|---|
  | `dg1_dmc_ver2_02.bin` | DMC 2.02 | Display runtime PM only (`display/intel_dmc.c:1373-1384`) |
  | `dg1_guc_70.bin` | 70.49.4 | GuC submission only |
  | `dg1_huc.bin` | 7.9.3 | Media only |

- **Submission:** i915 defaults DG1 to GuC (`gt/uc/intel_uc.c:39-52`), but `enable_guc=0` falls back to execlists (`gt/intel_engine_cs.c:1496-1501`). krnl uses execlists, with no firmware.

## Memory

- **BAR0** (16 MiB): registers, plus the GGTT/GSM at +8 MiB (`gt/intel_ggtt.c:1180-1210`).
  - GGTT PTE: `addr | LM(bit 1) | present` (`intel_ggtt.c:281-290`).
- **BAR2:** the LMEM aperture.
  - LMEM size comes from `GSMBASE` 0x108100 (`gt/intel_region_lmem.c:236-238`).
  - For DG1, i915 takes stolen LMEM to be the BAR2 length (`gem/i915_gem_stolen.c:933-934`).
  - The BAR2 size must be checked with `lspci -vv`.
- **Reserved LMEM:** the first 1 MiB (`intel_region_lmem.c:156-166`), and stolen memory from `DSMBASE` to the end of LMEM.
- **PPGTT:** gen8 4-level format. On Gen12 the LM flag is bit 11 and PAT is bits 3/4/7 (`gt/intel_gtt.h:92-97`).
- **Precondition:** `GU_CNTL` 0x101010 bit 7 `LMEM_INIT` must have been set by the boot firmware (`intel_uncore.c:2547-2551`).
- **Tiling:** Linear, X or Y only. Tile4 and Tile64 are XeHP and later (`isl/isl.c:465-477`).
- **Compression:** skipped. DG1 has no flat CCS; its CCS goes through the AUX-TT.

**When LMEM is full:** surfaces exist as linear texels and, for depth, mipmaps, arrays and large colour targets, as a
tiled copy (`gpu/drivers/intel-common/render_shadow.cc`). The least recently used copies go first. After that, gpu-srv
asks the driver for system memory (`FbDev::hw_sys_take`): scattered, snooped pages at PPGTT addresses from 1 TiB, at
most half of the RAM. They work like LMEM for every engine, only slower, and stay there until the buffer is freed.

## Bring-up

- **GOP framebuffer adoption:** `PLANE_SURF` → GGTT PTE → LMEM offset (`i915_initial_plane.c:20-75`).
- **Forcewake** (Gen12 table at `intel_uncore.c:1361`):
  - GT domain: `0xa188`, ack `0x130044`.
  - Render domain: `0xa278`, ack `0xd84`.
- **GT init order** (`gt/intel_gt.c:172-221`):
  1. forcewake all;
  2. workarounds (`intel_workarounds.c:1533, 1698`);
  3. PPGTT;
  4. MOCS (`intel_mocs.c:318-338`);
  5. per engine: `RING_MODE` legacy-mode disable, `STOP_RING` clear, `RING_HWS_PGA`.
- **Execlists:**
  - Submit through ELSQ: contents at `base+0x510`, control at `+0x550`.
  - Completion comes back through the CSB in the HWSP (`intel_execlists_submission.c:905-938, 1735, 3554-3570`).
  - LRC: 2 pages for BCS, 14 for RCS. Register offsets are `gen12_xcs_offsets` and `gen12_rcs_offsets` (`intel_lrc.c:227, 455`); the descriptor is at `:1521`.
- **Interrupts:** polling is sufficient, because the CSB and breadcrumbs live in the HWSP.

## Phases

| Phase | Scope | Est. lines | Firmware |
|---|---|---|---|
| 0 | Probe, BAR0/BAR2, `LMEM_INIT`, forcewake, GOP adoption, LMEM heaps | 600–800 + ~250 kernel | none |
| 1 | BCS 2D through execlists: PPGTT, HWSP, ring, LRC, CSB polling, fences. `XY_FAST_COPY_BLT` 0x42 and 7-dword `XY_COLOR_BLT` 0x50 (`gt/intel_migrate.c:591-600, 962-969`). Mono expansion stays in software. | 1,300–1,700 | none |
| 2 | Page flip (GGTT PTE + `GFX_FLSH_CNTL` + `PLANE_SURF`) and 64×64 ARGB cursor (`CURCNTR`/`CURBASE`/`CURPOS`, `intel_cursor.c:301-311, 410`). Requires valid `CUR_BUF_CFG` DDB and `CUR_WM` (`skl_watermark.c:629-690`). | 300–500 | none |
| 3 | RCS 3D: context, workarounds, L3, 3DSTATE pipeline (Mesa `blorp_genX_exec_brw.h`). Gen12 EU backend for the pipe IR: 128-bit encoder, SIMD8 ISel with URB/sampler/RT-write sends, register allocation, SWSB pass (Mesa `compiler/gen/gen_encoding.cpp`, `brw_lower_scoreboard.cpp`). | ~6,000 | none |
| Later | Full modeset (combo PHY, DDI buffer translations, DPLL, CDCLK, DBUF, link training, VBT), DMC, RPS/RC6, HuC/media | 5,000–8,000+ | DMC, HuC |

Gen12 has no hardware interlock between in-order ALU instructions. Missing SWSB RegDist/SBID annotations therefore produce wrong results, not just slower code.

## krnl kernel gaps (verified)

1. **Register mapping:** Intel BAR0 is capped at 128 pages (512 KiB) (`kern/main.cc:3415`). DG1 needs 16 MiB. A generic per-BAR mapping path should replace the per-vendor branches.
2. **CPU-visible VRAM window:** fixed at 32 MiB (`kFbApertureSize`, `hal/x86_64/efi/hal.cc:136`). It should be sized from the BAR.
3. **Caching:** device mappings are uncached only; there is no PAT write-combining (`hal.cc:616`).
4. **BAR sizing:** only the low dword is probed (`kern/main.cc:312-328`), and the `PciDevInfo` BAR fields are 32-bit (`include/abi/pci.h:47-50`). 64-bit BARs of 4 GiB or more break.
5. **Config space:** 8-bit offsets only, with ECAM limited to bus < 16 (`include/hal/hal.h:151-152`, `hal.cc:1314`). No extended capabilities, so no Resizable BAR.
6. **MSI/MSI-X:** limited conditions (`kern/main.cc:431-456`). Not blocking while the driver polls.
7. **Device table:** fixed `kMaxPciDevices = 48` (`kern/main.cc:278`). It should be dynamic.

## Open questions

- **Board:** exact device ID, BAR2 size and address, ReBAR / Above-4G setting, expansion ROM.
- **Display:** whether the firmware lights a GOP mode on the DG1, and which output and monitor to target.
- **Firmware policy:** whether gpu-srv may load blobs from `/lib/firmware/i915` for later GuC/HuC/DMC use.
