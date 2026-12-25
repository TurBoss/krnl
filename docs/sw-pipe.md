# Software pipe

Copyright (C) 2026 René Rebe <rene@exactco.de>

The shared software renderer of gpu-srv and the drivers (`gpu/core/util/sw_*`); [the 3D interface](gpu-3d-interface.md#software-pipe)
describes how it draws.

## Conformance

Results follow GL 4.6 and Vulkan 1.3 as docs/coding-style.md asks; each deviation kept is listed with its reason and
what a fix would cost.

### Fragments, textures and pixels

Audited against GL 4.6 core and compatibility (GL 2.1 for fixed function) and Vulkan 1.3 where libvk shares the code;
tests/host/swpipe-test/frag_conf.inc and tests/host/gl-glsl-test/conf_tests.inc check the results from the spec text.
Conformant without change: rgb9e5 and r11g11b10 packing, unorm and snorm conversions, sRGB decode and encode
(section 17.3.7), BC1 to BC3 decoding, depth clamping (section 17.3.4), stencil with fewer bits and the clamped
reference, front facing of points and lines, cube face selection, the clamped shadow reference of fixed-point depth,
array layer rounding, the GL_CLAMP wrap mode and magnification at λ ≤ 0 (GL 4.6 compatibility has no switch point
c, the c = 0.5 of GL 2.1 is gone). Out-of-range border colours of fixed-point textures are not clamped:
their result is undefined (section 8.14.2). libGL's CPU pixel paths (TexImage, ReadPixels, GetTexImage,
CopyPixels, pixel store and transfer) keep no deviation.
The native ROP code (sw_pipe_rast_jit: colour, depth, vertex fetch and 2D texel paths) rounds float and unorm
conversions exactly as the interpreter, in float arithmetic without doubles; tests/host/swpipe-test/jit_conv.inc
compares both bit for bit.

Kept deviations:

- **Anisotropic filtering**: TEXTURE_MAX_ANISOTROPY is accepted, the footprint stays isotropic. Section 8.14 says the
  GL "should" account for anisotropy and leaves the scheme to the implementation. Fix cost: up to 16 bilinear or
  trilinear taps per lane on the hottest path of the renderer.
- **Dithering**: GL_DITHER has no effect; section 17.3.8 leaves the algorithm open, including none.
- **Scaled NEAREST blits of 8888 and 565 colour**: sw_2d steps in 16.16 fixed point with a 1/1024 bias, so a texel
  can be the neighbour of the exact one for scale factors that are not exact in 16 bits. Section 18.3.1 names only the
  "method of interpolation"; the generic blit path takes the texel under the pixel center. Fix cost: wider steps in
  the 2D JIT, which the 2D paths share.
- **Shader LOD bias beyond the limit**: the bias operand of TXB is added to the sampler's bias without the common clamp
  to ±MAX_TEXTURE_LOD_BIAS of equation 8.6; libGL clamps the sampler's bias alone. Only shader biases above 15 differ.
  Fix cost: the API's limit (GL 15, Vulkan 16) as a field of pipe::Sampler.
- **Multisampled lines**: with multisample rasterization they are the parallelograms of aliased lines with the
  rounded width, not the rectangles of the unrounded width of GL 4.6 section 14.5.4. Fix cost: a line setup of its
  own for sample planes, and new references for every driver test with such lines.
- **Texture borders**: images with a border are stored without it, as Mesa's gallium drivers do; compatibility
  contexts sample the border colour instead of border texels. Not a performance choice: border texels would need a
  sample path of their own in sw_tex and in every driver. GL 3.1 and later core profiles have no borders.
