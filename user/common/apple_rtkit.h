// Apple Silicon ASC v4 / M3 v2 mailbox transport and RTKit IPC protocol engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace apple {

inline void io_barrier() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline void spin_pause() {
#if defined(__x86_64__) || defined(__i386__)
    asm volatile("pause" ::: "memory");
#elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield" ::: "memory");
#else
    asm volatile("" ::: "memory");
#endif
}

// Pluggable MMIO + delay hooks so RTKit and its clients are fully host-testable.
struct MmioOps {
    void* ctx = nullptr;
    uint32_t (*read32)(void* ctx, uintptr_t off) = nullptr;
    void     (*write32)(void* ctx, uintptr_t off, uint32_t val) = nullptr;
    uint64_t (*read64)(void* ctx, uintptr_t off) = nullptr;
    void     (*write64)(void* ctx, uintptr_t off, uint64_t val) = nullptr;
    void     (*delay_us)(void* ctx, uint32_t us) = nullptr;
};

namespace detail {

inline uint32_t hw_r32(void* ctx, uintptr_t off) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(ctx);
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(base + off));
}

inline void hw_w32(void* ctx, uintptr_t off, uint32_t val) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(ctx);
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_le32(val);
}

inline uint64_t hw_r64(void* ctx, uintptr_t off) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(ctx);
    if constexpr (sizeof(uintptr_t) >= 8) {
        return abi::le64_to_cpu(*reinterpret_cast<const volatile uint64_t*>(base + off));
    } else {
        const uint64_t lo = hw_r32(ctx, off);
        const uint64_t hi = hw_r32(ctx, off + 4u);
        return lo | (hi << 32);
    }
}

inline void hw_w64(void* ctx, uintptr_t off, uint64_t val) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(ctx);
    if constexpr (sizeof(uintptr_t) >= 8) {
        *reinterpret_cast<volatile uint64_t*>(base + off) = abi::cpu_to_le64(val);
    } else {
        hw_w32(ctx, off, static_cast<uint32_t>(val & 0xFFFFFFFFu));
        hw_w32(ctx, off + 4u, static_cast<uint32_t>(val >> 32));
    }
}

inline bool str_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        ++a, ++b;
    }
    return *a == *b;
}

} // namespace detail

enum class MboxKind : uint8_t {
    kAscV4 = 0, // apple,asc-mailbox-v4 (M1/M2 family)
    kM3V2  = 1, // apple,m3-mailbox-v2 (M3+ / compact mailbox)
};

inline MboxKind mbox_kind_from_compat(const char* compat) {
    return detail::str_eq(compat, "apple,m3-mailbox-v2") ? MboxKind::kM3V2 : MboxKind::kAscV4;
}

struct MboxRegs {
    uintptr_t a2i_ctrl;
    uintptr_t i2a_ctrl;
    uintptr_t a2i_send0;
    uintptr_t a2i_send1;
    uintptr_t i2a_recv0;
    uintptr_t i2a_recv1;
};

inline constexpr MboxRegs kAscV4Regs{0x110u, 0x114u, 0x800u, 0x808u, 0x830u, 0x838u};
inline constexpr MboxRegs kM3V2Regs {0x050u, 0x054u, 0x060u, 0x068u, 0x070u, 0x078u};

inline constexpr uint32_t kMboxCtrlFull  = 1u << 16;
inline constexpr uint32_t kMboxCtrlEmpty = 1u << 17;

struct MboxMsg {
    uint64_t msg0 = 0;
    uint32_t msg1 = 0;
};

// Low-level Apple ASC v4 / M3 v2 mailbox FIFO transport.
class Mailbox {
public:
    void init(uintptr_t mmio_base, MboxKind kind, const MmioOps* ops = nullptr) {
        _kind = kind;
        _regs = (kind == MboxKind::kM3V2) ? kM3V2Regs : kAscV4Regs;
        if (ops && ops->read32 && ops->write32 && ops->read64 && ops->write64) {
            _ops = *ops;
        } else {
            _ops.ctx = reinterpret_cast<void*>(mmio_base);
            _ops.read32 = detail::hw_r32;
            _ops.write32 = detail::hw_w32;
            _ops.read64 = detail::hw_r64;
            _ops.write64 = detail::hw_w64;
            _ops.delay_us = ops ? ops->delay_us : nullptr;
        }
        _ready = (mmio_base != 0 || ops != nullptr);
    }

    bool ready() const { return _ready; }
    MboxKind kind() const { return _kind; }

    bool can_send() const {
        if (!_ready) return false;
        return (_ops.read32(_ops.ctx, _regs.a2i_ctrl) & kMboxCtrlFull) == 0u;
    }

    bool has_msg() const {
        if (!_ready) return false;
        return (_ops.read32(_ops.ctx, _regs.i2a_ctrl) & kMboxCtrlEmpty) == 0u;
    }

    void wait_step() const {
        if (_ops.delay_us) _ops.delay_us(_ops.ctx, 1u);
        else spin_pause();
    }

    bool send(uint8_t ep, uint64_t msg0, uint32_t max_spins = 100000u) {
        if (!_ready) return false;
        for (uint32_t i = 0; i < max_spins; ++i) {
            if (can_send()) {
                _ops.write64(_ops.ctx, _regs.a2i_send0, msg0);
                io_barrier();
                _ops.write64(_ops.ctx, _regs.a2i_send1, static_cast<uint64_t>(ep));
                io_barrier();
                return true;
            }
            wait_step();
        }
        return false;
    }

    bool try_recv(MboxMsg& out) {
        if (!has_msg()) return false;
        out.msg0 = _ops.read64(_ops.ctx, _regs.i2a_recv0);
        io_barrier();
        out.msg1 = static_cast<uint32_t>(_ops.read64(_ops.ctx, _regs.i2a_recv1) & 0xFFFFFFFFu);
        io_barrier();
        return true;
    }

    bool recv(MboxMsg& out, uint32_t max_spins = 100000u) {
        if (!_ready) return false;
        for (uint32_t i = 0; i < max_spins; ++i) {
            if (try_recv(out)) return true;
            wait_step();
        }
        return false;
    }

private:
    MboxKind _kind = MboxKind::kAscV4;
    MboxRegs _regs = kAscV4Regs;
    MmioOps  _ops{};
    bool     _ready = false;
};

// RTKit endpoint numbers.
inline constexpr uint8_t kEpMgmt     = 0u;
inline constexpr uint8_t kEpCrashlog = 1u;
inline constexpr uint8_t kEpSyslog   = 2u;
inline constexpr uint8_t kEpDebug    = 3u;
inline constexpr uint8_t kEpIoReport = 4u;
inline constexpr uint8_t kEpOsLog    = 8u;
inline constexpr uint8_t kEpAppBase  = 32u;

// RTKit Endpoint 0 management message types (bits [59:52] of msg0).
inline constexpr uint8_t kMgmtHello          = 1u;
inline constexpr uint8_t kMgmtHelloReply     = 2u;
inline constexpr uint8_t kMgmtStartEp        = 5u;
inline constexpr uint8_t kMgmtIopPwrState    = 6u;
inline constexpr uint8_t kMgmtIopPwrStateAck = 7u;
inline constexpr uint8_t kMgmtEpMap          = 8u;
inline constexpr uint8_t kMgmtEpMapReply     = 8u;
inline constexpr uint8_t kMgmtApPwrState     = 11u;

// RTKit IOP/AP power states.
inline constexpr uint16_t kPwrStateOff      = 0x000u;
inline constexpr uint16_t kPwrStateSleep    = 0x001u;
inline constexpr uint16_t kPwrStateQuiesced = 0x201u;
inline constexpr uint16_t kPwrStateOn       = 0x220u;

// RTKit system endpoint message types (bits [59:52] of msg0).
inline constexpr uint8_t kSysBufReq  = 1u;
inline constexpr uint8_t kSysBufResp = 1u;
inline constexpr uint8_t kSyslogLog  = 5u;
inline constexpr uint8_t kSyslogInit = 8u;
inline constexpr uint8_t kOsLogInit  = 3u;

inline constexpr uint16_t kRtkitMinVer = 11u;
inline constexpr uint16_t kRtkitMaxVer = 12u;

constexpr uint64_t rtkit_make_msg(uint8_t type, uint64_t payload = 0u) {
    return (static_cast<uint64_t>(type) << 52) | (payload & 0x000FFFFFFFFFFFFFULL);
}

constexpr uint8_t rtkit_msg_type(uint64_t msg0) {
    return static_cast<uint8_t>((msg0 >> 52) & 0xFFu);
}

// Apple RTKit coprocessor IPC protocol engine over Mailbox.
class Rtkit {
public:
    using BufAllocFn = bool (*)(void* ctx, uint8_t ep, size_t size, uint64_t* out_dva, uintptr_t* out_va);
    using AppMsgFn   = void (*)(void* ctx, uint8_t ep, uint64_t msg0);

    enum class PollStatus : uint8_t {
        kEmpty         = 0,
        kSystemHandled = 1,
        kAppMsg        = 2,
    };

    void init(uintptr_t mmio_base, MboxKind kind, const MmioOps* ops = nullptr) {
        _mbox.init(mmio_base, kind, ops);
        for (uint64_t& w : _ep_bitmap) w = 0u;
        for (uint64_t& w : _ep_started) w = 0u;
        _version = 0u;
        _iop_power = kPwrStateOff;
        _ap_power = kPwrStateOff;
        _hello_done = false;
        _epmap_done = false;
        _iop_pwr_acked = false;
        _booted = false;
        _crashed = false;
    }

    void set_buf_alloc(BufAllocFn fn, void* ctx) {
        _buf_alloc = fn;
        _buf_alloc_ctx = ctx;
    }

    void set_app_handler(AppMsgFn fn, void* ctx) {
        _app_handler = fn;
        _app_handler_ctx = ctx;
    }

    Mailbox& mailbox() { return _mbox; }
    const Mailbox& mailbox() const { return _mbox; }

    bool booted() const { return _booted; }
    bool crashed() const { return _crashed; }
    uint16_t version() const { return _version; }
    uint16_t iop_power_state() const { return _iop_power; }
    uint16_t ap_power_state() const { return _ap_power; }

    bool has_endpoint(uint8_t ep) const {
        return (_ep_bitmap[ep >> 6] & (uint64_t{1} << (ep & 63u))) != 0u;
    }

    bool endpoint_started(uint8_t ep) const {
        return (_ep_started[ep >> 6] & (uint64_t{1} << (ep & 63u))) != 0u;
    }

    bool send_msg(uint8_t ep, uint64_t msg0, uint32_t max_spins = 100000u) {
        return _mbox.send(ep, msg0, max_spins);
    }

    bool start_endpoint(uint8_t ep) {
        if (endpoint_started(ep)) return true;
        const uint64_t payload = (static_cast<uint64_t>(ep) << 32) | (uint64_t{1} << 1);
        if (!send_msg(kEpMgmt, rtkit_make_msg(kMgmtStartEp, payload))) return false;
        _ep_started[ep >> 6] |= uint64_t{1} << (ep & 63u);
        return true;
    }

    bool stop_endpoint(uint8_t ep) {
        const uint64_t payload = static_cast<uint64_t>(ep) << 32;
        if (!send_msg(kEpMgmt, rtkit_make_msg(kMgmtStartEp, payload))) return false;
        _ep_started[ep >> 6] &= ~(uint64_t{1} << (ep & 63u));
        return true;
    }

    bool set_ap_power(uint16_t state) {
        if (!send_msg(kEpMgmt, rtkit_make_msg(kMgmtApPwrState, state))) return false;
        _ap_power = state;
        return true;
    }

    // Pops and processes one message if present. System endpoints (< 32) are handled internally.
    PollStatus poll_once(uint8_t* ep_out = nullptr, uint64_t* msg0_out = nullptr) {
        MboxMsg raw{};
        if (!_mbox.try_recv(raw)) return PollStatus::kEmpty;
        const uint8_t ep = static_cast<uint8_t>(raw.msg1 & 0xFFu);
        if (ep < kEpAppBase) {
            handle_system_msg(ep, raw.msg0);
            return PollStatus::kSystemHandled;
        }
        if (ep_out) *ep_out = ep;
        if (msg0_out) *msg0_out = raw.msg0;
        if (_app_handler) _app_handler(_app_handler_ctx, ep, raw.msg0);
        return PollStatus::kAppMsg;
    }

    // Polls until a message arrives on `target_ep`, dispatching system messages and other
    // application messages via the registered app handler in the meantime.
    bool poll_msg(uint8_t target_ep, uint64_t* msg0_out, uint32_t max_polls = 200000u) {
        for (uint32_t i = 0; i < max_polls; ++i) {
            uint8_t ep = 0u;
            uint64_t msg0 = 0u;
            const PollStatus st = poll_once(&ep, &msg0);
            if (st == PollStatus::kAppMsg && ep == target_ep) {
                if (msg0_out) *msg0_out = msg0;
                return true;
            }
            if (st == PollStatus::kEmpty) _mbox.wait_step();
        }
        return false;
    }

    bool set_iop_power(uint16_t state, uint32_t max_polls = 200000u) {
        _iop_pwr_acked = false;
        if (!send_msg(kEpMgmt, rtkit_make_msg(kMgmtIopPwrState, state))) return false;
        for (uint32_t i = 0; i < max_polls; ++i) {
            const PollStatus st = poll_once();
            if (_iop_pwr_acked && _iop_power == state) return true;
            if (_crashed) return false;
            if (st == PollStatus::kEmpty) _mbox.wait_step();
        }
        return false;
    }

    // Performs the full RTKit boot handshake: wake IOP, HELLO, EPMAP, start system endpoints,
    // wait for IOP power ON ack, and advertise AP power ON.
    bool boot(uint32_t max_polls = 200000u) {
        if (!_mbox.ready()) return false;
        _hello_done = false;
        _epmap_done = false;
        _iop_pwr_acked = false;
        _booted = false;
        _crashed = false;

        if (!send_msg(kEpMgmt, rtkit_make_msg(kMgmtIopPwrState, kPwrStateOn))) return false;

        for (uint32_t i = 0; i < max_polls; ++i) {
            const PollStatus st = poll_once();
            if (_crashed) return false;
            if (_hello_done && _epmap_done && _iop_pwr_acked && _iop_power == kPwrStateOn) {
                (void)set_ap_power(kPwrStateOn);
                _booted = true;
                return true;
            }
            if (st == PollStatus::kEmpty) _mbox.wait_step();
        }
        return false;
    }

    bool shutdown(uint32_t max_polls = 50000u) {
        if (!_booted) return true;
        (void)set_ap_power(kPwrStateQuiesced);
        const bool ok = set_iop_power(kPwrStateQuiesced, max_polls);
        _booted = false;
        return ok;
    }

private:
    void handle_system_msg(uint8_t ep, uint64_t msg0) {
        if (ep == kEpMgmt) {
            handle_mgmt(msg0);
            return;
        }
        const uint8_t type = rtkit_msg_type(msg0);
        if (type == kSysBufReq) {
            handle_buf_req(ep, msg0);
            return;
        }
        if (ep == kEpCrashlog) {
            _crashed = true;
            return;
        }
        if (ep == kEpSyslog) {
            if (type == kSyslogLog) (void)send_msg(kEpSyslog, msg0);
            return;
        }
        if (ep == kEpOsLog) {
            if (type == kOsLogInit) (void)send_msg(kEpOsLog, msg0);
            return;
        }
    }

    void handle_mgmt(uint64_t msg0) {
        const uint8_t type = rtkit_msg_type(msg0);
        if (type == kMgmtHello) {
            const uint16_t min_ver = static_cast<uint16_t>(msg0 & 0xFFFFu);
            const uint16_t max_ver = static_cast<uint16_t>((msg0 >> 16) & 0xFFFFu);
            uint16_t chosen = max_ver;
            if (chosen > kRtkitMaxVer) chosen = kRtkitMaxVer;
            if (chosen < min_ver) chosen = min_ver;
            _version = chosen;
            const uint64_t reply = static_cast<uint64_t>(chosen) | (static_cast<uint64_t>(chosen) << 16);
            if (send_msg(kEpMgmt, rtkit_make_msg(kMgmtHelloReply, reply))) _hello_done = true;
            return;
        }
        if (type == kMgmtEpMap) {
            const uint32_t bitmap = static_cast<uint32_t>(msg0 & 0xFFFFFFFFu);
            const uint32_t base   = static_cast<uint32_t>((msg0 >> 32) & 0x7u);
            const bool last       = ((msg0 >> 51) & 1u) != 0u;
            const uint32_t word   = base >> 1;
            const uint32_t shift  = (base & 1u) * 32u;
            _ep_bitmap[word] |= static_cast<uint64_t>(bitmap) << shift;

            const uint64_t reply = (static_cast<uint64_t>(base) << 32) | (last ? 0u : 1u);
            (void)send_msg(kEpMgmt, rtkit_make_msg(kMgmtEpMapReply, reply));
            if (last) {
                _epmap_done = true;
                static constexpr uint8_t kSysEps[] = {kEpCrashlog, kEpSyslog, kEpDebug, kEpIoReport, kEpOsLog};
                for (uint8_t sep : kSysEps) {
                    if (has_endpoint(sep)) (void)start_endpoint(sep);
                }
            }
            return;
        }
        if (type == kMgmtIopPwrStateAck) {
            _iop_power = static_cast<uint16_t>(msg0 & 0xFFFFu);
            _iop_pwr_acked = true;
            return;
        }
        if (type == kMgmtApPwrState) {
            _ap_power = static_cast<uint16_t>(msg0 & 0xFFFFu);
            return;
        }
    }

    void handle_buf_req(uint8_t ep, uint64_t msg0) {
        const uint32_t pages = static_cast<uint32_t>((msg0 >> 44) & 0xFFu);
        uint64_t dva = msg0 & 0x00000FFFFFFFFFFFULL;
        const size_t size = static_cast<size_t>(pages ? pages : 1u) << 12;
        if (dva == 0u && _buf_alloc) {
            uintptr_t va = 0u;
            if (!_buf_alloc(_buf_alloc_ctx, ep, size, &dva, &va)) return;
        }
        const uint64_t payload = (static_cast<uint64_t>(pages & 0xFFu) << 44) | (dva & 0x00000FFFFFFFFFFFULL);
        (void)send_msg(ep, rtkit_make_msg(kSysBufResp, payload));
    }

    Mailbox    _mbox{};
    BufAllocFn _buf_alloc = nullptr;
    void*      _buf_alloc_ctx = nullptr;
    AppMsgFn   _app_handler = nullptr;
    void*      _app_handler_ctx = nullptr;
    uint64_t   _ep_bitmap[4]{};
    uint64_t   _ep_started[4]{};
    uint16_t   _version = 0u;
    uint16_t   _iop_power = kPwrStateOff;
    uint16_t   _ap_power = kPwrStateOff;
    bool       _hello_done = false;
    bool       _epmap_done = false;
    bool       _iop_pwr_acked = false;
    bool       _booted = false;
    bool       _crashed = false;
};

} // namespace apple
