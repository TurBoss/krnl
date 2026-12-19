// Freestanding Bluetooth Low Energy ATT/GATT Client (fixed CID 0x0004) for krnl bt-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "bt/core/bt_types.h"
#include "bt/core/l2cap.h"

namespace bt {

// ATT Opcodes
constexpr uint8_t kAttErrorRsp              = 0x01u;
constexpr uint8_t kAttExchangeMtuReq        = 0x02u;
constexpr uint8_t kAttExchangeMtuRsp        = 0x03u;
constexpr uint8_t kAttFindInfoReq           = 0x04u;
constexpr uint8_t kAttFindInfoRsp           = 0x05u;
constexpr uint8_t kAttReadByTypeReq         = 0x08u;
constexpr uint8_t kAttReadByTypeRsp         = 0x09u;
constexpr uint8_t kAttReadReq               = 0x0Au;
constexpr uint8_t kAttReadRsp               = 0x0Bu;
constexpr uint8_t kAttReadByGroupTypeReq    = 0x10u;
constexpr uint8_t kAttReadByGroupTypeRsp    = 0x11u;
constexpr uint8_t kAttWriteReq              = 0x12u;
constexpr uint8_t kAttWriteRsp              = 0x13u;
constexpr uint8_t kAttHandleValueNotif      = 0x1Bu;
constexpr uint8_t kAttHandleValueInd        = 0x1Du;
constexpr uint8_t kAttHandleValueCfm        = 0x1Eu;
constexpr uint8_t kAttWriteCmd              = 0x52u;

// ATT Error Codes
constexpr uint8_t kAttErrAttrNotFound       = 0x0Au;

// Standard GATT Declaration UUIDs
constexpr uint16_t kUuidGattPrimaryService  = 0x2800u;
constexpr uint16_t kUuidGattCharacteristic  = 0x2803u;

struct GattService {
    uint16_t start_handle = 0;
    uint16_t end_handle = 0;
    uint16_t uuid16 = 0;
    uint8_t  uuid128[16]{};
    bool     is_uuid128 = false;
};

struct GattCharacteristic {
    uint16_t decl_handle = 0;
    uint16_t value_handle = 0;
    uint8_t  properties = 0;
    uint16_t uuid16 = 0;
    uint8_t  uuid128[16]{};
    bool     is_uuid128 = false;
};

struct GattDescriptor {
    uint16_t handle = 0;
    uint16_t uuid16 = 0;
    uint8_t  uuid128[16]{};
    bool     is_uuid128 = false;
};

using GattMtuCb     = void (*)(void* ctx, uint16_t conn_handle, uint16_t mtu, bool ok);
using GattServiceCb = void (*)(void* ctx, uint16_t conn_handle,
                               const GattService* services, size_t count, bool ok);
using GattCharCb    = void (*)(void* ctx, uint16_t conn_handle,
                               const GattCharacteristic* chars, size_t count, bool ok);
using GattDescCb    = void (*)(void* ctx, uint16_t conn_handle,
                               const GattDescriptor* descs, size_t count, bool ok);
using GattReadCb    = void (*)(void* ctx, uint16_t conn_handle, uint16_t attr_handle,
                               const uint8_t* data, size_t len, bool ok);
using GattWriteCb   = void (*)(void* ctx, uint16_t conn_handle, uint16_t attr_handle, bool ok);
using GattNotifyCb  = void (*)(void* ctx, uint16_t conn_handle, uint16_t attr_handle,
                               const uint8_t* data, size_t len);

class GattClient {
public:
    static constexpr size_t   kMaxServices    = 24;
    static constexpr size_t   kMaxChars       = 32;
    static constexpr size_t   kMaxDescs       = 32;
    static constexpr uint16_t kDefaultAttMtu  = 23u;
    static constexpr uint16_t kMaxAttMtu      = 517u;

    explicit GattClient(L2cap* l2cap = nullptr);

    void attach(L2cap* l2cap);

    void set_notification_callback(GattNotifyCb cb, void* ctx);

    bool exchange_mtu(uint16_t conn_handle, uint16_t mtu = 247u,
                      GattMtuCb cb = nullptr, void* ctx = nullptr);
    bool discover_primary_services(uint16_t conn_handle, GattServiceCb cb, void* ctx);
    bool discover_characteristics(uint16_t conn_handle, uint16_t start_h, uint16_t end_h,
                                  GattCharCb cb, void* ctx);
    bool discover_descriptors(uint16_t conn_handle, uint16_t start_h, uint16_t end_h,
                              GattDescCb cb, void* ctx);
    bool read_handle(uint16_t conn_handle, uint16_t handle, GattReadCb cb, void* ctx);
    bool write_handle(uint16_t conn_handle, uint16_t handle,
                      const uint8_t* data, size_t len,
                      GattWriteCb cb = nullptr, void* ctx = nullptr);
    bool write_command(uint16_t conn_handle, uint16_t handle,
                       const uint8_t* data, size_t len);

    bool     is_busy() const { return op_ != Op::kNone; }
    uint16_t att_mtu() const { return att_mtu_; }

    void on_att_rx(uint16_t conn_handle, const uint8_t* data, size_t len);
    void on_disconnect(uint16_t conn_handle);

private:
    enum class Op : uint8_t {
        kNone = 0,
        kExchangeMtu,
        kDiscoverServices,
        kDiscoverChars,
        kDiscoverDescs,
        kRead,
        kWrite,
    };

    bool send_read_by_group_type(uint16_t conn_handle, uint16_t start_h, uint16_t end_h,
                                 uint16_t uuid16);
    bool send_read_by_type(uint16_t conn_handle, uint16_t start_h, uint16_t end_h,
                           uint16_t uuid16);
    bool send_find_info(uint16_t conn_handle, uint16_t start_h, uint16_t end_h);

    void handle_error_rsp(uint16_t conn_handle, const uint8_t* p, size_t len);
    void handle_mtu_rsp(uint16_t conn_handle, const uint8_t* p, size_t len);
    void handle_read_by_group_rsp(uint16_t conn_handle, const uint8_t* p, size_t len);
    void handle_read_by_type_rsp(uint16_t conn_handle, const uint8_t* p, size_t len);
    void handle_find_info_rsp(uint16_t conn_handle, const uint8_t* p, size_t len);
    void handle_read_rsp(uint16_t conn_handle, const uint8_t* p, size_t len);
    void handle_write_rsp(uint16_t conn_handle);

    void finish_op(bool ok);

    L2cap*       l2cap_ = nullptr;
    GattNotifyCb notify_cb_ = nullptr;
    void*        notify_ctx_ = nullptr;

    uint16_t att_mtu_ = kDefaultAttMtu;
    uint16_t local_mtu_ = 247u;

    Op       op_ = Op::kNone;
    uint16_t op_conn_ = 0;
    uint16_t op_handle_ = 0;
    uint16_t op_end_handle_ = 0xFFFFu;

    GattMtuCb     mtu_cb_ = nullptr;
    GattServiceCb svc_cb_ = nullptr;
    GattCharCb    char_cb_ = nullptr;
    GattDescCb    desc_cb_ = nullptr;
    GattReadCb    read_cb_ = nullptr;
    GattWriteCb   write_cb_ = nullptr;
    void*         op_ctx_ = nullptr;

    GattService        services_[kMaxServices]{};
    size_t             service_count_ = 0;
    GattCharacteristic chars_[kMaxChars]{};
    size_t             char_count_ = 0;
    GattDescriptor     descs_[kMaxDescs]{};
    size_t             desc_count_ = 0;
};

} // namespace bt
