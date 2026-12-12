// USB Mass Storage (Bulk-Only Transport / SCSI) block driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/blk_drv.h"
#include "core/usb.h"

namespace blk {
namespace {

constexpr uint32_t kCbwSig = 0x43425355u; // "USBC"
constexpr uint32_t kCswSig = 0x53425355u; // "USBS"

struct [[gnu::packed]] MscCbw {
    uint32_t sig;
    uint32_t tag;
    uint32_t data_len;
    uint8_t  flags; // 0x80 = IN, 0x00 = OUT
    uint8_t  lun;
    uint8_t  cb_len;
    uint8_t  cb[16];
};
static_assert(sizeof(MscCbw) == 31);

struct [[gnu::packed]] MscCsw {
    uint32_t sig;
    uint32_t tag;
    uint32_t residue;
    uint8_t  status; // 0 = Passed, 1 = Failed, 2 = Phase Error
};
static_assert(sizeof(MscCsw) == 13);

struct UsbMscDev {
    BlkDev      base{};
    usb::UsbBus bus{};
    uint32_t    tag = 1;
    uint64_t    total_sectors = 0;
    uint32_t    sector_size = 512;
};

static UsbMscDev g_msc{};

bool msc_bot_cmd(UsbMscDev* d, const uint8_t* cdb, uint8_t cdb_len,
                 void* data, uint32_t data_len, bool is_in) {
    usb::UsbHcd* hcd = d->bus.hcd;
    usb::UsbMscEndpoint& ep = d->bus.msc;
    if (!hcd || !hcd->bulk_xfer || !ep.present) return false;

    const uint32_t cur_tag = ++d->tag;
    MscCbw cbw{};
    cbw.sig = abi::cpu_to_le32(kCbwSig);
    cbw.tag = abi::cpu_to_le32(cur_tag);
    cbw.data_len = abi::cpu_to_le32(data_len);
    cbw.flags = is_in ? 0x80u : 0x00u;
    cbw.lun = 0;
    cbw.cb_len = (cdb_len <= 16u) ? cdb_len : 16u;
    for (uint8_t i = 0; i < cbw.cb_len; ++i) cbw.cb[i] = cdb[i];

    if (hcd->bulk_xfer(hcd, ep.dev_addr, ep.speed, ep.ep_out, false,
                       ep.max_pkt_out, &ep.toggle_out, &cbw, sizeof(cbw)) < static_cast<int32_t>(sizeof(cbw))) {
        return false;
    }

    if (data_len > 0 && data != nullptr) {
        const uint8_t dep = is_in ? ep.ep_in : ep.ep_out;
        const uint16_t dmps = is_in ? ep.max_pkt_in : ep.max_pkt_out;
        uint8_t* dtog = is_in ? &ep.toggle_in : &ep.toggle_out;
        if (hcd->bulk_xfer(hcd, ep.dev_addr, ep.speed, dep, is_in, dmps, dtog, data, data_len) < 0) {
            return false;
        }
    }

    MscCsw csw{};
    if (hcd->bulk_xfer(hcd, ep.dev_addr, ep.speed, ep.ep_in, true,
                       ep.max_pkt_in, &ep.toggle_in, &csw, sizeof(csw)) < static_cast<int32_t>(sizeof(csw))) {
        return false;
    }
    return abi::le32_to_cpu(csw.sig) == kCswSig &&
           abi::le32_to_cpu(csw.tag) == cur_tag &&
           csw.status == 0u;
}

bool msc_read_sector(BlkDev* self, abi::IoRing& /*ring*/, uint64_t sector, char* out_buf, size_t len) {
    auto* d = reinterpret_cast<UsbMscDev*>(self);
    if (!out_buf || len == 0 || sector > 0xFFFFFFFFULL) return false;
    const uint32_t nsec = static_cast<uint32_t>((len + 511u) / 512u);
    if (nsec == 0 || nsec > 8u) return false;
    if (d->total_sectors > 0 && (sector >= d->total_sectors || nsec > d->total_sectors - sector)) return false;
    uint8_t cdb[10]{};
    cdb[0] = 0x28u; // SCSI READ(10)
    cdb[2] = static_cast<uint8_t>((sector >> 24) & 0xFFu);
    cdb[3] = static_cast<uint8_t>((sector >> 16) & 0xFFu);
    cdb[4] = static_cast<uint8_t>((sector >> 8)  & 0xFFu);
    cdb[5] = static_cast<uint8_t>(sector & 0xFFu);
    cdb[7] = static_cast<uint8_t>((nsec >> 8) & 0xFFu);
    cdb[8] = static_cast<uint8_t>(nsec & 0xFFu);
    return msc_bot_cmd(d, cdb, 10u, out_buf, static_cast<uint32_t>(len), true);
}

bool msc_write_sector(BlkDev* self, abi::IoRing& /*ring*/, uint64_t sector, const char* in_buf, size_t len) {
    auto* d = reinterpret_cast<UsbMscDev*>(self);
    if (!in_buf || len == 0 || sector > 0xFFFFFFFFULL) return false;
    const uint32_t nsec = static_cast<uint32_t>((len + 511u) / 512u);
    if (nsec == 0 || nsec > 8u) return false;
    if (d->total_sectors > 0 && (sector >= d->total_sectors || nsec > d->total_sectors - sector)) return false;
    uint8_t cdb[10]{};
    cdb[0] = 0x2Au; // SCSI WRITE(10)
    cdb[2] = static_cast<uint8_t>((sector >> 24) & 0xFFu);
    cdb[3] = static_cast<uint8_t>((sector >> 16) & 0xFFu);
    cdb[4] = static_cast<uint8_t>((sector >> 8)  & 0xFFu);
    cdb[5] = static_cast<uint8_t>(sector & 0xFFu);
    cdb[7] = static_cast<uint8_t>((nsec >> 8) & 0xFFu);
    cdb[8] = static_cast<uint8_t>(nsec & 0xFFu);
    return msc_bot_cmd(d, cdb, 10u, const_cast<char*>(in_buf), static_cast<uint32_t>(len), false);
}

} // namespace

BlkDev* probe_usb_msc_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    usb::UsbHcd* hcd = nullptr;
    if (pinfo.prog_if == usb::kProgIfXhci)      hcd = usb::probe_xhci_pci(ring, pinfo);
    else if (pinfo.prog_if == usb::kProgIfEhci) hcd = usb::probe_ehci_pci(ring, pinfo);
    else if (pinfo.prog_if == usb::kProgIfOhci) hcd = usb::probe_ohci_pci(ring, pinfo);
    else if (pinfo.prog_if == usb::kProgIfUhci) hcd = usb::probe_uhci_pci(ring, pinfo);
    if (!hcd || !hcd->bulk_xfer) return nullptr;

    g_msc = UsbMscDev{};
    if (!usb::enumerate_bus(hcd, ring, &g_msc.bus) || !g_msc.bus.msc.present) {
        return nullptr;
    }

    // SCSI INQUIRY (36 bytes)
    uint8_t inq_cdb[6] = {0x12u, 0, 0, 0, 36u, 0};
    uint8_t inq_buf[36]{};
    (void)msc_bot_cmd(&g_msc, inq_cdb, 6u, inq_buf, sizeof(inq_buf), true);

    // SCSI TEST UNIT READY (retry up to 3x for unit attention)
    uint8_t tur_cdb[6] = {0x00u, 0, 0, 0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        if (msc_bot_cmd(&g_msc, tur_cdb, 6u, nullptr, 0, true)) break;
        usb::usb_delay(ring, 2);
    }

    // SCSI READ CAPACITY(10)
    uint8_t cap_cdb[10] = {0x25u, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t cap_buf[8]{};
    if (msc_bot_cmd(&g_msc, cap_cdb, 10u, cap_buf, sizeof(cap_buf), true)) {
        const uint32_t last_lba = (static_cast<uint32_t>(cap_buf[0]) << 24) |
                                  (static_cast<uint32_t>(cap_buf[1]) << 16) |
                                  (static_cast<uint32_t>(cap_buf[2]) << 8) | cap_buf[3];
        const uint32_t blk_len  = (static_cast<uint32_t>(cap_buf[4]) << 24) |
                                  (static_cast<uint32_t>(cap_buf[5]) << 16) |
                                  (static_cast<uint32_t>(cap_buf[6]) << 8) | cap_buf[7];
        g_msc.total_sectors = static_cast<uint64_t>(last_lba) + 1ULL;
        g_msc.sector_size = blk_len ? blk_len : 512u;
    }

    g_msc.base.name = "usb-msc";
    g_msc.base.read_sector = msc_read_sector;
    g_msc.base.write_sector = msc_write_sector;
    g_msc.base.io_direct_batch = nullptr;
    return &g_msc.base;
}

} // namespace blk
