// Host services of the SGX core over the kernel ring, for the drivers that find one: clock, DMA memory, cache maintenance
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "common/vec.h"
#include "drivers/pvr-sgx/pipe.h"
#include "drivers/pvr-sgx/sgx.h"

namespace pvr::sgx {

// All of PlatformOps but the core and its registers. snooped: at most the CPU's own line flush is needed (x86); otherwise
// the kernel maintains the caches, and every read of GPU output needs it.
void ring_host_ops(PlatformOps& ops, abi::IoRing& ring, bool snooped);

// ctx is the ring
bool ring_dma_alloc_buf(void* ctx, uint32_t pages, uint32_t* out_pas, uintptr_t& out_va, uint32_t& out_handle, bool want_wc);
void cpu_cache_flush(void* ctx, const void* addr, size_t bytes);

// Core, frame and profile counters for /dev/fbN/ctl
void append_status(gpu::Vec<char>& out, const Device& dev, const Pipe& pipe);

} // namespace pvr::sgx
