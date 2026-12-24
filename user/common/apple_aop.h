// Apple Silicon AOP (AFK/EPIC + ALS) and PMP (M3/M4/M5 telemetry) protocols over RTKit
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "apple_rtkit.h"

namespace apple {

// ============================================================================
// Apple Always-On Processor (AOP): AFK ring transport + EPIC services + ALS
// ============================================================================

inline constexpr uint8_t kAopEpBase = 0x20u;
inline constexpr uint8_t kAopEpMax  = 0x3Fu;

// AFK RTKit mailbox message types (msg0[63:48]).
inline constexpr uint16_t kAfkMsgInit       = 0x0080u;
inline constexpr uint16_t kAfkMsgInitAck    = 0x00A0u;
inline constexpr uint16_t kAfkMsgGetBuf     = 0x0089u;
inline constexpr uint16_t kAfkMsgGetBufAck  = 0x00A1u;
inline constexpr uint16_t kAfkMsgSend       = 0x00A2u;
inline constexpr uint16_t kAfkMsgStart      = 0x00A3u;
inline constexpr uint16_t kAfkMsgStartAck   = 0x00C0u;
inline constexpr uint16_t kAfkMsgShutdown   = 0x00C1u;

constexpr uint64_t afk_pack_msg(uint16_t type, uint64_t payload = 0u) {
    return (static_cast<uint64_t>(type) << 48) | (payload & 0x0000FFFFFFFFFFFFULL);
}

constexpr uint16_t afk_msg_type(uint64_t msg0) {
    return static_cast<uint16_t>((msg0 >> 48) & 0xFFFFu);
}

// AFK ring buffer wire layout (little-endian).
inline constexpr uint32_t kAfkQeMagic     = 0x41464B51u; // "AFKQ"
inline constexpr size_t   kAfkRbHdrSize   = 64u;
inline constexpr size_t   kAfkQeHdrSize   = 16u;
inline constexpr size_t   kEpicHdrSize    = 16u;
inline constexpr size_t   kEpicSubHdrSize = 16u;
inline constexpr size_t   kAopMaxServices = 16u;

// EPIC message categories & types.
inline constexpr uint8_t  kEpicVersion      = 2u;
inline constexpr uint8_t  kEpicCatReport    = 0x00u;
inline constexpr uint8_t  kEpicCatNotify    = 0x10u;
inline constexpr uint8_t  kEpicCatReply     = 0x20u;
inline constexpr uint8_t  kEpicCatCommand   = 0x30u;

inline constexpr uint16_t kEpicTypeInit     = 0x0000u;
inline constexpr uint16_t kEpicTypeCall     = 0x0003u;
inline constexpr uint16_t kEpicTypeReply    = 0x0004u;
inline constexpr uint16_t kEpicTypeAnnounce = 0x0006u;
inline constexpr uint16_t kEpicTypeNotify   = 0x0008u;

inline constexpr uint16_t kEpicAlsSubRead   = 0x0001u;
inline constexpr uint16_t kEpicAlsSubReport = 0x0002u;

enum class AopServiceKind : uint8_t {
    kOther  = 0,
    kAls    = 1, // Ambient light sensor ("als" / "aop-als")
    kAudio  = 2, // Audio / voice trigger ("audio" / "aop-audio")
    kSensor = 3, // IMU / HID / proximity sensors ("sensor" / "spu" / "las")
};

struct AopService {
    uint8_t        ep      = 0u;
    uint32_t       channel = 0u;
    AopServiceKind kind    = AopServiceKind::kOther;
    char           name[32]{};
};

struct AopAlsReading {
    bool     valid       = false;
    uint64_t timestamp   = 0u;
    uint64_t millilux    = 0u; // Illuminance in millilux (lux * 1000)
    uint32_t lux         = 0u; // Whole lux
    uint32_t raw_ch[4]{};      // Clear/RGB/IR raw ADC counts if present
    uint32_t color_temp_k = 0u;
};

struct EpicPacketHdr {
    uint8_t  version  = kEpicVersion;
    uint8_t  category = kEpicCatReport;
    uint16_t seq      = 0u;
    uint32_t length   = 0u;
    uint64_t timestamp = 0u;
    uint32_t channel  = 0u;
    uint16_t type     = 0u;
    uint16_t subtype  = 0u;
};

// Pluggable shared-ring memory allocator / accessor for host-testable AOP AFK rings.
struct AopRingOps {
    void* ctx = nullptr;
    bool (*alloc_ring)(void* ctx, uint8_t ep, size_t bytes, uint64_t* out_dva, uint8_t** out_va) = nullptr;
};

namespace detail {

inline bool contains_ci(const char* hay, const char* needle) {
    if (!hay || !needle || !needle[0]) return false;
    auto lower = [](char c) -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
    };
    for (size_t i = 0; hay[i]; ++i) {
        size_t j = 0;
        while (needle[j] && hay[i + j] && lower(hay[i + j]) == lower(needle[j])) ++j;
        if (!needle[j]) return true;
    }
    return false;
}

inline void copy_cstr(char* dst, size_t cap, const char* src, size_t max_src = 256u) {
    if (!cap) return;
    size_t i = 0;
    while (src && i + 1u < cap && i < max_src && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

} // namespace detail

inline AopServiceKind classify_aop_service(const char* name) {
    if (!name || !name[0]) return AopServiceKind::kOther;
    if (detail::str_eq(name, "als") || detail::str_eq(name, "aop-als") || detail::contains_ci(name, "als")) {
        return AopServiceKind::kAls;
    }
    if (detail::contains_ci(name, "audio") || detail::contains_ci(name, "voice") ||
        detail::contains_ci(name, "mca")) {
        return AopServiceKind::kAudio;
    }
    if (detail::contains_ci(name, "sensor") || detail::contains_ci(name, "spu") ||
        detail::contains_ci(name, "accel") || detail::contains_ci(name, "gyro") ||
        detail::contains_ci(name, "las")) {
        return AopServiceKind::kSensor;
    }
    return AopServiceKind::kOther;
}

// Encodes an EPIC header + subheader (32 bytes LE) into `dst`.
inline bool epic_encode_hdr(uint8_t* dst, size_t cap, const EpicPacketHdr& hdr) {
    if (!dst || cap < kEpicHdrSize + kEpicSubHdrSize) return false;
    dst[0] = hdr.version;
    dst[1] = hdr.category;
    abi::wr_le16(dst + 2u, hdr.seq);
    abi::wr_le32(dst + 4u, hdr.length);
    abi::wr_le64(dst + 8u, hdr.timestamp);
    abi::wr_le32(dst + 16u, hdr.channel);
    abi::wr_le16(dst + 20u, hdr.type);
    abi::wr_le16(dst + 22u, hdr.subtype);
    abi::wr_le32(dst + 24u, 0u);
    abi::wr_le32(dst + 28u, 0u);
    return true;
}

// Decodes an EPIC header + subheader (32 bytes LE) from `src`.
inline bool epic_decode_hdr(const uint8_t* src, size_t len, EpicPacketHdr& out) {
    if (!src || len < kEpicHdrSize + kEpicSubHdrSize) return false;
    out.version   = src[0];
    out.category  = src[1];
    out.seq       = abi::rd_le16(src + 2u);
    out.length    = abi::rd_le32(src + 4u);
    out.timestamp = abi::rd_le64(src + 8u);
    out.channel   = abi::rd_le32(src + 16u);
    out.type      = abi::rd_le16(src + 20u);
    out.subtype   = abi::rd_le16(src + 22u);
    return true;
}

// Decodes an AOP ALS payload into lux / millilux + optional raw RGBC counts.
// Payload formats supported:
//   - >= 4 bytes: IEEE-754 LE float lux (or Q16.16 if `fixed_q16` is set)
//   - >= 20 bytes: float lux + 4x uint32 LE raw sensor channels
//   - >= 24 bytes: + uint32 LE color temperature (Kelvin)
inline bool decode_als_report(const uint8_t* payload, size_t len, AopAlsReading& out,
                              uint64_t timestamp = 0u, bool fixed_q16 = false) {
    if (!payload || len < 4u) return false;
    const uint32_t w0 = abi::rd_le32(payload);
    uint64_t mlux = 0u;
    if (fixed_q16) {
        mlux = (static_cast<uint64_t>(w0) * 1000ULL) >> 16;
    } else {
        float lux_f = 0.0f;
        __builtin_memcpy(&lux_f, &w0, sizeof(lux_f));
        // Reject NaN, negative, or implausibly large illuminance (> 1e7 lux).
        if (lux_f != lux_f || lux_f < 0.0f || lux_f > 1.0e7f) return false;
        mlux = static_cast<uint64_t>(static_cast<double>(lux_f) * 1000.0 + 0.5);
    }

    out = AopAlsReading{};
    out.valid = true;
    out.timestamp = timestamp;
    out.millilux = mlux;
    out.lux = static_cast<uint32_t>(mlux / 1000ULL);
    if (len >= 20u) {
        for (size_t i = 0; i < 4u; ++i) out.raw_ch[i] = abi::rd_le32(payload + 4u + i * 4u);
    }
    if (len >= 24u) {
        out.color_temp_k = abi::rd_le32(payload + 20u);
    }
    return true;
}

// Apple Always-On Processor AFK/EPIC client over RTKit.
class Aop {
public:
    bool init(Rtkit& rtkit, const AopRingOps* ring_ops = nullptr) {
        _rtkit = &rtkit;
        _ring_ops = ring_ops ? *ring_ops : AopRingOps{};
        _service_count = 0u;
        _ring_count = 0u;
        _als_idx = -1;
        _als = AopAlsReading{};
        _seq = 1u;
        _ready = false;

        if (!_rtkit->booted()) return false;

        // Start all advertised AFK/EPIC application endpoints (>= 0x20).
        bool any_ep = false;
        for (uint8_t ep = kAopEpBase; ep <= kAopEpMax; ++ep) {
            if (!_rtkit->has_endpoint(ep)) continue;
            if (!_rtkit->start_endpoint(ep)) continue;
            any_ep = true;
            if (_ring_count < kMaxRings) {
                RingState& rs = _rings[_ring_count++];
                rs = RingState{};
                rs.ep = ep;
                (void)_rtkit->send_msg(ep, afk_pack_msg(kAfkMsgInit, 0u));
            }
        }
        if (!any_ep) return false;

        // Pump initial AFK handshake and EPIC service discovery announcements.
        for (uint32_t i = 0; i < 50000u; ++i) {
            if (!poll_once()) {
                if (_service_count > 0u && all_rings_started()) break;
                _rtkit->mailbox().wait_step();
            }
        }
        _ready = true;
        return true;
    }

    bool ready() const { return _ready; }
    size_t service_count() const { return _service_count; }
    const AopService* service(size_t idx) const { return idx < _service_count ? &_services[idx] : nullptr; }

    const AopService* find_service(AopServiceKind kind) const {
        for (size_t i = 0; i < _service_count; ++i) {
            if (_services[i].kind == kind) return &_services[i];
        }
        return nullptr;
    }

    const AopService* find_service(const char* name) const {
        for (size_t i = 0; i < _service_count; ++i) {
            if (detail::str_eq(_services[i].name, name)) return &_services[i];
        }
        return nullptr;
    }

    bool has_als() const { return _als_idx >= 0; }
    const AopAlsReading& latest_als() const { return _als; }

    // Requests an immediate ALS sample over EPIC on the discovered ALS channel.
    bool request_als_sample() {
        if (!_ready || _als_idx < 0) return false;
        const AopService& svc = _services[static_cast<size_t>(_als_idx)];
        EpicPacketHdr hdr{};
        hdr.version  = kEpicVersion;
        hdr.category = kEpicCatCommand;
        hdr.seq      = _seq++;
        hdr.length   = 0u;
        hdr.channel  = svc.channel;
        hdr.type     = kEpicTypeCall;
        hdr.subtype  = kEpicAlsSubRead;
        return send_epic(svc.ep, hdr, nullptr, 0u);
    }

    // Polls RTKit once and processes any AFK/EPIC ring traffic.
    bool poll_once() {
        if (!_rtkit) return false;
        uint8_t ep = 0u;
        uint64_t msg0 = 0u;
        const Rtkit::PollStatus st = _rtkit->poll_once(&ep, &msg0);
        if (st == Rtkit::PollStatus::kEmpty) return false;
        if (st == Rtkit::PollStatus::kAppMsg && ep >= kAopEpBase && ep <= kAopEpMax) {
            handle_afk_msg(ep, msg0);
        }
        return true;
    }

    uint32_t poll(uint32_t max_msgs = 64u) {
        uint32_t handled = 0u;
        for (uint32_t i = 0; i < max_msgs; ++i) {
            if (!poll_once()) break;
            ++handled;
        }
        return handled;
    }

    // Feeds a decoded EPIC frame directly (also used by host unit tests).
    bool process_epic_frame(uint8_t ep, const uint8_t* frame, size_t len) {
        EpicPacketHdr hdr{};
        if (!epic_decode_hdr(frame, len, hdr)) return false;
        const uint8_t* payload = frame + kEpicHdrSize + kEpicSubHdrSize;
        const size_t avail = len - (kEpicHdrSize + kEpicSubHdrSize);
        const size_t plen = (hdr.length <= avail) ? hdr.length : avail;

        if (hdr.type == kEpicTypeAnnounce) {
            register_service(ep, hdr.channel, reinterpret_cast<const char*>(payload), plen);
            return true;
        }
        if (hdr.type == kEpicTypeNotify || hdr.type == kEpicTypeReply || hdr.category == kEpicCatReport) {
            const AopService* svc = find_by_ep_chan(ep, hdr.channel);
            if ((svc && svc->kind == AopServiceKind::kAls) || hdr.subtype == kEpicAlsSubReport) {
                AopAlsReading reading{};
                if (decode_als_report(payload, plen, reading, hdr.timestamp)) {
                    _als = reading;
                    return true;
                }
            }
        }
        return false;
    }

private:
    static constexpr size_t kMaxRings = 8u;

    struct RingState {
        uint8_t  ep       = 0u;
        uint64_t dva      = 0u;
        uint8_t* va       = nullptr;
        size_t   bytes    = 0u;
        uint32_t tx_off   = 0u;
        uint32_t rx_off   = 0u;
        uint32_t ring_sz  = 0u;
        bool     started  = false;
    };

    RingState* find_ring(uint8_t ep) {
        for (size_t i = 0; i < _ring_count; ++i) {
            if (_rings[i].ep == ep) return &_rings[i];
        }
        return nullptr;
    }

    bool all_rings_started() const {
        if (_ring_count == 0u) return false;
        for (size_t i = 0; i < _ring_count; ++i) {
            if (!_rings[i].started) return false;
        }
        return true;
    }

    const AopService* find_by_ep_chan(uint8_t ep, uint32_t channel) const {
        for (size_t i = 0; i < _service_count; ++i) {
            if (_services[i].ep == ep && _services[i].channel == channel) return &_services[i];
        }
        return nullptr;
    }

    void register_service(uint8_t ep, uint32_t channel, const char* raw_name, size_t raw_len) {
        char name[32]{};
        detail::copy_cstr(name, sizeof(name), raw_name, raw_len);
        if (!name[0]) return;
        for (size_t i = 0; i < _service_count; ++i) {
            if (_services[i].ep == ep && _services[i].channel == channel) {
                detail::copy_cstr(_services[i].name, sizeof(_services[i].name), name);
                _services[i].kind = classify_aop_service(name);
                if (_services[i].kind == AopServiceKind::kAls && _als_idx < 0) _als_idx = static_cast<int32_t>(i);
                return;
            }
        }
        if (_service_count >= kAopMaxServices) return;
        AopService& s = _services[_service_count];
        s.ep = ep;
        s.channel = channel;
        detail::copy_cstr(s.name, sizeof(s.name), name);
        s.kind = classify_aop_service(name);
        if (s.kind == AopServiceKind::kAls && _als_idx < 0) _als_idx = static_cast<int32_t>(_service_count);
        ++_service_count;
    }

    void handle_afk_msg(uint8_t ep, uint64_t msg0) {
        RingState* rs = find_ring(ep);
        if (!rs) return;
        const uint16_t type = afk_msg_type(msg0);
        if (type == kAfkMsgGetBuf || type == kAfkMsgInitAck) {
            const uint32_t pages = static_cast<uint32_t>(msg0 & 0xFFFFu);
            const size_t bytes = static_cast<size_t>(pages ? pages : 4u) << 12;
            if (!rs->va && _ring_ops.alloc_ring) {
                uint64_t dva = 0u;
                uint8_t* va = nullptr;
                if (_ring_ops.alloc_ring(_ring_ops.ctx, ep, bytes, &dva, &va) && va && bytes >= 256u) {
                    for (size_t i = 0; i < bytes; ++i) va[i] = 0u;
                    rs->dva = dva;
                    rs->va = va;
                    rs->bytes = bytes;
                    const uint32_t half = static_cast<uint32_t>((bytes - kAfkRbHdrSize) / 2u) & ~63u;
                    rs->tx_off = static_cast<uint32_t>(kAfkRbHdrSize);
                    rs->rx_off = rs->tx_off + half;
                    rs->ring_sz = half;
                    abi::wr_le32(va + 0u, rs->tx_off);
                    abi::wr_le32(va + 4u, rs->rx_off);
                    abi::wr_le32(va + 8u, rs->ring_sz);
                    abi::wr_le32(va + 12u, 0u); // tx_wptr
                    abi::wr_le32(va + 16u, 0u); // tx_rptr
                    abi::wr_le32(va + 20u, 0u); // rx_wptr
                    abi::wr_le32(va + 24u, 0u); // rx_rptr
                    io_barrier();
                    const uint64_t ack_payload = (static_cast<uint64_t>(bytes >> 12) << 36) | (dva & 0x0000000FFFFFFFFFULL);
                    (void)_rtkit->send_msg(ep, afk_pack_msg(kAfkMsgGetBufAck, ack_payload));
                }
            }
            if (!rs->started) {
                (void)_rtkit->send_msg(ep, afk_pack_msg(kAfkMsgStart, 0u));
            }
            return;
        }
        if (type == kAfkMsgStartAck) {
            rs->started = true;
            return;
        }
        if (type == kAfkMsgSend) {
            drain_rx_ring(*rs);
            return;
        }
    }

    bool send_epic(uint8_t ep, const EpicPacketHdr& hdr, const uint8_t* payload, size_t plen) {
        RingState* rs = find_ring(ep);
        if (!rs || !rs->va || rs->ring_sz < kAfkQeHdrSize + kEpicHdrSize + kEpicSubHdrSize + plen) return false;
        const size_t body_len = kEpicHdrSize + kEpicSubHdrSize + plen;
        const uint32_t total = static_cast<uint32_t>((kAfkQeHdrSize + body_len + 63u) & ~size_t{63});
        if (total > rs->ring_sz) return false;

        uint32_t wptr = abi::rd_le32(rs->va + 12u);
        if (wptr + total > rs->ring_sz) wptr = 0u;
        uint8_t* qe = rs->va + rs->tx_off + wptr;
        abi::wr_le32(qe + 0u, kAfkQeMagic);
        abi::wr_le32(qe + 4u, static_cast<uint32_t>(body_len));
        abi::wr_le32(qe + 8u, hdr.channel);
        abi::wr_le32(qe + 12u, hdr.type);
        if (!epic_encode_hdr(qe + kAfkQeHdrSize, body_len, hdr)) return false;
        for (size_t i = 0; i < plen; ++i) qe[kAfkQeHdrSize + kEpicHdrSize + kEpicSubHdrSize + i] = payload[i];

        wptr += total;
        if (wptr >= rs->ring_sz) wptr = 0u;
        io_barrier();
        abi::wr_le32(rs->va + 12u, wptr);
        io_barrier();
        return _rtkit->send_msg(ep, afk_pack_msg(kAfkMsgSend, wptr));
    }

    void drain_rx_ring(RingState& rs) {
        if (!rs.va || rs.ring_sz < kAfkQeHdrSize) return;
        io_barrier();
        const uint32_t wptr = abi::rd_le32(rs.va + 20u);
        uint32_t rptr = abi::rd_le32(rs.va + 24u);
        uint32_t guard = 0u;
        while (rptr != wptr && rptr + kAfkQeHdrSize <= rs.ring_sz && guard++ < 64u) {
            const uint8_t* qe = rs.va + rs.rx_off + rptr;
            const uint32_t magic = abi::rd_le32(qe + 0u);
            const uint32_t blen  = abi::rd_le32(qe + 4u);
            if (magic != kAfkQeMagic || blen < kEpicHdrSize + kEpicSubHdrSize ||
                rptr + kAfkQeHdrSize + blen > rs.ring_sz) {
                rptr = wptr;
                break;
            }
            (void)process_epic_frame(rs.ep, qe + kAfkQeHdrSize, blen);
            const uint32_t step = static_cast<uint32_t>((kAfkQeHdrSize + blen + 63u) & ~size_t{63});
            rptr += step;
            if (rptr >= rs.ring_sz) rptr = 0u;
        }
        abi::wr_le32(rs.va + 24u, rptr);
        io_barrier();
    }

    Rtkit*        _rtkit = nullptr;
    AopRingOps    _ring_ops{};
    RingState     _rings[kMaxRings]{};
    size_t        _ring_count = 0u;
    AopService    _services[kAopMaxServices]{};
    size_t        _service_count = 0u;
    int32_t       _als_idx = -1;
    AopAlsReading _als{};
    uint16_t      _seq = 1u;
    bool          _ready = false;
};

// ============================================================================
// Apple Power Management Processor (PMP): M3/M4/M5 RTKit thermal & power telemetry
// ============================================================================

inline constexpr uint8_t kPmpEpTelemetry = 0x20u;
inline constexpr uint8_t kPmpEpThermal   = 0x21u;

// PMP telemetry request/response opcodes (msg0[7:0]).
inline constexpr uint8_t kPmpCmdInit        = 0x01u;
inline constexpr uint8_t kPmpCmdChannelInfo = 0x02u;
inline constexpr uint8_t kPmpCmdReadThermal = 0x10u; // Thermal zone in millidegrees C
inline constexpr uint8_t kPmpCmdReadPower   = 0x11u; // Cluster/domain power in microwatts
inline constexpr uint8_t kPmpCmdReadEnergy  = 0x12u; // Cumulative energy counter in microjoules
inline constexpr uint8_t kPmpCmdSample      = 0x13u; // Refresh telemetry sample window

inline constexpr uint8_t kPmpStatusOk       = 0x00u;
inline constexpr uint8_t kPmpFlagSp78       = 0x01u; // Thermal payload is signed 8.8 fixed-point C

inline constexpr size_t  kPmpMaxChannels    = 32u;

// Message word packing: op[7:0], tag_or_status[15:8], channel_id[31:16], payload[63:32].
constexpr uint64_t pmp_pack_msg(uint8_t op, uint8_t tag, uint16_t channel_id, uint32_t payload = 0u) {
    return static_cast<uint64_t>(op) |
           (static_cast<uint64_t>(tag) << 8) |
           (static_cast<uint64_t>(channel_id) << 16) |
           (static_cast<uint64_t>(payload) << 32);
}

struct PmpMsg {
    uint8_t  op         = 0u;
    uint8_t  tag        = 0u;
    uint16_t channel_id = 0u;
    uint32_t payload    = 0u;
};

constexpr PmpMsg pmp_unpack_msg(uint64_t raw) {
    PmpMsg m{};
    m.op         = static_cast<uint8_t>(raw & 0xFFu);
    m.tag        = static_cast<uint8_t>((raw >> 8) & 0xFFu);
    m.channel_id = static_cast<uint16_t>((raw >> 16) & 0xFFFFu);
    m.payload    = static_cast<uint32_t>((raw >> 32) & 0xFFFFFFFFu);
    return m;
}

enum class PmpSensorKind : uint8_t {
    kThermal = 0, // millidegrees Celsius (mC)
    kPower   = 1, // microwatts (uW)
    kEnergy  = 2, // microjoules (uJ)
};

enum class PmpDomain : uint8_t {
    kSoc     = 0,
    kECpu    = 1,
    kPCpu    = 2,
    kGpu     = 3,
    kAne     = 4,
    kDram    = 5,
    kPackage = 6,
    kOther   = 7,
};

struct PmpChannel {
    uint16_t      id     = 0u;
    PmpSensorKind kind   = PmpSensorKind::kThermal;
    PmpDomain     domain = PmpDomain::kSoc;
    uint8_t       ep     = kPmpEpTelemetry;
    char          label[24]{};
};

inline const char* pmp_domain_label(PmpDomain domain, PmpSensorKind kind) {
    if (kind == PmpSensorKind::kThermal) {
        switch (domain) {
        case PmpDomain::kSoc:     return "SoC Die";
        case PmpDomain::kECpu:    return "E-Cluster";
        case PmpDomain::kPCpu:    return "P-Cluster";
        case PmpDomain::kGpu:     return "GPU";
        case PmpDomain::kAne:     return "ANE";
        case PmpDomain::kDram:    return "DRAM";
        case PmpDomain::kPackage: return "Package";
        case PmpDomain::kOther:   return "Thermal";
        }
    }
    if (kind == PmpSensorKind::kPower) {
        switch (domain) {
        case PmpDomain::kSoc:     return "SoC Power";
        case PmpDomain::kECpu:    return "E-Cluster Power";
        case PmpDomain::kPCpu:    return "P-Cluster Power";
        case PmpDomain::kGpu:     return "GPU Power";
        case PmpDomain::kAne:     return "ANE Power";
        case PmpDomain::kDram:    return "DRAM Power";
        case PmpDomain::kPackage: return "Package Power";
        case PmpDomain::kOther:   return "Power";
        }
    }
    switch (domain) {
    case PmpDomain::kSoc:     return "SoC Energy";
    case PmpDomain::kECpu:    return "E-Cluster Energy";
    case PmpDomain::kPCpu:    return "P-Cluster Energy";
    case PmpDomain::kGpu:     return "GPU Energy";
    case PmpDomain::kAne:     return "ANE Energy";
    case PmpDomain::kDram:    return "DRAM Energy";
    case PmpDomain::kPackage: return "Package Energy";
    case PmpDomain::kOther:   return "Energy";
    }
    return "PMP";
}

// Decodes a PMP thermal reading into millidegrees Celsius.
constexpr int32_t pmp_decode_temp_mc(uint32_t raw, bool is_sp78 = false) {
    if (is_sp78) {
        const int16_t s = static_cast<int16_t>(raw & 0xFFFFu);
        return (static_cast<int32_t>(s) * 1000) / 256;
    }
    return static_cast<int32_t>(raw);
}

// Apple M3/M4/M5 Power Management Processor telemetry client over RTKit.
class Pmp {
public:
    bool init(Rtkit& rtkit) {
        _rtkit = &rtkit;
        _channel_count = 0u;
        _next_tag = 1u;
        _has_thermal_ep = false;
        _ready = false;

        if (!_rtkit->booted()) return false;
        if (!_rtkit->start_endpoint(kPmpEpTelemetry)) return false;
        if (_rtkit->has_endpoint(kPmpEpThermal)) {
            _has_thermal_ep = _rtkit->start_endpoint(kPmpEpThermal);
        }

        // Query PMP telemetry topology: payload[15:0]=thermal_count, payload[31:16]=power_count.
        PmpMsg resp{};
        if (transact(kPmpEpTelemetry, kPmpCmdInit, 0u, 0u, resp)) {
            const uint32_t n_therm = resp.payload & 0xFFFFu;
            const uint32_t n_pwr   = (resp.payload >> 16) & 0xFFFFu;
            discover_channels(PmpSensorKind::kThermal, n_therm);
            discover_channels(PmpSensorKind::kPower, n_pwr);
        }

        // If INIT did not enumerate channels explicitly, probe standard M3/M4/M5 zones.
        if (_channel_count == 0u) {
            static constexpr PmpDomain kDefaultDomains[] = {
                PmpDomain::kSoc, PmpDomain::kECpu, PmpDomain::kPCpu, PmpDomain::kGpu, PmpDomain::kPackage
            };
            for (uint16_t i = 0; i < 5u; ++i) {
                int32_t mc = 0;
                if (read_thermal_mc(i, mc)) {
                    add_channel(i, PmpSensorKind::kThermal, kDefaultDomains[i],
                                _has_thermal_ep ? kPmpEpThermal : kPmpEpTelemetry);
                }
            }
            for (uint16_t i = 0; i < 5u; ++i) {
                uint64_t uw = 0u;
                if (read_power_uw(i, uw)) {
                    add_channel(i, PmpSensorKind::kPower, kDefaultDomains[i], kPmpEpTelemetry);
                }
            }
        }

        _ready = (_channel_count > 0u);
        return _ready;
    }

    bool ready() const { return _ready; }
    size_t channel_count() const { return _channel_count; }
    const PmpChannel* channel(size_t idx) const { return idx < _channel_count ? &_channels[idx] : nullptr; }

    bool refresh_sample() {
        if (!_rtkit) return false;
        PmpMsg resp{};
        return transact(kPmpEpTelemetry, kPmpCmdSample, 0u, 0u, resp);
    }

    bool read_thermal_mc(uint16_t zone_id, int32_t& out_mc) {
        if (!_rtkit) return false;
        const uint8_t ep = _has_thermal_ep ? kPmpEpThermal : kPmpEpTelemetry;
        PmpMsg resp{};
        if (!transact(ep, kPmpCmdReadThermal, zone_id, 0u, resp)) return false;
        const bool sp78 = (resp.channel_id & kPmpFlagSp78) != 0u;
        out_mc = pmp_decode_temp_mc(resp.payload, sp78);
        return true;
    }

    bool read_power_uw(uint16_t domain_id, uint64_t& out_uw) {
        if (!_rtkit) return false;
        PmpMsg resp{};
        if (!transact(kPmpEpTelemetry, kPmpCmdReadPower, domain_id, 0u, resp)) return false;
        out_uw = static_cast<uint64_t>(resp.payload);
        return true;
    }

    bool read_energy_uj(uint16_t domain_id, uint64_t& out_uj) {
        if (!_rtkit) return false;
        PmpMsg resp{};
        if (!transact(kPmpEpTelemetry, kPmpCmdReadEnergy, domain_id, 0u, resp)) return false;
        out_uj = static_cast<uint64_t>(resp.payload);
        return true;
    }

    bool read_channel(size_t idx, int64_t& out_value) {
        if (!_ready || idx >= _channel_count) return false;
        const PmpChannel& ch = _channels[idx];
        if (ch.kind == PmpSensorKind::kThermal) {
            int32_t mc = 0;
            if (!read_thermal_mc(ch.id, mc)) return false;
            out_value = static_cast<int64_t>(mc);
            return true;
        }
        if (ch.kind == PmpSensorKind::kPower) {
            uint64_t uw = 0u;
            if (!read_power_uw(ch.id, uw)) return false;
            out_value = static_cast<int64_t>(uw);
            return true;
        }
        uint64_t uj = 0u;
        if (!read_energy_uj(ch.id, uj)) return false;
        out_value = static_cast<int64_t>(uj);
        return true;
    }

private:
    void add_channel(uint16_t id, PmpSensorKind kind, PmpDomain domain, uint8_t ep) {
        if (_channel_count >= kPmpMaxChannels) return;
        PmpChannel& ch = _channels[_channel_count++];
        ch.id = id;
        ch.kind = kind;
        ch.domain = domain;
        ch.ep = ep;
        detail::copy_cstr(ch.label, sizeof(ch.label), pmp_domain_label(domain, kind));
    }

    void discover_channels(PmpSensorKind kind, uint32_t count) {
        if (count > kPmpMaxChannels) count = kPmpMaxChannels;
        const uint8_t ep = (kind == PmpSensorKind::kThermal && _has_thermal_ep) ? kPmpEpThermal : kPmpEpTelemetry;
        for (uint32_t i = 0; i < count && _channel_count < kPmpMaxChannels; ++i) {
            PmpMsg info{};
            const uint32_t req = static_cast<uint32_t>(kind);
            PmpDomain dom = static_cast<PmpDomain>(i <= static_cast<uint32_t>(PmpDomain::kOther)
                                                   ? i : static_cast<uint32_t>(PmpDomain::kOther));
            PmpSensorKind actual_kind = kind;
            if (transact(kPmpEpTelemetry, kPmpCmdChannelInfo, static_cast<uint16_t>(i), req, info)) {
                const uint8_t dom_raw = static_cast<uint8_t>(info.payload & 0xFFu);
                const uint8_t knd_raw = static_cast<uint8_t>((info.payload >> 8) & 0xFFu);
                if (dom_raw <= static_cast<uint8_t>(PmpDomain::kOther)) dom = static_cast<PmpDomain>(dom_raw);
                if (knd_raw <= static_cast<uint8_t>(PmpSensorKind::kEnergy)) {
                    actual_kind = static_cast<PmpSensorKind>(knd_raw);
                }
            }
            add_channel(static_cast<uint16_t>(i), actual_kind, dom, ep);
        }
    }

    bool transact(uint8_t ep, uint8_t op, uint16_t channel_id, uint32_t payload, PmpMsg& out) {
        if (!_rtkit) return false;
        const uint8_t tag = _next_tag++;
        if (_next_tag == 0u) _next_tag = 1u;
        if (!_rtkit->send_msg(ep, pmp_pack_msg(op, tag, channel_id, payload))) return false;

        for (uint32_t tries = 0; tries < 200000u; ++tries) {
            uint8_t rx_ep = 0u;
            uint64_t raw = 0u;
            const Rtkit::PollStatus st = _rtkit->poll_once(&rx_ep, &raw);
            if (st == Rtkit::PollStatus::kEmpty) {
                _rtkit->mailbox().wait_step();
                continue;
            }
            if (st != Rtkit::PollStatus::kAppMsg || rx_ep != ep) continue;
            const PmpMsg r = pmp_unpack_msg(raw);
            if (r.op != op) continue;
            if (r.tag != kPmpStatusOk && r.tag != tag) return false;
            out = r;
            return true;
        }
        return false;
    }

    Rtkit*     _rtkit = nullptr;
    PmpChannel _channels[kPmpMaxChannels]{};
    size_t     _channel_count = 0u;
    uint8_t    _next_tag = 1u;
    bool       _has_thermal_ep = false;
    bool       _ready = false;
};

} // namespace apple
