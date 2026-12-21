// Standalone isolated Bochs VBE display driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "drivers/common/pci_drv_server.h"
#include "drivers/fb_drv.h"

KRNL_MOD_NAME("bochs-vbe-drv");
KRNL_MOD_ROLE("gpu");
KRNL_MATCH_PCI("1234:1111");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    alignas(4096) static abi::IoRing ring;
    usr::ring_init(ring);

    uint32_t bdf = 0;
    if (!fb::pci_drv_parse_bdf_from_args(ring, bdf)) fb::pci_drv_exit(ring, 1);

    abi::PciDevInfo pinfo{};
    if (!fb::pci_drv_wait_map(ring, bdf, pinfo, 1u << 0)) fb::pci_drv_exit(ring, 2);

    fb::FbDev* fdev = fb::probe_bochs_vbe_pci(ring, pinfo);
    if (!fdev) fb::pci_drv_exit(ring, 3);

    char info[96]{};
    size_t p = 0;
    p = usr::append_str(info, p, "drv=bochs-vbe-drv ");
    p = usr::append_uint(info, p, fdev->width);
    info[p++] = 'x';
    p = usr::append_uint(info, p, fdev->height);
    info[p++] = 'x';
    p = usr::append_uint(info, p, fdev->bpp);
    p = usr::append_str(info, p, " pitch=");
    p = usr::append_uint(info, p, fdev->pitch);
    info[p++] = '\n';
    info[p] = '\0';

    static constexpr char kDevPath[] = "/dev/vbe0";
    fb::pci_drv_serve_info(ring, kDevPath, sizeof(kDevPath) - 1, info, p);
}
