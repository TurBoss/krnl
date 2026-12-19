// Freestanding Bluetooth Classic SDP Client (PSM 0x0001) for krnl bt-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "bt/core/bt_types.h"
#include "bt/core/l2cap.h"

namespace bt {

// SDP PDU IDs
constexpr uint8_t kSdpErrorResponse              = 0x01u;
constexpr uint8_t kSdpServiceSearchAttrReq       = 0x06u;
constexpr uint8_t kSdpServiceSearchAttrRsp       = 0x07u;

// Standard SDP Attribute IDs
constexpr uint16_t kSdpAttrProtocolDescList      = 0x0004u;
constexpr uint16_t kSdpAttrProfileDescList       = 0x0009u;
constexpr uint16_t kSdpAttrAddProtocolDescLists  = 0x000Du;
constexpr uint16_t kSdpAttrHidDescriptorList     = 0x0206u;

struct SdpResult {
    bool     success = false;
    uint16_t uuid16 = 0;
    uint16_t protocol_psm = 0;
    uint16_t additional_psm = 0;
    uint16_t profile_version = 0;
    uint8_t  hid_descriptor[512]{};
    size_t   hid_descriptor_len = 0;
};

using SdpResultCb = void (*)(void* ctx, uint16_t conn_handle, const SdpResult& result);

class SdpClient {
public:
    static constexpr size_t kAttrBufCap = 1536;

    explicit SdpClient(L2cap* l2cap = nullptr) : l2cap_(l2cap) {}

    void attach(L2cap* l2cap) { l2cap_ = l2cap; }

    // Open L2CAP PSM 0x0001, query `uuid16` (attributes 0x0000..0xFFFF), parse and invoke `cb`.
    bool query_service(uint16_t conn_handle, uint16_t uuid16, SdpResultCb cb, void* ctx);

    bool is_busy() const { return active_; }

    // Exposed for unit testing of SDP Data Element parsing
    static void parse_service_records(const uint8_t* data, size_t len, SdpResult& out);

private:
    void on_l2cap_open(uint16_t local_cid);
    void on_l2cap_data(uint16_t local_cid, const uint8_t* data, size_t len);
    void on_l2cap_close(uint16_t local_cid);

    void send_search_attr_req(const uint8_t* cont, uint8_t cont_len);
    void finish(bool success);

    L2cap*      l2cap_ = nullptr;
    bool        active_ = false;
    uint16_t    conn_handle_ = 0;
    uint16_t    local_cid_ = 0;
    uint16_t    uuid16_ = 0;
    uint16_t    tx_id_ = 1;
    SdpResultCb cb_ = nullptr;
    void*       cb_ctx_ = nullptr;

    uint8_t     attr_buf_[kAttrBufCap]{};
    size_t      attr_len_ = 0;
    SdpResult   result_{};
};

} // namespace bt
