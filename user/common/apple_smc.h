// Apple Silicon MacSMC protocol over RTKit endpoint 0x20 and shared SRAM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "apple_rtkit.h"

namespace apple {

inline constexpr uint8_t kSmcEndpoint = 0x20u;

// MacSMC command opcodes (msg[7:0]).
inline constexpr uint8_t kSmcCmdReadKey        = 0x10u;
inline constexpr uint8_t kSmcCmdWriteKey       = 0x11u;
inline constexpr uint8_t kSmcCmdGetKeyByIndex  = 0x12u;
inline constexpr uint8_t kSmcCmdGetKeyInfo     = 0x13u;
inline constexpr uint8_t kSmcCmdInitialize     = 0x17u;
inline constexpr uint8_t kSmcCmdNotification   = 0x18u;
inline constexpr uint8_t kSmcCmdReadKeyPayload = 0x20u;

inline constexpr uint8_t kSmcOk          = 0x00u;
inline constexpr uint8_t kSmcErrNotFound = 0x84u;

constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8)  |
           static_cast<uint32_t>(static_cast<uint8_t>(d));
}

constexpr uint32_t fourcc(const char (&s)[5]) {
    return fourcc(s[0], s[1], s[2], s[3]);
}

inline void fourcc_to_str(uint32_t key, char out[5]) {
    out[0] = static_cast<char>((key >> 24) & 0xFFu);
    out[1] = static_cast<char>((key >> 16) & 0xFFu);
    out[2] = static_cast<char>((key >> 8) & 0xFFu);
    out[3] = static_cast<char>(key & 0xFFu);
    out[4] = '\0';
}

// Common SMC data type FourCCs.
inline constexpr uint32_t kSmcTypeFlt  = fourcc("flt ");
inline constexpr uint32_t kSmcTypeSp78 = fourcc("sp78");
inline constexpr uint32_t kSmcTypeUi8  = fourcc("ui8 ");
inline constexpr uint32_t kSmcTypeUi16 = fourcc("ui16");
inline constexpr uint32_t kSmcTypeUi32 = fourcc("ui32");
inline constexpr uint32_t kSmcTypeSi8  = fourcc("si8 ");
inline constexpr uint32_t kSmcTypeSi16 = fourcc("si16");
inline constexpr uint32_t kSmcTypeSi32 = fourcc("si32");
inline constexpr uint32_t kSmcTypeFlag = fourcc("flag");
inline constexpr uint32_t kSmcTypeCh8s = fourcc("ch8*");
inline constexpr uint32_t kSmcTypeHex  = fourcc("hex_");

// Notification event classes (high byte of event word in NOTIFICATION messages).
inline constexpr uint8_t kSmcNotifyThermal = 0x70u;
inline constexpr uint8_t kSmcNotifyBattery = 0x71u;
inline constexpr uint8_t kSmcNotifyButton  = 0x72u;

// Request packing: cmd[7:0], tag[11:8], id[15:12], param[31:16], key[63:32].
constexpr uint64_t smc_pack_msg(uint8_t cmd, uint8_t tag, uint8_t id, uint16_t param, uint32_t key) {
    return static_cast<uint64_t>(cmd) |
           (static_cast<uint64_t>(tag & 0x0Fu) << 8) |
           (static_cast<uint64_t>(id & 0x0Fu) << 12) |
           (static_cast<uint64_t>(param) << 16) |
           (static_cast<uint64_t>(key) << 32);
}

struct SmcResponse {
    uint8_t  result = 0u;
    uint8_t  tag    = 0u;
    uint8_t  id     = 0u;
    uint16_t size   = 0u;
    uint32_t value  = 0u;
};

constexpr SmcResponse smc_unpack_resp(uint64_t raw) {
    SmcResponse r{};
    r.result = static_cast<uint8_t>(raw & 0xFFu);
    r.tag    = static_cast<uint8_t>((raw >> 8) & 0x0Fu);
    r.id     = static_cast<uint8_t>((raw >> 12) & 0x0Fu);
    r.size   = static_cast<uint16_t>((raw >> 16) & 0xFFFFu);
    r.value  = static_cast<uint32_t>((raw >> 32) & 0xFFFFFFFFu);
    return r;
}

struct SmcKeyInfo {
    uint8_t  size  = 0u;
    uint32_t type  = 0u;
    uint8_t  flags = 0u;
};

// Pluggable shared-SRAM accessor for host testing.
struct SmcSramOps {
    void* ctx = nullptr;
    void (*read_bytes)(void* ctx, size_t off, uint8_t* dst, size_t len) = nullptr;
    void (*write_bytes)(void* ctx, size_t off, const uint8_t* src, size_t len) = nullptr;
};

struct SmcFanInfo {
    uint32_t actual_rpm = 0u;
    uint32_t min_rpm    = 0u;
    uint32_t max_rpm    = 0u;
};

struct SmcBatteryStatus {
    bool     present     = false;
    bool     ac_online   = false;
    bool     charging    = false;
    bool     discharging = false;
    bool     inhibited   = false;
    uint32_t charge_pct  = 0u;
    int32_t  voltage_mv  = 0;
    int32_t  current_ma  = 0;
    uint32_t remain_mah  = 0u;
    uint32_t full_mah    = 0u;
    uint32_t design_mah  = 0u;
    uint32_t cycle_count = 0u;
    int32_t  temp_mc     = 0;
    uint32_t ac_power_mw = 0u;
};

class Smc {
public:
    using NotifyFn = void (*)(void* ctx, uint32_t event);

    bool init(Rtkit& rtkit, uintptr_t sram_va, size_t sram_size, uint64_t sram_phys = 0u,
              const SmcSramOps* sram_ops = nullptr) {
        _rtkit = &rtkit;
        _sram_va = sram_va;
        _sram_size = sram_size;
        _sram_phys = sram_phys;
        _sram_off = 0u;
        _next_id = 0u;
        _ready = false;

        if (sram_ops && sram_ops->read_bytes && sram_ops->write_bytes) {
            _sram = *sram_ops;
        } else {
            _sram.ctx = reinterpret_cast<void*>(sram_va);
            _sram.read_bytes = hw_sram_read;
            _sram.write_bytes = hw_sram_write;
        }

        if (!_rtkit->booted()) return false;
        if (!_rtkit->start_endpoint(kSmcEndpoint)) return false;

        SmcResponse resp{};
        uint64_t raw_init = 0u;
        if (!transact(kSmcCmdInitialize, 0u, 0u, 0u, resp, true, &raw_init)) return false;

        // Firmware may return a full 64-bit physical SRAM address in raw_init or a 32-bit offset in resp.value.
        if (_sram_phys != 0u && raw_init >= _sram_phys && raw_init < _sram_phys + _sram_size) {
            _sram_off = static_cast<size_t>(raw_init - _sram_phys);
        } else if (_sram_phys != 0u && static_cast<uint64_t>(resp.value) >= _sram_phys &&
                   static_cast<uint64_t>(resp.value) < _sram_phys + _sram_size) {
            _sram_off = static_cast<size_t>(static_cast<uint64_t>(resp.value) - _sram_phys);
        } else if (resp.result == kSmcOk && resp.value < _sram_size) {
            _sram_off = static_cast<size_t>(resp.value);
        }

        _ready = true;
        return true;
    }

    bool ready() const { return _ready; }
    size_t sram_offset() const { return _sram_off; }

    void set_notify_handler(NotifyFn fn, void* ctx) {
        _notify_fn = fn;
        _notify_ctx = ctx;
    }

    // Drains queued mailbox messages, invoking the notification callback for async events.
    uint32_t poll_notifications() {
        if (!_rtkit) return 0u;
        uint32_t count = 0u;
        for (;;) {
            uint8_t ep = 0u;
            uint64_t msg0 = 0u;
            const Rtkit::PollStatus st = _rtkit->poll_once(&ep, &msg0);
            if (st == Rtkit::PollStatus::kEmpty) break;
            if (st == Rtkit::PollStatus::kAppMsg && ep == kSmcEndpoint &&
                static_cast<uint8_t>(msg0 & 0xFFu) == kSmcCmdNotification) {
                ++count;
                if (_notify_fn) _notify_fn(_notify_ctx, static_cast<uint32_t>(msg0 >> 32));
            }
        }
        return count;
    }

    bool read_key(uint32_t key, void* out_buf, size_t max_len, size_t* out_len = nullptr) {
        if (!_ready || (!out_buf && max_len > 0u)) return false;
        const uint16_t req_len = static_cast<uint16_t>(max_len > 0xFFFFu ? 0xFFFFu : max_len);
        SmcResponse resp{};
        if (!transact(kSmcCmdReadKey, 0u, req_len, key, resp)) return false;
        const size_t n = resp.size < max_len ? resp.size : max_len;
        if (out_len) *out_len = n;
        if (n == 0u) return true;

        auto* dst = static_cast<uint8_t*>(out_buf);
        if (resp.size <= 4u) {
            uint8_t tmp[4];
            abi::wr_le32(tmp, resp.value);
            for (size_t i = 0; i < n; ++i) dst[i] = tmp[i];
        } else {
            if (_sram_off + n > _sram_size) return false;
            _sram.read_bytes(_sram.ctx, _sram_off, dst, n);
        }
        return true;
    }

    bool read_key_payload(uint32_t key, const void* in_buf, size_t in_len,
                          void* out_buf, size_t max_len, size_t* out_len = nullptr) {
        if (!_ready || in_len > 0xFFu || max_len > 0xFFu) return false;
        if (in_len > 0u) {
            if (!in_buf || _sram_off + in_len > _sram_size) return false;
            _sram.write_bytes(_sram.ctx, _sram_off, static_cast<const uint8_t*>(in_buf), in_len);
            io_barrier();
        }
        const uint16_t param = static_cast<uint16_t>((in_len << 8) | (max_len & 0xFFu));
        SmcResponse resp{};
        if (!transact(kSmcCmdReadKeyPayload, 0u, param, key, resp)) return false;
        const size_t n = resp.size < max_len ? resp.size : max_len;
        if (out_len) *out_len = n;
        if (n == 0u) return true;
        auto* dst = static_cast<uint8_t*>(out_buf);
        if (resp.size <= 4u) {
            uint8_t tmp[4];
            abi::wr_le32(tmp, resp.value);
            for (size_t i = 0; i < n; ++i) dst[i] = tmp[i];
        } else {
            if (_sram_off + n > _sram_size) return false;
            _sram.read_bytes(_sram.ctx, _sram_off, dst, n);
        }
        return true;
    }

    bool write_key(uint32_t key, const void* in_buf, size_t len) {
        if (!_ready || len > 0xFFFFu || (len > 0u && !in_buf)) return false;
        if (len > 0u) {
            if (_sram_off + len > _sram_size) return false;
            _sram.write_bytes(_sram.ctx, _sram_off, static_cast<const uint8_t*>(in_buf), len);
            io_barrier();
        }
        SmcResponse resp{};
        return transact(kSmcCmdWriteKey, 0u, static_cast<uint16_t>(len), key, resp);
    }

    bool get_key_by_index(uint32_t index, uint32_t& out_key) {
        if (!_ready) return false;
        SmcResponse resp{};
        if (!transact(kSmcCmdGetKeyByIndex, 0u, 0u, index, resp)) return false;
        // SMC returns the 4 ASCII key bytes packed in little-endian word order; convert to FourCC.
        uint8_t raw[4];
        abi::wr_le32(raw, resp.value);
        out_key = abi::rd_be32(raw);
        return true;
    }

    bool get_key_info(uint32_t key, SmcKeyInfo& out_info) {
        if (!_ready) return false;
        SmcResponse resp{};
        if (!transact(kSmcCmdGetKeyInfo, 0u, 0u, key, resp)) return false;
        uint8_t buf[6]{};
        if (_sram_off + sizeof(buf) > _sram_size) return false;
        _sram.read_bytes(_sram.ctx, _sram_off, buf, sizeof(buf));
        out_info.size  = buf[0];
        out_info.type  = abi::rd_be32(buf + 1u);
        out_info.flags = buf[5];
        return true;
    }

    bool key_count(uint32_t& out_count) {
        uint8_t buf[4]{};
        size_t n = 0u;
        if (!read_key(fourcc("#KEY"), buf, sizeof(buf), &n) || n < 4u) return false;
        const uint32_t be = abi::rd_be32(buf);
        const uint32_t le = abi::rd_le32(buf);
        // Apple SMC stores #KEY big-endian on most firmware; accept LE if BE is implausible.
        out_count = (be > 0u && be <= 65536u) ? be : le;
        return true;
    }

    // Typed readers (little-endian scalar values as used by Apple Silicon MacSMC).
    bool read_u8(uint32_t key, uint8_t& out) {
        size_t n = 0u;
        return read_key(key, &out, 1u, &n) && n >= 1u;
    }

    bool read_u16(uint32_t key, uint16_t& out) {
        uint8_t b[2]{};
        size_t n = 0u;
        if (!read_key(key, b, sizeof(b), &n) || n < 2u) return false;
        out = abi::rd_le16(b);
        return true;
    }

    bool read_s16(uint32_t key, int16_t& out) {
        uint16_t u = 0u;
        if (!read_u16(key, u)) return false;
        out = static_cast<int16_t>(u);
        return true;
    }

    bool read_u32(uint32_t key, uint32_t& out) {
        uint8_t b[4]{};
        size_t n = 0u;
        if (!read_key(key, b, sizeof(b), &n) || n < 4u) return false;
        out = abi::rd_le32(b);
        return true;
    }

    bool read_s32(uint32_t key, int32_t& out) {
        uint32_t u = 0u;
        if (!read_u32(key, u)) return false;
        out = static_cast<int32_t>(u);
        return true;
    }

    bool read_f32(uint32_t key, float& out) {
        uint32_t bits = 0u;
        if (!read_u32(key, bits)) return false;
        __builtin_memcpy(&out, &bits, sizeof(out));
        return true;
    }

    bool read_flt(uint32_t key, float& out) { return read_f32(key, out); }

    // Signed 8.8 fixed-point (sp78, big-endian 16-bit) converted to milli-units.
    bool read_sp78(uint32_t key, int32_t& out_milli) {
        uint8_t b[2]{};
        size_t n = 0u;
        if (!read_key(key, b, sizeof(b), &n) || n < 2u) return false;
        const int16_t raw = static_cast<int16_t>(abi::rd_be16(b));
        out_milli = (static_cast<int32_t>(raw) * 1000) / 256;
        return true;
    }

    // Decodes a numeric SMC key according to its SmcKeyInfo::type and multiplies by `scale`.
    bool read_numeric_scaled(uint32_t key, const SmcKeyInfo& info, int64_t scale, int64_t& out_val) {
        if (info.type == kSmcTypeFlt && info.size >= 4u) {
            float f = 0.0f;
            if (!read_f32(key, f)) return false;
            // Reject NaN/Inf.
            if (f != f || f > 1.0e12f || f < -1.0e12f) return false;
            out_val = static_cast<int64_t>(static_cast<double>(f) * static_cast<double>(scale));
            return true;
        }
        if (info.type == kSmcTypeSp78 && info.size >= 2u) {
            uint8_t b[2]{};
            size_t n = 0u;
            if (!read_key(key, b, sizeof(b), &n) || n < 2u) return false;
            const int16_t raw = static_cast<int16_t>(abi::rd_be16(b));
            out_val = (static_cast<int64_t>(raw) * scale) / 256;
            return true;
        }
        if (info.type == kSmcTypeUi8 || info.type == kSmcTypeFlag) {
            uint8_t v = 0u;
            if (!read_u8(key, v)) return false;
            out_val = static_cast<int64_t>(v) * scale;
            return true;
        }
        if (info.type == kSmcTypeSi8) {
            uint8_t v = 0u;
            if (!read_u8(key, v)) return false;
            out_val = static_cast<int64_t>(static_cast<int8_t>(v)) * scale;
            return true;
        }
        if (info.type == kSmcTypeUi16) {
            uint16_t v = 0u;
            if (!read_u16(key, v)) return false;
            out_val = static_cast<int64_t>(v) * scale;
            return true;
        }
        if (info.type == kSmcTypeSi16) {
            int16_t v = 0;
            if (!read_s16(key, v)) return false;
            out_val = static_cast<int64_t>(v) * scale;
            return true;
        }
        if (info.type == kSmcTypeUi32) {
            uint32_t v = 0u;
            if (!read_u32(key, v)) return false;
            out_val = static_cast<int64_t>(v) * scale;
            return true;
        }
        if (info.type == kSmcTypeSi32) {
            int32_t v = 0;
            if (!read_s32(key, v)) return false;
            out_val = static_cast<int64_t>(v) * scale;
            return true;
        }
        return false;
    }

    // Thermal sensor helper: returns millidegrees Celsius.
    bool read_temp_mc(uint32_t key, int32_t& out_mc) {
        SmcKeyInfo info{};
        if (!get_key_info(key, info)) return false;
        int64_t val = 0;
        if (!read_numeric_scaled(key, info, 1000, val)) return false;
        out_mc = static_cast<int32_t>(val);
        return true;
    }

    // Fan helpers: FNum + F<n>Ac / F<n>Mn / F<n>Mx.
    bool read_fan_count(uint8_t& out_count) {
        return read_u8(fourcc("FNum"), out_count);
    }

    bool read_fan(uint8_t index, SmcFanInfo& out) {
        if (index > 9u) return false;
        const char d = static_cast<char>('0' + index);
        auto read_rpm = [&](char c2, char c3, uint32_t& dst) -> bool {
            const uint32_t k = fourcc('F', d, c2, c3);
            SmcKeyInfo info{};
            if (!get_key_info(k, info)) return false;
            int64_t val = 0;
            if (!read_numeric_scaled(k, info, 1, val) || val < 0) return false;
            dst = static_cast<uint32_t>(val);
            return true;
        };
        out = SmcFanInfo{};
        if (!read_rpm('A', 'c', out.actual_rpm)) return false;
        (void)read_rpm('M', 'n', out.min_rpm);
        (void)read_rpm('M', 'x', out.max_rpm);
        return true;
    }

    // Battery and AC adapter summary using standard Apple Silicon MacSMC keys.
    bool read_battery_status(SmcBatteryStatus& out) {
        out = SmcBatteryStatus{};
        uint8_t u8 = 0u;
        uint16_t u16 = 0u;
        int16_t s16 = 0;
        float flt = 0.0f;

        // AC adapter presence & power.
        if (read_u8(fourcc("AC-N"), u8)) out.ac_online = (u8 != 0u);
        else if (read_u8(fourcc("CHCE"), u8)) out.ac_online = (u8 != 0u);
        else if (read_u8(fourcc("ACIN"), u8)) out.ac_online = (u8 != 0u);

        if (read_f32(fourcc("AC-W"), flt) && flt > 0.0f) {
            out.ac_power_mw = static_cast<uint32_t>(flt * 1000.0f);
            out.ac_online = true;
        } else if (read_f32(fourcc("PDTR"), flt) && flt > 0.0f) {
            out.ac_power_mw = static_cast<uint32_t>(flt * 1000.0f);
        }

        if (read_u8(fourcc("CH0I"), u8)) out.inhibited = (u8 != 0u);

        // Battery metrics (absent on desktop Macs).
        bool any_batt = false;
        if (read_u16(fourcc("B0AV"), u16)) { out.voltage_mv = static_cast<int32_t>(u16); any_batt = true; }
        if (read_s16(fourcc("B0AC"), s16)) { out.current_ma = static_cast<int32_t>(s16); any_batt = true; }
        if (read_u16(fourcc("B0RM"), u16)) { out.remain_mah = u16; any_batt = true; }
        if (read_u16(fourcc("B0FC"), u16)) { out.full_mah = u16; any_batt = true; }
        if (read_u16(fourcc("B0DC"), u16)) { out.design_mah = u16; any_batt = true; }
        if (read_u16(fourcc("B0CT"), u16)) { out.cycle_count = u16; any_batt = true; }

        if (read_u16(fourcc("BRSC"), u16)) {
            out.charge_pct = u16 > 100u ? 100u : u16;
            any_batt = true;
        } else if (out.full_mah > 0u) {
            const uint32_t pct = (out.remain_mah * 100u + out.full_mah / 2u) / out.full_mah;
            out.charge_pct = pct > 100u ? 100u : pct;
        }

        int32_t temp = 0;
        if (read_temp_mc(fourcc("TB0T"), temp)) out.temp_mc = temp;
        else if (read_u16(fourcc("B0TE"), u16) && u16 >= 2732u) out.temp_mc = static_cast<int32_t>(u16 - 2732u) * 100;

        out.present = any_batt && (out.voltage_mv > 0 || out.full_mah > 0u);
        if (out.present) {
            out.charging = out.current_ma > 0 && !out.inhibited;
            out.discharging = out.current_ma < 0;
        }
        return true;
    }

    bool set_charger_inhibit(bool inhibit) {
        const uint8_t v = inhibit ? 1u : 0u;
        return write_key(fourcc("CH0I"), &v, sizeof(v));
    }

    // Triggers an SMC power-off via MBSE ("offw") with fallback to SHDW.
    bool trigger_poweroff() {
        static constexpr uint8_t kOffw[4] = {'o', 'f', 'f', 'w'};
        if (write_key(fourcc("MBSE"), kOffw, sizeof(kOffw))) return true;
        const uint8_t one = 1u;
        return write_key(fourcc("SHDW"), &one, sizeof(one));
    }

    // Triggers an SMC warm reboot via MBSE ("rest") with fallback to RSET.
    bool trigger_reboot() {
        static constexpr uint8_t kRest[4] = {'r', 'e', 's', 't'};
        if (write_key(fourcc("MBSE"), kRest, sizeof(kRest))) return true;
        const uint8_t one = 1u;
        return write_key(fourcc("RSET"), &one, sizeof(one));
    }

private:
    static void hw_sram_read(void* ctx, size_t off, uint8_t* dst, size_t len) {
        const auto* base = reinterpret_cast<const volatile uint8_t*>(ctx) + off;
        for (size_t i = 0; i < len; ++i) dst[i] = base[i];
        io_barrier();
    }

    static void hw_sram_write(void* ctx, size_t off, const uint8_t* src, size_t len) {
        auto* base = reinterpret_cast<volatile uint8_t*>(ctx) + off;
        for (size_t i = 0; i < len; ++i) base[i] = src[i];
        io_barrier();
    }

    bool transact(uint8_t cmd, uint8_t tag, uint16_t param, uint32_t key,
                  SmcResponse& out, bool ignore_result = false, uint64_t* raw_out = nullptr) {
        if (!_rtkit) return false;
        const uint8_t id = static_cast<uint8_t>(_next_id++ & 0x0Fu);
        const uint64_t req = smc_pack_msg(cmd, tag, id, param, key);
        if (!_rtkit->send_msg(kSmcEndpoint, req)) return false;

        for (uint32_t tries = 0; tries < 200000u; ++tries) {
            uint8_t ep = 0u;
            uint64_t raw = 0u;
            const Rtkit::PollStatus st = _rtkit->poll_once(&ep, &raw);
            if (st == Rtkit::PollStatus::kEmpty) {
                _rtkit->mailbox().wait_step();
                continue;
            }
            if (st != Rtkit::PollStatus::kAppMsg || ep != kSmcEndpoint) continue;
            if (static_cast<uint8_t>(raw & 0xFFu) == kSmcCmdNotification) {
                if (_notify_fn) _notify_fn(_notify_ctx, static_cast<uint32_t>(raw >> 32));
                continue;
            }
            const SmcResponse r = smc_unpack_resp(raw);
            if (!ignore_result && r.id != id) continue;
            if (raw_out) *raw_out = raw;
            out = r;
            return ignore_result || (r.result == kSmcOk);
        }
        return false;
    }

    Rtkit*     _rtkit = nullptr;
    SmcSramOps _sram{};
    uintptr_t  _sram_va = 0u;
    size_t     _sram_size = 0u;
    uint64_t   _sram_phys = 0u;
    size_t     _sram_off = 0u;
    NotifyFn   _notify_fn = nullptr;
    void*      _notify_ctx = nullptr;
    uint8_t    _next_id = 0u;
    bool       _ready = false;
};

} // namespace apple
