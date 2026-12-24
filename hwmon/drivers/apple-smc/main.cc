// apple-smc: Apple Silicon MacSMC hardware-monitoring provider (/dev/hwmon/apple-smc)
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
#if __has_include("hwmon/core/hwmon.h")
#include "hwmon/core/hwmon.h"
#else
#include "core/hwmon.h"
#endif
#include "usr/usr.h"

KRNL_MOD_NAME("apple-smc-hwmon-drv");
KRNL_MOD_ROLE("hwmon");
KRNL_MOD_CAPS("server,hwmon");
KRNL_MOD_AUTO(1);
KRNL_MATCH_DT("apple,smc");

namespace {

constexpr char kServePath[] = "/dev/hwmon/apple-smc";

struct SensorChan {
    uint32_t          key = 0u;
    apple::SmcKeyInfo info{};
    hwmon::Type       type = hwmon::Type::kTemp;
    uint8_t           index = 1u;
    int64_t           scale = 1000;
    char              label[24]{};
};

struct SmcHwmon {
    abi::IoRing*        ring = nullptr;
    apple::Rtkit        rtkit;
    apple::Smc          smc;
    hwmon::Device       dev;
    usr::Vec<SensorChan> chans;
};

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
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes ? bytes : 4096u, 0, 105);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    q.aux[1] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(*ring, q) != 0 || !pa) return false;
    if (out_dva) *out_dva = pa;
    if (out_va) *out_va = static_cast<uintptr_t>(va);
    return true;
}

bool is_numeric_type(uint32_t t) {
    return t == apple::kSmcTypeFlt || t == apple::kSmcTypeSp78 ||
           t == apple::kSmcTypeUi8 || t == apple::kSmcTypeSi8  ||
           t == apple::kSmcTypeUi16 || t == apple::kSmcTypeSi16 ||
           t == apple::kSmcTypeUi32 || t == apple::kSmcTypeSi32;
}

bool classify_key(uint32_t key, const apple::SmcKeyInfo& info, hwmon::Type& out_type, int64_t& out_scale) {
    if (!is_numeric_type(info.type)) return false;
    const char c0 = static_cast<char>((key >> 24) & 0xFFu);
    const char c1 = static_cast<char>((key >> 16) & 0xFFu);
    const char c2 = static_cast<char>((key >> 8) & 0xFFu);
    const char c3 = static_cast<char>(key & 0xFFu);

    if (c0 == 'T' && (info.type == apple::kSmcTypeFlt || info.type == apple::kSmcTypeSp78)) {
        out_type = hwmon::Type::kTemp;
        out_scale = 1000; // C -> mC
        return true;
    }
    if (c0 == 'V' && (info.type == apple::kSmcTypeFlt || info.type == apple::kSmcTypeSp78)) {
        out_type = hwmon::Type::kIn;
        out_scale = 1000; // V -> mV
        return true;
    }
    if (c0 == 'I' && (info.type == apple::kSmcTypeFlt || info.type == apple::kSmcTypeSp78)) {
        out_type = hwmon::Type::kCurr;
        out_scale = 1000; // A -> mA
        return true;
    }
    if (c0 == 'P' && (info.type == apple::kSmcTypeFlt || info.type == apple::kSmcTypeSp78)) {
        out_type = hwmon::Type::kPower;
        out_scale = 1000000; // W -> uW
        return true;
    }
    if (c0 == 'F' && c1 >= '0' && c1 <= '9' &&
        ((c2 == 'A' && c3 == 'c') || (c2 == 'M' && (c3 == 'n' || c3 == 'x')))) {
        out_type = hwmon::Type::kFan;
        out_scale = 1; // RPM
        return true;
    }
    return false;
}

void enumerate_sensors(SmcHwmon& hw) {
    uint8_t next_idx[static_cast<size_t>(hwmon::Type::kCount)]{};
    for (uint8_t& v : next_idx) v = 1u;

    auto add_key = [&](uint32_t key) {
        // Avoid duplicates if fan probing overlaps enumeration.
        for (const SensorChan& existing : hw.chans) {
            if (existing.key == key) return;
        }
        apple::SmcKeyInfo info{};
        if (!hw.smc.get_key_info(key, info)) return;
        hwmon::Type type = hwmon::Type::kTemp;
        int64_t scale = 1000;
        if (!classify_key(key, info, type, scale)) return;

        SensorChan ch{};
        ch.key = key;
        ch.info = info;
        ch.type = type;
        const size_t ti = static_cast<size_t>(type);
        ch.index = next_idx[ti];
        if (next_idx[ti] < 255u) ++next_idx[ti];
        ch.scale = scale;

        char name[5]{};
        apple::fourcc_to_str(key, name);
        hwmon::set_name(ch.label, sizeof(ch.label), name);
        (void)hw.chans.push(ch);
    };

    uint32_t count = 0u;
    if (hw.smc.key_count(count)) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t key = 0u;
            if (!hw.smc.get_key_by_index(i, key)) continue;
            add_key(key);
        }
    }

    // Explicitly probe fan channels F0Ac/F0Mn/F0Mx.. in case #KEY enumeration is partial.
    uint8_t fans = 0u;
    if (!hw.smc.read_fan_count(fans)) fans = 2u;
    if (fans > 8u) fans = 8u;
    for (uint8_t f = 0; f < fans; ++f) {
        const char d = static_cast<char>('0' + f);
        add_key(apple::fourcc('F', d, 'A', 'c'));
        add_key(apple::fourcc('F', d, 'M', 'n'));
        add_key(apple::fourcc('F', d, 'M', 'x'));
    }
}

uint32_t smc_channels(hwmon::Device& d) {
    return static_cast<uint32_t>(static_cast<SmcHwmon*>(d.priv)->chans.size());
}

bool smc_info(hwmon::Device& d, uint32_t i, hwmon::ChannelInfo* out) {
    const auto& hw = *static_cast<SmcHwmon*>(d.priv);
    if (i >= hw.chans.size()) return false;
    const SensorChan& ch = hw.chans[i];
    out->type = ch.type;
    out->index = ch.index;
    hwmon::set_name(out->label, sizeof(out->label), ch.label);
    return true;
}

int32_t smc_read(hwmon::Device& d, uint32_t i, int64_t* value) {
    auto& hw = *static_cast<SmcHwmon*>(d.priv);
    if (i >= hw.chans.size()) return abi::kErrInval;
    const SensorChan& ch = hw.chans[i];
    int64_t v = 0;
    if (!hw.smc.read_numeric_scaled(ch.key, ch.info, ch.scale, v)) return abi::kErrIo;
    *value = v;
    return hwmon::kOk;
}

constexpr hwmon::DeviceOps kOps{smc_channels, smc_info, smc_read};

void text_sink(void* ctx, const char* s, size_t n) {
    auto* buf = static_cast<usr::Vec<char>*>(ctx);
    (void)buf->append(s, n);
}

[[noreturn]] void serve_hwmon(abi::IoRing& ring, hwmon::Registry& reg) {
    const int32_t ep = usr::ring_call(
        ring, usr::with_mode(usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kServePath),
                                           sizeof(kServePath) - 1u, 0, 310), 0644));
    if (ep < 0) {
        usr::KlogLine(ring).s("[apple-smc-hwmon] cannot serve ").s(kServePath);
        usr::exit(ring, 1);
    }

    usr::ClientShmWindow shm;
    usr::Vec<char> snap;
    abi::IpcMsg msg{};
    bool has_reply = false;
    uint32_t reply_id = 0u, reply_status = 0u, reply_len = 0u;
    uintptr_t reply_addr = 0u;

    for (;;) {
        const int32_t r = usr::ipc_reply_and_recv(ring, static_cast<uint32_t>(ep), &msg,
                                                  has_reply, reply_id, reply_status, reply_addr, reply_len);
        has_reply = false;
        reply_addr = 0u;
        reply_len = 0u;
        if (r <= 0) continue;

        has_reply = true;
        reply_id = msg.req_id;
        reply_status = 0u;

        if (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite)) {
            reply_status = static_cast<uint32_t>(abi::kErrPerm);
            continue;
        }
        if (msg.op != static_cast<uint32_t>(abi::OpCode::kRead)) continue;

        if (msg.file_offset == 0u) {
            snap.clear();
            hwmon::format(reg, text_sink, &snap);
        }
        if (msg.shm_id != 0u) {
            char* page = shm.map(ring, msg.shm_id, msg.shm_offset, msg.len);
            if (!page) {
                reply_status = static_cast<uint32_t>(abi::kErrInval);
                continue;
            }
            const size_t n = hwmon::read_slice(snap.data(), snap.size(), msg.file_offset,
                                               page + msg.shm_offset, msg.len);
            reply_status = static_cast<uint32_t>(n);
        } else {
            size_t at = 0u;
            const size_t n = usr::read_window(snap.size(), msg.file_offset, msg.len, &at);
            reply_addr = reinterpret_cast<uintptr_t>(snap.data() + at);
            reply_len = static_cast<uint32_t>(n);
            reply_status = static_cast<uint32_t>(n);
        }
    }
}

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
        usr::KlogLine(ring).s("[apple-smc-hwmon] no RTKit mailbox found");
        usr::exit(ring, 1);
    }

    auto* hw = usr::make<SmcHwmon>();
    if (!hw) usr::exit(ring, 1);
    hw->ring = &ring;
    hw->rtkit.init(static_cast<uintptr_t>(mbox_info.mmio_va), apple::mbox_kind_from_compat(mbox_info.compat));
    hw->rtkit.set_buf_alloc(rtkit_alloc_buf, &ring);

    if (!hw->rtkit.boot() ||
        !hw->smc.init(hw->rtkit, static_cast<uintptr_t>(smc_info.mmio_va), smc_info.mmio_size, smc_info.mmio_phys)) {
        usr::KlogLine(ring).s("[apple-smc-hwmon] failed to initialize MacSMC");
        usr::exit(ring, 1);
    }

    enumerate_sensors(*hw);
    if (hw->chans.empty()) {
        usr::KlogLine(ring).s("[apple-smc-hwmon] no sensor keys discovered");
        usr::exit(ring, 0);
    }

    hw->dev.ops = &kOps;
    hw->dev.priv = hw;
    hwmon::set_name(hw->dev.chip, sizeof(hw->dev.chip), "apple-smc");
    hwmon::set_name(hw->dev.bus, sizeof(hw->dev.bus), "rtkit");
    hw->dev.addr = hwmon::kNoAddr;

    hwmon::Registry reg;
    reg.add(hw->dev);

    usr::KlogLine(ring).s("[apple-smc-hwmon] serving ").u(static_cast<uint32_t>(hw->chans.size()))
        .s(" sensor(s) on ").s(kServePath);
    serve_hwmon(ring, reg);
}
