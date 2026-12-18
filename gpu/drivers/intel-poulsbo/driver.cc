// Intel GMA 500 (Poulsbo US15W, PCI 8086:8108 / 8086:8109) display, GTT, HW cursor & PowerVR SGX535 driver
// Combines shared Intel i915-family display/CRTC helpers with the reusable pvr-sgx core.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/drm.h"
#include "common/klog.h"
#include "common/shm_map.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/fb_drv.h"
#include "drivers/intel-common/display_i915.h"
#include "drivers/pvr-sgx/pipe.h"
#include "drivers/pvr-sgx/sgx.h"

namespace fb {
namespace {

using namespace intel_disp;

// Poulsbo BAR0 layout: 0x00000..0x3FFFF display/VDC, 0x40000..0x4FFFF PowerVR SGX535
constexpr uintptr_t kPsbSgxOffset       = 0x40000u;
constexpr size_t    kPsbSgxMaxSize      = 0x10000u;
constexpr uint32_t  kPsbCursorBytes     = 16384u; // 64x64 ARGB8888 (physically contiguous <4 GiB)
constexpr size_t    kPsbMaxVramBytes    = 64u * 1024u * 1024u;
constexpr uint32_t  kPsbTargetVramBytes = 32u * 1024u * 1024u; // Expand GTT VRAM to 32 MiB for zero-copy page flips
constexpr uint32_t  kPsbMaxGttChunks    = 16u;
constexpr uint32_t  kPsbGttChunkPages   = 512u; // 2 MiB per chunk

struct PoulsboDev {
    FbDev           base{};
    uintptr_t       mmio = 0;
    size_t          mmio_size = 0;
    abi::IoRing*    ring = nullptr;
    uint16_t        device_id = 0;

    // GTT (BAR3) state
    bool            gtt_enabled = false;
    uintptr_t       gtt_va = 0;
    uint32_t        gtt_max_entries = 0;
    uint32_t        gtt_stolen_pages = 0;
    uint32_t        gtt_valid_pages = 0;
    uint32_t        gtt_extra_handles[kPsbMaxGttChunks]{};
    uint32_t        gtt_extra_count = 0;

    // Display & active pipe state (Pipe B for LVDS on Sony VAIO P, Pipe A for SDVO/CRT)
    Pipe            active_pipe = Pipe::kB;
    bool            lvds_active = false;
    bool            sdvob_active = false;
    uint32_t        native_w = 0;
    uint32_t        native_h = 0;
    uint32_t        native_pitch = 0;
    uint32_t        scanout_vram_off = 0;

    // Hardware 64x64 ARGB8888 cursor (Poulsbo requires physical address in CUR*BASE)
    uintptr_t       cursor_va = 0;
    uint32_t        cursor_pa = 0;
    uint32_t        cursor_hot_x = 0;
    uint32_t        cursor_hot_y = 0;
    bool            cursor_ready = false;
    bool            cursor_visible = false;

    // Reusable PowerVR SGX535 core & 3D raster pipe
    pvr::sgx::Device sgx{};
    pvr::sgx::Pipe  sgx_pipe{};
    bool            sgx_vram_mapped = false;
    uint32_t        sgx_mapped_bytes = 0;
};

PoulsboDev g_psb{};

// --- Platform Callbacks for Reusable pvr::sgx::Device ---
uint64_t psb_sgx_now_us(void* ctx) {
    auto* d = reinterpret_cast<PoulsboDev*>(ctx);
    return (d && d->ring) ? usr::clock_us(*d->ring) : 0ULL;
}

void psb_sgx_delay_us(void* ctx, uint32_t us) {
    auto* d = reinterpret_cast<PoulsboDev*>(ctx);
    if (d && d->ring && us >= 1000u) {
        usr::sleep_ms(*d->ring, us / 1000u);
        return;
    }
    spin_delay(us * 64u);
}

bool psb_sgx_dma_alloc_page(void* ctx, uint32_t& out_pa, uintptr_t& out_va) {
    auto* d = reinterpret_cast<PoulsboDev*>(ctx);
    if (!d || !d->ring) return false;
    uint64_t pa = 0;
    uint64_t va = 0;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, pvr::sgx::kMmuPageBytes, 0, 141);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&va);
    sqe.aux[2] = uint64_t{1} << 32; // < 4 GiB physical address for 32-bit SGX MMU
    if (usr::ring_call(*d->ring, sqe) != 0 || pa == 0 || va == 0 ||
        pa + pvr::sgx::kMmuPageBytes > 0x100000000ULL) {
        return false;
    }
    out_pa = static_cast<uint32_t>(pa);
    out_va = static_cast<uintptr_t>(va);
    return true;
}

void psb_sgx_dma_free_page(void* ctx, uintptr_t va) {
    auto* d = reinterpret_cast<PoulsboDev*>(ctx);
    if (!d || !d->ring || va == 0) return;
    (void)usr::ring_call(*d->ring, usr::make_sqe(abi::OpCode::kUnmap, 0, va, pvr::sgx::kMmuPageBytes, 0, 142));
}

bool psb_sgx_dma_alloc_buf(void* ctx, uint32_t pages, uint32_t* out_pas,
                           uintptr_t& out_va, uint32_t& out_handle, bool want_wc) {
    auto* d = reinterpret_cast<PoulsboDev*>(ctx);
    if (!d || !d->ring || pages == 0u || !out_pas) return false;
    abi::IoRing& ring = *d->ring;
    const uint64_t bytes = uint64_t{pages} * pvr::sgx::kMmuPageBytes;
    if (bytes > 0xFFFFFFFFULL) return false;

    abi::Sqe create = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes), abi::kShmDmaPages, 143);
    create.aux[2] = uint64_t{1} << 32; // every page < 4 GiB for 32-bit SGX MMU
    const int32_t id = usr::ring_call(ring, create);
    if (id <= 0) return false;

    const uint32_t map_flags = want_wc ? abi::kMapWc : 0u;
    const uintptr_t va = usr::shm_map(ring, static_cast<uint32_t>(id), static_cast<uint32_t>(bytes), map_flags);
    if (va == 0) {
        usr::shm_unmap(ring, static_cast<uint32_t>(id));
        return false;
    }

    uint64_t pas[abi::kDmaAllocMaxPages]{};
    uint32_t done = 0u;
    while (done < pages) {
        uint32_t batch = pages - done;
        if (batch > abi::kDmaAllocMaxPages) batch = abi::kDmaAllocMaxPages;
        abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0,
                                     batch * pvr::sgx::kMmuPageBytes, abi::kDmaShmPages, 144);
        pin.offset = uint64_t{done} * pvr::sgx::kMmuPageBytes;
        pin.aux[0] = reinterpret_cast<uintptr_t>(pas);
        pin.aux[2] = uint64_t{1} << 32;
        if (usr::ring_call(ring, pin) != 0) {
            usr::shm_unmap(ring, static_cast<uint32_t>(id));
            return false;
        }
        for (uint32_t i = 0; i < batch; ++i) {
            if (pas[i] == 0 || pas[i] + pvr::sgx::kMmuPageBytes > 0x100000000ULL) {
                usr::shm_unmap(ring, static_cast<uint32_t>(id));
                return false;
            }
            out_pas[done + i] = static_cast<uint32_t>(pas[i]);
        }
        done += batch;
    }

    out_va = va;
    out_handle = static_cast<uint32_t>(id);
    return true;
}

void psb_sgx_dma_free_buf(void* ctx, uint32_t handle, uintptr_t /*va*/, uint32_t /*pages*/) {
    auto* d = reinterpret_cast<PoulsboDev*>(ctx);
    if (!d || !d->ring || handle == 0) return;
    usr::shm_unmap(*d->ring, handle);
}

void psb_sgx_cache_flush(void*, const void* addr, size_t bytes) {
    if (!addr || bytes == 0u) return;
#if defined(__i386__) || defined(__x86_64__)
    const uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~static_cast<uintptr_t>(63u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + bytes;
    for (uintptr_t p = start; p < end; p += 64u) {
        asm volatile("clflush (%0)" :: "r"(p) : "memory");
    }
    asm volatile("mfence" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// --- Display / KMS Hooks ---
void psb_wait_idle(FbDev* self) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    (void)d->sgx_pipe.wait_idle();
    if (d->sgx.twod_ready()) {
        (void)d->sgx.twod_wait_idle();
    }
}

void psb_flush(FbDev* self) {
    // hw_flush kicks queued hardware rings without waiting; SGX 2D/3D submit directly.
    // Waiting here would defeat 1-frame async 3D/2D overlap on every ~HwFlushGuard()!
    (void)self;
}

void psb_stop(FbDev* self) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    d->sgx.stop();
    if (d->gtt_va != 0 && d->gtt_valid_pages > d->gtt_stolen_pages) {
        for (uint32_t p = d->gtt_stolen_pages; p < d->gtt_valid_pages; ++p) {
            mmio_w32(d->gtt_va, static_cast<uintptr_t>(p) * 4u, 0u);
        }
        (void)mmio_r32(d->gtt_va, static_cast<uintptr_t>(d->gtt_valid_pages - 1u) * 4u);
        d->gtt_valid_pages = d->gtt_stolen_pages;
    }
    if (d->ring) {
        for (uint32_t i = 0u; i < d->gtt_extra_count; ++i) {
            if (d->gtt_extra_handles[i] != 0u) {
                usr::shm_unmap(*d->ring, d->gtt_extra_handles[i]);
                d->gtt_extra_handles[i] = 0u;
            }
        }
    }
    d->gtt_extra_count = 0u;
}

bool psb_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    (void)d->sgx_pipe.flush_for_flip(vram_off);
    if (d->sgx.twod_ready()) {
        (void)d->sgx.twod_wait_idle();
    }
    // On Poulsbo (IS_PSB), DSP*BASE / DSP*ADDR (0x70184 / 0x71184) is the scanout base register.
    d->scanout_vram_off = intel_disp::set_plane_scanout(d->mmio, d->active_pipe, vram_off, vsync, false);
    return true;
}

bool psb_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp) {
    if (bpp != 32u) return false;
    auto* d = reinterpret_cast<PoulsboDev*>(self);

    // Preserve active BIOS LVDS panel mode (e.g., 1600x768 on Sony VAIO P) when requested.
    if (d->lvds_active && d->native_w != 0u && width == d->native_w && height == d->native_h) {
        const uint32_t pitch = d->native_pitch ? d->native_pitch : (((width + 15u) & ~15u) * 4u);
        const size_t fb_bytes = static_cast<size_t>(pitch) * height;
        if (fb_bytes > d->base.vram_bytes) return false;
        d->base.width    = width;
        d->base.height   = height;
        d->base.pitch    = pitch;
        d->base.bpp      = 32u;
        d->base.fb_bytes = fb_bytes;
        (void)psb_hw_set_scanout(self, 0u, true);
        return true;
    }

    const ModeTiming* m = intel_disp::find_mode(width, height);
    if (!m) return false;

    const uint32_t pitch_px = (width + 15u) & ~15u;
    const uint32_t pitch_bytes = pitch_px * 4u;
    const size_t fb_bytes = static_cast<size_t>(pitch_bytes) * height;
    if (fb_bytes > d->base.vram_bytes) return false;

    const uintptr_t mmio = d->mmio;
    const Pipe pipe = d->active_pipe;
    const uint32_t orig_lvds  = disp_r32(mmio, kRegLvds);
    const uint32_t orig_sdvob = disp_r32(mmio, kRegSdvob);
    const bool lvds_on  = d->lvds_active || ((orig_lvds & kLvdsPortEn) != 0u);
    const bool sdvob_on = d->sdvob_active || ((orig_sdvob & (kSdvoEnable | kSdvoDetected)) != 0u);

    if (lvds_on) {
        intel_disp::ensure_lvds_panel_power(mmio, false);
    }

    // 1. Disable VGA, active plane, and active pipe cleanly.
    disp_w32(mmio, kRegVgaCntrl, kVgaDispDisable);
    disp_w32(mmio, dsp_cntr_reg(pipe), 0u);
    disp_w32(mmio, dsp_addr_reg(pipe), 0u);
    disp_w32(mmio, pipe_conf_reg(pipe), 0u);
    for (uint32_t i = 0; i < 50000u; ++i) {
        if ((disp_r32(mmio, pipe_conf_reg(pipe)) & kPipeConfState) == 0u) break;
    }

    if (pipe == Pipe::kB && (disp_r32(mmio, kRegPfitCtrl) & kPfitEnable) != 0u) {
        disp_w32(mmio, kRegPfitCtrl, 0u);
    }

    // 2. Program DPLL for target VESA dot clock (96 MHz DREFCLK, P2 = /10).
    const uint32_t fp = ((m->n & 0x3Fu) << 16) | ((m->m1 & 0x3Fu) << 8) | (m->m2 & 0x3Fu);
    const uint32_t p1_bits = (1u << ((m->p1 - 1u) & 7u)) << 16;
    const uint32_t dpll_mode = lvds_on ? (kDpllModeLvds | kDpllDvoHighSpeed) : kDpllModeDacSerial;
    const uint32_t dpll = kDpllVcoEnable | kDpllVgaModeDis | dpll_mode | p1_bits;

    disp_w32(mmio, fp0_reg(pipe), fp);
    disp_w32(mmio, fp1_reg(pipe), fp);
    disp_w32(mmio, dpll_reg(pipe), dpll & ~kDpllVcoEnable);
    (void)disp_r32(mmio, dpll_reg(pipe));
    spin_delay(20000u);

    if (lvds_on) {
        uint32_t lvds = (orig_lvds & ~kLvdsPipeSelMask) | kLvdsPortEn;
        if (pipe == Pipe::kB) lvds |= kLvdsPipeBSel;
        disp_w32(mmio, kRegLvds, lvds);
        (void)disp_r32(mmio, kRegLvds);
    }

    disp_w32(mmio, dpll_reg(pipe), dpll);
    (void)disp_r32(mmio, dpll_reg(pipe));
    spin_delay(40000u);
    disp_w32(mmio, dpll_reg(pipe), dpll);
    (void)disp_r32(mmio, dpll_reg(pipe));
    spin_delay(20000u);

    // 3. Program Pipe timings, size, and position.
    intel_disp::program_pipe_timings(mmio, pipe, *m, true);

    // 4. Enable Pipe, linear palette, outputs, and primary plane.
    disp_w32(mmio, pipe_conf_reg(pipe), kPipeConfEnable);
    intel_disp::program_linear_palette(mmio, pipe);

    if (lvds_on) {
        intel_disp::ensure_lvds_panel_power(mmio, true);
    }
    if (sdvob_on && pipe == Pipe::kA) {
        uint32_t sdvob = (orig_sdvob & ~(kSdvoPipeSelMask | kSdvoHsyncHigh | kSdvoVsyncHigh)) | kSdvoEnable;
        if (m->hsync_pos) sdvob |= kSdvoHsyncHigh;
        if (m->vsync_pos) sdvob |= kSdvoVsyncHigh;
        disp_w32(mmio, kRegSdvob, sdvob);
    }

    disp_w32(mmio, kRegDspArb, 0x3F3Eu);
    disp_w32(mmio, dsp_stride_reg(pipe), pitch_bytes);
    uint32_t dspcntr = kDspPlaneEnable | kDspPlaneGammaEn | kDspPlaneBgrx888;
    if (pipe == Pipe::kB) dspcntr |= kDspPlanePipeBSel;
    disp_w32(mmio, dsp_cntr_reg(pipe), dspcntr);
    disp_w32(mmio, dsp_addr_reg(pipe), 0u);
    (void)disp_r32(mmio, dsp_addr_reg(pipe));

    d->base.width       = width;
    d->base.height      = height;
    d->base.pitch       = pitch_bytes;
    d->base.bpp         = 32u;
    d->base.fb_bytes    = fb_bytes;
    d->scanout_vram_off = 0u;
    return true;
}

// --- Hardware 64x64 ARGB8888 Cursor Hooks ---
bool psb_hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    if (!argb64x64 || !d->cursor_va || !d->cursor_pa) return false;

    auto* dst = reinterpret_cast<volatile uint32_t*>(d->cursor_va);
    for (uint32_t i = 0; i < 64u * 64u; ++i) {
        dst[i] = abi::cpu_to_le32(argb64x64[i]);
    }
    psb_sgx_cache_flush(d, reinterpret_cast<const void*>(d->cursor_va), kPsbCursorBytes);

    d->cursor_hot_x = hot_x < 64u ? hot_x : 0u;
    d->cursor_hot_y = hot_y < 64u ? hot_y : 0u;
    d->cursor_ready = true;

    if (d->cursor_visible) {
        disp_w32(d->mmio, cur_cntr_reg(d->active_pipe), cursor_cntr_val(d->active_pipe, true));
        disp_w32(d->mmio, cur_base_reg(d->active_pipe), d->cursor_pa);
    }
    return true;
}

bool psb_hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    if (!d->cursor_ready || !d->cursor_pa) return false;
    const uint32_t pos = intel_disp::encode_cursor_pos(x, y, d->cursor_hot_x, d->cursor_hot_y);
    intel_disp::set_cursor_hw(d->mmio, d->active_pipe, visible, d->cursor_pa, pos);
    d->cursor_visible = visible;
    return true;
}

// --- Hardware 2D Acceleration via PowerVR SGX 2D Block ---
bool psb_hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                      uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    if (!d->sgx_vram_mapped || !d->sgx.twod_ready() || pitch_px == 0u) return false;
    const uint32_t pitch_bytes = pitch_px * 4u;
    if (static_cast<uint64_t>(dst_vram_off) + static_cast<uint64_t>(y + h) * pitch_bytes > d->sgx_mapped_bytes) {
        return false;
    }
    return d->sgx.twod_fill(dst_vram_off, pitch_bytes, x, y, w, h, 4u, rgb);
}

bool psb_hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                    uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    if (!d->sgx_vram_mapped || !d->sgx.twod_ready() || pitch_px == 0u) return false;
    const uint32_t pitch_bytes = pitch_px * 4u;
    if (static_cast<uint64_t>(dst_vram_off) + static_cast<uint64_t>(dy + h) * pitch_bytes > d->sgx_mapped_bytes) {
        return false;
    }
    if (static_cast<uint64_t>(src_vram_off) + static_cast<uint64_t>(sy + h) * pitch_bytes > d->sgx_mapped_bytes) {
        return false;
    }
    return d->sgx.twod_copy(dst_vram_off, pitch_bytes, src_vram_off, pitch_bytes, dx, dy, sx, sy, w, h, 4u);
}

bool psb_hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    if (!d->sgx_vram_mapped || !d->sgx.twod_ready()) return false;
    if (dst.off + static_cast<uint64_t>(dst.y + h) * dst.pitch > d->sgx_mapped_bytes) return false;
    return d->sgx.twod_fill(static_cast<uint32_t>(dst.off), dst.pitch, dst.x, dst.y, w, h, bytes, pixel);
}

bool psb_hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    auto* d = reinterpret_cast<PoulsboDev*>(self);
    if (!d->sgx_vram_mapped || !d->sgx.twod_ready()) return false;
    if (dst.off + static_cast<uint64_t>(dst.y + h) * dst.pitch > d->sgx_mapped_bytes) return false;
    if (src.off + static_cast<uint64_t>(src.y + h) * src.pitch > d->sgx_mapped_bytes) return false;
    return d->sgx.twod_copy(static_cast<uint32_t>(dst.off), dst.pitch,
                            static_cast<uint32_t>(src.off), src.pitch,
                            dst.x, dst.y, src.x, src.y, w, h, bytes);
}

// --- Diagnostics Status Hook (/dev/fb0/ctl) ---
void append_str(gpu::Vec<char>& out, const char* s) {
    while (*s) (void)out.push(*s++);
}

void append_u32(gpu::Vec<char>& out, uint32_t v) {
    char buf[16];
    uint32_t n = 0;
    if (v == 0u) {
        buf[n++] = '0';
    } else {
        while (v > 0u) {
            buf[n++] = static_cast<char>('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u) (void)out.push(buf[--n]);
}

void append_hex32(gpu::Vec<char>& out, uint32_t v) {
    append_str(out, "0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        (void)out.push("0123456789abcdef"[(v >> shift) & 0xFu]);
    }
}

void psb_hw_status(FbDev* self, gpu::Vec<char>& out) {
    const auto* d = reinterpret_cast<const PoulsboDev*>(self);
    append_str(out, " pipe=");
    append_str(out, d->active_pipe == Pipe::kB ? "B" : "A");
    append_str(out, " gtt_pages=");
    append_u32(out, d->gtt_valid_pages);
    if (d->sgx.ready()) {
        append_str(out, " sgx=");
        append_str(out, d->sgx.core_name());
        append_str(out, " rev=");
        append_hex32(out, d->sgx.core_rev());
        append_str(out, " twod=");
        append_u32(out, d->sgx.twod_ready() ? 1u : 0u);
        append_str(out, " threed=");
        append_u32(out, d->sgx.threed_ready() ? 1u : 0u);
        append_str(out, " jobs=");
        append_u32(out, d->sgx.twod_jobs());
        append_str(out, " frames=");
        append_u32(out, d->sgx.threed_frames());
        append_str(out, " oom=");
        append_u32(out, d->sgx.threed_ooms());
        if (d->sgx.last_3d_err()) {
            append_str(out, " err3d=");
            append_u32(out, d->sgx.last_3d_err());
        }
        append_str(out, " faults=");
        append_u32(out, d->sgx.fault_count());
        if (d->sgx_pipe.decline_mask()) {
            append_str(out, " dec=");
            append_hex32(out, d->sgx_pipe.decline_mask());
            append_str(out, "/");
            append_hex32(out, d->sgx_pipe.decline_detail());
        }
        if (d->sgx_pipe.prof_frames()) {
            append_str(out, " prof=");
            append_u32(out, d->sgx_pipe.prof_geom_avg_us());
            append_str(out, "(");
            append_u32(out, d->sgx_pipe.prof_vs_avg_us());
            append_str(out, ")/");
            append_u32(out, d->sgx_pipe.prof_tex_avg_us());
            append_str(out, "/");
            append_u32(out, d->sgx_pipe.prof_submit_avg_us());
            append_str(out, "/");
            append_u32(out, d->sgx_pipe.prof_present_avg_us());
            append_str(out, "/");
            append_u32(out, d->sgx_pipe.prof_zup_avg_us());
            append_str(out, " sgx=");
            append_u32(out, d->sgx.prof_ta_avg_us());
            append_str(out, "/");
            append_u32(out, d->sgx.prof_ras_avg_us());
            append_str(out, "/");
            append_u32(out, d->sgx.prof_max_ntemps());
            append_str(out, " wait3d=");
            append_u32(out, d->sgx_pipe.prof_wait3d_avg_us());
            append_str(out, "/");
            append_hex32(out, d->sgx_pipe.prof_wait3d_who());
            append_str(out, " fs=");
            append_u32(out, d->sgx.prof_fast_draws());
            append_str(out, "/");
            append_u32(out, d->sgx.prof_slow_draws());
            append_str(out, "/");
            append_u32(out, d->sgx.prof_rmw_draws());
            append_str(out, " zls=");
            append_u32(out, d->sgx.prof_load_col());
            append_str(out, "/");
            append_u32(out, d->sgx.prof_load_z());
            append_str(out, "/");
            append_u32(out, d->sgx.prof_store_z());
            append_str(out, " rb=");
            append_u32(out, d->sgx.prof_rb_w());
            append_str(out, "x");
            append_u32(out, d->sgx.prof_rb_h());
            append_str(out, " tcl=");
            append_u32(out, d->sgx_pipe.prof_tcl_hw());
            append_str(out, "/");
            append_u32(out, d->sgx_pipe.prof_tcl_sw());
            if (d->sgx.prof_max_vs_insns()) {
                append_str(out, " vs=");
                append_u32(out, d->sgx.prof_max_vs_insns());
                append_str(out, "/");
                append_u32(out, d->sgx.prof_max_vs_ntemps());
                append_str(out, " mvp=");
                append_u32(out, d->sgx_pipe.prof_mvp_hits());
                append_str(out, "/");
                append_u32(out, d->sgx_pipe.prof_mvp_misses());
            }
            if (d->sgx_pipe.prof_tcl_bail()) {
                append_str(out, " tb=");
                append_hex32(out, d->sgx_pipe.prof_tcl_bail());
            }
            append_str(out, " fvs=");
            append_u32(out, d->sgx_pipe.prof_fvs_hits());
            append_str(out, "/");
            append_u32(out, d->sgx_pipe.prof_fvs_misses());
            if (d->sgx_pipe.prof_slow_bail()) {
                append_str(out, " bail=");
                append_hex32(out, d->sgx_pipe.prof_slow_bail());
            }
        }
    }
}

void psb_init_sgx(PoulsboDev& d) {
    if (d.mmio_size <= kPsbSgxOffset + 0x5000u) return;

    pvr::sgx::PlatformOps ops{};
    ops.mmio_base        = d.mmio + kPsbSgxOffset;
    ops.mmio_size        = (d.mmio_size - kPsbSgxOffset < kPsbSgxMaxSize)
                         ? (d.mmio_size - kPsbSgxOffset)
                         : kPsbSgxMaxSize;
    ops.ctx              = &d;
    ops.now_us           = psb_sgx_now_us;
    ops.delay_us         = psb_sgx_delay_us;
    ops.dma_alloc_page   = psb_sgx_dma_alloc_page;
    ops.dma_free_page    = psb_sgx_dma_free_page;
    ops.dma_alloc_buf    = psb_sgx_dma_alloc_buf;
    ops.dma_free_buf     = psb_sgx_dma_free_buf;
    ops.cache_clean      = psb_sgx_cache_flush;
    ops.cache_invalidate = psb_sgx_cache_flush;

    if (!d.sgx.init(ops)) {
        if (d.ring) usr::KlogLine(*d.ring).s("[poulsbo] PowerVR SGX init failed; falling back to display-only");
        return;
    }

    // Mirror every valid GTT page from BAR3 into the SGX linear surface window (0x80000000+)
    // so CPU (BAR2), display scanout (GTT), and SGX 2D/3D all share the exact same physical pages.
    if (d.gtt_enabled && d.gtt_va != 0 && d.base.vram_bytes >= 4096u) {
        const uint32_t pages = static_cast<uint32_t>(d.base.vram_bytes >> 12);
        uint32_t mapped = 0u;
        for (uint32_t p = 0; p < pages && p < d.gtt_max_entries; ++p) {
            const uint32_t pte = mmio_r32(d.gtt_va, static_cast<uintptr_t>(p) * 4u);
            if ((pte & kGttPteValid) == 0u) break;
            if (!d.sgx.map_surface_page(p * 4096u, pte & 0xFFFFF000u, false)) break;
            ++mapped;
        }
        if (mapped > 0u) {
            d.sgx.commit_mmu();
            d.sgx_vram_mapped = true;
            d.sgx_mapped_bytes = mapped * 4096u;
        }
    }

    if (d.sgx.twod_ready() && d.sgx_vram_mapped) {
        d.base.hw_2d_accel  = true;
        d.base.hw_fill_rect = psb_hw_fill_rect;
        d.base.hw_blit_2d   = psb_hw_blit_2d;
        d.base.hw_fill_area = psb_hw_fill_area;
        d.base.hw_copy_area = psb_hw_copy_area;
        d.base.hw_info      = "poulsbo-sgx535-2d";
    } else {
        d.base.hw_info      = "poulsbo-sgx535-disp";
    }

    // Bring up SGX535 3D TA/ISP/TSP/USSE pipeline and attach hardware rasterizer to FbDev.
    if (d.sgx.init_3d() && d.sgx_pipe.init(&d.sgx, d.sgx_vram_mapped)) {
        d.sgx_pipe.attach(d.base);
        d.base.hw_info = "poulsbo-sgx535-3d";
    }

    if (d.ring) {
        usr::KlogLine(*d.ring)
            .s("[poulsbo] ").s(d.sgx.core_name())
            .s(" id=0x").x(d.sgx.core_id(), 8)
            .s(" rev=0x").x(d.sgx.core_rev(), 8)
            .s(" twod=").u(d.sgx.twod_ready() ? 1u : 0u)
            .s(" threed=").u(d.sgx.threed_ready() ? 1u : 0u)
            .s(" out=0x").x(d.sgx.self_test_outside(), 8)
            .s(" in=0x").x(d.sgx.self_test_inside(), 8)
            .s(" mapped_kb=").u(d.sgx_mapped_bytes >> 10);
    }
}

} // namespace

FbDev* probe_intel_poulsbo_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // BAR0 = 512 KiB MMIO (VDC + SGX at +0x40000), BAR2 = 256 MiB GTT aperture, BAR3 = 256 KiB GTT PTE table.
    const uintptr_t mmio_va = abi::pci_bar_va(pinfo, 0);
    const uintptr_t aper_va = abi::pci_bar_va(pinfo, 2);
    if (mmio_va == 0 || aper_va == 0) return nullptr;

    PoulsboDev& d = g_psb;
    d = PoulsboDev{};
    d.mmio      = mmio_va;
    d.mmio_size = static_cast<size_t>(pinfo.bar[0].map_size);
    d.ring      = &ring;
    d.device_id = pinfo.device;

    // Inspect GTT PTE table via BAR3.
    d.gtt_enabled = (disp_r32(d.mmio, kRegPgetblCtl) & kPgetblEnabled) != 0u;
    const uintptr_t gtt_va = abi::pci_bar_va(pinfo, 3);
    if (gtt_va != 0 && pinfo.bar[3].map_size >= 4096u) {
        d.gtt_va          = gtt_va;
        d.gtt_max_entries = static_cast<uint32_t>(pinfo.bar[3].map_size / 4u);
    }

    size_t vram_bytes = static_cast<size_t>(pinfo.bar[2].map_size);
    if (vram_bytes > kPsbMaxVramBytes) vram_bytes = kPsbMaxVramBytes;
    if (d.gtt_enabled && d.gtt_va != 0) {
        const uint32_t max_pages = static_cast<uint32_t>(vram_bytes >> 12);
        d.gtt_valid_pages  = intel_disp::count_valid_gtt_pages(d.gtt_va, d.gtt_max_entries, max_pages);
        d.gtt_stolen_pages = d.gtt_valid_pages;

        // Expand GTT VRAM up to min(BAR2, 32 MiB) so fullscreen double/triple-buffered BOs fit in VRAM
        // for zero-copy CRTC page flips (and 1:1 SGX MMU direct-to-VRAM rendering).
        uint32_t target_pages = kPsbTargetVramBytes >> 12;
        if (target_pages > max_pages) target_pages = max_pages;
        if (target_pages > d.gtt_max_entries) target_pages = d.gtt_max_entries;
        uint32_t pas[kPsbGttChunkPages]{};
        uint32_t chunk_max = kPsbGttChunkPages;
        while (d.gtt_valid_pages < target_pages && d.gtt_extra_count < kPsbMaxGttChunks && chunk_max >= 16u) {
            uint32_t want = target_pages - d.gtt_valid_pages;
            if (want > chunk_max) want = chunk_max;
            uintptr_t va = 0u;
            uint32_t handle = 0u;
            if (!psb_sgx_dma_alloc_buf(&d, want, pas, va, handle, true)) {
                chunk_max >>= 1;
                continue;
            }
            for (uint32_t i = 0u; i < want; ++i) {
                mmio_w32(d.gtt_va, static_cast<uintptr_t>(d.gtt_valid_pages) * 4u,
                         (pas[i] & 0xFFFFF000u) | kGttPteValid);
                ++d.gtt_valid_pages;
            }
            d.gtt_extra_handles[d.gtt_extra_count++] = handle;
        }
        if (d.gtt_valid_pages > d.gtt_stolen_pages) {
            (void)mmio_r32(d.gtt_va, static_cast<uintptr_t>(d.gtt_valid_pages - 1u) * 4u);
            usr::KlogLine(ring)
                .s("[poulsbo] expanded GTT VRAM: stolen=").u(d.gtt_stolen_pages)
                .s(" total=").u(d.gtt_valid_pages)
                .s(" pages (").u((d.gtt_valid_pages * 4u) >> 10).s(" MiB)");
        }
        if (d.gtt_valid_pages > 0u) {
            const size_t gtt_bytes = static_cast<size_t>(d.gtt_valid_pages) * 4096u;
            if (gtt_bytes < vram_bytes) vram_bytes = gtt_bytes;
        }
    }
    if (vram_bytes < 64u * 1024u) return nullptr;

    // Detect active outputs and active pipe (Sony VAIO P uses Pipe B for 1600x768 LVDS).
    const uint32_t lvds  = disp_r32(d.mmio, kRegLvds);
    const uint32_t sdvob = disp_r32(d.mmio, kRegSdvob);
    d.lvds_active  = (lvds & kLvdsPortEn) != 0u;
    d.sdvob_active = (sdvob & (kSdvoEnable | kSdvoDetected)) != 0u;

    const ActivePipeInfo pipe_b = intel_disp::read_active_pipe(d.mmio, Pipe::kB);
    const ActivePipeInfo pipe_a = intel_disp::read_active_pipe(d.mmio, Pipe::kA);
    if (d.lvds_active && (lvds & kLvdsPipeBSel) != 0u && pipe_b.enabled) {
        d.active_pipe = Pipe::kB;
    } else if (pipe_b.enabled && pipe_b.plane_enabled) {
        d.active_pipe = Pipe::kB;
    } else if (pipe_a.enabled && pipe_a.plane_enabled) {
        d.active_pipe = Pipe::kA;
    } else {
        d.active_pipe = d.lvds_active ? Pipe::kB : Pipe::kA;
    }

    d.base.name           = "intel-poulsbo";
    d.base.hw_present     = true;
    d.base.hw_info        = "poulsbo-disp";
    d.base.pixels         = reinterpret_cast<volatile uint32_t*>(aper_va);
    d.base.vram_bytes     = vram_bytes;
    d.base.hw_set_mode    = psb_hw_set_mode;
    d.base.hw_set_scanout = psb_hw_set_scanout;
    d.base.hw_wait_idle   = psb_wait_idle;
    d.base.hw_flush       = psb_flush;
    d.base.hw_stop        = psb_stop;
    d.base.hw_status      = psb_hw_status;

    // Allocate 16 KiB physically contiguous <4 GiB DMA memory for 64x64 ARGB8888 hardware cursor.
    {
        uint64_t cur_pa = 0;
        uint64_t cur_va = 0;
        abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kPsbCursorBytes, 0, 140);
        sqe.aux[0] = reinterpret_cast<uintptr_t>(&cur_pa);
        sqe.aux[1] = reinterpret_cast<uintptr_t>(&cur_va);
        sqe.aux[2] = uint64_t{1} << 32;
        if (usr::ring_call(ring, sqe) == 0 && cur_pa != 0 && cur_va != 0 &&
            cur_pa + kPsbCursorBytes <= 0x100000000ULL) {
            d.cursor_va           = static_cast<uintptr_t>(cur_va);
            d.cursor_pa           = static_cast<uint32_t>(cur_pa);
            d.base.hw_cursor      = true;
            d.base.hw_cursor_set  = psb_hw_cursor_set;
            d.base.hw_cursor_move = psb_hw_cursor_move;
        }
    }

    // Bring up PowerVR SGX535 core (safe fallback to display-only if init fails).
    psb_init_sgx(d);

    // 1. Adopt firmware/bootloader 32bpp VBE/GOP mode if provided.
    abi::FbBootInfo binfo{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&binfo),
                                           sizeof(binfo), 6, 111)) == 0 &&
        binfo.present && binfo.width > 0 && binfo.height > 0 && binfo.bpp == 32u) {
        d.base.width    = binfo.width;
        d.base.height   = binfo.height;
        d.base.pitch    = binfo.pitch;
        d.base.bpp      = binfo.bpp;
        d.base.fb_bytes = static_cast<size_t>(binfo.pitch) * binfo.height;
        d.native_w      = binfo.width;
        d.native_h      = binfo.height;
        d.native_pitch  = binfo.pitch;
        usr::KlogLine(ring)
            .s("[poulsbo] adopted boot FB ")
            .u(binfo.width).s("x").u(binfo.height)
            .s(" pitch=").u(binfo.pitch)
            .s(" pipe=").s(d.active_pipe == Pipe::kB ? "B" : "A");
        return &d.base;
    }

    // 2. Adopt live BIOS hardware pipe mode (e.g., 1600x768 LVDS on Pipe B on Sony VAIO P).
    // Even when booting in VGA text mode, BIOS has already programmed the exact LVDS DPLL and
    // panel timings in HTOTAL/VTOTAL — preserve them instead of clobbering DPLL with CRT timings.
    const ActivePipeInfo& active = (d.active_pipe == Pipe::kB) ? pipe_b : pipe_a;
    if (active.enabled) {
        if (active.plane_enabled &&
            active.width > 0u && active.height > 0u && active.stride >= active.width * 4u &&
            active.bpp == 32u) {
            const size_t fb_bytes = static_cast<size_t>(active.stride) * active.height;
            if (active.surf_off + fb_bytes <= d.base.vram_bytes) {
                d.base.width        = active.width;
                d.base.height       = active.height;
                d.base.pitch        = active.stride;
                d.base.bpp          = 32u;
                d.base.fb_bytes     = fb_bytes;
                d.native_w          = active.width;
                d.native_h          = active.height;
                d.native_pitch      = active.stride;
                d.scanout_vram_off  = active.surf_off;
                usr::KlogLine(ring)
                    .s("[poulsbo] adopted live pipe ")
                    .s(d.active_pipe == Pipe::kB ? "B" : "A")
                    .s(" mode ").u(active.width).s("x").u(active.height)
                    .s(" stride=").u(active.stride);
                return &d.base;
            }
        } else if (d.lvds_active) {
            const Pipe pipe = d.active_pipe;
            const uint32_t htotal = disp_r32(d.mmio, htotal_reg(pipe));
            const uint32_t vtotal = disp_r32(d.mmio, vtotal_reg(pipe));
            const uint32_t dpll   = disp_r32(d.mmio, dpll_reg(pipe));
            const uint32_t fp0    = disp_r32(d.mmio, fp0_reg(pipe));
            const uint32_t pfit   = disp_r32(d.mmio, kRegPfitCtrl);
            const uint32_t ppst   = disp_r32(d.mmio, kRegPpStatus);
            const uint32_t panel_w = (htotal & 0xFFFu) + 1u;
            const uint32_t panel_h = (vtotal & 0xFFFu) + 1u;
            const uint32_t pitch_bytes = ((panel_w + 15u) & ~15u) * 4u;
            const size_t fb_bytes = static_cast<size_t>(pitch_bytes) * panel_h;
            usr::KlogLine(ring)
                .s("[poulsbo] bios pipe=").s(pipe == Pipe::kB ? "B" : "A")
                .s(" dpll=0x").x(dpll, 8).s(" fp0=0x").x(fp0, 8)
                .s(" lvds=0x").x(lvds, 8).s(" pfit=0x").x(pfit, 8)
                .s(" pp=0x").x(ppst, 8)
                .s(" htot=0x").x(htotal, 8).s(" vtot=0x").x(vtotal, 8);
            if (panel_w >= 320u && panel_w <= 4096u && panel_h >= 200u && panel_h <= 2160u &&
                fb_bytes <= d.base.vram_bytes) {
                // Transition cleanly from BIOS VGA text mode to native LVDS Pipe B scanout:
                // stop VGA + plane + pipe, clear panel fitter, set DPLL_VGA_MODE_DIS, re-enable pipe + plane.
                disp_w32(d.mmio, kRegVgaCntrl, kVgaDispDisable);
                disp_w32(d.mmio, dsp_cntr_reg(pipe), 0u);
                disp_w32(d.mmio, dsp_addr_reg(pipe), 0u);
                intel_disp::wait_vblank(d.mmio, pipe);
                disp_w32(d.mmio, pipe_conf_reg(pipe), 0u);
                for (uint32_t i = 0; i < 50000u; ++i) {
                    if ((disp_r32(d.mmio, pipe_conf_reg(pipe)) & kPipeConfState) == 0u) break;
                }
                if (pipe == Pipe::kB) disp_w32(d.mmio, kRegPfitCtrl, 0u);
                if ((dpll & kDpllVgaModeDis) == 0u) {
                    const uint32_t new_dpll = dpll | kDpllVgaModeDis | kDpllVcoEnable;
                    disp_w32(d.mmio, fp0_reg(pipe), fp0);
                    disp_w32(d.mmio, dpll_reg(pipe), new_dpll);
                    (void)disp_r32(d.mmio, dpll_reg(pipe));
                    spin_delay(40000u);
                    disp_w32(d.mmio, dpll_reg(pipe), new_dpll);
                    (void)disp_r32(d.mmio, dpll_reg(pipe));
                    spin_delay(20000u);
                }
                disp_w32(d.mmio, pipe_src_reg(pipe), ((panel_w - 1u) << 16) | (panel_h - 1u));
                disp_w32(d.mmio, dsp_size_reg(pipe), ((panel_h - 1u) << 16) | (panel_w - 1u));
                disp_w32(d.mmio, dsp_pos_reg(pipe), 0u);
                disp_w32(d.mmio, dsp_stride_reg(pipe), pitch_bytes);
                disp_w32(d.mmio, pipe_conf_reg(pipe), kPipeConfEnable);
                (void)disp_r32(d.mmio, pipe_conf_reg(pipe));
                intel_disp::program_linear_palette(d.mmio, pipe);
                intel_disp::wait_vblank(d.mmio, pipe);
                uint32_t dspcntr = kDspPlaneEnable | kDspPlaneGammaEn | kDspPlaneBgrx888;
                if (pipe == Pipe::kB) dspcntr |= kDspPlanePipeBSel;
                disp_w32(d.mmio, dsp_cntr_reg(pipe), dspcntr);
                disp_w32(d.mmio, dsp_addr_reg(pipe), 0u);
                (void)disp_r32(d.mmio, dsp_addr_reg(pipe));
                intel_disp::wait_vblank(d.mmio, pipe);

                d.base.width        = panel_w;
                d.base.height       = panel_h;
                d.base.pitch        = pitch_bytes;
                d.base.bpp          = 32u;
                d.base.fb_bytes     = fb_bytes;
                d.native_w          = panel_w;
                d.native_h          = panel_h;
                d.native_pitch      = pitch_bytes;
                d.scanout_vram_off  = 0u;
                usr::KlogLine(ring)
                    .s("[poulsbo] adopted BIOS LVDS pipe ")
                    .s(pipe == Pipe::kB ? "B" : "A")
                    .s(" panel ").u(panel_w).s("x").u(panel_h)
                    .s(" stride=").u(pitch_bytes);
                return &d.base;
            }
        }
    }

    // 3. Otherwise probe EDID over GPIO DDC and modeset via shared Intel display helpers.
    static EdidModeInfo s_psb_edid{};
    s_psb_edid = EdidModeInfo{};
    const bool got_edid = d.lvds_active
        ? (intel_disp::probe_edid_gpio(d.mmio, kRegGpioB, &s_psb_edid) ||
           intel_disp::probe_edid_gpio(d.mmio, kRegGpioA, &s_psb_edid))
        : (intel_disp::probe_edid_gpio(d.mmio, kRegGpioA, &s_psb_edid) ||
           intel_disp::probe_edid_gpio(d.mmio, kRegGpioB, &s_psb_edid));
    uint32_t init_w = 1024u, init_h = 768u;
    if (got_edid) {
        d.base.edid_data = s_psb_edid.raw;
        d.base.edid_len  = sizeof(s_psb_edid.raw);
        edid_pick_supported_mode(s_psb_edid, &init_w, &init_h);
    }
    if (!psb_hw_set_mode(&d.base, init_w, init_h, 32u)) {
        if ((init_w != 1024u || init_h != 768u) &&
            psb_hw_set_mode(&d.base, 1024u, 768u, 32u)) {
            return &d.base;
        }
        return nullptr;
    }
    return &d.base;
}

} // namespace fb
