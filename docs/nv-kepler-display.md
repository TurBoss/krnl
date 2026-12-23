# NVIDIA GF119+ (Kepler GK104-GK208) display: EVO core channel, TMDS/CRT/DP modesetting, flips, cursor

Scope: `gpu/drivers/nv-common/disp_gf119.{h,cc}` (core display), `disp_gf119_dp.cc` (DisplayPort link training and
supervisor link parameters), `dpaux.{h,cc}` (AUX channel), the GF119 DDC buses in `ddc.cc` and the DP VBIOS tables in
`bios.cc`, used by `nv-kepler/driver.cc` (`kDispGk104` core class 0x917d for GK104/GK106/GK107, `kDispGk110` 0x927d
for GK110/GK110B/GK208/GK208B). The code is written for the whole GF119 display family; only Kepler hooks it up.
The display is optional: on failure the adopted VBIOS framebuffer stays as it is and `hw_info` says why.

Sources, in this order: NVIDIA's `open-gpu-doc` (class headers `classes/display/cl917d.h`, `cl927d.h`, `cl917a.h`,
`gk104-disable-underflow-reporting`, DCB 4.x and BIT specifications), envytools `rnndb` (`display/g80_pdisplay.xml`,
`io/pnvio.xml`), then nouveau as guidance (`N/` = `drivers/gpu/drm/nouveau/`). **UNVERIFIED** marks what only nouveau
or this code establishes; check it on the hardware.

## 1. Engine init (`N/nvkm/engine/disp/gf119.c gf119_disp_init`, `nvkm_disp_init`)

| Step | Registers |
|---|---|
| counts | heads `0x612004 & 0xf` limited by `0x022448`, DAC mask `(0x612004 >> 4) & 0xf`, SOR mask `(0x612004 >> 8) & 0xff` |
| capability mirrors | heads `0x616104/108/10c + h*0x800 -> 0x6101b4/b8/bc + h*0x800`; DAC `0x61a000 + i*0x800 -> 0x6101c0 + i*0x800`; SOR `0x61c000 + i*0x800 -> 0x6301c4 + i*0x800` (**UNVERIFIED**: the 0x63 address is nouveau's, 0x6101c4 would fit the pattern) |
| VBIOS hand-over | if `0x6100ac & 0x100`: write `0x100`, clear `0x6194e8` bit0, wait bit1 clear |
| instance, interrupts | `0x610010 = inst >> 8 \| 9`, `0x610090 = 0`, `0x6100a0 = 0` (channel error enables, then bit chid per channel), `0x6100b0 = 0x307` |
| underflow reporting | `0x616308 + h*0x800`: ENABLE (bit0) off, UNDERFLOWED (bit4, write 1 clears), MODE (bit8) repeat (open-gpu-doc) |
| OR power | DAC `0x61a004`: wait bit31, mask `0xc0000055 -> 0x80000000`, wait; SOR `0x61c004`: wait, mask `0x80000001` set, wait, wait `0x61c030` bit28 clear |

Instance memory: 64 KiB, VRAM beyond BAR1 if there is any (reached through PRAMIN). RAMHT at 0, 0x1000 bytes, 512
entries, hash = XOR of 9-bit handle chunks `^ chid << 5`, linear probing; entry `handle`, `chid << 27 | offset << 9 | 1`
(`N/nvkm/core/ramht.c`, `gf119_disp_dmac_bind`). Context DMAs, 24 bytes (`N/nvkm/engine/dma/usergf119.c`):
`kind << 20 | page << 6 | 9` (VRAM), start >> 8, limit >> 8, 0, 0, 0; page 1 = small pages.

| Handle | Object | Kind / page |
|---|---|---|
| `0xf0000000` | notifier (4 KiB) | 0, small |
| `0xf0000001` | all VRAM, cursor images | 0, small |
| `0xf0000002` | all VRAM, pitch scanout | 0, big (**UNVERIFIED**: page size of pitch ISO surfaces) |
| `0xf0000003` | all VRAM, block-linear scanout | `0xfe`, big (matches the nv-kepler VM block-linear alias) |

## 2. Channels (`gf119_disp_core_init`, `gf119_disp_pioc_init`)

Core: control `0x610490`, `0x610494 = push >> 8 | 1` (VRAM), `0x610498 = 0x10000`, `0x61049c = 1`, set bit4, PUT
`0x640000 = 0`, `0x610490 = 0x01000013`, wait bit31 clear. Fini: clear bit4, clear bits 1:0, wait `0x1e0000` clear.
GET at `0x640004`. Push buffer 4 KiB, last 12 dwords unused; methods per `NV917D_DMA` (opcode 31:29, count 27:18,
offset 11:2), wrap with a JUMP to 0. After `SET_CONTEXT_DMA_NOTIFIER`, `GET_CAPABILITIES` is bracketed by
`SET_NOTIFIER_CONTROL` and the driver waits for `CORE_NOTIFIER_3_CAPABILITIES_4_DONE` (word 4). Updates that wait use
`COMPLETION_0_DONE` (word 0).

Cursor (PIO, chid 13 + head): control `0x610490 + chid*0x10 = 1`, wait `& 0x30000 == 0x10000`; user area
`0x640000 + chid*0x1000`: `FREE` 0x08 (>= 4), `SET_CURSOR_HOT_SPOT_POINTS_OUT(0)` 0x84 (`x & 0xffff | y << 16` of the
top-left corner), `UPDATE` 0x80 (no core interlock). The image is 64x64 A8R8G8B8 in two alternating VRAM buffers.

State mirrors: armed `0x640000 + method`, assembly `0x660000 + method`. SOR protocol `(ctrl >> 8) & 0xf`: 0 LVDS, 1/2
TMDS A/B, 5 dual TMDS, 8/9 DP A/B; owner mask bits 3:0.

## 3. Core methods (cl917d.h; cl927d.h only adds colour space fields)

OR: `DAC_SET_CONTROL(i)` = head mask (RGB_CRT); `SOR_SET_CONTROL(i)` = head mask | protocol << 8; other ORs left on
the head are detached with their head bit cleared in the same update. TMDS protocol as nouveau: link A ->
`SINGLE_TMDS_A`, or `DUAL_TMDS` at >= 165 MHz on a dual-link DCB entry without HDMI; link B -> `SINGLE_TMDS_B`;
DP link A/B -> `DP_A`/`DP_B`.

Head (stride 0x300), core channel scanout without base channel: `CONTROL_OUTPUT_RESOURCE` (sync polarity bits 3/4,
`PIXEL_DEPTH` DEFAULT for TMDS/CRT, BPP_24_444 for DP), `CONTROL = 0x31ec6000 | (0x18 + h) << 25` (no lock, pins
INTERNAL_SCAN_LOCK_0 / INTERNAL_FLIP_LOCK_0, stereo INTERNAL_SCAN_LOCK(h); **UNVERIFIED**, nouveau's constant),
`PROCAMP = 1024 << 8` (RGB, SAT_COS 1024), `DITHER_CONTROL = 0`, `OVERLAY_USAGE_BOUNDS = BPP_16 << 8`,
`BASE_CHANNEL_USAGE_BOUNDS = 0`, cursor, `OFFSET`, `SIZE`, `STORAGE`, `PARAMS = A8R8G8B8 << 8`, `CONTEXT_DMAS_ISO`,
`VIEWPORT_POINT_IN = 0`, `OUTPUT_LUT_LO = 0`, `CONTEXT_DMA_LUT = 0`, `OVERSCAN_COLOR = 0`, raster (`RASTER_SIZE`,
`SYNC_END`, `BLANK_END`, `BLANK_START`, `VERT_BLANK2 = 1`, as `evo_raster()`), `PIXEL_CLOCK_FREQUENCY` and `_MAX` in Hz,
`PIXEL_CLOCK_CONFIGURATION = CLK_CUSTOM`, scaler taps 0, viewport sizes = mode size.

`STORAGE`: pitch layout `PITCH = bytes >> 8 | MEMORY_LAYOUT_PITCH`; block-linear (the default for flips from
gpu-srv's tiled surfaces) `PITCH = bytes / 64` (GOB columns) and `BLOCK_HEIGHT` 0-5 with the `0xfe` ISO context DMA.

## 4. Supervisor (`gf119_disp_super`, `nv50_disp_super_*`), polled

`0x610088` bit20 -> `0x6100ac` bits 0-2 (write back to clear). Per head `mask = 0x6101d4 + h*0x800`.

1. heads with `mask & 0x1000`: IED OffInt1 script of the OR armed on the head.
2. `0x1000`: OffInt2; `0x10000`: VPLL of the head to the assembly pixel clock (`pll_prog_gf100` with VBIOS limits);
   `0x1000`: OnInt2 (ocfg flags 1 for dual link), RG clock divider `0x612200 + h*0x800` bits 3:0 = 0, DP blanking
   symbols and watermark (below), SOR clock `0x612300 + s*0x800`: TMDS link speed `0x0a << 18`, divider bits
   `0x707 = dual ? 0x101 : 0`; DAC `0x612280 + d*0x800` mask `0x07070707` = 0.
3. `0x1000`: OnInt3.

Then all head masks 0 and `0x6101d0 = 0x80000000`. IED match mask `(0x100 << head) | ffs(link) << 6 | 1 << or`.
**UNVERIFIED**: which state changes raise `0x1000`/`0x10000`; the host test models "OR, raster or clock changed" and
"clock changed". Channel errors: `0x61009c` (chid), status `0x6101f0 + chid*12` (counted, cleared with `0x90000000`).

## 5. DisplayPort (`N/nvkm/engine/disp/dp.c`, `gf119.c`, `g94.c`; `N/nvkm/subdev/i2c/auxg94.c`)

AUX channel (envytools AUXCH `0xe4c0 + ch*0x50`): pad `0xe500 + share*0x50` mask `0xc003 -> 2`, `+0x0c` bit0 clear;
request `CTRL` bits 21:20 = 1, wait bits 25:24 = 1 (**UNVERIFIED**, undocumented "unksel" bits); data out `+0x00..0c`,
in `+0x10..1c`, address `+0x20`, `CTRL` `+0x24` (len-1 3:0, address-only bit8, command 15:12, pending bit16, reset
bit31), status `+0x28` (count 4:0, timeout bit8, errors 11:9, AUX reply 17:16, I2C reply 19:18, sink present bit28).
GK110+: the DPCD poller `0xe4f8 + ch*0x50` bit16 is off during transfers. EDID through I2C-over-AUX (16-byte pieces,
MOT until the last piece).

Training: DPCD `SET_POWER` D0; lanes `min(DCB MxLM, DPCD 0x002)`, rate `min(DCB MxLR, DPCD 0x001)`; widest link at the
fastest rate that carries `clock * 3` kB/s, then fewer lanes. Per attempt: VBIOS EnableSpread/DisableSpread, then
BeforeLinkTraining, link rate script; SOR `0x612300` bits 22:18 = rate, `0x61c10c + l` lanes 20:16 and enhanced framing
bit14, TX lane power `0x61c130 + l` bits 3:0 (logical lanes 0-3 on TX lanes 2, 1, 0, 3), `0x61c034 + s` bit31 and
wait; sink `0x100/0x101`; clock recovery with TPS1 (`0x61c110 + s` = `0x01010101`, DPCD `0x102 = 1 | 0x20`), up to 5
tries per voltage, abort at maximum swing; channel equalization with TPS2 (TPS3 if the sink has it), up to 6 tries;
pattern off (`0x10101010`, scrambling on), AfterLinkTraining. Drive levels from the DP info table configuration for
(post cursor 2, swing, pre-emphasis): `0x61c118 + l` current, `0x61c120 + l` pre-emphasis, `0x61c13c + l` post cursor
per TX lane byte, `0x61c130 + l` bits 15:8 TX power-up. `l = s + 0x80` for link B. A lit DP SOR is detached in its own
update first, then its DisableLT script runs, then the link is trained and attached.
**UNVERIFIED**: TPG at `0x61c110 + s` for link B (envytools lists per-link TPG registers); the DP info table layout
(BIT 'd' is documented as a pointer only); no LTTPR handling and no post-training adjust requests.

Supervisor 2.2 for DP (no active symbol registers on GF119, TU size 64): `link = rate * 27000` kB/s,
`h = (hblanke + htotal - hblanks - 7) * link / khz - 3 * ef - 12 / lanes` -> `0x616620 + h*0x800` bits 15:0,
`v = (vblanks - vblanke - 25) * link / khz - (36 / lanes + 3) - 1` -> `0x616624` bits 23:0, watermark
`(100000 - r) * 64 * r / 100000^2 + 6` with `r = (khz * bpp / 8 / lanes) * 100000 / link` -> `0x616610` bits 5:0,
bit27 set.

## 6. DDC (GF119+)

PGPIO.I2C `0x00d014 + port*0x20` (10 ports): SCL out bit0, SDA out bit1, mode 3:2 = 1 (bit-bang), sensed SCL bit4,
SDA bit5 (envytools `pnvio.xml`). CCB 4.1 entries: port 4:0, AUX 9:5 (0x1f unused); a shared pad is switched to I2C
(`0xe500 + share*0x50` mask `0xc003 -> 0xc001`) around transfers.

## 7. Host test

`gpu/drivers/nv-common/test/disp_gf119/run.sh` (C++, UBSan with traps): every core and cursor method checked against
the class headers parsed at run time (fields and enum values, indexed methods), supervisor stages, IED script order,
PLL coefficients against the requested clock, RAMHT/context DMA layout and surface bounds, TMDS dual/single link, CRT,
clone detach, DP training through an AUX/DPCD sink model with per-lane adjust requests, flips (pitch and block-linear),
cursor, push buffer wrap, and the failure paths. The NV50/GF100 code keeps its own test (`tmp/nvdisp-test`).
