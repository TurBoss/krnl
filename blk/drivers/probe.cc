#include "drivers/blk_drv.h"
#include "scsi/scsi.h"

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
    {abi::kPciVendVirtio, 0x1004u,                     scsi::probe_virtio_scsi_pci},
    {abi::kPciVendVirtio, 0x1048u,                     scsi::probe_virtio_scsi_pci},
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

    // 1. Check platform-mapped MMIO/BootInfo block device (riscv64/aarch64 virtio-mmio, ppc PCI-MMIO).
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
    char pbuf[2048]{};
    const int32_t pn = usr::p9_read(ring, pfd, pbuf, sizeof(pbuf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pfd), 0, 0, 0, 108));
    if (pn <= 0) return nullptr;
    pbuf[pn] = '\0';

    auto match_cls = [](const char* ln, size_t ll, const char* tag) -> bool {
        for (size_t k = 17; k + 9 <= ll; ++k) {
            bool ok = true;
            for (size_t j = 0; j < 9; ++j) {
                if (ln[k + j] != tag[j]) { ok = false; break; }
            }
            if (ok) return true;
        }
        return false;
    };

    auto map_bdf = [&](const char* ln, abi::PciDevInfo* out) -> bool {
        const uint8_t bus  = static_cast<uint8_t>(parse_hex_n(ln, 2));
        const uint8_t slot = static_cast<uint8_t>(parse_hex_n(ln + 3, 2));
        const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
        *out = abi::PciDevInfo{};
        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                   reinterpret_cast<uintptr_t>(out),
                                   sizeof(*out), 3, 109);
        q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
        return usr::ring_call(ring, q) == 0 && out->present != 0;
    };

    // Pass 1: VirtIO-blk, NVMe (cls=01:08), and any vendor's AHCI SATA (cls=01:06, e.g. Intel ICH9, JMicron JMB363).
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
                abi::PciDevInfo pinfo{};
                if (map_bdf(ln, &pinfo)) {
                    if (BlkDev* d = drv.probe(ring, pinfo)) return d;
                }
            }
        }
        if (match_cls(ln, ll, "cls=01:08")) {
            abi::PciDevInfo pinfo{};
            if (map_bdf(ln, &pinfo)) {
                if (BlkDev* d = probe_nvme_pci(ring, pinfo)) return d;
            }
        }
        if (match_cls(ln, ll, "cls=01:06")) {
            abi::PciDevInfo pinfo{};
            if (map_bdf(ln, &pinfo)) {
                if (BlkDev* d = probe_ahci_pci(ring, pinfo)) return d;
            }
        }
        // Class-based SCSI HBA discovery (cls=01:00: ESP/Am53C974, Symbios 53C8xx, Adaptec AHA-2940).
        if (match_cls(ln, ll, "cls=01:00")) {
            abi::PciDevInfo pinfo{};
            if (map_bdf(ln, &pinfo)) {
                if (BlkDev* d = scsi::probe_esp_pci(ring, pinfo)) return d;
                if (BlkDev* d = scsi::probe_lsi53c8xx_pci(ring, pinfo)) return d;
                if (BlkDev* d = scsi::probe_aic7xxx_pci(ring, pinfo)) return d;
            }
        }
    }

    // Pass 2: USB Mass Storage (BOT / SCSI-over-USB on xHCI cls=0c:03:30)
    p = pbuf;
    while (*p != '\0') {
        const char* ln = p;
        while (*p != '\0' && *p != '\n') ++p;
        const size_t ll = static_cast<size_t>(p - ln);
        if (*p == '\n') ++p;
        if (ll < 26 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
        if (match_cls(ln, ll, "cls=0c:03")) {
            abi::PciDevInfo pinfo{};
            if (map_bdf(ln, &pinfo)) {
                if (BlkDev* d = probe_usb_msc_pci(ring, pinfo)) return d;
            }
        }
    }

    // Pass 3: PATA / IDE controllers (cls=01:01, e.g. PIIX3/PIIX4, NVIDIA nForce3 PATA/SATA-IDE).
    p = pbuf;
    while (*p != '\0') {
        const char* ln = p;
        while (*p != '\0' && *p != '\n') ++p;
        const size_t ll = static_cast<size_t>(p - ln);
        if (*p == '\n') ++p;
        if (ll < 26 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
        if (match_cls(ln, ll, "cls=01:01")) {
            abi::PciDevInfo pinfo{};
            if (map_bdf(ln, &pinfo)) {
                if (BlkDev* d = probe_pata_pci(ring, pinfo)) return d;
            }
        }
    }
    return nullptr;
}

} // namespace blk
