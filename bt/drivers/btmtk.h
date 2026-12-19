// MediaTek USB Bluetooth (MT79xx / MT6639 / MT7927) WMT & firmware loader for krnl bt-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace bt {

// MediaTek ROM patch container layout constants (MT79xx / MT6639)
constexpr size_t   kMtkFwHeaderSize      = 32u;
constexpr size_t   kMtkFwGdSize          = 64u;
constexpr size_t   kMtkFwSecMapSize      = 64u;
constexpr size_t   kMtkSecMapCommonSize  = 12u;
constexpr size_t   kMtkSecMapSendSize    = 52u;
constexpr uint16_t kMtkPatchChunkMax     = 250u;
constexpr size_t   kMtkWmtMaxEventSize   = 64u;
constexpr uint16_t kMtkHciOpWmt          = 0xFC6Fu;
constexpr uint8_t  kMtkHciEvWmt          = 0xE4u;

// USB control transfer request codes for MediaTek BT
constexpr uint8_t  kMtkUsbReqRegRead     = 0x63u; // bmRequestType = 0xC0 (IN | VENDOR | DEVICE)
constexpr uint8_t  kMtkUsbReqUhwRead     = 0x01u; // bmRequestType = 0xDE
constexpr uint8_t  kMtkUsbReqUhwWrite    = 0x02u; // bmRequestType = 0x5E
constexpr uint8_t  kMtkUsbReqWmtRecv     = 0x01u; // bmRequestType = 0xC0, wValue = 48, wIndex = 0
constexpr uint16_t kMtkUsbWmtRecvValue   = 48u;

// MediaTek UHW / chip ID registers
constexpr uint32_t kMtkRegDevIdLegacy    = 0x80000008u;
constexpr uint32_t kMtkRegDevId          = 0x70010200u;
constexpr uint32_t kMtkRegFwVersion      = 0x80021004u;
constexpr uint32_t kMtkRegFwFlavor       = 0x70010020u;
constexpr uint32_t kMtkRegEpRstOpt       = 0x74011890u;
constexpr uint32_t kMtkEpRstInOutOpt     = 0x00010001u;

// WMT operation codes
enum MtkWmtOp : uint8_t {
    kMtkWmtPatchDwnld = 0x01u,
    kMtkWmtFuncCtrl   = 0x06u,
    kMtkWmtRst        = 0x07u,
    kMtkWmtRegister   = 0x08u,
    kMtkWmtSemaphore  = 0x17u,
};

// WMT packet sequence flags for BTMTK_WMT_PATCH_DWNLD
enum MtkWmtPktFlag : uint8_t {
    kMtkWmtPktHeader   = 0u,
    kMtkWmtPktStart    = 1u,
    kMtkWmtPktContinue = 2u,
    kMtkWmtPktEnd      = 3u,
};

// WMT status values parsed from WMT events
enum MtkWmtStatus : uint32_t {
    kMtkWmtInvalid       = 0u,
    kMtkWmtPatchUndone   = 1u,
    kMtkWmtPatchProgress = 2u,
    kMtkWmtPatchDone     = 3u,
    kMtkWmtOnUndone      = 4u,
    kMtkWmtOnDone        = 5u,
    kMtkWmtOnProgress    = 6u,
};

struct MtkSectionInfo {
    uint32_t sectype       = 0;
    uint32_t secoffset     = 0;
    uint32_t secsize       = 0;
    uint32_t dl_addr       = 0;
    uint32_t dl_size       = 0;
    uint32_t dlmodecrctype = 0;
};

struct MtkSetupResult {
    uint32_t dev_id            = 0;
    uint32_t fw_version        = 0;
    uint32_t fw_flavor         = 0;
    uint32_t sections_total    = 0;
    uint32_t sections_sent     = 0;
    uint32_t sections_skipped  = 0;
    uint32_t sections_cached   = 0;
    uint32_t bytes_sent        = 0;
    char     fw_name[80]{};
};

// Transport/OS abstraction so mtk_usb_setup() can run on live usb-srv and in host unit tests.
struct MtkUsbOps {
    void* ctx = nullptr;

    // 32-bit MediaTek register read (USB vendor IN 0x63).
    bool (*reg_read)(void* ctx, uint32_t reg, uint32_t* val) = nullptr;

    // 32-bit UHW register read/write (USB vendor IN 0xDE/0x01, OUT 0x5E/0x02).
    bool (*uhw_reg_read)(void* ctx, uint32_t reg, uint32_t* val) = nullptr;
    bool (*uhw_reg_write)(void* ctx, uint32_t reg, uint32_t val) = nullptr;

    // Send raw HCI command packet (opcode + plen + params) over USB class control OUT.
    bool (*send_hci_cmd)(void* ctx, const uint8_t* data, size_t len) = nullptr;

    // Poll for WMT event over USB vendor control IN (0xC0, bRequest=1, wValue=48, wIndex=0).
    // Returns >0 bytes received, 0 if not ready yet, <0 on USB error.
    int32_t (*recv_wmt_evt)(void* ctx, uint8_t* buf, size_t cap) = nullptr;

    // Sleep for ms milliseconds.
    void (*sleep_ms)(void* ctx, uint32_t ms) = nullptr;

    // Load firmware blob by relative path (e.g. "mediatek/mt7927/BT_RAM_CODE_MT6639_2_1_hdr.bin").
    bool (*load_fw)(void* ctx, const char* rel_path, const uint8_t** out_data, size_t* out_len) = nullptr;
    void (*free_fw)(void* ctx, const uint8_t* data) = nullptr;

    // Optional diagnostic logging callback.
    void (*log)(void* ctx, const char* msg) = nullptr;
};

// Returns true if VID:PID is a known MediaTek MT6639 / MT7927 USB BT adapter.
bool is_mt6639_usb_bt(uint16_t vid, uint16_t pid);

// Returns true if VID:PID is a MediaTek USB BT adapter requiring btmtk WMT setup.
bool is_mediatek_usb_bt(uint16_t vid, uint16_t pid);

// Format relative firmware path matching upstream Linux btmtk_fw_get_filename().
bool mtk_fw_filename(char* buf, size_t cap, uint32_t dev_id, uint32_t fw_ver, uint32_t fw_flavor);

// Validate ROM patch header, global descriptor, and section map bounds.
bool mtk_validate_fw_layout(const uint8_t* fw, size_t fw_len, uint32_t* out_section_num);

// Parse section map entry `index` from a validated firmware buffer.
bool mtk_parse_section(const uint8_t* fw, size_t fw_len, uint32_t index, MtkSectionInfo* out);

// Returns true if section `sec` should be downloaded to `dev_id`.
// CRITICAL for MT6639 (0x6639): only sections with (dlmodecrctype & 0xff) == 0x01
// are BT sections; sending non-BT sections hangs the chip until a cold power cycle.
bool mtk_section_is_downloadable(uint32_t dev_id, const MtkSectionInfo& sec);

// Build a 0xFC6F WMT HCI command packet into `out`. Returns total packet length or 0 on error.
size_t mtk_build_wmt_hci_cmd(uint8_t op, uint8_t flag, const uint8_t* data, uint16_t dlen,
                             uint8_t* out, size_t cap);

// Parse a WMT event received from USB control IN. Returns true if valid and matches `expected_op`.
bool mtk_parse_wmt_event(uint8_t expected_op, const uint8_t* evt, size_t evt_len,
                         uint32_t* out_status);

// Execute a synchronous WMT command + event poll over `ops`.
bool mtk_wmt_cmd_sync(const MtkUsbOps& ops, uint8_t op, uint8_t flag,
                      const uint8_t* data, uint16_t dlen, uint32_t* out_status);

// Run the full MediaTek MT79xx / MT6639 USB setup sequence:
//   1. Read chip ID (0x80000008, 0x70010200, VID:PID fallback for MT6639) + fw_version/fw_flavor
//   2. Load & validate firmware, filter sections (strictly BT-only for 0x6639), upload via WMT
//   3. Write MTK_EP_RST_OPT (0x74011890 = 0x00010001)
//   4. Send BTMTK_WMT_FUNC_CTRL (enable = 1)
bool mtk_usb_setup(const MtkUsbOps& ops, uint16_t vid, uint16_t pid, MtkSetupResult* out = nullptr);

} // namespace bt
