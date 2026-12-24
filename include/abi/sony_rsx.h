// PS3 RSX: kDevMapPlatformCall ops of the kPlatformSonyRsx device, served by the PS3 HAL through LV1
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// The HAL owns the LV1 GPU device: local memory, one context (its driver_info, dma_control and reports are the
// device's regions 1-3), the XDR pool (region 4) mapped into the context's IO space. An op that LV1 refuses
// returns kErrIo with the LV1 status in ret[3]. No op waits: the driver polls or sleeps itself.
// Regions 5-7, when LV1 maps them: the GPU register pages PGRAPH, PFIFO and PBUS for error recovery.
//
// Region 4 is mapped cached: the pool is iomapped with the coherence bit (CBE_IOPTE_M, as ps3fb and ps3rsx), so
// RSX reads through the IO space are coherent with the PPE caches (ps3rsx docs/spe-integration.md:26-27). The
// driver orders its stores (sync) before it hands the GPU a PUT or a flip, no cache flush.
enum RsxCall : uint32_t {
    // ret[0] ps3av mode id with flags of the boot mode, ret[1] local memory offset of the boot console's frame,
    // ret[2] RSX IO address of region 4, ret[3] bit 0: tile and ZCULL areas granted
    kRsxInfo = 1,
    // lv1_gpu_context_attribute(context, arg[0], arg[1..4]) for packages of the FIFO, display, cursor, tile and
    // ZCULL; the first one, or the first AvWrite, ends the boot console
    kRsxAttribute = 2,
    kRsxIntr = 3,    // ret[0] = interrupt bits latched since the last call (lv1_gpu_context_intr)
    // data: one whole ps3av packet that hw::ps3av::display_packet_ok() accepts, else kErrPerm; arg[0] = bytes of
    // it taken by earlier calls; ret[0] = bytes taken now
    kRsxAvWrite = 4,
    kRsxAvRead = 5, // data: buffer for the AV manager's reply bytes; ret[0] = bytes there were, 0 if none
};

inline constexpr uint64_t kRsxIoBase = 0x0d000000; // RSX IO address of the XDR pool, as ps3fb

} // namespace abi
