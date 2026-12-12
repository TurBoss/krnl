// Block device driver interface and probe declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "abi/pci.h"
#include "common/ring_client.h"

namespace blk {

struct DirectReq {
    bool     is_write;
    uint64_t sector;
    uint64_t phys_buf;
    uint32_t byte_len;
    uint32_t req_id;
};

struct BlkDev {
    const char* name = nullptr;
    uint32_t irq_id = 0;
    uint32_t irq_wakeups = 0;

    bool (*read_sector)(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) = nullptr;
    bool (*write_sector)(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) = nullptr;
    bool (*io_direct_batch)(BlkDev* self, abi::IoRing& ring, const DirectReq* reqs, size_t count) = nullptr;
};

inline uintptr_t blk_dma_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x0000001000110000ULL;
#else
    return 0x10110000U;
#endif
}

inline void blk_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

// Per-driver probe entry points (implemented in blk/drivers/<name>/driver.cc).
BlkDev* probe_blk_ipc(abi::IoRing& ring);
BlkDev* probe_virtio_blk_mmio(abi::IoRing& ring, uintptr_t mmio_va, uint32_t irq);
BlkDev* probe_virtio_blk_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_ahci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_nvme_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_pata_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_usb_msc_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);

// Bus-agnostic block device discovery (BootInfo MMIO + /dev/pci driver table).
BlkDev* probe_blk(abi::IoRing& ring);
size_t  probe_blk_all(abi::IoRing& ring, BlkDev** out_devs, size_t max_devs);

} // namespace blk
