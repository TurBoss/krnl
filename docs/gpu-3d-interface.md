# One 3D interface

Status: design, the steps at the end say what is done.

All 3D goes through the pipe commands (`GpuCmdOp::kPipe*`, 0x0200 and up). The triangle commands of the first drivers
(`k3d*`, `kTexUpload*`, `kTexCopy`, `kTexGenMips`, 0x0100 to 0x0115) and their hooks in `fb_drv.h` go away.

```
libGL, Vulkan --> pipe commands --> gpu-srv --> cards with shaders:    driver
                                            --> fixed-function cards:  shared T&L layer --> driver: triangles
                                            --> no 3D hardware:        software pipe
```

## What the cards offer

`PipeCaps::level` is `PipeLevel::kFixed` for a card without shaders. libGL then offers the GL 1.x version and the
extensions whose features the card reports, and no GLSL. Caps needed in addition: texture environment modes, blend
factors, depth and stencil formats, non-power-of-two textures and mirrored repeat.

What the hardware lacks is not drawn by a software rasterizer. The CPU only does the small things programs rely on:
vertex work, texture format conversion, mipmap reduction. A mode outside the caps uses the closest one of the hardware
and is logged once, with its name.

## Commands

Buffers, textures, samplers, targets, viewport, scissor, blending, depth, stencil, raster state, clears and draws are
the same for all cards. New is the state that takes the place of the shaders, in groups, so that a changed matrix does
not send the lights again:

| State | Contents |
|---|---|
| transform | modelview, projection, normal and texture matrices, user clip planes |
| lighting | material, lights, light model, colour material, shade model |
| texture unit | environment mode, combiner, scale, constant colour, texture coordinate generation |
| fragment | fog, colour sum, alpha test |

Vertex attributes have fixed locations: position, normal, colour, secondary colour, fog coordinate, texture
coordinates. Cards with shaders never see this state, libGL generates their shaders from it as before.

## Shared T&L layer (`gpu/drivers/common/`)

Fetches the vertices, transforms, lights, generates and transforms texture coordinates, computes fog, clips, culls, and
turns wide lines, large points and polygon modes into triangles. It gives the driver batches of screen-space triangles
with 1/w, the render state, the fragment state and the bound textures. A driver needs:

- one draw function for these batches,
- clears, texture upload and copies, as the pipe drivers have them,
- its caps.

Vertex work runs in gpu-srv, so clients on these cards share its CPU time. A draw is split into batches, so that one
client does not hold up the others for long.

## Drivers

| Drivers | Change |
|---|---|
| matrox-mga, ati-radeon, intel-i915, amd-r300, amd-r600, intel-i965 | old hooks become the one draw function |
| nv-tesla, nv-fermi, amd-gcn, virtio-gpu | old hooks are removed, they have the pipe |
| intel-xe, intel-gen6 | none |

amd-r300, amd-r600 and intel-i965 have programmable hardware and can get shaders later.

## Steps

1. [ ] State commands, caps, T&L layer with host tests against the software pipe
2. [ ] matrox-mga
3. [ ] libGL sends the fixed-function state, its CPU vertex path and the second copy of textures are removed
4. [ ] The other fixed-function drivers
5. [ ] tri3d uses OpenGL; old commands, hooks and their handling in gpu-srv and the pipe drivers are removed

Before and after: Quake timedemo on every card at hand, gltest, glsuite.
