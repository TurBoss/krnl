// Apple Silicon SPI HID transport driver (MacBook internal keyboard & Magic Trackpad)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "../../../spi/apple_spi.h"
#include "abi/endian.h"
#include "abi/input.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/mem.h"
#include "common/pci_client.h"
#include "common/vec.h"
#include "core/hid_input.h"
#include "drivers/hid_drv.h"

namespace hid {
namespace {

// Apple SPI HID transport framing constants.
constexpr size_t   kSpiPktLen       = 256u;
constexpr size_t   kPktHdrLen       = 8u;
constexpr size_t   kPktCrcLen       = 2u;
constexpr size_t   kPktPayloadMax   = kSpiPktLen - kPktHdrLen - kPktCrcLen; // 246 bytes
constexpr size_t   kMsgHdrLen       = 16u;
constexpr size_t   kMaxMsgLen       = 2048u;

// Transport packet flags.
constexpr uint8_t  kPktFlagRead     = 0x20u;
constexpr uint8_t  kPktFlagWrite    = 0x40u;

// Logical SPI HID sub-devices.
constexpr uint8_t  kDevInfo         = 0x00u;
constexpr uint8_t  kDevKeyboard     = 0x01u;
constexpr uint8_t  kDevTrackpad     = 0x02u;

// Message header types & commands.
constexpr uint8_t  kMsgInputReport  = 0x10u;
constexpr uint8_t  kMsgCommand      = 0x20u;
constexpr uint8_t  kMsgSetFeature   = 0x52u;

constexpr uint8_t  kCmdDeviceInfo   = 0xD0u;
constexpr uint8_t  kCmdKbdDesc      = 0xD1u;
constexpr uint8_t  kCmdTpDesc       = 0xD2u;

// Magic Trackpad Type-4 SPI multitouch framing.
constexpr size_t   kTpHdrLen        = 46u;
constexpr size_t   kTpContactLen    = 30u;
constexpr size_t   kMaxTpFingers    = 10u;
constexpr uint16_t kTpPalmMajorMax  = 2200u; // Reject broad palm contacts

// USB HID keyboard usage -> Set-1 / Linux keycode table (0x00..0x65).
constexpr uint8_t kUsbKeyCode[] = {
    0,  0,  0,  0,  30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38,   // a..l
    50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44, 2,  3,    // m..z 1 2
    4,  5,  6,  7,  8,  9,  10, 11, 28, 1,  14, 15, 57, 12, 13, 26,   // 3..0 Enter Esc BS Tab Space - = [
    27, 43, 43, 39, 40, 41, 51, 52, 53, 58, 59, 60, 61, 62, 63, 64,   // ] \ # ; ' ` , . / Caps F1..F6
    65, 66, 67, 68, 87, 88, 99, 70, 119, 82, 71, 73, 83, 79, 81, 77,  // F7..F12 PrtScr ScrLk Pause Ins Home PgUp Del End PgDn Right
    75, 80, 72, 69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71,   // Left Down Up Num Kp/ * - + Enter 1..7
    72, 73, 82, 83, 86, 127,                                          // Kp8 9 0 . <> Menu
};
constexpr uint8_t kModKeyCode[8] = {29, 42, 56, 125, 97, 54, 100, 126};
constexpr char kSigns[]      = "1234567890\n\x1b\b\t -=[]\\\\;'`,./";
constexpr char kSignsShift[] = "!@#$%^&*()\n\x1b\b\t _+{}||:\"~<>?";

// CRC16-CCITT (polynomial 0x1021, initial value 0x0000).
uint16_t crc16_ccitt(const uint8_t* data, size_t len) {
    uint16_t crc = 0u;
    for (size_t i = 0; i < len; ++i) {
        crc = static_cast<uint16_t>(crc ^ (static_cast<uint16_t>(data[i]) << 8));
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x8000u) crc = static_cast<uint16_t>((crc << 1) ^ 0x1021u);
            else crc = static_cast<uint16_t>(crc << 1);
        }
    }
    return crc;
}

int32_t iabs32(int32_t v) { return v < 0 ? -v : v; }

uint8_t usage_to_ascii(uint8_t usage, bool shift, bool caps) {
    if (usage >= 0x04u && usage <= 0x1Du) {
        return static_cast<uint8_t>(((shift != caps) ? 'A' : 'a') + (usage - 0x04u));
    }
    if (usage >= 0x1Eu && usage <= 0x38u) {
        return static_cast<uint8_t>((shift ? kSignsShift : kSigns)[usage - 0x1Eu]);
    }
    if (usage == 0x64u) return shift ? '|' : '\\';
    return 0u;
}

struct TransportHdr {
    uint8_t  flags = 0;
    uint8_t  device = 0;
    uint16_t offset = 0;
    uint16_t remaining = 0;
    uint16_t length = 0;
};

struct MessageHdr {
    uint8_t  type = 0;
    uint8_t  device = 0;
    uint8_t  sub_type = 0;
    uint8_t  id = 0;
    uint16_t rsp_len = 0;
    uint16_t length = 0;
    uint16_t crc = 0;
};

struct TpFinger {
    int32_t id = 0;
    int32_t x = 0;
    int32_t y = 0;
    bool    confident = true;
};

struct AppleSpiHidDriver {
    HidDev        base{};
    spi::AppleSpi spi{};
    uint32_t      irq = 0;
    uint16_t      vendor_id = 0x05ACu;
    uint16_t      product_id = 0;
    uint8_t       msg_seq = 0;
    bool          has_kbd_rdesc = false;
    bool          has_tp_rdesc = false;
    Input         kbd_input{};
    Input         tp_input{};

    // Message reassembly buffer (up to kMaxMsgLen).
    uint8_t       msg_buf[kMaxMsgLen]{};
    size_t        msg_len = 0;
    uint8_t       msg_dev = 0;
    bool          msg_active = false;

    // Built-in boot/NKRO keyboard state (when no report descriptor is present).
    uint8_t       kbd_mods = 0;
    uint8_t       kbd_keys[16]{};
    size_t        kbd_key_count = 0;
    bool          kbd_caps = false;

    // Built-in Magic Trackpad multitouch gesture state.
    TpFinger      tp_prev[kMaxTpFingers]{};
    uint32_t      tp_prev_count = 0;
    int32_t       tp_rem_x = 0, tp_rem_y = 0;
    int32_t       tp_scroll_x = 0, tp_scroll_y = 0;
    uint8_t       tp_scroll_axis = 0;
    bool          tp_phys_click = false;
    bool          tp_click_held = false;
    uint16_t      tp_click_btn = 0;
    bool          tp_tap_possible = false;
    uint8_t       tp_tap_max_fingers = 0;
    uint32_t      tp_tap_frames = 0;
    int32_t       tp_tap_travel = 0;

    static void encode_transport_pkt(uint8_t pkt[kSpiPktLen], const TransportHdr& hdr,
                                     const uint8_t* payload, size_t payload_len) {
        __builtin_memset(pkt, 0, kSpiPktLen);
        pkt[0] = hdr.flags;
        pkt[1] = hdr.device;
        abi::wr_le16(pkt + 2u, hdr.offset);
        abi::wr_le16(pkt + 4u, hdr.remaining);
        abi::wr_le16(pkt + 6u, hdr.length);
        if (payload && payload_len > 0u) {
            const size_t n = payload_len > kPktPayloadMax ? kPktPayloadMax : payload_len;
            __builtin_memcpy(pkt + kPktHdrLen, payload, n);
        }
        const uint16_t crc = crc16_ccitt(pkt, kSpiPktLen - kPktCrcLen);
        abi::wr_le16(pkt + kSpiPktLen - kPktCrcLen, crc);
    }

    static bool decode_transport_pkt(const uint8_t pkt[kSpiPktLen], TransportHdr& out) {
        // Reject idle/unconnected SPI bus lines (all 0x00 or all 0xFF).
        bool all_zero = true, all_ones = true;
        for (size_t i = 0; i < kPktHdrLen; ++i) {
            if (pkt[i] != 0x00u) all_zero = false;
            if (pkt[i] != 0xFFu) all_ones = false;
        }
        if (all_zero || all_ones) return false;

        const uint16_t expect = crc16_ccitt(pkt, kSpiPktLen - kPktCrcLen);
        const uint16_t actual = abi::rd_le16(pkt + kSpiPktLen - kPktCrcLen);
        if (expect != actual) return false;

        out.flags     = pkt[0];
        out.device    = pkt[1];
        out.offset    = abi::rd_le16(pkt + 2u);
        out.remaining = abi::rd_le16(pkt + 4u);
        out.length    = abi::rd_le16(pkt + 6u);
        return out.length <= kPktPayloadMax;
    }

    static size_t encode_message(uint8_t* out, size_t cap, uint8_t type, uint8_t device,
                                 uint8_t id, const uint8_t* body, uint16_t body_len) {
        if (cap < kMsgHdrLen + body_len) return 0u;
        __builtin_memset(out, 0, kMsgHdrLen);
        out[0] = type;
        out[1] = device;
        out[2] = 0u;
        out[3] = id;
        abi::wr_le16(out + 4u, 0u);
        abi::wr_le16(out + 6u, body_len);
        if (body && body_len > 0u) __builtin_memcpy(out + kMsgHdrLen, body, body_len);
        // CRC16 covers message header bytes 0..13 and body.
        uint16_t crc = crc16_ccitt(out, 14u);
        for (size_t i = 0; i < body_len; ++i) {
            crc = static_cast<uint16_t>(crc ^ (static_cast<uint16_t>(out[kMsgHdrLen + i]) << 8));
            for (int b = 0; b < 8; ++b) {
                if (crc & 0x8000u) crc = static_cast<uint16_t>((crc << 1) ^ 0x1021u);
                else crc = static_cast<uint16_t>(crc << 1);
            }
        }
        abi::wr_le16(out + 14u, crc);
        return kMsgHdrLen + body_len;
    }

    static bool decode_message(const uint8_t* data, size_t len, MessageHdr& out) {
        if (len < kMsgHdrLen) return false;
        out.type     = data[0];
        out.device   = data[1];
        out.sub_type = data[2];
        out.id       = data[3];
        out.rsp_len  = abi::rd_le16(data + 4u);
        out.length   = abi::rd_le16(data + 6u);
        out.crc      = abi::rd_le16(data + 14u);
        if (static_cast<size_t>(kMsgHdrLen) + out.length > len) return false;

        // Accept CRC computed over header[0..13]+body or body-only (device firmware revisions vary).
        uint16_t crc_full = crc16_ccitt(data, 14u);
        for (size_t i = 0; i < out.length; ++i) {
            crc_full = static_cast<uint16_t>(crc_full ^ (static_cast<uint16_t>(data[kMsgHdrLen + i]) << 8));
            for (int b = 0; b < 8; ++b) {
                if (crc_full & 0x8000u) crc_full = static_cast<uint16_t>((crc_full << 1) ^ 0x1021u);
                else crc_full = static_cast<uint16_t>(crc_full << 1);
            }
        }
        const uint16_t crc_body = crc16_ccitt(data + kMsgHdrLen, out.length);
        return out.crc == crc_full || out.crc == crc_body;
    }

    bool spi_send_message(uint8_t device, uint8_t type, uint8_t id,
                          const uint8_t* body, uint16_t body_len) {
        uint8_t msg[kPktPayloadMax]{};
        const size_t total = encode_message(msg, sizeof(msg), type, device, id, body, body_len);
        if (!total) return false;

        uint8_t tx[kSpiPktLen]{}, rx[kSpiPktLen]{};
        TransportHdr hdr{};
        hdr.flags     = kPktFlagWrite;
        hdr.device    = device;
        hdr.offset    = 0u;
        hdr.remaining = 0u;
        hdr.length    = static_cast<uint16_t>(total);
        encode_transport_pkt(tx, hdr, msg, total);

        uint8_t status[4]{};
        spi.set_cs(true);
        const bool ok_xfer = spi.transfer(tx, rx, kSpiPktLen, false);
        const bool ok_stat = ok_xfer && spi.transfer(nullptr, status, sizeof(status), false);
        spi.set_cs(false);
        return ok_stat && (status[0] != 0xFFu || status[1] != 0xFFu);
    }

    bool spi_read_packet(uint8_t rx_pkt[kSpiPktLen]) {
        uint8_t tx_zero[kSpiPktLen]{};
        return spi.transfer(tx_zero, rx_pkt, kSpiPktLen, true);
    }

    bool read_status_handshake(uint8_t status_out[4]) {
        uint8_t tx[4]{0x00u, 0x00u, 0x00u, 0x00u};
        if (!spi.transfer(tx, status_out, 4u, true)) return false;
        // Valid Apple SPI HID status starts with 0xAC 0x27 (or non-00/FF transport header).
        return status_out[0] == 0xACu && status_out[1] == 0x27u;
    }

    // Reassemble fragmented transport packets; returns true when a complete message is ready in msg_buf.
    bool feed_transport_pkt(const uint8_t pkt[kSpiPktLen]) {
        TransportHdr hdr{};
        if (!decode_transport_pkt(pkt, hdr)) return false;
        if (hdr.length == 0u) return false;

        if (hdr.offset == 0u) {
            msg_dev = hdr.device;
            msg_len = 0u;
            msg_active = true;
        } else if (!msg_active || hdr.device != msg_dev || hdr.offset != msg_len) {
            msg_active = false;
            return false;
        }

        if (msg_len + hdr.length > kMaxMsgLen) {
            msg_active = false;
            return false;
        }
        __builtin_memcpy(msg_buf + msg_len, pkt + kPktHdrLen, hdr.length);
        msg_len += hdr.length;

        if (hdr.remaining == 0u) {
            msg_active = false;
            return true;
        }
        return false;
    }

    // --- Keyboard event emission ---

    uint8_t abi_mods() const {
        uint8_t m = 0;
        if (kbd_mods & ((1u << 1) | (1u << 5))) m |= abi::kModShift;
        if (kbd_mods & ((1u << 0) | (1u << 4))) m |= abi::kModCtrl;
        if (kbd_mods & ((1u << 2) | (1u << 6))) m |= abi::kModAlt;
        return m;
    }

    void emit_key(uint16_t code, uint8_t ascii, bool down, const EventSink& sink) const {
        if (!code || !sink.push_kbd) return;
        abi::InputEvent ev{};
        ev.type  = static_cast<uint16_t>(abi::InputEvType::kKey);
        ev.code  = code;
        ev.value = down ? 1 : 0;
        ev.ascii = down ? ascii : 0u;
        ev.mods  = abi_mods();
        sink.push_kbd(sink.ctx, ev);
    }

    void handle_kbd_report(const uint8_t* data, size_t len, const EventSink& sink) {
        if (len == 0u) return;
        if (has_kbd_rdesc) {
            kbd_input.report(data, len, sink);
            return;
        }

        // Apple SPI keyboard report: report ID 0x01 (boot/NKRO) or raw 8-byte boot report.
        const uint8_t rid = data[0];
        if (rid == 0x0Cu || rid == 0x3Fu) {
            // Apple consumer/Fn media keys (mute/vol-/vol+).
            if (len >= 2u) {
                const uint8_t bits = data[1];
                if (bits & 0x01u) emit_key(kSpeakerMute, 0u, true, sink);
                if (bits & 0x02u) emit_key(kVolumeDown, 0u, true, sink);
                if (bits & 0x04u) emit_key(kVolumeUp, 0u, true, sink);
            }
            return;
        }

        const uint8_t* rep = (rid == 0x01u && len >= 9u) ? (data + 1u) : data;
        const size_t rlen = (rid == 0x01u && len >= 9u) ? (len - 1u) : len;
        if (rlen < 8u) return;

        // 1. Modifier byte diff (bits 0..7 = LCtrl, LShift, LAlt, LGui, RCtrl, RShift, RAlt, RGui).
        const uint8_t new_mods = rep[0];
        const uint8_t diff_mods = static_cast<uint8_t>(new_mods ^ kbd_mods);
        kbd_mods = new_mods;
        for (uint8_t b = 0; b < 8u; ++b) {
            if (diff_mods & (1u << b)) {
                emit_key(kModKeyCode[b], 0u, (new_mods & (1u << b)) != 0u, sink);
            }
        }

        // 2. Active key usages (bytes 2..min(rlen, 18), skipping 0x00 and rollover 0x01..0x03).
        uint8_t next_keys[16]{};
        size_t next_count = 0;
        for (size_t i = 2u; i < rlen && next_count < sizeof(next_keys); ++i) {
            const uint8_t u = rep[i];
            if (u == 0x01u) return; // ErrorRollOver: preserve current state
            if (u < 0x04u) continue;
            bool dup = false;
            for (size_t k = 0; k < next_count; ++k) {
                if (next_keys[k] == u) { dup = true; break; }
            }
            if (!dup) next_keys[next_count++] = u;
        }

        // Emit releases for keys no longer present.
        for (size_t i = 0; i < kbd_key_count; ++i) {
            const uint8_t old_u = kbd_keys[i];
            bool still_down = false;
            for (size_t j = 0; j < next_count; ++j) {
                if (next_keys[j] == old_u) { still_down = true; break; }
            }
            if (!still_down && old_u < sizeof(kUsbKeyCode)) {
                emit_key(kUsbKeyCode[old_u], 0u, false, sink);
            }
        }

        // Emit presses for newly pressed keys.
        const bool shift = (abi_mods() & abi::kModShift) != 0u;
        for (size_t i = 0; i < next_count; ++i) {
            const uint8_t u = next_keys[i];
            bool was_down = false;
            for (size_t j = 0; j < kbd_key_count; ++j) {
                if (kbd_keys[j] == u) { was_down = true; break; }
            }
            if (!was_down) {
                if (u == 0x39u) kbd_caps = !kbd_caps; // Caps Lock
                if (u < sizeof(kUsbKeyCode)) {
                    emit_key(kUsbKeyCode[u], usage_to_ascii(u, shift, kbd_caps), true, sink);
                }
            }
        }

        kbd_key_count = next_count;
        for (size_t i = 0; i < next_count; ++i) kbd_keys[i] = next_keys[i];
    }

    // --- Magic Trackpad multitouch event emission ---

    void emit_pointer(abi::InputEvType type, uint16_t code, int32_t val, const EventSink& sink) const {
        if (!sink.push_mouse) return;
        abi::InputEvent ev{};
        ev.type  = static_cast<uint16_t>(type);
        ev.code  = code;
        ev.value = val;
        sink.push_mouse(sink.ctx, ev);
    }

    void handle_tp_report(const uint8_t* data, size_t len, const EventSink& sink) {
        if (len == 0u) return;
        if (has_tp_rdesc && tp_input.touchpad()) {
            tp_input.report(data, len, sink);
            return;
        }
        if (len < kTpHdrLen) return;

        // Header byte 1 bit 0: integrated clickpad button; contacts follow at offset 46 (30 bytes each).
        const bool click_now = (data[1] & 0x01u) != 0u;
        const size_t avail = (len - kTpHdrLen) / kTpContactLen;
        const size_t nraw = avail > kMaxTpFingers ? kMaxTpFingers : avail;

        TpFinger cur[kMaxTpFingers]{};
        uint32_t nf = 0;
        bool saw_palm = false;

        for (size_t i = 0; i < nraw; ++i) {
            const uint8_t* c = data + kTpHdrLen + i * kTpContactLen;
            // Apple Type-4 contact: [0] id/origin, [1] state (3/4 = active), [4..5] abs_x, [6..7] abs_y,
            // [12..13] touch_major.
            const uint8_t state = c[1] & 0x0Fu;
            if (state != 3u && state != 4u) continue;
            const uint16_t major = abi::rd_le16(c + 12u);
            if (major > kTpPalmMajorMax) {
                saw_palm = true;
                continue;
            }
            const int16_t raw_x = static_cast<int16_t>(abi::rd_le16(c + 4u));
            const int16_t raw_y = static_cast<int16_t>(abi::rd_le16(c + 6u));
            cur[nf++] = TpFinger{static_cast<int32_t>(c[0]), static_cast<int32_t>(raw_x),
                                 -static_cast<int32_t>(raw_y), true};
        }
        if (saw_palm) tp_tap_possible = false;

        // 1. Physical clickpad button (1-finger left, 2-finger right, 3-finger middle, bottom-right soft right).
        if (click_now != tp_phys_click) {
            tp_phys_click = click_now;
            tp_tap_possible = false;
            if (click_now) {
                uint16_t btn = 0u;
                if (nf >= 3u) btn = 2u;
                else if (nf == 2u) btn = 1u;
                else if (nf == 1u && cur[0].x > 2500 && cur[0].y > 1800) btn = 1u;
                tp_click_btn = btn;
                tp_click_held = true;
                emit_pointer(abi::InputEvType::kBtn, btn, 1, sink);
            } else if (tp_click_held) {
                tp_click_held = false;
                emit_pointer(abi::InputEvType::kBtn, tp_click_btn, 0, sink);
            }
        }

        // 2. Tap-to-click state machine.
        if (tp_prev_count == 0u && nf > 0u) {
            tp_tap_possible = !tp_click_held && !saw_palm;
            tp_tap_max_fingers = static_cast<uint8_t>(nf > 3u ? 3u : nf);
            tp_tap_frames = 1u;
            tp_tap_travel = 0;
        } else if (nf > 0u) {
            if (nf > tp_tap_max_fingers) tp_tap_max_fingers = static_cast<uint8_t>(nf > 3u ? 3u : nf);
            if (++tp_tap_frames > 28u) tp_tap_possible = false;
        } else if (tp_prev_count > 0u && nf == 0u) {
            if (tp_tap_possible && tp_tap_max_fingers >= 1u && tp_tap_travel <= 320) {
                const uint16_t btn = tp_tap_max_fingers == 1u ? 0u : tp_tap_max_fingers == 2u ? 1u : 2u;
                emit_pointer(abi::InputEvType::kBtn, btn, 1, sink);
                emit_pointer(abi::InputEvType::kBtn, btn, 0, sink);
            }
            tp_tap_possible = false;
            tp_tap_max_fingers = 0;
            tp_rem_x = tp_rem_y = 0;
            tp_scroll_x = tp_scroll_y = 0;
            tp_scroll_axis = 0;
        }

        auto find_prev = [&](int32_t cid) -> const TpFinger* {
            for (uint32_t i = 0; i < tp_prev_count; ++i) {
                if (tp_prev[i].id == cid) return &tp_prev[i];
            }
            return nullptr;
        };

        // 3. 1-finger motion & 2-finger scroll (coordinates are ~0.01 mm units).
        if (nf == 1u && tp_prev_count == 1u) {
            if (const TpFinger* p = find_prev(cur[0].id)) {
                const int32_t ux = cur[0].x - p->x;
                const int32_t uy = cur[0].y - p->y;
                const int32_t step = iabs32(ux) + iabs32(uy);
                if (step > 0 && step < 2500) {
                    tp_tap_travel += step;
                    if (tp_tap_travel > 320) tp_tap_possible = false;
                    const int32_t gain = step > 25 ? (140 + (step - 25 > 60 ? 160 : (step - 25) * 8 / 3)) : 140;
                    tp_rem_x += ux * gain;
                    tp_rem_y += uy * gain;
                    constexpr int32_t kDiv = 10000;
                    const int32_t dx = tp_rem_x / kDiv;
                    const int32_t dy = tp_rem_y / kDiv;
                    tp_rem_x -= dx * kDiv;
                    tp_rem_y -= dy * kDiv;
                    if (dx) emit_pointer(abi::InputEvType::kRel, 0, dx, sink);
                    if (dy) emit_pointer(abi::InputEvType::kRel, 1, dy, sink);
                }
            }
        } else if (nf == 2u && tp_prev_count == 2u) {
            const TpFinger* p0 = find_prev(cur[0].id);
            const TpFinger* p1 = find_prev(cur[1].id);
            if (p0 && p1) {
                const int32_t ux0 = cur[0].x - p0->x, uy0 = cur[0].y - p0->y;
                const int32_t ux1 = cur[1].x - p1->x, uy1 = cur[1].y - p1->y;
                const int32_t s0 = iabs32(ux0) + iabs32(uy0);
                const int32_t s1 = iabs32(ux1) + iabs32(uy1);

                if (tp_click_held) {
                    const int32_t ux = s0 >= s1 ? ux0 : ux1;
                    const int32_t uy = s0 >= s1 ? uy0 : uy1;
                    const int32_t step = s0 >= s1 ? s0 : s1;
                    if (step > 0 && step < 2500) {
                        const int32_t gain = step > 25 ? (140 + (step - 25 > 60 ? 160 : (step - 25) * 8 / 3)) : 140;
                        tp_rem_x += ux * gain;
                        tp_rem_y += uy * gain;
                        constexpr int32_t kDiv = 10000;
                        const int32_t dx = tp_rem_x / kDiv;
                        const int32_t dy = tp_rem_y / kDiv;
                        tp_rem_x -= dx * kDiv;
                        tp_rem_y -= dy * kDiv;
                        if (dx) emit_pointer(abi::InputEvType::kRel, 0, dx, sink);
                        if (dy) emit_pointer(abi::InputEvType::kRel, 1, dy, sink);
                    }
                } else if (s0 < 2500 && s1 < 2500) {
                    const int32_t avg_ux = (ux0 + ux1) / 2;
                    const int32_t avg_uy = (uy0 + uy1) / 2;
                    const int32_t step = iabs32(avg_ux) + iabs32(avg_uy);
                    tp_tap_travel += step;
                    if (tp_tap_travel > 320) tp_tap_possible = false;

                    if (tp_scroll_axis == 0u && step >= 60) {
                        tp_scroll_axis = iabs32(avg_uy) >= iabs32(avg_ux) ? 1u : 2u;
                    }
                    const bool allow_v = tp_scroll_axis != 2u || iabs32(avg_uy) > iabs32(avg_ux) * 2;
                    const bool allow_h = tp_scroll_axis != 1u || iabs32(avg_ux) > iabs32(avg_uy) * 2;

                    if (allow_v) {
                        tp_scroll_y -= avg_uy;
                        constexpr int32_t kScrollStepV = 450;
                        const int32_t ticks = tp_scroll_y / kScrollStepV;
                        if (ticks) {
                            tp_scroll_y -= ticks * kScrollStepV;
                            emit_pointer(abi::InputEvType::kRel, 2, ticks, sink);
                        }
                    }
                    if (allow_h) {
                        tp_scroll_x += avg_ux;
                        constexpr int32_t kScrollStepH = 550;
                        const int32_t ticks = tp_scroll_x / kScrollStepH;
                        if (ticks) {
                            tp_scroll_x -= ticks * kScrollStepH;
                            emit_pointer(abi::InputEvType::kRel, 3, ticks, sink);
                        }
                    }
                }
            }
        } else if (nf != tp_prev_count) {
            tp_rem_x = tp_rem_y = 0;
            tp_scroll_x = tp_scroll_y = 0;
            tp_scroll_axis = 0;
        }

        tp_prev_count = nf;
        for (uint32_t i = 0; i < nf; ++i) tp_prev[i] = cur[i];
    }

    void dispatch_message(const EventSink& sink) {
        MessageHdr mhdr{};
        if (!decode_message(msg_buf, msg_len, mhdr)) return;
        const uint8_t* body = msg_buf + kMsgHdrLen;
        const size_t blen = mhdr.length;

        if (mhdr.type == kMsgCommand) {
            if (mhdr.id == kCmdDeviceInfo && blen >= 12u) {
                vendor_id  = abi::rd_le16(body + 4u);
                product_id = abi::rd_le16(body + 6u);
            } else if (mhdr.id == kCmdKbdDesc && blen >= 16u) {
                has_kbd_rdesc = kbd_input.init(body, blen);
            } else if (mhdr.id == kCmdTpDesc && blen >= 16u) {
                has_tp_rdesc = tp_input.init(body, blen);
                if (has_tp_rdesc && tp_input.touchpad()) tp_input.set_touchpad_active(true);
            }
            return;
        }

        if (mhdr.type == kMsgInputReport) {
            if (mhdr.device == kDevKeyboard) handle_kbd_report(body, blen, sink);
            else if (mhdr.device == kDevTrackpad) handle_tp_report(body, blen, sink);
        }
    }

    bool probe_device(abi::IoRing& ring) {
        // Request transport info and check for a valid Apple SPI HID status or CRC-validated response.
        uint8_t status[4]{};
        const bool got_status = read_status_handshake(status);
        (void)spi_send_message(kDevInfo, kMsgCommand, kCmdDeviceInfo, nullptr, 0u);

        bool got_valid_pkt = false;
        EventSink empty_sink{};
        for (uint32_t attempt = 0; attempt < 8u; ++attempt) {
            uint8_t pkt[kSpiPktLen]{};
            if (!spi_read_packet(pkt)) break;
            if (feed_transport_pkt(pkt)) {
                got_valid_pkt = true;
                dispatch_message(empty_sink);
                break;
            }
            usr::sleep_ms(ring, 2u);
        }
        if (!got_status && !got_valid_pkt) return false;

        // Request keyboard & trackpad HID report descriptors and switch trackpad into multitouch mode.
        (void)spi_send_message(kDevKeyboard, kMsgCommand, kCmdKbdDesc, nullptr, 0u);
        (void)spi_send_message(kDevTrackpad, kMsgCommand, kCmdTpDesc, nullptr, 0u);
        constexpr uint8_t kEnableMt[2] = {0x02u, 0x01u};
        (void)spi_send_message(kDevTrackpad, kMsgSetFeature, 0x02u, kEnableMt, sizeof(kEnableMt));

        for (uint32_t attempt = 0; attempt < 8u; ++attempt) {
            uint8_t pkt[kSpiPktLen]{};
            if (!spi_read_packet(pkt)) break;
            if (feed_transport_pkt(pkt)) dispatch_message(empty_sink);
        }
        return true;
    }
};

AppleSpiHidDriver g_apple_spi_hid{};

void apple_spi_hid_poll_hw(HidDev* self, abi::IoRing& /*ring*/, const EventSink& sink) {
    auto* drv = reinterpret_cast<AppleSpiHidDriver*>(self);
    uint8_t pkt[kSpiPktLen]{};
    // Drain up to 4 SPI packets per poll tick so keyboard + trackpad stay responsive.
    for (uint32_t k = 0; k < 4u; ++k) {
        if (!drv->spi_read_packet(pkt)) break;
        TransportHdr hdr{};
        if (!AppleSpiHidDriver::decode_transport_pkt(pkt, hdr)) break;
        if (drv->feed_transport_pkt(pkt)) drv->dispatch_message(sink);
        if ((hdr.flags & kPktFlagRead) == 0u && hdr.remaining == 0u) break;
    }
}

} // namespace

HidDev* probe_apple_spi_hid(abi::IoRing& ring) {
    g_apple_spi_hid = AppleSpiHidDriver{};
    bool found = false;

    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& dev) {
        spi::AppleSpi spi_ctrl{};
        if (!spi::probe_apple_spi(ring, dev, spi_ctrl)) return true;
        // Apple SPI HID runs at 8 MHz, SPI mode 0, 8-bit words, with ~10 us pre / ~40 us post CS delays.
        spi_ctrl.configure(8000000u, 0u, 8u, false);
        const uint32_t cycles_per_us = spi_ctrl.core_clk_hz / 1000000u;
        spi_ctrl.set_delays(10u * cycles_per_us, 40u * cycles_per_us, 0u);

        g_apple_spi_hid.spi = spi_ctrl;
        g_apple_spi_hid.irq = dev.irq;
        if (g_apple_spi_hid.probe_device(ring)) {
            found = true;
            return false;
        }
        return true;
    }, abi::kPlatformAppleSpi);

    if (!found) return nullptr;

    g_apple_spi_hid.base.name       = "apple-spi-hid";
    g_apple_spi_hid.base.hw_present = true;
    g_apple_spi_hid.base.kbd_irq    = g_apple_spi_hid.irq;
    g_apple_spi_hid.base.poll_ms    = 8u;
    g_apple_spi_hid.base.poll_hw    = apple_spi_hid_poll_hw;

    usr::KlogLine(ring).s("apple-spi-hid: keyboard & Magic Trackpad ready vid:pid=")
                       .x(g_apple_spi_hid.vendor_id, 4).s(":").x(g_apple_spi_hid.product_id, 4);
    return &g_apple_spi_hid.base;
}

} // namespace hid
