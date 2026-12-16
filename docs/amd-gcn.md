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

## Open items for big-endian hosts

- `driver.cc`: the SMU TOC struct is copied to VRAM as raw native-order words.
- `gcn_hw_upload_tex16`: 16-bit texels are written in native byte order.
- `gpu::sw` (the comparison reference): reads CPU constant buffers in native byte order and
  storage buffers as little-endian. The GPU reads both as little-endian.
