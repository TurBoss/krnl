# Radeon HD 6770 (Juniper XT)

The first target is PCI 1002:68ba on the i5-2500K. Connect the monitor to the Radeon and select PCIe graphics as the
primary display in firmware. Boot in a 32-bit graphics mode. The driver uses the existing linear framebuffer in BAR0.
The default path leaves mode setting and rendering to firmware and software. The optional direct boot and KMS handoff paths below enable native DMA and experimental GL.

On the i5-2500K with VGA connected, krnl 87a55e93 reported a VBE framebuffer at 0xe0000000, the start of
the 256 MiB BAR0. The generic boot-fb driver used 1024x768x32 with a 4096-byte pitch. This probe preserves
that output. It does not select HDMI.

After starting gpu-srv, capture these lines before running a drawing test:

```
lspci
cat /dev/fb0/ctl
```

Look for `1002:68ba` with `drv=gpu-srv` and a framebuffer with `drv=amd-juniper-xt` and `info=firmware-scanout`.
Check the resolution and pitch, then run `fbtest` and check the monitor for corruption. If another driver appears,
save both outputs and the boot log. The Intel GPU may own the boot display, or the Radeon framebuffer may fall outside
the mapped aperture. A generic boot-fb result alone does not exercise the Juniper probe.

Run the probe test from the repository root without a GPU:

```sh
mkdir -p build
clang++ -std=c++20 -Iinclude -Iuser -Igpu -Ii2c -ffunction-sections -Wl,--gc-sections \
    gpu/drivers/amd-juniper/driver.cc gpu/core/pipe.cc gpu/drivers/common/mode.cc \
    i2c/core/core.cc i2c/core/algo_bit.cc i2c/core/clock.cc \
    gpu/drivers/amd-juniper/test/probe.cc -o build/test-juniper
build/test-juniper
```

## Power and connector diagnostics

The probe maps only BAR0 write-combining. With a usable uncached BAR2, the control line also reports
`gpu_temp` in degrees Celsius, the DPM and clock management enable bits, and the engine PLL multiplier
in thousandths. The multiplier needs the board reference clock to convert it to MHz.
`hpd_en` and `hpd_sense` are decimal bit masks with bit zero for HPD1. On the tested 1787:2312 board
HPD5 is HDMI. A sense bit alone cannot confirm a live picture.

### Reading GPU metrics

Run `cat /dev/fb0/ctl`. The same GPU server status callback used by the
RX 6600 XT publishes these live values as eight hexadecimal digits with
no prefix. Parse each key separately. Other Juniper counters are decimal.

| Hex field | Reading | Existing decimal field |
| --- | --- | --- |
| `gfx_mhz` | Engine clock in MHz | `sclk_mul_x1000` is the PLL multiplier times 1000 |
| `mem_mhz` | Memory clock in MHz | `mclk_mhz` |
| `edge_c` | GPU temperature in °C from TS0 and its offset | `gpu_temp` |
| `fan_pwm_pct` | Estimated fan duty in percent, specific to Juniper | `fan_pwm_est_pct` |

For example, `gfx_mhz=00000352 mem_mhz=000004b0` means 850 MHz and
1200 MHz. Clock and fan conversions require the tested subsystem IDs.
An unrecognized PLL pair or PWM scale omits the corresponding reading.
The driver has no verified hotspot, socket power, utilization percentage
or fan RPM. The old Juniper `gfx_busy` bit mask is now `grbm_status_hi`
to avoid a collision with Navi 23's percentage. Voltage requests remain
decimal millivolts. This interface does not change fan control.

## Direct VBE boot with engine clock scaling

The i5-2500K can boot the krnl bzImage directly from PXE. The tested board
is 1002:68ba, subsystem 1787:2312, with 1 GiB GDDR5, a 27 MHz reference
and BIOS clocks of 850/1200 MHz. Its VBE path supplied 1024×768 even
when 1920×1080 was requested. By default the driver keeps the firmware display mode.

Use a short PXE image name and check the entire command line in
`/proc/cmdline`. The lab loader truncated the line at 127 characters,
including the `BOOT_IMAGE=` prefix. With no other owner of BAR0 offsets
128–256 MiB, use these options on this board:

```
vbe=1 nfs=192.168.50.30:/ juniper.dma=128 juniper.gfx=1 juniper.native=1 juniper.dpm=2
```

The boot volume must provide three legacy files in `/nfs/firmware/radeon/`
or `/lib/firmware/radeon/`. Use `JUNIPER_smc.bin` (24,352 bytes, revision
0x12f), `JUNIPER_pfp.bin` (4,480 bytes) and `JUNIPER_me.bin` (5,504 bytes).
The driver uploads to volatile GPU memory. It does not flash the card.

`juniper.native=1` initializes graphics addressing, caches and FIFOs,
loads both command processor programs and checks an offscreen triangle
during probe when DMA and graphics are enabled. Look for
`gfx=triangle covered=1128 errors=0` in `/dev/fb0/ctl`. Then select
`fixed` or `gl3` as described below. No client should be running when
selecting the interface.

### HDMI EDID and runtime display modes

On the tested 1787:2312 board, add `juniper.edid=1` to the direct boot
options to select the receiver's preferred supported mode. Connect HDMI
before boot. The driver reads DDC1 when HPD5 is asserted and validates
the base block and up to one extension. It publishes the validated bytes
through `/dev/fb0/edid` and reports `edid_bytes` in `/dev/fb0/ctl`.
The GPU server samples HPD5 every 50 ms. Two consecutive samples confirm
a connection change. A sampled low pulse also triggers a fresh read when
the line rises. If the receiver is slow to respond the driver retries after
two seconds. Check `hdmi_connected`, `hpd_changes` and `edid_reads` in
`/dev/fb0/ctl`. Unplugging clears the cached EDID. Reconnecting refreshes
the mode list while preserving the active scanout and application buffers.
Choose a compatible mode manually after swapping displays. The current
mode remains listed even when the new receiver does not advertise it.

The driver supports these progressive timings at approximately 60 Hz.

| Resolution | Status | Pitch in bytes |
| --- | --- | --- |
| 640×480 | vga | 2560 |
| 800×600 | svga | 3328 |
| 1024×768 | xga | 4096 |
| 1280×720 | 720p | 5120 |
| 1280×768 | 1280x768 | 5120 |
| 1280×800 | 1280x800 | 5120 |
| 1280×960 | 1280x960 | 5120 |
| 1280×1024 | sxga | 5120 |
| 1360×768 | 1360x768 | 5632 |
| 1366×768 | 1366x768 | 5632 |
| 1400×1050 | 1400x1050 | 5632 |
| 1440×900 | 1440x900 | 5888 |
| 1600×900 | 1600x900 | 6400 |
| 1680×1050 | 1680x1050 | 6912 |
| 1920×1080 | 1080p | 7680 |

The driver rounds row storage up to 256 bytes for GL render targets.
For example, 800×600 uses 832 pixels per row, with 800 visible.

Automatic selection limits runtime requests to advertised resolutions.
If the preferred timing is unavailable, the driver picks the first
advertised entry in its largest-first table. Without a usable match it
leaves firmware scanout in place. With neither option, the original
firmware path remains the default.

Use `juniper.1080=1` to force 1080p and expose all profiles even when
the EDID omits them. This takes precedence over automatic selection.
Only use this override on a receiver known to accept the requested mode.
The preferred marker still describes the EDID.

The driver relies on firmware to establish a linear 32-bit plane at the
start of BAR0 and route the digital output to CRTC0. For a timing change,
it blanks the head, stops CRTC0 and programs PPLL1, transmitter F and the
CRTC timings. It clears the new frame before changing pitch, bypasses
scaling and clears overscan. Register readback and an advancing frame
counter are checked before publishing the new geometry.

With rendering clients idle, list available modes and choose a listed
resolution. For example, on a receiver advertising 720p, run

```sh
cat /dev/fb0/modes
echo mode 1280 720 >/dev/fb0/ctl
cat /dev/fb0/ctl
```

Allow the receiver time to regain sync and verify the actual input timing
separately.

A skipped request reports `layout`, `timing`, `plane` or `route`.
A stop or clock failure reports `stop` or `pll`. A failed update can
leave the framebuffer cleared even if `rollback` confirms register
restoration. Reboot without the option if `restore-failed` appears.

### Power profiles

`juniper.dpm=1` checks the boot PLLs and SMC image, verifies the uploaded
SRAM contents and enables engine scaling. It keeps the boot memory clocks
and leaves the voltage GPIO masks zero. This is the recovery profile.

`juniper.dpm=2` additionally checks the PCI subsystem, boot voltage selection
and GDDR5 timings against board 1787:2312 (ATOMBIOS 113-110419-001).
Only a match permits voltage switching. Memory switching also requires the
tested single 1024×768 CRTC 0 scanout and a 4096-byte pitch. Other displays
keep the boot memory speed. The board-specific timing banks and GPIO
selections came from the card's power tables and a Radeon reference boot.
No Linux handoff or separate table file is needed at runtime.

| Engine MHz | GDDR5 MHz | Requested VDDC mV |
| ---: | ---: | ---: |
| 157 | 300 | 950 |
| 500 | 1200 | 1100 |
| 850 | 1200 | 1200 |

Check `smc=active dpm=1 sclk_pm=1 mclk_pm=1` in `/dev/fb0/ctl`. Multiply
`sclk_mul_x1000` by 27/1000 for engine MHz. `mclk_mhz` identifies the
programmed memory PLL pair. `mc_bank` is the active sequencer bank.
`vddc_req_mv` and `vddci_req_mv` decode the selected GPIO requests.
They are not electrical measurements. VDDCI stays at 1100 mV in the three
run states. Allow several seconds after a rendering client exits for idle.

The onboard controller retains fan control. This BIOS advertises two
tachometer pulses per revolution and a fan table with 36% at 40 °C,
64% at 64 °C and 100% at 95 °C. The active hardware curve may differ.
`fan_pwm_est_pct` estimates duty from the thermal status counter and
the board's 135-count PWM scale. No RPM measurement or manual override
has been verified. The driver does not write fan registers.

If the PLLs do not match (`smc=unsupported`) or the image is missing or
unrecognized (`smc=firmware`), the controller is left alone. Omit
`juniper.dpm` for boot clocks, or omit all Juniper options for plain
VBE scanout. The Linux handoff below remains available for KMS and
memory DPM. To run the host table checks:

```sh
mkdir -p build
clang++ -std=c++20 -Iinclude -Iuser -Igpu gpu/drivers/amd-juniper/test/power.cc -o build/test-juniper-power
build/test-juniper-power
```

## Display register check

With a mapped display engine, `crtc` is the first active, unblanked graphics head and `frames` is
its hardware frame counter. Compare `scanout` (the surface address relative to the inherited
framebuffer, then bytes per row) with `shown` (the server's intended buffer). A moving frame
counter verifies that the display engine is running. It cannot verify a receiver's HDMI lock.

Run `glsuite --present`, `fbsuite` and `2dsuite` with other display clients idle. Check that
`fbsuite` says `display registers compared`. The tests can detect changes to the framebuffer by
other clients, including the graphical terminal.

## Juniper DMA handoff

The test boot loads Linux Radeon with `modeset=1 dpm=1 vramlimit=128`. Verify the driver reports
`128M of VRAM memory ready` on the 1 GiB card and that the display is linear before kexec.
Pass `juniper.dma=128` to krnl **only** when the loader reserves BAR0 offsets
[128 MiB, 128 MiB + 128 KiB) exclusively for krnl. The option asserts ownership. The driver
cannot infer that reservation from the hardware memory map. For direct boot the same range must be exclusively available as described above.

The driver checks the mapped aperture, memory controller range, inherited scanout extent and
idle DMA engine. The first 64 KiB hold the ring, with a completion word and two guarded test
areas after it. Only a successful hardware fill and copy enable `info=evergreen-dma`.
`dma_seq` includes the two tests. `dma_fill` and `dma_copy` count completed drawing operations.
Ring offsets are bytes. A timeout stops submissions. Check the status before and after testing.

In DMA-only mode, only 32-bit rectangles inside the inherited frame are accelerated. Copies with intersecting
address ranges and oversized submissions use software. Offscreen buffers stay in host memory.
GL triangle rasterization is still software. DMA completion is synchronous.

Run the host packet, wrap, bounds and timeout tests with

```sh
clang++ -std=c++20 -Iinclude -Iuser -Igpu gpu/drivers/amd-juniper/test/dma.cc -o build/test-juniper-dma
build/test-juniper-dma
```

## Experimental Juniper GL handoff

For the Linux path use both `juniper.dma=128` and `juniper.gfx=1` with the verified handoff above
and exclusive ownership of the full upper half of the 256 MiB aperture. The first 128 MiB
contain the Linux allocations and scanout. The next 16 MiB contain private rings, fences,
shaders, the triangle probe and vertex and texture staging. The last 112 MiB hold client
buffers. The driver inherits KMS and PowerPlay. It disables graphics clock gating and
light sleep so the command processor can run, while leaving engine and memory DPM enabled.

Install the legacy Radeon firmware files `JUNIPER_pfp.bin` (4480 bytes) and
`JUNIPER_me.bin` (5504 bytes) under `/nfs/firmware/radeon/` in krnl. With rendering clients
idle, run the following once per boot.

```
echo set triangle 1 >/dev/fb0/ctl
cat /dev/fb0/ctl
```

Require `gfx=triangle covered=1128 errors=0` (fields may be separated). This test reloads
the microcode, verifies two scratch writes and checks every pixel of a 64 by 64 target.
Then enable the native backend before creating a new GL context.

```
echo set fixed 1 >/dev/fb0/ctl
cat /dev/fb0/ctl
```

Check for `fixed=1`. Run the krnl program built from `gpu/drivers/amd-juniper/test/gl.cc`
and check every pixel test. Run `glgears --verify` and check that `pipe_hw`
increases while `pipe_sw` and `rejects` stay at zero. The vertex shader
supports one directional light with ambient and diffuse colour tracking
and optional normal normalization. The CPU prepares per-draw uniforms.
Positional lights, multiple lights, two-sided lighting, specular contributions,
emission and fog remain unsupported on this path.

For a Quake test, use a local game installation with demo1.

```
tyr-glquake -basedir /nfs/q1-30d6 -nosound -mem 64 -window -width 640 -height 480 +vid_vsync 0 +vid_width 640 +vid_height 480 +vid_restart +timedemo demo1
```

Compare control counters before and after. Each successful GL draw increases both
`native` and `pipe_hw`. Check `clears`, `sampled` and `dual` for depth/colour clears,
textured draws and two-stage lightmapping. Check that `rejects` and `pipe_sw` stay at
zero on a fresh native run and no blit failures appear. The separate `draw_sw` counter includes terminal 2D
operations. DMA handles presentation and vertically mirrored texture copies. Full-level scaled copies use the texture sampler
and increment `scaled`. A mip level shorter than a full tile row is rendered in private
memory and copied back with DMA. Non-power-of-two mip chains use DMA for row alignment.

For a 1024×768 run use 1024 and 768 for both pairs of Quake video settings. Yamagi
Quake II needs an SDL3 port built for GL 1.1 plus ARB multitexture and texture combiners.
Use the GL1 backend and its textured triangle particles. The point-parameter path
requires distance attenuation, which this driver does not implement.

```
./yquake2 +set vid_renderer gl1 +set gl1_pointparameters 0 +set vid_fullscreen 0 +set r_mode 10 +set vid_vsync 0 +set s_initsound 0 +set timedemo 1 +demomap demo1.dm2
```

Verify the reported drawable size and GL renderer. Yamagi can retry other renderers
and screen modes if the requested context fails. Check that the demo increases
`native` and `pipe_hw` equally with no increases in `pipe_sw` or `rejects`.

The CPU submits commands, packs vertex attributes, expands indices and uploads textures
and the combined transform. Evergreen executes vertex transformation, clipping,
rasterization, texture filtering, two texture combiners, alpha and depth tests, blending
and clears. This path targets triangle and quad based fixed-function games. Lighting,
fog, stencil, user shaders and partial scaled blits are outside its current scope. Rejected
native draws and blits return errors. Reboot without the options to recover the default.

Host command and shader checks run without firmware.

```sh
clang++ -std=c++20 -Iinclude -Iuser -Igpu gpu/drivers/amd-juniper/test/graphics.cc gpu/core/pipe.cc -o build/test-juniper-graphics
build/test-juniper-graphics
```

### Experimental programmable pipeline

On a direct native boot with a passing triangle, skip the first two commands. Otherwise enable the triangle path first. Select a single
pipeline before starting GL clients. Selecting GL3 and fixed mode in the
same boot is unsupported.

```sh
echo set gfx_cp 1 >/dev/fb0/ctl
echo set triangle 1 >/dev/fb0/ctl
echo set gl3 1 >/dev/fb0/ctl
cat /dev/fb0/ctl
```

This mode keeps the reported GL version at 2.1 and exposes experimental GLSL
1.50 vertex and fragment compilation. It does not meet the GL 3.2 core context
requirement of stock Yamagi GL3. For development, request a 2.1 context,
check GLSL 1.50 and load the required entry points explicitly. Build
`test/gl3.cc` with `-DJUNIPER_GL32 -DJUNIPER_GL_DEV` for the subset probe.
Omit the second define to test the strict 3.2 context request.

The driver caches up to 16 VLIW5 templates by vertex and fragment module
identity and specialized loop bounds. Shader destruction invalidates matching
entries. Each draw refreshes uniform literals, links exports and uploads its
own copy. The CPU packs vertices and indices from cached system buffers,
and the GPU executes both shader stages. Textures and targets stay in VRAM.

The compiler groups independent components of common vector operations
into Evergreen ALU groups. Scalar instructions can write their destination
directly when later lanes do not read the overwritten components.
Multiply-add keeps separate rounding, and dot products retain the original
addition order. Up to eight independent 2D reads from input coordinates
can share a texture clause before control flow. Each result has its own
temporary until the original instruction consumes it.

Programmable draws enable Evergreen dynamic GPR allocation. All six
stage limits use the Mesa r600 workaround of 240 registers in units of
eight. This lets vertex and fragment work share the register file.
The triangle probe and fixed-function path keep their original split.

Each batch owns disjoint shader, vertex and mip storage. Compatible draws
share the initial register setup and cache synchronization. Repacked mip
chains can be reused within the batch, including across sampler changes.
Only a fully validated draw publishes its texture entries. One end-of-pipe
fence retires all draws in the batch. Attachment changes, reads of a current
target, VRAM writes, clears, copies, queries and command stream exits drain
pending work. The GPU service also drains on partial or failed streams.
Compare counter deltas for `cache_hits`, `cache_misses`, `programs`,
`batches`, `texture_hits` and `dma_seq`. The high-water mark `max_batch` is cumulative.

Run the host cache test from the repository root.

```sh
clang++ -std=c++20 -Iinclude -Iuser -Igpu gpu/drivers/amd-juniper/test/shader_cache.cc gpu/core/shader/ir.cc gpu/core/pipe.cc -o build/test-juniper-cache
build/test-juniper-cache
clang++ -std=c++20 -Iinclude -Iuser -Igpu gpu/drivers/amd-juniper/test/texture_cache.cc gpu/core/pipe.cc -o build/test-juniper-textures
build/test-juniper-textures
```

General loops, geometry shaders and multiple render
targets are unsupported. A successful shader compile alone does not establish
that a particular draw can run. Check GL errors and the changes in
`programs`, `pipe_hw`, `pipe_sw`, `rejects` and `pipe_fail` during the test.
Compare the rendered frames against a separate software run.

### Comparing the GL3 timedemo

Use Yamagi a3647d661f9df3834794cbbdb01ef78fc0217a70 and the same baseq2
data on both systems. Verify a 1024×768 drawable, hardware renderer and
689 frames. On Debian use Mesa with `vblank_mode=0`. On krnl use the
development context described above. The native GL3 shaders run on both.

```sh
./quake2 +set vid_renderer gl3 +set r_mode 10 +set vid_fullscreen 0 +set r_vsync 0 +set gl_texturemode GL_LINEAR_MIPMAP_NEAREST +set r_msaa_samples 0 +set r_anisotropic 0 +set s_initsound 0 +set timedemo 1 +demomap demo1.dm2
```

Use the engine's timed section. Launch-to-exit driver counters include
loading and console frames and can vary with shutdown timing. On this
build, setting `nextdemo quit` stopped the demo at 688 frames.
