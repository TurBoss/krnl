// Apple Silicon Display Coprocessor (DCP / DCPext) RTKit, AFK/EPIC, DP-AV, and IOMFB definitions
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

// Self-contained Apple Silicon Coprocessor (ASC v4 / M3 v2) mailbox & RTKit wire helpers.
// Shares canonical ASC v4 & M3 compact mailbox MMIO register offsets so DCP stays self-contained.
namespace rtkit {

constexpr uint32_t kRegCpuControl = 0x0044u; // ASC CPU control (bit 4: start coprocessor)
constexpr uint32_t kCpuCtrlStart  = 1u << 4;

// ASC v4 mailbox register offsets (M1/M2: apple,asc-mailbox-v4)
constexpr uint32_t kRegA2iControl = 0x0110u; // AP -> IOP FIFO control/status
constexpr uint32_t kRegI2aControl = 0x0114u; // IOP -> AP FIFO control/status
constexpr uint32_t kCtrlFull      = 1u << 16;
constexpr uint32_t kCtrlEmpty     = 1u << 17;

constexpr uint32_t kRegA2iSend0   = 0x0800u; // AP -> IOP message word 0 (64-bit)
constexpr uint32_t kRegA2iSend1   = 0x0808u; // AP -> IOP message word 1 (64-bit, commits send)
constexpr uint32_t kRegI2aRecv0   = 0x0830u; // IOP -> AP message word 0 (64-bit)
constexpr uint32_t kRegI2aRecv1   = 0x0838u; // IOP -> AP message word 1 (64-bit, pops FIFO)
constexpr uint32_t kMinMmioBytes  = 0x0840u;

// M3+ compact mailbox register offsets (M3/M4/M5: apple,m3-mailbox-v2)
constexpr uint32_t kRegM3A2iControl = 0x0050u; // M3+ compact AP -> IOP FIFO control/status
constexpr uint32_t kRegM3I2aControl = 0x0054u; // M3+ compact IOP -> AP FIFO control/status
constexpr uint32_t kRegM3A2iSend0   = 0x0060u; // M3+ compact AP -> IOP message word 0 (64-bit)
constexpr uint32_t kRegM3A2iSend1   = 0x0068u; // M3+ compact AP -> IOP message word 1 (64-bit, commits send)
constexpr uint32_t kRegM3I2aRecv0   = 0x0070u; // M3+ compact IOP -> AP message word 0 (64-bit)
constexpr uint32_t kRegM3I2aRecv1   = 0x0078u; // M3+ compact IOP -> AP message word 1 (64-bit, pops FIFO)
constexpr uint32_t kM3MinMmioBytes  = 0x0080u;

enum class MboxKind : uint8_t {
    kAscV4 = 0, // apple,asc-mailbox-v4 (M1/M2)
    kM3V2  = 1, // apple,m3-mailbox-v2 (M3/M4/M5 compact)
};

constexpr uint32_t min_mmio_bytes(MboxKind kind) {
    return kind == MboxKind::kM3V2 ? kM3MinMmioBytes : kMinMmioBytes;
}

constexpr const char* mbox_kind_name(MboxKind kind) {
    return kind == MboxKind::kM3V2 ? "m3-v2" : "asc-v4";
}

inline bool str_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a++ != *b++) return false;
    }
    return *a == '\0' && *b == '\0';
}

inline MboxKind mbox_kind_from_compat(const char* compat) {
    return str_eq(compat, "apple,m3-mailbox-v2") ? MboxKind::kM3V2 : MboxKind::kAscV4;
}

// Standard RTKit system endpoints
constexpr uint8_t kEpMgmt      = 0x00u;
constexpr uint8_t kEpCrashlog  = 0x01u;
constexpr uint8_t kEpSyslog    = 0x02u;
constexpr uint8_t kEpDebug     = 0x03u;
constexpr uint8_t kEpIoreport  = 0x04u;
constexpr uint8_t kEpOslog     = 0x08u;

// DCP / DCPext application endpoints (AFK/EPIC channels)
constexpr uint8_t kEpSystem    = 0x20u;
constexpr uint8_t kEpTest      = 0x21u;
constexpr uint8_t kEpDcpExpert = 0x22u;
constexpr uint8_t kEpDisp0     = 0x23u;
constexpr uint8_t kEpDispExt   = 0x23u; // DCPext primary external display pipe endpoint
constexpr uint8_t kEpDptxPhy0  = 0x24u;
constexpr uint8_t kEpDptxPhy1  = 0x25u;
constexpr uint8_t kEpDptxPhy2  = 0x26u;
constexpr uint8_t kEpDptxPhy3  = 0x27u;
constexpr uint8_t kEpDptxPhy4  = 0x28u;
constexpr uint8_t kEpDptxFirst = kEpDptxPhy0;
constexpr uint8_t kEpDptxLast  = kEpDptxPhy4;
constexpr uint8_t kEpDpAv      = 0x29u; // DCPext DP-AV hotplug / EDID / link control endpoint
constexpr uint8_t kEpDpAvAudio = 0x2Au; // DCPext DP-AV audio stream endpoint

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

// Lightweight ASC v4 / M3 v2 MMIO mailbox channel
class AscMailbox {
public:
    void init(uintptr_t va, uint32_t size, MboxKind kind = MboxKind::kAscV4) {
        _kind = kind;
        const uint32_t need = min_mmio_bytes(kind);
        _va = (size >= need) ? va : 0u;
        _size = size;
        if (kind == MboxKind::kM3V2) {
            _reg_a2i_ctrl  = kRegM3A2iControl;
            _reg_i2a_ctrl  = kRegM3I2aControl;
            _reg_a2i_send0 = kRegM3A2iSend0;
            _reg_a2i_send1 = kRegM3A2iSend1;
            _reg_i2a_recv0 = kRegM3I2aRecv0;
            _reg_i2a_recv1 = kRegM3I2aRecv1;
        } else {
            _reg_a2i_ctrl  = kRegA2iControl;
            _reg_i2a_ctrl  = kRegI2aControl;
            _reg_a2i_send0 = kRegA2iSend0;
            _reg_a2i_send1 = kRegA2iSend1;
            _reg_i2a_recv0 = kRegI2aRecv0;
            _reg_i2a_recv1 = kRegI2aRecv1;
        }
    }

    bool valid() const { return _va != 0u; }
    MboxKind kind() const { return _kind; }

    bool can_send() const {
        if (!_va) return false;
        return (usr::mmio_le_r32(_va + _reg_a2i_ctrl) & kCtrlFull) == 0u;
    }

    bool has_msg() const {
        if (!_va) return false;
        return (usr::mmio_le_r32(_va + _reg_i2a_ctrl) & kCtrlEmpty) == 0u;
    }

    bool send(uint8_t ep, uint64_t msg0) const {
        if (!can_send()) return false;
        usr::io_mb();
        mmio_le_w64(_va + _reg_a2i_send0, msg0);
        mmio_le_w64(_va + _reg_a2i_send1, static_cast<uint64_t>(ep));
        usr::io_mb();
        return true;
    }

    bool recv(uint8_t& ep, uint64_t& msg0) const {
        if (!has_msg()) return false;
        usr::io_mb();
        msg0 = mmio_le_r64(_va + _reg_i2a_recv0);
        const uint64_t msg1 = mmio_le_r64(_va + _reg_i2a_recv1);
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
    MboxKind _kind = MboxKind::kAscV4;
    uint32_t _reg_a2i_ctrl  = kRegA2iControl;
    uint32_t _reg_i2a_ctrl  = kRegI2aControl;
    uint32_t _reg_a2i_send0 = kRegA2iSend0;
    uint32_t _reg_a2i_send1 = kRegA2iSend1;
    uint32_t _reg_i2a_recv0 = kRegI2aRecv0;
    uint32_t _reg_i2a_recv1 = kRegI2aRecv1;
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

// DCP / DCPext IOMFB & DP-AV display service RPC opcodes (sent inside EPIC call payload)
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
    // DCPext DP-AV external connector / hotplug / EDID negotiation opcodes
    kDpAvOpen        = 0x0040u,
    kDpAvHotplugGet  = 0x0041u,
    kDpAvEdidRead    = 0x0042u,
    kDpAvLinkStatus  = 0x0043u,
};

// DCPext asynchronous EPIC notification opcodes (sent inside kEpicTypeNotify payloads)
constexpr uint32_t kNotifyHotplug   = 0x0100u; // [0..3]=op [4..7]=connected [8..11]=kind [12..15]=lanes [16..19]=rate_khz
constexpr uint32_t kNotifyEdidBlock = 0x0101u; // [0..3]=op [4..7]=block_idx [8..135]=128-byte EDID block
constexpr uint32_t kNotifyModeEntry = 0x0102u; // [0..3]=op [4..7]=w [8..11]=h [12..15]=hz [16..19]=clk_khz [20..23]=flags

enum class ConnectorKind : uint8_t {
    kInternalEdp = 0, // Built-in eDP / MIPI panel (internal DCP)
    kDisplayPort = 1, // External DisplayPort over USB-C / Type-C (DCPext)
    kHdmi        = 2, // External HDMI output (DCPext)
    kUsb4Tunnel  = 3, // External DisplayPort tunneled over USB4 / Thunderbolt (DCPext)
};

constexpr const char* connector_name(ConnectorKind kind) {
    switch (kind) {
    case ConnectorKind::kInternalEdp: return "edp-internal";
    case ConnectorKind::kDisplayPort: return "dp-ext";
    case ConnectorKind::kHdmi:        return "hdmi-ext";
    case ConnectorKind::kUsb4Tunnel:  return "usb4-dp";
    }
    return "unknown";
}

enum class HotplugState : uint8_t {
    kDisconnected = 0,
    kConnected    = 1,
    kUnknown      = 2,
};

constexpr const char* hotplug_name(HotplugState hpd) {
    switch (hpd) {
    case HotplugState::kDisconnected: return "disconnected";
    case HotplugState::kConnected:    return "connected";
    case HotplugState::kUnknown:      return "unknown";
    }
    return "unknown";
}

// External DisplayPort / HDMI / USB4 connector & link status (negotiated via dcp-dp-av / dispext)
struct ExternalConnector {
    ConnectorKind kind = ConnectorKind::kInternalEdp;
    HotplugState  hotplug = HotplugState::kUnknown;
    uint8_t       lane_count = 0u;
    uint32_t      link_rate_khz = 0u;
    uint32_t      hotplug_events = 0u;
    bool          audio_ready = false;
    bool          edid_valid = false;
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

// DCP / DCPext AFK/EPIC session state machine (fully host-testable over in-memory TX/RX rings)
class DcpSession {
public:
    static constexpr uint32_t kMaxModes = 16u;
    static constexpr uint32_t kMaxBrightness = 1000u;
    static constexpr uint32_t kEdidBlockBytes = 128u;
    static constexpr uint32_t kMaxEdidBlocks = 2u;
    static constexpr uint32_t kMaxEdidBytes = kEdidBlockBytes * kMaxEdidBlocks;

    void reset(bool is_external = false) {
        _state = SessionState::kDisconnected;
        _ep_bitmap = 0u;
        _rtkit_ver = 0u;
        _disp_channel = 1u;
        _dpav_channel = 0u;
        _seq = 1u;
        _swap_id = 0u;
        _swap_count = 0u;
        _powered = true;
        _blanked = false;
        _is_external = is_external;
        _brightness = kMaxBrightness;
        _mode_count = 0u;
        _edid_len = 0u;
        _connector = ExternalConnector{};
        _connector.kind = is_external ? ConnectorKind::kDisplayPort : ConnectorKind::kInternalEdp;
        _connector.hotplug = is_external ? HotplugState::kUnknown : HotplugState::kConnected;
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
    bool is_external() const { return _is_external; }
    void set_external(bool ext) {
        _is_external = ext;
        if (ext && _connector.kind == ConnectorKind::kInternalEdp) {
            _connector.kind = ConnectorKind::kDisplayPort;
        } else if (!ext) {
            _connector.kind = ConnectorKind::kInternalEdp;
        }
    }
    uint64_t endpoint_bitmap() const { return _ep_bitmap; }
    void record_epmap(uint32_t base_chunk, uint32_t mask) {
        if (base_chunk < 2u) _ep_bitmap |= (static_cast<uint64_t>(mask) << (base_chunk * 32u));
    }
    bool has_endpoint(uint8_t ep) const { return ep < 64u && ((_ep_bitmap >> ep) & 1u) != 0u; }
    uint16_t rtkit_version() const { return _rtkit_ver; }
    void set_rtkit_version(uint16_t v) { _rtkit_ver = v; }
    uint32_t disp_channel() const { return _disp_channel; }
    uint32_t dpav_channel() const { return _dpav_channel; }
    uint32_t swap_count() const { return _swap_count; }
    bool powered() const { return _powered; }
    bool blanked() const { return _blanked; }
    uint32_t brightness() const { return _brightness; }
    uint32_t mode_count() const { return _mode_count; }
    const DisplayMode& mode(uint32_t i) const { return _modes[i]; }
    const ExternalConnector& connector() const { return _connector; }
    HotplugState hotplug_state() const { return _connector.hotplug; }
    bool hotplug_connected() const { return _connector.hotplug == HotplugState::kConnected; }
    const uint8_t* edid_data() const { return _edid_len ? _edid : nullptr; }
    uint32_t edid_len() const { return _edid_len; }
    bool has_edid() const { return _connector.edid_valid && _edid_len >= kEdidBlockBytes; }

    void add_mode(const DisplayMode& m) {
        if (!m.width || !m.height) return;
        for (uint32_t i = 0u; i < _mode_count; ++i) {
            if (_modes[i].width == m.width && _modes[i].height == m.height &&
                _modes[i].refresh_hz == m.refresh_hz) {
                if (m.preferred) _modes[i].preferred = true;
                if (m.clock_khz && !_modes[i].clock_khz) _modes[i].clock_khz = m.clock_khz;
                return;
            }
        }
        if (_mode_count < kMaxModes) _modes[_mode_count++] = m;
    }

    void update_hotplug(bool connected, ConnectorKind kind, uint8_t lanes = 0u, uint32_t link_rate_khz = 0u) {
        const HotplugState next = connected ? HotplugState::kConnected : HotplugState::kDisconnected;
        if (_connector.hotplug != next) ++_connector.hotplug_events;
        _connector.hotplug = next;
        _connector.kind = kind;
        _connector.lane_count = connected ? lanes : 0u;
        _connector.link_rate_khz = connected ? link_rate_khz : 0u;
        if (!connected) {
            _connector.edid_valid = false;
            _connector.audio_ready = false;
            _edid_len = 0u;
        }
    }

    bool store_edid_block(uint32_t block_idx, const uint8_t block[kEdidBlockBytes]) {
        if (!block || block_idx >= kMaxEdidBlocks) return false;
        uint8_t sum = 0u;
        for (uint32_t i = 0u; i < kEdidBlockBytes; ++i) sum = static_cast<uint8_t>(sum + block[i]);
        if (sum != 0u) return false;
        if (block_idx == 0u) {
            static constexpr uint8_t kEdidMagic[8] = {0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u};
            if (__builtin_memcmp(block, kEdidMagic, sizeof(kEdidMagic)) != 0) return false;
        }
        __builtin_memcpy(_edid + block_idx * kEdidBlockBytes, block, kEdidBlockBytes);
        const uint32_t end_bytes = (block_idx + 1u) * kEdidBlockBytes;
        if (end_bytes > _edid_len) _edid_len = end_bytes;
        if (block_idx == 0u) _connector.edid_valid = true;
        return true;
    }

    // Build and enqueue an EPIC RPC command on an explicit channel.
    bool send_epic_rpc_on(uint32_t channel, RpcOp op, const uint8_t* body, uint32_t body_len,
                          uint16_t* out_seq = nullptr) {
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
        return _tx.push(channel, afk::kQeTypeData, pkt, afk::kEpicHeaderBytes + 4u + body_len);
    }

    // Build and enqueue an EPIC RPC command on the display pipe channel (disp0 / dispext).
    bool send_epic_rpc(RpcOp op, const uint8_t* body, uint32_t body_len, uint16_t* out_seq = nullptr) {
        return send_epic_rpc_on(_disp_channel, op, body, body_len, out_seq);
    }

    // Build and enqueue an EPIC RPC command on the DCPext DP-AV channel (dcp-dp-av).
    bool send_dpav_rpc(RpcOp op, const uint8_t* body, uint32_t body_len, uint16_t* out_seq = nullptr) {
        const uint32_t ch = _dpav_channel ? _dpav_channel : _disp_channel;
        return send_epic_rpc_on(ch, op, body, body_len, out_seq);
    }

    // Process one incoming EPIC message from the RX ring (service announce, DP-AV/mode notify, or RPC reply).
    bool process_rx_packet(uint16_t* out_reply_seq = nullptr, uint32_t* out_status = nullptr) {
        uint8_t buf[320]{};
        afk::QeHeader qh{};
        uint32_t len = 0u;
        if (!_rx.pop(qh, buf, sizeof(buf), len)) return false;
        if (len < afk::kEpicHeaderBytes) return false;

        afk::EpicHeader eh{};
        if (!afk::decode_epic_header(buf, eh)) return false;

        const uint8_t* pay = buf + afk::kEpicHeaderBytes;
        const uint32_t pay_len = len - afk::kEpicHeaderBytes;

        if (eh.type == afk::kEpicTypeAnnounce) {
            const char* name = reinterpret_cast<const char*>(pay);
            if (pay_len >= 9u && __builtin_memcmp(name, "dcp-dp-av", 9) == 0) {
                _dpav_channel = qh.channel ? qh.channel : 2u;
                _is_external = true;
                return true;
            }
            if (pay_len >= 5u && __builtin_memcmp(name, "dcpav", 5) == 0) {
                _dpav_channel = qh.channel ? qh.channel : 2u;
                _is_external = true;
                return true;
            }
            if (pay_len >= 7u && __builtin_memcmp(name, "dispext", 7) == 0) {
                _disp_channel = qh.channel ? qh.channel : 1u;
                _is_external = true;
                _state = SessionState::kServiceOpen;
                return true;
            }
            if (pay_len >= 5u &&
                ((__builtin_memcmp(name, "disp0", 5) == 0) || (__builtin_memcmp(name, "IOMFB", 5) == 0))) {
                _disp_channel = qh.channel ? qh.channel : 1u;
                _state = SessionState::kServiceOpen;
            }
            return true;
        }

        if (eh.type == afk::kEpicTypeNotify && pay_len >= 4u) {
            const uint32_t nop = abi::rd_le32(pay + 0u);
            if (nop == kNotifyHotplug && pay_len >= 20u) {
                const bool connected = abi::rd_le32(pay + 4u) != 0u;
                const uint32_t raw_kind = abi::rd_le32(pay + 8u);
                const ConnectorKind kind = (raw_kind <= static_cast<uint32_t>(ConnectorKind::kUsb4Tunnel))
                    ? static_cast<ConnectorKind>(raw_kind)
                    : (_is_external ? ConnectorKind::kDisplayPort : ConnectorKind::kInternalEdp);
                const uint8_t lanes = static_cast<uint8_t>(abi::rd_le32(pay + 12u) & 0xFFu);
                const uint32_t rate_khz = abi::rd_le32(pay + 16u);
                update_hotplug(connected, kind, lanes, rate_khz);
                if (pay_len >= 24u) _connector.audio_ready = connected && (abi::rd_le32(pay + 20u) != 0u);
            } else if (nop == kNotifyEdidBlock && pay_len >= 8u + kEdidBlockBytes) {
                const uint32_t blk_idx = abi::rd_le32(pay + 4u);
                (void)store_edid_block(blk_idx, pay + 8u);
            } else if (nop == kNotifyModeEntry && pay_len >= 24u) {
                DisplayMode m{};
                m.width = abi::rd_le32(pay + 4u);
                m.height = abi::rd_le32(pay + 8u);
                m.refresh_hz = abi::rd_le32(pay + 12u);
                m.clock_khz = abi::rd_le32(pay + 16u);
                const uint32_t flags = abi::rd_le32(pay + 20u);
                m.preferred = (flags & 1u) != 0u;
                const uint32_t bits = (flags >> 8) & 0xFFu;
                m.color_bits = bits ? bits : 8u;
                add_mode(m);
            }
            return true;
        }

        if (eh.type == afk::kEpicTypeReply) {
            if (out_reply_seq) *out_reply_seq = eh.seq;
            if (out_status) {
                *out_status = (pay_len >= 4u) ? abi::rd_le32(pay) : 0u;
            }
            return true;
        }
        return true;
    }

    // Announce/open IOMFB display service (disp0-service for internal DCP, dispext-service for DCPext).
    bool open_disp_service() {
        if (_is_external) {
            static constexpr char kExtSvc[] = "dispext-service";
            return send_epic_rpc(RpcOp::kServiceOpen, reinterpret_cast<const uint8_t*>(kExtSvc), sizeof(kExtSvc));
        }
        static constexpr char kSvc[] = "disp0-service";
        return send_epic_rpc(RpcOp::kServiceOpen, reinterpret_cast<const uint8_t*>(kSvc), sizeof(kSvc));
    }

    // Open DCPext DP-AV control channel (dcp-dp-av) for hotplug, link training status, and EDID queries.
    bool open_dpav_service() {
        static constexpr char kDpAvSvc[] = "dcp-dp-av";
        return send_dpav_rpc(RpcOp::kDpAvOpen, reinterpret_cast<const uint8_t*>(kDpAvSvc), sizeof(kDpAvSvc));
    }

    bool request_hotplug_status() {
        if (!active()) return false;
        return send_dpav_rpc(RpcOp::kDpAvHotplugGet, nullptr, 0u);
    }

    bool request_link_status() {
        if (!active()) return false;
        return send_dpav_rpc(RpcOp::kDpAvLinkStatus, nullptr, 0u);
    }

    bool request_edid_block(uint32_t block_idx) {
        if (!active() || block_idx >= kMaxEdidBlocks) return false;
        uint8_t body[4]{};
        abi::wr_le32(body, block_idx);
        return send_dpav_rpc(RpcOp::kDpAvEdidRead, body, sizeof(body));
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
    uint32_t _dpav_channel = 0u;
    uint16_t _seq = 1u;
    uint32_t _swap_id = 0u, _swap_count = 0u;
    bool _powered = true, _blanked = false, _is_external = false;
    uint32_t _brightness = kMaxBrightness;
    DisplayMode _modes[kMaxModes]{};
    uint32_t _mode_count = 0u;
    ExternalConnector _connector{};
    uint8_t _edid[kMaxEdidBytes]{};
    uint32_t _edid_len = 0u;
};

} // namespace fb::apple_dcp
