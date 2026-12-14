# NVIDIA GF100 (chipset 0xC0, GTX 480) PGRAPH bring-up spec

This spec is derived from Linux nouveau (MIT), tree
`/home/ai/src/ps3/rsx/linux-7.2/drivers/gpu/drm/nouveau`. Paths below are relative to
`nvkm/` unless they say otherwise. Citations use the form `file:line`.

It covers chipset 0xC0 only, using nouveau's **built-in** ctxsw firmware
(`gf100_grhub_*` / `gf100_grgpc_*` in `engine/gr/fuc/{hub,gpc}gf100.fuc3.h`).
Register table contents are not copied here. Each table is referred to by its nouveau
symbol name.

Legend: **UNVERIFIED** means nouveau does not state it explicitly, or the meaning is
inferred.

---------------------------------------------------------------------------------------

## 0. Address helpers and conventions

From `engine/gr/gf100.h:40-45`:

| macro | formula |
|---|---|
| `ROP_BCAST(r)` | `0x408800 + r` |
| `ROP_UNIT(u,r)` | `0x410000 + u*0x400 + r` |
| `GPC_BCAST(r)` | `0x418000 + r` |
| `GPC_UNIT(g,r)` | `0x500000 + g*0x8000 + r` |
| `PPC_UNIT(g,m,r)` | `0x503000 + g*0x8000 + m*0x200 + r` (not used on 0xC0, `ppc_nr`=0) |
| `TPC_UNIT(g,t,r)` | `0x504000 + g*0x8000 + t*0x800 + r` |

The following broadcast and unicast correspondences hold. They are confirmed by how the
GPCCS firmware replays the host-uploaded register lists (`gf100.c:1861-1865` together
with `fuc/gpc.fuc:432-454`):
- GPC broadcast `0x418000 + r` corresponds to GPC n unicast `0x500000 + n*0x8000 + r`.
  The GPC list base passed to csdata is 0x418000. The firmware replays it at
  `0x500000 + (gpc_id<<15)`.
- TPC broadcast (all GPCs, all TPCs) `0x419800 + r` corresponds to
  `0x504000 + g*0x8000 + t*0x800 + r`. The TPC list base is 0x419800, with stride 0x800
  per TPC. Example: SW method 0x1528 writes `0x419e44`, and per-TPC init writes
  `TPC_UNIT(g,t,0x644)`, which is the same register.
- GPCCS falcon: broadcast base `0x41a000`, GPC n unicast base `0x502000 + n*0x8000`
  (`fuc/hub.fuc:176-204`, `gf100.c:1561-1563`).
- FECS falcon base `0x409000`. GPCCS broadcast falcon base `0x41a000`
  (`gf100.c:2641-2650`).
- ROP broadcast and unicast offset equivalence is **UNVERIFIED**. nouveau only uses
  `ROP_UNIT` for the registers it touches.

Register "pack" semantics. `struct gf100_gr_init {addr, count, pitch, data}`
(`gf100.h:300-310`) means: write `data` to `addr, addr+pitch, …` (`count` registers).
A pack list ends at `{}` (count==0). A list of packs ends at `{NULL}`.
`pack_for_each_init` (`gf100.h:312-314`) also tolerates a NULL pack-list pointer, in
which case nothing is iterated.

### Mechanisms used to apply packs
- **mmio**: `gf100_gr_mmio()` (`gf100.c:1078-1093`) does a plain `wr32(addr, data)` for
  each element.
- **icmd** (bundle injection): `gf100_gr_icmd()` (`gf100.c:1095-1133`).
  1. `wr32(0x400208, 0x80000000)`.
  2. For each init entry: if it is the first entry of the whole list, or `data` differs
     from the last data written, then `wr32(0x400204, data)`. When `pack->type == 64`,
     also `wr32(0x40020c, data>>32)`. The 0xC0 icmd pack has type 0, so 0x40020c is
     never written.
  3. For each address: `wr32(0x400200, addr)`. If `(addr & 0xffff) == 0xe100` (GO_IDLE
     bundle), run `gf100_gr_wait_idle()`. Then poll for up to 2 s until
     `!(rd32(0x400700) & 0x00000004)`.
  4. Finally `wr32(0x400208, 0x00000000)`.
  - `gf100_grctx_init_icmd_0` contains `0x01e100` four times (`ctxgf100.c:236,250,261,269`).
- **mthd** (method injection): `gf100_gr_mthd()` (`gf100.c:1135-1158`).
  - `pack->type` holds the class number.
  - If the entry is the first one, or `data` differs from the last data written, then
    `wr32(0x40448c, data)`. The last-data cache is shared across packs of different
    classes.
  - For each method address `addr` (a byte offset such as 0x0800):
    `wr32(0x404488, 0x80000000 | class | (addr << 14))`.
    `addr<<14` equals `(mthd>>2) << 16`.
- **wait_idle**: `gf100_gr_wait_idle()` (`gf100.c:1049-1076`). The loop runs for up to
  2 s:
  1. Read `0x400700` (dummy read, which refreshes `0x2640`).
  2. `en = rd32(0x200) & 0x1000`.
  3. `ctxsw` = PFIFO engine status `0x2640 + 0*4` (GR is engine 0,
     `engine/fifo/gf100.c:916`) with `busy (bit28) && (bit14 || bit12)`
     (`engine/fifo/gf100.c:247-285`).
  4. `busy = rd32(0x40060c) & 1`.
  5. Done when `!en || (!busy && !ctxsw)`.

---------------------------------------------------------------------------------------

## 1. Function tables for chipset 0xC0 and PGRAPH init order

### 1.1 Which code paths 0xC0 uses
- `nvc0_chipset` has `.gr = gf100_gr_new` (`engine/device/base.c:1288-1320`). It is
  selected by `case 0x0c0` (`engine/device/base.c:3309`).
- `gf100_gr_new` calls `gf100_gr_new_(gf100_gr_fwif)` (`gf100.c:2656-2660`).
- `gf100_gr_fwif` (`gf100.c:2613-2618`) tries `gf100_gr_load` first. That loader
  requires the `NvGrUseFW` option, which defaults to false (`gf100.c:2600-2601`). It
  therefore falls back to `gf100_gr_nofw`, which sets `gr->firmware = false`
  (`gf100.c:2561-2566`).
  - **Result: `gr->firmware == false`, so the internal fuc path is used everywhere.**
- Generic ops are `gf100_gr_` (`gf100.c:2509-2524`): oneinit=`gf100_gr_oneinit`,
  init=`gf100_gr_init_`, fini, reset, chan_new=`gf100_gr_chan_new`, object_get.
- The chip func table is `gf100_gr` (`gf100.c:2526-2559`):
  - oneinit_tiles=`gf100_gr_oneinit_tiles`, oneinit_sm_id=`gf100_gr_oneinit_sm_id`,
    init=`gf100_gr_init`
  - init_gpc_mmu, init_vsc_stream_master, init_zcull, init_num_active_ltcs,
    init_fecs_exceptions, init_40601c, init_419cc0, init_419eb4, init_tex_hww_esr,
    init_shader_exceptions, init_rop_exceptions, init_exception2, init_400054
    (all `gf100_gr_*`)
  - trap_mp=`gf100_gr_trap_mp`, mmio=`gf100_gr_pack_mmio`
  - fecs.ucode=`gf100_gr_fecs_ucode`, fecs.reset=`gf100_gr_fecs_reset`,
    gpccs.ucode=`gf100_gr_gpccs_ucode`
  - rops=`gf100_gr_rops`, grctx=`&gf100_grctx`, zbc=`&gf100_gr_zbc`
  - The following are NULL on 0xC0: `init_r405a14`, `init_bios`, `init_rop_active_fbps`,
    `init_bios_2`, `init_swdx_pes_mask`, `init_fs`, `init_40a790`, `init_ds_hww_esr_2`,
    `init_sked_hww_esr`, `init_419c9c`, `init_ppc_exceptions`, `init_504430`,
    `init_4188a4`, `init_419bd8`, `clkgate_pack`, `gpccs.reset`, `oneinit_intr`,
    `nonstall`. `ppc_nr`=0.
- The grctx table is `gf100_grctx` (`ctxgf100.c:1560-1587`):
  - main=`gf100_grctx_generate_main`, unkn=`gf100_grctx_generate_unkn` (empty,
    `ctxgf100.c:1067-1070`)
  - hub=`gf100_grctx_pack_hub`, gpc_0=`gf100_grctx_pack_gpc_0`,
    gpc_1=`gf100_grctx_pack_gpc_1`, zcull=`gf100_grctx_pack_zcull`,
    tpc=`gf100_grctx_pack_tpc`. **ppc=NULL.**
  - icmd=`gf100_grctx_pack_icmd`, mthd=`gf100_grctx_pack_mthd`
  - bundle=`gf100_grctx_generate_bundle`, bundle_size=0x1800
  - pagepool=`gf100_grctx_generate_pagepool`, pagepool_size=0x8000
  - attrib_cb_size=`gf100_grctx_generate_attrib_cb_size`,
    attrib_cb=`gf100_grctx_generate_attrib_cb`, attrib=`gf100_grctx_generate_attrib`
  - attrib_nr_max=0x324, attrib_nr=0x218. alpha_nr_max=alpha_nr=0.
  - sm_id=`gf100_grctx_generate_sm_id`, tpc_nr=`gf100_grctx_generate_tpc_nr`,
    r4060a8=`gf100_grctx_generate_r4060a8`, rop_mapping=`gf100_grctx_generate_rop_mapping`,
    alpha_beta_tables=`gf100_grctx_generate_alpha_beta_tables`,
    max_ways_evict=`gf100_grctx_generate_max_ways_evict`,
    r419cb8=`gf100_grctx_generate_r419cb8`
  - The following are NULL: unkn88c, unknown/unknown_size, patch_ltc,
    sw_veid_bundle_init, sw_bundle64_init, r400088, dist_skip_table, r406500, gpc_tpc_nr,
    r419f78, tpc_mask, smid_config, r418800, r419eb0, r419e00, r418e94, r419a3c, r408840,
    r419c0c, r419ea8. skip_pd_num_tpc_per_gpc=false.
- Classes (`gf100.c:2552-2558`): 0x902D FERMI_TWOD_A, 0x9039 M2MF, 0x9097 FERMI_A (with
  the `gf100_fermi` ZBC ioctl), 0x90C0 FERMI_COMPUTE_A.

### 1.2 Engine reset before init (nvkm core)
- During device init, nvkm calls `nvkm_device_fini(device, NVKM_POWEROFF)` before the
  subdev inits (`engine/device/base.c:3048`). For every subdev this runs `fini` and then
  `nvkm_mc_reset()` (`core/subdev.c:85`).
- For GR, the reset bit is `0x00001000` (`subdev/mc/gf100.c:30`).
  `nvkm_mc_reset` does `mask(0x200, 0x1000, 0)` followed by `mask(0x200, 0x1000, 0x1000)`
  and a read-back of `0x200` (`subdev/mc/base.c:72-79`, `subdev/mc/nv04.c:34-46`).
  - **Do this before any PGRAPH access. Bit 12 = PGRAPH.**
- GR oneinit runs on first init, after that reset (`core/subdev.c:150`).
- Dependencies set up by other subdevs before GR init. These are not in this spec, but GR
  reads them:
  - `0x100c80` bit0 = big page size (1 = 64 KiB, 0 = 128 KiB). GF100 default is 17, so
    the bit is 0 (`subdev/fb/gf100.c:68-77,132`).
  - `0x100800` = LTC count source (`gf100.c:2284`).
  - FB "MMU debug" buffers `fb->mmu_rd` and `fb->mmu_wr`: VRAM, size =
    `max(1<<bigpage, 0x1000)` = 128 KiB, 4 KiB aligned (`subdev/fb/gf100.c:44-65`).
  - LTC init, including the ZBC table regs `0x17ea44..0x17ea58`
    (`subdev/ltc/gf100.c:56-72`).

### 1.3 `gf100_gr_oneinit` (gf100.c:1989-2062): unit discovery and global buffers
1. Register the interrupt handler (`gf100.c:2002`). GR is PMC_INTR bit 12 `0x00001000`
   (`subdev/mc/gf100.c:44`). The per-unit enable is in `0x640` (gt215 MC,
   `subdev/mc/gt215.c:56-70`). The master enable is `0x140 = 1`
   (`subdev/mc/nv04.c:78`).
2. `rop_nr = (rd32(0x409604) & 0x001f0000) >> 16` (`gf100.c:998-1003`).
3. `gpc_nr = rd32(0x409604) & 0x1f` (`gf100.c:2010`).
4. For each `gpc < gpc_nr`:
   - `tpc_nr[gpc] = rd32(GPC_UNIT(gpc, 0x2608))`, i.e. `0x502608 + gpc*0x8000`. nouveau
     stores this in a u8 without masking. The GPCCS fuc reads its own `0x41a608 & 0x1f`
     (`fuc/gpc.fuc:150-156`).
   - `tpc_max = max(tpc_max, tpc_nr[gpc])`; `tpc_total += tpc_nr[gpc]`
     (`gf100.c:2011-2014`).
   - The PPC loop does not run (`ppc_nr`=0, `gf100.c:2015`).
5. Allocate the global context buffers (`gf100.c:2035-2049`). One copy is shared by all
   channels:
   - `pagepool`: 0x8000 bytes, align 0x100.
   - `bundle_cb`: 0x1800 bytes, align 0x100.
   - `attrib_cb`: `0x20 * (attrib_nr_max + alpha_nr_max) * tpc_total`
     = `0x20 * 0x324 * tpc_total` = `0x6480 * tpc_total`, align 0x1000
     (`ctxgf100.c:1059-1065`). For tpc_total = 15 this is 0x5E380.
6. `memset(tile, 0xff, sizeof tile)` and then `gf100_gr_oneinit_tiles()`
   (`gf100.c:2058-2059`). The 0xff fill matters: unused entries `tile[i >= tpc_total]`
   stay 0xff and appear as 7 in `rop_mapping`.
7. `gf100_gr_oneinit_sm_id()` (`gf100.c:1895-1911`):
   ```
   sm_nr = 0
   for tpc in 0..tpc_max-1:
       for gpc in 0..gpc_nr-1:
           if tpc < tpc_nr[gpc]: sm[sm_nr++] = {gpc, tpc}
   ```
   SM IDs are interleaved across GPCs.

#### `gf100_gr_oneinit_tiles` (gf100.c:1913-1987)
- **screen_tile_row_offset** is chosen from tpc_total:

  | tpc_total | value |
  |---|---|
  | 15 | 6 |
  | 14 | 5 |
  | 13 | 2 |
  | 11 | 7 |
  | 10 | 6 |
  | 7, 5 | 1 |
  | 3 | 2 |
  | 2, 1 | 1 |
  | other | the first prime p in {3,5,7,…,61} with `tpc_total % p != 0` (default 3) |

- `gpc_map[]` = GPC indices bubble-sorted by tpc_nr in descending order. The sort is
  stable: only swaps where `tpc_nr[next] > tpc_nr[cur]`.
- Compute the tile map:
  ```
  mul = (gpc_nr*tpc_max) & 1 ? 2 : 1
  comm = gpc_nr*tpc_max*mul
  for i in gpcs:
      frac[i] = tpc_nr[gpc_map[i]]*gpc_nr*mul
      run[i]  = frac[i] + i*tpc_max*mul - comm/2
  i = 0
  while i < tpc_total:
      for j in 0..gpc_nr-1:
          if 2*run[j] >= comm:
              tile[i++] = gpc_map[j]; run[j] += frac[j] - comm
          else:
              run[j] += frac[j]
  ```
  The inner loop does not stop when `i` reaches `tpc_total`. It may write a few entries
  past tpc_total, up to gpc_nr-1 extra, overwriting the 0xff fill. Replicate this exactly
  if you want bit-identical `rop_mapping` output. **UNVERIFIED** whether it matters to
  the hardware. For {4,4,4,3} no overrun happens; see the worked example.

### 1.4 `gf100_gr_init_` (gf100.c:2064-2113)
- The 0x137/0x138 reset workaround does not apply. `nvkm_pmu_pgob` is a no-op on GF100,
  since only gk104 and later have `.pgob` (`subdev/pmu/gk104.c:120`).
- `nvkm_falcon_get()` for FECS and GPCCS performs a one-time falcon read of `+0x12c`
  (version, secret, ports) and `+0x108` (code limit = `(v&0x1ff)<<8`, data limit =
  `(v&0x3fe00)>>1`) (`falcon/base.c:255-283`). This is informational only.
- Call `gf100_gr_init()`, then enable the GR interrupt in PMC (`nvkm_inth_allow`, which
  sets `0x640` bit 12).

### 1.5 `gf100_gr_init` (gf100.c:2342-2464): exact order for 0xC0
1. `mask(0x400500, 0x00010001, 0)`. This disables the PGRAPH FIFO access bits.
2. `gf100_gr_init_gpc_mmu` (`gf100.c:2264-2278`):
   - `0x418880 = rd32(0x100c80) & 1`
   - `0x4188a4 = 0x03000000`
   - `0x418888 = 0x41888c = 0x418890 = 0x418894 = 0`
   - `0x4188b4 = phys(fb->mmu_wr) >> 8`
   - `0x4188b8 = phys(fb->mmu_rd) >> 8` (VRAM physical addresses)
3. mmio pack `gf100_gr_pack_mmio` (`gf100.c:708-738`). There is no `sw_nonctx`, so
   `gr->func->mmio` is used (`gf100.c:2352-2362`). The order is: main_0, fe_0, pri_0,
   rstr2d_0, pd_0, ds_0, scc_0, prop_0, gpc_unk_0, setup_0, crstr_0, setup_1, zcull_0,
   gpm_0, gpc_unk_1, gcc_0, tpccs_0, tex_0, pe_0, l1c_0, wwdx_0, tpccs_1, mpc_0, **sm_0
   (the static `gf100_gr_init_sm_0`, `gf100.c:666-682`, not gf104's)**, be_0, fe_1, pe_1.
4. `gf100_gr_wait_idle()`.
5. `init_vsc_stream_master`: `mask(TPC_UNIT(0,0,0x05c) = 0x50405c, 1, 1)`
   (`gf100.c:2315-2320`).
6. `init_zcull` (`gf100.c:2287-2313`):
   ```
   magic = DIV_ROUND_UP(0x00800000, tpc_total)
   tile_nr = ALIGN(tpc_total, 32)            // 32 for tpc_total <= 32
   bank[gpc] = 0
   for i = 0; i < tile_nr; i += 8:
       data = 0
       for j = 0; j < 8 && i+j < tpc_total; j++:
           data |= bank[tile[i+j]] << (j*4); bank[tile[i+j]]++
       wr32(0x418980 + (i/8)*4, data)        // GPC_BCAST(0x0980..0x098c)
   for gpc:
       wr32(GPC_UNIT(gpc,0x0914), screen_tile_row_offset<<8 | tpc_nr[gpc])
       wr32(GPC_UNIT(gpc,0x0910), 0x00040000 | tpc_total)
       wr32(GPC_UNIT(gpc,0x0918), magic)
   wr32(0x419bd4, magic)                     // GPC_BCAST(0x1bd4)
   ```
   This overrides the 0x418980.. values written by `gf100_gr_init_zcull_0`.
7. `init_num_active_ltcs`: `0x4188ac = rd32(0x100800)` (`gf100.c:2280-2285`).
8. `0x400500 = 0x00010001` (`gf100.c:2387`).
9. `0x400100 = 0xffffffff` (ack all PGRAPH INTR), `0x40013c = 0xffffffff` (the INTR
   enable mask), `0x400124 = 0x00000002` (`gf100.c:2389-2391`).
10. `init_fecs_exceptions`: `0x409c24 = 0x000e0001` (internal fw; ext fw uses 0x000e0000)
    (`gf100.c:2257-2262`). The hub fuc overwrites this with 0xffffffff when it starts
    (`fuc/hub.fuc:105-107`).
11. `0x404000 = 0xc0000000`, `0x404600 = 0xc0000000`, `0x408030 = 0xc0000000`.
12. `init_40601c`: `0x40601c = 0xc0000000`.
13. `0x406018 = 0xc0000000`, `0x404490 = 0xc0000000`.
14. `0x405840 = 0xc0000000`, `0x405844 = 0x00ffffff`.
15. `init_419cc0`: `mask(0x419cc0, 8, 8)`. Then for every gpc and every tpc:
    `TPC_UNIT(g,t,0x48c) = 0xc0000000` (`gf100.c:2237-2249`).
16. `init_419eb4`: `mask(0x419eb4, 0x1000, 0x1000)` (`gf100.c:2230-2235`).
17. For each gpc (`gf100.c:2427-2444`):
    - `GPC_UNIT(g,0x0420)`, `0x0900`, `0x1028`, `0x0824` each `= 0xc0000000`.
    - For each tpc:
      - `TPC_UNIT(g,t,0x508) = 0xffffffff`, `TPC_UNIT(g,t,0x50c) = 0xffffffff`
      - `TPC_UNIT(g,t,0x224) = 0xc0000000` (tex_hww_esr)
      - `TPC_UNIT(g,t,0x084) = 0xc0000000`
      - `TPC_UNIT(g,t,0x644) = 0x001ffffe`, `TPC_UNIT(g,t,0x64c) = 0x0000000f`
        (shader_exceptions, `gf100.c:2215-2221`)
    - `GPC_UNIT(g,0x2c90) = 0xffffffff`, `GPC_UNIT(g,0x2c94) = 0xffffffff`.
18. `init_rop_exceptions` (`gf100.c:2201-2213`): for `rop < rop_nr`:
    - `ROP_UNIT(r,0x144) = 0x40000000`, `ROP_UNIT(r,0x070) = 0x40000000`
    - `ROP_UNIT(r,0x204) = 0xffffffff`, `ROP_UNIT(r,0x208) = 0xffffffff`
19. `0x400108 = 0xffffffff`, `0x400138 = 0xffffffff`, `0x400118 = 0xffffffff`,
    `0x400130 = 0xffffffff` (`gf100.c:2448-2451`).
20. `init_exception2`: `0x40011c = 0xffffffff`, `0x400134 = 0xffffffff`
    (`gf100.c:2192-2199`).
21. `init_400054`: `0x400054 = 0x34ce3464` (`gf100.c:2186-2190`).
22. `gf100_gr_zbc_init` (`gf100.c:1005-1042`). LTC ZBC slots run from 1 to 15 for both
    color and depth, with slot 0 reserved (`subdev/ltc/base.c:142-145`,
    `subdev/ltc/gf100.c:244-245`).
    - Each `zbc_color_get(fmt, ds[4], l2[4])` writes the LTC first, then GR:
      - LTC (`subdev/ltc/gf100.c:56-64`): `mask(0x17ea44, 0xf, idx)`, then
        `0x17ea48..0x17ea54 = l2[0..3]`.
      - GR (`gf100.c:48-61`): if fmt != 0, `0x405804..0x405810 = ds[0..3]`. Then
        `0x405814 = fmt`, `0x405820 = idx`, `0x405824 = 4`.
    - Each depth entry writes:
      - LTC: `mask(0x17ea44, 0xf, idx)`, `0x17ea58 = l2`.
      - GR (`gf100.c:99-108`): if fmt, `0x405818 = ds`. Then `0x40581c = fmt`,
        `0x405820 = idx`, `0x405824 = 5`.
    - Initial entries:

      | slot | type | fmt | ds | l2 |
      |---|---|---|---|---|
      | 1 | color | 1 (ZERO) | 0 | 0 |
      | 2 | color | 2 (UNORM_ONE) | 1.0f×4 | 0xffffffff×4 |
      | 3 | color | 4 (RF32_GF32_BF32_AF32) | 0 | 0 |
      | 4 | color | 4 | 1.0f×4 | 1.0f×4 |
      | 1 | depth | 1 (FP32) | 0 | 0 |
      | 2 | depth | 1 | 0x3f800000 | 0x3f800000 |

    - Then color slots 5..15 and depth slots 3..15 are cleared with fmt 0 (GR writes
      only).
23. `gf100_gr_init_ctxctl()`. Internal fw, so `gf100_gr_init_ctxctl_int` runs
    (§2, `gf100.c:1831-1880`).

---------------------------------------------------------------------------------------

## 2. FECS / GPCCS firmware upload and boot (internal fuc)

Falcon port registers are offsets from the falcon base (FECS `0x409000`, GPCCS broadcast
`0x41a000`). They come from `falcon/v1.c:28-101`, port 0:
- **IMEM**:
  1. `+0x180 = start | BIT(24)` (BIT24 = auto-increment on write; BIT28 = secure, which
     is not set).
  2. For each 32-bit word i: if `(i & 0x3f) == 0`, write `+0x188 = tag++` (tag starts at
     0, one tag per 256 bytes). Then `+0x184 = word`.
  3. Pad with zero words to a 64-word boundary.
- **DMEM**: `+0x1c0 = start | BIT(24)` (auto-increment write), then `+0x1c4 = word`
  repeated. `+0x1c0 = addr | BIT(25)` gives auto-increment **read** through `+0x1c4`
  (used by csdata, `gf100.c:1718-1720`).

Image sizes, measured from the `.fuc3.h` arrays:

| array | words | bytes |
|---|---|---|
| `gf100_grhub_data` | 193 | 0x304 |
| `gf100_grhub_code` | 768 | 0xc00 |
| `gf100_grgpc_data` | 25 | 0x64 |
| `gf100_grgpc_code` | 448 | 0x700 |

Both code sizes are already 256-byte multiples. Code entry is offset 0, which holds
`bra #init` (`fuc/hubgf100.fuc3`, `fuc/gpcgf100.fuc3`).

Sequence (`gf100_gr_init_ctxctl_int`, `gf100.c:1831-1880`):
1. `wr32(0x000260, 0)` (`nvkm_mc_unk260(device,0)`, `subdev/mc/gf100.c:62-65`). The
   meaning is **UNVERIFIED**; nouveau calls it "unk260".
2. FECS DMEM ← `gf100_grhub_data` at 0. FECS IMEM ← `gf100_grhub_code` at 0, tag 0.
3. GPCCS (broadcast, 0x41a000) DMEM ← `gf100_grgpc_data` at 0. IMEM ←
   `gf100_grgpc_code` at 0. Writing through the broadcast address loads all GPCCS at
   once.
4. `wr32(0x000260, 1)`.
5. Upload the register lists into falcon DMEM ("csdata", `gf100_gr_init_csdata`,
   `gf100.c:1707-1747`), in this order:
   ```
   csdata(grctx->hub,   falcon=0x409000, starstar=0x000, base=0x000000)
   csdata(grctx->gpc_0, falcon=0x41a000, starstar=0x000, base=0x418000)
   csdata(grctx->gpc_1, falcon=0x41a000, starstar=0x000, base=0x418000)
   csdata(grctx->tpc,   falcon=0x41a000, starstar=0x004, base=0x419800)
   csdata(grctx->ppc,   falcon=0x41a000, starstar=0x008, base=0x41be00)  // ppc == NULL on 0xC0
   ```
   - `grctx->zcull` (`gf100_grctx_pack_zcull`) is **not** uploaded. It is only applied
     by mmio during golden generation (§4.3).
   - csdata algorithm:
     ```
     wr32(F+0x1c0, 0x02000000 + starstar)        // read, autoinc
     star = rd32(F+0x1c4); t = rd32(F+0x1c4); star = max(star, t)   // head / tail words
     wr32(F+0x1c0, 0x01000000 + star)            // write, autoinc, at current tail
     addr = ~0; prev = ~0; xfer = 0
     for each (init in pack list) for head = init.addr-base; head < tail; head += init.pitch:
         if head != prev+4 || xfer >= 32:
             if xfer: wr32(F+0x1c4, ((xfer-1) << 26) | addr); star += 4
             addr = head; xfer = 0
         prev = head; xfer++
     wr32(F+0x1c4, ((xfer-1) << 26) | addr)      // final entry (u32 wrap if xfer==0)
     wr32(F+0x1c0, 0x01000004 + starstar)
     wr32(F+0x1c4, star + 4)                     // new tail pointer at DMEM[starstar+4]
     ```
     Entry format: `((count-1) << 26) | offset`. Runs are contiguous, step 4, at most 32
     registers. This is the same format as `mmctx_data()` (`fuc/macros.fuc:199`).
   - For a NULL pack (the ppc call on 0xC0), the loop body never runs. One entry
     `0xffffffff` (`(0-1)<<26 | ~0`) is written at DMEM[tail(tpc)], and DMEM[0x0c] is set
     to that position + 4. It is harmless, because the GF100 GPC fuc has
     `NV_PGRAPH_GPCX_UNK__SIZE = 0` (`fuc/gpcgf100.fuc3:25`) and never reads the "unk"
     list. Either replicate it or skip the ppc call.
   - DMEM layout the lists attach to:
     - Hub (`fuc/hub.fuc:26-47`, offsets per `hubgf100.fuc3.h` comments):
       - `0x000 hub_mmio_list_head` (= 0x300), `0x004 hub_mmio_list_tail` (initially
         0x304)
       - `0x008 gpc_count`, `0x00c rop_count`, `0x010 cmd_queue` (72 bytes),
         `0x058 ctx_current`
       - `0x100 chan_mmio_count`, `0x104 chan_mmio_address`, `0x200 xfer_data[256]`
       - `0x300` `hub_mmio_list_base`, pre-seeded with `0x0417e91c` (`0x17e91c`,
         2 registers)
       - The host appends hub entries from 0x304.
     - GPC (`fuc/gpc.fuc:31-52`):
       - `0x00 gpc_head`, `0x04 gpc_tail == tpc_head`, `0x08 tpc_tail == unk_head`,
         `0x0c unk_tail`. All initially point to `mmio_list_base` = 0x64.
       - `0x10 gpc_id`, `0x14 tpc_count`, `0x18 tpc_mask`, `0x1c cmd_queue`.
       - This chaining is why starstar 0/4/8 is used.
   - The DMEM stack grows down from the top of DMEM (`sp = ((CAPS>>9)&0x1ff)<<8`,
     `fuc/hub.fuc:73-77`). Make sure the appended lists leave room. **UNVERIFIED**
     margin; read `0x409108` / `0x41a108` for the data size.
6. Start the HUB: `wr32(0x40910c, 0)`, then `wr32(0x409100, 0x00000002)` (CTRL
   START_TRIGGER) (`gf100.c:1867-1869`).
   - nouveau does not write `0x409104` (ENTRY/BOOTVEC); it relies on the reset value 0.
     The hub fuc writes ENTRY = 0 for the GPCs (`fuc/hub.fuc:182-189`).
   - The hub, not the host, starts each GPCCS (`fuc/hub.fuc:175-204`). For each GPC n
     (base `0x502000 + n*0x8000`):
     1. `+0x804` (CC_SCRATCH[1]) = ctx offset.
     2. `+0x10c = 0`, `+0x104 = 0`, `+0x100 = 2`.
     3. Wait for `+0x800` bit 31.
     4. Add `+0x804` (the GPC ctx size) to the running total.
7. Wait (2 s) for `rd32(0x409800) & 0x80000000`. On timeout, dump
   `gf100_gr_ctxctl_debug` (§6) and fail (`gf100.c:1870-1876`).
   - nouveau does not clear 0x409800 beforehand. It relies on the PGRAPH reset. If you
     re-init without a PMC reset, clear first with `0x409840 = 0x80000000`
     (CC_SCRATCH_CLR(0), `fuc/macros.fuc:90-92`). This is a suggestion: **UNVERIFIED**
     but consistent with how the fuc uses those registers.
8. `gr->size = rd32(0x409804)`: total context image size in bytes (`gf100.c:1878`). The
   hub computes it as follows (`fuc/hub.fuc:134-213`):
   - 256-byte fuc header
   - + hub mmio list size
   - aligned up to 256, + strand data
   - + per-GPC sizes (each GPC: gpc list + tpc list × tpc_count, aligned to 256,
     + strands)

The ext-firmware path (`gf100_gr_init_ctxctl_ext`, `gf100.c:1749-1829`) is **not** used
on 0xC0 with nouveau's fuc. It starts with `0x409800 = 0`, `0x41a10c = 0`,
`0x40910c = 0`, and `nvkm_falcon_v1_start` (if `+0x100` bit 6 is set, write `+0x130 = 2`,
otherwise `+0x100 = 2`). It waits on `0x409800` bit 0, then issues commands 0x21, 0x10,
0x16 and 0x25 (§3.3).

---------------------------------------------------------------------------------------

## 3. FECS command interface

### 3.1 Registers (host view)
Names come from `fuc/macros.fuc:34-130`. For chips below GK110, the scratch registers
are at 0x409800.
- `0x409500` FIFO data and `0x409504` FIFO command, written by the host. The fuc sees
  them as `0x409064 FIFO_DATA` and `0x409068 FIFO_CMD`, acked through `0x409074`
  (`fuc/hub.fuc:322-333`).
  - Likewise `0x41a500` / `0x41a504` form the GPCCS broadcast FIFO, which the HUB uses
    (`fuc/hub.fuc:637-642`).
- `0x409800 + 4n` CC_SCRATCH_VAL(n), `0x409820 + 4n` CC_SCRATCH_SET(n),
  `0x409840 + 4n` CC_SCRATCH_CLR(n). Usage by the internal fuc:
  - [0] bit 31 = "init done" / "command done" (`fuc/hub.fuc:212-216,302-305`).
  - [1] = context size after init.
  - [2] = class of a firmware-method error, [3] = trapped address, [4] = trapped data
    (`fuc/hub.fuc:344-360`).
  - [5] = error code, `(cmd<<16) | E_*` (`fuc/hub.fuc:54-58`). Codes (`fuc/os.h`):
    E_BAD_COMMAND=1, E_CMD_OVERFLOW=2, E_BAD_FWMTHD=3.
  - [6] = wait_done bit being waited on (`fuc/com.fuc:128-150`).
  - [7] = trace bits: T_WAIT 0, T_MMCTX 1, T_STRWAIT 2, T_STRINIT 3, T_AUTO 4, T_CHAN 5,
    T_LOAD 6, T_SAVE 7, T_LCHAN 8, T_LCTXH 9 (`fuc/macros.fuc:202-212,253-261`).
- `0x409b00` CHAN_ADDR: bit 31 = valid, bits 27:0 = inst>>12 (`gf100.c:1614`).
  `0x409b04` CHAN_NEXT. `0x409b0c` CHSW ack.
- `0x409000`: falcon interrupt set (host side). Writing bit 8 (0x100) fakes CHSW
  (`ctxgf100.c:1522`, `fuc/macros.fuc:43`). Falcon status `0x409008`, ack `0x409004`.
- `0x409c18` INTR_UP status (host), `0x409c20` INTR_UP ack, `0x409c1c` INTR_UP set
  (fuc), `0x409c24` INTR_UP enable.
- `0x409614` RED_SWITCH: 0x70 = POWER_{ROP,GPC,MAIN}, 0x700 = ENABLE_{ROP,GPC,MAIN}
  (`fuc/macros.fuc:64-72`).

### 3.2 Commands implemented by the INTERNAL hub fuc (`fuc/hub.fuc:218-306`)
Only these exist. Any other command makes the fuc raise E_BAD_COMMAND (scratch[5] =
`cmd<<16 | 1`, INTR_UP_SET bit 0) **and never sets scratch[0] bit 31**.

| cmd | data | action |
|---|---|---|
| 0x0001 | `0x80000000 \| (inst_phys >> 12)` | `ctx_chan`: set current channel without transferring context. Runs `ctx_4160s`, then `ctx_load` (§4.4), waits DONE_UNK12, runs MEM_CMD 5, then `ctx_4160c`. Sets scratch[0] bit 31 when done. Used only for golden generation. |
| 0x0002 | – | Save the current channel's context (`ctx_xfer` save). Sets scratch[0] bit 31. Not used by nouveau host code. |
| (0x4001) | – | Internal: queued by the fuc's own CHSW interrupt. Not a host command. |

Host issue pattern used by nouveau (`ctxgf100.c:1506-1512`):
```
wr32(0x409840, 0x80000000)          // clear scratch[0] bit31
wr32(0x409500, data)
wr32(0x409504, cmd)
poll 2 s: rd32(0x409800) & 0x80000000
```

### 3.3 External-firmware command set (NOT available with the internal fuc)
These are listed only so they are not misused. They require NVIDIA's `fuc409c`/`fuc409d`
blobs (`gr->firmware == true`).

| cmd | data | function / poll |
|---|---|---|
| 0x03 | inst | bind_pointer (`gf100.c:833-850`). Clear 0x409800 bits 0x30. Poll bit 0x10 ok, 0x20 err. |
| 0x09 | inst | wfi_golden_save (`gf100.c:814-831`). Clear bits 0x3. Poll bit 0 ok, bit 1 err. |
| 0x10 | – | ctx image size (`gf100.c:956-970`). 0x409800=0, 0x409500=0. Poll until 0x409800 != 0; that value is the size. |
| 0x16 | – | zcull image size (`gf100.c:940-954`) |
| 0x21 | timeout | set watchdog, no poll (`gf100.c:972-980`). nouveau uses 0x7fffffff. |
| 0x25 | – | pm image size (`gf100.c:924-938`) |
| 0x30 | – | reglist image size (`gf100.c:886-900`). Data=1. |
| 0x31 | 0x409810 = inst | set reglist bind instance (`gf100.c:869-884`) |
| 0x32 | 0x409810 = addr>>8 | set reglist VA (`gf100.c:852-867`) |
| 0x38 / 0x39 | – | stop / start ctxsw (`gf100.c:750-798`). Pattern: 0x409804=~0, 0x409800=0, 0x409500=~0, 0x409504=cmd. Poll 0x409804 for ==1 ok, ==2 err. Only called by the GP100 VMM path (`subdev/mmu/vmmgp100.c:520-528`). Not needed on GF100. |
| 0x04 | – | halt pipeline (only if firmware, `gf100.c:800-812`) |

---------------------------------------------------------------------------------------

## 4. Golden context generation and per-channel context

### 4.1 When it runs
`gf100_gr_chan_new()` (`gf100.c:376-482`) runs when the first GR object is created on a
channel:
1. Map pagepool, bundle_cb and attrib_cb into the channel VM with 4 KiB pages
   (`nvkm_vmm_get(vmm, 12, size)`).
   - pagepool and bundle use `priv=1` (PTE bit 1, `subdev/mmu/vmmgf100.c:315`).
     attrib_cb is mapped **non-priv** on pre-GP100 (`gf100.c:394-426`).
   - In our single linear VM, the addresses are just the VA of these VRAM buffers. Using
     non-priv PTEs for all three should be fine, because priv only restricts access.
     **UNVERIFIED.**
2. If `gr->data == NULL`, run `gf100_grctx_generate(gr, chan, fifoch->inst)` under the
   FECS mutex (`gf100.c:440-450`). At that point `chan->mmio == NULL`, so every
   `gf100_grctx_patch_wr32` performed during generation becomes a **direct register
   write** (`ctxgf100.c:994-1004`).
3. Allocate the per-channel mmio list and fill it (§4.5).

The golden image only needs any instance block that has a valid page directory
(0x200-0x20c) for the VM that contains the buffers. PFIFO scheduling is not involved:
the host drives FECS directly. Do it once at init, before any GR channel runs.

### 4.2 `gf100_grctx_generate` (ctxgf100.c:1435-1558)
1. `0x404170 = 0x00000012` (FE_PWR_MODE_FORCE_ON). Poll 2 s until `!(0x404170 & 0x10)`.
2. Call `gf100_gr_fecs_reset` (`gf100.c:2466-2476`). Despite the name, this is a
   RED_SWITCH power toggle, not a falcon reset:
   1. `0x409614 = 0x00000070`
   2. delay 10 µs
   3. `mask(0x409614, 0x700, 0x700)`
   4. delay 10 µs
   5. `rd32(0x409614)`
3. `0x404170 = 0x00000010` (FE_PWR_MODE_AUTO). Poll 2 s until `!(0x404170 & 0x10)`.
4. `0x40802c = 0x00000001` (init SCC RAM).
5. Allocate the context buffer: `CB_RESERVED (0x80000) + gr->size`, **zero-filled**
   (`nvkm_memory_new(..., zero=true)`), mapped into the channel VM (`ctxgf100.c:1472-1484`).
   - The context image starts at `VA + 0x80000`. The 0x80000-byte prefix is never
     referenced in this code path and is a legacy reservation.
   - Zeroing matters: the fuc reads `chan_mmio_count` from header +0x00, which must be 0
     for the golden image.
   - Alignment: at least 256 bytes, since all context pointers are passed >>8. Prefer
     4 KiB.
6. Instance block (`ctxgf100.c:1487-1490`):
   - `inst[0x210] = lower32(ctx_va) | 4`
   - `inst[0x214] = upper32(ctx_va)`
7. Make the channel current (internal fw, `ctxgf100.c:1505-1513`):
   - `0x409840 = 0x80000000`
   - `0x409500 = 0x80000000 | (inst_phys >> 12)`
   - `0x409504 = 0x00000001`
   - Poll 2 s for `0x409800 & 0x80000000`. nouveau ignores a timeout here.
8. `grctx->main(chan)`, i.e. `gf100_grctx_generate_main` (§4.3).
9. Unload, which saves the golden image (`ctxgf100.c:1517-1529`):
   - `mask(0x409b04, 0x80000000, 0)`. This clears CHAN_NEXT valid.
   - `0x409000 = 0x00000100`. This fakes a CHSW interrupt.
   - Poll 2 s until `!(rd32(0x409b00) & 0x80000000)`. On timeout, fail with -EBUSY.
   - In the fuc, CHAN_ADDR is valid and NEXT is invalid, so the `chsw_prev_no_next`
     branch runs. It saves the context, then writes CHAN_ADDR = NEXT (invalid)
     (`fuc/hub.fuc:254-262`).
10. Copy `gr->size` bytes from the context (VA+0x80000) into host memory as the golden
    image (`ctxgf100.c:1538-1547`).
11. Clear `inst[0x210] = inst[0x214] = 0` and free the temporary buffer
    (`ctxgf100.c:1549-1557`).

### 4.3 `gf100_grctx_generate_main` (ctxgf100.c:1341-1431): exact order for 0xC0
1. `wr32(0x260, 0)`.
2. mmio: `gf100_grctx_pack_hub`, then `gf100_grctx_pack_gpc_0`, then
   **`gf100_grctx_pack_zcull`**, then `gf100_grctx_pack_gpc_1`, then
   `gf100_grctx_pack_tpc`. `ppc` is NULL and is skipped (`ctxgf100.c:1351-1357`).
   - hub = main_0, fe_0, pri_0, memfmt_0, ds_0, pd_0, rstr2d_0, scc_0, be_0
     (`ctxgf100.c:755-767`)
   - gpc_0 = gpc_unk_0, prop_0, gpc_unk_1, setup_0, zcull_0 (`ctxgf100.c:853-861`)
   - zcull = zcullr_0 (`ctxgf100.c:900-904`)
   - gpc_1 = crstr_0, gpm_0, gcc_0 (`ctxgf100.c:863-869`)
   - tpc = pe_0, tex_0, wwdx_0, mpc_0, l1c_0, tpccs_0, sm_0 (`ctxgf100.c:978-988`)
3. `gf100_gr_wait_idle()`.
4. `idle_timeout = rd32(0x404154)`, then `0x404154 = 0` (via nvkm_mask, which returns
   the old value) (`ctxgf100.c:1369`).
5. The following are direct writes, because `chan->mmio` is still NULL:
   - pagepool (`ctxgf100.c:1022-1029`):
     - `0x40800c = pp_va>>8`, `0x408010 = 0x80000000`
     - `0x419004 = pp_va>>8`, `0x419008 = 0`
     - The pagepool size is not encoded on GF100.
   - bundle (`ctxgf100.c:1013-1020`), with size 0x1800, so `size>>8 = 0x18`:
     - `0x408004 = cb_va>>8`, `0x408008 = 0x80000018`
     - `0x418808 = cb_va>>8`, `0x41880c = 0x80000018`
   - attrib_cb (`ctxgf100.c:1052-1057`). The VA must be 4 KiB aligned:
     - `0x418810 = 0x80000000 | (ab_va>>12)`
     - `0x419848 = 0x10000000 | (ab_va>>12)`
   - attrib (`ctxgf100.c:1031-1050`):
     - `0x405830 = 0x218 << 16 = 0x02180000`
     - Then, **in gpc-major order** (gpc outer, tpc inner; not SM order):
       `TPC_UNIT(g,t,0x520) = 0x02180000 | bo`, with bo starting at 0 and
       `bo += 0x324` per TPC.
   - `unkn()` is empty.
6. `gf100_grctx_generate_floorsweep` (`ctxgf100.c:1302-1339`):
   1. For `sm = 0..sm_nr-1`, with `(g,t) = sm[sm]`:
      - sm_id (`ctxgf100.c:1292-1300`): `TPC_UNIT(g,t,0x698) = sm`,
        `TPC_UNIT(g,t,0x4e8) = sm`, `GPC_UNIT(g,0x0c10 + t*4) = sm`,
        `TPC_UNIT(g,t,0x088) = sm`.
      - tpc_nr (`ctxgf100.c:1284-1290`): `GPC_UNIT(g,0x0c08) = tpc_nr[g]`,
        `GPC_UNIT(g,0x0c8c) = tpc_nr[g]`. This is repeated for each SM; the repetition
        is harmless.
   2. num_tpc_per_gpc, DS first then PD (`gf100.c:2169-2184`):
      `for i in 0..3: d = OR over j<8 (gpc = 8i+j < gpc_nr) of tpc_nr[gpc] << 4j`.
      Write `0x405870 + 4i = d` (DS) for all 4 i. Then write `0x406028 + 4i = d` (PD)
      for all 4 i.
   3. r4060a8 (`ctxgf100.c:1072-1090`):
      ```
      gpcmax = (u8)rd32(0x022430)
      tpcmax = (u8)(rd32(0x022434) * gpcmax)
      for i in 0..ceil(tpcmax/4)-1:
          d = Σ_j<4 ((sm < sm_nr) ? sm[sm++].gpc : 0x1f) << 8j
          wr32(0x4060a8 + 4i, d)
      ```
      The meaning of 0x22430 / 0x22434 is **UNVERIFIED**: presumably maximum GPCs and
      maximum TPCs per GPC (fuse/topology). Read them; do not hard-code.
   4. rop_mapping (`ctxgf100.c:1092-1136`):
      ```
      data[0..5] = 0; for i in 0..31: data[i/6] |= (tile[i] & 7) << ((i%6)*5)
      shift = 0; ntpcv = (u8)tpc_total; while !(ntpcv & 0x10): ntpcv <<= 1; shift++
      d20 = ntpcv<<16 | shift<<21 | ((1<<5) % ntpcv) << 24
      d21 = Σ_{i=1..6} ((1<<(i+5)) % ntpcv) << ((i-1)*5)
      0x418bb8 = tpc_total<<8 | screen_tile_row_offset;  0x418b08+4i = data[i]   (i 0..5)
      0x419bd0 = tpc_total<<8 | screen_tile_row_offset | d20;  0x419be4 = d21
      0x419b00+4i = data[i]
      0x4078bc = tpc_total<<8 | screen_tile_row_offset;  0x40780c+4i = data[i]
      ```
   5. alpha_beta_tables (`ctxgf100.c:1147-1282`):
      - For i in 0..31: `atarget = gf100_grctx_alpha_beta_map[tpc_total][i]`.
      - The table has rows only for tpc_total ∈ {1,2,4,7,8,11,14,15,16}. Otherwise
        nouveau warns and uses `max(tpc_total*i/32, 1)`.
      - Distribute atarget round-robin over GPCs: `abits[g]++` while
        `abits[g] < tpc_nr[g]`.
      - `amask |= ((1<<abits[g])-1) << 8g`
      - `bmask |= ((1<<(tpc_nr[g]-abits[g]))-1) << abits[g] << 8g`
      - `wr32(0x406800 + i*0x20, amask)`, `wr32(0x406c00 + i*0x20, bmask)`
   6. max_ways_evict (`ctxgf100.c:1138-1145`): if `rd32(0x121c74) == 1` (FBP count),
      `mask(0x17e91c, 0x001f0000, 0x00090000)`. GTX 480 has more than one FBP, so this
      is normally a no-op.
7. `gf100_gr_wait_idle()`.
8. icmd `gf100_grctx_pack_icmd` (pack type 0, `ctxgf100.c:273-277`). It contains GO_IDLE
   (0x1e100) waits.
9. `0x404154 = idle_timeout` (restore).
10. mthd `gf100_grctx_pack_mthd` (`ctxgf100.c:628-635`): 9097_0 with class 0x9097,
    902d_0 with 0x902d, 9039_0 with 0x9039, 90c0_0 with 0x90c0.
11. `wr32(0x260, 1)`.
12. r419cb8: `mask(0x419cb8, 0x00007c00, 0)` (`ctxgf100.c:1006-1011`).
13. `gf100_gr_wait_idle()`.

### 4.4 How FECS finds and uses the context (internal fuc, `fuc/hub.fuc:467-523`, `555-592`)

**`ctx_load(chan = 0x80000000 | inst>>12)`:**
1. Wait DONE bit 12 to clear. Write `0x409a24 = 0`.
2. `CHAN_NEXT = MEM_CHAN = chan`. MEM_CMD 7 (LOAD_CHAN). Then `CHAN_ADDR = chan`.
3. Read the instance block **from VRAM** (`MEM_TARGET = 0x80000000 | AS_VRAM(2)`), with
   base = `((chan & ~bit31) << 4) + 2` in 256-byte units. That is inst+0x200; the read
   is 16 bytes at +0x10, i.e. **inst+0x210**.
   - The instance block must be in VRAM and 4 KiB aligned.
4. `ctx_current = (word[0x214] << 24) | (word[0x210] >> 8)`. This is the context VA in
   256-byte units. The low 8 bits of 0x210, including the `|4`, are ignored by the fuc.
5. Read the first 256 bytes of the context through the **channel VM** (`AS_VM(1)`) into
   `chan_data`.

**Context header** (first 256 bytes, reserved for the fuc, `fuc/hub.fuc:134`):
- `+0x00 chan_mmio_count`: number of (addr,data) pairs.
- `+0x04 chan_mmio_address`: VA>>8 of the mmio list.

**`ctx_mmio_exec`**, run on context **load** when count != 0 (`fuc/hub.fuc:686-690`):
1. Set MEM_BASE = list VA>>8 (target stays VM).
2. Fetch 256 bytes at a time and `nv_wr32(addr, data)` for each pair.
3. Then zero count and write the 256-byte header back, so the list runs only once per
   channel.

### 4.5 Per-channel context from the golden image
1. Allocate the per-channel mmio list (`gf100.c:452-468`): 0x1000 bytes, align 0x100,
   mapped into the channel VM (priv). Capacity is 512 pairs. 0xC0 needs
   `4 + 4 + 2 + 1 + tpc_total` pairs.
2. Fill it with `gf100_grctx_patch_wr32` pairs (addr, data), in this order
   (`gf100.c:471-480`):
   - pagepool (4 pairs)
   - bundle (4 pairs)
   - attrib_cb (2 pairs)
   - attrib (`1 + tpc_total` pairs)
   - The values are identical to §4.3 step 5, using this channel's VAs.
3. Context object (`gf100_gr_chan_bind`, `gf100.c:319-352`):
   1. Allocate `gr->size` bytes (VRAM). nouveau passes align 0; use at least 256 bytes,
      preferably 4 KiB.
   2. Copy the golden image.
   3. Then write `ctx[0x00] = mmio_nr/2` (pair count) and
      `ctx[0x04] = mmio_list_va >> 8`. Internal fw only; the ext-fw layout differs
      (0x10/0x14/0x18…).
4. Map it into the channel VM with 4 KiB pages (`engine/fifo/gf100.c:189-197`). Write
   instance block `0x210 = lower32(va) | 4` and `0x214 = upper32(va)`
   (`engine/fifo/gf100.c:160-187`).

---------------------------------------------------------------------------------------

## 5. Channel instance block and per-channel state

- `inst+0x210` = `lower32(gr_ctx_va) | 4`. `inst+0x214` = `upper32(gr_ctx_va)`
  (`engine/fifo/gf100.c:168,178-186`). The meaning of bit 2 (4) is **UNVERIFIED**;
  nouveau always sets it, and the fuc ignores bits 7:0.
- `inst+0x200/0x204` = page directory address | target (0 = VRAM). `inst+0x208/0x20c` =
  VM limit − 1 (`subdev/mmu/vmmgf100.c:342-363`). FECS needs this, because it accesses
  the context and the mmio list through the channel VM.
- RAMFC fields (`engine/fifo/gf100.c:85-109`) belong to the FIFO spec. GR engine id is 0
  (`engine/fifo/gf100.c:916`).
- Objects: Fermi GR has no hardware object/RAMHT setup. `gf100_gr_object_new` only
  creates a software object (`gf100.c:281-296`). nouveau's object handle equals the
  class number, and it submits `SET_OBJECT` (method 0x0000) with that handle
  (`drm/nouveau/nouveau_bo.c:1046-1051`, `nouveau_bo9039.c:96`).
  - So user push buffers issue method 0x0000 = class id (0x902d / 0x9039 / 0x9097 /
    0x90c0) on a subchannel.
- No other per-channel register writes are needed. The defaults for each class come
  from the golden context (mthd packs), and the buffer addresses come from the mmio list
  replayed by FECS on first load.

---------------------------------------------------------------------------------------

## 6. Interrupts, traps and debug

Top level: PMC `0x100` bit 12. Enable per unit with `0x640 |= 0x1000`. Master enable
`0x140 = 1`.

`gf100_gr_intr` (`gf100.c:1606-1697`):
1. Read the following:
   - `inst = rd32(0x409b00) & 0x0fffffff` (<<12 = instance address)
   - `stat = rd32(0x400100)`
   - `addr = rd32(0x400704)`: `mthd = addr & 0x3ffc`, `subc = (addr>>16) & 7`
   - `data = rd32(0x400708)`
   - `code = rd32(0x400110)`
   - `class = rd32(0x404200 + subc*4)`. Pre-GK104 reads this for every subc.
2. Handle each status bit:

   | bit | name | action |
   |---|---|---|
   | 0x00000001 | NOTIFY | ack only |
   | 0x00000010 | ILLEGAL_MTHD | Try the SW method (§7). Otherwise log ch/subc/class/mthd/data. Ack. |
   | 0x00000020 | ILLEGAL_CLASS | log, ack |
   | 0x00100000 | DATA_ERROR | log `code` (names: `nv50_data_error_names`, `engine/gr/nv50.c:164+`), ack |
   | 0x00200000 | TRAP | run `gf100_gr_trap_intr`, then ack |
   | 0x00080000 | FECS / ctxctl | run `gf100_gr_ctxctl_isr`, then ack |
   | other | – | log and ack |

   Ack = write the bit to `0x400100`.
3. **Always finish with `0x400500 = 0x00010001`** (`gf100.c:1694`). This re-enables
   PGRAPH FIFO access. That PGRAPH disables it on error is **UNVERIFIED**, but nouveau
   writes it unconditionally on every interrupt.

`gf100_gr_trap_intr` (`gf100.c:1409-1533`) works on `trap = rd32(0x400108)`. For each
unit, log, write `0xc0000000` to the unit status register, then write the bit to
`0x400108`.

| trap bit | unit | status register | notes |
|---|---|---|---|
| 0x01 | DISPATCH | `0x404000` | bits: 1 INJECTED_BUNDLE_ERROR, 2 CLASS_SUBCH_MISMATCH, 4 SUBCHSW_DURING_NOTIFY |
| 0x02 | M2MF | `0x404600` | 1 PUSH_TOO_MUCH_DATA, 2 PUSH_NOT_ENOUGH_DATA |
| 0x08 | CCACHE | `0x408030` | |
| 0x10 | SHADER | `0x405840` | sph = bits 23:0, stage = bits 29:24 |
| 0x40 | UNK6 | `0x40601c` | 1 TEMP_TOO_SMALL |
| 0x80 | MACRO | `0x404490` | pc `0x404494 & 0x7ff` (valid if bit 28), op `0x40449c` |
| 0x100 | SKED | `0x407020` | ack with `0x40000000`. GK104 naming; may never fire on GF100. **UNVERIFIED.** |
| 0x01000000 | GPC | `0x400118` | per-GPC mask; see below. Ack each GPC bit in 0x400118, then 0x01000000 in 0x400108. |
| 0x02000000 | ROP | `ROP_UNIT(r,0x070)` (Z), `ROP_UNIT(r,0x144)` (C) | for `r < rop_nr`: log both, write 0xc0000000 to each |
| other | – | – | log "UNHANDLED", write to 0x400108 |

GPC trap detail (`gf100.c:1361-1407`): `stat = GPC_UNIT(g,0x2c90)`.

| bit | unit | handling |
|---|---|---|
| 0x1 | PROP | `GPC_UNIT(g,0x420) & 0x3fffffff`; x/y in 0x434, format `(0x438>>8)&0x3f`, storage type `0x43c&0xff`. Ack 0x420 = 0xc0000000. |
| 0x2 | ZCULL | `0x900`, ack 0xc0000000 |
| 0x4 | CCACHE | `0x1028`, ack 0xc0000000 |
| 0x8 | ESETUP | `0x824`, ack 0xc0000000 |
| `0x10000<<t` | TPC t | handle the TPC (below), then write the mask to `GPC_UNIT(g,0x2c90)` |

TPC trap detail (`gf100.c:1316-1359`): `stat = TPC_UNIT(g,t,0x508)`.

| bit | unit | handling |
|---|---|---|
| 0x01 | TEX | `0x224`, ack 0xc0000000 |
| 0x02 | MP | `gf100_gr_trap_mp` (`gf100.c:1295-1314`): warp error `0x648` (low 16 bits, enum `gf100_mp_warp_error`), global error `0x650` (`gf100_mp_global_error`). Ack `0x648 = 0`, `0x650 = gerr`. |
| 0x04 | POLY | `0x084`, ack 0xc0000000 |
| 0x08 | L1C | `0x48c`, ack 0xc0000000 |
| 0x10 | MPC | `0x430`, ack 0xc0000000 |

`gf100_gr_ctxctl_isr` (`gf100.c:1566-1604`). Internal fw. `stat = rd32(0x409c18)`.

| bit | meaning | handling |
|---|---|---|
| 0x1 | fuc error | `code = 0x409814`. If `E_BAD_FWMTHD(3)`: class `0x409808`, addr `0x40980c` (subc = bits 18:16, mthd = `&0x3ffc`), data `0x409810`. Otherwise "ucode error". Ack `0x409c20 = 1`. |
| 0x80000 | FECS watchdog timeout | dump debug, ack |
| other | – | dump debug, ack `0x409c20 = stat` |

Debug dump `gf100_gr_ctxctl_debug` (`gf100.c:1535-1564`):
- For FECS (base 0x409000) and each GPCCS (base `0x502000 + g*0x8000`,
  g < `rd32(0x409604) & 0xffff`), print `base+0x400` and `base+0x800..0x81c`.
- `+0x800..0x81c` are the CC_SCRATCH registers: trace in [7], error in [5].

Minimum to avoid silent hangs:
- Enable everything as in §1.5 steps 9-21.
- Handle bits 0x10, 0x20, 0x100000, 0x200000 and 0x80000 as above.
- Always write `0x400500 = 0x00010001` at the end.
- On a ctxsw timeout, dump scratch[5..7] for FECS and every GPCCS.

---------------------------------------------------------------------------------------

## 7. Classes and software methods on 0xC0

- Classes (`gf100.c:2552-2558`, `include/nvif/class.h:53,56,186,264`):

  | class | name |
  |---|---|
  | 0x902D | FERMI_TWOD_A |
  | 0x9039 | FERMI_MEMORY_TO_MEMORY_FORMAT_A |
  | 0x9097 | FERMI_A |
  | 0x90C0 | FERMI_COMPUTE_A |

  0x9197/0x9297/0x91C0 are **not** valid on 0xC0. FERMI_B first appears in gf108.c;
  FERMI_C and COMPUTE_B in gf110/gf117/gf119.
- The golden context's mthd packs set the default state for each class
  (`gf100_grctx_init_9097_0`, `_902d_0`, `_9039_0`, `_90c0_0`, `ctxgf100.c:279-635`).
- SW method handled in the ILLEGAL_MTHD path (`gf100.c:250-275`): for classes with low
  byte 0x97 or 0xC0, method **0x1528** (SET_SHADER_EXCEPTIONS) with data != 0 writes
  `0x419e44 = 0x419e4c = 0xffffffff`; with data == 0 it writes `0` to both. These are
  the TPC-broadcast forms of per-TPC regs 0x644 / 0x64c.
- FERMI_A ZBC "methods" are host ioctls, not GPU methods (`gf100.c:160-248`). They add
  ZBC table entries through the same `0x405804..0x405824` and LTC `0x17ea44..0x17ea58`
  writes as §1.5 step 22. Slot search: reuse an entry with the same format and ds.
  Otherwise take the first free slot in 1..15. nouveau warns if l2 mismatches.
- No other class-specific host setup exists in nouveau for 0xC0.

---------------------------------------------------------------------------------------

## 8. Differences between 0xC0 and other GF10x / GF119 (do NOT apply to 0xC0)

| item | 0xC0 (GF100) | others |
|---|---|---|
| mmio pack | `gf100_gr_pack_mmio` incl. static `gf100_gr_init_sm_0` | gf104 uses `gf104_gr_pack_mmio` (ds_0/tex_0/sm_0 from gf104). gf108, gf110, gf117 and gf119 each have their own pack. |
| `init_r405a14` | none | gf108: `0x405a14 = 0x80000000` (`gf108.c:106-110`) |
| `init_zcull` | gf100 version | gf117: `gf117_gr_init_zcull` |
| ppc | `ppc_nr = 0`, no PPC list | gf117: `ppc_nr = 1` (PPC regs `0x500c30`; the GPC fuc has an UNK list) |
| grctx tpc pack | `gf100_grctx_pack_tpc` | gf104: `gf104_grctx_pack_tpc`. gf108/gf119: own hub/gpc/tpc/icmd/mthd packs. gf110: own gpc_0/icmd/mthd. |
| alpha CB | `alpha_nr_max = 0`, so attrib_cb = 0x6480 × tpc_total | gf108 and gf119: alpha_nr_max = alpha_nr = 0x324/0x218 and `gf108_grctx_generate_attrib` (different patch layout) |
| unkn | empty | gf108 and gf119: `gf108_grctx_generate_unkn` |
| fuc | `gf100_grhub/grgpc` | gf117: `gf117_gr_fecs/gpccs_ucode` |
| classes | 902d/9039/9097/90c0 | +9197 (gf108+), +9297/91c0 (gf110+) |
| 0x405b00 / gpc_tpc_nr | not written | GK104+ only (`ctxgk104.c:918`) |

`max_ways_evict` (0x121c74 == 1) and `r4060a8` are shared by all GF10x, but their
results depend on per-board fuse and FBP registers.

---------------------------------------------------------------------------------------

## 9. Worked example (computed by replicating nouveau's code)

**HYPOTHETICAL** configuration: 4 GPCs, `tpc_nr = {4,4,4,3}`, tpc_total = 15,
tpc_max = 4, `0x22430 = 4`, `0x22434 = 4`. A real GTX 480 may disable a TPC in any GPC,
so always compute these values from the registers.

**Derived values**
- screen_tile_row_offset = 6
- tile[0..14] = 0 1 2 3 0 1 2 3 0 1 2 3 0 1 2
- SM order: (0,0) (1,0) (2,0) (3,0) (0,1) (1,1) (2,1) (3,1) (0,2) (1,2) (2,2) (3,2)
  (0,3) (1,3) (2,3)

**num_tpc_per_gpc**
- `0x405870 = 0x406028 = 0x00003444`. The next three registers (DS and PD) are 0.

**r4060a8**
- `0x4060a8 = 0x4060ac = 0x4060b0 = 0x03020100`
- `0x4060b4 = 0x1f020100`

**rop_mapping**
- `0x418bb8 = 0x4078bc = 0x00000f06`
- data[0..5] = `0x02018820 0x06208062 0x0e738820 0x0e739ce7 0x0e739ce7 0x000000e7`,
  written to 0x418b08+, 0x419b00+ and 0x40780c+
- `0x419bd0 = 0x023e0f06`, `0x419be4 = 0x10414104`

**zcull**
- `0x418980 = 0x11110000`, `0x418984 = 0x03332222`, `0x418988 = 0x41898c = 0`
- GPC0-2: `0x914 = 0x604`. GPC3: `0x914 = 0x603`.
- All GPCs: `0x910 = 0x0004000f`, `0x918 = 0x00088889`
- `0x419bd4 = 0x00088889`

**attrib**
- attrib_cb_size = 0x5E380
- `TPC_UNIT(g,t,0x520) = 0x02180000 + 0x324*k` for k = 0..14 in gpc-major order:
  0x504520, 0x504d20, 0x505520, 0x505d20, 0x50c520, …

**alpha/beta (first rows)**
- i=0: `0x406800 = 0x00000001`, `0x406c00 = 0x070f0f0e`
- i=2: `0x406840 = 0x00000101`, `0x406c40 = 0x070f0e0e`

---------------------------------------------------------------------------------------

## 10. Open questions / UNVERIFIED items

1. Meaning of `0x000260` (`nvkm_mc_unk260`). nouveau toggles it to 0 around falcon
   uploads and context generation.
2. Meaning of bit 2 (`|4`) in `inst+0x210`. Set it as nouveau does.
3. Whether PGRAPH clears `0x400500` on errors. nouveau re-writes 0x00010001 after every
   interrupt anyway.
4. `0x22430` / `0x22434` semantics (presumed maximum GPC count and maximum TPCs per GPC)
   used by r4060a8.
5. Whether the `oneinit_tiles` overrun past `tpc_total` (writing extra entries) has any
   hardware effect. It only affects `rop_mapping` values for i ≥ tpc_total.
6. Whether pagepool and bundle must be mapped with the priv PTE bit when one shared VM is
   used. nouveau uses priv for those and non-priv for attrib_cb.
7. The 0x80000-byte `CB_RESERVED` prefix before the golden image appears unused by
   hardware in this path.
8. Falcon DMEM headroom for the appended lists versus the stack: check against
   `0x409108` / `0x41a108` at runtime.
9. Host-side ENTRY register `0x409104` is not written by nouveau; the reset value 0 is
   assumed.
