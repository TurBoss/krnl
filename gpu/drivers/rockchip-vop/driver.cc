// Rockchip RK3326 / PX30 VOPB scanout + PWM1 LCD backlight driver (R36S)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/drm.h"
#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "drivers/fb_drv.h"

namespace fb {
namespace {

// Rockchip PX30 / RK3326 VOPB register offsets (base 0xFF460000).
constexpr uint32_t kVopRegCfgDone    = 0x0000u;
constexpr uint32_t kVopVersionInfo   = 0x0004u;
constexpr uint32_t kVopSysCtrl       = 0x0008u;
constexpr uint32_t kVopIntrClear0    = 0x0014u;
constexpr uint32_t kVopIntrRawSts0   = 0x001Cu;
constexpr uint32_t kVopWin0Ctrl0     = 0x0030u;
constexpr uint32_t kVopWin0Vir       = 0x003Cu;
constexpr uint32_t kVopWin0YrgbMst   = 0x0040u;
constexpr uint32_t kVopWin0ActInfo   = 0x0048u;
constexpr uint32_t kVopWin0DspInfo   = 0x004Cu;

constexpr uint32_t kVopSysStandbyEn  = 1u << 22;
constexpr uint32_t kVopIntrFs        = 1u << 3;
constexpr uint32_t kVopIntrFsNew     = 1u << 4;
constexpr uint32_t kVopWin0En        = 1u << 0;
constexpr uint32_t kVopWin0FmtMask   = 0x7u << 1; // 0 = ARGB8888

// Rockchip PWM0..3 controller (base 0xFF200000); R36S LCD backlight uses PWM1 (+0x10).
constexpr uint32_t kPwmChStride      = 0x10u;
constexpr uint32_t kPwmBacklightCh   = 1u;
constexpr uint32_t kPwmPeriodHpr     = 0x04u;
constexpr uint32_t kPwmDutyLpr       = 0x08u;
constexpr uint32_t kPwmCtrl          = 0x0Cu;

constexpr uint32_t kPwmCtrlEn        = 1u << 0;
constexpr uint32_t kPwmCtrlModeCont  = 1u << 1;
constexpr uint32_t kPwmCtrlDutyPos   = 1u << 3;
constexpr uint32_t kPwmDefaultPeriod = 25000u; // ~1 kHz at 24 MHz

inline uint32_t rd32(volatile uint32_t* base, uint32_t off) {
    return base[off >> 2];
}

inline void wr32(volatile uint32_t* base, uint32_t off, uint32_t val) {
    base[off >> 2] = val;
}

inline void dma_barrier() {
#if defined(__aarch64__)
    asm volatile("dsb osh" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

struct RkVop {
    FbDev fb{};
    abi::IoRing* ring = nullptr;
    volatile uint32_t* vop = nullptr;
    volatile uint32_t* pwm = nullptr;
    uint64_t fb_pa = 0;
    uint32_t vop_version = 0;
    uint32_t pwm_period = kPwmDefaultPeriod;
    uint32_t backlight_pct = 80u;
    bool active = false;

    void set_backlight(uint32_t pct) {
        if (pct > 100u) pct = 100u;
        backlight_pct = pct;
        if (!pwm) return;
        const uint32_t ch = kPwmBacklightCh * kPwmChStride;
        uint32_t period = rd32(pwm, ch + kPwmPeriodHpr);
        if (period < 100u || period > 0x00FFFFFFu) {
            period = pwm_period ? pwm_period : kPwmDefaultPeriod;
            wr32(pwm, ch + kPwmPeriodHpr, period);
        } else {
            pwm_period = period;
        }
        const uint32_t duty = static_cast<uint32_t>((static_cast<uint64_t>(period) * pct) / 100u);
        wr32(pwm, ch + kPwmDutyLpr, duty);
        const uint32_t ctrl = kPwmCtrlModeCont | kPwmCtrlDutyPos | (pct > 0u ? kPwmCtrlEn : 0u);
        wr32(pwm, ch + kPwmCtrl, ctrl);
    }

    void wait_vsync() const {
        if (!vop) return;
        if ((rd32(vop, kVopSysCtrl) & kVopSysStandbyEn) != 0) return;
        // Clear pending frame-start flag and wait for the next VSync pulse (~16.7ms at 60Hz).
        wr32(vop, kVopIntrClear0, kVopIntrFs | kVopIntrFsNew);
        for (uint32_t spin = 0; spin < 25000u; ++spin) {
            const uint32_t raw = rd32(vop, kVopIntrRawSts0);
            if ((raw & (kVopIntrFs | kVopIntrFsNew)) != 0) {
                wr32(vop, kVopIntrClear0, kVopIntrFs | kVopIntrFsNew);
                return;
            }
            if ((spin & 255u) == 255u && ring) {
                (void)usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 145));
            }
        }
    }

    void commit_scanout(uint64_t pa, uint32_t pitch, uint32_t w, uint32_t h, bool vsync) {
        if (!vop || !pa) return;
        // Preserve U-Boot MIPI-DSI panel timings; update Win0 scanout base, stride, and format.
        const uint32_t ctrl0 = (rd32(vop, kVopWin0Ctrl0) & ~kVopWin0FmtMask) | kVopWin0En;
        wr32(vop, kVopWin0Ctrl0, ctrl0);
        wr32(vop, kVopWin0Vir, pitch >> 2);
        wr32(vop, kVopWin0YrgbMst, static_cast<uint32_t>(pa));
        if (w && h) {
            const uint32_t info = ((h - 1u) << 16) | (w - 1u);
            if (rd32(vop, kVopWin0ActInfo) == 0u) wr32(vop, kVopWin0ActInfo, info);
            if (rd32(vop, kVopWin0DspInfo) == 0u) wr32(vop, kVopWin0DspInfo, info);
        }
        dma_barrier();
        wr32(vop, kVopRegCfgDone, 1u);
        if (vsync) wait_vsync();
    }
};

RkVop g_vop{};

bool vop_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    if (!self || !g_vop.vop || !g_vop.fb_pa) return false;
    if ((vram_off & 3u) != 0) return false;
    if (static_cast<uint64_t>(vram_off) + self->fb_bytes > self->vram_bytes) return false;
    g_vop.commit_scanout(g_vop.fb_pa + vram_off, self->pitch, self->width, self->height, vsync);
    return true;
}

void vop_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    if (!self || !self->width || !self->height) return;
    abi::DrmModeInfo info{};
    info.width = static_cast<uint16_t>(self->width);
    info.height = static_cast<uint16_t>(self->height);
    info.refresh_hz = 60u;
    info.clock_khz = 25175u;
    info.hsync_start = static_cast<uint16_t>(self->width + 16u);
    info.hsync_end = static_cast<uint16_t>(info.hsync_start + 96u);
    info.htotal = static_cast<uint16_t>(info.hsync_end + 48u);
    info.vsync_start = static_cast<uint16_t>(self->height + 10u);
    info.vsync_end = static_cast<uint16_t>(info.vsync_start + 2u);
    info.vtotal = static_cast<uint16_t>(info.vsync_end + 33u);
    info.flags = abi::kDrmModeFlagCurrent | abi::kDrmModeFlagPreferred |
                 abi::kDrmModeFlagNHSync | abi::kDrmModeFlagNVSync;
    (void)out.push(info);
}

void append_str(gpu::Vec<char>& out, const char* s) {
    while (s && *s) (void)out.push(*s++);
}

void append_u32(gpu::Vec<char>& out, uint32_t v) {
    char buf[12];
    unsigned n = 0;
    do {
        buf[n++] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    } while (v && n < sizeof(buf));
    while (n) (void)out.push(buf[--n]);
}

void vop_status(FbDev*, gpu::Vec<char>& out) {
    append_str(out, " backlight=");
    append_u32(out, g_vop.backlight_pct);
}

bool str_eq(const char* a, size_t len, const char* b) {
    size_t i = 0;
    for (; i < len && b[i] != '\0'; ++i) {
        if (a[i] != b[i]) return false;
    }
    return i == len && b[i] == '\0';
}

bool vop_set(FbDev*, const char* key, size_t len, uint32_t value) {
    if (str_eq(key, len, "backlight")) {
        g_vop.set_backlight(value);
        return true;
    }
    return false;
}

bool dma_alloc_fb(abi::IoRing& ring, uint32_t bytes, uint64_t& pa, uintptr_t& va) {
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, 0, 142);
    uint64_t v = 0;
    pa = 0;
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&v);
    if (usr::ring_call(ring, sqe) != 0 || !pa || !v) return false;
    va = static_cast<uintptr_t>(v);
    return true;
}

} // namespace

FbDev* probe_rk_vop(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (dev.kind != abi::kPlatformRkVop || !dev.mmio_va || g_vop.active) return nullptr;
    // Only bind the VOPB instance (not the companion PWM platform device).
    if (dev.mmio_size < 0x100u) return nullptr;

    g_vop = RkVop{};
    g_vop.ring = &ring;
    g_vop.vop = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(dev.mmio_va));
    g_vop.vop_version = rd32(g_vop.vop, kVopVersionInfo);

    // Map the companion Rockchip PWM controller (second kPlatformRkVop entry, IRQ 0).
    for (uint32_t i = 0; i < 8u; ++i) {
        abi::PlatformDevInfo pdev{};
        abi::Sqe map = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&pdev),
                                     sizeof(pdev), abi::kDevMapPlatform, 143);
        map.aux[0] = i;
        map.aux[1] = abi::kPlatformRkVop;
        const int32_t rc = usr::ring_call(ring, map);
        if (rc == abi::kErrNoEnt) break;
        if (rc == 0 && pdev.kind == abi::kPlatformRkVop && pdev.mmio_va && pdev.mmio_va != dev.mmio_va) {
            g_vop.pwm = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(pdev.mmio_va));
            break;
        }
    }

    // Reuse U-Boot simple-framebuffer (640x480x32 on R36S) if present, else allocate DMA FB.
    uint32_t width = 0, height = 0, pitch = 0;
    uintptr_t fb_va = 0;
    uint64_t fb_pa = 0;
    size_t vram_bytes = 0;

    abi::FbBootInfo boot{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&boot),
                                           sizeof(boot), 6, 144)) == 0 &&
        boot.present && boot.fb_va && boot.fb_dma && boot.width && boot.height && boot.bpp == 32u) {
        width = boot.width;
        height = boot.height;
        pitch = boot.pitch ? boot.pitch : (width * 4u);
        fb_va = static_cast<uintptr_t>(boot.fb_va);
        fb_pa = boot.fb_dma;
        vram_bytes = boot.mapped_bytes ? boot.mapped_bytes
                                       : static_cast<size_t>((static_cast<uint64_t>(pitch) * height + 4095u) & ~4095ULL);
    } else {
        constexpr uint32_t kMaxDma = abi::kDmaAllocMaxPages * 4096u;
        if (dma_alloc_fb(ring, 640u * 480u * 4u, fb_pa, fb_va)) {
            width = 640u;
            height = 480u;
            pitch = width * 4u;
            vram_bytes = 640u * 480u * 4u;
        } else if (dma_alloc_fb(ring, kMaxDma, fb_pa, fb_va)) {
            width = 320u;
            height = 200u;
            pitch = width * 4u;
            vram_bytes = kMaxDma;
        } else {
            return nullptr;
        }
    }

    g_vop.fb_pa = fb_pa;
    g_vop.active = true;
    if (g_vop.pwm) {
        // Read current backlight duty if U-Boot already enabled PWM1, else set 80%.
        const uint32_t ch = kPwmBacklightCh * kPwmChStride;
        const uint32_t period = rd32(g_vop.pwm, ch + kPwmPeriodHpr);
        const uint32_t duty = rd32(g_vop.pwm, ch + kPwmDutyLpr);
        if (period >= 100u && period <= 0x00FFFFFFu && duty <= period &&
            (rd32(g_vop.pwm, ch + kPwmCtrl) & kPwmCtrlEn) != 0) {
            g_vop.pwm_period = period;
            g_vop.backlight_pct = static_cast<uint32_t>((static_cast<uint64_t>(duty) * 100u) / period);
        } else {
            g_vop.set_backlight(80u);
        }
    }
    g_vop.commit_scanout(fb_pa, pitch, width, height, false);

    FbDev& fb = g_vop.fb;
    fb = FbDev{};
    fb.name = "rockchip-vop";
    fb.hw_present = true;
    fb.hw_info = "Rockchip RK3326 VOPB + PWM1 backlight";
    fb.width = width;
    fb.height = height;
    fb.pitch = pitch;
    fb.bpp = 32u;
    fb.pixels = reinterpret_cast<volatile uint32_t*>(fb_va);
    fb.fb_bytes = static_cast<size_t>((static_cast<uint64_t>(pitch) * height + 4095u) & ~4095ULL);
    fb.fb_dma = fb_pa;
    fb.vram_bytes = vram_bytes;
    fb.hw_set_scanout = vop_set_scanout;
    fb.hw_get_modes = vop_get_modes;
    fb.hw_status = vop_status;
    fb.hw_set = vop_set;

    usr::KlogLine(ring).s("[rk-vop] VOPB ver=0x").x(g_vop.vop_version, 8)
        .s(" ").u(width).s("x").u(height).s("x32 pa=0x").x(static_cast<uint32_t>(fb_pa))
        .s(" bl=").u(g_vop.backlight_pct).s("%");
    return &fb;
}

} // namespace fb
