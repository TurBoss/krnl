# One 3D interface

Status: the steps at the end say what is done.

All 3D goes through the pipe commands (`GpuCmdOp::kPipe*`, 0x0200 and up). The triangle commands of the first drivers
(`k3d*`, `kTexUpload*`, `kTexCopy`, `kTexGenMips`, 0x0100 to 0x0115) and their hooks in `fb_drv.h` go away.

```
libGL, Vulkan --> pipe commands --> gpu-srv --> cards with shaders:    driver
                                            --> fixed-function cards:  shared T&L layer --> driver: triangles
                                            --> no 3D hardware:        software pipe
```

## What the cards offer

`PipeCaps::level` is `PipeLevel::kFixed` for a card without shaders. libGL then offers the GL 1.x version and the
extensions whose features the card reports, and no GLSL. The caps have masks for it: texture environment modes, blend
factors and equations, stencil operations, wrap modes and `kPipeFixed*` flags; formats are in `DrmOp::kFormatCaps`.
A client gets this level only when it asks with `kPipeCapsFixed` in `DrmOp::kPipeCaps`. For all others such a card has
the software pipe, as before.

What the hardware lacks is not drawn by a software rasterizer. The CPU only does the small things programs rely on:
vertex work, texture format conversion, mipmap reduction. A mode outside the caps uses the closest one of the hardware
and is logged once, with its name.

## Commands

Buffers, textures, samplers, targets, viewport, scissor, blending, depth, stencil, raster state, clears and draws are
the same for all cards. New is the state that takes the place of the shaders, in groups, so that a changed matrix does
not send the lights again:

| State | Contents |
|---|---|
| transform | modelview, projection and texture matrices, user clip planes |
| lighting | material, lights, light model, colour material |
| texture unit | combiner, scale, constant colour, texture coordinate generation |
| fragment | fog, colour sum, alpha test |
| point | size limits, attenuation |

The commands are 0x0225 to 0x022C in `include/abi/drm.h`. The server derives the normal matrix from the modelview. The
classic environment modes are combiner settings, which libGL chooses by the base format of the texture. The shade model
and the polygon and line stipple are in the raster state and `kPipeSetStipple`.

Vertex attributes have fixed locations (`kFixed*`): position, normal, colour, secondary colour, fog coordinate, texture
coordinates from 8 on. Cards with shaders never see this state, libGL generates their shaders from it as before.

## Shared T&L layer (`gpu/drivers/common/`)

Fetches the vertices, transforms, lights, generates and transforms texture coordinates, computes fog, clips, culls, and
turns wide lines, large points and polygon modes into triangles. It gives the driver batches of screen-space triangles
with 1/w, the render state, the fragment state and the bound textures. A driver needs:

- one draw function for these batches, `FbDev::draw_tris`,
- clears, texture upload and copies, as the pipe drivers have them,
- its caps.

Filled triangles end within 1024 pixels of the target (`tnl::kGuard`), so that the coordinates fit the hardware. A
batch says whether it has filled polygons: the polygon stipple applies to these only. The secondary colour is a separate
vertex colour; `tnl::color_with_spec()` adds it for cards that cannot do so after texturing.

Vertex work runs in gpu-srv, so clients on these cards share its CPU time. Vertex and index buffers of such clients are in
system memory. The server works on a command stream in turns of 4096 vertices and serves other clients in between, also
in the middle of a draw.

Render targets are textures, or the older VRAM surfaces. The driver places the textures. Vertex and index data is read
when the draw runs.

## Matrox

`state.h` makes register values of the state, `driver.cc` sends them. The G400 has two texture units with a combiner
each; GL_BLEND and some interpolations take both. The G200 has one unit with fixed modes. Vertices go through the WARP
where its microcode is loaded, otherwise through the trapezoid registers with corners on whole pixels, without fog, a
second texture, or stencil. Colour and depth buffer need the same pitch, a multiple of 32 pixels.

## Drivers

| Drivers | Change |
|---|---|
| matrox-mga, ati-radeon, intel-i915, amd-r300, amd-r600, intel-i965 | old hooks become the one draw function |
| nv-tesla, nv-fermi, amd-gcn, virtio-gpu | old hooks are removed, they have the pipe |
| intel-xe, intel-gen6 | none |

amd-r300, amd-r600 and intel-i965 have programmable hardware and can get shaders later.

## Steps

1. [x] State commands, caps, T&L layer with host tests against the software pipe
2. [x] matrox-mga, host-tested only; the old hooks stay until step 5
3. [ ] libGL sends the fixed-function state, its CPU vertex path and the second copy of textures are removed
4. [ ] The other fixed-function drivers
5. [ ] tri3d uses OpenGL; old commands, hooks and their handling in gpu-srv and the pipe drivers are removed

Before and after: Quake timedemo on every card at hand, gltest, glsuite.

## GPU resets

A reset takes all queued work of an engine, also that of other clients. Each client learns about its own losses:

- `DrmOp::kResetStatus` writes a `DrmResetStatus`. Its counts only grow, so a context or device keeps those of its
  creation and compares. `DrmResp::size` of `kCsSubmit` is their sum, which needs no request of its own.
- guilty: only this client had work in the request that hung. innocent: its work was queued behind it. unknown: several
  clients shared the request, or the driver cannot tell. `kResetGpuDown`: the reset failed, nothing runs any more.
- A query or fence whose work was lost has `available` = `kPipeQueryLost`, and no value.
- libvk returns `VK_ERROR_DEVICE_LOST` from then on, until the application makes a new device. libGL goes on drawing;
  a sync object counts as signaled, a query result is 0. There is no GL_KHR_robustness yet.

Drivers take part with `FbDev::hw_work`, the request numbers of their engines, and call `FbDev::gpu_reset` after a reset
(intel-gen6, intel-xe). `WorkLog` in `gpu/gpu-srv/work_log.h` keeps which client has work in which request. A driver
without them returns `QueryState::kLost` for a query; its clients then see "unknown".

## Tests

- `gpu/gpu-srv/test/run_work_log.sh`: who is told what after a reset.

- `gpu/gpu-srv/test/run_fixed.sh`: server and T&L layer. Vertices against the GL 2.1 formulas in double precision,
  pictures against GLSL that does the same on the software pipe, split draws, two clients, random commands.
- `gpu/drivers/matrox-mga/test/run_mga.sh`: registers and vertices of the Matrox driver on a model of the card, pictures
  against the software pipe. The model shows errors in the state and in the use of the DMA buffers, not whether the
  register definitions are understood as the card does them.
