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
| pipe.h/.cc | Pipe hooks: sys BOs, display mapping, fences, render target layouts with tile status, clears, CPU views, RS copies |
| cg.h/.cc | Shader compiler: shared IR to GC instructions, per-generation limits (`ShaderLimits`), the clip range, R/B swap and uniform inputs of the pipe (`CgOptions`) |
| tex.h/.cc | Textures: TE formats and their gates, the driver's texture layout, colour targets as textures, sampler states |
| draw.h/.cc | Draws: pipe caps, shader variants, vertex streams and elements, PA/SE/RA/PE state, samplers, pipe_draw_supported |

## Submits and fences

The FE loops on WAIT + LINK in the ring. A submit:

- writes a tail after the commands (cache and TS flush, FE←PE stall, the event, a new WAIT/LINK);
- links the commands to the tail;
- then patches the old WAIT into a LINK to the commands.

When mappings changed, a TLB flush (GL_FLUSH_MMU, or the MMUv2 configuration flush) goes ahead of the commands.

Submit n raises event n % 30, so at most 30 submits are in flight. INTR_ACKNOWLEDGE is read-to-clear. When the FE
address stops moving for 5 s while work is queued, or on an MMU fault, the core is reset and restarted. The queued
submits count as done; FbDev::gpu_reset tells gpu-srv the first lost and the last queued submit, and hw_lost is set
while the core does not run again.

## Memory

- MMUv1: the FE reads commands through the linear window (bus − memory_base, below 2 GiB). Buffers are mapped
  from 0x80000000. The table is limited by kDmaAllocMaxPages to 1 MiB (1 GiB of GPU addresses).
- MMUv2: the master table is loaded by a command stream at the physical ring address before the MMU is enabled. After
  that the ring and the chunks are MMU-mapped. Secure-mode cores (BIT_SECURITY and SECURITY_AHB) are refused.

## Pipe hooks

GPU addresses: the display memory (FbDev::vram_bytes) is mapped at the lowest free address `va_base` and nothing is
handed out below its end, so every hw_sys_take BO lies above it and offsets are `GPU address − va_base`. The display
memory is remapped when vram_bus changes (display_sync). Commands go into the batch of the pipe; BOs the open batch uses
take its submit number, and CPU access to a BO waits for that submit only. Fences are submit numbers.

Render targets (color_layout for kTexUseTarget BOs, pipe_zs_size for D16 and D24S8) use the native layout:
supertiled where the core has SUPER_TILED, split between two pixel pipes unless SINGLE_BUFFER. ColorSurf::tiling is
0x100 plus the `Tiling` value. Behind the pixels, a BO holds:

- the tile status, on cores with FAST_CLEAR that have an RS (not on BLT engine cores);
- `TsMeta`: whether any tile is in the cleared state, and the clear value.

A new BO is zero and so reads as "no cleared tiles". Everything that reads or writes the pixels outside a draw first
resolves the cleared tiles in place (an RS copy of the surface onto itself through its tile status) and marks it clean.

- pipe_clear: whole targets with all byte lanes become a tile status clear. Otherwise the RS clears the pixels with
  byte lanes: component masks of 32-bit colour, depth (0xeeee) and stencil (0x1111) of D24S8. A scissor inside the
  target, component masks of 16-bit targets and partial stencil write masks are drawn as a quad over the targets
  (draw.cc, once draws are attached): the colour from a fragment uniform, depth from a vertex uniform with the depth
  test always passing, stencil replaced under the front write mask. Separate stencil targets and layered clears are
  declined.
- CPU views (color_cpu_begin/end, color_read, pipe_tex_read/write of depth BOs) wait for the BO, then tile and untile
  on the CPU. Depth converts between the ABI's kZ24UnormS8Uint (depth in bits 0-23) and the PE's D24S8 (bits 8-31).
- Textures (pipe_tex_size, pipe_tex_write/read): 1D, 2D, 3D, cube map and array textures of the formats the TE samples
  are placed by the driver. The images of a level (cube faces in GL order, array layers, 3D slices, which minify) follow
  each other, each padded like the level; the layout depends on the storage only, so views of other targets find the
  same images. Levels are 4×4 tiles, or 64×64 supertiles where the core has SUPER_TILED and SUPERTILED_TEXTURE and the
  texture fills one; compressed formats are rows of 4×4 blocks. Each level starts 64-byte aligned (Mesa
  etnaviv_resource.c). Uploads and read-backs tile on the CPU after the GPU work on the BO; other textures stay linear
  and are not sampled. Depth textures (Z16 as D16, Z24S8 as D24X8 with the depth moved to bits 8-31 on upload and
  back on read) take the same layout; depth targets (driver_zs) keep the depth layout and sample in place.
- Sampled split targets: the rnndb has TEXTURE_HALIGN_SPLIT_TILED and SPLIT_SUPER_TILED (common_3d.xml.h:126-127),
  but no feature bit says which cores sample them, and Mesa copies split resources for the sampler instead
  (etnaviv_texture.c:271 etna_resource_sampler_compatible). The RS cannot convert a surface in place either: the
  layouts place rows at other offsets, so it would overwrite rows before reading them. Each draw that samples a split
  colour or depth target first has the RS copy it, through its tile status, into a scratch BO in one piece:
  supertiled where the target is and the TE reads supertiles, else tiled with rows of 16 (TEXTURE_HALIGN where the
  width needs it). The copy covers the target's padded rows, the TE samples its size.
- Render targets in textures: an image of a level (2D, array layer, cube face, 3D slice) of a texture in the driver's
  layout is a colour or depth target in place where the PE writes its tiled or supertiled layout, without tile status
  (Target::meta false), the image starting 64-byte aligned. Clears of images whose padded size is no multiple of
  16 × 4 are drawn. Two pixel pipes without SINGLE_BUFFER write the split layout only: the draw goes to a split copy
  in a scratch BO (multi-supertiled where the padded height is whole rows of 64 × 2 supertiles, else multi-tiled),
  which the RS fills from the image before the draw and copies back after it over the image's padded size. Images
  whose padded width is no multiple of 16 or height no multiple of 8 (tile rows of both pipes) are declined. Clears
  of the image are RS fills of the image itself.
- Scratch BOs (Pipe::scratch) hold these copies for the draw only: sys BOs reused once no queued work uses them (the
  smallest that holds a copy); idle ones too small for a copy are freed for a new one, so the pool follows the largest
  copies in flight.
- Multisampled targets (MSAA cores, Mesa etnaviv_screen.c gpu_supports_msaa: 2x and 4x, no 2x on SMALL_MSAA) are
  textures of 2 or 4 samples in the driver's layout: a supersampled surface of 2 × 1 or 2 × 2 samples per pixel
  (Mesa translate_samples_to_xyscale), padded to 16·x × 4·y (·pipes), tiled or supertiled like other targets, one
  level, sampled by no draw (declined: GL samples them with texelFetch per sample). pipe_blit_region resolves one into
  a single-sampled target of its format and size, whole, colour only: an RS copy with DOWNSAMPLE_X/Y whose window
  counts source samples within both paddings (Mesa etnaviv_rs.c:836-864), after the destination's tile status is
  resolved. Other blits return false.
- color_2d: RS copies of a whole tiled BO to linear rows or to the same layout, through its tile status, and RS fills
  of whole tiled BOs. The window has to be a multiple of 16 × 4. Split sources only at their padded height.
- Display BOs get the native layout too (FbDev::tile_scanout): the display shows linear rows only, so presenting is
  a color_2d copy to the screen, or a CPU copy when the RS cannot take the window.

## Draws

pipe_draw works out a plan first and emits nothing until the whole draw is known to work; pipe_draw_supported runs the
same plan. A draw:

- counts primitives in DRAW_PRIMITIVES and DRAW_INDEXED_PRIMITIVES (Mesa etnaviv_context.c:404 and 652); draws of no
  whole primitive, or of polygons with both faces culled, emit nothing (GL culls polygons only). The FE is taken to
  read the indices of those primitives, restarts included (UNVERIFIED): restarted line or triangle lists whose index
  count leaves a partial primitive are declined, as restarts may shift those indices into a whole one. A restart
  index past the index type's range matches no index (GL 4.6 section 10.3.6): restart is off then
  (`IndexBuffer::restart_fits()`), since FE_PRIMITIVE_RESTART_INDEX may compare in the index width only (UNVERIFIED,
  Mesa never sets a wider one; the model compares narrow);
- picks the shader variants by `CgOptions`: GL's clip range unless kPipeRsClipHalfZ, R/B swapped colour for R8G8B8A8
  targets, and attribute locations without a bound attribute read as uniforms (their `attrib_value`), so constant
  attributes need neither a stream nor an upload;
- vertex streams: per vertex buffer one stream for attributes within 255 bytes, else a stream per attribute; each
  element is a stretch of its own (NONCONSECUTIVE, END = its size). Up to 10 elements (16 with HALTI0), strides up
  to 255 bytes (4095 with HALTI2), as many streams as the core has. Vertex and instance id (HALTI2, where shaders
  have integers) are streams of their own over a driver buffer of the floats 0, 1, 2, … that grows to the largest
  index or instance of the draw (at most 2^24): the vertex id per vertex, the instance id per instance without the
  base instance; the shader converts them with F2I. Before HALTI2 they are declined (Mesa etnaviv_screen.c:189 exposes
  integers, and so GLSL 1.30's gl_VertexID, only there). FE_HALTI5_ID_CONFIG, which Mesa uses for both
  (etnaviv_shader.c:483-495), is a HALTI5 state, and these cores are not attached. A shader without fetched inputs
  gets a dummy element;
- instancing: HALTI2 draws with DRAW_INSTANCED only, as the blob does (Mesa etnaviv_context.c:644-648): all
  instances in one command, per-instance streams at their stride with NFE_VERTEX_STREAMS_VERTEX_DIVISOR and the base
  instance added to their base. Indexed draws move FE_INDEX_STREAM_BASE_ADDR to the first index and give the base
  vertex in the command (Mesa etnaviv_context.c:501). Where a per-instance stride exceeds 4095 bytes or there are more
  than 2^24 instances, and on earlier cores, each instance is a draw of its own (DRAW_INSTANCED of one instance on
  HALTI2), as many as fit a command batch after one emission of the states, before each the bases of the
  per-instance streams written (stride 0, moved by the buffer's stride every divisor instances from the base
  instance), the instance id stream's too;
- flushes colour and depth caches and stalls RA→PE ahead of each draw, as resolves of the same batch may precede it;
  draws that sample also flush both texture caches, after an FE→PE stall (Mesa etnaviv_emit.c does so before HALTI5);
- samplers: TE type 2D (1D textures are 2D ones of one row), 3D, or cube map (5) with SEAMLESS_CUBE_MAP where the
  core has it and the sampler does not keep faces apart (then the wraps are clamp to edge); arrays are the 3D type with
  CONFIG1 TEXTURE_ARRAY, the layer in r and the layer count as the depth (1D arrays: 2D arrays of one row). Views add
  the offset of their first layer to the LOD addresses; they have to stay 64-byte aligned. The state TE (12 units before HALTI1 at 0x2000, 32 from HALTI1 at 0x10000; fragment units from 0, vertex
  units from 8, or 16 from HALTI1). SIZE and LOG_SIZE are those of the base level, the LOD addresses start there, and
  the LOD range is clamped to the levels in 5.5 fixed point. Without mipmaps the range is 0 or 1/32, so that the sign
  of the LOD still picks the minification or magnification filter. The texture swizzle (HALTI0) is composed with the
  format's own (R8 is L8 with green and blue 0, depth (d, 0, 0, 1)); before HALTI0 the shader applies it
  (CgOptions::tex). Depth comparison: from HALTI2 in the TE, NTE_SAMPLER_BASELOD COMPARE_ENABLE and COMPARE_FUNC
  (Mesa etnaviv_texture_state.c:156-158); before, the shader compares one texel, which the TE then filters and picks
  nearest, the mip filter nearest as well (Mesa forces the filters, etnaviv_texture_state.c:160-168; GL leaves the
  combination of compared texels to the implementation). The state TE has no border colour register (the texture
  descriptors of HALTI5 bring one, Mesa etnaviv_texture_desc.c:422-449), so CLAMP_TO_BORDER, GL_CLAMP with linear
  filters and mirror-clamp clamp to the edge in the TE and the shader finishes them: mirror-clamp takes the absolute
  value of the coordinate (implicit LODs become TEXLDD with positions from the unfolded derivatives); GL_CLAMP
  saturates it; the border colour is mixed in by the weight the filter gives the texels inside the level, per axis
  min(t + 1/2, n + 1/2 - t) in [0, 1] with t the coordinate in texels (linear), or 0 <= coordinate < 1 (nearest),
  their product (GL_CLAMP's nearest texel is always inside). That is exact as the TE repeats the edge texels where
  the border's would be. Where mipmaps or minification and magnification filters that differ change that weight
  (CgOptions kTexLevels), the shader computes the LOD itself (GL 4.6 section 8.14: rho from the derivatives of the
  coordinates in texels of the base level, or TXD's, or TXL's LOD, plus the biases, clamped to the sampler's range),
  picks the filter by lambda > 0 (c = 0 as the TE and the software pipe have it) and the level (nearest, or two
  with the fraction for linear mipmaps), and fetches each level with TEXLDL at the level (+1/16 where it minifies,
  so the TE takes the minification filter; the TE set to nearest levels without bias or LOD clamps); each level's
  weight takes its size max(floor(n / 2^l), 1). The colour comes as a driver uniform with the texture's swizzle
  applied, the shader applying the swizzle to the texel too; comparing samplers compare it to the reference. Colour
  and depth target BOs sample in place when the TE reads their layout: tiled (rows padded to 16 need TEXTURE_HALIGN)
  or supertiled (SUPERTILED_TEXTURE); their cleared tiles are resolved first. Unused units get CONFIG0 0;
- polygon stipple (Mesa util_pstipple): a 32 × 32 B8G8R8A8 texture of the pattern (texels 0 or all ones; rows from
  the bottom of the target with kPipeRsFragCoordLowerLeft) on the highest FS sampler unit no sampler takes, nearest and
  repeated; the FS prologue samples it at FragCoord / 32 and kills where it reads 0. One texture per pattern and
  placement, kept while the driver is attached;
- fragment depth: the PE takes it from t0.z after the shader (Mesa etnaviv_compiler_nir_ra.c REG_FRAG_DEPTH places
  the depth output there; no early depth test is enabled), so a depth output becomes a MOV to t0.z at the end;
- depth clamp: the register database has no switch for z clipping (PA_ZFARCLIPPING at 0xa8c is undocumented, Mesa
  writes 0), so the VS passes clip z and w as one more varying and writes z = 0, which no near or far plane clips;
  the FS takes the window depth z / w * scale + offset from it (driver uniform: the viewport's transform of the clip
  range and the depth range), adds the polygon offset factor * max(|dz/dx|, |dz/dy|) + units by its derivatives,
  gives it to FragCoord.z unclamped and writes it (or the shader's depth output) clamped to the depth range;
- PA: viewport in 16.16 and float, provoking vertex, cull of CW/CCW (front faces are CCW with kPipeRsFrontCcw, y
  down), flat shading when a varying is flat (BYPASS_FLAT on the others); SE: scissor with Mesa's margins, depth offset
  with the unit of the depth format (2/2^bits, as the shared software pipe);
- points and lines: PRIMITIVE_TYPE 1 to 3, line loops (7) with LINE_LOOP; PA_POINT_SIZE and PA_LINE_WIDTH hold half
  the size (Mesa etnaviv_rasterizer.c); line widths round to whole pixels, above 1 only with WIDE_LINE and without
  WIDELINE_TRIANGLE_EMU (then also PA_WIDE_LINE_WIDTH0/1, max_line_width 8192 as Mesa, else 1); the VS point size
  is one more VS output after the varyings with POINT_SIZE_ENABLE, clamped to [1, 8192] in the VS; the point
  coordinate is a varying with GL_VARYING_COMPONENT_USE POINTCOORD_X/Y and POINT_SPRITE_ENABLE. Culling and the
  polygon offset are off for them. They are front facing as GL has them (which face the PA gives them is not
  known): the shader's front face input is the constant true (CgOptions::face_front), colour inputs take the front
  colours, both stencil faces the front state. Sprite coordinates from the bottom become 1 - t in the shader.
  Points follow the sprite rules also without kPipeRsPointSprite (the PA's squares, as Mesa etnaviv); GL 2.1's
  rounded, grid-centred points would need a VS epilogue snapping the window position.
  Smooth points (Mesa nir_lower_point_smooth): the PA or VS size grows by 2, a point coordinate varying follows the
  others, and the shader multiplies alpha by the coverage sat(s / 2 - distance), the distance of the pixel from the
  centre ((c - ½) S with S = 1 / dx(c.s)), killing uncovered pixels. Declined: a point coordinate in other
  primitives;
- smooth and stippled lines (core/util/line_vs, no geometry stage and no CPU pass over the vertices): each segment is
  an instance. Two per-instance streams read the user's vertex buffers at the segment's start and end (stride two
  vertices for GL_LINES, one for strips; a loop's closing segment is one more draw), and the corner number is the
  vertex id from the id buffer. The vertex stage runs the user's code for both ends, clips the segment in clip space
  as GL clips lines (view volume, near and far unless depth clamp; segments whose intervals along two planes do not meet,
  past a corner, are rejected), divides by w and snaps the window ends to the
  PA's grid (1/16, UNVERIFIED, the model's). Smooth lines are quads, a triangle strip of 4 corners: the rectangle of
  the width plus one pixel to each side and one beyond each end (GL 2.1 section 3.4.2, the shared software pipe's
  rectangle), each corner with the clipped end's values and its depth and w; the FS takes the snapped ends from a flat
  varying and multiplies alpha by the pixel's coverage across and along the segment from FragCoord, killing pixels it
  does not cover. Stippled aliased lines stay the PA's lines (2 corners); the FS kills by the pattern bit of the
  counter (one step per pixel along the major axis from the first pixel centre, GL 2.1 section 3.4.2), which restarts
  at each segment, a float lookup without integers. The quads are lines to everything else: no culling, polygon
  offset, two-sided colour or polygon stipple, the front face true, the front stencil state. How the PA rasterizes
  the quads (their edges on its grid, the fill rule at the shared diagonal) against GL's line rules is UNVERIFIED on
  hardware; the model draws them as its triangles. Deviations from the software pipe: the quads stop at the viewport's
  edges, where its smooth lines go on by half the width, and their depth is off by up to 2^-7 where the corners snap
  (the reference interpolates along the unsnapped line), which can decide depth tests between folded segments.
  Instanced draws are a draw of the segments per instance: the instance id a uniform of line_vs_params (kInstanceId),
  per-instance attributes one stream at stride 0 moved to the instance's element (base instance plus instance / divisor),
  read by both ends. kVertexId comes from two id buffer streams at the start's and end's vertex (HALTI2, integers).
  Indexed draws (HALTI2): the id streams give the ends' positions in the draw, the VS loads the index of each with
  LOAD (8 and 16-bit ones from their dword, a storage buffer of the index buffer in whole dwords) and the per-vertex
  attributes at index + base vertex (U::LinePull: float, half, 8/16-bit normalized, integer and scaled formats decoded
  in the shader; offsets and strides multiples of 4, vertices past a buffer's last one read the last). Strips with
  restart reject segments with an end at the restart index (position w = -1). Per-instance attributes stay streams.
  Declined: indexed draws before HALTI2, restarted lists and loops (restarts re-pair a list's vertices and close each
  part of a loop), unaligned vertex data, packed formats, vertex and instance ids before HALTI2, stippled strips and loops (below), more than 8 vertex inputs or 8 vertex buffers
  (two streams each and the corner's: single-stream cores decline all), and multisample rasterization; wide aliased
  lines without WIDE_LINE stay declined (max_line_width 1 there, which also clamps smooth widths);
  Stippled strips and loops stay declined, no CPU pass (decision of round 7): GL carries the counter along a strip
  (GL 4.6 compatibility section 14.5.2.2), so segment s starts at the sum of the clipped, snapped window spans (major
  axis pixels; lengths for smooth lines) of the segments before it, a prefix sum over the user's transformed vertices.
  No stage the driver drives gives one: no compute, stream output only on cores with HWTFB (TFB_* states from 0x1c000,
  Mesa etnaviv_screen.c:303), which the driver does not program, and the PA's own stipple counter is not documented
  (no stipple state in the rnndb headers). On HALTI2 the
  VS could loop over the segments before with LOAD and the user's code inlined, but that is quadratic in the strip
  length; a VS STORE of each segment's span (opcode 0x33, UNVERIFIED) with a second pass summing them needs memory
  ordering between draws that nothing documents. The shared design for drivers that have a prefix sum (apple-agx
  compute, HWTFB stream output): line_vs takes each segment's counter start as one more per-instance input next to
  the corner, the driver computes it from the same clipped, snapped ends in a pass of its own, and line_fs adds it to
  the counter it already derives along the segment, so the FS and the segment instances stay as they are;
- the GL_VARYING_COMPONENT_USE words are at 0x3828, 0x382c, 0x3838 and 0x3854 (Mesa etnaviv_emit.c:234-238);
- two-sided colour: the varyings of the back colours follow the others (the front colour where the VS writes none),
  and the FS prologue selects by the front face;
- multisampling: GL_MULTI_SAMPLE_CONFIG (written before the PS states, which it clobbers, Mesa etnaviv_emit.c:356-359)
  with the sample count and the sample mask as MSAA_ENABLES; RA_MULTISAMPLE_UNK00E04, the sample positions in
  UNK00E10 and the centroid table of Mesa etnaviv_state.c:540-566. Read as x | y << 4 in 1/16 pixel per sample,
  UNK00E10 puts 4x at the standard locations and 2x at (2, 2) and (10, 10), which the caps report (sample_pos). Without
  multisample rasterization (kPipeRsMultisample off) every position and centroid is the pixel centre (0x88), so
  each sample takes the centre's coverage as GL 4.6 section 14.3.1 has it, lines and points included. The PS runs
  once per pixel at its centre with one more input and temp (Mesa etnaviv_shader.c:309-316). Declined: lines and
  points with multisample rasterization (GL draws them as rectangles and circles over the samples), targets of
  different sample counts, alpha to coverage, alpha to one and sample shading;
- PE: depth and two-sided stencil (the PE's front is CW, so GL's front state goes to the back slot with
  kPipeRsFrontCcw), blending with separate alpha always, the 8-bit constant colour, logic op (which disables blending),
  component mask, OVERWRITE when the colour is written whole, the targets' tile status while they hold cleared tiles,
  and a dummy colour target for depth-only draws.
- render targets: 8 from HALTI2, 4 from HALTI0, else 1 (Mesa etnaviv_screen.c:754-762). The valid colour targets take
  slots in order (holes are skipped, Mesa's ps_output_remap), each with the FS output of its index: PS_OUTPUT_REG and
  PS_OUTPUT_REG2 (8-target cores) hold their registers, PS_CONTROL RT_COUNT and SATURATE_RTn, PS_CONTROL_EXT NORMAL
  output modes. Slot 0 is the PE_COLOR state; the others are PE_RT_ADDR PIPE(slot - 1, 0/1) at 0x1500 / 0x14800 and
  PE_RT_CONFIG (stride, format, SUPER_TILED) at 0x1580 / 0x14900 (Mesa etnaviv_state.c:367-371, etnaviv_emit.c:626-645),
  without tile status: their cleared tiles are resolved before the draw. Before HALTI5 the targets share blending,
  the component mask, logic op and the 8-bit constant colour (the per-target PE_HALTI5_RT_* states are HALTI5's): draws
  whose targets differ there (masks compared as stored, R and B exchanged for R/B ordered targets), or that blend with
  a constant colour whose red and blue differ over targets of both orders, or whose FS leaves out an output a target
  needs while writing others, are declined. Clear quads use an FS writing outputs 0 to n - 1.

Declined with a reason (no software path): BLT engine and instruction cache cores, other stages, quads and
polygons, polygon modes, queries, stream output and stores, multisampling on cores without MSAA, several viewports,
rasterizer discard, polygon offset clamp, clip distances on expanded (smooth or stippled) lines, depth bounds,
dual source blending, separate stencil targets, FragCoord from the bottom, 32-bit indices without the feature, primitive
restart before HALTI0, linear or foreign targets, shaders the compiler declines, and memory the GPU cannot reach.
Textures: 3D and array textures before HALTI0 (Mesa etnaviv_screen.c:423-428), cube map arrays, seamless cube map
filtering without SEAMLESS_CUBE_MAP, views whose layers do not start 64-byte aligned, linear textures, split (two-pipe)
colour and depth targets without a copy the TE reads, stencil views, comparison without a shadow sampler, the border colour (CLAMP_TO_BORDER,
GL_CLAMP with linear filters) on cube map faces filtered separately, mirror-clamp on such faces or with a LOD bias
(without the shader's levels), and without NON_POWER_OF_TWO other wraps than clamp to edge or mipmaps on such
textures. The caps report 8 fragment and 4 vertex units (none on GC400), or 16 and 16 from HALTI1, cube maps, 3D
and array textures from HALTI0, shadow samplers, and the TE formats (Z16 and Z24S8 included) as texture and filter
formats.

## Shader compiler

The GC shader cores are vec4 machines with swizzles, write masks and neg/abs modifiers, close to the shared IR. After
`compact_temps` IR temps map 1:1 to GC temps. The register layout is:

- inputs first: vertex attributes from t0; in fragment shaders t0 is the position and the varyings start at t1;
- then the outputs, the module's temps and scratch registers;
- uniforms: the constant buffers, the uniform inputs (`CgOptions::uniform_inputs`, vertex shader inputs that are
  not fetched), then the immediates and the compiler's constants.

Per generation (`shader_limits()` from the feature bits):

- HALTI2 and later have integers, booleans 0/~0 (CMP with -1) and inline immediates. Earlier cores keep booleans as
  1.0/0.0 (SET) that only select, branch and kill; modules that do arithmetic with them are declined, booleans a
  loop carries from its end into its start included.
- Without SIGN_FLOOR_CEIL: floor = x − frc(x), ceil = x + frc(−x), sign from two SETs.
- Without SQRT_TRIG: sqrt = 1/rsq, sin/cos declined.
- SIN/COS take x·2/π, or x/π on cores with fast transcendentals. With fast transcendentals LOG/SIN/COS return two
  factors whose product is the result (Mesa etnaviv_nir.c).
- One distinct uniform per instruction unless SH_NO_ONECONST_LIMIT: the others go through a MOV to scratch.
- Division is rcp·mul, pow is exp2(b·log2 a), round half to even from floor and frc. Emulated ceil and round
  give zeros the sign of the operand (a SELECT against x·0), as IEEE ceil(−0.5) and roundeven(−0.25) are −0.
- Integer immediates have no neg bit (it is value bit 17): ISub and INeg of an inline immediate take the negated
  value instead.
- Integer division and modulo (HALTI2; the cores have no divider, IDIV0/IMOD0 of the newer ISA are unused): per
  component, the reciprocal estimate and corrections of Mesa's nir_lower_idiv. The unsigned operands (IABS of
  signed ones) go to floats, rl is RCP(float(d)) with 4095 subtracted from its bits (2^-12 to 2^-11 lower), so that
  q = F2U(float(r)·rl) never exceeds r / d; four steps q += e, r −= e·d (IMULLO0) leave r < 2d, a CMP.ge step
  brings it below d. Signed results take the sign of a ^ b (quotient) or of a (remainder) by a negating SELECT,
  division by 0 gives 0 (SELECT on d), so INT_MIN / −1 wraps to INT_MIN and x mod −1 is 0, as the IR specifies.
  It is exact for all 32-bit pairs as long as RCP is no more than 2^-12 too large or 2^-9 too small (UNVERIFIED
  below); 51 instructions for a vec4.

Textures: TEX becomes TEXLD; TXB and TXL become TEXLDB and TEXLDL with the bias or LOD in .w of the coordinate
(Mesa etnaviv_nir_lower_texture.c); TXP divides by an RCP and MUL first; 1D textures sample row 0.5 of a 2D one;
3D textures and cube maps take (s, t, r), array layers go to .z (3D and array targets need HALTI0). Shadow
samplers: the reference, divided by q for TXP and clamped to [0, 1], goes to src2 where the TE compares, TEXLDL then
becomes TEXLDLPCF with the LOD in src1 as well as in .w (its form has src1, Mesa etnaviv.xml); else the shader compares
it with SET against the texel's x and applies the swizzle, as Mesa's nir_lower_tex_shadow.
Fragment shaders write colour outputs 0 to `ShaderLimits::rts` - 1; `CgOptions::swap_rb` swaps R and B of each output
whose bit is set (R/B ordered targets).
Vertex shaders have no derivatives: TEX becomes TEXLDL with LOD 0, TEX_ID is the unit plus the vertex base.
TXD becomes TEXLDD with the positions one pixel over (coordinates plus the derivatives) in src1 and src2, as Mesa's
legalize_txd_derivatives, and TEXLDGPCF with the reference in .w for TE comparisons. TXS and TXF need integers
(HALTI2): TXS shifts the base level's size, a driver uniform per unit, by the LOD (at least 1, layers unshifted);
TXF becomes TEXLDL at the texel centres of the level, (i + 0.5) / size (Mesa lower_txf), through a spare TE unit of the
stage (the highest one no sampler takes) that the driver sets to the texture with nearest filters and levels, no bias
and the whole LOD range, so that the sampler's filters, bias and LOD clamps do not apply. Rectangles and samplers with
unnormalized coordinates scale the coordinates (and TXD's derivatives) by the base level's 1 / size, another driver
uniform (CgOptions::tex for unnormalized samplers). Driver uniforms sit between the uniform inputs and the immediates
(Shader::drv, filled per draw).
Declined: gather, LOD queries, texel offsets, integer and cube map array targets, TXF of cube maps.

Storage buffer loads (LdG, HALTI2) become LOAD (opcode 0x32, Mesa's load_ubo, etnaviv_compiler_nir.c; operands per
the newer etnaviv.xml): src0.x the byte offset, src1.x the buffer's address (a driver uniform per binding,
Shader::kDrvSbufAddr), type u32, the dwords x up to the highest one the mask takes, written through a scratch
register where the mask has holes. Stores (StG) become STORE (0x33, Mesa's transform feedback stores,
etnaviv_nir_lower_xfb.c): src0.x the address uniform, src1.x the offset, src2 the data, COMPS the mask, type u32,
DENORM set as Mesa and the blob do. Atomics (AtomG) become ATOMIC_ADD to ATOMIC_XOR (0x65 to 0x6c, the blob's encodings
in Mesa's disasm.cpp, which the encoder tests match): the same three operands, src2.x the operand, the old dword to
the one component the IR names (any, the blob's code writes .y too), to scratch where the value is unused; s32 for
signed min and max, u32 otherwise; compare-exchange takes
the comparand in src2.x and the new value in src2.y. Fragment shaders set SKPHP on both, as the blob does, taken to skip
helper pixels.

Draws with stores stay declined (`gfx_stores`) and the caps report no graphics storage buffers
(`max_gfx_storage_bufs` 0):
- GL offers storage buffers only from GLSL 1.40, and the GC has no buffer textures here. It also needs fragment
  stores, eight bindings per stage and 16 MiB ranges.
- the ordering of SH stores against the PE, TX and FE reading the same memory, and the flush making them visible, is
  undocumented.
- BARRIER (0x2a) has no documented semantics. LOAD and STORE take no bounds (UNVERIFIED), so the shader would have to
  clamp every offset to the binding.
- the operand order of compare-exchange and the meaning of SKPHP are UNVERIFIED.
So only the driver's own shaders load (indexed expanded lines), and the stores and atomics are compiled and tested
but not reached. Images are declined: IMG_LOAD/IMG_STORE (0x79/0x7a, 0x34/0x35 for 3D) and IMG_ADDR exist in the
newer ISA, but the image descriptor they read is undocumented, and Mesa's etnaviv does not emit them.

Relative addressing (indexed temp arrays and constant buffers) goes through the address register a.xyzw. HALTI2
cores with SUPPORT_MOVAI (chipMinorFeatures7 bit 12) load it from integers with MOVAI; other HALTI2 cores convert
with I2F and use MOVAR, which truncates floats (Mesa etnaviv_compiler_tgsi.c ARL, etnaviv.xml). Before HALTI2 the
cores have no integers: an index is the float of its integer value. F2I becomes a float trunc and IAdd/ISub with an
immediate a float ADD, as long as those components only serve as indices (ARB's ARL, GLSL's int(f) + k); other
integer use is declined, checked on the module before compact_temps. Indices are clamped onto zero registers, so
that reads outside give 0 and writes outside are dropped as the IR specifies, and nothing outside the temp or
constant file is ever addressed:

- every indexed temp array group (overlapping arrays merged; a relative operand needs its array to fill the group)
  has a zero register behind it, and before HALTI2 one ahead; constant buffers that are indexed get a zero vec4
  behind each, and before HALTI2 one ahead of the first (`Shader::cbuf_base` moves by it). The prologue clears the
  temp ones, the driver's uniforms are zero-filled;
- HALTI2: e = index + offset (ADD.s32), SELECT.u32 min(e, len) (negative indices are large unsigned ones), the
  register field is the region's first register; earlier cores: s = index + offset + 1, SELECT 0 where s ≤ 0 or
  NaN, min(s, len + 1), the register field is the zero register ahead;
- a relative write goes to scratch first, then a MOV through the address register, after which the zero registers
  it may have hit are cleared again. Writes of an array element that a relative source of the same instruction
  reads go through scratch too;
- the components of a are cached per (index temp, component, region, offset) and reused until the index temp or
  the array holding it is written, and at every branch target or branch. Constant buffers are indexed through
  a.y to a.w only, a.x is left to temps (the blob's SH_NO_INDEX_CONST_ON_A0, below). Up to four distinct relative
  operands fit in one instruction; more are declined.

Clip distances: no GC core clips by them (the blob's feature database has CLIP_DISTANCE_SUPPORT clear on every
listed core, rnndb has no PA state for user planes, Mesa's etnaviv does not offer them). The FS variant of a draw
with enabled distances (CgOptions::clip, the raster state's clip_mask) kills the pixels where one of them
interpolates below 0, as Mesa's nir_lower_clip_fs: the VS's kClipDist outputs become one or two varyings behind the
others unless the FS reads them itself. Triangles and lines match geometric clipping at the pixel centres, points
are dropped whole as GL does. The caps report 8 (`max_clip_distances`); draws whose varyings then exceed the core's
are declined.

The vertex id input (HALTI2 and later) holds the float the FE fetched; the prologue converts it with F2I.
The front face comes from internal register 0, 1.0 on the PA's CW faces (Mesa etnaviv_compiler_nir.c,
etnaviv_nir.c); the prologue compares it into a boolean of the variant's winding (CgOptions::front_ccw). With
CgOptions::two_side it selects each colour input between its varying and that of the back colour.

Not yet compiled (declined with a reason): relative addressing of overlapping temp arrays, of inputs and
outputs, and before HALTI2 of indices that are not F2I results moved by immediates; system values other than
vertex id, instance id, FragCoord, front face and point coordinate, colour outputs past the core's render targets,
doubles, storage of other kinds than buffers (shared memory, images), the other stages.

## Host tests

`gpu/drivers/vivante-gc/test/run_core.sh [-v]` runs the core test against `test/model.h`. The model has its own
register numbers and layout formulas and does not use the driver's encoders. It covers:

- FE parser with WAIT/LINK/STALL/EVENT;
- MMUv1/v2 walks;
- RS copies and clears in all layouts with 1 and 2 pixel pipes;
- tile status reads;
- identification cases.

`gpu/drivers/vivante-gc/test/run_cg.sh [-v] [modules]` compiles random IR modules for four core generations
(fragment shaders with up to as many colour outputs as the core has targets, some of them R/B swapped). Each one
runs on the instruction simulator `test/gc_sim.h` and on the IR interpreter, and the results are compared. The
simulator is written from etnaviv.xml without the driver's encoder. A mutation check flips one bit of the compiled
code and expects the comparison or the simulator's strict decoding to notice. It flips only bits the hardware reads in
instructions and lanes that a probe proves live (NOP-ing the instruction or clearing a mask bit changes a result), so
equivalent mutants are left out. At least 80% must be caught; about 90% are. Fixed cases follow: relative
addressing, signed zeros, clip distance kills, and integer division of every pair of 48 edge values plus 6000
random 32-bit pairs (full width, small divisors, random lengths) per operation against C and the interpreter, with
RCP exact and off by the bounds above.

`gpu/drivers/vivante-gc/test/run_pipe.sh` runs the pipe hooks on the core model, with the device functions replaced
by stubs: a submit runs the batch on the model at once, BOs are host memory at their GPU addresses. It covers
sys BOs and offsets, fences, CPU views of all colour formats checked against the model's own pixel addresses, fast and
masked clears, depth and stencil clears with their masks, and RS copies to linear display memory. Cores: GC2000 (two
pipes, split supertiled), GC880 (tiled), GC3000 (single buffer), GC600 (no fast clear).

`gpu/drivers/vivante-gc/test/run_draw.sh [scenes per core [seed [lines]]]` (lines: only scenes of smooth or stippled
lines) draws random scenes through pipe_clear and
pipe_draw on the 3D pipe model and through the shared software pipe (`gpu::sw::sw_pipe_draw`) into linear targets, and
compares colour, depth and stencil. Scenes vary primitives, indices with restart, cull and winding, provoking vertex,
clip range, depth range, polygon offset, scissor, depth functions and writes, two-sided stencil, two-sided colour (some flat shaded), a
front face input (also on points and lines), depth written by the FS, depth clamp (with narrow depth ranges and
vertices beyond the clip range), polygon stipple (rows from the top or the bottom), all varyings of the core, points (sizes from the PA or the VS, sprites
with t from the top or the bottom, smooth), lines, line strips and loops (widths with WIDE_LINE; smooth of any width,
stippled GL_LINES, both; the predicted declines of expanded lines checked; draws of 0 to 2 vertices; instanced with
per-instance colours, the vertex and instance ids; indexed, restarted strips, by the vertex id), blending, constant
colour, component masks, logic ops, flat varyings, a uniform factor, the vertex format of the colour (float, half,
8/16-bit unorm, snorm), a second vertex buffer, constant attributes, colour formats (B8G8R8A8, R8G8B8A8, B5G6R5) and
depth formats (none, D16, D24S8), the targets target BOs or images of levels of textures in the driver's layout
(2D, array layers, 3D slices at levels 0 to 2, some wider than compared so that the RS cannot clear them; read back
with pipe_tex_read; on split cores through a split copy, declined where the RS cannot copy whole rows). Scenes without vertex buffers place vertices on a grid by the vertex id
(indexed with a base vertex, or from a first vertex) or have no input at all, some of them instanced: moved by the instance id, or
up to 4000 instances in place (more than a command batch holds; one DRAW_INSTANCED on HALTI2, checked); other scenes
draw instances with a per-instance colour, on HALTI2 some 4 KiB or more apart (an instance per draw, divisors 1 to 3, checked).
Some indexed draws start behind indices out of range (a first index above 0). Some scenes clear a second time
inside a scissor with the write masks, which the driver draws as a quad where the RS cannot. Textured scenes draw a quad whose texture coordinates give a chosen LOD (away from
the level switches at 0 and ½), sampled with TEX, TXB, TXL, TXP or TXD (the quad's derivatives by ½, 1 or 2) in the
fragment shader or TEX/TXL/TXD in the vertex shader, TXF (texels 2^-k a pixel apart, coordinates off the integers
before F2I) and TXS from HALTI2, from a texture in the driver's layout (1D, 2D, 3D, cube map, 1D and 2D array,
rectangle, views of a range of layers or of one layer as a 2D texture; every format the chip samples, depth formats
included, power-of-two or not, partial mip chains, base and max level, swizzles) or from a colour or depth target
BO (on split cores from its copy). Depth textures sample plain or compare with every function against a reference from -¼ to 1¼ over the quad, the
texels often 0 or 1; before HALTI2 the reference sampler has the nearest filters the driver uses. Some 1D and 2D
samplers take unnormalized coordinates (clamped, one filter, no mipmaps, as Vulkan has them). 3D textures change r along the minor axis below the LOD, cube maps map
the face coordinates of a random face to directions that may reach the neighbouring faces, array layers change by
1/8 a pixel with centres 3/32 off the rounding points. Samplers vary wraps (a quarter of them CLAMP_TO_BORDER,
mirror-clamp or GL_CLAMP, with a random border colour; rectangles the clamps), filters, mip filters, bias, LOD range
and seamless or separate cube faces; the combinations the driver declines are predicted. The border colour with
mipmaps or filters that differ takes the shader's LOD (fine derivatives in the model, coarse ones in the reference:
the scenes keep the LOD away from the switches). Directed scenes follow the
random ones (a tenth of their number per core): TXS and TXF of 3D textures and 1D and 2D arrays with every level and a
level above the base (3D depth and layers that minify or not), and TXD of rectangles with different minification and
magnification filters at LODs below 0, where unscaled derivatives would pick the other filter.
They check the format caps, the uploads read back and the declines of what the TE cannot sample; their colour matches
within 1 everywhere (both filter in float); at most 2 pixels may differ (TXD's positions lose bits in the difference). Some get a second pass of the same vertices that meets the first in depth ties, and
some ask for something the driver has to decline. Vertices lie on the 1/16 pixel grid and w is a power of two, so
coverage matches exactly; the tolerances are 2 (8-bit) or 1 (5/6-bit) for colour, 8 (D24) or 1 (D16) for depth.
A few pixels per scene (at most 1/256) may differ where overlapping triangles share an edge (depth ties) or where
the depth of clipped vertices rounds differently; the reference snaps polygon vertices, line ends and point centres
to the 1/16 grid as the model does (Raster::subpixel_bits). Triangles drawn
twice in another vertex rotation are avoided: the reference's depth planes are not invariant to the rotation.
Render target scenes draw triangles into 2 to 8 targets (up to 4 before HALTI2; cores of one target decline them) of
random formats with holes, a shared blend state and mask, an optional depth buffer, full and scissored clears (the
quad of one FS per count); some give one target another blend state or mask, blend with a constant colour over R/B
and B/R ordered targets, or leave an output out, which the driver has to decline. Every target is compared.
Multisample scenes (MSAA cores) draw triangles, on some cores with a 2x or 4x depth texture, a sample mask, blending
or a scissor, into a 2x or 4x colour texture, resolve it with pipe_blit_region and compare with the reference's
per-sample surface resolved by sw_pipe_blit_region. The colour is a linear function of the position, under half a
step per pixel, because the reference shades each sample at its position and the PS runs once at the centre. 4x and
scenes without multisample rasterization (lines and points too) match exactly; 2x scenes differ on edges, as the
reference has the standard positions (allowed: the pixels the triangle edges cross; a fixed 1/24 of the target failed
292 of 6400 pixels with sample mask 0x1 at seed 11). Targets are up to
the viewport's size, some smaller, and some resolve destinations hold cleared tiles. Also checked: the caps (the 2x
positions against UNK00E10 as drawn), 2x declined on SMALL_MSAA, declined lines and points, sampled multisampled
textures, targets of other sample counts, partial resolves and CPU writes. GC880 and HALTI2 with SMALL_MSAA are
model configurations for one-piece tiled targets and the 2x decline.
Cores: GC2000, GC880, GC3000 (HALTI1, 16 streams), GC600 and a HALTI2 configuration of the model (integers,
the 0x14600 streams; no claim about a part).

`gpu/drivers/vivante-gc/test/run_model3d.sh` runs directed scenes on the 3D pipe model `test/model3d.h`: fill rule
(meshes, strips with restart, edges through pixel centres), scissor, culling, perspective-correct and flat varyings,
depth (D16, D24S8), two-sided stencil, all blend equations and factors, tiled and supertiled targets, and a fast-cleared
target resolved through its tile status.

## 3D pipe model

`test/model3d.h` executes draws on the state array of the model, written from the rnndb (state.xml, state_3d.xml,
cmdstream.xml) and Mesa's documented use of the states, not from the driver. Masked fields (the `*_MASK` bits of the
PA and PE states) keep their old value. A draw goes through:

- FE: DRAW_PRIMITIVES and DRAW_INDEXED_PRIMITIVES (start, primitive count, index offset added to each index),
  DRAW_INSTANCED on HALTI2 (vertex and instance counts of 24 bits, the first vertex or the index bias; the header's
  other bits are errors), 8/16/32-bit indices with primitive restart; streams with a NFE_VERTEX_STREAMS_VERTEX_DIVISOR
  fetch element instance / divisor, the vertices shaded again for each instance; vertex elements from FE_VERTEX_ELEMENT_CONFIG (byte, short, int, their unsigned
  forms, normalized or not, float, half), streams at 0x064c (one stream), 0x0680 (several) or 0x14600 (HALTI2);
  stream control bits beyond the stride field, and the old streams' divisor, are errors.
  A stretch of NONCONSECUTIVE-terminated elements must lie within its END bytes.
- VS on `gc_sim.h`, four vertices a run; code at 0x4000, or 0xc000 with VS_RANGE on cores with more than 256
  instructions (NEWRANGE on instruction cache cores); uniforms at 0x5000, or 0x30000 from VS_UNIFORM_BASE (HALTI1).
- PA: clipping against −w ≤ x, y ≤ w, 0 ≤ z ≤ w (the D3D range; GL's is converted in the VS, as Mesa does) and
  w ≥ PA_W_CLIP_LIMIT; viewport in 16.16 (x, y) and float (z); cull of CW or CCW triangles.
- SE/RA: 1/16 pixel positions, top-left fill rule at pixel centres (HALF_PIXEL_CENTER), scissor and clip rectangle
  (16.16, integer part exclusive on the right and bottom), depth offset (SE_DEPTH_SCALE × the larger depth slope +
  SE_DEPTH_BIAS), perspective-correct varyings, flat varyings from the provoking vertex when the shade model is flat
  and PA_SHADER_ATTRIBUTES has no BYPASS_FLAT.
- PS on `gc_sim.h` per 2×2 quad: t0 = (x + ½, y + ½, z, 1/w), varyings from t1; colour from PS_OUTPUT_REG,
  clamped with PS_CONTROL SATURATE_RT0; killed lanes are dropped.
- PS outputs of PS_CONTROL RT_COUNT + 1 targets (at most the core's 4 or 8) from PS_OUTPUT_REG / PS_OUTPUT_REG2 with
  their SATURATE_RTn bits; PS_CONTROL_EXT output modes other than NORMAL are errors. Targets past the first are
  addressed by PE_RT_ADDR_4/8 and laid out by PE_RT_CONFIG_4/8 and share the first one's mask, blending and logic op.
- Multisampling: GL_MULTI_SAMPLE_CONFIG MSAA_SAMPLES 2x or 4x; coverage and depth of each sample at its UNK00E10
  position, those of MSAA_ENABLES only; the PS once per pixel with any covered sample, with one more input; the PE
  writes sample s at column s % 2, row s / 2 of the pixel's block in the supersampled target. A new sample count
  clobbers PS_INPUT_COUNT and PS_TEMP_REGISTER_CONTROL until they are written again. RS DOWNSAMPLE_X/Y average 2 × 1
  or 2 × 2 source pixels of the 16-bit and 32-bit RS colour formats per component, rounded to nearest.
- PE: D16 or D24S8 (stencil in bits 7:0), depth = z × PE_DEPTH_NORMALIZE rounded (z interpolated in double, so
  the vertex rotation does not change it), stencil one- or two-sided (back
  states for CCW triangles), blending with separate alpha and the constant colour, logic op, component mask, colour
  formats X4R4G4B4 to A8R8G8B8, tiled, supertiled and split (two pixel pipes) layouts, colour and depth tile status.
- TE (`test/model_tex.h`): the units of TE_SAMPLER (before HALTI1) or NTE_SAMPLER, for the TEX_IDs of the stage.
  Formats of TEXTURE_FORMAT and TEXTURE_FORMAT_EXT (8888, 565, 4444, 1555, L8, A8, I8, A8L8, G8R8, A2B10G10R10,
  the snorm formats, DXT1/3/5, ETC2 and EAC, D16 and D24X8 with the depth in every component), sRGB, CONFIG1 swizzles, HALIGN four, sixteen and supertiled, wrap
  repeat, mirror and clamp to edge, nearest and linear filters, mipmaps none, nearest and linear, LOD from the coarse
  derivatives of the quad, bias and range of LOD_CONFIG, TEXLDB and TEXLDL. Types 2D, 3D (3D_CONFIG depth and r wrap,
  trilinear filtering) and cube map (face by the major axis, GL 4.6 table 8.19; SEAMLESS_CUBE_MAP), arrays as the 3D
  type with TEXTURE_ARRAY (r rounded to a layer). Depth comparison of NTE_SAMPLER_BASELOD from HALTI2: the reference
  from src2.x clamped to [0, 1], compared with each texel's x before filtering; TEXLDLPCF takes its LOD from src1.x.
  TEXLDD and TEXLDGPCF (reference in src0.w): the LOD from the positions in src1 and src2 minus the coordinates, cube
  maps by the face coordinates of those positions on the lane's face.
  Errors: TEXLD in a vertex shader, TEXLDL on a comparing unit and TEXLDLPCF on one that does not, sampling a
  unit that is off or without a texture cache flush since the last draw, LOG_SIZE that does not match SIZE, features
  the core lacks.

Not modelled (the model reports an error): fill modes other than solid, W depth, dithering,
vertex endian swaps, SIGN_EXTEND normalization, fixed-point vertices, FE_HALTI5_ID_CONFIG; the 1D texture type, arrays of
the 2D type, linear addressing, ROUND_UV, anisotropy, CLAMP_TO_BORDER, integer filtering, ASTC and TS.

## Unverified on hardware

- Split layouts: tile rows alternate between the two pipe halves. Also the RS dual-pipe window (pipe 1 at Y = h/2),
  and RS copies between split and one-piece layouts in both directions (sampled targets, levels drawn in a split copy),
  between tiled and supertiled layouts too.
- SUPER_TILED_NEW on CACHE128B256BPERLINE cores (GC7000) is not handled.
- The shader's levels: TEXLDL at an integer level + 1/16 with nearest levels picks that level and the
  minification filter, and the TE's level sizes follow GL's max(floor(n / 2^l), 1), 3D depth included.
- Multisampling: UNK00E10 as sample positions (x | y << 4 per sample byte) and all-centre positions (0x88) with
  multisample rasterization off; which pixel of the 2 × 1 or 2 × 2 block holds which sample; one PS run per pixel at
  its centre; the extra PS input's content; how the RS downsample rounds. Cores with MSAA_FRAGMENT_OPERATION (only in
  Mesa's feature database, not in the feature words the driver reads) take the sample mask in PS_MSAA_CONFIG instead
  of MSAA_ENABLES (Mesa etnaviv_emit.c:360-364, 486-500): there the mask is not applied.
  The reserved PS temp: the model takes one of PS_TEMP_REGISTER_CONTROL from the shader, as Mesa adds one.
- TS status values: only "cleared" (01 / 0001) is used.
- The RS resolving a surface onto itself through its tile status (Mesa does this for TS flushes).
- RS clear byte lanes: bit (address & 15) of RS_CLEAR_CONTROL's mask enables that byte (Mesa clears D24S8 depth with 0xeeee).
- Shader PMODE (bit 34, set for ALU ops as the blob does) and RMODE outside the rtz transcendental factors: not modeled.
- MMUv1 accesses beyond a 1 MiB table. Whether the FE in MMUv1 uses only the linear window.
- 3D pipe model choices (GL's behaviour where nothing documents the hardware):
  - 4 subpixel bits; the top-left rule; positive area with y down counts as CW for culling, two-sided stencil and
    the front face register
    (Mesa swaps front and back by the rasterizer's winding, so the hardware has a fixed notion);
  - points are squares around the centre, dropped when the centre is outside the view volume; lines are clipped
    to the view volume, then parallelograms extended across the minor axis with both ends 1/256 pixel back along
    the major axis (GL non-strict lines, the shared software pipe's rule); the PA culls their triangles by the
    cull mode and gives them the CW face (the driver avoids both); point coordinates from the top left;
  - the scissor and clip rectangle exclude their integer right and bottom edge (Mesa's margins of 0x1119 / 0xffff
    keep that integer);
  - depth is z × PE_DEPTH_NORMALIZE rounded to nearest, z clamped to [0, 1] after the depth offset;
  - FragCoord in t0 holds (x + ½, y + ½, z, 1/w); components of a varying past GL_VARYING_NUM_COMPONENTS read 0;
  - blending in float on the stored precision, rounded to nearest; the 8-bit PE_ALPHA_BLEND_COLOR is used;
  - a tile written through the tile status gets the clear value in its other pixels and status 0;
  - RA_CONTROL LAST_VARYING_2X has to match a last varying of one or two components (Mesa sets it so);
  - PS output without SATURATE_RT0 outside [0, 1] is an error, as is OVERWRITE with blending or a partial mask;
  - TRIANGLE_FAN and TRIANGLE_STRIP provoking vertices as in GL;
  - snorm vertices: max(x / 127, −1) (GL's rule) with NORMALIZE on;
  - TE: sampling in float as GL describes it; the LOD from coarse derivatives (lane 1 − lane 0, lane 2 − lane 0), not
    quantized; minification when the clamped LOD is above 0; nearest mip level ceil(λ + ½) − 1; the sampler bias of
    LOD_CONFIG added for TEXLDL too; sRGB decoded before filtering; DXT1 with punch-through alpha; every TEXLD needs
    a texture cache flush ahead of the draw.
- Draws:
  - VS_LOAD_BALANCING is not written, nor the single-buffer bits of PE_LOGIC_OP (GC3000);
  - render targets past the first sharing the first one's component mask, blending, logic op and constant colour
    before HALTI5, and writing their pixels without tile status (TS_RT_* not used); PS_CONTROL_EXT written as 0 on
    HALTI0 and later, PS_OUTPUT_REG2 only on 8-target cores;
  - STENCIL_CONFIG_EXT2 (back masks) is written on cores before HALTI as well;
  - the cache flush and RA→PE stall ahead of every draw (may be more than needed);
  - draws without any fetched vertex input fetch one float of a dummy buffer with stride 0 into t0, as Mesa does;
  - the vertex id comes from a stream of the vertex indices as floats, which the FE fetches at index + base vertex
    like an attribute, the instance id from a stream with divisor 1 (the FE_HALTI5_ID_CONFIG ids need HALTI5);
  - DRAW_INSTANCED: the divisor's element instance / divisor counted from 0 in each command, the indexed form reading
    from FE_INDEX_STREAM_BASE_ADDR with the bias added, restarts within the vertex count; DRAW_PRIMITIVES and
    DRAW_INDEXED_PRIMITIVES reading the indices of whole primitives;
  - textures: the per-level layout (each level padded to its own HALIGN), the 64-byte level alignment, the meaning of
    HALIGN sixteen and of LOG_SIZE, sampling colour targets in place, enabling the LOD bias without mipmaps;
  - layered textures: the images of a level one image size (padded width × height padded to 4 or 64 × bytes) apart,
    which the TE has to work out by itself; LOD addresses needing 64-byte alignment (views); cube faces in GL order
    and selected by GL's major axis table; the 3D depth minified per level; 2D arrays as the 3D type with
    TEXTURE_ARRAY and r a layer index rounded as GL does (Mesa etnaviv_texture_state.c); 1D arrays as 2D arrays of one
    row (Mesa uses the 2D type with the layers as the height instead); the LOD of cube maps from the face
    coordinates' derivatives (quotient rule) on each lane's face; seamless filtering takes a texel beyond the face from
    the face the direction through its centre selects, corners too (Vulkan's rule; GL leaves corners open);
  - depth textures: what D16 and D24X8 return in y, z and w (the driver uses x only), D24X8 reading bits 8-31; the
    compare of BASELOD with the reference in src2.x (Mesa passes the comparator there), clamped, per texel before
    filtering, its result in x; TEXLDLPCF's LOD from src1 (Mesa puts it in .w and leaves src1 out before HALTI5,
    the driver writes both);
  - TEXLDD and TEXLDGPCF taking positions one pixel over rather than derivatives (Mesa's lowering), the LOD of cube
    maps from the face coordinates of those positions (a secant, as the reference does), TEXLDGPCF's reference in .w.
  - the PE taking the depth from t0.z after the shader (Mesa's placement of the depth output; the model takes it when
    the shader changed t0.z); points and lines facing either way (the driver gives both stencil faces the front state);
  - POINTCOORD over a point grown by 2 for smooth points, its derivative 1 / size.
  - instances drawn one by one: stream base writes between draws taking effect for the next draw only, streams of
    stride 0.
  - LOAD: the operand layout (src0 offset, src1 base, as the newer etnaviv.xml and Mesa's UBO loads), dword c of the
    mask at address + 4c, 4-byte alignment, no bounds and no fault on unmapped addresses being needed by the driver
    (it binds whole buffers and clamps vertices), the VS reading memory the FE also reads in the same draw.
- Relative addressing (UNVERIFIED): MOVAR truncating floats toward zero and MOVAI taking u32 (the simulator's
  model); COMPS (bits 23-26) naming the address components with DST_USE clear and PMODE as the blob sets it for MOVAI
  (disasm.cpp:181) and as for other ALU ops for MOVAR; an address register's range (the driver never needs more than
  the temp or uniform file holds, indices are clamped first); the address register keeping its value across
  branches within a thread (the driver reloads it after every branch target); a.x being usable for temps on cores
  with SH_NO_INDEX_CONST_ON_A0 and a.y to a.w for uniforms on all cores; relative destinations (blob GC2000 code has
  them, Mesa does not emit them); MOVAI on the cores that set SUPPORT_MOVAI (the GC7000 and GC8000 entries of hwdb).
- Integer division (UNVERIFIED): RCP's error within +2^-12 and -2^-9 of 1/d (the simulator's RCP is exact, the
  tests run it off by both bounds), F2I.u32 truncating, I2F.u32 rounding to nearest, IMULLO0 giving the low 32 bits
  for operands up to 2^32 − 1, ADD.s32 with a neg temp source subtracting.
- STORE and atomics (UNVERIFIED, not drawn): address src0.x + src1.x for both as for LOAD, dword c of src2 at + 4c
  for each COMPS bit with holes skipped, u32 stores as Mesa's (the blob's are f32), the lanes' atomics on one
  dword taking effect one after another with each lane's old value, compare-exchange's comparand in src2.x and new
  value in src2.y (the blob's code reads src2.xyyy), SKPHP skipping helper pixels.
- Not implemented:
  - the BLT engine (GC7000 copies and clears; these cores have no RS and are not attached yet);
  - the PPU flop reset of some cores;
  - dynamic frequency scaling clocks.
