# AMD GCN (gfx6-8) driver notes

The `amd-gcn` driver covers Southern Islands, Sea Islands and Volcanic Islands (gfx6-8).
Mesa (radeonsi, ACO) and the register JSONs serve as the hardware reference. No code is
copied from them. The compute path is host-tested only, in `tmp/gcn-test`: the PM4 ring is
emulated and the results are compared with `gpu::sw`. The first dispatch on GCN hardware (Kabini,
2026-12-17, piglit clearbuffer-depth-cs-probe: 160x160 groups, a texelFetch of a depth texture and
an atomic counter) locked up the whole machine. The cause is not known yet.

## Shader compiler

- **Component-wise ALU destinations:** each component is written in place unless a component
  evaluated after it reads the same register. Components are evaluated after the other components
  that read their register. Only cycles (swaps, rotations) go through a temp, one per cycle.
- **VoteAny** (kPipeFeat2GroupVote): v_cmp of the operand, ANDed with EXEC, then each half of the mask
  compared against 0 by v_cmp and the two ORed, so every lane gets the same bool without SCC.
- **Helper input** (kPipeFeat2HelperInput): true in the lanes s_wqm adds to the starting pixels and
  in those the stipple drops (not in r_live at the start of the fragment shader).
- **Doubles** (kPipeFeat2Doubles, kPipeFeat2DoubleFma): each double of a source is copied into a VGPR
  pair. Neg and abs become VOP3 modifiers, and results are written back word by word.
  - Native: v_add/mul/fma/min/max_f64, the f64 compares, and the conversions to and from f32, i32
    and u32. On GFX7+ also v_floor/ceil/trunc/rndne_f64.
  - DMad and DFma both use v_fma_f64. It rounds once: Sea Islands ISA (Feb 2013) section 12.10 says "A
    single round is performed on the sum - the product of src0 and src1 is not truncated or rounded".
    The Kabini confirmed it bit for bit (tmp/hw-am/f64p, 2026-12-17).
  - gcn_native_doubles() lists the native set. lower_doubles() replaces the other ops before
    compiling: DDiv, DRcp, DSqrt and DRsq (v_rcp/v_rsq/v_sqrt_f64 are approximations), DFract
    (v_fract_f64 stops below 1.0), DSign, and the rounding ops on GFX6.
  - The DDiv/DRcp start value is v_rcp_f32 of the divisor's mantissa in [1, 2), rounded to f32: within
    1 ulp (Sea Islands ISA section 12.8, V_RCP_F32 "Reciprocal, < 1 ulp error") plus the rounding, below
    1.5 x 2^-23 relative. Denormal and huge divisors never reach it; zero or 0x7ff exponents take the
    special path, which flushes denormal divisors (GLSL 4.60 section 4.7.1 allows it). So Vulkan must
    never report shaderDenormPreserveFloat64 on amd-gcn with this lowering.
  - FLOAT_MODE keeps f64 denormals. Sat is the VOP3 clamp alone. Section 6.2.1 of the same manual
    says the clamp range is [-1.0, +1.0], but the Kabini clamps f64 results to [0, 1] and returns +0
    for -0 and NaN (DX10_CLAMP).
  - VALU ops on doubles read and write their pairs whole for liveness. Pairs never spill; the
    single registers around them do.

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
- **COMPUTE_TMPRING_SIZE** is written with every dispatch, as 0 without scratch.
- **SH_MEM_CONFIG, SH_MEM_BASES, SH_MEM_APE1_BASE/LIMIT** are per VMID, selected by
  SRBM_GFX_CNTL.VMID (bits 7:4). gcn_sh_mem_init writes all 16 as gfx_v7_0/gfx_v8_0_constants_init:
  ALIGNMENT_MODE UNALIGNED (bits 3:2 = 3), DEFAULT_MTYPE NC (VMID 0 on VI: UC), APE1_MTYPE UC,
  APE1_BASE 1 above APE1_LIMIT 0 (no APE1), BASES 0. Offsets and fields are from Linux's
  gfx_7_2_d.h / gfx_7_2_sh_mask.h; the CIK 3D register reference does not list these registers.
  Earlier bug: the driver wrote 0x1 (PTR32, not UNALIGNED) for one VMID only, 1 into APE1_LIMIT
  (0x8C30) instead of APE1_BASE, and 0 into 0x8C38, which is SQC_POLICY.
- **Debug setting compute 0:** caps drop kPipeFeatCompute and dispatches are refused ("compute
  switched off"). As with gfx_stores, set it before clients start. The Kabini boot script keeps it
  at 0 until compute has run there.
- **Storage images:**
  - Accessed as typed buffers, not through MIMG. s[8:9] points to a table of up to 16 entries, one
    per image the shader declares. Each entry holds a format V# of the bound level and its geometry:
    width, height, layers or slices, pitch, slice size, log2 of the texel size, and whether atomics
    are allowed. buffer_load/store_format_xyzw and buffer_atomic_* use the byte offset
    (x << shift) + y * pitch + z * slice.
  - EXEC is limited to lanes whose coordinates are inside the level; loads of other lanes return 0.
    Atomics only work on R32 integer texels; R32 float ones take exchanges (kPipeFeat2FloatExchange,
    image/buffer_atomic_swap moving the bits as radeonsi's float imageAtomicExchange).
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
- **Texture units:** 16 per stage (kGcnTexUnits, the Vulkan minimum). The texture table holds a T#
  and an S# per unit, then the scratch V#, the stipple V#, the addresses of the stage's storage
  buffer and image tables, and the stipple rows. Every V# stays below the 256-dword SMRD offset
  limit of SI and CIK.
- **Vertex textures (kPipeFeatVsTexture):** the VS texture table is at s[4:5]. The VS samples at
  LOD 0 (IMAGE_SAMPLE_LZ); max_vs_units is kPipeMaxUnits.
- **Colour targets:** up to 8 (CB_COLOR0..7). SPI_SHADER_COL_FORMAT and CB_SHADER_MASK give
  4 bits per target.
- **Graphics storage buffers and images:** VS, GS and FS use up to 16 storage buffers
  (max_gfx_storage_bufs, so GL places atomic counter buffers behind 8 blocks) and 16 images
  (max_gfx_images), with loads, stores, atomics and MemBar as in compute
  (kPipeFeat2FragmentStores, kPipeFeat2VertexStores). Both are descriptor lists as radeonsi's:
  the storage buffer table (a V# per binding up to the highest used) and the image table
  (GcnImgEntry per image, as compute's) are at the addresses the texture table holds after the
  stipple V#. max_storage_range is 2 GiB (32-bit offsets).
  - Fragment shaders store and do atomics only for live pixels: EXEC is narrowed to the exact
    mask without the helper lanes of s_wqm, as in ACO's exact mode.
  - DB_SHADER_CONTROL follows radeonsi's si_shader_ps table. Module::early_depth sets
    DEPTH_BEFORE_SHADER and EARLY_Z_THEN_LATE_Z, plus EXEC_ON_NOOP when the shader writes memory.
    A shader that writes memory without early tests gets LATE_Z and EXEC_ON_HIER_FAIL. All other
    shaders get EARLY_Z_THEN_LATE_Z.
  - A draw whose shaders declare stores (State::gfx_stores) ends with VS_PARTIAL_FLUSH,
    PS_PARTIAL_FLUSH and the L1/L2 sync of dispatches, so later commands see the data.
  - Debug setting gfx_stores 0 drops the two feature bits and max_gfx_images from the caps.
    Contexts read the caps when they are created, so set it before clients start.
- **Debug setting msaa 0:** caps offer sample count 1 only, with neither kPipeFeatTexMs nor sample
  shading, and format caps drop kFmtCapMultisample. GL and Vulkan then offer no multisampled
  visuals, renderbuffers or textures. Like gfx_stores, set it before clients start.
- **OpenGL version by setting:** CIK reaches OpenGL 4.5 with all settings on, and also with only
  upload_gpu, ring_write, fast_clear, hiz and tex_2d at 0. msaa 0 gives OpenGL 2.1, because GL 3.0
  needs MAX_SAMPLES of at least 4. msaa 1 with gfx_stores and tess at 0 gives 3.3. 4.5 needs all
  three. The Kabini-safe runs stay at 2.1 until multisampling is proven on the Kabini.
  tmp/piglit-host-gcn/glver.sh lists what stops a set of settings below 4.5.
- **Texture size:** 16384 texels per edge for 1D, 2D, cube and render targets. The T# stores
  width and height minus one in 14 bits. 3D textures go up to 2048.
- **Border colours:** S# BORDER_COLOR_TYPE TRANS_BLACK, OPAQUE_BLACK or OPAQUE_WHITE when the
  colour is one of those (or no wrap mode uses it), else REGISTER with BORDER_COLOR_PTR into the
  border table, as radeonsi does. The table has one entry per distinct colour and lives in video
  memory from vram_take. It doubles from 64 entries up to the hardware's 4096; old entries are
  copied and the old table is freed after an idle wait. Draws set TA_BC_BASE_ADDR(_HI) and
  dispatches TA_CS_BC_BASE_ADDR. Colours are compared as bits. For integer formats and stencil only
  all zero takes a preset: the manual gives the presets as floats, so OPAQUE_BLACK's alpha of 1 is not
  sure to read as integer 1, and 0x3f800000 must not become it either; the table holds the bits.
- **Rectangles:** 2D T#s sampled with MIMG UNRM. Unnormalized samplers set FORCE_UNNORMALIZED in
  the S#.
- **Formats:** R, RG and RGBA with 8-, 16- and 32-bit UNORM / SNORM / UINT / SINT / FLOAT
  components (no 8-bit float). Also the packed 16-bit formats, R10G10B10A2 UNORM / UINT, R11G11B10
  float (10_11_11), RGB9E5 (5_9_9_9), RGBA8 / BGRA8 sRGB, BC1-3 (also sRGB), BC4-5 (UNORM /
  SNORM), BC6H (IMG_DATA_FORMAT_BC6; UNORM for unsigned, SNORM for signed half floats, as radeonsi)
  and BC7 (also sRGB), so features2 has kPipeFeat2TexBptc. The R32 / R16 / R8 UINT entries also serve the raw plane views of internal depth copies.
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
  - **HTILE (HiZ, fast depth clears)**, as radeonsi does it on GFX6-8:
    - Who gets one: single-sampled depth gets an HTILE for level 0 only. GFX6-7 have no
      TC-compatible HTILE, so every compressed level would need its own decompress before sampling.
    - Layout (gcn_db_htile): placed after all levels at interleave x pipes. It is addrlib's shape
      without TC compatibility: a dword per 8x8 tile, over pitch and rows aligned to the cache shape
      of the depth tile mode's pipes. Each slice is aligned to 2 KiB x the pipes of GB_TILE_MODE0
      (addrlib's m_pipes), and mip chains pow2-pad the slices. tmp/private/addr compares it with
      addrlib on every chip table, interleave and NUM_PIPES.
    - First bind: the HTILE is filled with HTILE_Z/ZS_UNCOMPRESSED. Binds of level 0 set:
      - DB_Z_INFO: ALLOW_EXPCLEAR, TILE_SURFACE_ENABLE, ZRANGE_PRECISION (on unless the clear
        value is 0), and on VI DECOMPRESS_ON_N_ZPLANES 15;
      - DB_STENCIL_INFO: ALLOW_EXPCLEAR, or TILE_STENCIL_DISABLE without stencil;
      - DB_DEPTH_INFO ADDR5_SWIZZLE_MASK;
      - DB_HTILE_DATA_BASE at the layer's slice, DB_HTILE_SURFACE FULL_CACHE, DB_RENDER_OVERRIDE 0
        (HiZ and HiS not forced off), and DB_DEPTH_CLEAR / DB_STENCIL_CLEAR.
    - Fast clear: an unmasked clear of all of level 0 and all its layers (depth, plus stencil
      where present) flushes the DB with FLUSH_AND_INV_DB_META. It then fills the HTILE with
      HTILE_Z_CLEAR_REG or HTILE_ZS_CLEAR_REG by CP DMA and keeps the clear values. Other clears
      of such a level draw, so the DB keeps the HTILE current; they never fill the planes by DMA.
    - Decompress: before level 0 is sampled, stored to, read back, blitted from or DMA-copied
      after draws, it is decompressed in place. This is si_blit_decompress_zs_in_place: one
      rectangle per layer with no tests, DB_RENDER_CONTROL DEPTH_COMPRESS_DISABLE and
      STENCIL_COMPRESS_DISABLE. radeonsi sets no RESUMMARIZE_ENABLE for it.
    - A whole-surface DMA copy into a driver_zs drops that surface's HTILE, so its next bind
      starts uncompressed.
    - The debug setting hiz 0 leaves the HTILE out of new depth BOs. Existing ones keep theirs.
- **Block-compressed layout:** elements are 4x4 blocks. Linear rows and chains count blocks, and the
  T# PITCH is in texels. Chains pow2-pad level sizes in texels first, as addrlib does.
- **Colour chain tiling (col_tiled):** as radeonsi's si_choose_tiling. Chains are 2D_TILED_THIN1
  (tile index 14) over 16 texels each way and ARRAY_1D_TILED_THIN1 (13) below, a 2D chain starting
  at its base alignment in the BO. 3D, 1D and chains of at most 2 rows stay linear (LINEAR_ALIGNED).
  - The debug setting tex_2d 0 keeps new uncompressed chains linear and compressed ones 1D.
  - Levels are render targets: CB_COLOR_BASE at the level start, PITCH and SLICE in 8x8 tiles of
    the level, layers as SLICE_START..SLICE_MAX, the tile index in ATTRIB.
  - **Fast clears** (radeonsi on GFX6-8): chains over 512x512 texels with elements of at most 8
    bytes get a CMASK for level 0 after the chain (ac_compute_cmask: a nibble per 8x8 tile, pitch
    and rows padded to the pipes' cache lines, a slice per layer). An unmasked clear of all of level
    0 and all its layers flushes the CB with its metadata (FLUSH_AND_INV_CB_META), fills the CMASK
    with CLEAR_REG (0) by CP DMA and keeps the colour for CLEAR_WORD0/1. Draws to level 0 then set
    FAST_CLEAR. Before level 0 is sampled, stored to as an image, read, written by an upload or
    blitted from, the eliminate pass (a rectangle per layer with CB_ELIMINATE_FAST_CLEAR) writes the
    colour into the cleared tiles; afterwards FAST_CLEAR is off until the next fast clear, which
    writes all of the CMASK, so it never needs an initial value. The debug setting fast_clear 0
    first runs the eliminate pass of every pending fast clear, then leaves the CMASK out of new chains
    and stops fast clears.
  - Clears and blits of tiled levels draw. A source level is a 2D view of the chain (BASE_LEVEL,
    BASE_ARRAY). CP DMA and the CPU handle linear rows only.
  - Copies between a buffer in GPU memory and a level (pipe_tex_copy, kPipeCopyTexBuffer) run on the GPU
    from the buffer's address, with no staging and no wait: CP DMA for whole rows of linear levels at
    the level's pitch, else the upload and download shaders with the buffer as a linear T# (256-byte
    aligned, pitch in linear pitch steps). Other buffers go through gpu-srv's CPU copy.
  - Uploads write tiled levels with image_store (col_upload). Reads of tiled levels detile on the GPU
    (col_download): image loads through the level's T# into linear staging rows in the vertex pool,
    an idle wait, then one copy of the rows to the caller. The CPU detile stays as the fallback, and
    upload_gpu 0 makes both directions CPU copies.
  - Window colour buffers that are shown need the DISPLAY micro tile mode, not 13 or 14; they are
    not driver layouts yet.
- **Texel buffers (kBuffer):** the unit's T# slot holds a V#: stride = element bytes, NUM_RECORDS =
  elements, BUF formats, view swizzle. TXF is BUFFER_LOAD_FORMAT_XYZW with IDXEN, so indices past
  NUM_RECORDS read 0. TXS returns NUM_RECORDS. max_texel_buffer is 2^27.
- **Blits:** all sampled formats draw.
  - pipe_blit_region takes the single-sampled blits that pipe_blit's rectangles cannot express:
    - Scaled colour blits cut by the clip or the surface edges draw once over the clipped pixels,
      with the source coordinates of blit_span at their ends. So do unscaled ones whose source
      rectangle leaves the source (gpu-srv's exact rectangles need every source texel).
    - Depth/stencil between depth formats, or of one aspect, into the DB layout (GL's copies into
      depth textures) take the depth pass and the stencil bit passes of the multisampled copies.
  - Integer words pass through raw into integer targets. Integer and non-integer formats do not mix
    ("blit between integer and other formats").
  - sRGB decodes in the T# and encodes in the CB. Unscaled copies within one sRGB format use UNORM
    views on both sides, so the words are kept.
  - Unscaled copies of a format the CB does not write (RGB9E5) draw its bits as the uint format of
    its element size, like radeonsi's resource copies.
  - Linear targets need a pitch of a multiple of max(8, 64 / bpe) pixels for the CB (AddrLib's
    linear alignment). Other pitches, such as GL's readback rows 3 texels wide, draw into staging
    rows in the vertex pool, and CP DMA then copies those rows to the destination.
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
  - Multisample: render formats the texture unit also fetches, CIK / VI only.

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

## Geometry shaders

The legacy GFX6-8 geometry pipeline as radeonsi runs it (si_shader_gs_legacy, si_update_gs_ring_buffers,
si_generate_gs_copy_shader), with kPipeFeatGeometry: max_gs_vertices 256, max_gs_vec4s 256 (every output
counts as a vec4 of the GSVS stride), 32 inputs and 32 outputs.
- **Stages:** VGT_SHADER_STAGES_EN = ES_EN REAL, GS_EN, VS_EN COPY_SHADER.
  - The vertex shader runs as ES: a variant keyed by the GS per-vertex inputs (GcnSoKey::es) stores
    each matching output to ESGS slot k at k * 16 + c * 4, through a swizzled V# (ELEMENT_SIZE 4,
    INDEX_STRIDE 64, ADD_TID) at the es2gs offset, the SGPR after the 7 user ones.
  - The GS reads vertex v of slot k at (offset v + (k * 4 + c) * 64) * 4 from v0, v1, v3..v6; v2 is
    the primitive id, v7 the invocation id. Its user SGPRs: the ring table (ESGS read, GSVS write),
    constants and textures of stage 3; then gs2vs offset and the wave id.
  - EMIT stores every output component k at cnt * 4 + k * max_vertices * 4 through a swizzled GSVS V#
    (stride 4 * components * max_vertices, INDEX_STRIDE 16, 64 records) for lanes with cnt below
    max_vertices, then s_sendmsg GS EMIT with M0 = wave id. EndPrim sends CUT, the end GS_DONE.
    EMIT and CUT are branched around when EXEC is 0 (after a break, an untaken branch or with every
    lane past max_vertices): an s_sendmsg with EXEC 0 may lock up the SQ (LLVM's
    hasUnwantedEffectsWhenEXECEmpty). GS_DONE goes with the EXEC the wave started with. Before
    2026-12-17 82 of the recorded piglit GS pipelines sent EMIT with EXEC 0 (gs-conditional-emit and
    triangle-strip among them), which hung the Kabini with VGT and SPI busy and the ring idle.
  - A GS that reads no input still has an ESGS vertex of one vec4 (esgs_slots 1), never
    VGT_ESGS_RING_ITEMSIZE 0. After the EXEC fix (a02e74bc) the Kabini still hung in exactly such
    draws (gs-conditional-emit, primitive-id-out, vksuite geometry-rows: points in, nothing read from
    gl_in); the item size 0 is the suspected cause, not yet confirmed on hardware.
  - The copy shader is a VS reading input i component c at v0 * 4 + (i * 4 + c) * max_vertices * 64
    from the GSVS ring in its own vertex table. It is built from the GS outputs only (GcnGsInfo) and
    carries the stream output: its variants come from that list, not from a serialized module.
- **Vertex streams** (max_vertex_streams 4, as radeonsi si_shader_gs and ac_nir_create_gs_copy_shader):
  - Every stream the GS emits to holds all outputs. A GS lane's region of a stream is
    components * max_vertices dwords, and the streams follow one another (RING_OFFSET_n, GSVS_RING_ITEMSIZE
    the sum, GS_VERT_ITEMSIZE_n components of each stream used).
  - The GS table holds one GSVS V# per stream, at the stream's region of a wave. EMIT and CUT of stream n
    carry n in message bits 8-9, each stream with its own vertex count.
  - The copy shader takes the stream of its wave from streamout config bits 24-25 when it writes stream
    output. VGPR0 already points into that stream's region. Buffers of other streams store nothing, and
    waves of streams above 0 end without exports.
  - VGT_STRMOUT_CONFIG enables all four streams with RAST_STREAM 0, and VGT_STRMOUT_BUFFER_CONFIG the
    buffers of each stream. Primitive queries of stream n sample SAMPLE_STREAMOUTSTATS1..3.
  - A vertex shader that writes no position (in front of a GS that makes its own vertices) exports
    (0, 0, 0, 1).
- **VGT state:** GS_MODE SCENARIO_G with CUT_MODE by max_vertices and ES/GS_WRITE_OPTIMIZE;
  GS_PER_ES 128, ES_PER_GS 64, GS_PER_VS 2; ESGS_RING_ITEMSIZE slots * 4, GSVS_RING_ITEMSIZE and
  RING_OFFSET_1..3 components * max_vertices, GS_VERT_ITEMSIZE components, GS_MAX_VERT_OUT,
  GS_INSTANCE_CNT (ENABLE, invocations), GS_OUT_PRIM_TYPE. After the draw STAGES_EN, GS_MODE and
  INSTANCE_CNT go back to 0 for the other draws and the 2D path. GFX8 sets PARTIAL_VS_WAVE_ON.
- **Rings:** from vram_take, for 32 GS waves per shader engine (amdgpu's engine counts, 4 when the
  device is unknown): two waves of 64 lanes each, ESGS at least the VGT vertex reuse depth, aligned to
  256 per SE, at most 64 MiB per SE. Growing waits for the GPU; the next GS draw sends
  VS_PARTIAL_FLUSH, VGT_FLUSH and VGT_ESGS/GSVS_RING_SIZE (config on SI, uconfig later). Video memory
  pressure gives them back after the scratch ring.
- **Edge flags:** polygons drawn as lines or points, without a GS or tessellation, take a VS variant.
  It reads the vertex's byte through an R8 UINT V# at kGcnVtxEdgeOff (stride from the state), so
  vertices past the buffer read 0. It exports min(byte, 1) in the misc vector's y and sets
  USE_VTX_EDGE_FLAG (radeonsi).
- **Position exports** come packed: POS0, the misc vector (point size x, edge flag y, layer z) with
  VS_OUT_MISC_VEC_ENA and _SIDE_BUS_ENA, then the 8 distances with VS_OUT_CCDIST0/1_VEC_ENA.
  USE_VTX_RENDER_TARGET_INDX is set for layered targets only.
- **Clip and cull distances** (kPipeFeat2CullDistance): clip distance k sits in distance slot k,
  CLIP_DIST_ENA from the enabled planes. Cull distances are packed behind the written clip
  components (radeonsi's culldist_mask << num_clipdist), with CULL_DIST_ENA for each slot. Both
  also go out as parameters after the others while parameters are left, for fragment shaders that
  read them.
- **Layered targets:** the CB and DB take the layers from the base at the first one, CB_COLOR_VIEW and
  DB_DEPTH_VIEW SLICE_MAX the last, the slice stride from SLICE_TILE_MAX. Chain levels (cube faces, array
  layers, 3D slices) store their layers at that stride; linear surfaces must have it as layer stride
  ("layered colour target layout" n); depth needs the stencil plane at the depth pitch ("layered depth
  target layout"). Clears of layered targets draw one rectangle per layer.
- **Primitive id without a GS** (radeonsi vs_export_prim_id): an FS reading it gets a VS variant that
  copies VSPrimID (v2) into a flat parameter after the others, with VGT_PRIMITIVEID_EN, VGT_GS_MODE
  SCENARIO_A and VGPR_COMP_CNT 2 (3 with the instance id). How the VGT numbers quads, quad strips and
  polygons is not checked on hardware yet.
- **Refused by name:** "geometry output size" (a GS lane's vertices reach 16 KiB), "geometry input
  primitive", "geometry rings".

## Tessellation

The GFX6-8 tessellation pipeline as radeonsi runs it (si_shader_tess, ac_nir_lower_tess_io_to_mem,
ac_compute_num_tess_patches), with kPipeFeat2Tessellation: 32 patch vertices, level 64, 32 vec4s per
vertex, 30 per patch besides the levels, 1024 in all. The `tess` switch (`echo set tess 0 > /dev/fb0/ctl`)
takes the feature away from contexts created afterwards and refuses the draws. Tessellation has never
drawn a pixel on CIK hardware: on the Kabini (2026-12-17, tess 1) the draws were accepted but left the
target untouched (16in-1out, 1in-1out, barrier), and tes-clip-vertex-different-from-position hung the GPU
(GRBM VGT_BUSY, SPI_BUSY). The host emulator matches all tessellation pipelines, so the cause is in what it
does not model (rings, VGT and SPI setup). The switch stays 0 on the Kabini, and GL 4.0 and later on amd-gcn
depend on it.
- **Stages:** VGT_SHADER_STAGES_EN = LS_EN, HS_EN, DYNAMIC_HS and VS_EN DS, or ES_EN DS in front of a GS.
  - The vertex shader runs as LS: a variant keyed by the control shader's per-vertex inputs
    (GcnSoKey::ls) stores them to LDS at RelAutoIndex (v1) * stride + slot * 16, stride slots * 16 + 4.
    The instance id moves to v2 (VGPR_COMP_CNT 2).
  - The control shader runs as HS, a variant keyed by the evaluation shader's inputs and domain
    (GcnSoKey::tes_vtx, tes_patch). v0 is the patch id, v1 the patch in the workgroup (bits 0-7) and the
    invocation (bits 8-12). Its 12 user SGPRs: the ring table (offchip V#, TF V#), constants, textures,
    then the layout (input patch bytes, LDS output base, offchip attribute stride, patch base and stride,
    input vertices); then the offchip and TF offsets. Outputs it reads back and all patch outputs are
    also written to LDS after the inputs of all patches.
  - At its end, after a barrier, each invocation stores its vertex's outputs the TES reads to the offchip
    ring at slot * attribute stride + (patch * vertices + vertex) * 16. Invocation 0 stores the patch
    outputs from LDS at patch base + slot * patch stride + patch * 16, the dynamic control word
    0x80000000 (patch 0) and the factors at 4 + patch * factors * 4 of the TF ring: outer, then inner,
    isolines with the two outer levels swapped.
  - The evaluation shader runs in the VS (or ES) stage with u, v, the patch in the workgroup and the
    patch id in v0-v3 (VGPR_COMP_CNT 3 with the patch id), 10 user SGPRs (its table with the offchip V#,
    constants, textures, attribute stride, patch base, patch stride, output vertices) and the offchip
    offset (OC_LDS_EN) after the stream output SGPRs, or before an unused one and the es2gs offset.
- **Workgroups:** patches per HS workgroup 192 / max(input, output vertices), at most 127, at most 16
  on multi-SE parts without distributed tessellation, within the 32 KiB LDS and a workgroup's offchip
  buffer (each attribute aligned to 256), without a partly filled last wave; GFX6 one wave.
  VGT_LS_HS_CONFIG has them with the vertex counts, SET_CONTEXT_REG INDEX 2 from GFX7 on. LDS_SIZE of
  RSRC2_LS (512 byte granules, 256 on GFX6) is written twice on GFX7 but Hawaii. IA_MULTI_VGT_PARAM
  PRIMGROUP_SIZE is patches - 1, with SWITCH_ON_EOI and PARTIAL_ES_WAVE_ON for patch ids and
  PARTIAL_VS_WAVE_ON where radeonsi has it. IA_MULTI_VGT_PARAM is a context register on GFX6-8
  (amdgpu gfx_7/gfx_8 headers: mmIA_MULTI_VGT_PARAM 0xa2aa), written with SET_CONTEXT_REG INDEX 1 from
  GFX7 on as radeonsi does; the uconfig copy at 0x30960 exists from GFX9 only. Until 2026-12-17 CIK wrote
  it there, so the IA never saw a primitive group size, SWITCH_ON_EOP or the tessellation settings.
- **VGT_TF_PARAM:** the domain type, partitioning, topology (GL's counter-clockwise triangles as
  OUTPUT_TRIANGLE_CW, points in point mode), DISTRIBUTION_MODE on GFX8 parts of two or more SEs
  (DONUTS on Tonga, TRAPEZOIDS later). VGT_HOS_MAX_TESS_LEVEL 64, MIN 0.
- **Rings:** from vram_take, the offchip ring for 4 workgroups per CU (127 per SE from GFX7 but
  Carrizo and Stoney, 63 on GFX6) of 8K dwords (4K on Hawaii, with OFFCHIP_GRANULARITY), the TF ring
  3 KiB per CU behind it. The next tessellated draw sends VS_PARTIAL_FLUSH, VGT_FLUSH,
  VGT_TF_RING_SIZE, VGT_HS_OFFCHIP_PARAM (OFFCHIP_BUFFERING minus 1 on GFX8) and VGT_TF_MEMORY_BASE.
  Video memory pressure gives them back after the GS rings.
- **Refused by name:** "tessellation switched off", "tessellation shaders", "tessellation of" (other
  primitives than patches), "patches without tessellation", "tessellation layout" (patch vertices),
  "tessellation rings".
- The host test runs LS, HS and TES end to end on the GFX8 emulator for each domain and spacing with
  the driver's layout and compares the domain points of the stored factors with the sw tessellator.

## System memory BOs (GART)

- **Purpose:** gpu-srv's hw_sys_take/hw_sys_give place pipe BOs in system memory once VRAM is
  full. This matters most on APUs such as Kabini, whose VRAM carve-out is small. The pages come
  from the server (kShmCreate plus a kDmaAlloc pin per page) and are never mapped by clients.
  pipe_tex_vram is set: textures and targets that get neither VRAM nor GART pages fail at creation
  (GL_OUT_OF_MEMORY) instead of landing in server memory, which draws cannot use (gpu-srv bo_mem).
  bigbuf 640 on the Kabini (2026-12-17) showed GL_INVALID_OPERATION for every draw before.
- **VM context 0:** a flat page table with one 64-bit PTE per 4 KiB page: bus address |
  VALID | SYSTEM | SNOOPED | READABLE | WRITEABLE (0x67). The registers are those of gmc_v6/7/8:
  - MC_VM_MX_L1_TLB_CNTL: SYSTEM_ACCESS_MODE 3, so the system aperture (VRAM) stays physical.
  - VM_L2_CNTL/2/3, plus VM_L2_CNTL4 on VI.
  - PAGE_TABLE_START/END/BASE.
  - Range, valid, read and write faults go to a dummy system page.
  - Every PTE change is followed by an HDP flush and VM_INVALIDATE_REQUEST bit 0.
- **AGP aperture closed:** firmware leaves MC_VM_AGP_TOP = AGP_BOT = 0, which leaves MC addresses
  [0, 4 MiB) live and mapped to host physical memory 0..4 MiB. A null or small GPU address would
  then read or write host RAM. gcn_gart_init writes AGP_BASE 0, AGP_TOP 0, AGP_BOT 0x3FFFF (BOT above
  TOP disables the aperture, as gmc_v7_0_mc_program does without AGP; the fields are 18 bits in
  4 MiB units, gmc_7_1_sh_mask.h). Such accesses go to MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR. Firmware
  leaves that at the VRAM base, the scanout. gcn_mc_apertures points it at a 4 KiB page reserved
  in the VRAM tail (kMcDefaultPageRel), like amdgpu's mem_scratch. Both happen at GART init.
- **Placement:** the range starts at the first 2 MiB boundary past the FB location and the system
  aperture. Offsets are relative to the VRAM base, like
  VRAM offsets, so T#, V#, CB, DB and CP DMA addresses need no special case.
- **Size:** half the system RAM (gpu-srv's sys_limit), but at most 8 times the VRAM, so the PTEs
  take at most 1/64 of it. The table sits at the top of gpu-srv's VRAM and lowers vram_bytes.
- **CPU access:** gcn_mem_cpu() resolves both VRAM and system maps for buffer writes, colour chain
  rows, realigned linear textures and depth blit rows. CP DMA copies accept both kinds of memory.
- **Declined:** without an FB location, when the system aperture does not cover VRAM, or past
  the 40-bit MC address space. The reason is logged and no hooks are set.
- **Shared buffers (hw_sys_map/hw_sys_unmap):** the pages of a shared buffer of a client
  (docs/gpu-shared-memory.md) get entries in the same range, two for a CPU page of 8 KiB. gpu-srv
  owns and counts the pages, and the driver frees none of them. `sys_used` counts both kinds; the
  driver adds what hw_sys_take holds. `sys_reach` is the size of the GART. With hw_fence and
  hw_fence_passed (gcn_fence: an EOP fence after a cache flush, L2 written back) gpu-srv sets
  kDrmCapShmBuffer; ctl fences 0 drops them for shared buffers too. Draws and dispatches invalidate TC L1/L2 and K$ at their start. CP DMA from
  system pages invalidates L2 first (gcn_sys_read_sync). While a shared buffer is mapped, fence
  queries write the caches back before their EOP, so the program sees what the GPU wrote.
  **Not yet run on hardware:** the Kabini has to show it (shmbuf, xferbench vk) before libvk relies on it.
- **Earlier bug, now fixed:** when firmware left the system aperture at zero, the driver opened it
  in 256 KiB units (`>> 18`, the gfx9 format). It now uses 4 KiB units (`>> 12`).

## Address config and tile modes (CIK / VI)

- **GB_ADDR_CONFIG:** amdgpu's golden value of the chip (Hawaii 0x12011003, the other CIK
  0x12010001; VI per chip), with ROW_SIZE as amdgpu's gpu_init computes it:
  - APUs (Kaveri, Kabini, Mullins, Carrizo, Stoney): 2 KiB when one of the DIMM address maps in
    MC_FUS_DRAM0/1_BANK_ADDR_MAPPING is 11 (8 GiB), else 1 KiB.
  - Boards: 4 << NOOFCOLS of MC_ARB_RAMCFG KiB, at most 4 KiB.
  - Kabini used to get 0x02010000 (1 pipe, 1 KiB rows), which the PIPE_CONFIG P2 tables contradict.
- **GB_TILE_MODE0..31, GB_MACROTILE_MODE0..15:** amdgpu's tiling_mode_table_init values of the
  chip (gcn_tiling.cc: Bonaire, Hawaii, Kaveri / Kabini / Mullins, Topaz, Fiji, Tonga / Polaris 10,
  Polaris 11 / 12, Carrizo / Stoney), with the row-size TILE_SPLIT entries from ROW_SIZE. The index
  semantics are those addrlib and radeonsi assume: 1D depth 5 (kGcnDbTileModeIndex), LINEAR_ALIGNED 8,
  2D depth 0-4, 2D non-displayable colour 14. The one exception is index 9 (1D displayable in
  amdgpu's table), which the driver uses as LINEAR_GENERAL for tightly packed textures. Until this
  change the driver programmed only indices 0 (1D, DISPLAY micro tiling, which the texture unit
  applies when reading depth surfaces), 8 and 9, and left the rest unset.
- **DB_DEPTH_INFO:** ARRAY_MODE and PIPE_CONFIG of the tile mode (radeonsi on GFX7+); it was 0.
  SI keeps DB_Z_INFO / DB_STENCIL_INFO TILE_MODE_INDEX.
- These three changed together in one commit, so a regression in 1x rendering on hardware can be
  reverted alone.

## Multisampling (CIK / VI)

SI stays at 1 sample ("multisampling on SI") until the CIK path is verified. On the Kabini
(2026-12-17, msaa 1) full-coverage draws into 4x and 8x targets work: the clears, per-sample shading,
interpolateAt*, resolves. Draws that cover only some of a pixel's samples at 4x or 8x hang the GPU (GRBM
SPI_BUSY, SC_BUSY, DB_BUSY). Examples are a partial sample mask (arb_texture_multisample
sample-mask-execution), the per-sample multisampled blit (arb_sample_shading builtin-gl-sample-id 4) and a
per-sample stencil test (stencil-clear). A diagnostic boot with PA_SC_AA_MASK forced full did not hang.
Neither DEPTH_BEFORE_SHADER, the AA mask replication, nor the 2D macro layout (1D thin with twice the
allocation hung the same way) changed it. The colour targets have no FMASK (COMPRESSION 0, FMASK = base,
radeonsi's AMD_DEBUG=nofmask), and radeonsi always gives MSAA colour an FMASK on GFX6-8. But a
diagnostic FMASK and CMASK in the expanded state (identity FMASK, with and without COMPRESSION) hung the
same way, as did DB_RENDER_OVERRIDE2 DECOMPRESS_Z_ON_FLUSH at 4x and 8x. The MSAA registers match what
radeonsi writes for the same target and mask. The cause is open and parked (2026-12-17); the msaa switch
stays 0 on CIK until it is found.

- **Caps:** sample_counts 1, 2, 4, 8 and kPipeFeatTexMs. The sample locations are the standard
  ones of gpu::pipe (sample_pos stays zero), programmed in 1/16 pixel for all four pixels of
  the quad. Centroid priority goes by distance from the pixel centre.
- **Layout (gcn_ms_layout):** 2D_TILED_THIN1 as addrlib picks it for radeonsi. Colour uses
  tile index 14; depth uses 1 for 2/4 samples and 2 for 8. Stencil takes the first depth entry
  whose macro tile mode has the depth's banks, at the depth's pitch and height (one
  DB_DEPTH_INFO and one DB_DEPTH_SIZE for both planes). Memory order: all layers' colour or
  depth slices, then the stencil slices. The BO gets the largest base alignment minus 256
  bytes as slack, and the slices start at the first aligned GPU address in it.
  tmp/gcn-tiling compares gcn_macro_layout with addrlib over every chip table and row size.
- **CB:** TILE_MODE_INDEX and FMASK_TILE_MODE_INDEX 14, NUM_SAMPLES and NUM_FRAGMENTS log2,
  COMPRESSION off. CMASK and FMASK point at the base, with the FMASK tile and slice maxima of
  the surface, as radeonsi programs surfaces without FMASK.
- **DB:** DB_DEPTH_INFO with the macro tile mode's bank fields, DB_Z_INFO NUM_SAMPLES and the
  TILE_SPLIT of each plane's tile mode.
- **Rasterizer:** with kPipeRsMultisample: PA_SC_MODE_CNTL_0 MSAA_ENABLE, PA_SC_AA_CONFIG
  (MSAA_NUM_SAMPLES, MAX_SAMPLE_DIST 4/6/7, MSAA_EXPOSED_SAMPLES), PA_SC_LINE_CNTL
  EXPAND_LINE_WIDTH, PA_SC_AA_MASK from the sample mask, and DB_ALPHA_TO_MASK with radeonsi's
  dithered offsets. Without the flag, every sample takes the pixel centre's coverage. DB_EQAA
  carries the targets' sample count either way, with radeonsi's HIGH_QUALITY_INTERSECTIONS,
  INCOHERENT_EQAA_READS and STATIC_ANCHOR_ASSOCIATIONS also at 1 sample. PA_SC_MODE_CNTL_1 is
  radeonsi's GFX6-8 value (gcn_sc_mode_cntl1): walk and supertile order, WALK_SIZE for linear
  targets or WALK_FENCE with the GB_ADDR_CONFIG pipes for tiled ones, FORCE_EOV_CNTDWN / _REZ,
  and no out-of-order rasterization (radeonsi uses that only on GFX8-9 with two or more shader
  engines; before 2026-12-17 the driver set OUT_OF_ORDER_PRIMITIVE_ENABLE by mistake). These registers are written only when they
  change (GcnDev::msaa; gcn_emit_static_init resets them). DB_COUNT_CONTROL SAMPLE_RATE is set
  for samples queries. DB_RENDER_OVERRIDE2 DECOMPRESS_Z_ON_FLUSH is 1 with 4 and 8 samples, as the
  CIK register reference asks ("Should be set to 0 for 1xAA and 2xAA and 1 for 4xAA and 8xAA";
  radeonsi does the same). Before 2026-12-17 it was always 0.
- **Refused:** targets with different sample counts, alpha to one.
- **Textures:** 2D_MSAA / 2D_MSAA_ARRAY T#s with the 2D tile index, LAST_LEVEL log2(samples).
  TXF is IMAGE_LOAD with the sample index last, without FMASK. Internal views of a depth
  texture's stencil slices use kR8Uint with driver_zs.
- **Clears:** multisampled colour targets always draw; a linear CP DMA fill does not reach their
  samples. Whole unscissored clears of multisampled depth fill the bound layers' slices of the 2D
  depth and stencil planes by CP DMA at the GcnMsLayout offsets (a constant does not depend on the
  tiling); scissored or stencil-masked clears draw.
- **Blits (pipe_blit_region):** unscaled only.
  - Resolves: colour is the average of the samples (kMetaResolve2/4/8); integer colour,
    depth and stencil take sample 0. Depth only resolves into the DB layout.
  - One sample into all samples: the usual blit draws, at the pixel centre.
  - Equal sample counts: one pass per sample through PA_SC_AA_MASK.
  - Stencil: a zero pass, then the eight bit passes.
- **Sample shading (kPipeFeat2SampleShading, CIK / VI):** a draw shades every sample when
  min_shading asks for more than one invocation per pixel, or when the fragment shader reads
  kSampleId, kSamplePos or an input with the sample qualifier (gpu::shader::per_sample). Partial
  rates also shade every sample, which still meets the minimum. The draw then sets DB_EQAA
  PS_ITER_SAMPLES, PA_SC_MODE_CNTL_1 PS_ITER_SAMPLE and SPI_BARYC_CNTL POS_FLOAT_LOCATION
  (sample), as radv does. The fragment shader variant (kGcnFsPerSample) interpolates its inputs
  at the sample.
  - **Inputs:** SPI_PS_INPUT_ENA and _ADDR enable just the barycentrics in use: perspective or
    linear (noperspective), each at the center, the centroid or the sample. Then come
    POS_*_FLOAT, FRONT_FACE, ANCILLARY and SAMPLE_COVERAGE, and the VGPRs follow in bit order.
    At least one barycentric pair is enabled, and POS_W_FLOAT always has a perspective one
    (radeonsi: the GPU hangs otherwise).
    BC_OPTIMIZE_DISABLE (SPI_PS_IN_CONTROL) keeps the centroid barycentrics valid in fully
    covered quads, so the shader never has to select the center (Mesa does that with
    PRIM_MASK bit 31).
  - **Sample values:** kSampleId is ANCILLARY bits 8..11. kSamplePos is the fraction of
    FragCoord, since POS is at the sample. kSampleMask is SAMPLE_COVERAGE, limited to the
    invocation's own sample when shading per sample.
  - **Interpolation functions:** InterpC uses the centroid barycentrics. InterpO moves the
    center ones by their quad differences times the offset; y follows the FragCoord direction
    through s5. InterpS does the same with the standard location minus 0.5 of the sample count
    the variant was compiled for (GcnCgOpts::samples), stored as 4-bit literals. With one sample
    it returns the input itself.
  - **Sample mask output:** written to MRTZ channel B (SPI_SHADER_32_ABGR,
    DB_SHADER_CONTROL MASK_EXPORT_ENABLE, LATE_Z). Alpha to coverage beside a mask or
    depth output stays in hardware. The CIK register reference, DB_ALPHA_TO_MASK.ALPHA_TO_MASK_ENABLE:
    "If enabled, the sample mask is ANDed with a mask produced from the alpha value", from COL0's
    alpha (non-integer COL0 export format), unless DB_SHADER_CONTROL.ALPHA_TO_MASK_DISABLE is set.
    radeonsi does the same on GFX6-10 without alpha to one. Not yet checked on hardware: it is on
    the MSAA list for after the partial-coverage hang is fixed.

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
- **Pipeline statistics** (kPipeFeat2PipelineStats): PIPELINESTAT_START, then SAMPLE_PIPELINESTAT
  (EVENT_INDEX 2) writes the 11 64-bit counters at begin and 88 bytes further at end. The hardware
  order is PS invocations, clipper primitives out and in, VS, GS invocations, GS primitives, IA
  primitives and vertices, HS, DS and CS invocations (radeonsi). The counters keep running. The
  driver's own blit and clear draws count too, which Vulkan allows for clears.
- **Slots:** come from 4 KiB pages of vram_take.
  - Slots of destroyed queries return once their fence passes.
  - hw_vram_reclaim gives back the pages once no slot is in use.
- **Open:**
  - Time elapsed and timestamps stay on gpu-srv's CPU clock. EOP timestamps need the
    reference clock (xclk), which comes from the ATOM FirmwareInfo table, not parsed yet.


## GPU reset status

- **Requests:** wait_idle EOP fences at kWbFenceIdx, numbered by fence_seq. Work emitted after the
  newest fence (fence_wptr) completes with fence_seq + 1. hw_work reports engine 0. Its count
  (ring_work) changes with every dword the ring takes, except the fence itself.
- **hw_fence:** the same fence without a wait, as amdgpu's gfx fence: SURFACE_SYNC with the TC
  actions then a CACHE_FLUSH_AND_INV_TS EOP on GFX6; from GFX7 on the EOP's TCL1/TC actions
  (TC_WB on GFX8), sent twice with seq - 1 first against cache flush problems. With nothing queued
  since the newest fence its number is returned and nothing is emitted. hw_fence_passed compares
  kWbFenceIdx, after a miss once more behind an HDP flush. A GPU that hangs is found by gpu-srv:
  without a passed fence for 5 s Pace::poll calls hw_wait_idle, whose limit gives the ring up (lost=i). gpu-srv uses them for freed memory and shaders and to limit the unfinished work of
  each client (gpu/gpu-srv/pace.h); a down ring gives no token and gpu-srv waits for idle.
- **Ring timeout:** the ring stays down, and 2D/3D acceleration is disabled. Queued work is
  lost and its fences count as reached. gpu_reset reports {ok = false, hung = completed + 1,
  last = fence_seq} (fence_seq is bumped for unfenced work). hw_lost is set until a ring init
  reaches its fence again (gcn_ring.cc: gcn_ring_disable, gcn_ring_up); gpu-srv then refuses 3D work (docs/gpu-3d-interface.md, GPU resets).
- **Queries:** results that are not collected once the ring is down are kLost, with or without
  waiting.
- **Open:** no GRBM/SRBM soft reset and CP restart after a timeout (amdgpu gfx_v*_soft_reset).
- **Scratch ring:** SPI_TMPRING_SIZE / COMPUTE_TMPRING_SIZE WAVES is 32 per active CU, at least
  32, as radeonsi's max_scratch_waves. WAVESIZE is in 1 KiB units, with one KiB added to make it
  odd. The CU count comes from the per-engine bitmaps CC_GC_SHADER_ARRAY_CONFIG |
  GC_USER_SHADER_ARRAY_CONFIG (INACTIVE_CUS), with engines and CUs per array taken from amdgpu's
  early init. Polaris has neither in a table here (amdgpu reads them from ATOM GFX_Info), so it
  counts up to 4 engines of 16 CUs. A count that is too high only costs VRAM.
  - The Kabini (2 CUs) locks up on the first scratch draw with WAVES 1024 or 2048. WAVES 64 through
    1023 and 1100 run. The count therefore never is a multiple of 1024. This does not depend on the
    ring size (819 and 820 waves of 5 KiB both run).
- **/dev/fb0/ctl:** resets=, gart_kib=, scratch=<waves>x<bytes per wave>, and cus= (active CUs). After a timeout,
  lost= gives where (s: ring space, i: idle fence), GRBM_STATUS/2, CP_STAT, rptr/wptr, the last
  packet header, the fences done and waited for, and ops: the last 32 pipe operations, oldest
  first. The letters are D draw, C clear, W write, Y copy, T/R texture write/read, B blit,
  G blit region, X dispatch, and i idle fence. draw= describes the last draw: primitive, count,
  indexed, instances; colour 0 and depth format:size; VS and FS VGPRs/SGPRs/scratch/params; and
  the fragment textures unit:format:size:target:levels:layout:pitch@VRAM KiB+bytes. tex= then
  gives the raw fragment T# and S# dwords of units 0 and 1.
- **Display:** scanout=<offset in VRAM, decimal>:<GRPH_PITCH>:<GRPH_CONTROL>:<GRPH_UPDATE>:<X
  end>x<Y end>, and cursor=<offset>:<CUR_CONTROL>:<CUR_POSITION>:<CUR_SIZE>. Both are read back
  from the DCE registers. A vsync flip goes through the ring: an EOP fence after the frame, the
  address written by WRITE_DATA, then WAIT_REG_MEM until GRPH_SURFACE_UPDATE_PENDING (bit 2) clears,
  so later draws into the old front buffer wait for vblank and gpu-srv does not (ring_flips= in ctl).
- **Debug settings** (`echo set <key> <value> > /dev/fb0/ctl`): scratch_waves N caps the
  scratch ring at N waves (0: computed). scratch_even 1 drops the extra KiB that makes WAVESIZE
  odd. sync 1 waits for the GPU after every draw, so lost= names the draw that hangs.
  tex_2d 0 keeps compressed textures created afterwards in 1D tiling (default 1: 2D where radeonsi
  picks it).
  tex_nobc 1 samples compressed textures as 32-bit block channels. cpu_flip 1 waits for vsync flips
  on the CPU. trace 1 follows the ring's context registers and shows, for the last 12 draws, trace=<draw
  serial>,<register>=<value> of the DB, scissor, viewport 0, CB_COLOR0 and MSAA registers that are not 0. It also logs
  op=<name>:<values>/ok|no(reason) for the 2D fills and blits, pipe blits, texture writes and draws (vertex and
  index sums as the CPU sees them), and vbnow= the vertex sums read again. The op log keeps its newest 64 KiB; trace 2
  logs only blits and texture writes in it. blitr and blit entries end with both pitches, level << 16 | layer of both
  surfaces and the path as a character code: S clipped scaled span draw, Z depth conversion draws, M multisampled, W
  whole DB-layout DMA, D linear DMA, z DB layout blit, R blit draw, C CPU, - none (declined early).
  upload_gpu 0 makes texture uploads CPU copies after an idle wait. ring_write 0 makes pipe_write CPU copies: each draw ends with a bottom-of-pipe fence
  (EOP into write-back slot 56) and records the ranges it reads (the vertices or instances it fetches times the
  stride plus the attributes' extent, from min/max index when indexed, else the whole binding; its indices; constant
  buffers; textures) and its targets; 2D copies (blit_2d) record their source and destination the same way. A CPU
  write waits for the fence of the last operation that reads its range and not at all outside them. Written ranges
  stay busy until the next idle (dirty CB, DB and L2 lines): a write there waits for idle, as after draws that store,
  stream out or count, and after any other ring work since the last idle (ring padding and render cache flushes after
  tracked work are none). ctl cpu_waits=<untracked>,<written>,<fence>,<none>: then the idles after other work by the
  first operation after the last tracked one (gcn_op letter). dma_clear 1 clears whole RGBA8 targets and depth planes by CP DMA; by default
  clears draw rectangles as radeonsi's (CP DMA fills stalled the CP and the 32 KiB ring in the Quake profile).
  2D copies (blit_2d, the present copies) of at least 16384 pixels between distinct 256-byte aligned surfaces at a
  pitch the CB takes draw (blit draw, then the render caches flushed); blit_draw 0 keeps all of them on CP DMA.
  With ring_write 1 (the default) writes go in ring order as radeonsi's buffer uploads: the shaders of earlier draws drained, then
  WRITE_DATA with the bytes inline up to 1 KiB, else staged in the vertex pool and copied by CP DMA (the pool waits for
  idle only when it wraps). Quake spent ~80% of gpu-srv's time in the idle wait of every buffer write before. novsync 1 makes every flip immediate (Quake timedemo: 45.3 fps, 30.8 with vsync).
  fences 0 drops hw_fence and hw_fence_passed after an idle wait (gpu-srv then waits for idle and has no limit
  for the unfinished work of a client), 1 brings them back: the A/B switch for their cost.
  ctl also shows the settings (upload_gpu= ring_write= tex_2d= fast_clear= hiz= dma_clear= blit_draw= gfx_stores= msaa= tess= compute= fences=), mc= (MC_VM_FB_LOCATION, AGP_TOP/BOT/BASE, system aperture low/high/default) and vga=
  (VGA_RENDER_CONTROL, VGA_HDP_CONTROL, VGA_MEMORY_BASE_ADDRESS and _HIGH, D1..D6VGA_CONTROL). Init turns the legacy
  VGA render engine and its memory access off as amdgpu does; left on, it redraws its text buffer into VRAM on a timer.

## Rasterization

- **Primitives:** points, lines, line strips and loops, triangles, strips, fans, quads, quad
  strips and polygons are VGT primitive types. Polygons take their flat colour from the first
  vertex; the others from the last (PROVOKING_VTX_LAST) unless kPipeRsFlatFirst.
- **Point and line sizes:** PA_SU_POINT_SIZE and PA_SU_LINE_CNTL hold half sizes in 12.4 fixed
  point, up to 2048 pixels (radeonsi's limit).
  - Per-vertex sizes are used only with kPipeRsProgPointSize (USE_VTX_POINT_SIZE), clamped to
    [1, 2048] by PA_SU_POINT_MINMAX.
  - Without per-vertex sizes, MINMAX forces the state's size.
- **Polygon offset:** POLY_OFFSET_FRONT_ENABLE and BACK_ENABLE are set per face. A face is offset
  when the offset of the mode it is drawn in (fill, line or point) is enabled. PARA_ENABLE stays
  off, so line and point primitives are not offset, as GL requires.
- **Line stipple:** PA_SC_LINE_STIPPLE, reset per line of a list and per packet of strips and
  loops. It needs SWITCH_ON_EOP (and WD_SWITCH_ON_EOP from CIK) in IA_MULTI_VGT_PARAM.
- **Point sprites:** kPointCoord inputs are PT_SPRITE_TEX parameters. SPI_INTERP_CONTROL_0
  replaces them by (s, t, 0, 1), with PNT_SPRITE_TOP_1 for kPipeRsPointSpriteLowerLeft.
- **Flat shading:** kPipeRsFlatShade sets FLAT_SHADE on the unqualified colour inputs, as
  radeonsi does (FLAT_SHADE_ENA is always on).
- **Two-sided colours:** an FS variant (kGcnFsTwoSide) interpolates the back colour as the
  parameter after each colour input and selects it where FRONT_FACE is 0. The VS exports
  kBackColor outputs. Without one, SPI_PS_INPUT_CNTL routes the front colour.
- **Unwritten inputs:** SPI_PS_INPUT_CNTL OFFSET 0x20 takes DEFAULT_VAL: 1 (0, 0, 0, 1) for
  varyings, 0 for gl_Layer, gl_ViewportIndex and gl_PrimitiveID, which read 0 when nothing
  writes them. 3 would be (1, 1, 1, 1), as 1.0f bits a huge layer.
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
- **Exec mask:** the fragment shader saves the starting pixels as the live mask before
  s_wqm adds the helper lanes, and restores it before the exports, as LLVM and ACO do: helper
  lanes never export with VM set.
- **Smooth lines** (core/util/prim_aa.h, shared with nv-tesla): the rasterizer's smooth lines do not
  cover pixels as GL says. Line lists, strips and loops get a line geometry shader per VS (keyed by
  flat outputs and provoking vertex) that makes a quad per segment, and the FS coverage variant
  (line_aa_fs). line_aa_params() goes into GS buffer 0 and the variant's buffer. For the quads,
  hardware stipple, culling, offset and two-sided colour are off. A GS was chosen over a VS-only
  expansion (stream output, then 4 or 6 vertices per segment read back from the buffer). Emulator
  wave steps per 64 segments with 3 VS outputs, measured for the GS path: about 760 (ES 2 x 36,
  GS 570, copy 4 x 30). For the VS-only path, estimated from the measured parts (segment setup
  about 160 steps, one corner about 100): about 1080 with quads and 1590 with triangles, because
  every vertex repeats the setup. The VS-only path also needs a second pass, a buffer sized by
  the draw, and a vertex count the CPU knows.
- **Smooth points:** point sprites (kPipeRsPointSprite forced on) with the FS variant point_aa_fs. It weights alpha by
  clamp(size / 2 - distance, 0, 1), with the size taken from the PointCoord derivative. This covers
  point lists, and polygons drawn as points on both sides.
- With multisampling, smoothing is ignored (GL 4.6 sections 14.4.3, 14.5.4).
- **Depth bounds** (kPipeFeat2DepthBounds): DB_DEPTH_CONTROL DEPTH_BOUNDS_ENABLE with
  DB_DEPTH_BOUNDS_MIN/MAX. On its own it enables the DB; without a depth target, samples pass.
- **Viewport arrays** (kPipeFeat2MultiViewport): a VS or GS copy shader that writes the viewport index
  exports it in w of the misc position vector, read with USE_VTX_VIEWPORT_INDX. Every index in use
  gets its own PA_CL_VPORT transform, PA_SC_VPORT_ZMIN/ZMAX and PA_SC_VPORT_SCISSOR. The screen,
  window and generic scissors then cover the target. Without the output, only viewport 0 is set.
- **Depth clamp:** PA_SC_VPORT_ZMIN/ZMAX is the viewport's depth range with depth clamping, and
  [0, 1] without it. Shader depth on float targets is clamped too: GL 4.6 section 15.2.3 clamps it,
  and Vulkan without VK_EXT_depth_range_unrestricted leaves values outside the range undefined. So
  DB_RENDER_OVERRIDE DISABLE_VIEWPORT_CLAMP stays off; radv sets it only for that extension.
- **Refused, named:**
  - "smooth points" (polygons with one face filled and the other drawn as points);
  - "smooth lines" (polygons drawn as lines);
  - "stippled smooth line strips" (the stipple runs on across segments);
  - "smooth lines after a geometry or tessellation shader", "smooth points after a geometry or
    tessellation shader";
  - "smooth lines with stream output", "smooth lines in several viewports".

## Render targets and colour exports

- **CB formats:** R, RG and RGBA with 8-, 16- and 32-bit UNORM / SNORM / UINT / SINT / FLOAT
  components (no 8-bit float). Also RGBA8 / BGRA8 sRGB (NUMBER_SRGB), the packed 16-bit formats,
  R10G10B10A2 UNORM / UINT, and R11G11B10F (COLOR_10_11_11). 96-bit formats are refused as
  "colour target format".
- **CB_COLOR_INFO:**
  - BLEND_CLAMP for normalized formats; BLEND_BYPASS (and no blending) for integer formats.
  - ROUND_MODE truncates everything except normalized formats.
- **Logic ops:** CB_COLOR_CONTROL ROP3 is the GL op's truth table, radeonsi's func | func << 4. It
  acts on UNORM and integer targets and turns their blending off. Float, SNORM and sRGB targets
  ignore it (GL), and the draw keeps ROP3 COPY. Draws with targets of both kinds are refused, since
  ROP3 holds for all targets.
- **Exports:** an export reads its VGPRs after it issues. Writes to them wait for expcnt(0) first,
  as do labels and branches while exports are outstanding; the same applies to the data VGPRs of
  SI buffer stores.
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
  A shader that exports neither colour nor MRTZ still gets SPI_SHADER_COL_FORMAT 32_R for MRT0,
  not in CB_SHADER_MASK. Without export memory GFX6-8 ignore the EXEC mask, so KILL would not
  apply (radeonsi). Examples are depth-only draws with discard and the stencil bit passes of blits
  and uploads.
- **Dual-source blending (kPipeFeatDualSrc):** as radeonsi does it.
  - An FS variant exports the second colour (Sem::kColor1) to MRT1 in target 0's export format and
    drops any further colours.
  - CB_BLEND0 takes the SRC1 factors (15..18), and CB_BLEND1_CONTROL has ENABLE only.
  - MIN and MAX ignore their factors, so SRC1 factors under them become ONE, which needs no second
    colour.
  - CB_TARGET_MASK is 0 when the FS exports neither colour, which radeonsi does to avoid a hang.
  - Stoney (RB+) also sets DISABLE_DUAL_QUAD and SX_MRT0/1_BLEND_OPT 0.
  - With one of the two colours unwritten, the shader exports the other to both MRT0 and MRT1
    (gpu::sw also blends colour 0 as the second colour); GL and Vulkan leave the value undefined.
    A shader that writes neither colour draws nothing (CB_TARGET_MASK 0).
  - Refused by name: "dual-source blending with several targets" and "... on target" n.
- **Integer clears:** use the colour words as sent.
- **Caps:** kPipeFeatSrgb and kPipeFeatFmtWide are set, so GL and VK offer sRGB, SNORM, 16-bit,
  packed float and integer formats.

## Open on hardware

The Kabini was switched off on 2026-12-17 with these open:

- The GS fix 66e7fb89 (ESGS item of one vec4) is not confirmed on hardware. Before it, gs-conditional-emit,
  primitive-id-out and vksuite geometry-rows still hung.
- MSAA draws with partial coverage hang.
- A dispatch with a real compute shader locks the Kabini up; the cs_nop dispatch passes. Compute stays
  switched off (ctl compute).
- Tessellation draws nothing.
- After a hang, vksuite fails its submits with -4 and -13 in the same boot.
- kabini-tex (GPU buffer <-> texture copies, shared buffers in the GART, layout chains of sampled
  textures) has never run on hardware.
- glsuite integer_border has not run (GL 3.2 needs msaa 1).
- The boot of 66e7fb89 did not come back: ping answered, rshd and telnet did not. The cause is unknown;
  the image changes against a02e74bc touch nothing that runs before rshd.

## Open items for big-endian hosts

- `driver.cc`: the SMU TOC struct is copied to VRAM as raw native-order words.
- `gcn_hw_upload_tex16`: 16-bit texels are written in native byte order.
- `gpu::sw` (the comparison reference): reads CPU constant buffers in native byte order and
  storage buffers as little-endian. The GPU reads both as little-endian.
