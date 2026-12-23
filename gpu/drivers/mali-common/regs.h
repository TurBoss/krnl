// Arm Mali registers that Bifrost (JM) and Valhall (CSF) share: GPU control, interrupt blocks, MMU address spaces
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "common/hwio.h"

// Host tests supply their own register accessors.
#ifdef MALI_MMIO_HOST
uint32_t mali_host_rd(const volatile uint32_t* base, uint32_t off);
void mali_host_wr(volatile uint32_t* base, uint32_t off, uint32_t v);
#endif

namespace fb::mali_common {

struct Mmio {
    volatile uint32_t* base = nullptr;

#ifdef MALI_MMIO_HOST
    uint32_t rd(uint32_t off) const { return mali_host_rd(base, off); }
    void wr(uint32_t off, uint32_t v) const { mali_host_wr(base, off, v); }
#else
    uint32_t rd(uint32_t off) const { return usr::mmio_le_r32(reinterpret_cast<uintptr_t>(base) + off); }
    void wr(uint32_t off, uint32_t v) const { usr::mmio_le_w32(reinterpret_cast<uintptr_t>(base) + off, v); }
#endif
    uint64_t rd64(uint32_t off) const { return rd(off) | uint64_t(rd(off + 4)) << 32; }
    void wr64(uint32_t off, uint64_t v) const {
        wr(off, uint32_t(v));
        wr(off + 4, uint32_t(v >> 32));
    }
};

// GPU control (0x0000)
constexpr uint32_t kGpuId            = 0x0000u;
constexpr uint32_t kL2Features       = 0x0004u;
constexpr uint32_t kCoreFeatures     = 0x0008u;
constexpr uint32_t kTilerFeatures    = 0x000Cu;
constexpr uint32_t kMemFeatures      = 0x0010u;
constexpr uint32_t kMmuFeatures      = 0x0014u;
constexpr uint32_t kAsPresent        = 0x0018u;
constexpr uint32_t kGpuIrqRawstat    = 0x0020u;
constexpr uint32_t kGpuIrqClear      = 0x0024u;
constexpr uint32_t kGpuIrqMask       = 0x0028u;
constexpr uint32_t kGpuCommand       = 0x0030u; // encoding differs between JM and CSF
constexpr uint32_t kGpuStatus        = 0x0034u;
constexpr uint32_t kGpuFaultStatus   = 0x003Cu;
constexpr uint32_t kGpuFaultAddrLo   = 0x0040u;
constexpr uint32_t kShaderPresentLo  = 0x0100u;
constexpr uint32_t kTilerPresentLo   = 0x0110u;
constexpr uint32_t kL2PresentLo      = 0x0120u;
constexpr uint32_t kShaderReadyLo    = 0x0140u;
constexpr uint32_t kTilerReadyLo     = 0x0150u;
constexpr uint32_t kL2ReadyLo        = 0x0160u;
constexpr uint32_t kShaderPwronLo    = 0x0180u;
constexpr uint32_t kTilerPwronLo     = 0x0190u;
constexpr uint32_t kL2PwronLo        = 0x01A0u;
constexpr uint32_t kL2PwrtransLo     = 0x0220u;

constexpr uint32_t kGpuIrqFault          = 1u << 0;
constexpr uint32_t kGpuIrqResetCompleted = 1u << 8;
constexpr uint32_t kGpuIrqPowerChanged   = 1u << 9;
constexpr uint32_t kGpuIrqCleanCachesDone = 1u << 17;

constexpr uint32_t kGpuStatusActive = 1u << 0;

// GPU_ID fields
constexpr uint32_t gpu_arch_major(uint32_t id) { return id >> 28; }
constexpr uint32_t gpu_arch_minor(uint32_t id) { return (id >> 24) & 0xFu; }
constexpr uint32_t gpu_arch_rev(uint32_t id) { return (id >> 20) & 0xFu; }
constexpr uint32_t gpu_prod_major(uint32_t id) { return (id >> 16) & 0xFu; }
constexpr uint32_t gpu_ver_major(uint32_t id) { return (id >> 12) & 0xFu; }
constexpr uint32_t gpu_ver_minor(uint32_t id) { return (id >> 4) & 0xFFu; }
// MMU_FEATURES: virtual and physical address bits
constexpr uint32_t mmu_va_bits(uint32_t f) { return f & 0xFFu; }
constexpr uint32_t mmu_pa_bits(uint32_t f) { return (f >> 8) & 0xFFu; }

// Job interrupts (0x1000): job slots on JM, the CSF global and group interfaces on CSF
constexpr uint32_t kJobIrqRawstat = 0x1000u;
constexpr uint32_t kJobIrqClear   = 0x1004u;
constexpr uint32_t kJobIrqMask    = 0x1008u;

// MMU (0x2000) and its address spaces
constexpr uint32_t kMmuIrqRawstat = 0x2000u;
constexpr uint32_t kMmuIrqClear   = 0x2004u;
constexpr uint32_t kMmuIrqMask    = 0x2008u;

constexpr uint32_t kAsBase         = 0x2400u;
constexpr uint32_t kAsStride       = 0x0040u;
constexpr uint32_t kAsTranstabLo   = 0x0000u;
constexpr uint32_t kAsTranstabHi   = 0x0004u;
constexpr uint32_t kAsMemattrLo    = 0x0008u;
constexpr uint32_t kAsMemattrHi    = 0x000Cu;
constexpr uint32_t kAsLockaddrLo   = 0x0010u;
constexpr uint32_t kAsCommand      = 0x0018u;
constexpr uint32_t kAsFaultStatus  = 0x001Cu;
constexpr uint32_t kAsFaultAddrLo  = 0x0020u;
constexpr uint32_t kAsStatus       = 0x0028u;
constexpr uint32_t kAsTranscfgLo   = 0x0030u;
constexpr uint32_t kAsTranscfgHi   = 0x0034u;

constexpr uint32_t as_reg(uint32_t as, uint32_t reg) { return kAsBase + as * kAsStride + reg; }

constexpr uint32_t kAsCmdUpdate  = 1u;
constexpr uint32_t kAsCmdLock    = 2u;
constexpr uint32_t kAsCmdFlushMem = 5u;
constexpr uint32_t kAsStatusActive = 1u << 0;

// AS_FAULTSTATUS fields
constexpr uint32_t as_fault_exception(uint32_t s) { return s & 0xFFu; }
constexpr uint32_t as_fault_access(uint32_t s) { return (s >> 8) & 3u; } // atomic, execute, read, write

// AS_TRANSCFG (panthor_mmu_regs.h)
constexpr uint64_t kTranscfgAarch64_4k = 6u;
constexpr uint64_t transcfg_ina_bits(uint32_t x) { return uint64_t(x) << 6; }
constexpr uint64_t kTranscfgPtwMemattrWb = 2ull << 24;
constexpr uint64_t kTranscfgPtwReadAlloc = 1ull << 30;

// AS_MEMATTR: one byte per attribute index of the page table entries (AArch64 mode)
constexpr uint8_t memattr_alloc(bool write, bool read) { return uint8_t((3u << 2) | (write ? 1u : 0u) | (read ? 2u : 0u)); }
constexpr uint8_t kMemattrShMidgardInner = 0u << 4;
constexpr uint8_t kMemattrNonCached      = 1u << 6;
constexpr uint8_t kMemattrWriteBack      = 2u << 6;

} // namespace fb::mali_common
