// MediaTek USB Bluetooth (MT79xx / MT6639 / MT7927) WMT & firmware loader for krnl bt-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bt/drivers/btmtk.h"

namespace bt {

namespace {

uint32_t rd_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint16_t rd_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

size_t append_lit(char* dst, size_t cap, size_t pos, const char* s) {
    while (*s && pos + 1u < cap) dst[pos++] = *s++;
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

size_t append_hex_fixed(char* dst, size_t cap, size_t pos, uint32_t val, uint32_t digits) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (uint32_t i = digits; i > 0u; --i) {
        if (pos + 1u >= cap) break;
        dst[pos++] = kHex[(val >> ((i - 1u) * 4u)) & 0xFu];
    }
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

size_t append_hex_min(char* dst, size_t cap, size_t pos, uint32_t val) {
    static constexpr char kHex[] = "0123456789abcdef";
    char tmp[8];
    uint32_t n = 0;
    do {
        tmp[n++] = kHex[val & 0xFu];
        val >>= 4u;
    } while (val != 0u && n < 8u);
    while (n > 0u && pos + 1u < cap) {
        dst[pos++] = tmp[--n];
    }
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

void log_msg(const MtkUsbOps& ops, const char* msg) {
    if (ops.log && msg) ops.log(ops.ctx, msg);
}

struct VidPid {
    uint16_t vid;
    uint16_t pid;
};

// Known MediaTek MT6639 / MT7927 (Filogic 380) USB Bluetooth VID:PIDs
constexpr VidPid kMt6639Devs[] = {
    { 0x0489u, 0xE13Au }, // ASUS ROG Crosshair X870E Hero / X670E (Foxconn MT7927)
    { 0x0489u, 0xE0FAu }, // Lenovo Legion Pro 7 16ARX9
    { 0x0489u, 0xE10Fu }, // Gigabyte Z790 AORUS MASTER X / ELITE X WiFi7
    { 0x0489u, 0xE110u }, // MSI X870E Ace Max
    { 0x0489u, 0xE116u }, // TP-Link Archer TBE550E
    { 0x13D3u, 0x3588u }, // ASUS ROG STRIX X870E-E
    { 0x0E8Du, 0x6639u }, // MediaTek reference MT6639
    { 0x0E8Du, 0x7927u }, // MediaTek reference MT7927
};

// Other common MediaTek MT7921 / MT7922 / MT7925 / MT7961 USB BT VID:PIDs
constexpr VidPid kMtkOtherDevs[] = {
    { 0x0489u, 0xE0C8u }, // MT7921
    { 0x0489u, 0xE0CDu }, // MT7921
    { 0x0489u, 0xE0D8u }, // MT7922
    { 0x0489u, 0xE0D9u }, // MT7922
    { 0x0489u, 0xE0E2u }, // MT7922
    { 0x0489u, 0xE0F2u }, // MT7922
    { 0x0489u, 0xE111u }, // MT7925
    { 0x0489u, 0xE113u }, // MT7925
    { 0x0489u, 0xE118u }, // MT7925
    { 0x0489u, 0xE124u }, // MT7925
    { 0x13D3u, 0x3563u }, // MT7921
    { 0x13D3u, 0x3567u }, // MT7921
    { 0x13D3u, 0x3568u }, // MT7922
    { 0x13D3u, 0x3579u }, // MT7922
    { 0x13D3u, 0x3602u }, // MT7925
};

} // namespace

bool is_mt6639_usb_bt(uint16_t vid, uint16_t pid) {
    for (const auto& d : kMt6639Devs) {
        if (d.vid == vid && d.pid == pid) return true;
    }
    return false;
}

bool is_mediatek_usb_bt(uint16_t vid, uint16_t pid) {
    if (vid == 0x0E8Du) return true; // Native MediaTek VID
    if (is_mt6639_usb_bt(vid, pid)) return true;
    for (const auto& d : kMtkOtherDevs) {
        if (d.vid == vid && d.pid == pid) return true;
    }
    return false;
}

bool mtk_fw_filename(char* buf, size_t cap, uint32_t dev_id, uint32_t fw_ver, uint32_t fw_flavor) {
    if (!buf || cap < 64u) return false;
    const uint32_t id16 = dev_id & 0xFFFFu;
    const uint32_t rev = (fw_ver & 0xFFu) + 1u;
    size_t pos = 0;

    if (dev_id == 0x6639u) {
        pos = append_lit(buf, cap, pos, "mediatek/mt7927/BT_RAM_CODE_MT");
        pos = append_hex_fixed(buf, cap, pos, id16, 4u);
        pos = append_lit(buf, cap, pos, "_2_");
        pos = append_hex_min(buf, cap, pos, rev);
        pos = append_lit(buf, cap, pos, "_hdr.bin");
    } else if (dev_id == 0x7925u) {
        pos = append_lit(buf, cap, pos, "mediatek/mt");
        pos = append_hex_fixed(buf, cap, pos, id16, 4u);
        pos = append_lit(buf, cap, pos, "/BT_RAM_CODE_MT");
        pos = append_hex_fixed(buf, cap, pos, id16, 4u);
        pos = append_lit(buf, cap, pos, "_1_");
        pos = append_hex_min(buf, cap, pos, rev);
        pos = append_lit(buf, cap, pos, "_hdr.bin");
    } else if (dev_id == 0x7935u) {
        pos = append_lit(buf, cap, pos, "mediatek/mt7928/BT_RAM_CODE_MT");
        pos = append_hex_fixed(buf, cap, pos, id16, 4u);
        pos = append_lit(buf, cap, pos, "_1_1_hdr.bin");
    } else if (dev_id == 0x7961u && fw_flavor != 0u) {
        pos = append_lit(buf, cap, pos, "mediatek/BT_RAM_CODE_MT");
        pos = append_hex_fixed(buf, cap, pos, id16, 4u);
        pos = append_lit(buf, cap, pos, "_1a_");
        pos = append_hex_min(buf, cap, pos, rev);
        pos = append_lit(buf, cap, pos, "_hdr.bin");
    } else {
        pos = append_lit(buf, cap, pos, "mediatek/BT_RAM_CODE_MT");
        pos = append_hex_fixed(buf, cap, pos, id16, 4u);
        pos = append_lit(buf, cap, pos, "_1_");
        pos = append_hex_min(buf, cap, pos, rev);
        pos = append_lit(buf, cap, pos, "_hdr.bin");
    }

    return pos > 0u && pos + 1u < cap;
}

bool mtk_validate_fw_layout(const uint8_t* fw, size_t fw_len, uint32_t* out_section_num) {
    if (!fw || !out_section_num) return false;
    *out_section_num = 0;

    constexpr size_t kMinHdr = kMtkFwHeaderSize + kMtkFwGdSize;
    if (fw_len < kMinHdr) return false;

    // btmtk_global_desc is at offset 32: patch_ver(0), sub_sys(4), feature_opt(8), section_num(12)
    const uint32_t sec_num = rd_le32(fw + kMtkFwHeaderSize + 12u);
    if (sec_num == 0u || sec_num > 256u) return false;

    const size_t need = kMinHdr + static_cast<size_t>(sec_num) * kMtkFwSecMapSize;
    if (fw_len < need) return false;

    *out_section_num = sec_num;
    return true;
}

bool mtk_parse_section(const uint8_t* fw, size_t fw_len, uint32_t index, MtkSectionInfo* out) {
    if (!fw || !out) return false;
    const size_t off = kMtkFwHeaderSize + kMtkFwGdSize + static_cast<size_t>(index) * kMtkFwSecMapSize;
    if (off + kMtkFwSecMapSize > fw_len) return false;

    const uint8_t* s = fw + off;
    out->sectype       = rd_le32(s + 0u);
    out->secoffset     = rd_le32(s + 4u);
    out->secsize       = rd_le32(s + 8u);
    out->dl_addr       = rd_le32(s + 12u);
    out->dl_size       = rd_le32(s + 16u);
    out->dlmodecrctype = rd_le32(s + 32u);
    return true;
}

bool mtk_section_is_downloadable(uint32_t dev_id, const MtkSectionInfo& sec) {
    if (sec.dl_size == 0u) return false;
    // MT6639: only download sections where dlmode byte0 == 0x01; non-BT sections hang the chip.
    if (dev_id == 0x6639u && (sec.dlmodecrctype & 0xFFu) != 0x01u) return false;
    return true;
}

size_t mtk_build_wmt_hci_cmd(uint8_t op, uint8_t flag, const uint8_t* data, uint16_t dlen,
                             uint8_t* out, size_t cap) {
    // HCI cmd header (3 bytes) + btmtk_wmt_hdr (5 bytes) + dlen
    const size_t hlen = 5u + static_cast<size_t>(dlen);
    if (hlen > 255u) return 0u;
    const size_t total = 3u + hlen;
    if (!out || cap < total) return 0u;
    if (dlen > 0u && !data) return 0u;

    out[0] = static_cast<uint8_t>(kMtkHciOpWmt & 0xFFu);
    out[1] = static_cast<uint8_t>((kMtkHciOpWmt >> 8) & 0xFFu);
    out[2] = static_cast<uint8_t>(hlen);

    // struct btmtk_wmt_hdr: dir(1), op(1), dlen(le16 = dlen + 1), flag(1)
    const uint16_t wmt_dlen = static_cast<uint16_t>(dlen + 1u);
    out[3] = 1u;
    out[4] = op;
    out[5] = static_cast<uint8_t>(wmt_dlen & 0xFFu);
    out[6] = static_cast<uint8_t>((wmt_dlen >> 8) & 0xFFu);
    out[7] = flag;

    for (size_t i = 0; i < dlen; ++i) out[8u + i] = data[i];
    return total;
}

bool mtk_parse_wmt_event(uint8_t expected_op, const uint8_t* evt, size_t evt_len,
                         uint32_t* out_status) {
    // struct btmtk_hci_wmt_evt: hci_event_hdr(2 bytes: evt_code, plen) + btmtk_wmt_hdr(5 bytes)
    if (!evt || evt_len < 7u) return false;
    if (evt[0] != kMtkHciEvWmt) return false;

    const uint8_t op   = evt[3];
    const uint8_t flag = evt[6];
    if (op != expected_op) return false;

    uint32_t status = kMtkWmtInvalid;
    switch (op) {
        case kMtkWmtSemaphore:
            status = (flag == 2u) ? kMtkWmtPatchUndone : kMtkWmtPatchDone;
            break;
        case kMtkWmtFuncCtrl:
            if (evt_len < 9u) {
                // Plain enable/disable ack with no trailing status word
                status = flag ? kMtkWmtOnUndone : kMtkWmtOnDone;
            } else {
                const uint16_t st = rd_be16(evt + 7u);
                if (st == 0x0404u) status = kMtkWmtOnDone;
                else if (st == 0x0420u) status = kMtkWmtOnProgress;
                else status = kMtkWmtOnUndone;
            }
            break;
        case kMtkWmtPatchDwnld:
            if (flag == 2u) status = kMtkWmtPatchDone;
            else if (flag == 1u) status = kMtkWmtPatchProgress;
            else status = kMtkWmtPatchUndone;
            break;
        default:
            status = kMtkWmtInvalid;
            break;
    }

    if (out_status) *out_status = status;
    return true;
}

bool mtk_wmt_cmd_sync(const MtkUsbOps& ops, uint8_t op, uint8_t flag,
                      const uint8_t* data, uint16_t dlen, uint32_t* out_status) {
    if (!ops.send_hci_cmd || !ops.recv_wmt_evt) return false;

    uint8_t cmd[260]{};
    const size_t cmd_len = mtk_build_wmt_hci_cmd(op, flag, data, dlen, cmd, sizeof(cmd));
    if (cmd_len == 0u) return false;

    if (!ops.send_hci_cmd(ops.ctx, cmd, cmd_len)) return false;

    // Poll USB control IN until the device returns a non-empty WMT event (up to ~2000ms)
    uint8_t evt[kMtkWmtMaxEventSize]{};
    for (uint32_t tries = 0; tries < 2000u; ++tries) {
        const int32_t n = ops.recv_wmt_evt(ops.ctx, evt, sizeof(evt));
        if (n < 0) return false;
        if (n > 0) {
            return mtk_parse_wmt_event(op, evt, static_cast<size_t>(n), out_status);
        }
        if (ops.sleep_ms) ops.sleep_ms(ops.ctx, 1u);
    }
    return false;
}

bool mtk_usb_setup(const MtkUsbOps& ops, uint16_t vid, uint16_t pid, MtkSetupResult* out) {
    if (!ops.reg_read || !ops.uhw_reg_write || !ops.send_hci_cmd ||
        !ops.recv_wmt_evt || !ops.load_fw) {
        return false;
    }

    MtkSetupResult res{};
    uint32_t dev_id = 0;
    uint32_t fw_version = 0;
    uint32_t fw_flavor = 0;

    // 1. Read chip ID (matching btmtk_usb_setup)
    if (!ops.reg_read(ops.ctx, kMtkRegDevIdLegacy, &dev_id)) {
        log_msg(ops, "btmtk: failed to read legacy dev_id (0x80000008)");
        return false;
    }
    if (dev_id == 0u || dev_id != 0x7663u) {
        if (!ops.reg_read(ops.ctx, kMtkRegDevId, &dev_id)) {
            log_msg(ops, "btmtk: failed to read dev_id (0x70010200)");
            return false;
        }
        if (!ops.reg_read(ops.ctx, kMtkRegFwVersion, &fw_version)) {
            log_msg(ops, "btmtk: failed to read fw_version (0x80021004)");
            return false;
        }
        if (!ops.reg_read(ops.ctx, kMtkRegFwFlavor, &fw_flavor)) {
            log_msg(ops, "btmtk: failed to read fw_flavor (0x70010020)");
            return false;
        }
        fw_flavor = (fw_flavor & 0x00000080u) >> 7u;
    }

    // Some MT6639 motherboards return 0x0000 for CHIPID; fall back to VID:PID table
    if (dev_id == 0u && is_mt6639_usb_bt(vid, pid)) {
        dev_id = 0x6639u;
        log_msg(ops, "btmtk: CHIPID=0x0000 matched MT6639 VID:PID, using 0x6639");
    }

    res.dev_id = dev_id;
    res.fw_version = fw_version;
    res.fw_flavor = fw_flavor;

    if (dev_id != 0x6639u && dev_id != 0x7925u && dev_id != 0x7922u &&
        dev_id != 0x7961u && dev_id != 0x7902u) {
        log_msg(ops, "btmtk: unsupported chip dev_id");
        if (out) *out = res;
        return false;
    }

    if (!mtk_fw_filename(res.fw_name, sizeof(res.fw_name), dev_id, fw_version, fw_flavor)) {
        return false;
    }

    // 2. Load and validate firmware binary
    const uint8_t* fw = nullptr;
    size_t fw_len = 0;
    if (!ops.load_fw(ops.ctx, res.fw_name, &fw, &fw_len) || !fw || fw_len == 0u) {
        log_msg(ops, "btmtk: failed to load firmware file");
        if (out) *out = res;
        return false;
    }

    bool ok = false;
    uint32_t section_num = 0;
    if (!mtk_validate_fw_layout(fw, fw_len, &section_num)) {
        log_msg(ops, "btmtk: invalid firmware layout");
        goto cleanup;
    }
    res.sections_total = section_num;

    // 3. Upload each downloadable section (matching btmtk_setup_firmware_79xx)
    for (uint32_t i = 0; i < section_num; ++i) {
        MtkSectionInfo sec{};
        if (!mtk_parse_section(fw, fw_len, i, &sec)) {
            log_msg(ops, "btmtk: failed to parse section map");
            goto cleanup;
        }

        if (!mtk_section_is_downloadable(dev_id, sec)) {
            ++res.sections_skipped;
            continue;
        }

        // Bounds check payload inside firmware buffer
        if (sec.secoffset > fw_len || sec.dl_size > fw_len - sec.secoffset) {
            log_msg(ops, "btmtk: section payload out of bounds");
            goto cleanup;
        }

        // Send section header (53 bytes: 0x00 legacy dl mode + 52-byte bin_info_spec)
        const size_t sec_hdr_off = kMtkFwHeaderSize + kMtkFwGdSize +
                                   static_cast<size_t>(i) * kMtkFwSecMapSize +
                                   kMtkSecMapCommonSize;
        uint8_t cmd[kMtkSecMapSendSize + 1u]{};
        cmd[0] = 0u; // legacy dl mode
        for (size_t b = 0; b < kMtkSecMapSendSize; ++b) {
            cmd[1u + b] = fw[sec_hdr_off + b];
        }

        uint32_t status = kMtkWmtInvalid;
        uint32_t retry = 20u;
        bool already_done = false;
        while (retry > 0u) {
            if (!mtk_wmt_cmd_sync(ops, kMtkWmtPatchDwnld, kMtkWmtPktHeader,
                                  cmd, static_cast<uint16_t>(sizeof(cmd)), &status)) {
                log_msg(ops, "btmtk: WMT section header command failed");
                goto cleanup;
            }
            if (status == kMtkWmtPatchUndone) {
                break;
            } else if (status == kMtkWmtPatchProgress) {
                if (ops.sleep_ms) ops.sleep_ms(ops.ctx, 100u);
                --retry;
            } else if (status == kMtkWmtPatchDone) {
                already_done = true;
                break;
            } else {
                log_msg(ops, "btmtk: unexpected WMT section header status");
                goto cleanup;
            }
        }
        if (retry == 0u) {
            log_msg(ops, "btmtk: WMT section header retry exhausted");
            goto cleanup;
        }
        if (already_done) {
            ++res.sections_cached;
            continue;
        }

        // Stream section payload in <=250-byte WMT chunks
        const uint8_t* ptr = fw + sec.secoffset;
        uint32_t rem = sec.dl_size;
        bool first_block = true;
        while (rem > 0u) {
            const uint16_t dlen = (rem > kMtkPatchChunkMax)
                                      ? kMtkPatchChunkMax
                                      : static_cast<uint16_t>(rem);
            uint8_t flag;
            if (first_block) {
                flag = kMtkWmtPktStart;
                first_block = false;
            } else if (rem == dlen) {
                flag = kMtkWmtPktEnd;
            } else {
                flag = kMtkWmtPktContinue;
            }

            status = kMtkWmtInvalid;
            if (!mtk_wmt_cmd_sync(ops, kMtkWmtPatchDwnld, flag, ptr, dlen, &status)) {
                log_msg(ops, "btmtk: WMT patch chunk send failed");
                goto cleanup;
            }
            if (status == kMtkWmtPatchProgress) {
                log_msg(ops, "btmtk: unexpected PATCH_PROGRESS during chunk download");
                goto cleanup;
            }

            ptr += dlen;
            rem -= dlen;
            res.bytes_sent += dlen;
        }
        ++res.sections_sent;
    }

    // Allow firmware activation to settle (~100ms, matching usleep_range(100000, 120000))
    if (ops.sleep_ms) ops.sleep_ms(ops.ctx, 110u);

    // 4. Device EndPoint Reset Option Register
    if (!ops.uhw_reg_write(ops.ctx, kMtkRegEpRstOpt, kMtkEpRstInOutOpt)) {
        log_msg(ops, "btmtk: failed to write MTK_EP_RST_OPT");
        goto cleanup;
    }

    // 5. Enable Bluetooth protocol via BTMTK_WMT_FUNC_CTRL (param = 1)
    {
        const uint8_t param = 1u;
        uint32_t func_status = kMtkWmtInvalid;
        if (!mtk_wmt_cmd_sync(ops, kMtkWmtFuncCtrl, 0u, &param, 1u, &func_status)) {
            log_msg(ops, "btmtk: failed to send BTMTK_WMT_FUNC_CTRL(1)");
            goto cleanup;
        }
    }

    ok = true;

cleanup:
    if (ops.free_fw) ops.free_fw(ops.ctx, fw);
    if (out) *out = res;
    return ok;
}

} // namespace bt
