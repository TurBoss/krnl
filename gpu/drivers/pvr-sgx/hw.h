// PowerVR SGX5xx / SGX535 hardware programming sequences
// Ported from sgx_init.h, sgx_kick.h, sgx_cookie.h, sgx_heap.h, sgx_scene.h,
// sgx_fire.h, and sgx_state.c of the open-source GMA500 / SGX535 driver.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "drivers/pvr-sgx/regs.h"
#include <stddef.h>
#include <stdint.h>

namespace pvr::sgx {

constexpr uint32_t kVoptCount          = 42u;
constexpr uint32_t kVoptDmsCtrl        = 8u;
constexpr uint32_t kVoptClkGate        = 38u;
constexpr uint32_t kCookieDwords       = 16u;
constexpr uint32_t kKickTimeoutUs      = 100000u;
constexpr uint32_t kPollSpinMax        = 4096u;
constexpr uint32_t kEventSpinMax       = 64u;
constexpr uint32_t kBifDrainTries      = 1000u;

// --- Low-Level Register Access & Poll Environment ---
struct HwEnv {
    uintptr_t mmio = 0;
    void*     ctx = nullptr;
    uint64_t (*now_us)(void* ctx) = nullptr;
    void     (*delay_us)(void* ctx, uint32_t us) = nullptr;
    uint32_t  use_ctrl = 0xFFFFu;

    uint32_t rd(uint32_t off) const {
        return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(mmio + off));
    }
    void wr(uint32_t off, uint32_t val) const {
        *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(val);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
    void wrb(uint32_t off, uint32_t val) const {
        wr(off, val);
        (void)rd(off);
    }
    uint64_t time_us() const {
        return now_us ? now_us(ctx) : 0ULL;
    }
    void sleep_us(uint32_t us) const {
        if (delay_us) {
            delay_us(ctx, us);
        } else {
            for (uint32_t i = 0; i < us * 64u; ++i) asm volatile("" ::: "memory");
        }
    }
};

inline bool poll_reg(const HwEnv& e, uint32_t off, uint32_t mask, uint32_t val,
                     uint32_t timeout_us, uint32_t spin_max = kPollSpinMax) {
    const uint64_t start = e.time_us();
    uint32_t spins = 0u;
    for (;;) {
        if ((e.rd(off) & mask) == val) return true;
        if (e.now_us) {
            if ((spins >= spin_max || (spins & 0xFFu) == 0u) &&
                (e.time_us() - start) >= timeout_us) {
                return false;
            }
        } else if (spins >= timeout_us * 16u) {
            return false;
        }
        ++spins;
        if (spins >= spin_max) e.sleep_us(50u);
    }
}

inline bool kick_wait_clear(const HwEnv& e, bool do_kick,
                            uint32_t kick_off, uint32_t kick_val,
                            uint32_t stat_off, uint32_t mask, uint32_t val,
                            uint32_t clear_off, uint32_t clear_val) {
    if (do_kick) e.wrb(kick_off, kick_val);
    const bool ok = poll_reg(e, stat_off, mask, val, kKickTimeoutUs);
    e.wrb(clear_off, clear_val);
    (void)poll_reg(e, stat_off, mask, 0u, kKickTimeoutUs);
    return ok;
}

// --- Core Revision Errata Workaround Table (sgx_init.h) ---
inline void set_vopt(const HwEnv& e, uint8_t vopt[kVoptCount]) {
    const uint32_t rev = e.rd(kRegCoreRevision);
    const uint32_t key = 100u + ((rev >> 8) & 0xFFu) * 10u + (rev & 0xFFu);
    for (uint32_t i = 0; i < kVoptCount; ++i) vopt[i] = 0u;
    int from = -1;
    switch (key) {
        case 107u: from = 2;  break;
        case 108u: from = 1;  break;
        case 109u: from = 0;  break;
        case 111u:
        case 113u: from = 13; break;
        default:   from = -1; break;
    }
    if (from >= 0) {
        for (uint32_t i = static_cast<uint32_t>(from); i < kVoptCount; ++i) vopt[i] = 1u;
    }
    if (key == 111u || key == 113u) vopt[31] = 1u;
}

// --- SGX535 Core Register Initialization (sgx_init.h) ---
inline uint32_t hw_init(const HwEnv& e, const uint8_t vopt[kVoptCount]) {
    uint32_t use_ctrl = 0xFFFFu;
    e.wrb(kRegBifMemArbConfig, 0xC07Cu);
    e.wr(kRegPdsCacheHostEnable, 0u);
    e.wr(kRegUseG0, 0u);
    e.wrb(kRegUseG1, 0u);
    e.wr(kRegDmsCtrl, vopt[kVoptDmsCtrl] ? 0x05021900u : 0x05188200u);
    e.wrb(kRegDmsAge, 0u);
    // 384 temporary registers, attributes from chunk 12, DOUT timeout disabled.
    e.wr(kRegUseTmpreg, 0x44u);
    e.wr(kRegPds, 0x0Cu | kPdsDoutTimeoutDisable);
    if (vopt[kVoptClkGate]) use_ctrl = 0x0100FFFFu;
    e.wrb(kRegCacheCtrl, use_ctrl);
    e.wrb(kRegUseCtrl, 0x7C000u);
    e.wr(kRegDpmAllocMode, 0u);
    e.wr(kRegEventPdsEnable, 0u);
    return use_ctrl;
}

// --- BIF Fault Clear, Drain, Invalidate & MMU Directory Arming ---
inline void bif_clear_fault(const HwEnv& e) {
    const uint32_t ctrl = e.rd(kRegBifCtrl);
    e.wr(kRegBifCtrl, ctrl | kBifCtrlClearFault);
    (void)e.rd(kRegBifCtrl);
    e.sleep_us(1000u);
    e.wr(kRegBifCtrl, ctrl & ~kBifCtrlClearFault);
    (void)e.rd(kRegBifCtrl);
}

inline bool bif_drain(const HwEnv& e) {
    for (uint32_t i = 0; i < kBifDrainTries; ++i) {
        if ((e.rd(kRegBifMemReqStat) & kBifMemReqReadsMask) == 0u) return true;
        e.sleep_us(1u);
    }
    return false;
}

inline void mmu_invalidate(const HwEnv& e) {
    const uint32_t ctrl = e.rd(kRegBifCtrl);
    const uint32_t paused = ctrl | kBifCtrlPause;
    e.wrb(kRegBifCtrl, paused);
    (void)bif_drain(e);

    const uint32_t bits = kBifCtrlInvalDc | kBifCtrlFlush;
    e.wr(kRegBifCtrl, paused | bits);
    e.wrb(kRegBifCtrl, paused & ~bits);

    e.wrb(kRegBifCtrl, ctrl & ~kBifCtrlPause);
}

inline void mmu_point(const HwEnv& e, uint32_t pd_phys) {
    e.wr(kRegBifDirListBase0, pd_phys);
    e.wr(kRegBifDirListBase1 + 4u, pd_phys);
    (void)e.rd(kRegBifDirListBase0);
    (void)e.rd(kRegBifDirListBase1 + 4u);
    mmu_invalidate(e);
}

inline void mmu_enable_requestors(const HwEnv& e) {
    const uint32_t ctrl = e.rd(kRegBifCtrl);
    e.wrb(kRegBifCtrl, ctrl & ~kBifMmuErMask);
}

// --- Cold Reset & Base Programming (psb_sgx_render.c::sgx_cold_init) ---
inline void cold_init(const HwEnv& e) {
    if (e.rd(kRegClkGateCtl) != kClkGateAllOn) {
        e.wrb(kRegClkGateCtl, kClkGateAllOn);
    }

    // Reset managed USE code base registers to DM_PIXEL, offset 0.
    for (uint32_t i = 0; i < kUseCodeBaseCount; ++i) {
        e.wr(kRegUseCodeBase0 + i * 4u, kUseDmPixel << kUseBaseDmShift);
    }

    // Hold all blocks in soft reset, clear BIF banks & directory bases while BIF is held.
    e.wrb(kRegSoftReset, kResetAll);
    e.sleep_us(1500u);

    e.wr(kRegBifBank0, 0u);
    e.wr(kRegBifBank1, 0u);
    e.wr(kRegBifDirListBase0, 0u);
    e.wr(kRegBifDirListBase1 + 4u, 0u);
    (void)e.rd(kRegBifBank1);

    // Release BIF first so requestor bases latch cleanly.
    e.wrb(kRegSoftReset, kResetAll & ~kResetBif);
    e.sleep_us(200u);

    e.wr(kRegBifTwodReqBase, kTwodBaseVa);
    e.wr(kRegPdsExecBase, kPdsExecVa);
    e.wrb(kRegBif3dReqBase, kRastgeomBaseVa);

    // Release remaining blocks and clear latched faults/events.
    e.wrb(kRegSoftReset, 0u);
    bif_clear_fault(e);

    e.wrb(kRegIspVistestCtrl, kIspVistestClearAll);
    e.wr(kRegEventHostEnable, 0u);
    e.wr(kRegEventHostEnable2, 0u);
    e.wr(kRegEventHostClear, e.rd(kRegEventStatus));
    e.wr(kRegEventHostClear2, e.rd(kRegEventStatus2));
    (void)e.rd(kRegEventStatus);
}

// --- Kick Preamble, TA Kick & Render Kick (sgx_kick.h) ---
inline void kick_preamble(const HwEnv& e) {
    (void)kick_wait_clear(e, true, kRegPdsInv1, 1u,
                          kRegEventStatus3, 0x44u, 0x44u,
                          kRegEventHostClear3, 0x44u);
    (void)kick_wait_clear(e, true, kRegPdsInvCsc, 1u,
                          kRegEventStatus3, 1u, 1u,
                          kRegEventHostClear3, 1u);
    (void)kick_wait_clear(e, true, kRegCacheCtrl, e.use_ctrl | 0x10000000u,
                          kRegEventStatus, kEvCacheInval, kEvCacheInval,
                          kRegEventHostClear, kEvCacheInval);
}

inline void kick_ta(const HwEnv& e) {
    e.wr(kRegBifTaReqBase, kRastgeomBaseVa);
    kick_preamble(e);
    e.wr(kRegPdsCtrl, 1u);
    e.wrb(kRegTaKick, 1u);
}

inline void kick_render(const HwEnv& e) {
    kick_preamble(e);
    e.wr(kReg3dCtrl, 1u);
    e.wr(kRegPdsCtrl, 1u);
    e.wrb(kReg3dKick, 1u);
}

// --- Scene Cookie & Parameter Heap Sizing (sgx_cookie.h / sgx_heap.h) ---
inline uint32_t roundup_pow2(uint32_t v) {
    if (!v) return 0u;
    const uint32_t m = v & 0x0FFFFFFFu;
    uint32_t p = 1u;
    while (m > p) p += p;
    return p;
}

inline bool scene_info(uint32_t w, uint32_t h, uint32_t cookie[kCookieDwords],
                       uint32_t& out_size, uint32_t& out_clear_start, uint32_t& out_clear_pages) {
    if (w == 0u || h == 0u || w > 4096u || h > 4096u) return false;
    const uint32_t tx = (w + 15u) >> 4;
    const uint32_t ty = (h + 15u) >> 4;
    auto align4 = [](uint32_t v) { return (v + 3u) & ~3u; };

    uint32_t mx = align4((tx + 1u) >> 1);
    uint32_t my = align4((ty + 1u) >> 1);
    uint32_t upt = 2u;

    if (w > 0x7FFu || h > 0x7FFu) {
        cookie[0] = 0x80000000u;
        upt = 4u;
        mx = align4((tx + 3u) >> 2);
        my = align4((ty + 3u) >> 2);
        cookie[2] = 0x80000000u | (mx << 22) | (mx << 13) | (mx * 3u);
        cookie[3] = (my << 22) | (my << 13) | (my * 3u);
    } else {
        cookie[0] = 0u;
        cookie[2] = (mx << 22) | (mx << 12) | mx;
        cookie[3] = (my << 22) | (my << 12) | my;
    }

    cookie[1] = mx * my;
    cookie[4] = mx * my;
    cookie[5] = ((ty - 1u) << 12) | (tx - 1u);
    cookie[6] = ((h - 1u) << 12) | (w - 1u);
    cookie[8] = 0u;

    const uint32_t px = upt * mx;
    const uint32_t py = upt * my;
    uint32_t p2 = roundup_pow2(px);
    const uint32_t p2y = roundup_pow2(py);
    if (p2y > p2) p2 = p2y;

    cookie[7]  = ((p2 * p2 * 4u) + 0xFFFu) & ~0xFFFu;
    const uint32_t base = cookie[7] + px * py * 12u;
    cookie[9]  = base;
    cookie[10] = base + 0x50u;
    cookie[11] = base + 0x50u + 0x90u;
    cookie[12] = 0u;
    cookie[13] = 0u;
    cookie[14] = 0u;
    cookie[15] = 0u;

    out_size        = base + 0x50u + 0x90u + 0x40u;
    out_clear_start = cookie[8] >> 12;
    out_clear_pages = ((cookie[7] + 0xFFFu) >> 12) - out_clear_start;
    return true;
}

// --- 2D Blitter Helpers (sgx_twod.h) ---
inline uint32_t twod_format_for_bpp(uint32_t bpp_bytes) {
    switch (bpp_bytes) {
        case 1u: return k2dFmt332Rgb;
        case 2u: return k2dFmt565Rgb;
        case 4u: return k2dFmt8888Argb;
        default: return 0u;
    }
}

inline void twod_build_trailer(uint32_t out[8], uint32_t fence_page_off, uint32_t seq) {
    out[0] = twod_surf_word(k2dDstSurfBh, k2dFmt8888Argb, 4u);
    out[1] = fence_page_off & k2dAddrMask;
    out[2] = k2dBlitBh | k2dRotNone | k2dCopyOrderTl2Br | k2dUseFill | twod_rop3(k2dRopPatCopy);
    out[3] = seq;
    out[4] = twod_xy(0u, 0u);
    out[5] = twod_xy(1u, 1u);
    out[6] = k2dFenceBh;
    out[7] = k2dFlushBh;
}

// --- ISP & Rasterizer State Word Encoding (sgx_state.c) ---
inline uint32_t isp_depth_word(bool depth_enabled, uint32_t depth_func, bool depth_write) {
    uint32_t w = (depth_enabled ? (depth_func & 7u) : 7u) << 22;
    if (!depth_write || !depth_enabled) w |= 1u << 20;
    return w;
}

inline uint32_t raster_word(uint32_t cull_face, bool front_ccw, bool y_flipped, bool flatshade) {
    uint32_t w = 0u;
    if (cull_face != 0u) {
        const uint32_t back = (cull_face == 2u) ? 1u : 0u;
        const uint32_t v = 1u + (((front_ccw ? 1u : 0u) ^ back ^ (y_flipped ? 1u : 0u)) & 1u);
        w |= v & 3u;
    }
    if (flatshade) w |= 3u << 17;
    return w;
}

} // namespace pvr::sgx
