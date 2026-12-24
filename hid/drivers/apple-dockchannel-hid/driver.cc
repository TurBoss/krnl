// Apple Silicon DockChannel HID transport driver (M2/M3/M4/M5 keyboard & Magic Trackpad)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/input.h"
#include "abi/platform.h"
#include "common/apple_dockchannel.h"
#include "common/klog.h"
#include "common/mem.h"
#include "common/pci_client.h"
#include "core/hid_input.h"
#include "drivers/hid_drv.h"

namespace hid {
namespace {

// DockChannel HID byte-stream transport framing constants.
constexpr size_t   kDcHidHdrLen       = 16u;
constexpr size_t   kDcHidMaxPayload   = 2048u;
constexpr size_t   kDcHidBufCap       = kDcHidHdrLen + kDcHidMaxPayload;

// Logical DockChannel HID channels (MTP coprocessor sub-interfaces).
constexpr uint8_t  kDcChanControl     = 0x00u;
constexpr uint8_t  kDcChanKeyboard    = 0x01u;
constexpr uint8_t  kDcChanTrackpad    = 0x02u;

// DockChannel HID packet types.
constexpr uint8_t  kDcTypeReady       = 0x01u;
constexpr uint8_t  kDcTypeInput       = 0x10u;
constexpr uint8_t  kDcTypeCommand     = 0x11u;
constexpr uint8_t  kDcTypeReport      = 0x12u;
constexpr uint8_t  kDcTypeSetReport   = 0x14u;
constexpr uint8_t  kDcTypeDescriptor  = 0x15u;
constexpr uint8_t  kDcTypeAck         = 0x20u;

// DockChannel HID packet header flags.
constexpr uint8_t  kDcFlagNeedsAck    = 0x01u;
constexpr uint8_t  kDcFlagMoreFrags   = 0x02u;

// Control sub-command identifiers.
constexpr uint16_t kDcSubInfo         = 0x0001u;
constexpr uint16_t kDcSubKbdDesc      = 0x0010u;
constexpr uint16_t kDcSubTpDesc       = 0x0011u;
constexpr uint16_t kDcSubTpEnableMt   = 0x0002u;

// Magic Trackpad multitouch framing (Apple MTP Type-4/Type-5 contacts).
constexpr size_t   kTpHdrLenFull      = 46u;
constexpr size_t   kTpHdrLenCompact   = 32u;
constexpr size_t   kTpContactLen      = 30u;
constexpr size_t   kMaxTpFingers      = 10u;
constexpr uint16_t kTpPalmMajorMax    = 2200u;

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

// 16-bit additive byte checksum matching DockChannel HID framing.
uint16_t dchid_checksum(const uint8_t* data, size_t len) {
    uint32_t sum = 0u;
    for (size_t i = 0; i < len; ++i) sum += data[i];
    return static_cast<uint16_t>(sum & 0xFFFFu);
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

struct DcHidHdr {
    uint8_t  hdr_len = kDcHidHdrLen;
    uint8_t  type = 0;
    uint8_t  flags = 0;
    uint8_t  channel = 0;
    uint16_t seq = 0;
    uint16_t length = 0;
    uint16_t sub_type = 0;
    uint16_t reserved = 0;
    uint16_t hdr_checksum = 0;
    uint16_t body_checksum = 0;
};

struct TpFinger {
    int32_t id = 0;
    int32_t x = 0;
    int32_t y = 0;
    bool    confident = true;
};

struct AppleDockChannelHidDriver {
    HidDev             base{};
    apple::DockChannel dc{};
    uint32_t           irq = 0;
    uint16_t           vendor_id = 0x05ACu;
    uint16_t           product_id = 0;
    uint16_t           tx_seq = 1u;
    bool               has_kbd_rdesc = false;
    bool               has_tp_rdesc = false;
    bool               peer_ready = false;
    Input              kbd_input{};
    Input              tp_input{};

    // Streaming FIFO RX reassembly buffer.
    uint8_t            rx_buf[kDcHidBufCap]{};
    size_t             rx_have = 0;

    // Multi-fragment message reassembly buffer.
    uint8_t            frag_buf[kDcHidMaxPayload]{};
    size_t             frag_len = 0;
    uint8_t            frag_chan = 0;
    uint8_t            frag_type = 0;
    uint16_t           frag_sub = 0;
    bool               frag_active = false;

    // Built-in keyboard Boot/NKRO + Apple Fn/media state.
    uint8_t            kbd_mods = 0;
    uint8_t            kbd_keys[16]{};
    size_t             kbd_key_count = 0;
    bool               kbd_caps = false;
    bool               kbd_fn = false;
    uint8_t            media_bits = 0;

    // Built-in Magic Trackpad multitouch gesture state.
    TpFinger           tp_prev[kMaxTpFingers]{};
    uint32_t           tp_prev_count = 0;
    int32_t            tp_rem_x = 0, tp_rem_y = 0;
    int32_t            tp_scroll_x = 0, tp_scroll_y = 0;
    uint8_t            tp_scroll_axis = 0;
    bool               tp_phys_click = false;
    bool               tp_click_held = false;
    uint16_t           tp_click_btn = 0;
    bool               tp_tap_possible = false;
    uint8_t            tp_tap_max_fingers = 0;
    uint32_t           tp_tap_frames = 0;
    int32_t            tp_tap_travel = 0;

    static void encode_hdr(uint8_t out[kDcHidHdrLen], const DcHidHdr& h, const uint8_t* body) {
        out[0] = kDcHidHdrLen;
        out[1] = h.type;
        out[2] = h.flags;
        out[3] = h.channel;
        abi::wr_le16(out + 4u, h.seq);
        abi::wr_le16(out + 6u, h.length);
        abi::wr_le16(out + 8u, h.sub_type);
        abi::wr_le16(out + 10u, h.reserved);
        const uint16_t hcsum = dchid_checksum(out, 12u);
        const uint16_t bcsum = (body && h.length > 0u) ? dchid_checksum(body, h.length) : 0u;
        abi::wr_le16(out + 12u, hcsum);
        abi::wr_le16(out + 14u, bcsum);
    }

    static bool decode_hdr(const uint8_t in[kDcHidHdrLen], DcHidHdr& out) {
        if (in[0] != kDcHidHdrLen) return false;
        const uint16_t expect_hdr = dchid_checksum(in, 12u);
        const uint16_t actual_hdr = abi::rd_le16(in + 12u);
        if (expect_hdr != actual_hdr) return false;

        out.hdr_len       = in[0];
        out.type          = in[1];
        out.flags         = in[2];
        out.channel       = in[3];
        out.seq           = abi::rd_le16(in + 4u);
        out.length        = abi::rd_le16(in + 6u);
        out.sub_type      = abi::rd_le16(in + 8u);
        out.reserved      = abi::rd_le16(in + 10u);
        out.hdr_checksum  = actual_hdr;
        out.body_checksum = abi::rd_le16(in + 14u);
        return out.length <= kDcHidMaxPayload;
    }

    bool send_packet(uint8_t channel, uint8_t type, uint8_t flags, uint16_t sub_type,
                     const uint8_t* body, uint16_t body_len, uint16_t seq_override = 0u) {
        if (body_len > kDcHidMaxPayload) return false;
        const size_t total = kDcHidHdrLen + body_len;
        if (dc.tx_free() < total) return false;

        DcHidHdr h{};
        h.type     = type;
        h.flags    = flags;
        h.channel  = channel;
        h.seq      = seq_override ? seq_override : tx_seq++;
        h.length   = body_len;
        h.sub_type = sub_type;

        uint8_t hdr_raw[kDcHidHdrLen]{};
        encode_hdr(hdr_raw, h, body);
        if (dc.write_bytes(hdr_raw, kDcHidHdrLen) != kDcHidHdrLen) return false;
        if (body && body_len > 0u) {
            return dc.write_bytes(body, body_len) == body_len;
        }
        return true;
    }

    void send_ack(const DcHidHdr& rx_hdr) {
        uint8_t ack_body[4]{};
        abi::wr_le16(ack_body + 0u, rx_hdr.seq);
        abi::wr_le16(ack_body + 2u, 0u);
        (void)send_packet(rx_hdr.channel, kDcTypeAck, 0u, rx_hdr.sub_type,
                          ack_body, sizeof(ack_body), rx_hdr.seq);
    }

    // --- Keyboard event emission (Boot/NKRO + Apple Fn/media translation) ---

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

    uint16_t translate_usage(uint8_t usage, bool& is_media) const {
        is_media = false;
        if (kbd_fn) {
            if (usage == 0x2Au) return kUsbKeyCode[0x4Cu]; // Fn + Backspace -> Delete
            if (usage == 0x50u) return kUsbKeyCode[0x4Au]; // Fn + Left  -> Home
            if (usage == 0x4Fu) return kUsbKeyCode[0x4Du]; // Fn + Right -> End
            if (usage == 0x52u) return kUsbKeyCode[0x4Bu]; // Fn + Up    -> Page Up
            if (usage == 0x51u) return kUsbKeyCode[0x4Eu]; // Fn + Down  -> Page Down
            if (usage == 0x43u) { is_media = true; return kSpeakerMute; } // Fn + F10
            if (usage == 0x44u) { is_media = true; return kVolumeDown;  } // Fn + F11
            if (usage == 0x45u) { is_media = true; return kVolumeUp;    } // Fn + F12
        }
        return (usage < sizeof(kUsbKeyCode)) ? kUsbKeyCode[usage] : 0u;
    }

    void handle_media_bits(uint8_t bits, const EventSink& sink) {
        const uint8_t diff = static_cast<uint8_t>(bits ^ media_bits);
        media_bits = bits;
        if (diff & 0x01u) emit_key(kSpeakerMute, 0u, (bits & 0x01u) != 0u, sink);
        if (diff & 0x02u) emit_key(kVolumeDown,  0u, (bits & 0x02u) != 0u, sink);
        if (diff & 0x04u) emit_key(kVolumeUp,    0u, (bits & 0x04u) != 0u, sink);
    }

    void handle_kbd_report(const uint8_t* data, size_t len, const EventSink& sink) {
        if (len == 0u) return;
        if (has_kbd_rdesc) {
            kbd_input.report(data, len, sink);
            return;
        }

        const uint8_t rid = data[0];
        if (rid == 0x0Cu || rid == 0x3Fu || rid == 0xFFu) {
            // Apple top-case / consumer media & Fn report.
            if (len >= 2u) {
                if (rid == 0xFFu) {
                    kbd_fn = (data[1] & 0x03u) != 0u;
                } else {
                    if (len >= 3u) kbd_fn = (data[2] & 0x01u) != 0u;
                    handle_media_bits(data[1], sink);
                }
            }
            return;
        }

        const bool has_rid = (rid == 0x01u && len >= 9u);
        const uint8_t* rep = has_rid ? (data + 1u) : data;
        const size_t rlen = has_rid ? (len - 1u) : len;
        if (rlen < 8u) return;

        // Apple 9-byte keyboard report places the Fn modifier in the trailing byte.
        if (rlen == 9u) kbd_fn = (rep[8] & 0x01u) != 0u;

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
        const size_t key_end = (rlen == 9u) ? 8u : (rlen > 18u ? 18u : rlen);
        uint8_t next_keys[16]{};
        size_t next_count = 0;
        for (size_t i = 2u; i < key_end && next_count < sizeof(next_keys); ++i) {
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
            if (!still_down) {
                bool is_media = false;
                const uint16_t code = translate_usage(old_u, is_media);
                if (code) emit_key(code, 0u, false, sink);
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
                if (u == 0x39u) kbd_caps = !kbd_caps;
                bool is_media = false;
                const uint16_t code = translate_usage(u, is_media);
                if (code) {
                    const uint8_t asc = (kbd_fn || is_media) ? 0u : usage_to_ascii(u, shift, kbd_caps);
                    emit_key(code, asc, true, sink);
                }
            }
        }

        kbd_key_count = next_count;
        for (size_t i = 0; i < next_count; ++i) kbd_keys[i] = next_keys[i];
    }

    // --- Magic Trackpad multitouch contact parsing ---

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
        if (len < kTpHdrLenCompact) return;

        // Detect full 46-byte MTP header vs compact 32-byte header based on frame alignment.
        const size_t hdr_len = (len >= kTpHdrLenFull && ((len - kTpHdrLenFull) % kTpContactLen) == 0u)
                                   ? kTpHdrLenFull
                                   : ((len >= kTpHdrLenCompact && ((len - kTpHdrLenCompact) % kTpContactLen) == 0u)
                                          ? kTpHdrLenCompact
                                          : kTpHdrLenFull);
        if (len < hdr_len) return;

        const bool click_now = (data[1] & 0x01u) != 0u;
        const size_t avail = (len - hdr_len) / kTpContactLen;
        const size_t nraw = avail > kMaxTpFingers ? kMaxTpFingers : avail;

        TpFinger cur[kMaxTpFingers]{};
        uint32_t nf = 0;
        bool saw_palm = false;

        for (size_t i = 0; i < nraw; ++i) {
            const uint8_t* c = data + hdr_len + i * kTpContactLen;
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

        // 3. 1-finger motion & 2-finger scroll (coordinates in ~0.01 mm units).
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

    // --- Packet dispatch & streaming FIFO reassembly ---

    void dispatch_complete(uint8_t channel, uint8_t type, uint16_t sub_type,
                           const uint8_t* body, size_t blen, const EventSink& sink) {
        if (type == kDcTypeReady || type == kDcTypeAck) {
            peer_ready = true;
            if (blen >= 4u && channel == kDcChanControl && sub_type == kDcSubInfo) {
                vendor_id  = abi::rd_le16(body + 0u);
                product_id = abi::rd_le16(body + 2u);
            }
            return;
        }
        if (type == kDcTypeDescriptor) {
            peer_ready = true;
            if ((channel == kDcChanKeyboard || sub_type == kDcSubKbdDesc) && blen >= 16u) {
                has_kbd_rdesc = kbd_input.init(body, blen);
            } else if ((channel == kDcChanTrackpad || sub_type == kDcSubTpDesc) && blen >= 16u) {
                has_tp_rdesc = tp_input.init(body, blen);
                if (has_tp_rdesc && tp_input.touchpad()) tp_input.set_touchpad_active(true);
            }
            return;
        }
        if (type == kDcTypeCommand) {
            peer_ready = true;
            if (sub_type == kDcSubInfo && blen >= 4u) {
                vendor_id  = abi::rd_le16(body + 0u);
                product_id = abi::rd_le16(body + 2u);
            }
            return;
        }
        if (type == kDcTypeInput || type == kDcTypeReport) {
            peer_ready = true;
            if (channel == kDcChanKeyboard) handle_kbd_report(body, blen, sink);
            else if (channel == kDcChanTrackpad) handle_tp_report(body, blen, sink);
        }
    }

    void handle_packet(const DcHidHdr& hdr, const uint8_t* body, const EventSink& sink) {
        if ((hdr.flags & kDcFlagNeedsAck) != 0u || hdr.type == kDcTypeReady || hdr.type == kDcTypeCommand) {
            send_ack(hdr);
        }

        const bool more = (hdr.flags & kDcFlagMoreFrags) != 0u;
        if (more || frag_active) {
            if (!frag_active) {
                frag_active = true;
                frag_chan   = hdr.channel;
                frag_type   = hdr.type;
                frag_sub    = hdr.sub_type;
                frag_len    = 0u;
            } else if (hdr.channel != frag_chan || hdr.type != frag_type) {
                frag_active = false;
                frag_len = 0u;
                return;
            }
            if (frag_len + hdr.length > sizeof(frag_buf)) {
                frag_active = false;
                frag_len = 0u;
                return;
            }
            if (hdr.length > 0u) {
                __builtin_memcpy(frag_buf + frag_len, body, hdr.length);
                frag_len += hdr.length;
            }
            if (!more) {
                const size_t total = frag_len;
                frag_active = false;
                frag_len = 0u;
                dispatch_complete(frag_chan, frag_type, frag_sub, frag_buf, total, sink);
            }
            return;
        }

        dispatch_complete(hdr.channel, hdr.type, hdr.sub_type, body, hdr.length, sink);
    }

    void consume_rx_bytes(size_t n) {
        if (n >= rx_have) {
            rx_have = 0u;
            return;
        }
        const size_t rem = rx_have - n;
        __builtin_memmove(rx_buf, rx_buf + n, rem);
        rx_have = rem;
    }

    // Pull available bytes from DockChannel FIFO and parse complete framed packets.
    uint32_t drain_fifo(const EventSink& sink, uint32_t max_packets = 8u) {
        uint32_t handled = 0u;
        for (uint32_t iter = 0; iter < max_packets; ++iter) {
            const size_t space = sizeof(rx_buf) - rx_have;
            if (space > 0u) {
                const size_t got = dc.read_bytes(rx_buf + rx_have, space);
                rx_have += got;
            }

            bool progress = false;
            while (rx_have >= kDcHidHdrLen) {
                DcHidHdr hdr{};
                if (!decode_hdr(rx_buf, hdr)) {
                    // Resync byte stream on next candidate header.
                    consume_rx_bytes(1u);
                    continue;
                }
                const size_t frame_len = kDcHidHdrLen + hdr.length;
                if (rx_have < frame_len) break;

                const uint8_t* body = rx_buf + kDcHidHdrLen;
                const uint16_t expect_body = hdr.length ? dchid_checksum(body, hdr.length) : 0u;
                if (expect_body != hdr.body_checksum) {
                    consume_rx_bytes(1u);
                    continue;
                }

                handle_packet(hdr, body, sink);
                consume_rx_bytes(frame_len);
                ++handled;
                progress = true;
                if (handled >= max_packets) break;
            }

            if (!progress || dc.rx_count() == 0u) break;
        }
        return handled;
    }

    bool probe_device(abi::IoRing& ring) {
        // Basic MMIO sanity check: verify FIFO status registers respond plausibly.
        const uint32_t tx_avail = dc.tx_free();
        const uint32_t rx_avail = dc.rx_count();
        if (tx_avail == 0u && rx_avail == 0u) return false;

        dc.set_thresholds(1u, 1u);
        (void)dc.ack_irq(apple::kDcIrqAll);
        dc.mask_irq(apple::kDcIrqRx);

        // Send host-ready handshake and request keyboard/trackpad descriptors + multitouch enable.
        (void)send_packet(kDcChanControl, kDcTypeReady, kDcFlagNeedsAck, kDcSubInfo, nullptr, 0u);
        (void)send_packet(kDcChanKeyboard, kDcTypeDescriptor, kDcFlagNeedsAck, kDcSubKbdDesc, nullptr, 0u);
        (void)send_packet(kDcChanTrackpad, kDcTypeDescriptor, kDcFlagNeedsAck, kDcSubTpDesc, nullptr, 0u);
        constexpr uint8_t kEnableMt[2] = {0x02u, 0x01u};
        (void)send_packet(kDcChanTrackpad, kDcTypeSetReport, kDcFlagNeedsAck, kDcSubTpEnableMt,
                          kEnableMt, sizeof(kEnableMt));

        EventSink empty_sink{};
        for (uint32_t attempt = 0; attempt < 8u; ++attempt) {
            if (drain_fifo(empty_sink, 8u) > 0u && peer_ready) break;
            usr::sleep_ms(ring, 2u);
        }
        return peer_ready || tx_avail >= kDcHidHdrLen;
    }
};

AppleDockChannelHidDriver g_apple_dc_hid{};

void apple_dc_hid_poll_hw(HidDev* self, abi::IoRing& /*ring*/, const EventSink& sink) {
    auto* drv = reinterpret_cast<AppleDockChannelHidDriver*>(self);
    (void)drv->dc.ack_irq(apple::kDcIrqRx);
    (void)drv->drain_fifo(sink, 8u);
}

} // namespace

HidDev* probe_apple_dockchannel_hid(abi::IoRing& ring) {
    g_apple_dc_hid = AppleDockChannelHidDriver{};
    bool found = false;

    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& dev) {
        if (!dev.mmio_va || dev.mmio_size < 3u * apple::kDcRegionStride) return true;
        if (dev.compat[0] && !apple::dockchannel_compat_match(dev.compat)) return true;

        apple::DockChannel dc{};
        if (!dc.init(static_cast<uintptr_t>(dev.mmio_va))) return true;

        g_apple_dc_hid.dc = dc;
        g_apple_dc_hid.irq = dev.irq;
        if (g_apple_dc_hid.probe_device(ring)) {
            found = true;
            return false;
        }
        return true;
    }, abi::kPlatformAppleDockChannel);

    if (!found) return nullptr;

    g_apple_dc_hid.base.name       = "apple-dockchannel-hid";
    g_apple_dc_hid.base.hw_present = true;
    g_apple_dc_hid.base.kbd_irq    = g_apple_dc_hid.irq;
    g_apple_dc_hid.base.poll_ms    = 8u;
    g_apple_dc_hid.base.poll_hw    = apple_dc_hid_poll_hw;

    usr::KlogLine(ring).s("apple-dockchannel-hid: keyboard & Magic Trackpad ready vid:pid=")
                       .x(g_apple_dc_hid.vendor_id, 4).s(":").x(g_apple_dc_hid.product_id, 4);
    return &g_apple_dc_hid.base;
}

} // namespace hid
