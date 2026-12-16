# AMD GCN (gfx6-8) driver notes

The `amd-gcn` driver covers Southern Islands, Sea Islands and Volcanic Islands (gfx6-8).
Mesa (radeonsi, ACO) and the register JSONs serve as the hardware reference. No code is
copied from them. The compute path is host-tested only, in `tmp/gcn-test`: the PM4 ring is
emulated and the results are compared with `gpu::sw`. It has not been tested on GCN hardware.

## Shader compiler

- **Component-wise ALU destinations:** each component is written in place unless a component
  evaluated after it reads the same register. Components are evaluated after the other components
  that read their register. Only cycles (swaps, rotations) go through a temp, one per cycle.

## Compute

- **User SGPRs:** s[0:1] texture table (including the scratch V#), s[2:3] constant buffer
  table, s[4:5] storage buffer V# table (32 x 16 bytes), s[6:7] workgroup counts address.
- **System SGPRs:** TGID X/Y/Z in s8-s10, then the scratch wave offset in s11.
- **Local ids:** in v0-v2. TIDIG_COMP_CNT is set to the last dimension that is needed.
- **Storage buffers:**
  - num_records is the size rounded down to a multiple of 4.
  - Unaligned lanes are moved out of range, so the hardware bound check drops them.
  - Atomics use GLC. Their result is masked by the same bound check, done in the shader.
- **Shared memory (LDS):**
  - LDS_SIZE is shared_bytes rounded up to the LDS granule.
  - ds_* ops run with EXEC limited to lanes that are aligned and within shared_bytes.
  - Limit: 32 KiB on SI, 64 KiB on CIK/VI.
- **VGPR limit:** all waves of a workgroup must fit on one CU, so each wave gets
  (256 / ceil(waves / 4)) & ~3 VGPRs. Live values above that spill to scratch.
- **Indirect dispatch:**
  - An internal compute shader copies the group counts. If any count is above kMaxGroups,
    it writes all three as 0.
  - Then PFP_SYNC_ME, SET_BASE and DISPATCH_INDIRECT read the copied counts.
- **After every dispatch:** CS_PARTIAL_FLUSH, then L2 write-back and invalidate.
- **Storage images:**
  - Accessed as typed buffers, not through MIMG. s[8:9] points to a table of up to 16 entries, one
    per image the shader declares. Each entry holds a format V# of the bound level and its geometry:
    width, height, layers or slices, pitch, slice size, log2 of the texel size, and whether atomics
    are allowed. buffer_load/store_format_xyzw and buffer_atomic_* use the byte offset
    (x << shift) + y * pitch + z * slice.
  - EXEC is limited to lanes whose coordinates are inside the level; loads of other lanes return 0.
    Atomics only work on R32 integer texels.
  - Linear textures are addressed as gpu::sw does. The driver's colour chains are addressed through
    gcn_tex_level, and buffer images directly.
  - The texture unit's linear modes need a 256-byte base and are not used for single-level tight
    pitches.
  - Format conversion is done by the hardware. Formats without a typed buffer equivalent in R, G, B, A
    order (BGRA, sRGB, 565 and similar) are refused as "storage image format". Texels not aligned
    to their component size are refused as "storage image alignment".

## Textures

- **Anisotropy:** Sampler::max_aniso maps as radeonsi does:
  - MAX_ANISO_RATIO = log2 of 1x..16x, ANISO_THRESHOLD ratio / 2, ANISO_BIAS ratio;
  - PERF_MIP ratio + 6;
  - ANISO_POINT / ANISO_BILINEAR filters;
  - ANISO_OVERRIDE on GFX8.
  PipeCaps::max_aniso is 16.
- **Vertex textures (kPipeFeatVsTexture):** the VS texture table is at s[4:5]. The VS samples at
  LOD 0 (IMAGE_SAMPLE_LZ); max_vs_units is kPipeMaxUnits.
- **Rectangles:** 2D T#s sampled with MIMG UNRM. Unnormalized samplers set FORCE_UNNORMALIZED in
  the S#.
- **Formats:** R, RG and RGBA with 8-, 16- and 32-bit UNORM / SNORM / UINT / SINT / FLOAT
  components (no 8-bit float). Also the packed 16-bit formats, R10G10B10A2 UNORM / UINT, R11G11B10
  float (10_11_11), RGB9E5 (5_9_9_9), RGBA8 / BGRA8 sRGB, and BC1-3 (also sRGB) and BC4-5 (UNORM /
  SNORM). The R32 / R16 / R8 UINT entries also serve the raw plane views of internal depth copies.
  96-bit texels are not sampled; draws using them are refused as "texture format".
- **Views:** view targets and layer ranges go into the T# (BASE_ARRAY / LAST_ARRAY), so the driver
  sets pipe_tex_views. Without it gpu-srv would run such draws, and those with unnormalized
  samplers, in software.
- **Depth/stencil formats:** Z16, Z24S8 (Z_24 and STENCIL_8 planes), Z32F, and Z32FS8 (Z_32_FLOAT
  and STENCIL_8 planes, kPipeFeatDepthFloat).
  - Depth textures sample the depth plane. Linear packed Z32FS8 texels sample as the depth word
    of 32_32.
  - Readback and uploads go through detile and blit draws. Z32FS8 detiles one plane per draw into
    the packed 8-byte texel.
- **Block-compressed layout:** elements are 4x4 blocks. Linear rows and chains count blocks, and the
  T# PITCH is in texels. Chains pow2-pad level sizes in texels first, as addrlib does.
- **Texel buffers (kBuffer):** the unit's T# slot holds a V#: stride = element bytes, NUM_RECORDS =
  elements, BUF formats, view swizzle. TXF is BUFFER_LOAD_FORMAT_XYZW with IDXEN, so indices past
  NUM_RECORDS read 0. TXS returns NUM_RECORDS. max_texel_buffer is 2^27.
- **Blits:** all sampled formats draw.
  - Integer words pass through raw into integer targets. Integer and non-integer formats do not mix
    ("blit between integer and other formats").
  - sRGB decodes in the T# and encodes in the CB. Unscaled copies within one sRGB format use UNORM
    views on both sides, so the words are kept.
- **Integer gathers:** GFX6-8 gather integer texels from a footprint half a texel up and to the right.
  The coordinates move back by -0.5 / size of the base level (from the T#), or by -0.5 for rectangles
  and unnormalized samplers (FORCE_UNNORMALIZED, read from the S# in the shader).
  - Cube maps of 8_8_8_8 texels gather as USCALED / SSCALED instead. The T# is patched in the shader
    and the floats are converted back.
  - This follows ACO's tg4_integer_workarounds. With it, max_gather_comps is 4.
- **LOD queries:** IMAGE_GET_LOD in fragment shaders, on the coordinates sampling uses.
- **Compute shaders:** their textures are checked as draws check theirs (target, format, layout).

## Vertex attributes and format capabilities

- **Vertex formats:** every vertex format but sRGB fetches with a buffer DATA_FORMAT /
  NUM_FORMAT pair: 1, 2 or 4 components of 8, 16 or 32 bits (3 only of 32 bits), UNORM, SNORM,
  USCALED, SSCALED, UINT, SINT and FLOAT (not of 8 bits). BGRA swaps through DST_SEL.
- **Instance divisors:** the vertex table holds per location {enabled, m, s1, s2} after the
  16 V#s. The VS fetches base_instance + INSTANCE_ID / divisor, computed as
  (t + ((n - t) >> s1)) >> s2 with t = mulhi(m, n) (Granlund-Montgomery, exact for 32-bit),
  else VERTEX_ID. There are no VS variants: every attribute pays a few VALU instructions.
- **NUM_RECORDS:** bytes on GFX8. On GFX6-7 it counts whole vertices of STRIDE, as radeonsi
  sets it.
- **pipe_fmt_caps:** derived from the maps draws use:
  - Render: CB formats and the DB's depth formats.
  - Blend: CB formats but integer ones.
  - Filter: sampled formats but integer ones.
  - TexBuffer: texel buffer formats.
  - Vertex: the vertex formats above.
  - No Multisample yet.

## Stream output

Legacy streamout of GFX6-8 as radeonsi does it (si_state_streamout.c, ac_nir_emit_legacy_streamout).
- **VS variant:** a vertex shader drawn with kPipeSetStreamOut gets a variant compiled for the captured
  outputs and buffer strides (GcnSoKey), cached with it like the FS variants.
  - SPI_SHADER_PGM_RSRC2_VS sets SO_EN and SO_BASEn_EN. The system SGPRs streamout config, write
    index and one buffer offset per buffer follow the 7 user SGPRs, then the scratch wave offset.
  - Lanes below the vertex count (config bits 16-22, from mbcnt) store each captured component with
    BUFFER_STORE_DWORD GLC at (write index + lane) * stride + buffer offset * 4 + declared offset.
    Other lanes get an offset past NUM_RECORDS, so their stores are dropped. Buffers stay below
    2 GiB for that.
  - The buffer V#s follow the divisor entries in the vertex table (kGcnVtxSoOff), NUM_RECORDS = size.
- **Around each draw:**
  - Before: flush (CP_STRMOUT_CNTL = 0, SO_VGTSTREAMOUT_FLUSH, WAIT_REG_MEM on OFFSET_UPDATE_DONE),
    then VGT_STRMOUT_CONFIG STREAMOUT_0_EN, BUFFER_CONFIG, BUFFER_SIZE and VTX_STRIDE in dwords.
  - STRMOUT_BUFFER_UPDATE starts each buffer at 0 from the packet or, when appending, from memory.
  - After: flush, STRMOUT_BUFFER_UPDATE stores BUFFER_FILLED_SIZE, then BUFFER_SIZE and the config
    go back to 0.
- **Write positions:** one query slot per buffer range, keyed by its start.
  - A non-appending draw reuses the slot of an overlapping range, and others overlapping it return
    after an EOP fence. Freed memory forgets its ranges.
  - GL appends only for draws with a GS (pause / resume without one sends the moved range, not
    append), so without a GS every draw is a new range: the least recently drawn beyond 64 go after
    a fence, and appending to them is refused.
  - Refused by name: "stream output appended to nothing" when no draw wrote the range on the GPU
    (as intel does it), and "stream output buffers overlapping".
- **Primitives:** the VGT writes points, lines and triangles (strips and fans decompose). Line loops,
  quads, quad strips and polygons are refused as "stream output primitive". "stream output buffer"
  n: unaligned or 2 GiB and more.
- **kPipeRsDiscard:** DX_RASTERIZATION_KILL in PA_CL_CLIP_CNTL.
- **Caps:** kPipeFeatStreamOut, max_xfb_components 64.

## Multisampling (planned)

- **Shader side:** done. TXF on k2DMS / k2DMSArray is IMAGE_LOAD with the sample index after x,
  y (and the layer), which addresses the samples directly without FMASK (radeonsi's no-FMASK
  path). Other sampling ops on these targets are refused.
- **Surfaces:** must be 2D (macro) tiled on GFX6-8 (radeonsi si_choose_tiling, addrlib: no
  linear or 1D MSAA on real hardware). Today the driver has only LINEAR_ALIGNED / GENERAL and
  1D_TILED_THIN1 (GB_TILE_MODE 0, 8, 9).
- **Plan, waiting for a GCN board to test on:**
  - Per-ASIC GB_TILE_MODE (SI) and GB_MACROTILE_MODE (CIK+) entries: PIPE_CONFIG, TILE_SPLIT,
    bank width / height, number of banks, macro tile aspect. Values from amdgpu's golden tiling
    tables (gfx_v6/v7/v8 tiling_mode_table_init, Linux sources via t2 dl linux), selected by
    device ID as gcn_raster_config does.
  - Pitch, height and base aligned to the macro tile.
  - CB: NUM_SAMPLES / NUM_FRAGMENTS, COMPRESSION off (no FMASK). DB_Z_INFO NUM_SAMPLES.
  - PA_SC_AA_CONFIG, DB_EQAA, sample locations (PipeCaps::sample_pos), PA_SC_AA_MASK and
    DB_ALPHA_TO_MASK.
  - 2D_MSAA T#s with LAST_LEVEL = log2(samples).
  - Resolves and copies through pipe_blit_region with TXF draws.
  - Caps: sample_counts and kPipeFeatTexMs.

## Queries

- **Samples passed:** each interval takes a 512-byte VRAM slot. ZPASS_DONE events write every
  RB's 64-bit count (bit 63 = valid) at begin and at end, in 16 bytes per RB. Up to 16 RBs
  (GFX6-8).
  - Slots start zeroed. RBs that do not exist never set the valid bits and add nothing.
  - An EOP fence with a sequence number completes the slot.
  - DB_COUNT_CONTROL counts exactly (PERFECT_ZPASS_COUNTS, ZPASS_ENABLE from CIK) only for
    draws with State::count_samples. Other draws, and the static init, disable counting
    (ZPASS_INCREMENT_DISABLE on SI).
- **Fences:** an EOP fence into a slot.
- **Primitives generated / written:** SAMPLE_STREAMOUTSTATS (EVENT_INDEX 3) writes stream 0's
  {storage needed, written} with bit 63 set at begin and 16 bytes further at end. Draws with
  State::count_prims and no stream output enable STREAMOUT_0_EN without buffers, as radeonsi does
  for generated queries.
- **Slots:** come from 4 KiB pages of vram_take.
  - Slots of destroyed queries return once their fence passes.
  - hw_vram_reclaim gives back the pages once no slot is in use.
- **Open:**
  - Time elapsed and timestamps stay on gpu-srv's CPU clock. EOP timestamps need the
    reference clock (xclk), which comes from the ATOM FirmwareInfo table, not parsed yet.


## Rasterization

- **Primitives:** points, lines, line strips and loops, triangles, strips, fans, quads, quad
  strips and polygons are VGT primitive types. Polygons take their flat colour from the first
  vertex; the others from the last (PROVOKING_VTX_LAST) unless kPipeRsFlatFirst.
- **Point and line sizes:** PA_SU_POINT_SIZE and PA_SU_LINE_CNTL hold half sizes in 12.4 fixed
  point, up to 2048 pixels (radeonsi's limit).
  - Per-vertex sizes are used only with kPipeRsProgPointSize (USE_VTX_POINT_SIZE), clamped to
    [1, 2048] by PA_SU_POINT_MINMAX.
  - Without per-vertex sizes, MINMAX forces the state's size.
- **Line stipple:** PA_SC_LINE_STIPPLE, reset per line of a list and per packet of strips and
  loops. It needs SWITCH_ON_EOP (and WD_SWITCH_ON_EOP from CIK) in IA_MULTI_VGT_PARAM.
- **Point sprites:** kPointCoord inputs are PT_SPRITE_TEX parameters. SPI_INTERP_CONTROL_0
  replaces them by (s, t, 0, 1), with PNT_SPRITE_TOP_1 for kPipeRsPointSpriteLowerLeft.
- **Flat shading:** kPipeRsFlatShade sets FLAT_SHADE on the unqualified colour inputs, as
  radeonsi does (FLAT_SHADE_ENA is always on).
- **Two-sided colours:** an FS variant (kGcnFsTwoSide) interpolates the back colour as the
  parameter after each colour input and selects it where FRONT_FACE is 0. The VS exports
  kBackColor outputs. Without one, SPI_PS_INPUT_CNTL routes the front colour.
- **Colour clamp:** an FS variant clamps the outputs of float and normalized targets other than
  UNORM to [0, 1] (v_max / v_min, NaN to 0). The CB clamps UNORM targets itself.
- **FragCoord:** x and z come from the SPI as given. y = POS_Y * s5 + s4, where the PS user
  SGPRs s4 and s5 hold the pipe::coord_rows offset and scale (kPipeRsFragCoordLowerLeft,
  coord_row). w = 1 / POS_W, since POS_W_FLOAT holds clip w (as in radeonsi's frag_coord_w_rcp).
- **Polygon stipple:** an FS variant, one per filled face (kGcnFsStippleFront / Back), reads
  bit x % 32 of row y % 32 from a stipple V# after the scratch V# in the FS texture table.
  The rows are stored bit-reversed and in target row order; with kPipeRsFragCoordLowerLeft
  they count from the bottom of the target. Stippled pixels leave only the live mask, so
  they stay helper lanes for derivatives until export.
- **Refused, named:**
  - "smooth points";
  - "smooth lines".

## Render targets and colour exports

- **CB formats:** R, RG and RGBA with 8-, 16- and 32-bit UNORM / SNORM / UINT / SINT / FLOAT
  components (no 8-bit float). Also RGBA8 / BGRA8 sRGB (NUMBER_SRGB), the packed 16-bit formats,
  R10G10B10A2 UNORM / UINT, and R11G11B10F (COLOR_10_11_11). 96-bit formats are refused as
  "colour target format".
- **CB_COLOR_INFO:**
  - BLEND_CLAMP for normalized formats; BLEND_BYPASS (and no blending) for integer formats.
  - ROUND_MODE truncates everything except normalized formats.
- **Export formats:** each target's SPI_SHADER_COL_FORMAT is chosen to carry all the components the
  CB stores and blends, including alpha (the blend-with-alpha choice of ac_choose_spi_color_formats):
  - FP16_ABGR, or UINT16 / SINT16_ABGR, for components of up to 16 bits;
  - 32_AR for one 16-bit normalized or 32-bit component;
  - 32_ABGR for RG / RGBA 16-bit normalized and 32-bit formats.
  - CB_SHADER_MASK follows the export. Targets without an export are left out of CB_TARGET_MASK.
- **Fragment shader variants:** the code for other export formats, and for the gl_FragColor broadcast
  to several targets (color0_all), is compiled on first use. The source is the serialized module kept
  with the shader, and the variants are cached with it (radeonsi's spi_shader_col_format key).
  Written MRTs with no bound target get no export. The internal clear and blit shaders use the same
  variants.
- **Dual-source blending (kPipeFeatDualSrc):** as radeonsi does it.
  - An FS variant exports the second colour (Sem::kColor1) to MRT1 in target 0's export format and
    drops any further colours.
  - CB_BLEND0 takes the SRC1 factors (15..18), and CB_BLEND1_CONTROL has ENABLE only.
  - MIN and MAX ignore their factors, so SRC1 factors under them become ONE, which needs no second
    colour.
  - CB_TARGET_MASK is 0 when the FS exports neither colour, which radeonsi does to avoid a hang.
  - Stoney (RB+) also sets DISABLE_DUAL_QUAD and SX_MRT0/1_BLEND_OPT 0.
  - Refused by name: "dual-source blending without a second colour", "... with several targets"
    and "... on target" n.
- **Integer clears:** use the colour words as sent.
- **Caps:** kPipeFeatSrgb and kPipeFeatFmtWide are set, so GL and VK offer sRGB, SNORM, 16-bit,
  packed float and integer formats.

## Open items for big-endian hosts

- `driver.cc`: the SMU TOC struct is copied to VRAM as raw native-order words.
- `gcn_hw_upload_tex16`: 16-bit texels are written in native byte order.
- `gpu::sw` (the comparison reference): reads CPU constant buffers in native byte order and
  storage buffers as little-endian. The GPU reads both as little-endian.
