# AMD GCN (gfx6-8) driver notes

The `amd-gcn` driver covers Southern Islands, Sea Islands and Volcanic Islands (gfx6-8).
Mesa (radeonsi, ACO) and the register JSONs serve as the hardware reference. No code is
copied from them. The compute path is host-tested only, in `tmp/gcn-test`: the PM4 ring is
emulated and the results are compared with `gpu::sw`. It has not been tested on GCN hardware.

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

- **Rectangles:** 2D T#s sampled with MIMG UNRM. Unnormalized samplers set FORCE_UNNORMALIZED in
  the S#.
- **Formats:** R, RG and RGBA with 8-, 16- and 32-bit UNORM / SNORM / UINT / SINT / FLOAT
  components (no 8-bit float). Also the packed 16-bit formats, R10G10B10A2 UNORM / UINT, R11G11B10
  float (10_11_11), RGB9E5 (5_9_9_9), RGBA8 / BGRA8 sRGB, and BC1-3 (also sRGB) and BC4-5 (UNORM /
  SNORM). The R32 / R16 / R8 UINT entries also serve the raw plane views of internal depth copies.
  96-bit texels are not sampled; draws using them are refused as "texture format".
- **Block-compressed layout:** elements are 4x4 blocks. Linear rows and chains count blocks, and the
  T# PITCH is in texels. Chains pow2-pad level sizes in texels first, as addrlib does.
- **Texel buffers (kBuffer):** the unit's T# slot holds a V#: stride = element bytes, NUM_RECORDS =
  elements, BUF formats, view swizzle. TXF is BUFFER_LOAD_FORMAT_XYZW with IDXEN, so indices past
  NUM_RECORDS read 0. TXS returns NUM_RECORDS. max_texel_buffer is 2^27.
- **Blits:** integer, sRGB and block-compressed sources blit on the CPU, because the blit shaders
  return normalized texels.
- **Integer gathers:** GFX6-8 gather integer texels from a footprint half a texel up and to the right.
  The coordinates move back by -0.5 / size of the base level (from the T#), or by -0.5 for rectangles
  and unnormalized samplers (FORCE_UNNORMALIZED, read from the S# in the shader).
  - Cube maps of 8_8_8_8 texels gather as USCALED / SSCALED instead. The T# is patched in the shader
    and the floats are converted back.
  - This follows ACO's tg4_integer_workarounds. With it, max_gather_comps is 4.
- **LOD queries:** IMAGE_GET_LOD in fragment shaders, on the coordinates sampling uses.
- **Compute shaders:** their textures are checked as draws check theirs (target, format, layout).
- **Render targets:** still limited to the CB formats of map_cb_fmt. kPipeFeatSrgb and
  kPipeFeatFmtWide, which GL and VK need to offer sRGB, SNORM, 16-bit and integer formats, stay off
  until the CB renders those formats.

## Open items for big-endian hosts

- `driver.cc`: the SMU TOC struct is copied to VRAM as raw native-order words.
- `gcn_hw_upload_tex16`: 16-bit texels are written in native byte order.
- `gpu::sw` (the comparison reference): reads CPU constant buffers in native byte order and
  storage buffers as little-endian. The GPU reads both as little-endian.
