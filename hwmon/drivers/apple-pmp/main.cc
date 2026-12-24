// apple-pmp: Apple Silicon PMP telemetry & AOP ALS hardware-monitoring provider (/dev/hwmon/apple-pmp)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "abi/platform.h"
#include "common/apple_aop.h"
#include "common/apple_rtkit.h"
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

KRNL_MOD_NAME("apple-pmp-hwmon-drv");
KRNL_MOD_ROLE("hwmon");
KRNL_MOD_CAPS("server,hwmon");
KRNL_MOD_AUTO(1);
KRNL_MATCH_DT("apple,pmp");
KRNL_MATCH_DT("apple,t8122-pmp");
KRNL_MATCH_DT("apple,t8132-pmp");
KRNL_MATCH_DT("apple,t8142-pmp");
KRNL_MATCH_DT("apple,aop");
KRNL_MATCH_DT("apple,t8103-aop");
KRNL_MATCH_DT("apple,t8112-aop");
KRNL_MATCH_DT("apple,t8122-aop");
KRNL_MATCH_DT("apple,t8132-aop");
KRNL_MATCH_DT("apple,t8142-aop");

namespace {

constexpr char kServePath[] = "/dev/hwmon/apple-pmp";

struct PmpChanEntry {
    size_t      pmp_idx = 0u;
    hwmon::Type type    = hwmon::Type::kTemp;
    uint8_t     index   = 1u;
    char        label[24]{};
};

struct PmpHwmonState {
    abi::IoRing*          ring = nullptr;
    apple::Rtkit          pmp_rtkit{};
    apple::Pmp            pmp{};
    hwmon::Device         pmp_dev{};
    usr::Vec<PmpChanEntry> pmp_chans;
    bool                  has_pmp = false;

    apple::Rtkit          aop_rtkit{};
    apple::Aop            aop{};
    hwmon::Device         aop_dev{};
    bool                  has_aop_als = false;
};

bool map_platform_index(abi::IoRing& ring, uint32_t idx, uint32_t expected_kind, abi::PlatformDevInfo& out) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&out),
                               sizeof(out), abi::kDevMapPlatform, 102);
    q.aux[0] = idx;
    q.aux[1] = expected_kind;
    return usr::ring_call(ring, q) == 0 && out.mmio_va != 0u;
}

bool find_device_mailbox(abi::IoRing& ring, uint32_t dev_idx, const abi::PlatformDevInfo& dev,
                         abi::PlatformDevInfo& out) {
    abi::DtPhandleTarget target{};
    usr::Vec<uint32_t> cells;
    if (usr::dt_phandle(ring, dev_idx, "mboxes", "#mbox-cells", 0u, target, cells) >= 0 &&
        target.dev_index != abi::kDtNotPlatform &&
        map_platform_index(ring, target.dev_index, abi::kPlatformAppleMbox, out)) {
        return true;
    }
    if (usr::dt_phandle(ring, dev_idx, "mboxes", nullptr, 0u, target, cells) >= 0 &&
        target.dev_index != abi::kDtNotPlatform &&
        map_platform_index(ring, target.dev_index, abi::kPlatformAppleMbox, out)) {
        return true;
    }
    // Some DT bindings expose the mailbox registers directly as the node's own MMIO window.
    if (dev.mmio_va != 0u) {
        out = dev;
        return true;
    }
    return false;
}

bool rtkit_alloc_buf(void* ctx, uint8_t /*ep*/, size_t size, uint64_t* out_dva, uintptr_t* out_va) {
    auto* ring = static_cast<abi::IoRing*>(ctx);
    const uint32_t bytes = static_cast<uint32_t>((size + 4095u) & ~size_t{4095});
    uint64_t pa = 0u, va = 0u;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes ? bytes : 4096u, 0, 107);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    q.aux[1] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(*ring, q) != 0 || !pa) return false;
    if (out_dva) *out_dva = pa;
    if (out_va) *out_va = static_cast<uintptr_t>(va);
    return true;
}

bool aop_alloc_ring(void* ctx, uint8_t ep, size_t bytes, uint64_t* out_dva, uint8_t** out_va) {
    uintptr_t va = 0u;
    if (!rtkit_alloc_buf(ctx, ep, bytes, out_dva, &va) || !va) return false;
    if (out_va) *out_va = reinterpret_cast<uint8_t*>(va);
    return true;
}

apple::MboxKind select_mbox_kind(const abi::PlatformDevInfo& mbox, const abi::PlatformDevInfo& dev) {
    if (apple::mbox_kind_from_compat(mbox.compat) == apple::MboxKind::kM3V2) return apple::MboxKind::kM3V2;
    if (usr::dt_compat_is(dev, "apple,t8122-pmp") || usr::dt_compat_is(dev, "apple,t8132-pmp") ||
        usr::dt_compat_is(dev, "apple,t8142-pmp") || usr::dt_compat_is(dev, "apple,t8122-aop") ||
        usr::dt_compat_is(dev, "apple,t8132-aop") || usr::dt_compat_is(dev, "apple,t8142-aop")) {
        return apple::MboxKind::kM3V2;
    }
    return apple::MboxKind::kAscV4;
}

hwmon::Type pmp_kind_to_hwmon(apple::PmpSensorKind k) {
    switch (k) {
    case apple::PmpSensorKind::kThermal: return hwmon::Type::kTemp;
    case apple::PmpSensorKind::kPower:   return hwmon::Type::kPower;
    case apple::PmpSensorKind::kEnergy:  return hwmon::Type::kEnergy;
    }
    return hwmon::Type::kTemp;
}

void build_pmp_channels(PmpHwmonState& st) {
    uint8_t next_idx[static_cast<size_t>(hwmon::Type::kCount)]{};
    for (uint8_t& v : next_idx) v = 1u;

    const size_t n = st.pmp.channel_count();
    for (size_t i = 0; i < n; ++i) {
        const apple::PmpChannel* ch = st.pmp.channel(i);
        if (!ch) continue;
        PmpChanEntry e{};
        e.pmp_idx = i;
        e.type = pmp_kind_to_hwmon(ch->kind);
        const size_t ti = static_cast<size_t>(e.type);
        e.index = next_idx[ti];
        if (next_idx[ti] < 255u) ++next_idx[ti];
        hwmon::set_name(e.label, sizeof(e.label), ch->label);
        (void)st.pmp_chans.push(e);
    }
}

uint32_t pmp_channels(hwmon::Device& d) {
    return static_cast<uint32_t>(static_cast<PmpHwmonState*>(d.priv)->pmp_chans.size());
}

bool pmp_info(hwmon::Device& d, uint32_t i, hwmon::ChannelInfo* out) {
    const auto& st = *static_cast<PmpHwmonState*>(d.priv);
    if (i >= st.pmp_chans.size()) return false;
    const PmpChanEntry& ch = st.pmp_chans[i];
    out->type = ch.type;
    out->index = ch.index;
    hwmon::set_name(out->label, sizeof(out->label), ch.label);
    return true;
}

int32_t pmp_read(hwmon::Device& d, uint32_t i, int64_t* value) {
    auto& st = *static_cast<PmpHwmonState*>(d.priv);
    if (i >= st.pmp_chans.size()) return abi::kErrInval;
    int64_t v = 0;
    if (!st.pmp.read_channel(st.pmp_chans[i].pmp_idx, v)) return abi::kErrIo;
    *value = v;
    return hwmon::kOk;
}

constexpr hwmon::DeviceOps kPmpOps{pmp_channels, pmp_info, pmp_read};

// AOP Ambient Light Sensor exposed in millilux (milli-unit channel labeled "als-lux").
uint32_t aop_channels(hwmon::Device& d) {
    return static_cast<PmpHwmonState*>(d.priv)->has_aop_als ? 1u : 0u;
}

bool aop_info(hwmon::Device& d, uint32_t i, hwmon::ChannelInfo* out) {
    if (i != 0u || !static_cast<PmpHwmonState*>(d.priv)->has_aop_als) return false;
    out->type = hwmon::Type::kIn;
    out->index = 1u;
    hwmon::set_name(out->label, sizeof(out->label), "als-lux");
    return true;
}

int32_t aop_read(hwmon::Device& d, uint32_t i, int64_t* value) {
    auto& st = *static_cast<PmpHwmonState*>(d.priv);
    if (i != 0u || !st.has_aop_als) return abi::kErrInval;
    (void)st.aop.request_als_sample();
    (void)st.aop.poll(16u);
    const apple::AopAlsReading& als = st.aop.latest_als();
    if (!als.valid) return hwmon::kFault;
    *value = static_cast<int64_t>(als.millilux);
    return hwmon::kOk;
}

constexpr hwmon::DeviceOps kAopOps{aop_channels, aop_info, aop_read};

void text_sink(void* ctx, const char* s, size_t n) {
    auto* buf = static_cast<usr::Vec<char>*>(ctx);
    (void)buf->append(s, n);
}

[[noreturn]] void serve_hwmon(abi::IoRing& ring, PmpHwmonState& st, hwmon::Registry& reg) {
    const int32_t ep = usr::ring_call(
        ring, usr::with_mode(usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kServePath),
                                           sizeof(kServePath) - 1u, 0, 312), 0644));
    if (ep < 0) {
        usr::KlogLine(ring).s("[apple-pmp-hwmon] cannot serve ").s(kServePath);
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
            if (st.has_pmp) (void)st.pmp.refresh_sample();
            if (st.has_aop_als) (void)st.aop.poll(16u);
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

    auto* st = usr::make<PmpHwmonState>();
    if (!st) usr::exit(ring, 1);
    st->ring = &ring;

    hwmon::Registry reg;

    // 1. Discover Apple PMP (Power Management Processor) for M3/M4/M5 thermal & power telemetry.
    abi::PlatformDevInfo pmp_info{};
    uint32_t pmp_idx = 0u;
    bool found_pmp = false;
    usr::for_each_platform_dev(ring, [&](uint32_t idx, const abi::PlatformDevInfo& dev) {
        pmp_idx = idx;
        pmp_info = dev;
        found_pmp = true;
        return false;
    }, abi::kPlatformApplePmp);

    if (found_pmp) {
        abi::PlatformDevInfo mbox{};
        if (find_device_mailbox(ring, pmp_idx, pmp_info, mbox)) {
            st->pmp_rtkit.init(static_cast<uintptr_t>(mbox.mmio_va), select_mbox_kind(mbox, pmp_info));
            st->pmp_rtkit.set_buf_alloc(rtkit_alloc_buf, &ring);
            if (st->pmp_rtkit.boot() && st->pmp.init(st->pmp_rtkit)) {
                build_pmp_channels(*st);
                if (!st->pmp_chans.empty()) {
                    st->has_pmp = true;
                    st->pmp_dev.ops = &kPmpOps;
                    st->pmp_dev.priv = st;
                    hwmon::set_name(st->pmp_dev.chip, sizeof(st->pmp_dev.chip), "apple-pmp");
                    hwmon::set_name(st->pmp_dev.bus, sizeof(st->pmp_dev.bus), "rtkit");
                    st->pmp_dev.addr = hwmon::kNoAddr;
                    reg.add(st->pmp_dev);
                }
            } else {
                usr::KlogLine(ring).s("[apple-pmp-hwmon] PMP RTKit init failed");
            }
        }
    }

    // 2. Discover Apple AOP (Always-On Processor) for AFK/EPIC Ambient Light Sensor (ALS).
    abi::PlatformDevInfo aop_info{};
    uint32_t aop_idx = 0u;
    bool found_aop = false;
    usr::for_each_platform_dev(ring, [&](uint32_t idx, const abi::PlatformDevInfo& dev) {
        aop_idx = idx;
        aop_info = dev;
        found_aop = true;
        return false;
    }, abi::kPlatformAppleAop);

    if (found_aop) {
        abi::PlatformDevInfo mbox{};
        if (find_device_mailbox(ring, aop_idx, aop_info, mbox)) {
            st->aop_rtkit.init(static_cast<uintptr_t>(mbox.mmio_va), select_mbox_kind(mbox, aop_info));
            st->aop_rtkit.set_buf_alloc(rtkit_alloc_buf, &ring);
            apple::AopRingOps ring_ops{&ring, aop_alloc_ring};
            if (st->aop_rtkit.boot() && st->aop.init(st->aop_rtkit, &ring_ops)) {
                if (st->aop.has_als()) {
                    st->has_aop_als = true;
                    st->aop_dev.ops = &kAopOps;
                    st->aop_dev.priv = st;
                    hwmon::set_name(st->aop_dev.chip, sizeof(st->aop_dev.chip), "apple-aop");
                    hwmon::set_name(st->aop_dev.bus, sizeof(st->aop_dev.bus), "rtkit");
                    st->aop_dev.addr = hwmon::kNoAddr;
                    reg.add(st->aop_dev);
                }
            } else {
                usr::KlogLine(ring).s("[apple-pmp-hwmon] AOP RTKit init failed");
            }
        }
    }

    if (reg.size() == 0u) usr::exit(ring, 0);

    usr::KlogLine(ring).s("[apple-pmp-hwmon] serving ").u(static_cast<uint32_t>(st->pmp_chans.size()))
        .s(" PMP channel(s) + ").u(st->has_aop_als ? 1u : 0u).s(" AOP ALS channel on ").s(kServePath);
    serve_hwmon(ring, *st, reg);
}
