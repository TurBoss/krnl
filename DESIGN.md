# krnl Design & Hardware Research Notes

Persistent record of architectural decisions, hardware research findings, benchmarks, and scaling designs for `krnl`.

---

## 1. GPU / DRM / KMS Subsystem (`gpu/`)

### 1.1 Current Architecture
- **Server**: `gpu/fb-srv/main.cc` exposes `/dev/fb0/ctl`, `/dev/fb0/data`, and `/dev/dri/card0` over `krnl`'s `IoRing` + zero-copy SHM IPC.
- **Driver Probe Priority** (`gpu/drivers/probe.cc`):
  1. Native hardware GPU drivers (`kNativeGpuDrivers`): Matrox MGA (`102b:0521/0525/2527`) and VirtIO-GPU VirGL (`1af4:1050`).
  2. Bootloader/firmware framebuffer (`boot-fb`: Multiboot VBE / UEFI GOP).
  3. Fallback PCI display (`bochs-vbe`, `1234:1111`).
  4. Headless demand-mapped virtual framebuffer (`mem-fb`, `320x200x32`).
- **Software Fallback**: `surf_draw_tex_tri()` / `surf_draw_gouraud_tri()` in `gpu/fb-srv/main.cc` provide full perspective-correct textured + Gouraud + 16-bit Z-buffer software rasterization whenever hardware hooks are absent.

### 1.2 Matrox MGA G400 Hardware Research Findings (`gpu/drivers/matrox-mga/driver.cc`)
Verified on bare-metal Matrox G400 (`102b:0525`, 32 MiB VRAM BAR0, 16 KiB MMIO BAR1):
- **Cold-boot WARP / TMU Reset**:
  - Firing `MGA_DWGCTL_FLUSH` (`LEN | EXEC = 1`) before suspending the WARP engine causes a PCI/AGP bus fault and instant hardware reboot on cold boot.
  - Safe initialization sequence (matching Linux DRM `mga_g400_emit_pipe` without a 1-pixel trap draw):
    1. Write `MGA_WIADDR2 (0x1DD8) = 0` (`MGA_WMODE_SUSPEND`).
    2. Zero `WFLAG1`, `STENCIL`, `STENCILCTL`, `TEXORG`, `TEXORG1..4`, `TEXCTL`, `TEXWIDTH`, `TEXHEIGHT`, `TEXFILTER`, `TDUALSTAGE0/1`, `ALPHACTRL`, and `TMR0..8` (`TMR8 = 0x01000000`).
    3. Toggle `TEXCTL2 (0x2C3C)` through `0x8000` -> `LEN|EXEC=0` -> `0x8080` -> `LEN|EXEC=0` -> `0x8000` (`MGA_G400_TC2_MAGIC` / `MGA_DUALTEX`).
- **3D Trapezoids & Texture Mapping**:
  - Exact Bresenham edge-walker (`AR0..AR6`, `err = (dx < 0) ? (dx + dy - 1) : -dx`, `nadx = -|dx|`, `YDST`, `LEN | EXEC`) from Mesa `myst_tris.c`.
  - Direct-TMR 8.24 normalized `Q` (`TMR0..TMR8` scaled by `16777216.0f`, `tw = (log2_w + 4) & 63`, `rfw = (10 - log2_w - 8) & 63`) with `TMC_takey_1`, `TF_filteralpha_enable`, `ALPHACTRL = 0x00000101`, `TDUALSTAGE0/1 = 0x40600000`.
- **FIFO & VSYNC**:
  - `mga_fifo()` must check `MGA_BEMPTY (0x200)` alongside `(FIFOSTATUS & 0x7F) >= slots` (otherwise spinning 200k PCI reads per call drops throughput to ~1 FPS).
  - VBLANK sync uses `MGAREG_STATUS (0x1E14)` bit 3 (`0x08`) on `kPageFlipFlagVsync`.
- **16-bit Hardware Z-Buffer**:
  - Cleared via PW16 (`MACCESS = 0x00000001`) solid fill; triangles use `ZORG`, `DR0`/`DR2`/`DR3`, and `ATYPE_ZI | ZMODE_ZLT`.

### 1.3 VirtIO-GPU 3D (VirGL) Driver Design (`gpu/drivers/virtio-gpu/driver.cc`)
Verified on headless QEMU 11.0.2 (`-display egl-headless -device virtio-vga-gl` / `virtio-gpu-gl-pci` with host `/dev/dri/renderD128` + Mesa 26.2.4 `llvmpipe`):
- **Transport**: VirtIO 1.0 modern PCI (`VIRTIO_F_VERSION_1` + `VIRTIO_GPU_F_VIRGL`), generic PCI BAR selection in `kern/main.cc` (`d.virtio.bar_idx` supporting BAR0/1/2/4/5 for both `virtio-gpu-gl-pci` and `virtio-vga-gl`), 16 KiB contiguous DMA (`kDmaAlloc`) for `controlq` + 14 KiB command buffer.
- **VirGL Protocol Gotchas**:
  - `VIRGL_CCMD_BIND_SHADER` is `31` (`32` is `VIRGL_CCMD_SET_TESS_STATE`).
  - VirGL object handles share a **single per-context hash table** across all object types (`SURFACE`, `BLEND`, `RASTERIZER`, `DSA`, `VERTEX_ELEMENTS`, `SHADER`, `SAMPLER_STATE`, `SAMPLER_VIEW`), so every handle must be globally unique (IDs `1..14`).
  - Shaders are submitted as null-terminated ASCII TGSI text inside `VIRGL_CCMD_CREATE_OBJECT(VIRGL_OBJECT_SHADER)` with `clip_halfz = 1` and `Y_0_TOP` render targets.
- **Host Resources & Batching**:
  - Double-buffered `B8G8R8X8_UNORM` color targets (`res 1`/`2`), `Z16_UNORM` depth target (`res 3`), 192-vertex dynamic VBO (`res 4`), and `B8G8R8A8_UNORM` 2D texture (`res 5`) uploaded via `VIRGL_CCMD_RESOURCE_INLINE_WRITE` (`hw_upload_tex` hook).
  - Perspective-correct texturing passes clip-space `(x_ndc * w, y_ndc * w, z_ndc * w, w)` with `w = 1 / q` so host OpenGL performs native perspective division.
- **Headless QEMU VirGL Setup**:
  - QEMU `-display egl-headless` requires a host `/dev/dri/renderD*` node (e.g. via `vgem` or `vkms`) plus `LIBGL_DRIVERS_PATH=/usr/lib64/dri LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe`.
  - QEMU switches `virtio-vga-gl` from 2D `DisplaySurface` to GL scanout texture upon `SET_SCANOUT`; reading back frames in headless tests works over VNC (`-vnc unix:...` + `egl-headless`).

---

## 2. Client ↔ Driver 3D IPC Throughput & Scaling Design

### 2.1 Measured Baseline
- **Headless QEMU (`qemu-system-i386` TCG + `virtio-vga-gl` + Mesa `llvmpipe`, `1280x800x32`, `hw3d=1 dblbuf=1 zbuf=1 tex=1`)**:
  - `tri3d 600`: **600 frames in 0.663 s ≈ 905 FPS** (~1.1 ms/frame, ~8.1k tris/s).
  - Each frame submits ~720 B (`k3dClear` + `k3dClearDepth` + `k3dSetState` + 3 Gouraud tris + 6 textured Z tris + `kPresent`) in 1 `kCsSubmit`.
- **Important IPC Semantics Finding**:
  - `OpCode::kWrite` with `kSqeFlagShm` is **asynchronous fire-and-forget** (`kern/main.cc` enqueues the `IpcMsg` and returns immediately).
  - Reusing a single 4 KiB SHM page without waiting for a `kRead(DrmResp)` completion barrier causes the client to overwrite `shm_buf` (e.g. across `kTexUpload` strips) before `fb-srv` consumes it, resulting in zeroed/black textures.

### 2.2 Current Bottlenecks
1. **4 KiB single-page SHM command buffer**: `4096 - 64 = 4032 B` max per `kCsSubmit` (~47 textured Z tris or ~83 Gouraud Z tris per IPC round-trip).
2. **Synchronous `kWrite` + `kRead(DrmResp)` stall**: single-buffered SHM prevents CPU/GPU pipelining.
3. **Synchronous `controlq` polling in VirGL**: 1 in-flight descriptor at a time (`SUBMIT_3D`, `SET_SCANOUT`, `RESOURCE_FLUSH` each busy-wait on `used_idx`).
4. **Global single-client state in `fb-srv`**: single `g_last_drm_resp` and shared `g_gem_bos[]` namespace.

### 2.3 Scaling Roadmap for a Modern 3D OS Stack (OpenGL / Vulkan / Compositor)
`krnl`'s microkernel IPC substrate (`IoRing` + zero-copy SHM + user-space `gpu-srv`) is viable and aligns with Fuchsia Magma / QNX Screen. Scaling it to heavy modern 3D workloads requires four data-plane evolutions (without redesigning kernel IPC):
1. **Direct Client-Mapped GEM BOs**: Clients map multi-megabyte GEM BOs directly (`kShmMap` / VRAM aperture) to write VBOs, IBOs, textures, and native GPU/VirGL command streams in-place, sending only a ~64-byte `kCsSubmit` descriptor (`{cs_bo_handle, offset, len, fence_id}`) over IPC.
2. **Async Multi-Slot SHM Ring + Timeline Fences**: Replace per-submit `kRead(DrmResp)` with a lock-free SPSC SHM submission ring (64–256 KiB) and explicit fence waits (`kPoll` / `kFenceWait`), allowing 2–3 frames in flight.
3. **Per-Client DRM Contexts & DMA-BUF-Style Sharing**: Key GEM handle tables, VirGL `ctx_id`s, and responses by client `fid`, and add `kGemExport`/`kGemImport` for zero-copy compositor sharing.
4. **UMD / KMD Split & Async Hardware Queues**: Move shader/command encoding into a client-side UMD library (e.g. Mesa Gallium / Vulkan ICD); keep `gpu-srv` focused on memory management, KMS, scheduling, and async multi-descriptor `controlq` / PPGTT doorbell submission.
