// Reusable PowerVR SGX5xx / SGX535 2D/3D GPU core implementation
// Bus- and display-agnostic; zero PCI or Intel display dependencies.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/sgx.h"

namespace pvr::sgx {

namespace {

constexpr uint32_t kTwodSurfaceBias   = kSurfaceBaseVa - kTwodBaseVa; // 0x00100000 (1 MiB)
constexpr uint32_t kTwodTimeoutUs     = 200000u; // 200 ms

} // namespace

const char* Device::core_name() const {
    const uint32_t id = (core_id_ >> 16) & 0xFFFFu;
    switch (id) {
        case 0x0110u: return "SGX520";
        case 0x0111u: return "SGX530";
        case 0x0112u: return "SGX531";
        case 0x0113u: return "SGX535";
        case 0x0114u: return "SGX540";
        case 0x0115u: return "SGX545";
        case 0x011Cu: return "SGX544";
        default:      return "SGX5xx";
    }
}

bool Device::init(const PlatformOps& ops) {
    ops_ = ops;
    ready_ = false;
    twod_ready_ = false;
    twod_pending_ = false;
    twod_seq_ = 0u;
    twod_jobs_ = 0u;
    fault_count_ = 0u;
    last_fault_addr_ = 0u;
    last_fault_stat_ = 0u;

    if (!ops_.mmio_base || ops_.mmio_size < 0x5000u || !ops_.dma_alloc_page) {
        return false;
    }

    env_.mmio     = ops_.mmio_base;
    env_.ctx      = ops_.ctx;
    env_.now_us   = ops_.now_us;
    env_.delay_us = ops_.delay_us;
    env_.use_ctrl = 0xFFFFu;

    // 1. Probe silicon ID and revision before touching reset/MMU registers.
    core_id_  = env_.rd(kRegCoreId);
    core_rev_ = env_.rd(kRegCoreRevision);
    if (core_id_ == 0u || core_id_ == 0xFFFFFFFFu) {
        return false;
    }

    // 2. Initialize SGX two-level MMU and allocate 2D fence page.
    MmuAllocOps mmu_ops{};
    mmu_ops.ctx         = ops_.ctx;
    mmu_ops.alloc_page  = ops_.dma_alloc_page;
    mmu_ops.free_page   = ops_.dma_free_page;
    mmu_ops.cache_clean = ops_.cache_clean;
    if (!mmu_.init(mmu_ops)) {
        return false;
    }

    if (!ops_.dma_alloc_page(ops_.ctx, fence_pa_, fence_va_)) {
        mmu_.teardown();
        return false;
    }
    auto* fz = reinterpret_cast<volatile uint32_t*>(fence_va_);
    for (uint32_t i = 0; i < kMmuPageBytes / 4u; ++i) fz[i] = 0u;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (ops_.cache_clean) ops_.cache_clean(ops_.ctx, reinterpret_cast<const void*>(fence_va_), kMmuPageBytes);

    if (!mmu_.map_page(kTwodBaseVa, fence_pa_, false)) {
        stop();
        return false;
    }

    // 3. Bring up SGX core: cold reset, requestor bases, MMU enable, vopt/USE init, arm directory.
    cold_init(env_);
    mmu_enable_requestors(env_);
    set_vopt(env_, vopt_);
    env_.use_ctrl = hw_init(env_, vopt_);
    mmu_point(env_, mmu_.pd_phys());

    ready_ = true;

    // 4. Verify 2D blitter path end-to-end (MMU translation + slave port + fence writeback).
    twod_ready_ = twod_self_test();
    return true;
}

void Device::stop() {
    if (ready_) {
        (void)twod_wait_idle();
        env_.wrb(kRegEventHostEnable, 0u);
        env_.wrb(kRegEventHostEnable2, 0u);
        env_.wrb(kRegSoftReset, kResetAll);
        env_.sleep_us(1000u);
        env_.wrb(kRegSoftReset, 0u);
    }
    ready_ = false;
    twod_ready_ = false;
    twod_pending_ = false;
    if (fence_va_ && ops_.dma_free_page) {
        ops_.dma_free_page(ops_.ctx, fence_va_);
        fence_va_ = 0;
        fence_pa_ = 0;
    }
    mmu_.teardown();
}

bool Device::map_surface_page(uint32_t surface_off, uint32_t phys_addr, bool cached) {
    if (!mmu_.valid()) return false;
    return mmu_.map_page(kSurfaceBaseVa + (surface_off & ~0xFFFu), phys_addr, cached);
}

bool Device::map_surface_range(uint32_t surface_off, uint32_t phys_base, uint32_t bytes, bool cached) {
    if (!mmu_.valid()) return false;
    return mmu_.map_range(kSurfaceBaseVa + (surface_off & ~0xFFFu), phys_base, bytes, cached);
}

void Device::commit_mmu() {
    if (!ready_ || !mmu_.valid()) return;
    mmu_point(env_, mmu_.pd_phys());
}

void Device::check_and_clear_faults() {
    const uint32_t stat = env_.rd(kRegBifIntStat);
    if (stat == 0u) return;
    last_fault_stat_ = stat;
    last_fault_addr_ = env_.rd(kRegBifFault) & ~0xFFFu;
    ++fault_count_;
    bif_clear_fault(env_);
}

bool Device::twod_is_idle() const {
    return (env_.rd(kReg2dBlitStatus) & k2dStatusBusy) == 0u &&
           (env_.rd(kReg2dSocif) & k2dSocifFreeMask) == k2dSocifEmpty;
}

uint32_t Device::twod_read_fence() const {
    const auto* p = reinterpret_cast<const volatile uint32_t*>(fence_va_ + kTwodFencePixelOff);
    if (ops_.cache_invalidate) {
        ops_.cache_invalidate(ops_.ctx, const_cast<const uint32_t*>(reinterpret_cast<const uint32_t*>(fence_va_ + kTwodFencePixelOff)), sizeof(uint32_t));
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return abi::le32_to_cpu(*p);
}

bool Device::twod_push(const uint32_t* words, uint32_t count) {
    const uint64_t start = env_.time_us();
    uint32_t spins = 0u;
    while (count > 0u) {
        const uint32_t chunk = (count < k2dFifoChunk) ? count : k2dFifoChunk;
        while ((env_.rd(kReg2dSocif) & k2dSocifFreeMask) < chunk) {
            if (env_.now_us) {
                if ((env_.time_us() - start) >= kTwodTimeoutUs) return false;
            } else if (++spins > 200000u) {
                return false;
            }
            env_.sleep_us(20u);
        }
        for (uint32_t i = 0; i < chunk; ++i) {
            env_.wr(kReg2dSlavePort + i * 4u, words[i]);
        }
        (void)env_.rd(kReg2dSlavePort + (chunk - 1u) * 4u);
        words += chunk;
        count -= chunk;
    }
    return true;
}

bool Device::twod_submit_with_fence(const uint32_t* words, uint32_t count) {
    if (!ready_ || !fence_va_) return false;
    if ((env_.rd(kRegBifCtrl) & kBifMmuErMask) != 0u) {
        mmu_enable_requestors(env_);
    }
    if (env_.rd(kRegBifTwodReqBase) != kTwodBaseVa) {
        env_.wrb(kRegBifTwodReqBase, kTwodBaseVa);
    }

    uint32_t seq = ++twod_seq_;
    if (seq == 0u) seq = ++twod_seq_;

    uint32_t trailer[8];
    twod_build_trailer(trailer, kTwodFencePixelOff, seq);

    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    env_.wr(kRegEventHostClear, kEvTwodComplete);

    if (count > 0u && !twod_push(words, count)) {
        check_and_clear_faults();
        return false;
    }
    if (!twod_push(trailer, 8u)) {
        check_and_clear_faults();
        return false;
    }
    twod_pending_ = true;
    ++twod_jobs_;
    return true;
}

bool Device::twod_wait_idle() {
    if (!ready_ || !twod_pending_) return true;

    const uint64_t start = env_.time_us();
    uint32_t spins = 0u;
    uint32_t idle_seen = 0u;
    for (;;) {
        if (twod_read_fence() == twod_seq_) {
            env_.wr(kRegEventHostClear, kEvTwodComplete);
            twod_pending_ = false;
            check_and_clear_faults();
            return true;
        }
        if ((env_.rd(kRegEventStatus) & kEvTwodComplete) != 0u) {
            env_.wr(kRegEventHostClear, kEvTwodComplete);
            if (twod_read_fence() == twod_seq_) {
                twod_pending_ = false;
                check_and_clear_faults();
                return true;
            }
        }
        if (twod_is_idle()) {
            if (++idle_seen >= 64u) {
                twod_pending_ = false;
                check_and_clear_faults();
                return twod_read_fence() == twod_seq_;
            }
        } else {
            idle_seen = 0u;
        }
        if (env_.now_us) {
            if ((spins >= kEventSpinMax || (spins & 0xFFu) == 0u) &&
                (env_.time_us() - start) >= kTwodTimeoutUs) {
                twod_pending_ = false;
                check_and_clear_faults();
                return false;
            }
        } else if (spins > 400000u) {
            twod_pending_ = false;
            check_and_clear_faults();
            return false;
        }
        ++spins;
        if (spins >= kEventSpinMax) env_.sleep_us(50u);
    }
}

bool Device::twod_self_test() {
    if (!twod_submit_with_fence(nullptr, 0u)) return false;
    if (!twod_wait_idle()) return false;
    return fault_count_ == 0u;
}

bool Device::twod_fill(uint32_t dst_off, uint32_t stride_bytes,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                       uint32_t bpp_bytes, uint32_t pixel) {
    if (!twod_ready_ || w == 0u || h == 0u) return false;
    const uint32_t fmt = twod_format_for_bpp(bpp_bytes);
    if (fmt == 0u) return false;
    if (stride_bytes == 0u || (stride_bytes & 3u) != 0u || stride_bytes > k2dSurfStrideMask) return false;
    if (x + w > k2dCoordMax + 1u || y + h > k2dCoordMax + 1u) return false;
    if ((dst_off & 3u) != 0u || dst_off >= k2dReach - kTwodSurfaceBias) return false;

    const uint32_t req_off = kTwodSurfaceBias + dst_off;
    uint32_t cmd[6];
    cmd[0] = twod_surf_word(k2dDstSurfBh, fmt, stride_bytes);
    cmd[1] = req_off & k2dAddrMask;
    cmd[2] = k2dBlitBh | k2dRotNone | k2dCopyOrderTl2Br | k2dUseFill | twod_rop3(k2dRopPatCopy);
    cmd[3] = pixel;
    cmd[4] = twod_xy(x, y);
    cmd[5] = twod_xy(w, h);

    if (!twod_submit_with_fence(cmd, 6u)) return false;
    return twod_wait_idle();
}

bool Device::twod_copy(uint32_t dst_off, uint32_t dst_stride,
                       uint32_t src_off, uint32_t src_stride,
                       uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                       uint32_t w, uint32_t h, uint32_t bpp_bytes) {
    if (!twod_ready_ || w == 0u || h == 0u) return false;
    const uint32_t fmt = twod_format_for_bpp(bpp_bytes);
    if (fmt == 0u) return false;
    if (dst_stride == 0u || (dst_stride & 3u) != 0u || dst_stride > k2dSurfStrideMask) return false;
    if (src_stride == 0u || (src_stride & 3u) != 0u || src_stride > k2dSurfStrideMask) return false;
    if (dx + w > k2dCoordMax + 1u || dy + h > k2dCoordMax + 1u) return false;
    if (sx + w > k2dCoordMax + 1u || sy + h > k2dCoordMax + 1u) return false;
    if ((dst_off & 3u) != 0u || dst_off >= k2dReach - kTwodSurfaceBias) return false;
    if ((src_off & 3u) != 0u || src_off >= k2dReach - kTwodSurfaceBias) return false;

    // Choose copy order for safe overlapping copies (memmove semantics).
    bool xback = false;
    bool yback = false;
    if (dst_off == src_off) {
        if (dy > sy) {
            yback = true;
        } else if (dy == sy && dx > sx) {
            xback = true;
        }
    }
    const uint32_t order = xback ? (yback ? k2dCopyOrderBr2Tl : k2dCopyOrderTr2Bl)
                                 : (yback ? k2dCopyOrderBl2Tr : k2dCopyOrderTl2Br);
    const uint32_t dst_x = xback ? (dx + w - 1u) : dx;
    const uint32_t dst_y = yback ? (dy + h - 1u) : dy;
    const uint32_t src_x = xback ? (sx + w - 1u) : sx;
    const uint32_t src_y = yback ? (sy + h - 1u) : sy;

    uint32_t cmd[9];
    cmd[0] = twod_surf_word(k2dDstSurfBh, fmt, dst_stride);
    cmd[1] = (kTwodSurfaceBias + dst_off) & k2dAddrMask;
    cmd[2] = twod_surf_word(k2dSrcSurfBh, fmt, src_stride);
    cmd[3] = (kTwodSurfaceBias + src_off) & k2dAddrMask;
    cmd[4] = k2dSrcOffBh | twod_xy(src_x, src_y);
    cmd[5] = k2dBlitBh | k2dRotNone | order | k2dUseFill | twod_rop3(k2dRopSrcCopy);
    cmd[6] = 0u;
    cmd[7] = twod_xy(dst_x, dst_y);
    cmd[8] = twod_xy(w, h);

    if (!twod_submit_with_fence(cmd, 9u)) return false;
    return twod_wait_idle();
}

} // namespace pvr::sgx
