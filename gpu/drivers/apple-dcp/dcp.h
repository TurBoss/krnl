// Apple Silicon Display Coprocessor (DCP) RTKit, AFK/EPIC, and IOMFB protocol definitions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/drm.h"
#include "abi/endian.h"

#ifndef KRNL_HOST_TEST
#include "common/hwio.h"
#include "common/ring_client.h"
#include "core/vec.h"
#endif

namespace fb::apple_dcp {

// Self-contained Apple Silicon Coprocessor (ASC v4) mailbox & RTKit wire helpers.
// Shares canonical ASC v4 MMIO register offsets so DCP stays independent of external headers.
namespace rtkit {

constexpr uint32_t kRegCpuControl = 0x0044u; // ASC CPU control (bit 4: start coprocessor)
constexpr uint32_t kCpuCtrlStart  = 1u << 4;

constexpr uint32_t kRegA2iControl = 0x0110u; // AP -> IOP FIFO control/status
constexpr uint32_t kRegI2aControl = 0x0114u; // IOP -> AP FIFO control/status
constexpr uint32_t kCtrlFull      = 1u << 16;
constexpr uint32_t kCtrlEmpty     = 1u << 17;

constexpr uint32_t kRegA2iSend0   = 0x0800u; // AP -> IOP message word 0 (64-bit)
constexpr uint32_t kRegA2iSend1   = 0x0808u; // AP -> IOP message word 1 (64-bit, commits send)
constexpr uint32_t kRegI2aRecv0   = 0x0830u; // IOP -> AP message word 0 (64-bit)
constexpr uint32_t kRegI2aRecv1   = 0x0838u; // IOP -> AP message word 1 (64-bit, pops FIFO)
constexpr uint32_t kMinMmioBytes  = 0x0840u;

// Standard RTKit system endpoints
constexpr uint8_t kEpMgmt      = 0x00u;
constexpr uint8_t kEpCrashlog  = 0x01u;
constexpr uint8_t kEpSyslog    = 0x02u;
constexpr uint8_t kEpDebug     = 0x03u;
constexpr uint8_t kEpIoreport  = 0x04u;
constexpr uint8_t kEpOslog     = 0x08u;

// DCP application endpoints (AFK/EPIC channels)
constexpr uint8_t kEpSystem    = 0x20u;
constexpr uint8_t kEpTest      = 0x21u;
constexpr uint8_t kEpDcpExpert = 0x22u;
constexpr uint8_t kEpDisp0     = 0x23u;
constexpr uint8_t kEpDptxPhy0  = 0x24u;
constexpr uint8_t kEpDptxPhy1  = 0x25u;
constexpr uint8_t kEpDptxPhy2  = 0x26u;
constexpr uint8_t kEpDptxPhy3  = 0x27u;
constexpr uint8_t kEpDptxPhy4  = 0x28u;
constexpr uint8_t kEpDptxFirst = kEpDptxPhy0;
constexpr uint8_t kEpDptxLast  = kEpDptxPhy4;

// RTKit management message types (msg0 bits [59:52])
constexpr uint8_t kMgmtHello          = 0x01u;
constexpr uint8_t kMgmtHelloAck       = 0x02u;
constexpr uint8_t kMgmtPing           = 0x03u;
constexpr uint8_t kMgmtPingAck        = 0x04u;
constexpr uint8_t kMgmtStartEp        = 0x05u;
constexpr uint8_t kMgmtIopPwrState    = 0x06u;
constexpr uint8_t kMgmtIopPwrStateAck = 0x07u;
constexpr uint8_t kMgmtEpMap          = 0x08u;
constexpr uint8_t kMgmtApPwrState     = 0x0Bu;

// RTKit buffer negotiation message type (on system endpoints)
constexpr uint8_t kBufReq             = 0x01u;

// RTKit power state constants
constexpr uint32_t kPwrOff   = 0x000u;
constexpr uint32_t kPwrSleep = 0x001u;
constexpr uint32_t kPwrIdle  = 0x201u;
constexpr uint32_t kPwrOn    = 0x220u;

// RTKit wire version range supported
constexpr uint16_t kMinVersion = 11u;
constexpr uint16_t kMaxVersion = 12u;

constexpr uint8_t msg_type(uint64_t msg0) {
    return static_cast<uint8_t>((msg0 >> 52) & 0xFFu);
}

constexpr uint64_t make_msg(uint8_t type, uint64_t payload) {
    return (static_cast<uint64_t>(type) << 52) | (payload & 0x000FFFFFFFFFFFFFULL);
}

constexpr uint64_t make_hello_ack(uint16_t min_ver, uint16_t max_ver) {
    return make_msg(kMgmtHelloAck, static_cast<uint64_t>(min_ver) | (static_cast<uint64_t>(max_ver) << 16));
}

constexpr uint64_t make_epmap_ack(uint32_t base_chunk, bool more) {
    return make_msg(kMgmtEpMap, (static_cast<uint64_t>(base_chunk & 0x7u) << 32) | (more ? 0ULL : (1ULL << 51)));
}

constexpr uint64_t make_start_ep(uint8_t ep, bool start = true) {
    return make_msg(kMgmtStartEp, (static_cast<uint64_t>(ep) << 32) | (start ? 1ULL : 0ULL));
}

constexpr uint64_t make_pwr_state(uint8_t msg_id, uint32_t state) {
    return make_msg(msg_id, static_cast<uint64_t>(state & 0xFFFFu));
}

constexpr uint32_t epmap_base(uint64_t msg0) { return static_cast<uint32_t>((msg0 >> 32) & 0x7u); }
constexpr uint32_t epmap_bitmap(uint64_t msg0) { return static_cast<uint32_t>(msg0 & 0xFFFFFFFFu); }
constexpr bool epmap_is_last(uint64_t msg0) { return ((msg0 >> 51) & 1u) != 0u; }

constexpr uint16_t hello_min_ver(uint64_t msg0) { return static_cast<uint16_t>(msg0 & 0xFFFFu); }
constexpr uint16_t hello_max_ver(uint64_t msg0) { return static_cast<uint16_t>((msg0 >> 16) & 0xFFFFu); }

#ifndef KRNL_HOST_TEST
inline uint64_t mmio_le_r64(uintptr_t addr) {
#if __SIZEOF_POINTER__ == 8
    return abi::le64_to_cpu(*reinterpret_cast<volatile uint64_t*>(addr));
#else
    const uint32_t lo = usr::mmio_le_r32(addr);
    const uint32_t hi = usr::mmio_le_r32(addr + 4u);
    return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
#endif
}

inline void mmio_le_w64(uintptr_t addr, uint64_t val) {
#if __SIZEOF_POINTER__ == 8
    *reinterpret_cast<volatile uint64_t*>(addr) = abi::cpu_to_le64(val);
#else
    usr::mmio_le_w32(addr, static_cast<uint32_t>(val & 0xFFFFFFFFu));
    usr::mmio_le_w32(addr + 4u, static_cast<uint32_t>(val >> 32));
#endif
}

// Lightweight ASC v4 MMIO mailbox channel
class AscMailbox {
public:
    void init(uintptr_t va, uint32_t size) {
        _va = (size >= kMinMmioBytes) ? va : 0u;
        _size = size;
    }

    bool valid() const { return _va != 0u; }

    bool can_send() const {
        if (!_va) return false;
        return (usr::mmio_le_r32(_va + kRegA2iControl) & kCtrlFull) == 0u;
    }

    bool has_msg() const {
        if (!_va) return false;
        return (usr::mmio_le_r32(_va + kRegI2aControl) & kCtrlEmpty) == 0u;
    }

    bool send(uint8_t ep, uint64_t msg0) const {
        if (!can_send()) return false;
        usr::io_mb();
        mmio_le_w64(_va + kRegA2iSend0, msg0);
        mmio_le_w64(_va + kRegA2iSend1, static_cast<uint64_t>(ep));
        usr::io_mb();
        return true;
    }

    bool recv(uint8_t& ep, uint64_t& msg0) const {
        if (!has_msg()) return false;
        usr::io_mb();
        msg0 = mmio_le_r64(_va + kRegI2aRecv0);
        const uint64_t msg1 = mmio_le_r64(_va + kRegI2aRecv1);
        ep = static_cast<uint8_t>(msg1 & 0xFFu);
        usr::io_mb();
        return true;
    }

    bool poll_recv(abi::IoRing* ring, uint8_t& ep, uint64_t& msg0, uint32_t timeout_ms) const {
        if (!_va) return false;
        for (uint32_t t = 0; t <= timeout_ms; ++t) {
            if (recv(ep, msg0)) return true;
            if (t < timeout_ms) {
                if (ring) usr::sleep_ms(*ring, 1u);
                else {
                    for (uint32_t s = 0; s < 1000u; ++s) usr::io_mb();
                }
            }
        }
        return false;
    }

private:
    uintptr_t _va = 0u;
    uint32_t _size = 0u;
};
#endif

} // namespace rtkit

// Apple Firmware Kit (AFK) & Endpoint IPC (EPIC) ring-buffer protocol
namespace afk {

// AFK RTKit endpoint message opcodes (msg0 bits [59:52])
constexpr uint8_t kMsgInit        = 0x80u; // AP -> IOP: initialize AFK endpoint
constexpr uint8_t kMsgRecv        = 0x85u; // IOP -> AP: new RX queue entry doorbell
constexpr uint8_t kMsgGetBuf      = 0x89u; // IOP -> AP: request ring buffer allocation
constexpr uint8_t kMsgInitTx      = 0x8Au; // IOP -> AP: describe TX ring (offset, size)
constexpr uint8_t kMsgInitRx      = 0x8Bu; // IOP -> AP: describe RX ring (offset, size)
constexpr uint8_t kMsgInitAck     = 0xA0u; // IOP -> AP: endpoint initialized
constexpr uint8_t kMsgGetBufAck   = 0xA1u; // AP -> IOP: return allocated ring IOVA/PA
constexpr uint8_t kMsgSend        = 0xA2u; // AP -> IOP: new TX queue entry doorbell
constexpr uint8_t kMsgStart       = 0xA3u; // AP -> IOP: start ring transport
constexpr uint8_t kMsgShutdown    = 0xC0u; // AP -> IOP: shut down AFK endpoint
constexpr uint8_t kMsgShutdownAck = 0xC1u; // IOP -> AP: shutdown acknowledged

// Queue Entry (QE) header wire constants
constexpr uint32_t kQeMagic       = 0x30304551u; // 'QE00' in little-endian
constexpr uint32_t kQeHeaderBytes = 16u;
constexpr uint32_t kQeAlign       = 64u;
constexpr uint32_t kRingRptrOff   = 0x00u;
constexpr uint32_t kRingWptrOff   = 0x40u;
constexpr uint32_t kRingDataOff   = 0x80u;
constexpr uint32_t kMinRingBytes  = kRingDataOff + kQeAlign * 4u;

constexpr uint32_t kQeTypeData    = 0x00000001u;
constexpr uint32_t kQeTypeWrap    = 0x00000002u;

// EPIC header wire constants
constexpr uint32_t kEpicHeaderBytes = 16u;
constexpr uint8_t  kEpicVersion2    = 2u;
constexpr uint8_t  kEpicVersion4    = 4u;

constexpr uint8_t kEpicCatReport    = 0x00u;
constexpr uint8_t kEpicCatNotify    = 0x10u;
constexpr uint8_t kEpicCatReply     = 0x20u;
constexpr uint8_t kEpicCatCommand   = 0x30u;

constexpr uint16_t kEpicTypeNotify   = 0x0000u;
constexpr uint16_t kEpicTypeCommand  = 0x0003u;
constexpr uint16_t kEpicTypeReply    = 0x0004u;
constexpr uint16_t kEpicTypeAnnounce = 0x0008u;

constexpr uint16_t kEpicSubInit       = 0x0020u;
constexpr uint16_t kEpicSubStdService = 0x0030u;
constexpr uint16_t kEpicSubCall       = 0x0040u;
constexpr uint16_t kEpicSubReply      = 0x0041u;

constexpr uint32_t align_up(uint32_t v, uint32_t a) {
    return (v + (a - 1u)) & ~(a - 1u);
}

inline void ring_barrier() {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

// Host-order view of an AFK Queue Entry header (encoded LE on wire)
struct QeHeader {
    uint32_t magic = kQeMagic;
    uint32_t size = 0u;
    uint32_t channel = 0u;
    uint32_t type = kQeTypeData;
};

// Host-order view of an EPIC packet header (encoded LE on wire)
struct EpicHeader {
    uint8_t  version = kEpicVersion2;
    uint8_t  category = kEpicCatCommand;
    uint16_t seq = 0u;
    uint16_t type = kEpicTypeCommand;
    uint16_t sub_type = kEpicSubCall;
    uint32_t length = 0u;
    uint32_t flags = 0u;
};

inline void encode_qe_header(uint8_t dst[kQeHeaderBytes], const QeHeader& h) {
    abi::wr_le32(dst + 0u, h.magic);
    abi::wr_le32(dst + 4u, h.size);
    abi::wr_le32(dst + 8u, h.channel);
    abi::wr_le32(dst + 12u, h.type);
}

inline bool decode_qe_header(const uint8_t src[kQeHeaderBytes], QeHeader& h) {
    h.magic   = abi::rd_le32(src + 0u);
    h.size    = abi::rd_le32(src + 4u);
    h.channel = abi::rd_le32(src + 8u);
    h.type    = abi::rd_le32(src + 12u);
    return h.magic == kQeMagic;
}

inline void encode_epic_header(uint8_t dst[kEpicHeaderBytes], const EpicHeader& h) {
    dst[0] = h.version;
    dst[1] = h.category;
    abi::wr_le16(dst + 2u, h.seq);
    abi::wr_le16(dst + 4u, h.type);
    abi::wr_le16(dst + 6u, h.sub_type);
    abi::wr_le32(dst + 8u, h.length);
    abi::wr_le32(dst + 12u, h.flags);
}

inline bool decode_epic_header(const uint8_t src[kEpicHeaderBytes], EpicHeader& h) {
    h.version  = src[0];
    h.category = src[1];
    h.seq      = abi::rd_le16(src + 2u);
    h.type     = abi::rd_le16(src + 4u);
    h.sub_type = abi::rd_le16(src + 6u);
    h.length   = abi::rd_le32(src + 8u);
    h.flags    = abi::rd_le32(src + 12u);
    return h.version == kEpicVersion2 || h.version == kEpicVersion4;
}

// AFK lockless single-producer/single-consumer ring buffer over shared DMA memory.
// All ring metadata and headers are encoded explicitly in little-endian.
class RingBuffer {
public:
    bool init(uint8_t* base, uint32_t total_bytes, bool reset_ptrs = true) {
        if (!base || total_bytes < kMinRingBytes) return false;
        const uint32_t data_bytes = (total_bytes - kRingDataOff) & ~(kQeAlign - 1u);
        if (data_bytes < kQeAlign * 4u) return false;
        _base = base;
        _data_bytes = data_bytes;
        if (reset_ptrs) {
            __builtin_memset(_base, 0, kRingDataOff);
            write_rptr(0u);
            write_wptr(0u);
        }
        return true;
    }

    bool valid() const { return _base != nullptr && _data_bytes >= kQeAlign * 4u; }
    uint32_t capacity() const { return _data_bytes; }

    uint32_t read_rptr() const { return _base ? abi::rd_le32(_base + kRingRptrOff) : 0u; }
    uint32_t read_wptr() const { return _base ? abi::rd_le32(_base + kRingWptrOff) : 0u; }

    void write_rptr(uint32_t v) const {
        if (!_base) return;
        ring_barrier();
        abi::wr_le32(_base + kRingRptrOff, v);
        ring_barrier();
    }

    void write_wptr(uint32_t v) const {
        if (!_base) return;
        ring_barrier();
        abi::wr_le32(_base + kRingWptrOff, v);
        ring_barrier();
    }

    bool empty() const { return !valid() || read_rptr() == read_wptr(); }

    uint32_t used_bytes() const {
        if (!valid()) return 0u;
        const uint32_t r = read_rptr(), w = read_wptr();
        return (w >= r) ? (w - r) : (_data_bytes - r + w);
    }

    uint32_t free_bytes() const {
        if (!valid()) return 0u;
        const uint32_t used = used_bytes();
        return (used + kQeAlign < _data_bytes) ? (_data_bytes - used - kQeAlign) : 0u;
    }

    // Push one QE (header + payload) into the ring, inserting a wrap sentinel if needed.
    bool push(uint32_t channel, uint32_t type, const uint8_t* payload, uint32_t len) {
        if (!valid() || (len > 0u && !payload)) return false;
        const uint32_t entry_bytes = align_up(kQeHeaderBytes + len, kQeAlign);
        if (entry_bytes >= _data_bytes - kQeAlign) return false;

        uint32_t r = read_rptr(), w = read_wptr();
        if (r >= _data_bytes || w >= _data_bytes) return false;

        // If the entry does not fit before the end of the ring, emit a wrap sentinel.
        if (w + entry_bytes > _data_bytes) {
            const uint32_t tail = _data_bytes - w;
            // Ensure wrapping does not overwrite unread data at offset 0.
            if (r == 0u || (w < r)) return false;
            if (tail >= kQeHeaderBytes) {
                QeHeader wrap{};
                wrap.magic = kQeMagic;
                wrap.size = tail - kQeHeaderBytes;
                wrap.channel = 0u;
                wrap.type = kQeTypeWrap;
                encode_qe_header(_base + kRingDataOff + w, wrap);
            }
            w = 0u;
        }

        // Verify space between w and r (keeping one kQeAlign guard slot so full != empty).
        const uint32_t avail = (w < r) ? (r - w) : (_data_bytes - w + r);
        if (entry_bytes + kQeAlign > avail) return false;

        uint8_t* slot = _base + kRingDataOff + w;
        QeHeader hdr{};
        hdr.magic = kQeMagic;
        hdr.size = len;
        hdr.channel = channel;
        hdr.type = type;
        encode_qe_header(slot, hdr);
        if (len > 0u) __builtin_memcpy(slot + kQeHeaderBytes, payload, len);
        if (entry_bytes > kQeHeaderBytes + len) {
            __builtin_memset(slot + kQeHeaderBytes + len, 0, entry_bytes - (kQeHeaderBytes + len));
        }

        uint32_t next_w = w + entry_bytes;
        if (next_w >= _data_bytes) next_w = 0u;
        write_wptr(next_w);
        return true;
    }

    // Pop the next data QE from the ring (automatically skipping wrap sentinels).
    bool pop(QeHeader& out_hdr, uint8_t* out_payload, uint32_t cap, uint32_t& out_len) {
        if (!valid()) return false;
        uint32_t r = read_rptr();
        const uint32_t w = read_wptr();
        if (r >= _data_bytes || w >= _data_bytes || r == w) return false;

        for (uint32_t tries = 0; tries < 2u; ++tries) {
            if (r == w) return false;
            if (_data_bytes - r < kQeHeaderBytes) {
                r = 0u;
                write_rptr(r);
                continue;
            }
            const uint8_t* slot = _base + kRingDataOff + r;
            QeHeader hdr{};
            if (!decode_qe_header(slot, hdr)) return false;
            if (hdr.type == kQeTypeWrap) {
                r = 0u;
                write_rptr(r);
                continue;
            }
            const uint32_t entry_bytes = align_up(kQeHeaderBytes + hdr.size, kQeAlign);
            if (r + entry_bytes > _data_bytes) return false;
            if (hdr.size > cap) return false;

            out_hdr = hdr;
            out_len = hdr.size;
            if (hdr.size > 0u && out_payload) {
                __builtin_memcpy(out_payload, slot + kQeHeaderBytes, hdr.size);
            }
            uint32_t next_r = r + entry_bytes;
            if (next_r >= _data_bytes) next_r = 0u;
            write_rptr(next_r);
            return true;
        }
        return false;
    }

private:
    uint8_t* _base = nullptr;
    uint32_t _data_bytes = 0u;
};

} // namespace afk

// DCP display surface & IOMFB RPC definitions
enum class PixelFormat : uint32_t {
    kXrgb8888    = 0x42475241u, // 'BGRA' little-endian 32-bit XRGB8888
    kAbgr8888    = 0x52474241u, // 'RGBA' little-endian 32-bit ABGR8888
    kArgb2101010 = 0x77333072u, // 'w30r' 10-bit per channel ARGB2101010
};

constexpr PixelFormat format_from_abi(abi::Fmt2d fmt) {
    if (fmt == abi::Fmt2d::kXbgr8888) return PixelFormat::kAbgr8888;
    return PixelFormat::kXrgb8888;
}

// DCP IOMFB display service RPC opcodes (sent inside EPIC call payload)
enum class RpcOp : uint32_t {
    kServiceOpen     = 0x0001u,
    kPowerSet        = 0x0010u,
    kBlankSet        = 0x0011u,
    kBrightnessSet   = 0x0012u,
    kBrightnessGet   = 0x0013u,
    kModeQuery       = 0x0020u,
    kModeSet         = 0x0021u,
    kSwapStart       = 0x0030u,
    kSwapSetLayer    = 0x0031u,
    kSwapEnd         = 0x0032u,
};

struct Rect {
    int32_t  x = 0, y = 0;
    uint32_t w = 0u, h = 0u;
};

struct LayerConfig {
    uint64_t    addr = 0u;   // Physical / IOVA scanout base address
    uint32_t    stride = 0u; // Bytes per scanline
    uint32_t    width = 0u, height = 0u;
    PixelFormat fmt = PixelFormat::kXrgb8888;
    Rect        src{};
    Rect        dst{};
    uint32_t    layer_id = 0u;
    uint8_t     transform = 0u;
    bool        opaque = true;
};

struct DisplayMode {
    uint32_t width = 0u, height = 0u;
    uint32_t refresh_hz = 60u, clock_khz = 0u;
    uint32_t color_bits = 8u;
    bool     preferred = false;
};

enum class SessionState : uint8_t {
    kDisconnected = 0,
    kRtkitHello,
    kRtkitReady,
    kAfkInit,
    kServiceOpen,
    kActive,
    kFallbackBootFb,
};

constexpr const char* state_name(SessionState st) {
    switch (st) {
    case SessionState::kDisconnected:   return "disconnected";
    case SessionState::kRtkitHello:     return "rtkit-hello";
    case SessionState::kRtkitReady:     return "rtkit-ready";
    case SessionState::kAfkInit:        return "afk-init";
    case SessionState::kServiceOpen:    return "service-open";
    case SessionState::kActive:         return "active";
    case SessionState::kFallbackBootFb: return "boot-fb-fallback";
    }
    return "unknown";
}

// DCP AFK/EPIC session state machine (fully host-testable over in-memory TX/RX rings)
class DcpSession {
public:
    static constexpr uint32_t kMaxModes = 16u;
    static constexpr uint32_t kMaxBrightness = 1000u;

    void reset() {
        _state = SessionState::kDisconnected;
        _ep_bitmap = 0u;
        _rtkit_ver = 0u;
        _disp_channel = 1u;
        _seq = 1u;
        _swap_id = 0u;
        _swap_count = 0u;
        _powered = true;
        _blanked = false;
        _brightness = kMaxBrightness;
        _mode_count = 0u;
    }

    bool bind_rings(uint8_t* tx_buf, uint32_t tx_bytes, uint8_t* rx_buf, uint32_t rx_bytes,
                    bool reset_ptrs = true) {
        return _tx.init(tx_buf, tx_bytes, reset_ptrs) && _rx.init(rx_buf, rx_bytes, reset_ptrs);
    }

    afk::RingBuffer& tx_ring() { return _tx; }
    afk::RingBuffer& rx_ring() { return _rx; }

    SessionState state() const { return _state; }
    void set_state(SessionState st) { _state = st; }
    bool active() const { return _state == SessionState::kActive; }
    uint64_t endpoint_bitmap() const { return _ep_bitmap; }
    void record_epmap(uint32_t base_chunk, uint32_t mask) {
        if (base_chunk < 2u) _ep_bitmap |= (static_cast<uint64_t>(mask) << (base_chunk * 32u));
    }
    bool has_endpoint(uint8_t ep) const { return ep < 64u && ((_ep_bitmap >> ep) & 1u) != 0u; }
    uint16_t rtkit_version() const { return _rtkit_ver; }
    void set_rtkit_version(uint16_t v) { _rtkit_ver = v; }
    uint32_t disp_channel() const { return _disp_channel; }
    uint32_t swap_count() const { return _swap_count; }
    bool powered() const { return _powered; }
    bool blanked() const { return _blanked; }
    uint32_t brightness() const { return _brightness; }
    uint32_t mode_count() const { return _mode_count; }
    const DisplayMode& mode(uint32_t i) const { return _modes[i]; }

    void add_mode(const DisplayMode& m) {
        if (_mode_count < kMaxModes) _modes[_mode_count++] = m;
    }

    // Build and enqueue an EPIC RPC command on the TX ring.
    bool send_epic_rpc(RpcOp op, const uint8_t* body, uint32_t body_len, uint16_t* out_seq = nullptr) {
        if (!_tx.valid() || body_len > 256u) return false;
        uint8_t pkt[afk::kEpicHeaderBytes + 4u + 256u]{};
        const uint16_t seq = _seq++;
        afk::EpicHeader eh{};
        eh.version = afk::kEpicVersion2;
        eh.category = afk::kEpicCatCommand;
        eh.seq = seq;
        eh.type = afk::kEpicTypeCommand;
        eh.sub_type = afk::kEpicSubCall;
        eh.length = 4u + body_len;
        eh.flags = 0u;
        afk::encode_epic_header(pkt, eh);
        abi::wr_le32(pkt + afk::kEpicHeaderBytes, static_cast<uint32_t>(op));
        if (body_len > 0u && body) __builtin_memcpy(pkt + afk::kEpicHeaderBytes + 4u, body, body_len);
        if (out_seq) *out_seq = seq;
        return _tx.push(_disp_channel, afk::kQeTypeData, pkt, afk::kEpicHeaderBytes + 4u + body_len);
    }

    // Process one incoming EPIC message from the RX ring (service announce or RPC reply).
    bool process_rx_packet(uint16_t* out_reply_seq = nullptr, uint32_t* out_status = nullptr) {
        uint8_t buf[320]{};
        afk::QeHeader qh{};
        uint32_t len = 0u;
        if (!_rx.pop(qh, buf, sizeof(buf), len)) return false;
        if (len < afk::kEpicHeaderBytes) return false;

        afk::EpicHeader eh{};
        if (!afk::decode_epic_header(buf, eh)) return false;

        if (eh.type == afk::kEpicTypeAnnounce) {
            // Check for disp0-service / IOMFB announcement payload.
            const uint32_t pay_len = len - afk::kEpicHeaderBytes;
            const char* name = reinterpret_cast<const char*>(buf + afk::kEpicHeaderBytes);
            if (pay_len >= 5u &&
                ((__builtin_memcmp(name, "disp0", 5) == 0) || (__builtin_memcmp(name, "IOMFB", 5) == 0))) {
                _disp_channel = qh.channel ? qh.channel : 1u;
                _state = SessionState::kServiceOpen;
            }
            return true;
        }

        if (eh.type == afk::kEpicTypeReply) {
            if (out_reply_seq) *out_reply_seq = eh.seq;
            if (out_status) {
                *out_status = (len >= afk::kEpicHeaderBytes + 4u) ? abi::rd_le32(buf + afk::kEpicHeaderBytes) : 0u;
            }
            return true;
        }
        return true;
    }

    // Announce/open IOMFB display service over EPIC.
    bool open_disp_service() {
        static constexpr char kSvc[] = "disp0-service";
        const uint8_t* raw = reinterpret_cast<const uint8_t*>(kSvc);
        return send_epic_rpc(RpcOp::kServiceOpen, raw, sizeof(kSvc));
    }

    // Begin an atomic frame swap; returns the assigned swap ID.
    bool swap_start(uint32_t& out_swap_id) {
        const uint32_t sid = ++_swap_id;
        uint8_t body[4]{};
        abi::wr_le32(body, sid);
        if (!send_epic_rpc(RpcOp::kSwapStart, body, sizeof(body))) return false;
        out_swap_id = sid;
        return true;
    }

    // Bind scanout layer geometry, pixel format, and PA/IOVA for an active swap.
    bool swap_set_layer(uint32_t swap_id, const LayerConfig& cfg) {
        if (!cfg.addr || !cfg.width || !cfg.height || !cfg.stride) return false;
        uint8_t body[64]{};
        abi::wr_le32(body + 0u, swap_id);
        abi::wr_le32(body + 4u, cfg.layer_id);
        abi::wr_le64(body + 8u, cfg.addr);
        abi::wr_le32(body + 16u, cfg.stride);
        abi::wr_le32(body + 20u, cfg.width);
        abi::wr_le32(body + 24u, cfg.height);
        abi::wr_le32(body + 28u, static_cast<uint32_t>(cfg.fmt));
        abi::wr_le32(body + 32u, static_cast<uint32_t>(cfg.src.x));
        abi::wr_le32(body + 36u, static_cast<uint32_t>(cfg.src.y));
        abi::wr_le32(body + 40u, cfg.src.w ? cfg.src.w : cfg.width);
        abi::wr_le32(body + 44u, cfg.src.h ? cfg.src.h : cfg.height);
        abi::wr_le32(body + 48u, static_cast<uint32_t>(cfg.dst.x));
        abi::wr_le32(body + 52u, static_cast<uint32_t>(cfg.dst.y));
        abi::wr_le32(body + 56u, cfg.dst.w ? cfg.dst.w : cfg.width);
        abi::wr_le32(body + 60u, cfg.dst.h ? cfg.dst.h : cfg.height);
        return send_epic_rpc(RpcOp::kSwapSetLayer, body, sizeof(body));
    }

    // Commit an active swap to display scanout.
    bool swap_end(uint32_t swap_id, bool vsync) {
        uint8_t body[8]{};
        abi::wr_le32(body + 0u, swap_id);
        abi::wr_le32(body + 4u, vsync ? 1u : 0u);
        if (!send_epic_rpc(RpcOp::kSwapEnd, body, sizeof(body))) return false;
        ++_swap_count;
        return true;
    }

    bool set_power(bool on) {
        _powered = on;
        if (!active()) return true;
        uint8_t body[4]{};
        abi::wr_le32(body, on ? 1u : 0u);
        return send_epic_rpc(RpcOp::kPowerSet, body, sizeof(body));
    }

    bool set_blank(bool blank) {
        _blanked = blank;
        if (!active()) return true;
        uint8_t body[4]{};
        abi::wr_le32(body, blank ? 1u : 0u);
        return send_epic_rpc(RpcOp::kBlankSet, body, sizeof(body));
    }

    bool set_brightness(uint32_t level) {
        if (level > kMaxBrightness) level = kMaxBrightness;
        _brightness = level;
        if (!active()) return true;
        uint8_t body[4]{};
        abi::wr_le32(body, level);
        return send_epic_rpc(RpcOp::kBrightnessSet, body, sizeof(body));
    }

    bool request_modes() {
        if (!active()) return false;
        return send_epic_rpc(RpcOp::kModeQuery, nullptr, 0u);
    }

private:
    afk::RingBuffer _tx{};
    afk::RingBuffer _rx{};
    SessionState _state = SessionState::kDisconnected;
    uint64_t _ep_bitmap = 0u;
    uint16_t _rtkit_ver = 0u;
    uint32_t _disp_channel = 1u;
    uint16_t _seq = 1u;
    uint32_t _swap_id = 0u, _swap_count = 0u;
    bool _powered = true, _blanked = false;
    uint32_t _brightness = kMaxBrightness;
    DisplayMode _modes[kMaxModes]{};
    uint32_t _mode_count = 0u;
};

} // namespace fb::apple_dcp
