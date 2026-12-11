#include "drivers/blk_drv.h"

namespace blk {
namespace {

struct PciBlkDriverEntry {
    uint16_t vendor;
    uint16_t device;
    BlkDev* (*probe)(abi::IoRing&, const abi::PciDevInfo&);
};

constexpr PciBlkDriverEntry kPciBlkDrivers[] = {
    {abi::kPciVendVirtio, abi::kPciDevVirtioBlkLegacy, probe_virtio_blk_pci},
    {abi::kPciVendVirtio, abi::kPciDevVirtioBlkModern, probe_virtio_blk_pci},
    {abi::kPciVendIntel,  abi::kPciDevIntelIch9Ahci,   probe_ahci_pci},
    {0x1B36u,             0x0010u,                     probe_nvme_pci},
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

} // namespace

BlkDev* probe_blk(abi::IoRing& ring) {
    // 0. Prefer a standalone isolated raw-block driver server (/dev/rawblk0) if present.
    if (BlkDev* d = probe_blk_ipc(ring)) return d;

    // 1. Check platform-mapped MMIO/BootInfo block device (riscv64/aarch64 virtio-mmio, ppc32 PCI-MMIO).
    abi::BlkDevInfo info{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&info),
                                           sizeof(info), 1, 100)) == 0 &&
        info.present != 0) {
        if (info.io_port != 0) {
            abi::PciDevInfo pinfo{};
            pinfo.present = 1;
            pinfo.bar0_is_io = 1;
            pinfo.bar0_addr = info.io_port;
            pinfo.irq = info.irq;
            if (BlkDev* d = probe_virtio_blk_pci(ring, pinfo)) return d;
        } else if (info.mmio_va != 0) {
            if (BlkDev* d = probe_virtio_blk_mmio(ring, static_cast<uintptr_t>(info.mmio_va), info.irq)) {
                return d;
            }
        }
    }

    // 2. Zero-BootInfo PCI discovery via /dev/pci against the registered block driver table.
    const int32_t pfd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
    if (pfd < 0) return nullptr;
    char pbuf[1024]{};
    const int32_t pn = usr::p9_read(ring, pfd, pbuf, sizeof(pbuf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pfd), 0, 0, 0, 108));
    if (pn <= 0) return nullptr;
    pbuf[pn] = '\0';

    const char* p = pbuf;
    while (*p != '\0') {
        const char* ln = p;
        while (*p != '\0' && *p != '\n') ++p;
        const size_t ll = static_cast<size_t>(p - ln);
        if (*p == '\n') ++p;
        if (ll < 17 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
        const uint16_t vend = parse_hex_n(ln + 8, 4);
        const uint16_t did  = parse_hex_n(ln + 13, 4);
        for (const auto& drv : kPciBlkDrivers) {
            if (drv.vendor == vend && drv.device == did) {
                const uint8_t bus  = static_cast<uint8_t>(parse_hex_n(ln, 2));
                const uint8_t slot = static_cast<uint8_t>(parse_hex_n(ln + 3, 2));
                const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
                abi::PciDevInfo pinfo{};
                abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&pinfo),
                                           sizeof(pinfo), 3, 109);
                q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
                if (usr::ring_call(ring, q) == 0 && pinfo.present) {
                    if (BlkDev* d = drv.probe(ring, pinfo)) return d;
                }
            }
        }
        // Class-based NVMe discovery (class=01:08) for any vendor's real PCIe NVMe SSD.
        for (size_t k = 17; k + 11 <= ll; ++k) {
            if (ln[k] == 'c' && ln[k + 1] == 'l' && ln[k + 2] == 's' && ln[k + 3] == '=' &&
                ln[k + 4] == '0' && ln[k + 5] == '1' && ln[k + 6] == ':' &&
                ln[k + 7] == '0' && ln[k + 8] == '8') {
                const uint8_t bus  = static_cast<uint8_t>(parse_hex_n(ln, 2));
                const uint8_t slot = static_cast<uint8_t>(parse_hex_n(ln + 3, 2));
                const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
                abi::PciDevInfo pinfo{};
                abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&pinfo),
                                           sizeof(pinfo), 3, 109);
                q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
                if (usr::ring_call(ring, q) == 0 && pinfo.present) {
                    if (BlkDev* d = probe_nvme_pci(ring, pinfo)) return d;
                }
                break;
            }
        }
    }
    return nullptr;
}

} // namespace blk
