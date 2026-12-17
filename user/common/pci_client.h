// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// PCI bus bindings shared by boot services and the device manager.
#pragma once

#include "abi/pci.h"
#include "klog.h"
#include "ring_client.h"

namespace usr {

// Match one complete field within a /dev/pci row, key with the space before and the '=' after it.
inline bool pci_field_is(const char* line, size_t len, const char* key, const char* value) {
    const size_t k = cstr_len(key), n = cstr_len(value);
    for (size_t i = 0; i + k + n < len; ++i) {
        if (__builtin_memcmp(line + i, key, k) != 0) continue;
        return __builtin_memcmp(line + i + k, value, n) == 0 && line[i + k + n] == ' ';
    }
    return false;
}

inline bool pci_driver_is(const char* line, size_t len, const char* driver) { return pci_field_is(line, len, " drv=", driver); }

inline int32_t pci_command(abi::IoRing& ring, const char* cmd, size_t len) {
    const int32_t fd = p9_open(ring, "/dev/pci", abi::kOpenWrite);
    if (fd < 0) return fd;
    const int32_t rc = ring_call(ring, make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                                reinterpret_cast<uintptr_t>(cmd), static_cast<uint32_t>(len), 0, 117));
    ring_call(ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 118));
    return rc;
}

// Lets the device do DMA; its driver has reset it before. Nothing to do for devices that are not on a PCI bus.
inline void pci_dma_on(abi::IoRing& ring, uint32_t bdf) {
    abi::Sqe q = make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapPciDmaOn, 119);
    q.aux[0] = bdf;
    if (const int32_t r = ring_call(ring, q); r != 0) KlogLine(ring).s("pci: no DMA for device ").x(bdf).s(", error ").u(static_cast<uint32_t>(-r));
}

inline void pci_dma_on(abi::IoRing& ring, const abi::PciDevInfo& p) {
    if (p.vendor) pci_dma_on(ring, abi::pci_encode_bdf(p.bus, p.slot, p.func));
}

// The VirtIO boot device of kDevMap op 1 and 2; without a vendor if it is not on a PCI bus.
inline abi::PciDevInfo pci_info_of(const abi::BlkDevInfo& boot) {
    abi::PciDevInfo p{};
    p.present = boot.present;
    p.irq = boot.irq;
    if (boot.io_port) {
        p.bar[0].addr = boot.io_port;
        p.bar[0].flags = abi::kPciBarIo;
    }
    if (boot.pci_bdf) {
        const uint32_t bdf = boot.pci_bdf - 1u;
        p.vendor = abi::kPciVendVirtio;
        p.bus = static_cast<uint8_t>(bdf >> 8);
        p.slot = static_cast<uint8_t>(bdf >> 3 & 0x1Fu);
        p.func = static_cast<uint8_t>(bdf & 7u);
    }
    return p;
}

// "BB:SS.F" and NUL of an address made by pci_encode_bdf.
inline void pci_format_bdf(char row[8], uint32_t bdf) {
    constexpr char hex[] = "0123456789abcdef";
    const uint32_t slot = (bdf >> 3) & 0x1Fu;
    row[0] = hex[(bdf >> 12) & 15u], row[1] = hex[(bdf >> 8) & 15u], row[2] = ':';
    row[3] = hex[slot >> 4], row[4] = hex[slot & 15u], row[5] = '.', row[6] = hex[bdf & 7u], row[7] = '\0';
}

// The first seven bytes of the row are the PCI address BB:SS.F.
inline int32_t pci_unbind(abi::IoRing& ring, const char* row) {
    char cmd[16] = "unbind ";
    for (size_t i = 0; i < 7; ++i) cmd[7 + i] = row[i];
    return pci_command(ring, cmd, 14);
}

inline int32_t pci_bind(abi::IoRing& ring, const char* row, const char* driver, uint32_t pid) {
    char cmd[64] = "bind ";
    // "bind BB:SS.F " + name + space + 10 decimal digits + NUL
    if (13 + cstr_len(driver) + 1 + 10 >= sizeof(cmd)) return abi::kErrInval;
    for (size_t i = 0; i < 7; ++i) cmd[5 + i] = row[i];
    cmd[12] = ' ';
    size_t len = append_str(cmd, 13, driver);
    if (pid) {
        cmd[len++] = ' ';
        len = append_uint(cmd, len, pid);
    }
    return pci_command(ring, cmd, len);
}

} // namespace usr
