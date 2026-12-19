// Freestanding Bluetooth Low Energy ATT/GATT Client (fixed CID 0x0004) for krnl bt-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bt/core/gatt.h"

namespace bt {

namespace {

inline uint16_t get_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline void put_le16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void copy_bytes(uint8_t* dst, const uint8_t* src, size_t n) {
    for (size_t i = 0; i < n; ++i) dst[i] = src[i];
}

} // namespace

GattClient::GattClient(L2cap* l2cap) : l2cap_(l2cap) {
    if (l2cap_) attach(l2cap_);
}

void GattClient::attach(L2cap* l2cap) {
    l2cap_ = l2cap;
    if (!l2cap_) return;
    l2cap_->register_fixed_cid(
        kCidAtt,
        [](void* ctx, uint16_t conn_handle, const uint8_t* data, size_t len) {
            static_cast<GattClient*>(ctx)->on_att_rx(conn_handle, data, len);
        },
        this);
}

void GattClient::set_notification_callback(GattNotifyCb cb, void* ctx) {
    notify_cb_ = cb;
    notify_ctx_ = ctx;
}

bool GattClient::exchange_mtu(uint16_t conn_handle, uint16_t mtu,
                              GattMtuCb cb, void* ctx) {
    if (!l2cap_ || op_ != Op::kNone) return false;
    if (mtu < kDefaultAttMtu) mtu = kDefaultAttMtu;
    if (mtu > kMaxAttMtu) mtu = kMaxAttMtu;

    local_mtu_ = mtu;
    op_ = Op::kExchangeMtu;
    op_conn_ = conn_handle & 0x0FFFu;
    mtu_cb_ = cb;
    op_ctx_ = ctx;

    uint8_t pdu[3];
    pdu[0] = kAttExchangeMtuReq;
    put_le16(pdu + 1, mtu);
    if (!l2cap_->send_fixed(op_conn_, kCidAtt, pdu, sizeof(pdu))) {
        op_ = Op::kNone;
        return false;
    }
    return true;
}

bool GattClient::discover_primary_services(uint16_t conn_handle, GattServiceCb cb, void* ctx) {
    if (!l2cap_ || op_ != Op::kNone) return false;
    op_ = Op::kDiscoverServices;
    op_conn_ = conn_handle & 0x0FFFu;
    op_end_handle_ = 0xFFFFu;
    svc_cb_ = cb;
    op_ctx_ = ctx;
    service_count_ = 0;

    if (!send_read_by_group_type(op_conn_, 0x0001u, 0xFFFFu, kUuidGattPrimaryService)) {
        op_ = Op::kNone;
        return false;
    }
    return true;
}

bool GattClient::discover_characteristics(uint16_t conn_handle, uint16_t start_h, uint16_t end_h,
                                          GattCharCb cb, void* ctx) {
    if (!l2cap_ || op_ != Op::kNone || start_h == 0 || start_h > end_h) return false;
    op_ = Op::kDiscoverChars;
    op_conn_ = conn_handle & 0x0FFFu;
    op_end_handle_ = end_h;
    char_cb_ = cb;
    op_ctx_ = ctx;
    char_count_ = 0;

    if (!send_read_by_type(op_conn_, start_h, end_h, kUuidGattCharacteristic)) {
        op_ = Op::kNone;
        return false;
    }
    return true;
}

bool GattClient::discover_descriptors(uint16_t conn_handle, uint16_t start_h, uint16_t end_h,
                                      GattDescCb cb, void* ctx) {
    if (!l2cap_ || op_ != Op::kNone || start_h == 0 || start_h > end_h) return false;
    op_ = Op::kDiscoverDescs;
    op_conn_ = conn_handle & 0x0FFFu;
    op_end_handle_ = end_h;
    desc_cb_ = cb;
    op_ctx_ = ctx;
    desc_count_ = 0;

    if (!send_find_info(op_conn_, start_h, end_h)) {
        op_ = Op::kNone;
        return false;
    }
    return true;
}

bool GattClient::read_handle(uint16_t conn_handle, uint16_t handle, GattReadCb cb, void* ctx) {
    if (!l2cap_ || op_ != Op::kNone || handle == 0) return false;
    op_ = Op::kRead;
    op_conn_ = conn_handle & 0x0FFFu;
    op_handle_ = handle;
    read_cb_ = cb;
    op_ctx_ = ctx;

    uint8_t pdu[3];
    pdu[0] = kAttReadReq;
    put_le16(pdu + 1, handle);
    if (!l2cap_->send_fixed(op_conn_, kCidAtt, pdu, sizeof(pdu))) {
        op_ = Op::kNone;
        return false;
    }
    return true;
}

bool GattClient::write_handle(uint16_t conn_handle, uint16_t handle,
                              const uint8_t* data, size_t len,
                              GattWriteCb cb, void* ctx) {
    if (!l2cap_ || op_ != Op::kNone || handle == 0) return false;
    if (len > kMaxAttMtu - 3u) return false;

    op_ = Op::kWrite;
    op_conn_ = conn_handle & 0x0FFFu;
    op_handle_ = handle;
    write_cb_ = cb;
    op_ctx_ = ctx;

    uint8_t pdu[kMaxAttMtu];
    pdu[0] = kAttWriteReq;
    put_le16(pdu + 1, handle);
    if (len > 0 && data) copy_bytes(pdu + 3, data, len);
    if (!l2cap_->send_fixed(op_conn_, kCidAtt, pdu, 3u + len)) {
        op_ = Op::kNone;
        return false;
    }
    return true;
}

bool GattClient::write_command(uint16_t conn_handle, uint16_t handle,
                               const uint8_t* data, size_t len) {
    if (!l2cap_ || handle == 0 || len > kMaxAttMtu - 3u) return false;
    uint8_t pdu[kMaxAttMtu];
    pdu[0] = kAttWriteCmd;
    put_le16(pdu + 1, handle);
    if (len > 0 && data) copy_bytes(pdu + 3, data, len);
    return l2cap_->send_fixed(conn_handle & 0x0FFFu, kCidAtt, pdu, 3u + len);
}

bool GattClient::send_read_by_group_type(uint16_t conn_handle, uint16_t start_h, uint16_t end_h,
                                         uint16_t uuid16) {
    uint8_t pdu[7];
    pdu[0] = kAttReadByGroupTypeReq;
    put_le16(pdu + 1, start_h);
    put_le16(pdu + 3, end_h);
    put_le16(pdu + 5, uuid16);
    return l2cap_->send_fixed(conn_handle, kCidAtt, pdu, sizeof(pdu));
}

bool GattClient::send_read_by_type(uint16_t conn_handle, uint16_t start_h, uint16_t end_h,
                                   uint16_t uuid16) {
    uint8_t pdu[7];
    pdu[0] = kAttReadByTypeReq;
    put_le16(pdu + 1, start_h);
    put_le16(pdu + 3, end_h);
    put_le16(pdu + 5, uuid16);
    return l2cap_->send_fixed(conn_handle, kCidAtt, pdu, sizeof(pdu));
}

bool GattClient::send_find_info(uint16_t conn_handle, uint16_t start_h, uint16_t end_h) {
    uint8_t pdu[5];
    pdu[0] = kAttFindInfoReq;
    put_le16(pdu + 1, start_h);
    put_le16(pdu + 3, end_h);
    return l2cap_->send_fixed(conn_handle, kCidAtt, pdu, sizeof(pdu));
}

void GattClient::on_disconnect(uint16_t conn_handle) {
    if (op_ != Op::kNone && op_conn_ == (conn_handle & 0x0FFFu)) {
        finish_op(false);
    }
}

void GattClient::on_att_rx(uint16_t conn_handle, const uint8_t* data, size_t len) {
    if (!data || len < 1) return;
    const uint16_t h = conn_handle & 0x0FFFu;
    const uint8_t opcode = data[0];
    const uint8_t* p = data + 1;
    const size_t plen = len - 1;

    // Unsolicited server-initiated PDUs
    if (opcode == kAttHandleValueNotif) {
        if (plen >= 2 && notify_cb_) {
            const uint16_t attr_h = get_le16(p);
            notify_cb_(notify_ctx_, h, attr_h, p + 2, plen - 2);
        }
        return;
    }
    if (opcode == kAttHandleValueInd) {
        if (plen >= 2) {
            const uint16_t attr_h = get_le16(p);
            const uint8_t cfm = kAttHandleValueCfm;
            if (l2cap_) l2cap_->send_fixed(h, kCidAtt, &cfm, 1);
            if (notify_cb_) notify_cb_(notify_ctx_, h, attr_h, p + 2, plen - 2);
        }
        return;
    }
    if (opcode == kAttExchangeMtuReq) {
        if (plen >= 2 && l2cap_) {
            const uint16_t peer_mtu = get_le16(p);
            uint16_t neg = (peer_mtu < local_mtu_) ? peer_mtu : local_mtu_;
            if (neg < kDefaultAttMtu) neg = kDefaultAttMtu;
            att_mtu_ = neg;
            uint8_t rsp[3];
            rsp[0] = kAttExchangeMtuRsp;
            put_le16(rsp + 1, local_mtu_);
            l2cap_->send_fixed(h, kCidAtt, rsp, sizeof(rsp));
        }
        return;
    }

    // Client request/response matching
    if (op_ == Op::kNone || h != op_conn_) return;

    switch (opcode) {
    case kAttErrorRsp:
        handle_error_rsp(h, p, plen);
        break;
    case kAttExchangeMtuRsp:
        handle_mtu_rsp(h, p, plen);
        break;
    case kAttReadByGroupTypeRsp:
        handle_read_by_group_rsp(h, p, plen);
        break;
    case kAttReadByTypeRsp:
        handle_read_by_type_rsp(h, p, plen);
        break;
    case kAttFindInfoRsp:
        handle_find_info_rsp(h, p, plen);
        break;
    case kAttReadRsp:
        handle_read_rsp(h, p, plen);
        break;
    case kAttWriteRsp:
        handle_write_rsp(h);
        break;
    default:
        break;
    }
}

void GattClient::handle_error_rsp(uint16_t /*conn_handle*/, const uint8_t* p, size_t len) {
    if (len < 4) {
        finish_op(false);
        return;
    }
    const uint8_t err_code = p[3];
    // Attribute Not Found (0x0A) terminates discovery pagination normally
    if (err_code == kAttErrAttrNotFound &&
        (op_ == Op::kDiscoverServices || op_ == Op::kDiscoverChars || op_ == Op::kDiscoverDescs)) {
        finish_op(true);
        return;
    }
    finish_op(false);
}

void GattClient::handle_mtu_rsp(uint16_t /*conn_handle*/, const uint8_t* p, size_t len) {
    if (op_ != Op::kExchangeMtu || len < 2) return;
    const uint16_t server_mtu = get_le16(p);
    uint16_t neg = (server_mtu < local_mtu_) ? server_mtu : local_mtu_;
    if (neg < kDefaultAttMtu) neg = kDefaultAttMtu;
    att_mtu_ = neg;
    finish_op(true);
}

void GattClient::handle_read_by_group_rsp(uint16_t conn_handle, const uint8_t* p, size_t len) {
    if (op_ != Op::kDiscoverServices || len < 1) return;
    const uint8_t entry_len = p[0];
    if (entry_len != 6u && entry_len != 20u) {
        finish_op(false);
        return;
    }

    uint16_t last_end = 0;
    size_t pos = 1;
    while (pos + entry_len <= len) {
        const uint16_t sh = get_le16(p + pos + 0);
        const uint16_t eh = get_le16(p + pos + 2);
        last_end = eh;
        if (service_count_ < kMaxServices) {
            GattService& s = services_[service_count_++];
            s = GattService{};
            s.start_handle = sh;
            s.end_handle = eh;
            if (entry_len == 6u) {
                s.uuid16 = get_le16(p + pos + 4);
                s.is_uuid128 = false;
            } else {
                copy_bytes(s.uuid128, p + pos + 4, 16);
                s.is_uuid128 = true;
            }
        }
        pos += entry_len;
    }

    if (last_end == 0 || last_end == 0xFFFFu || service_count_ >= kMaxServices) {
        finish_op(true);
        return;
    }
    if (!send_read_by_group_type(conn_handle, static_cast<uint16_t>(last_end + 1u),
                                 0xFFFFu, kUuidGattPrimaryService)) {
        finish_op(false);
    }
}

void GattClient::handle_read_by_type_rsp(uint16_t conn_handle, const uint8_t* p, size_t len) {
    if (op_ != Op::kDiscoverChars || len < 1) return;
    const uint8_t entry_len = p[0];
    if (entry_len != 7u && entry_len != 21u) {
        finish_op(false);
        return;
    }

    uint16_t last_h = 0;
    size_t pos = 1;
    while (pos + entry_len <= len) {
        const uint16_t decl_h = get_le16(p + pos + 0);
        const uint8_t props = p[pos + 2];
        const uint16_t val_h = get_le16(p + pos + 3);
        last_h = decl_h;
        if (char_count_ < kMaxChars) {
            GattCharacteristic& c = chars_[char_count_++];
            c = GattCharacteristic{};
            c.decl_handle = decl_h;
            c.properties = props;
            c.value_handle = val_h;
            if (entry_len == 7u) {
                c.uuid16 = get_le16(p + pos + 5);
                c.is_uuid128 = false;
            } else {
                copy_bytes(c.uuid128, p + pos + 5, 16);
                c.is_uuid128 = true;
            }
        }
        pos += entry_len;
    }

    if (last_h == 0 || last_h >= op_end_handle_ || char_count_ >= kMaxChars) {
        finish_op(true);
        return;
    }
    if (!send_read_by_type(conn_handle, static_cast<uint16_t>(last_h + 1u),
                           op_end_handle_, kUuidGattCharacteristic)) {
        finish_op(false);
    }
}

void GattClient::handle_find_info_rsp(uint16_t conn_handle, const uint8_t* p, size_t len) {
    if (op_ != Op::kDiscoverDescs || len < 1) return;
    const uint8_t fmt = p[0];
    const size_t entry_len = (fmt == 0x01u) ? 4u : (fmt == 0x02u ? 18u : 0u);
    if (entry_len == 0) {
        finish_op(false);
        return;
    }

    uint16_t last_h = 0;
    size_t pos = 1;
    while (pos + entry_len <= len) {
        const uint16_t dh = get_le16(p + pos);
        last_h = dh;
        if (desc_count_ < kMaxDescs) {
            GattDescriptor& d = descs_[desc_count_++];
            d = GattDescriptor{};
            d.handle = dh;
            if (fmt == 0x01u) {
                d.uuid16 = get_le16(p + pos + 2);
                d.is_uuid128 = false;
            } else {
                copy_bytes(d.uuid128, p + pos + 2, 16);
                d.is_uuid128 = true;
            }
        }
        pos += entry_len;
    }

    if (last_h == 0 || last_h >= op_end_handle_ || desc_count_ >= kMaxDescs) {
        finish_op(true);
        return;
    }
    if (!send_find_info(conn_handle, static_cast<uint16_t>(last_h + 1u), op_end_handle_)) {
        finish_op(false);
    }
}

void GattClient::handle_read_rsp(uint16_t conn_handle, const uint8_t* p, size_t len) {
    if (op_ != Op::kRead) return;
    const GattReadCb cb = read_cb_;
    void* ctx = op_ctx_;
    const uint16_t attr_h = op_handle_;
    op_ = Op::kNone;
    read_cb_ = nullptr;
    op_ctx_ = nullptr;
    if (cb) cb(ctx, conn_handle, attr_h, p, len, true);
}

void GattClient::handle_write_rsp(uint16_t /*conn_handle*/) {
    if (op_ != Op::kWrite) return;
    finish_op(true);
}

void GattClient::finish_op(bool ok) {
    const Op done_op = op_;
    const uint16_t h = op_conn_;
    const uint16_t attr_h = op_handle_;
    void* ctx = op_ctx_;

    const GattMtuCb mcb = mtu_cb_;
    const GattServiceCb scb = svc_cb_;
    const GattCharCb ccb = char_cb_;
    const GattDescCb dcb = desc_cb_;
    const GattReadCb rcb = read_cb_;
    const GattWriteCb wcb = write_cb_;

    op_ = Op::kNone;
    mtu_cb_ = nullptr;
    svc_cb_ = nullptr;
    char_cb_ = nullptr;
    desc_cb_ = nullptr;
    read_cb_ = nullptr;
    write_cb_ = nullptr;
    op_ctx_ = nullptr;

    switch (done_op) {
    case Op::kExchangeMtu:
        if (mcb) mcb(ctx, h, att_mtu_, ok);
        break;
    case Op::kDiscoverServices:
        if (scb) scb(ctx, h, services_, service_count_, ok);
        break;
    case Op::kDiscoverChars:
        if (ccb) ccb(ctx, h, chars_, char_count_, ok);
        break;
    case Op::kDiscoverDescs:
        if (dcb) dcb(ctx, h, descs_, desc_count_, ok);
        break;
    case Op::kRead:
        if (rcb) rcb(ctx, h, attr_h, nullptr, 0, ok);
        break;
    case Op::kWrite:
        if (wcb) wcb(ctx, h, attr_h, ok);
        break;
    default:
        break;
    }
}

} // namespace bt
