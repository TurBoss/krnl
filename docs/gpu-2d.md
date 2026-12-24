# 2D commands of gpu-srv

Copyright (C) 2026 René Rebe <rene@exactco.de>

Fills, copies, composition and batched text for clients of `/dev/dri/card0`. The comments in
`include/abi/drm.h` define the commands word by word; this page explains how to use them and where they run.

## Surfaces

A 2D surface is a buffer object created with `DrmOp::kGemCreate` and `kGemFlag2d`: width, height, `fmt` (`Fmt2d`)
and an optional row `pitch` in bytes. Surfaces of one command may have different pitches. The server places them
in VRAM when the GPU composites, else in system memory. Handle 0 is the visible framebuffer, in the screen's format (`kXrgb8888`, or the format of
its [depth](gpu-3d-interface.md#screen-depths): `Drm2d::fmt`).
Fixed-function colour buffers can be used as surfaces as well.

| Bits | Formats (little-endian pixel words) |
|---|---|
| 16 | `kRgb565` `kBgr565` `kXrgb1555` `kArgb1555` `kArgb4444` |
| 24 | `kRgb888` `kBgr888` (packed) |
| 32 | `kXrgb8888` `kArgb8888` `kXbgr8888` `kAbgr8888` `kXrgb2101010` `kArgb2101010` `kRgbx8888` (2D on the CPU, 3D as `kX8B8G8R8Unorm`) |
| 8 | `kA8`, `kRgb332` |
| 1 | `kA1` (leftmost pixel in bit 7; only masks and glyph atlases) |

A command can read a surface in another format of the same pixel size, for example a `kArgb8888` surface as
`kXrgb8888` to ignore its alpha (`fmts_2d()`). Palettized formats are not supported.

- **Upload:** `kTexWrite` with level and layer 0, packed rows.
- **Read-back:** `DrmOp::kReadPixels` with `kReadPixelsRaw` returns the surface's own format.
- **Client:** `user/common/drm2d.h` is a header-only C++ client for all of this.

`DrmResp::caps` reports `kDrmCapComposite` (the commands exist) and `kDrmCapCompositeHw` (a GPU executes them).

## Commands

| Command | Purpose |
|---|---|
| `kFillRect` | Solid rectangle in any format but `kA1`; alpha bits are cleared |
| `kBlit2d` | Copy; bits are kept between equal layouts, other formats are converted; overlap works like `memmove` |
| `kComposite` | Source surface or colour, optional mask, Porter-Duff operator, scaling, any number of rectangles |
| `kText` | Runs of glyphs from a `kA8` or `kA1` atlas |
| `kBlitMono1bpp` | One opaque 1 bpp bitmap carried in the command |

### Composition

- **Operators:** clear, src, dst, over, over-reverse, in, in-reverse, out, out-reverse, atop, atop-reverse, xor, add.
- **Alpha:** premultiplied, or straight with `kCompStraight`. The colour word scales the source: `0xAAffffff` is a
  global opacity, other values also tint it.
- **Sampling:** at pixel centres. Nearest, or bilinear with `kCompLinear`. Negative source sizes mirror.
  Positions are clamped to the source rectangle, so neighbours in an atlas never bleed in.
- **Overlap:** source and mask are read as they were before the command, also within one surface.
- **Errors:** the whole command is validated first. An invalid one returns an error and draws nothing.

Precision for one rectangle, in steps of the destination format:

| Operation | Largest error |
|---|---|
| `kSrc` without scaling between equal formats | 0 |
| `kClear`, `kSrc`, `kDst`, `kAdd` | 1 |
| Operators with other factors, text | 2 |
| With `kCompLinear` | 1 more |
| 5 and 6-bit sources into the 10-bit formats | 2 more |

The second step exists because a blend unit may round colour and factors to the precision of the target before
it blends. llvmpipe does so and was measured at up to 1.43 steps. The CPU path stays within 1 step.

Samplers may widen 5 and 6-bit channels to 8 bits by repeating the top bits, as the DG1 does. That is at most 2.9
steps of a 10-bit channel away from the exact value.

### Text

A run has a position, a foreground and a background colour. Its glyphs are either free rectangles of the atlas
(12 bytes each) or, with `kTextCells`, 16-bit cell numbers of a fixed grid (2 bytes each). `kTextBackground` paints the
cell first. The terminal sends one run per stretch of equal colours: a full 240x67 screen is one command of 33 KB.

Messages carry up to `kDrmShmMaxBytes` (64 KiB; 4 KiB on sparc, mips and 32-bit targets other than i386).

## Where a command runs

1. **2D hooks of the driver** for fills and plain copies (`hw_fill_rect`, `hw_blit_2d`, `hw_fill_area`, `hw_copy_area`).
2. **The programmable pipe** (`gpu/gpu-srv/draw2d.cc`, shaders in `draw2d_fs.cc`): built-in shaders are compiled once
   per variant and kept, all rectangles or glyphs of a command share one vertex stream. Client pipe state is not
   touched.
3. **The CPU** (`gpu/core/util/sw_2d.cc`) for drivers without a pipe and for the cases listed below.

| Driver | Fill, copy | Composite | Text |
|---|---|---|---|
| intel-gen6, Haswell | blitter, 1, 2 and 4 bytes per pixel, else 3D engine | 3D engine | 3D engine, `kBlitMono1bpp` on the blitter |
| intel-gen6, Sandy Bridge | blitter, 1, 2 and 4 bytes per pixel | CPU | blitter, opaque 1 bpp |
| intel-xe | blitter, 1, 2, 3 and 4 bytes per pixel | 3D engine | 3D engine, also `kBlitMono1bpp` |
| amd-gcn | hooks for 32 bpp, else 3D engine | 3D engine | 3D engine |
| [amd-rdna](amd-rdna.md) | compute for aligned screen fills and disjoint screen copies, else CPU | CPU | CPU |
| nv-fermi | hooks for 32 bpp, else 3D engine | 3D engine | 3D engine |
| nv-tesla | hooks for 32 bpp, else 3D engine | 3D engine for 8888 targets, else CPU | as composite |
| virtio-gpu (virgl) | host GPU on the screen, else CPU | host GPU on the screen, else CPU | as composite |
| virtio-gpu without VirGL | CPU; changed rows of the screen go to the host 60 times a second | CPU | CPU |
| matrox-mga, ati-radeon, amd-r300, amd-r600, intel-i915, intel-i965 | hooks for 32 bpp, else CPU | CPU; unscaled `kSrc` through the hooks | opaque 1 bpp through the mono hook, else CPU |
| number9-i128 | BITBLT at 1, 2 and 4 bytes per pixel | CPU; unscaled `kSrc` through the hooks | CPU |
| boot-fb, bochs-vbe | CPU | CPU | CPU |

Details and limits:

- **Packed 24-bit** surfaces are rendered as an `R8` target of three times the width, one colour per byte column.
  Above a third of the largest texture size (5461 pixels on most GPUs) they are drawn by the CPU.
- **Pitch:** a target needs a pitch that is a multiple of `FbDev::pipe_2d_pitch` (Intel 1, nv-tesla 64, nv-fermi 128,
  amd-gcn 256). The server's own choice always fits; a surface with another client pitch is drawn by the CPU.
- **Sources** that overlap the target, lie in system memory or cannot be sampled in place are copied to VRAM first.
- **nv-fermi** cannot render `B4G4R4A4`, so `kArgb4444` destinations use the CPU.
- **`kBlitMono1bpp`** into `kA8` takes the low byte of both colours; the pipe draws it like the other formats.
- **virgl** renders only to the front and back buffer. Offscreen 2D surfaces are in system memory.

`/dev/fb0/ctl` counts the commands executed by GPU and CPU in `draw_hw` and `draw_sw`.

## Programs and the server

`pid=` in `/dev/fb0/ctl` is the server. A program that polls `/proc/<pid>/status` learns when the server ends. Its successor
knows no surfaces: `term` opens `/dev/dri/card0` again, creates its surface and font and draws its cells.

Reads of handle 0 return the surface on the screen, whoever owns it, if the program may use the screen. When a program ends
that showed a surface, the screen goes back to what the program before it showed.

## libSDL

`SDL_Renderer` (`user/libsdl/sdl_render.cc`) draws into an offscreen surface with these commands and copies it to the
screen in `SDL_RenderPresent`. Blend modes NONE, BLEND and ADD are supported; MOD is refused because it is not a
Porter-Duff operator.

## Tests

- **`2dsuite`** (`tests/2dsuite`) runs on the target. It is not part of the images:
  ```
  make ARCH=x86_64 INTERACTIVE=1 build/x86_64/tests/2dsuite.elf
  ```
  It draws every operator, format, filter and text mode into offscreen surfaces and a window of the screen, reads
  the pixels back, and compares them with its own reference. The screen is restored. `-v` lists every check,
  `--bench` measures common operations. The last line is `[2dsuite] SUMMARY: N passed, M failed`.
- **Host test** `tmp/2d-test` (not committed, like the other host tests) runs random and edge cases through six
  device models and the software pipe against an independent reference.
