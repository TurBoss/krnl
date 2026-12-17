# What Sandy Bridge can do, after Intel's manual

The Sandy Bridge PRM (May 2011) decides what the GPU can do, not what other drivers make of it. This page compares it with
`intel-gen6`; [intel-gen6.md](intel-gen6.md) describes the driver itself and what was measured. Chips: GT2 (HD 3000) and GT1.

"V4P1 2.11.2" is volume 4 part 1, section 2.11.2. **[inference]** marks conclusions the manual does not state. Read for this page:
V1P1, V1P2, V2P1 (3D pipeline), V2P2 (media), V4P1 (sampler, data port), V4P2 (message gateway, URB, execution units). Volume 1
parts 3 to 5 (memory interface commands in detail, blitter, video) were not at hand, so what is said about `MI_*` commands rests on
the table of names in V1P1. The text covers several generations: marks like [DevSNB] and [DevSNB+] matter, [DevIVB] does not apply.

## What the driver does not use yet

| Feature | What for | Reference |
|---|---|---|
| Pipeline statistics | GL 4.6, Vulkan `pipelineStatisticsQuery` | V2P1 1.6.7 |
| Constants pushed straight from GPU memory | no pull messages | V2P1, `3DSTATE_CONSTANT_*` |
| Stores and atomics of draws | GL 4.2 and 4.3, Vulkan | V4P1 3.3, 3.9.7, 3.9.8 |
| Workgroups of 1024 and more | GL 4.3 | V4P2, execution mask of 32 bits; V1P1 3.2.1.1 |
| Vertex count of transform feedback from a register, `MEDIA_OBJECT_WALKER`, batches that end on a condition | no CPU in between | V2P1 4.2.1.1, V2P2 1.7.9, V1P1 table 5-3 |

## What the hardware cannot do

| Feature | Reference |
|---|---|
| Doubles, 64-bit integers: GL 4.0 (fp64) is possible only with emulation | V4P2 4.2 "The largest numerical data type has 32 bits" |
| Half floats in the EU | V4P2 7.5.2, only a deprecated immediate format |
| 2x and 8x multisampling, multisampled formats above 64 bits | V4P1 2.11.2.1.1, only 1 and 4 |
| BC6H, BC7; raw buffers | V4P1 format table |
| Surface sizes above 8192, above 2048 for 3D, more than 512 layers | V4P1 2.2.1 |
| More than 16 samplers per stage | V4P1, sampler index U4, the pointer in the header is "Ignored" |
| Channel swizzle in the surface state; min/max filter | V4P1 2.11.2.1.1, 2.11.3.1.1: no such field |
| gather4 on several channels, integers, with comparison or offsets per pixel | V4P1 gather4 |
| Depth bounds test, shader stencil export | V2P1 chapter 8, V4P1 3.9.9: no state, no payload |
| Logic op on other than UNORM targets | V2P1 8.1.11 |
| Primitive restart with any index, or with fans, quads, quad strips, polygons, line loops | V2P1 2.2.1 |
| Hull and domain stage, patch lists | V2P1 2.2.1, 3DPRIM_PATCHLIST "DevSNB: N" |
| Indirect counts in draw commands | V2P1 3DPRIMITIVE, "Indirect Vertex Count Project: DevCTG, DevILK" |
| MI_PREDICATE, MI_LOAD_REGISTER_MEM | V1P1 table 5-3, opcodes reserved |
| Colour fast clear and compression | V2P1, V4P1: only replicated data writes |
| Shared local memory | V2P2 1.7.4: no field |
| Conservative rasterization | not in the manual |
| Size of a buffer texture from the sampler | V4P1 2.12: the table of `resinfo` has 1D, 2D, 3D and cube only |
| SIMD8_IMAGE_WR from compute threads | V4P1 3.9.9: "can only be issued from a kernel specified in WM_STATE or 3DSTATE_WM (pixel shader kernel)" |
| 3D and media work at the same time | V2P2 1.1 |

Cube map arrays, cull distances, 16 viewports, mirrored clamp, RGB32 texel buffers, R11G11B10F vertices, the offset clamp and sample
shading pass glsuite and vksuite on the MacBook Air (`8086:0116`).

## Rules and errata the driver follows

| Rule | Reference | Where |
|---|---|---|
| At most 28 GS threads while Rendering Enabled is set, which is always | V2P1 4.2.1, "valid range is [0,27]" | `kLimits`. Measured against 60: 6 % slower with 4 vertices a thread, the same with 64 |
| VS entries: 24 to 256, GT1 to 128. GS: up to 256, GT1 254, in multiples of 4 | V2P1 1.4.7 | `kLimits`, `emit_urb()` |
| Before the VS takes URB space of the GS: a split without GS entries and a dummy draw | V2P1 1.4.7 | `emit_gs_fence()` |
| After the graphics voltage was 0 (power up, S3, S4), before all other draws: one point with a null target and a depth test that always passes (BK83, BJ84) | V2P1 chapter 8 | `power_up60()`, sent by `request_batch()` |
| The size of buffer textures comes from the driver, as `resinfo` returns 1 for them | V4P1 2.12 | `kTexSizes`, `push_data()` |
| Fence registers keep their values over a reset of the engines, "unless a full chipset reset is performed" | V1P2 | `fences_clear()` when the driver stops, and at the start |
| Tile formats: blitter "Linear and X-Major only", display no Y, sampler and render engine all, "TileY is the fastest" | V1P2 4.5.5 | `color_layout_hook()`, `tiles_2d()` |
| Formats of 128 bits "cannot be Tiled Y when used as render targets" | V4P1, formats | `HwCaps::max_tiled_bytes` |
| One kernel when the program runs for samples; with a mask only 16 lanes; with computed depth of pixels only 8 | V2P1 7.7.1, V4P1 3.9.9.2.1 | `emit_pixel()`, `compile_fragment()` |

**Sample shading.** With MSDISPMODE_PERSAMPLE a thread of 16 lanes has the four samples of one subspan, one of 8 lanes two of them from the
Starting Sample Pair Index in R0.0 on (V2P1 7.7.2.2, 7.7.3.1). Where depth and a mask are both written, the two rules for the message
exclude each other for pixels, so the program runs for samples, also when nobody asked for that. The payload has the coverage of a
pixel only as the lit slots of its samples (R1.7), so reading the mask asks for runs for samples, too.
That alone moves no position: `gl_FragCoord` and inputs without a qualifier stay at the pixel centre (`Program::at_sample`). A second colour for
blending needs messages of 8 lanes: programs that write it together with a mask are refused. Without a pixel interpolator, values at other places
of a pixel come from the barycentrics: divided by W they are linear in the window, so the differences within the subspan give them at any offset.

**Border colour of 3D textures.** The manual says that with `TEXCOORDMODE_CLAMP_BORDER` for the third coordinate samples outside the
map "will clamp to 0 instead of boarder color" (V4P1 2.11.3.1.1). The HD 3000 of the MacBook Air returns the border colour there,
nearest and linear, also half of it at the edge, for RGBA8, RGB8 (alpha 1) and RGBA32F. So the driver does nothing about it.

## Sampler and surfaces (V4P1 chapter 2)

| Feature | Manual | Driver | Gap |
|---|---|---|---|
| Cube arrays | 2.11.2.1.1: SURFTYPE_CUBE "Defines a cube map or array of cube maps"; Depth "[DevSNB+]: ... [0,84], indicating the number of cube array elements"; V1P1 7.18.4.3: stored as a 2D array of 6N; array index `ai` in 2.12.1.3.1 | same, host tests only | none |
| Shadow on cubes and cube arrays | sample_c supported, not with I24X8, L24X8, A24X8, I32, L32, A32. Messages above 11 registers need SIMD8 | same | none |
| Sizes | 2.2.1: 8192 for 1D, 2D, cube; 2048 for 3D; 512 layers; 14 levels | same | none |
| Buffer textures | pitch up to 2048 bytes, 1 to 2^27 entries | offered | none |
| Multisampling | 1 or 4; not above 64 bpp, not BC or YCRCB; tiled only | same | none |
| Filters | nearest, linear, anisotropic 2 to 16 (not 3D), mono; LOD bias S4.6, LOD [0,13] | 16x | none |
| Wrap modes | wrap, mirror, clamp, cube, border, mirror once | offered | none |
| Shadow comparison | 8 functions | offered | none |
| Samplers per stage | index U4, so 16; header pointer "Ignored" on DevSNB | 16 units | none |
| Textures per stage | binding table index 0 to 255 | 16, coupled to samplers | more textures than samplers possible |
| Channel swizzle | no field. L, I, A, LA formats are native (2.11.2.1.3) | swizzled in the shader | native formats for the common cases |
| gather4 | "[DevSNB]: The Surface Format must be a format that consists of a single channel"; not integer; 2D and cube; mip filter NONE; erratum for MIRROR | four samples | **native path unused** |
| Gather with comparison or offset registers | no messages | emulated | none |
| Offsets | -8 to 7, the same for all pixels of a message | used | none |
| sample_d with comparison | no opcode, although the text describes it | emulated | none |
| LOD, resinfo, sampleinfo, ld | present | texture_query_lod offered | none |
| sample + killpix | 2.12, message | not used | chroma key only, low value |
| sample_8x8, deinterlace | video processing | not used | for video only |
| Palettes, FXT1, YCrCb sampling, MONO8 | present | not offered | low value, except YCrCb for video |
| Render target rotation 90/270, X/Y offset, vertical line stride | in SURFACE_STATE | rotation not used | useful for rotated displays and fields |
| Y tiling | undefined for targets of 128 bpp | max_tiled_bytes 8 | none |
| Null surface | reads "all zeros"; the docs record that an OWord read never returned | avoided | manual and measurement differ |
| Cache control per surface (MOCS) | V1P1 3.6.1: from GTT, not LLC, LLC | GTT entry decides | none |

### Formats (S sampled, F filtered, RT target, B blended, VB vertex, SO stream output)

| Format | Manual | Driver |
|---|---|---|
| RGBA32F; RGBA32I/UI | S F RT B VB SO; S RT VB SO | same |
| RGB32F; RGB32I/UI | S F VB SO; S VB SO | vertices and texel buffers |
| RGBA16 UNORM/SNORM/F; I/UI | S F RT B VB; S RT VB | same |
| RG32F, R32F; their integers | all; S RT VB SO | same |
| RGBA8, BGRA8, sRGB | S F RT B | same |
| RGB10A2; RGB10A2UI | S F RT B VB; S RT VB | same |
| RGB10 SNORM A2 | S F VB | not offered |
| R11G11B10F | S F RT B VB | same |
| BGR10A2 | S F RT B | not offered |
| RGB9E5 | S F | same |
| L, I, A, LA 8/16/32 | S F, partly shadow | not used, swizzled in the shader |
| B5G6R5, B5G5R5A1, B4G4R4A4 | S F RT B | see render_fmt.cc |
| 8/16 bit three-component and scaled | VB | partly offered |
| R64 to RGBA64 FLOAT | VB, converted on fetch, 64 bit alignment | not offered; useless without doubles in the EU |
| BC1 to BC5 | S F | same |
| BC6H, BC7, RAW | absent | off, right |

## Rasterizer, pixel pipeline, output (V2P1 chapters 5 to 8)

| Feature | Manual | Driver | Gap |
|---|---|---|---|
| Viewports | CLIP, SF, CC viewports and scissors are arrays of up to 16 (5.3.1.2, 6.4.2, 6.4.3, ch. 8); index in the VUE header, "one of a possible 16 sets" | same | none |
| Layer and viewport without GS | header DW1 and DW2; "The GS unit (even if disabled) will read back this value for all vertices exiting the GS stage" | offered | none |
| Cull distance | 5.3.1.1: "User Clip Distance Cull Test Enable Bitmask ... DX10 allows simultaneous use of ClipDistance and Cull Distance test of up to 8 distances" | offered | none |
| Provoking vertex | selectable in CLIP and SF | offered | none |
| Lines, points | line width U3.7, to 7.99; points 0.125 to 255.875; stipple, last pixel | offered | none |
| Fill modes | solid, wireframe, point for each face | offered | none |
| Depth offset clamp | Global Depth Offset Clamp in 3DSTATE_SF | offered | none |
| Conservative rasterization | no hit in the whole volume | no | none |
| Sample shading | MSDISPMODE_PERSAMPLE; table in 7.4.1 lists one run per sample; Starting Sample Pair Index, sample barycentrics, position offset | offered, see above | none |
| Sample mask in and out | 3DSTATE_SAMPLE_MASK (4 bits); oMask, "Errata [DevSNB+]: When Pixel Shader outputs oMask, this message type is not supported: SIMD8" | offered, 16 lanes only | none |
| Sample positions | programmable in U0.4 for each sample, 3DSTATE_MULTISAMPLE | fixed table | GL_ARB_sample_locations possible in part [inference] |
| Alpha to coverage and to one, dithering | 8.1.1 | offered | none |
| Alpha test | in the colour calculator | done in the shader | works; native possible |
| Dual source blending | SIMD8 messages | offered | none |
| Independent blending | 8 BLEND_STATE entries | offered | none |
| Logic op | 8.1.11: "only supported on *_UNORM surfaces (excluding _SRGB variants)" | other kinds declined; sRGB targets not told apart in the check | look at sRGB |
| Depth formats | D32F_S8X24, D32F, D24S8, D24X8, D16 | offered | none |
| Depth bounds | absent | no | none |
| HiZ | 7.5.5: not with the combined depth/stencil formats; separate stencil "[DevSNB]: must be set to the same value" as HiZ | textures: both, with separate stencil; 4 samples and linear surfaces: combined formats | not yet run |
| Fast depth clear, resolves | 7.5.3.1 and following, 3DSTATE_CLEAR_PARAMS | `emit_hiz60()` | not yet run |
| HiZ restrictions | not with antialiased lines; GT1 P0 errata with centroid at 4 samples; no LOD field, so one buffer per level; "[DevSNBCO+]" 0x2084[7] | obeyed, no HiZ with 4 samples | host tested |
| Framebuffer fetch | Media Block Read, Render Target UNORM Read | no | GL_EXT_shader_framebuffer_fetch conceivable [inference] |

## Memory writes from shaders (V4P1 chapter 3)

Messages for Sandy Bridge (3.9.2.1.1): OWord block, unaligned and dual block; media block; DWord scattered read and write;
DWord atomic; render target write; render target UNORM read and write; streamed vertex buffer write. Absent: typed and untyped
surface messages, byte scattered, scratch block, memory fence.

| Question | Manual | Driver | Gap |
|---|---|---|---|
| Which stages may write | No restriction by stage found [inference from absence]. 3.3: "Prior to End of Thread with a URB_WRITE, the kernel must ensure all writes are complete by sending the final write as a committed write for all non-pixel shaders". V2P1 4.5 lists for the GS "data written to memory buffers via the DataPort" | compute and fragment shaders, no capability offers the latter yet | VS and GS: no extension of the HD 3000 needs them, their limits stay 0 |
| Atomics | 3.9.8: add, sub, inc, dec, min, max, signed min and max, exchange, compare and exchange, and, or, xor; 8 lanes; 32 bit | same stages | no float, no 64 bit in hardware |
| Ordering | 3.4: in order from the same thread | | no fence message; commit writes do it |
| Image writes | 3.9.9.2.1: "101: SIMD8_IMAGE_WR: SIMD8 2D/3D Image Write ... [DevSNB Only]"; buffers to 8K elements; one layer per message; pixel shader threads only. From a compute thread it wrote nothing on the HD 3000 | raw writes, packed by the shader | formats converted by hardware possible |
| Stores below 32 bits | no message | read, modify, write | none |
| Helper pixels | R1.7 pixel mask, "not a duplicate of the Dispatch Mask"; scattered and atomic messages must use it | same | none |
| Early depth | 7.5.2: on DevSNB+ "always enabled", no bit to turn it off | | see below the table |

**Can the depth test be late?** The early test has no disable bit and is called "only a performance feature". Only a shader with
Computed Depth prevents early rejection ("the WM unit can't make any decisions based on the WM-interpolated depth value").
Kill Pixel prevents early writes of depth, not early rejection. For the stencil test the manual is silent. So a storing shader without
`early_fragment_tests` would have to write its own interpolated depth, which costs speed and needs SIMD8 messages [inference].
In the other direction nothing guarantees the early test: the WM "will attempt to discard". `early_fragment_tests` may need
a test in the shader or cannot be promised [inference].

Measured on HD 3000 with a probe that offers stores, 1024 pixels with one store each, without `early_fragment_tests`:

| Shader | Tests pass, or no colour mask | Depth test fails | Stencil test fails |
|---|---|---|---|
| plain, or with `discard` | 1024 | 0 | 0 |
| writes its own depth | 1024 | 1024 | 0 |
| OpenGL asks for | 1024 | 1024 | 1024 |

What the driver does about it. Nothing offers stores in fragment shaders yet. When they come, only fragment shaders get
storage slots (`HwCaps::vertex_storage` false, `kPipeFeat2FragmentStorage`); the other stages read storage buffers through
constant buffers and storage images through texture units, as before:

| Draw | What it takes |
|---|---|
| No depth or stencil test that can fail | nothing |
| `early_fragment_tests` without `discard`, sample mask or alpha to coverage | nothing, as far as measured; the manual does not promise the early test |
| `early_fragment_tests` with one of these | the tests run in the shader, before the rest of it |
| Depth test can fail | the shader writes its interpolated depth (`HwCaps::early_rejects`, `write_own_depth()` in gpu/core/shader) |
| Stencil test can fail | the tests run in the shader, after the rest of it |

- With 4 samples, computed depth has restrictions on the dispatch width per pixel (V2P1 3DSTATE_WM), and the interpolated depth is
  one value for all samples. Such draws run per sample, which GL 4.6 allows (7.13.1: 1 to N invocations for N covered samples).
- Computed Depth must be off without a depth buffer (V2P1 3DSTATE_WM).
- The depth in the payload is the one of the fixed function to the last bit, measured with `dbits` for 24 and 32F bits (see
  intel-gen6.md). 16 bits are not measured yet.

**Tests in the shader** (`test_fragments()` in gpu/core/shader/fragtest.cc, `shader_tests()` and `bind_tests()` in render_pipe.cc).
`sendc` is "executed only when all the dependent threads in the TDR register are retired" (V4P2 8.3.45), and the WM "keeps a
scoreboard of pixels being processed in outstanding PS threads in order to guarantee in-order rasterization results" (V2P1 7.1). So
overlapping fragments run what follows a data port read sent with `sendc` in the order of their primitives:

- The depth buffer is a raw buffer of the shader and not bound for the fixed function. HiZ is resolved before and invalid afterwards.
- Stencil in W tiles next to native depth is copied into one buffer with it before the draw, and back after it.
- With 4 samples the shader runs for each of them. Sample mask and alpha to coverage after the shader are part of the tests.
- Depth is rounded to floor(z * (2^n - 1) + 0.5). 32 bit floats do not hold that product, so the shader takes z * 2^n, which is
  exact, in a whole and a fractional part and compares the fraction with z.
- Without `early_fragment_tests` PS_DEPTH_COUNT should see the fragments that the shader did not discard [inference]. With it the
  shader counts in memory, as a later `discard` does not change an occlusion query.
- Such a draw cannot share a batch with others that use the same depth buffer. `shader_tests` in /dev/fb0/ctl counts them.
- Fragments that fail the tests end in `Op::kDemote`: they leave the flag of live pixels and go on as helpers, so their neighbours
  keep derivatives and texture LOD. A `discard` in a program with loops halts only the pixels it hits.

Measured on HD 3000 with a probe that ran the same tests in hand written shaders. The order was right in all cases, also with 4
samples per pixel; without `sendc` 27 and 47 texels were wrong. Milliseconds for draws of overlapping triangles:

| Draw | Fixed tests, no store | Store, no test | Store, tests in the shader | The same with `sendc` |
|---|---|---|---|---|
| 40 full screen | 6.5 | 70.0 | 94.1 | 93.7 |
| 20000 of 8 pixels | 4.96 | 6.78 | 12.03 | 11.95 |
| the same within 128 x 128 | 3.90 | 6.79 | 8.06 | 8.10 |
| 2000 of 80 pixels | 5.15 | 18.77 | 39.02 | 40.08 |

`test_fragments()` itself has run in the interpreter and in the simulator, but not on hardware yet.

**The stall between draws.** `emit_geometry_stages()` sends a depth stall after 3DSTATE_VS for the constants of the vertex
shader, with the CS stall and the write that V2P1 1.7.4.1 wants before a depth stall. So no two draws of a batch overlap. The
manual has no such requirement: neither 3DSTATE_CONSTANT_VS (V2P1 3.2.1.4) nor 3DSTATE_VS mentions a flush or stall. Whether it
is needed, and for which draws, has to be measured.

**Helper and killed pixels.** The payload has the pixel mask twice. The first one "must not be modified by the Pixel Shader
kernel"; the copy "can be modified as the pixel shader thread executes in order to turn off pixels based on kill instructions"
(V2P1, pixel shader payload, R1.7). A flag starts with the copy and loses the killed pixels, writes and atomics run where it is
set. The shader runs without colour writes too (3DSTATE_WM, Thread Dispatch Enable).

**Barriers.** What the manual says about the caches:

| Passage | Content |
|---|---|
| V4P1 3.3 | a write can return a commit; a committed write "cannot be passed by another read or write issued subsequently" |
| V4P1 3.4 | one thread's reads and writes are in order; software has to order different threads |
| V2P1 1.7.4.1 bit 12 | Render Target Cache Flush: the render cache is in memory before the synchronization point completes |
| V2P1 1.7.4.1 bits 10, 4, 3 | texture, address based vertex and constant cache: invalidated "at the top of the pipe i.e. at the parsing time" |
| V2P1 1.7.4.1 bit 1 | Stall At Pixel Scoreboard: "the render cache is not flushed even if Write Cache Flush Enable bit is set" |
| V2P1 1.7.4.2.3 bit 20 | the stall waits "until the pipe is completely flushed" and needs another bit, of which bit 12 is one |

What follows from it [inference]:

- `memoryBarrier()` in a shader waits for the commits of the thread's writes. Other threads read them through the same render
  cache, so `coherent` and `volatile` loads must not go through the sampler or the constant cache.
- `glMemoryBarrier()` takes two PIPE_CONTROL: one with bits 20 and 12, then one with the read caches that the barrier bits
  name. In a single one the read caches would be invalid before the writes are in memory. Bit 1 must not be in the first.
- Between two draws that store to the same buffer without a barrier OpenGL promises no order, so nothing is needed.

What the driver does: a draw that reads or writes a range which an open draw writes starts a batch, whether there was a barrier or
not. Every batch starts with both PIPE_CONTROL (`emit_base()`), so `glMemoryBarrier()` needs nothing of its own. A pixel shader
does not wait for its writes at the end, V4P1 3.3 asks for that of "all non-pixel shaders".

## Compute through the media pipeline (V2P2)

| Feature | Manual | Driver | Gap |
|---|---|---|---|
| Threads | V1P1 3.2.1.1: GT2 12 EUs with 5 threads, GT1 6 with 4: 60 and 24 | same | none |
| Invocations per group | no limit in the manual; the EU has a 32-bit dispatch mask and two 16-bit flag subregisters (V4P2) | 1024: several sets of 16 a thread above 960 / 384 | none |
| Barrier | MEDIA_GATEWAY_STATE 1.7.5: 16 barriers, thread count to 60 | used | none |
| Shared memory | no field in the interface descriptor (1.7.4) | 64 KB in a buffer | none possible |
| Dispatch | MEDIA_OBJECT 1.7.7; MEDIA_OBJECT_WALKER 1.7.9 [DevSNB+]: local and global loops, scoreboard | MEDIA_OBJECT for each thread | **walker unused** |
| Constants | CURBE; inline data to 504 DWords; indirect data from memory | CURBE and inline | indirect data unused |
| Child threads | 1.5.1, queue of 8 | not used | no need seen |
| Indirect dispatch | no command reads the counts | CPU reads them after an idle wait | avoidable, see below the table |
| Scratch | 1 KB to 12 KB per thread [DevSNB] | own scratch; docs record the field as unusable | manual and measurement differ |

**More than 960 invocations.** GL 4.3 asks for 1024: 18 invocations per thread on GT2, 43 on GT1. 32 lanes give 1920 and 768,
so GT1 would still be short. The compiler runs several sets of 16 one after the other in a thread, split at the barriers
(`lower_cs_sets()`).

**Indirect without the CPU** [inference]: a first thread reads the counts and writes a batch with MEDIA_OBJECT, walker or 3DPRIMITIVE commands,
which the ring starts after a flush. The same serves indirect draws, whose commands libGL reads with the CPU today.

## Vertex fetch, geometry shader, transform feedback (V2P1 chapters 1 to 4)

| Feature | Manual | Driver | Gap |
|---|---|---|---|
| Vertex buffers | 33 buffers, 34 elements, pitch to 2048, step rate U32 | offered | none |
| Instancing, base instance, base vertex | StartInstance and BaseVertex in 3DPRIMITIVE | offered | none |
| Primitive restart | 2.2.1: only the largest index of the type; "DevSNB: N" for fans, quads, quad strips, polygons, line loops | other cases converted | none |
| Edge flags | VERTEX_ELEMENT_STATE: "not supported for QUADLIST" | one polygon for each quad, indices by the CPU | none |
| VUE size | 1.4.7: entry of 1 to 5 rows of 1024 bits | max_vs_rows 10 | none |
| Constants | 3DSTATE_CONSTANT_*: four buffers, 1 to 3 with "GraphicsAddress[31:5]", buffer 0 by INSTPM; sum at most 32 registers in VS, 64 in GS and PS | copied by the CPU or pulled | **push from GPU memory** |
| GS limits | 1024 primitives; stream output 3066 vertices per thread (V4P2 2.4.4.1) | 256 vertices | above GL's minimum |
| GS instances | no hardware support | loop in the shader | none |
| Stream output | 4.2.1.1: four indices with maximum; 4.5.3: four buffers or one with 16 elements; formats of 32 bits | offered | none |
| Vertex streams | four indices, but one pair of counters, SO_NUM_PRIMS_WRITTEN and SO_PRIM_STORAGE_NEEDED | 1 | streams 1 to 3 need counters in the shader [inference]; part of GL_ARB_gpu_shader5 and GL_ARB_transform_feedback3 |
| Draw transform feedback | 3DPRIMITIVE "Internal Vertex Count Project: DevSNB:B+", loaded by 3DSTATE_GS_SVB_INDEX | CPU reads the count | **GPU path unused** |

## Queries and the command streamer

| Feature | Manual | Driver | Gap |
|---|---|---|---|
| Occlusion, timestamps | PIPE_CONTROL: PS_DEPTH_COUNT, TIMESTAMP | offered | none |
| Pipeline statistics | V2P1 1.6.7: IA vertices and primitives, VS, GS, CL, PS invocations, GS and CL primitives | CL and SO counters only | **missing**; compute invocations have no counter, count them in software |
| Overflow of feedback | SO_PRIM_STORAGE_NEEDED against SO_NUM_PRIMS_WRITTEN | | **missing** |
| Conditional rendering | MI_CONDITIONAL_BATCH_BUFFER_END [DevSNB+], V1P1 table 5-3; no MI_PREDICATE | decided by the CPU | GPU path possible [inference], semantics are in V1P3 |
| Semaphores, performance counters | MI_SEMAPHORE_MBOX, MI_REPORT_PERF_COUNT | not offered | tools |

## Execution units (V4P2)

| Feature | Manual | Driver |
|---|---|---|
| Doubles, 64-bit integers | 4.2 "The largest numerical data type has 32 bits" | off, right |
| Half float | 7.5.2 restricted, deprecated; no f16to32 | pack and unpack with integer operations |
| Integer division | math INT DIV, quotient and remainder, not in 16 lanes | native |
| Wide multiply | mach, 32 x 32 to 64 bits through the accumulator | enough for umulExtended |
| Bit fields | no bfe, bfi, bfrev, fbl, fbh, cbit, addc, subb; lzd exists | all GLSL functions can be emulated |
| LOG | no precision given. Measured over all mantissas of 15 exponents: 3.02 ulp, and 4.58 for log(); GLSL allows 3 | the exponent and a polynomial: 1.30 and 2.08 ulp. Haswell measured the same way: 0.91 and 1.70 ulp, LOG is used |
| mad, lrp | float, three sources, align16 | mad native |
| Denormals | "[DevSNB] Denorms are flushed to sign-preserved zero"; IEEE and ALT mode | flushed |
| Scratch | 1 KB to 2 MB for each 3D thread | used |
| Shader clock | GetTimeStamp of the gateway [DevSNB+] (1.1) | not offered |
| URB | "neither the CPU nor EU threads can read the URB directly" (2.1) | |

## Page tables and zero copy

| Feature | Manual | Driver | Gap |
|---|---|---|---|
| GTT entries | V1P2 2.2.2: uncached or LLC, 40-bit addresses | both supported (gtt.cc) | none |
| Snooping | 4.6.2: system memory pages are "snooped, therefore coherent with the processor cache, must not be accessed through the Dev2_GM_Address range by the CPU" | used for readback and staging | **user pages for textures, vertices, constants possible** |
| What cannot live there | depth buffers "can only be mapped to Main Memory (uncached)"; the same is noted for tiled surfaces (V2P1 7.5.5) | | tiled surfaces still need one copy |
| PPGTT | 2.3: two levels, 4 and 32 KB pages, to 2 GB | not used | possible, but 2.3.4: the TLB does not separate it from the GGTT, "s/w will overlap the entire PPGTT and GGTT"; so no isolation between processes [inference] |

## Tessellation: facts

- No hull or domain stage; patch lists "DevSNB: N" (V2P1 2.2.1).
- A GS thread makes at most 1024 primitives. A triangle patch at level 64 has several thousand, so one thread cannot do it [inference].
- Media threads can write vertex and index buffers, but not while the 3D pipeline runs (V2P2 1.1).
- [inference] Likely way: control shader and tessellator as compute, then a normal indexed draw with the evaluation shader as VS.
  It needs the GPU-written draw of "Compute", or the CPU waits for each draw.

## Where the manual contradicts itself or what was measured

1. Surface pitch: field U17 in bytes minus one (128 KB), text "[0, 524287] -> 512KB" (V4P1 2.11.2.1.1).
2. sample_d with comparison is described but has no opcode (V4P1 2.12).
3. Separate stencil is Tile Y in V2P1 7.5.4.1 and W-major in V1P2 4.5.2.1. Measured: W-major.
4. Pixel shaders with oDepth must use SIMD8 messages, with oMask must not (V4P1 3.9.9.2.1). Only the first rule is limited to
   runs for pixels, so both together are possible in runs for samples [inference].
5. Render target writes from threads not started by the 3D pipeline: the descriptor has a rule for them (V4P1 3.9.9.2.1), 3.9.9 calls
   them undefined. Measured: an image write of a compute thread does nothing.
6. PrimitiveID of quads: table 2.5.13 gives one for each quad, our measurement counts triangles.
7. The opcode table of V4P2 lists `dim` with a double immediate, but no such type exists.
8. The media scratch field and reads from a null surface did not work as described (docs/intel-gen6.md).
