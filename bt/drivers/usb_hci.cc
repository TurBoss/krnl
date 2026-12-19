// USB Bluetooth HCI transport driver (Class 0xE0/0x01/0x01 + vendor-specific) for krnl bt-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bt/drivers/usb_hci.h"

#include "abi/endian.h"
#include "common/vec.h"

namespace bt {

namespace {

constexpr uint8_t kClassWireless   = 0xE0u;
constexpr uint8_t kSubClassRf      = 0x01u;
constexpr uint8_t kProtoBluetooth  = 0x01u;
constexpr uint8_t kClassVendorSpec = 0xFFu;

constexpr uint8_t kEpTypeBulk = 0x02u;
constexpr uint8_t kEpTypeIntr = 0x03u;

uint32_t round_up_pow2(uint32_t v, uint32_t min_v, uint32_t max_v) {
    uint32_t r = min_v;
    while (r < v && r < max_v) r <<= 1u;
    if (r > max_v) r = max_v;
    return r;
}

} // namespace

bool UsbHciTransport::is_known_bt_vendor(uint16_t vid) {
    switch (vid) {
        case 0x0A5Cu: // Broadcom
        case 0x8087u: // Intel
        case 0x0A12u: // Cambridge Silicon Radio (CSR)
        case 0x0CF3u: // Qualcomm Atheros
        case 0x0BDAu: // Realtek
        case 0x0E8Du: // MediaTek
        case 0x05ACu: // Apple (Broadcom-based BT)
        case 0x04B4u: // Cypress / Infineon
        case 0x413Cu: // Dell Wireless BT
        case 0x0489u: // Foxconn / Hon Hai
        case 0x17EFu: // Lenovo
        case 0x03F0u: // HP
        case 0x13D3u: // IMC Networks / AzureWave
        case 0x0B05u: // ASUS
            return true;
        default:
            return false;
    }
}

bool UsbHciTransport::parse_bt_endpoints(const abi::UsbDevInfo& info, const uint8_t* cfg,
                                         uint16_t len, BtEndpoints* out) {
    if (!cfg || len < 9u || !out) return false;

    bool in_candidate = false;
    BtEndpoints cur{};

    auto finish_candidate = [&]() -> bool {
        if (in_candidate && cur.ep_intr_in != 0 && cur.ep_bulk_in != 0 && cur.ep_bulk_out != 0) {
            cur.valid = true;
            *out = cur;
            return true;
        }
        return false;
    };

    for (uint32_t off = 0; off + 2u <= len && cfg[off] >= 2u && off + cfg[off] <= len; off += cfg[off]) {
        const uint8_t* d = cfg + off;
        const uint8_t n = d[0];
        const uint8_t type = d[1];

        if (type == usb::kDescInterface && n >= 9u) {
            if (finish_candidate()) return true;

            const uint8_t iface = d[2];
            const uint8_t alt   = d[3];
            const uint8_t cls   = d[5];
            const uint8_t sub   = d[6];
            const uint8_t proto = d[7];

            const bool std_bt = (cls == kClassWireless && sub == kSubClassRf && proto == kProtoBluetooth);
            const bool dev_bt = (info.dev_class == kClassWireless && iface == 0u);
            const bool vendor_bt = (iface == 0u &&
                                    (cls == kClassVendorSpec || info.dev_class == kClassVendorSpec) &&
                                    is_known_bt_vendor(info.vendor));

            in_candidate = (alt == 0u) && (std_bt || dev_bt || vendor_bt);
            cur = BtEndpoints{};
            cur.iface_num = iface;
        } else if (in_candidate && type == usb::kDescEndpoint && n >= 7u) {
            const uint8_t ep_addr = d[2];
            const uint8_t ep_num  = ep_addr & 0x0Fu;
            const bool    is_in   = (ep_addr & 0x80u) != 0u;
            const uint8_t ep_type = d[3] & 0x03u;
            const uint16_t max_pkt = static_cast<uint16_t>(abi::rd_le16(d + 4) & 0x07FFu);
            const uint8_t interval = d[6];

            if (ep_num == 0u || max_pkt == 0u) continue;

            if (ep_type == kEpTypeIntr && is_in && cur.ep_intr_in == 0u) {
                cur.ep_intr_in = ep_num;
                cur.max_pkt_intr = max_pkt;
                cur.intr_interval = interval ? interval : 1u;
            } else if (ep_type == kEpTypeBulk && is_in && cur.ep_bulk_in == 0u) {
                cur.ep_bulk_in = ep_num;
                cur.max_pkt_bulk_in = max_pkt;
            } else if (ep_type == kEpTypeBulk && !is_in && cur.ep_bulk_out == 0u) {
                cur.ep_bulk_out = ep_num;
                cur.max_pkt_bulk_out = max_pkt;
            }
        }
    }

    return finish_candidate();
}

bool UsbHciTransport::attach_usb_service(abi::IoRing& ring, uint32_t wait_ms) {
    if (usb_attached_) return true;
    usb_attached_ = usb::client_attach(ring, wait_ms);
    return usb_attached_;
}

bool UsbHciTransport::open_device(const abi::UsbDevInfo& info, const BtEndpoints& eps) {
    usb::UsbHcd* hcd = usb::client_open(info);
    if (!hcd) return false;

    if (!usb::client_claim(hcd, eps.iface_num, "bt-hci")) {
        usb::client_close(hcd);
        return false;
    }

    const usb::UsbDevice& dev = usb::client_device(hcd);
    const uint32_t max_buf = hcd->max_buf ? hcd->max_buf : 4096u;

    // Interrupt IN pipe (HCI Events)
    intr_pipe_ = usb::UsbPipe{};
    usb::usb_pipe_endpoint(&intr_pipe_, dev, eps.ep_intr_in, true, eps.max_pkt_intr);
    intr_pipe_.is_intr  = true;
    intr_pipe_.interval = eps.intr_interval;
    intr_pipe_.slots    = kIntrSlots;
    intr_pipe_.bufs     = kIntrSlots;
    intr_pipe_.buf_size = round_up_pow2(eps.max_pkt_intr, 64u, max_buf);
    if (!usb::usb_pipe_open(hcd, &intr_pipe_)) {
        usb::client_close(hcd);
        return false;
    }

    // Bulk IN pipe (HCI ACL RX)
    bulk_in_pipe_ = usb::UsbPipe{};
    usb::usb_pipe_endpoint(&bulk_in_pipe_, dev, eps.ep_bulk_in, true, eps.max_pkt_bulk_in);
    bulk_in_pipe_.slots    = kBulkInSlots;
    bulk_in_pipe_.bufs     = kBulkInSlots;
    bulk_in_pipe_.buf_size = round_up_pow2(eps.max_pkt_bulk_in, 512u, max_buf);
    if (!usb::usb_pipe_open(hcd, &bulk_in_pipe_)) {
        usb::client_close(hcd);
        return false;
    }

    // Bulk OUT pipe (HCI ACL TX)
    bulk_out_pipe_ = usb::UsbPipe{};
    usb::usb_pipe_endpoint(&bulk_out_pipe_, dev, eps.ep_bulk_out, false, eps.max_pkt_bulk_out);
    bulk_out_pipe_.slots    = kBulkOutSlots;
    bulk_out_pipe_.bufs     = kBulkOutSlots;
    bulk_out_pipe_.buf_size = round_up_pow2(1024u, 512u, max_buf);
    if (!usb::usb_pipe_open(hcd, &bulk_out_pipe_)) {
        usb::client_close(hcd);
        return false;
    }

    // Pre-queue IN transfers at endpoint max_pkt so exact-multiple packets complete immediately
    for (uint32_t i = 0; i < kIntrSlots; ++i) {
        (void)usb::usb_pipe_submit(hcd, &intr_pipe_, i, intr_pipe_.max_pkt);
    }
    for (uint32_t i = 0; i < kBulkInSlots; ++i) {
        (void)usb::usb_pipe_submit(hcd, &bulk_in_pipe_, i, bulk_in_pipe_.max_pkt);
    }

    hcd_        = hcd;
    dev_id_     = info.id;
    vendor_     = info.vendor;
    product_    = info.product;
    iface_num_  = eps.iface_num;
    tx_buf_idx_ = 0;
    evt_len_    = 0;
    acl_len_    = 0;
    up_         = true;
    return true;
}

bool UsbHciTransport::probe() {
    if (up_) return check_present();
    if (!usb_attached_) return false;

    const uint32_t gen = usb::client_generation();
    if (gen == 0u || gen == last_gen_) return false;
    last_gen_ = gen;

    abi::UsbDevInfo info{};
    for (uint32_t id = 0; usb::client_next(id, &info); id = info.id) {
        usr::Vec<uint8_t> cfg;
        if (!usb::client_selected_config(info, &cfg)) continue;
        BtEndpoints eps{};
        if (!parse_bt_endpoints(info, cfg.data(), static_cast<uint16_t>(cfg.size()), &eps)) continue;
        if (open_device(info, eps)) return true;
    }
    return false;
}

bool UsbHciTransport::check_present() {
    if (!up_ || !hcd_) return false;
    if (!usb::client_present(dev_id_)) {
        detach();
        return false;
    }
    return true;
}

void UsbHciTransport::detach() {
    if (hcd_) {
        usb::client_close(hcd_);
        hcd_ = nullptr;
    }
    up_        = false;
    dev_id_    = 0;
    vendor_    = 0;
    product_   = 0;
    iface_num_ = 0;
    evt_len_   = 0;
    acl_len_   = 0;
}

void UsbHciTransport::reap_tx() {
    if (!hcd_) return;
    usb::UsbXfer x{};
    while (usb::usb_pipe_next(hcd_, &bulk_out_pipe_, &x)) {
        if (x.state == usb::XferState::kError) {
            if (!usb::client_present(dev_id_) || !usb::usb_pipe_recover(hcd_, &bulk_out_pipe_)) {
                detach();
                return;
            }
            break;
        }
    }
}

bool UsbHciTransport::send_cmd(const uint8_t* data, size_t len) {
    if (!up_ || !hcd_ || !data || len == 0u || len > 258u) return false;
    const usb::UsbDevice& dev = usb::client_device(hcd_);
    // USB Bluetooth HCI Class-Specific Request: bmRequestType=0x20, bRequest=0, wValue=0, wIndex=0
    const usb::SetupPacket setup = usb::make_setup(0x20u, 0x00u, 0x0000u, iface_num_,
                                                   static_cast<uint16_t>(len));
    const int32_t rc = hcd_->control_xfer(hcd_, dev.addr, dev.speed, dev.ep0_max_pkt,
                                          setup, const_cast<uint8_t*>(data),
                                          static_cast<uint16_t>(len));
    if (rc < 0) {
        (void)check_present();
        return false;
    }
    return true;
}

bool UsbHciTransport::send_acl(const uint8_t* data, size_t len) {
    if (!up_ || !hcd_ || !data || len == 0u || len > bulk_out_pipe_.buf_size) return false;
    reap_tx();
    if (!up_ || !hcd_) return false;

    if (bulk_out_pipe_.tail - bulk_out_pipe_.head >= bulk_out_pipe_.slots) {
        (void)usb::usb_pipe_wait(hcd_, &bulk_out_pipe_, 5u);
        reap_tx();
        if (!up_ || !hcd_ || bulk_out_pipe_.tail - bulk_out_pipe_.head >= bulk_out_pipe_.slots) {
            return false;
        }
    }

    const uint32_t buf_idx = tx_buf_idx_;
    uint8_t* dst = bulk_out_pipe_.data(buf_idx);
    for (size_t i = 0; i < len; ++i) dst[i] = data[i];

    if (!usb::usb_pipe_submit(hcd_, &bulk_out_pipe_, buf_idx, static_cast<uint32_t>(len))) {
        (void)check_present();
        return false;
    }
    tx_buf_idx_ = (tx_buf_idx_ + 1u) % bulk_out_pipe_.bufs;
    return true;
}

size_t UsbHciTransport::poll_event(uint8_t* buf, size_t cap) {
    if (!up_ || !hcd_ || !buf || cap == 0u) return 0u;

    usb::UsbXfer x{};
    while (usb::usb_pipe_next(hcd_, &intr_pipe_, &x)) {
        if (x.state != usb::XferState::kDone) {
            evt_len_ = 0;
            if (!usb::client_present(dev_id_) || !usb::usb_pipe_recover(hcd_, &intr_pipe_)) {
                detach();
                return 0u;
            }
            for (uint32_t i = 0; i < kIntrSlots; ++i) {
                (void)usb::usb_pipe_submit(hcd_, &intr_pipe_, i, intr_pipe_.max_pkt);
            }
            return 0u;
        }

        const uint8_t* src = intr_pipe_.data(x.buf);
        const uint32_t n = x.len;
        if (n > 0u) {
            if (evt_len_ + n <= sizeof(evt_buf_)) {
                for (uint32_t i = 0; i < n; ++i) evt_buf_[evt_len_ + i] = src[i];
                evt_len_ += n;
            } else {
                evt_len_ = 0; // Drop malformed overflow
            }
        }
        (void)usb::usb_pipe_submit(hcd_, &intr_pipe_, x.buf, intr_pipe_.max_pkt);

        if (evt_len_ >= 2u) {
            const size_t expected = 2u + static_cast<size_t>(evt_buf_[1]);
            if (evt_len_ >= expected) {
                const size_t out_len = expected <= cap ? expected : cap;
                for (size_t i = 0; i < out_len; ++i) buf[i] = evt_buf_[i];
                const size_t rem = evt_len_ - expected;
                for (size_t i = 0; i < rem; ++i) evt_buf_[i] = evt_buf_[expected + i];
                evt_len_ = rem;
                return out_len;
            }
        }
    }

    // Check if an already-buffered second event is complete
    if (evt_len_ >= 2u) {
        const size_t expected = 2u + static_cast<size_t>(evt_buf_[1]);
        if (evt_len_ >= expected) {
            const size_t out_len = expected <= cap ? expected : cap;
            for (size_t i = 0; i < out_len; ++i) buf[i] = evt_buf_[i];
            const size_t rem = evt_len_ - expected;
            for (size_t i = 0; i < rem; ++i) evt_buf_[i] = evt_buf_[expected + i];
            evt_len_ = rem;
            return out_len;
        }
    }
    return 0u;
}

size_t UsbHciTransport::poll_acl(uint8_t* buf, size_t cap) {
    if (!up_ || !hcd_ || !buf || cap == 0u) return 0u;

    usb::UsbXfer x{};
    while (usb::usb_pipe_next(hcd_, &bulk_in_pipe_, &x)) {
        if (x.state != usb::XferState::kDone) {
            acl_len_ = 0;
            if (!usb::client_present(dev_id_) || !usb::usb_pipe_recover(hcd_, &bulk_in_pipe_)) {
                detach();
                return 0u;
            }
            for (uint32_t i = 0; i < kBulkInSlots; ++i) {
                (void)usb::usb_pipe_submit(hcd_, &bulk_in_pipe_, i, bulk_in_pipe_.max_pkt);
            }
            return 0u;
        }

        const uint8_t* src = bulk_in_pipe_.data(x.buf);
        const uint32_t n = x.len;
        if (n > 0u) {
            if (acl_len_ + n <= sizeof(acl_buf_)) {
                for (uint32_t i = 0; i < n; ++i) acl_buf_[acl_len_ + i] = src[i];
                acl_len_ += n;
            } else {
                acl_len_ = 0;
            }
        }
        (void)usb::usb_pipe_submit(hcd_, &bulk_in_pipe_, x.buf, bulk_in_pipe_.max_pkt);

        if (acl_len_ >= 4u) {
            const size_t expected = 4u + static_cast<size_t>(abi::rd_le16(acl_buf_ + 2));
            if (expected > sizeof(acl_buf_)) {
                acl_len_ = 0;
                continue;
            }
            if (acl_len_ >= expected) {
                const size_t out_len = expected <= cap ? expected : cap;
                for (size_t i = 0; i < out_len; ++i) buf[i] = acl_buf_[i];
                const size_t rem = acl_len_ - expected;
                for (size_t i = 0; i < rem; ++i) acl_buf_[i] = acl_buf_[expected + i];
                acl_len_ = rem;
                return out_len;
            }
        }
    }

    if (acl_len_ >= 4u) {
        const size_t expected = 4u + static_cast<size_t>(abi::rd_le16(acl_buf_ + 2));
        if (expected <= sizeof(acl_buf_) && acl_len_ >= expected) {
            const size_t out_len = expected <= cap ? expected : cap;
            for (size_t i = 0; i < out_len; ++i) buf[i] = acl_buf_[i];
            const size_t rem = acl_len_ - expected;
            for (size_t i = 0; i < rem; ++i) acl_buf_[i] = acl_buf_[expected + i];
            acl_len_ = rem;
            return out_len;
        }
    }
    return 0u;
}

} // namespace bt
