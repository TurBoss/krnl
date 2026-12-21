// Standalone isolated VirtIO-GPU driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "common/virtio.h"
#include "../common/pci_drv_server.h"

KRNL_MOD_NAME("virtio-gpu-drv");
KRNL_MOD_ROLE("gpu");
KRNL_MATCH_PCI("1af4:1050");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    alignas(4096) static abi::IoRing ring;
    usr::ring_init(ring);

    uint32_t bdf = 0;
    if (!fb::pci_drv_parse_bdf_from_args(ring, bdf)) fb::pci_drv_exit(ring, 1);

    abi::PciDevInfo pinfo{};
    if (!fb::pci_drv_wait_map(ring, bdf, pinfo)) fb::pci_drv_exit(ring, 2);

    usr::VirtioTransport io;
    if (!io.init_pci_modern(pinfo, abi::pci_bar_va(pinfo, pinfo.virtio.bar_idx))) fb::pci_drv_exit(ring, 2);
    io.reset();
    if (!io.negotiate(0, true)) fb::pci_drv_exit(ring, 3);
    io.driver_ok();

    static constexpr char kDevPath[] = "/dev/vgpu0";
    static constexpr char kInfo[] = "drv=virtio-gpu-drv hw=1\n";
    fb::pci_drv_serve_info(ring, kDevPath, sizeof(kDevPath) - 1, kInfo, sizeof(kInfo) - 1);
}
