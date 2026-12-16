// Network controller discovery and driver probe dispatcher
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/pci_client.h"
#include "drivers/nic.h"
#include "drivers/usb-net.h"
#include "core/usb.h"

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
    {abi::kPciVendIntel,   abi::kPciDevIntel82579V,    probe_e1000_pci},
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

constexpr const UsbNetFraming* kUsbNetDrivers[] = {&kUsbNcm, &kUsbEcm, &kUsbRndis};
constexpr size_t kUsbNetDriverCount = sizeof(kUsbNetDrivers) / sizeof(kUsbNetDrivers[0]);

struct UsbChoice {
    const UsbNetFraming* const* drivers = kUsbNetDrivers;
    size_t count = kUsbNetDriverCount;
    bool first = false;
};

// On the kernel command line "net=usb" puts USB adapters before the PCI NICs, "net=usb-ecm" and the like allow only
// that driver, for adapters that offer several functions.
UsbChoice usb_choice(abi::IoRing& ring) {
    UsbChoice choice;
    const int32_t fd = usr::p9_open(ring, "/proc/cmdline", abi::kOpenRead);
    if (fd < 0) return choice;
    char buf[256]{};
    const int32_t n = usr::p9_read(ring, fd, buf, sizeof(buf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 110));
    auto word_is = [](const char* at, const char* word) {
        while (*word && *at == *word) ++at, ++word;
        return !*word && (*at == '\0' || *at == ' ' || *at == '\n');
    };
    for (int32_t i = 0; i + 4 <= n; ++i) {
        if ((i && buf[i - 1] != ' ') || __builtin_memcmp(buf + i, "net=", 4) != 0) continue;
        if (word_is(buf + i + 4, "usb")) choice.first = true;
        for (size_t k = 0; k < kUsbNetDriverCount; ++k) {
            if (word_is(buf + i + 4, kUsbNetDrivers[k]->name)) choice = UsbChoice{&kUsbNetDrivers[k], 1, true};
        }
    }
    return choice;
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

struct Scan {
    abi::IoRing& ring;
    uint32_t pid;
    usr::Vec<NicDev*>& nics;
    UsbChoice usb_drivers;
    uint32_t platform_bdf = 0; // the platform NIC may be listed as a PCI function, too

    bool known(NicBus bus, uint32_t unit) const {
        for (const NicDev* n : nics) if (n->bus == bus && n->unit == unit) return true;
        return false;
    }

    void add(NicDev* n, NicBus bus, uint32_t unit) {
        n->bus = bus;
        n->unit = unit;
        if (!nics.push(n)) release_nic(ring, n);
    }

    void platform() {
        abi::BlkDevInfo net{};
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&net), sizeof(net), 2, 100)) != 0 ||
            !net.present) return;
        platform_bdf = net.pci_bdf;
        if (known(NicBus::kPlatform, 0)) return;
        NicDev* n = nullptr;
        if (net.io_port) {
            abi::PciDevInfo pinfo{};
            pinfo.present = 1;
            pinfo.bar[0].addr = net.io_port;
            pinfo.bar[0].flags = abi::kPciBarIo;
            pinfo.irq = net.irq;
            n = probe_virtio_net_pci(ring, pinfo);
        } else if (net.mmio_va) {
            n = probe_virtio_net_mmio(ring, static_cast<uintptr_t>(net.mmio_va), net.irq);
        }
        if (n) add(n, NicBus::kPlatform, 0);
    }

    // Drivers that run in a process of their own: /dev/ether0, /dev/ether1, ...
    void isolated() {
        for (uint32_t unit = 0;; ++unit) {
            if (known(NicBus::kIsolated, unit)) continue;
            NicDev* n = probe_ether_ipc(ring, unit);
            if (!n) return;
            add(n, NicBus::kIsolated, unit);
        }
    }

    void pci(const char* ln, size_t ll) {
        const uint16_t vend = parse_hex_n(ln + 8, 4), did = parse_hex_n(ln + 13, 4);
        const PciNicDriverEntry* drv = nullptr;
        for (const auto& e : kPciNicDrivers) if (e.vendor == vend && e.device == did) drv = &e;
        abi::PciDevInfo pinfo{};
        if (!drv || !usr::pci_driver_is(ln, ll, "none") || !map_row(ring, ln, &pinfo) || pinfo.owner_pid) return;
        const uint32_t bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
        if (platform_bdf == bdf + 1u) return;
        if (usr::pci_bind(ring, ln, "net-srv", pid) < 0) return;
        if (NicDev* n = drv->probe(ring, pinfo)) add(n, NicBus::kPci, bdf);
        else usr::pci_unbind(ring, ln);
    }

    // One controller belongs to one service: take it only for an adapter.
    void usb(const char* ln, size_t ll) {
        abi::PciDevInfo pinfo{};
        if (!has_class(ln, ll, "cls=0c:03") || !map_row(ring, ln, &pinfo)) return;
        if (!usr::pci_driver_is(ln, ll, "none") && !usr::pci_driver_is(ln, ll, usb::kProbing)) return;
        NicDev* n = probe_usb_net_pci(ring, pinfo, pid, usb_drivers.drivers, usb_drivers.count);
        if (n) add(n, NicBus::kPci, abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func));
    }
};

// Reads all of /dev/pci, however many functions there are.
bool read_pci_list(abi::IoRing& ring, usr::Vec<char>& out) {
    const int32_t fd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
    if (fd < 0) return false;
    int32_t n = 0;
    do {
        const size_t have = out.size();
        if (!out.resize(have + 4096u)) break;
        abi::Sqe q = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), reinterpret_cast<uintptr_t>(out.data() + have), 4096u, 0, 2);
        q.aux[1] = have; // the kernel keeps no position
        n = usr::ring_call(ring, q);
        (void)out.resize(have + (n > 0 ? static_cast<size_t>(n) : 0u));
    } while (n > 0);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 108));
    return !out.empty() && out.push('\0');
}

} // namespace

void release_nic(abi::IoRing& ring, NicDev* nic) {
    if (!nic) return;
    if (nic->stop) nic->stop(nic, ring);
    if (nic->bus == NicBus::kPci) {
        char row[8];
        usr::pci_format_bdf(row, nic->unit);
        usr::pci_unbind(ring, row);
    }
    nic_free(nic);
}

void probe_nics(abi::IoRing& ring, uint32_t pid, bool usb, usr::Vec<NicDev*>& nics) {
    usr::init_heap(&ring);
    Scan scan{ring, pid, nics, usb_choice(ring)};
    usr::Vec<char> list;
    const bool have_list = read_pci_list(ring, list);
    auto for_rows = [&](auto&& fn) {
        if (!have_list) return;
        for (const char* p = list.data(); *p != '\0';) {
            const char* ln = p;
            while (*p != '\0' && *p != '\n') ++p;
            const size_t ll = static_cast<size_t>(p - ln);
            if (*p == '\n') ++p;
            if (ll >= 17 && ln[2] == ':' && ln[5] == '.' && ln[12] == ':') fn(ln, ll);
        }
    };
    const bool usb_first = scan.usb_drivers.first;
    if (usb_first) for_rows([&](const char* ln, size_t ll) { scan.usb(ln, ll); });
    scan.platform();
    for_rows([&](const char* ln, size_t ll) { scan.pci(ln, ll); });
    scan.isolated();
    if (!usb_first && (usb || nics.empty())) for_rows([&](const char* ln, size_t ll) { scan.usb(ln, ll); });
}

} // namespace net
