# Intel Gen6 to Gen7.5 driver (`intel-gen6`)

`gpu/drivers/intel-gen6` drives integrated Intel graphics between G45 (`intel-i965`) and Broadwell. The generations
share the GTT format, ring buffer submission, the blitter and vec4 vertex shaders; Gen8 changes all of them.

| Chip | verx10 | State |
|---|---|---|
| Haswell GT1 to GT3, ULT, ULX | 75 | 2D and display, tested on `8086:0a26` (HD 5000) |
| Ivy Bridge, Bay Trail | 70 | no PCI IDs yet: the display differs |
| Sandy Bridge | 60 | no PCI IDs yet: display, 3D state and shader messages differ |

Facts come from Linux i915 (`gt/intel_ring_submission.c`, `gt/intel_ggtt.c`, `gt/gen6_engine_cs.c`, `display/`).

## Memory (`gtt.cc`)

- BAR0: registers in the lower half, GTT entries (32 bits each) in the upper half. BAR2: CPU aperture, 256 MiB here.
- `FbDev::pixels` starts at the firmware framebuffer, whose entries stay. Behind it the aperture maps the rest of
  stolen memory and then system memory, at most an eighth of it.
- Pool entries are uncached: the display does not see the last level cache. The pages are flushed from the CPU caches
  first, as dirty lines would overwrite them later.
- Rings, status page and the readback buffer live behind the aperture with cached entries. They are coherent with the CPU.

## Engines (`ring.cc`)

- Each hook writes its commands and moves the tail. A fence (`MI_FLUSH_DW` with a status page write) is only emitted
  when somebody waits. Gen7 repeats the write 32 times, as i915 does, because the flush can be announced too early.
- A fence that does not arrive within 2 s dumps the engine registers and resets that engine alone.
- The driver holds forcewake while it runs and requests the highest clock (RP0).

## Blitter (`blt.cc`)

- 8, 16 and 32 bpp fills and copies, 1 bpp text, pixel reads through a cached buffer.
- The engine orders overlapping copies within one surface itself, in all 8 directions.
- Rows of `XY_MONO_SRC_COPY_IMMEDIATE` are padded to 16 bits, the command to 8 bytes.
- The self-test at the start checks all of this with the CPU. What fails stays on the CPU.

## Display (`display.cc`)

- The driver keeps the pipe, link and timing of the firmware. It shows the native size of the panel; smaller modes go
  through the panel fitter, which keeps their shape.
- The plane is off while size and fitter change. IPS and the LP watermarks are switched off before that.
- Page flips write `DSPSURF`; with vsync they wait for `DSPSURFLIVE`.
- Open: link training and mode setting from cold, HDMI and DisplayPort hotplug, backlight, EDID of the panel.

## Next: 3D

1. Render ring with `PIPE_CONTROL` fences and workarounds.
2. State packets from `gen75.xml`.
3. Shader compiler: `intel-xe/eu` compiles vertex, geometry and fragment shaders for Gfx7.5 (tested on the host).
   [intel-xe.md](intel-xe.md), "Gfx7.5 programs", lists the state they need.

## Testing without a reboot

`echo load gpu-srv /nfs/<path>/gpu-srv > /proc/svc` replaces a running `gpu-srv`. The new one stops the rings first.
