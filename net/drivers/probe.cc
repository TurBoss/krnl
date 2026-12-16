// PCI network controller discovery and driver probe dispatcher
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/pci_client.h"
#include "drivers/nic.h"

namespace net {
namespace {

struct PciNicDriverEntry {
    uint16_t vendor;
    uint16_t device;
    NicDev* (*probe)(abi::IoRing&, const abi::PciDevInfo&);
};

constexpr PciNicDriverEntry kPciNicDrivers[] = {
    {abi::kPciVendVirtio,  abi::kPciDevVirtioNetLegacy, probe_virtio_net_pci},
    {abi::kPciVendVirtio,  abi::kPciDevVirtioNetModern, probe_virtio_net_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE1000,      probe_e1000_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE1000e,     probe_e1000_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE100,       probe_e100_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE100ER,     probe_e100_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE100_1029,  probe_e100_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE100_1030,  probe_e100_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE100_1039,  probe_e100_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE100_1050,  probe_e100_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE100_1064,  probe_e100_pci},
    {abi::kPciVendIntel,   abi::kPciDevIntelE100_2449,  probe_e100_pci},
    {abi::kPciVendAmd,     abi::kPciDevAmdPcnet32,      probe_pcnet32_pci},
    {abi::kPciVendAmd,     abi::kPciDevAmdPcnetHome,    probe_pcnet32_pci},
    {abi::kPciVendRealtek, abi::kPciDevRealtek8139,     probe_rtl8139_pci},
    {abi::kPciVendRealtek, abi::kPciDevRtl8111,         probe_rtl8111_pci},
    {abi::kPciVendRealtek, abi::kPciDevRtl8161,         probe_rtl8111_pci},
    {abi::kPciVendRealtek, abi::kPciDevRtl8136,         probe_rtl8111_pci},
    {abi::kPciVendRealtek, abi::kPciDevRtl8169,         probe_rtl8111_pci},
    {abi::kPciVendRealtek, abi::kPciDevRtl8167,         probe_rtl8111_pci},
    {abi::kPciVend3Com,    abi::kPciDev3Com3c905C,      probe_3c90x_pci},
    {abi::kPciVend3Com,    abi::kPciDev3Com3c905B,      probe_3c90x_pci},
    {abi::kPciVend3Com,    abi::kPciDev3Com3c905BCombo, probe_3c90x_pci},
    {abi::kPciVend3Com,    abi::kPciDev3Com3c905BFx,    probe_3c90x_pci},
    {abi::kPciVend3Com,    abi::kPciDev3Com3c920B,      probe_3c90x_pci},
    {abi::kPciVend3Com,    abi::kPciDev3Com3c980,       probe_3c90x_pci},
    {abi::kPciVendVia,     abi::kPciDevViaRhine1,       probe_via_rhine_pci},
    {abi::kPciVendVia,     abi::kPciDevViaRhine2,       probe_via_rhine_pci},
    {abi::kPciVendVia,     abi::kPciDevViaRhine3,       probe_via_rhine_pci},
    {abi::kPciVendVia,     abi::kPciDevViaRhine3M,      probe_via_rhine_pci},
    {abi::kPciVendApple,   abi::kPciDevAppleSungem,     probe_sungem_pci},
    {abi::kPciVendApple,   abi::kPciDevAppleSungem2,    probe_sungem_pci},
    {abi::kPciVendApple,   abi::kPciDevAppleK2Gmac,     probe_sungem_pci},
};

uint16_t parse_hex_n(const char* s, int digs) {
    uint16_t v = 0;
    for (int i = 0; i < digs; ++i) {
        const char c = s[i];
        uint16_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint16_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint16_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint16_t>(10 + c - 'A');
        v = static_cast<uint16_t>((v << 4) | d);
    }
    return v;
}

// "net=usb" on the kernel command line selects a USB adapter over the PCI NICs.
bool prefer_usb(abi::IoRing& ring) {
    const int32_t fd = usr::p9_open(ring, "/proc/cmdline", abi::kOpenRead);
    if (fd < 0) return false;
    char buf[256]{};
    const int32_t n = usr::p9_read(ring, fd, buf, sizeof(buf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 110));
    constexpr char kOpt[] = "net=usb";
    for (int32_t i = 0; i < n; ++i) {
        if (i && buf[i - 1] != ' ') continue;
        size_t k = 0;
        while (k < sizeof(kOpt) - 1 && buf[i + static_cast<int32_t>(k)] == kOpt[k]) ++k;
        const char end = buf[i + static_cast<int32_t>(k)];
        if (k == sizeof(kOpt) - 1 && (end == '\0' || end == ' ' || end == '\n')) return true;
    }
    return false;
}

bool has_class(const char* ln, size_t ll, const char* cls) {
    for (size_t k = 17; k + 9 <= ll; ++k) {
        size_t j = 0;
        while (j < 9 && ln[k + j] == cls[j]) ++j;
        if (j == 9) return true;
    }
    return false;
}

bool map_row(abi::IoRing& ring, const char* ln, abi::PciDevInfo* pinfo) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(pinfo), sizeof(*pinfo), 3, 109);
    q.aux[0] = abi::pci_encode_bdf(static_cast<uint8_t>(parse_hex_n(ln, 2)), static_cast<uint8_t>(parse_hex_n(ln + 3, 2)),
                                   static_cast<uint8_t>(ln[6] - '0'));
    return usr::ring_call(ring, q) == 0 && pinfo->present;
}

NicDev* probe_row(abi::IoRing& ring, const char* ln, size_t ll, bool usb, uint32_t pid) {
    if (usb) {
        abi::PciDevInfo pinfo{};
        return has_class(ln, ll, "cls=0c:03") && map_row(ring, ln, &pinfo) ? probe_usb_ecm_pci(ring, pinfo, pid) : nullptr;
    }
    const uint16_t vend = parse_hex_n(ln + 8, 4);
    const uint16_t did  = parse_hex_n(ln + 13, 4);
    for (const auto& drv : kPciNicDrivers) {
        if (drv.vendor != vend || drv.device != did) continue;
        abi::PciDevInfo pinfo{};
        if (!map_row(ring, ln, &pinfo) || (pinfo.owner_pid && pinfo.owner_pid != pid)) continue;
        NicDev* d = drv.probe(ring, pinfo);
        if (!d) continue;
        if (pid && drv.probe == probe_e1000_pci && usr::pci_bind(ring, ln, "net-srv", pid) < 0) continue;
        return d;
    }
    return nullptr;
}

} // namespace

NicDev* probe_nic(abi::IoRing& ring, uint32_t pid) {
    // 0. Prefer a standalone isolated Ethernet driver server (/dev/ether0/{addr,data}) if present.
    if (NicDev* d = probe_ether_ipc(ring)) return d;

    const bool usb_first = prefer_usb(ring);

    // 1. Check platform-mapped MMIO/BootInfo NIC (riscv64/aarch64 virtio-mmio, ppc PCI-MMIO).
    abi::BlkDevInfo net{};
    if (!usb_first &&
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&net),
                                           sizeof(net), 2, 100)) == 0 &&
        net.present != 0) {
        if (net.io_port != 0) {
            abi::PciDevInfo pinfo{};
            pinfo.present = 1;
            pinfo.bar[0].addr = net.io_port;
            pinfo.bar[0].flags = abi::kPciBarIo;
            pinfo.irq = net.irq;
            if (NicDev* d = probe_virtio_net_pci(ring, pinfo)) return d;
        } else if (net.mmio_va != 0) {
            if (NicDev* d = probe_virtio_net_mmio(ring, static_cast<uintptr_t>(net.mmio_va), net.irq)) {
                return d;
            }
        }
    }

    // 2. Zero-BootInfo PCI discovery via /dev/pci against the registered driver table.
    const int32_t pfd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
    if (pfd < 0) return nullptr;
    static char pbuf[4096];
    pbuf[0] = 0;
    pbuf[sizeof(pbuf) - 1] = 0;
    const int32_t pn = usr::p9_read(ring, pfd, pbuf, sizeof(pbuf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pfd), 0, 0, 0, 108));
    if (pn <= 0) return nullptr;
    pbuf[pn] = '\0';

    // 3. USB adapters, behind any host controller that no other service uses.
    for (uint32_t pass = 0; pass < 2u; ++pass) {
        for (const char* p = pbuf; *p != '\0';) {
            const char* ln = p;
            while (*p != '\0' && *p != '\n') ++p;
            const size_t ll = static_cast<size_t>(p - ln);
            if (*p == '\n') ++p;
            if (ll < 17 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
            if (NicDev* d = probe_row(ring, ln, ll, (pass == 0u) == usb_first, pid)) return d;
        }
    }
    return nullptr;
}

} // namespace net
