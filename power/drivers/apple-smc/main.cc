// apple-smc-power: Apple Silicon MacSMC battery, AC adapter and power control server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "abi/platform.h"
#include "common/apple_rtkit.h"
#include "common/apple_smc.h"
#include "common/fdt_prop.h"
#include "common/klog.h"
#include "common/mem.h"
#include "common/pci_client.h"
#include "common/ring_client.h"
#include "common/vec.h"
#include "usr/usr.h"

KRNL_MOD_NAME("apple-smc-power-drv");
KRNL_MOD_ROLE("power");
KRNL_MOD_CAPS("server,super");
KRNL_MOD_AUTO(1);
KRNL_MATCH_DT("apple,smc");

namespace {

constexpr char kBatteryPath[] = "/dev/battery";
constexpr char kControlPath[] = "/dev/smc-power";
constexpr uint64_t kMaxAgeUs = 1'000'000u;

bool map_platform_index(abi::IoRing& ring, uint32_t idx, uint32_t expected_kind, abi::PlatformDevInfo& out) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&out),
                               sizeof(out), abi::kDevMapPlatform, 102);
    q.aux[0] = idx;
    q.aux[1] = expected_kind;
    return usr::ring_call(ring, q) == 0 && out.mmio_va != 0u;
}

bool find_smc_mailbox(abi::IoRing& ring, uint32_t smc_idx, abi::PlatformDevInfo& out) {
    abi::DtPhandleTarget target{};
    usr::Vec<uint32_t> cells;
    if (usr::dt_phandle(ring, smc_idx, "mboxes", "#mbox-cells", 0u, target, cells) >= 0 &&
        target.dev_index != abi::kDtNotPlatform &&
        map_platform_index(ring, target.dev_index, abi::kPlatformAppleMbox, out)) {
        return true;
    }
    if (usr::dt_phandle(ring, smc_idx, "mboxes", nullptr, 0u, target, cells) >= 0 &&
        target.dev_index != abi::kDtNotPlatform &&
        map_platform_index(ring, target.dev_index, abi::kPlatformAppleMbox, out)) {
        return true;
    }
    return usr::find_platform_dev(ring, abi::kPlatformAppleMbox, out);
}

bool rtkit_alloc_buf(void* ctx, uint8_t /*ep*/, size_t size, uint64_t* out_dva, uintptr_t* out_va) {
    auto* ring = static_cast<abi::IoRing*>(ctx);
    const uint32_t bytes = static_cast<uint32_t>((size + 4095u) & ~size_t{4095});
    uint64_t pa = 0u, va = 0u;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes ? bytes : 4096u, 0, 106);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    q.aux[1] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(*ring, q) != 0 || !pa) return false;
    if (out_dva) *out_dva = pa;
    if (out_va) *out_va = static_cast<uintptr_t>(va);
    return true;
}

bool cmd_matches(const char* s, size_t len, const char* word) {
    while (len > 0u && (s[len - 1u] == '\n' || s[len - 1u] == '\r' || s[len - 1u] == ' ')) --len;
    const size_t wlen = usr::cstr_len(word);
    return len == wlen && __builtin_memcmp(s, word, wlen) == 0;
}

class SmcPowerService {
public:
    SmcPowerService(abi::IoRing& ring, apple::Smc& smc) : _ring(ring), _smc(smc) {}

    [[noreturn]] void run() {
        _ep_battery = usr::ring_call(
            _ring, usr::with_mode(usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kBatteryPath),
                                                sizeof(kBatteryPath) - 1u, 0, 3), 0644));
        _ep_control = usr::ring_call(
            _ring, usr::with_mode(usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kControlPath),
                                                sizeof(kControlPath) - 1u, 0, 4), 0644));
        if (_ep_battery < 0 && _ep_control < 0) {
            usr::KlogLine(_ring).s("[apple-smc-power] failed to serve power nodes");
            usr::exit(_ring, 1);
        }

        _smc.set_notify_handler(on_notify, this);
        refresh();
        log_initial();

        for (;;) {
            abi::IpcMsg msg{};
            abi::Sqe q = usr::make_sqe(abi::OpCode::kIpcRecv, abi::kIpcRecvAny,
                                       reinterpret_cast<uintptr_t>(&msg), sizeof(msg),
                                       abi::kIpcRecvTimeout, 5);
            q.aux[1] = 500u; // 500 ms poll interval for async SMC notifications
            const int32_t got = usr::ring_call(_ring, q);
            if (got > 0) answer(msg);
            if (_smc.poll_notifications() > 0u) refresh();
        }
    }

private:
    static void on_notify(void* ctx, uint32_t event) {
        static_cast<SmcPowerService*>(ctx)->handle_event(event);
    }

    void handle_event(uint32_t event) {
        ++_event_count;
        _last_event = event;
        const uint8_t cls = static_cast<uint8_t>((event >> 24) & 0xFFu);
        const uint8_t sub = static_cast<uint8_t>((event >> 16) & 0xFFu);
        if (cls == apple::kSmcNotifyButton) {
            usr::KlogLine(_ring).s("[apple-smc-power] button/lid event 0x").x(event);
            // Subtype 0x01 typically signals a power button press; relay clean poweroff via /dev/power.
            if (sub == 0x01u && (event & 0xFFu) == 0x01u) {
                const int32_t fd = usr::p9_open(_ring, "/dev/power", abi::kOpenWrite);
                if (fd >= 0) {
                    (void)usr::write(_ring, fd, "poweroff", 8u);
                    (void)usr::close(_ring, fd);
                }
            }
        } else if (cls == apple::kSmcNotifyBattery) {
            usr::KlogLine(_ring).s("[apple-smc-power] battery/AC event 0x").x(event);
        }
    }

    void refresh() {
        _read_at = usr::clock_us(_ring);
        const bool prev_ac = _status.ac_online;
        const bool had_status = _valid;
        _valid = _smc.read_battery_status(_status);
        if (had_status && _valid && prev_ac != _status.ac_online) {
            usr::KlogLine(_ring).s("[apple-smc-power] AC adapter ")
                .s(_status.ac_online ? "connected" : "disconnected");
        }
    }

    void log_initial() {
        usr::KlogLine line(_ring);
        line.s("[apple-smc-power] AC=").s(_status.ac_online ? "online" : "offline");
        if (_status.present) {
            line.s(", battery=").u(_status.charge_pct).s("%, ")
                .u(static_cast<uint32_t>(_status.voltage_mv > 0 ? _status.voltage_mv : 0)).s("mV");
        } else {
            line.s(", desktop (no battery)");
        }
    }

    const char* battery_state_str() const {
        if (!_status.present) return "absent";
        if (_status.charging) return "charging";
        if (_status.discharging) return "discharging";
        if (_status.charge_pct >= 99u) return "full";
        return _status.inhibited ? "inhibited" : "idle";
    }

    void format_battery(usr::Vec<char>& out) const {
        out.clear();
        (void)out.fmt("ac0 online=%u", _status.ac_online ? 1u : 0u);
        if (_status.ac_power_mw > 0u) (void)out.fmt(" power=%umW", _status.ac_power_mw);
        (void)out.fmt(" path=apple-smc\n");

        if (!_status.present) {
            (void)out.fmt("battery0 state=absent path=apple-smc\n");
            return;
        }
        (void)out.fmt("battery0 state=%s percent=%u", battery_state_str(), _status.charge_pct);
        const int32_t abs_ma = _status.current_ma < 0 ? -_status.current_ma : _status.current_ma;
        if (abs_ma > 0) (void)out.fmt(" rate=%dmA", abs_ma);
        if (_status.remain_mah > 0u) (void)out.fmt(" remain=%umAh", _status.remain_mah);
        if (_status.full_mah > 0u) (void)out.fmt(" full=%umAh", _status.full_mah);
        if (_status.design_mah > 0u) (void)out.fmt(" design=%umAh", _status.design_mah);
        if (_status.voltage_mv > 0) (void)out.fmt(" volt=%dmV", _status.voltage_mv);
        if (_status.cycle_count > 0u) (void)out.fmt(" cycles=%u", _status.cycle_count);
        if (_status.temp_mc != 0) (void)out.fmt(" temp=%dC", _status.temp_mc / 1000);
        (void)out.fmt(" path=apple-smc\n");
    }

    void format_control(usr::Vec<char>& out) const {
        format_battery(out);
        (void)out.fmt("smc inhibit=%u events=%u last_event=0x%08x commands=poweroff,reboot,charge=0,charge=1\n",
                      _status.inhibited ? 1u : 0u, _event_count, _last_event);
    }

    int32_t handle_write(const abi::IpcMsg& msg, const char* data, size_t len) {
        if ((msg.client_caps & abi::kCapHwCtl) == 0) return abi::kErrPerm;
        if (static_cast<int32_t>(msg.reserved) != _ep_control) return abi::kErrPerm;

        if (cmd_matches(data, len, "poweroff") || cmd_matches(data, len, "shutdown") || cmd_matches(data, len, "halt")) {
            usr::KlogLine(_ring).s("[apple-smc-power] requesting SMC poweroff");
            return _smc.trigger_poweroff() ? static_cast<int32_t>(len) : static_cast<int32_t>(abi::kErrIo);
        }
        if (cmd_matches(data, len, "reboot") || cmd_matches(data, len, "reset")) {
            usr::KlogLine(_ring).s("[apple-smc-power] requesting SMC reboot");
            return _smc.trigger_reboot() ? static_cast<int32_t>(len) : static_cast<int32_t>(abi::kErrIo);
        }
        if (cmd_matches(data, len, "charge=0") || cmd_matches(data, len, "inhibit=1")) {
            const bool ok = _smc.set_charger_inhibit(true);
            refresh();
            return ok ? static_cast<int32_t>(len) : static_cast<int32_t>(abi::kErrIo);
        }
        if (cmd_matches(data, len, "charge=1") || cmd_matches(data, len, "inhibit=0")) {
            const bool ok = _smc.set_charger_inhibit(false);
            refresh();
            return ok ? static_cast<int32_t>(len) : static_cast<int32_t>(abi::kErrIo);
        }
        return abi::kErrInval;
    }

    void answer(const abi::IpcMsg& msg) {
        const auto op = static_cast<abi::OpCode>(msg.op);
        int32_t rc = 0;
        uintptr_t reply_data = 0u;
        uint32_t reply_len = 0u;
        char* page = nullptr;
        const bool transfer = (op == abi::OpCode::kRead || op == abi::OpCode::kWrite);
        if (transfer && msg.shm_id != 0u) {
            page = _shm.map(_ring, msg.shm_id, msg.shm_offset, msg.len);
        }

        if (transfer && msg.shm_id != 0u && !page) {
            rc = abi::kErrInval;
        } else if (op == abi::OpCode::kWrite) {
            if (!msg.shm_id && msg.len > sizeof(msg.data)) {
                rc = abi::kErrInval;
            } else {
                const char* src = page ? (page + msg.shm_offset) : msg.data;
                rc = handle_write(msg, src, msg.len);
            }
        } else if (op == abi::OpCode::kRead) {
            if (msg.file_offset == 0u) {
                if (usr::clock_us(_ring) - _read_at > kMaxAgeUs) refresh();
                if (static_cast<int32_t>(msg.reserved) == _ep_control) format_control(_text);
                else format_battery(_text);
            }
            size_t at = 0u;
            const size_t n = usr::read_window(_text.size(), msg.file_offset, msg.len, &at);
            if (page) {
                __builtin_memcpy(page + msg.shm_offset, _text.data() + at, n);
                if (n < msg.len) page[msg.shm_offset + n] = '\0';
            } else {
                reply_data = reinterpret_cast<uintptr_t>(_text.data() + at);
                reply_len = static_cast<uint32_t>(n);
            }
            rc = static_cast<int32_t>(n);
        }
        (void)usr::ring_call(_ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, reply_data,
                                                  reply_len, static_cast<uint32_t>(rc), 6));
    }

    abi::IoRing&         _ring;
    apple::Smc&          _smc;
    usr::ClientShmWindow _shm;
    usr::Vec<char>       _text;
    apple::SmcBatteryStatus _status{};
    uint64_t             _read_at = 0u;
    int32_t              _ep_battery = -1, _ep_control = -1;
    uint32_t             _event_count = 0u, _last_event = 0u;
    bool                 _valid = false;
};

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::init_heap(&ring);

    abi::PlatformDevInfo smc_info{};
    uint32_t smc_idx = 0u;
    bool found_smc = false;
    usr::for_each_platform_dev(ring, [&](uint32_t idx, const abi::PlatformDevInfo& dev) {
        smc_idx = idx;
        smc_info = dev;
        found_smc = true;
        return false;
    }, abi::kPlatformAppleSmc);
    if (!found_smc) usr::exit(ring, 0);

    abi::PlatformDevInfo mbox_info{};
    if (!find_smc_mailbox(ring, smc_idx, mbox_info)) {
        usr::KlogLine(ring).s("[apple-smc-power] no RTKit mailbox found");
        usr::exit(ring, 1);
    }

    auto* rtkit = usr::make<apple::Rtkit>();
    auto* smc = usr::make<apple::Smc>();
    if (!rtkit || !smc) usr::exit(ring, 1);

    rtkit->init(static_cast<uintptr_t>(mbox_info.mmio_va), apple::mbox_kind_from_compat(mbox_info.compat));
    rtkit->set_buf_alloc(rtkit_alloc_buf, &ring);
    if (!rtkit->boot() ||
        !smc->init(*rtkit, static_cast<uintptr_t>(smc_info.mmio_va), smc_info.mmio_size, smc_info.mmio_phys)) {
        usr::KlogLine(ring).s("[apple-smc-power] failed to initialize MacSMC");
        usr::exit(ring, 1);
    }

    void* const mem = usr::malloc(sizeof(SmcPowerService));
    if (!mem) usr::exit(ring, 1);
    auto* svc = new (mem) SmcPowerService(ring, *smc);
    svc->run();
}
