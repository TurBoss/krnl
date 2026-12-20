// Raspberry Pi 4B (BCM2711) thermal and ARM CPUFreq userspace server (/dev/thermal, /dev/cpufreq)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "abi/ring.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "common/ring_client.h"
#include "common/shm_map.h"

namespace {

constexpr uint32_t kMboxRead   = 0x00u;
constexpr uint32_t kMboxStatus = 0x18u;
constexpr uint32_t kMboxWrite  = 0x20u;
constexpr uint32_t kMboxFull   = 0x80000000u;
constexpr uint32_t kMboxEmpty  = 0x40000000u;
constexpr uint8_t  kMboxPropCh = 8u;
constexpr uint32_t kVcBusAlias = 0xC0000000u;

constexpr uint32_t kTagGetClockRate    = 0x00030002u;
constexpr uint32_t kTagGetMaxClockRate = 0x00030004u;
constexpr uint32_t kTagGetTemperature  = 0x00030006u;
constexpr uint32_t kTagGetMinClockRate = 0x00030007u;
constexpr uint32_t kTagGetMaxTemp      = 0x0003000Au;
constexpr uint32_t kTagSetClockRate    = 0x00038002u;
constexpr uint32_t kClockArm           = 3u;

struct BcmMbox {
    uintptr_t mmio_va = 0;
    volatile uint32_t* buf = nullptr;
    uint64_t pa = 0;

    bool call() const {
        if (!mmio_va || !buf || pa >= 0x40000000ULL) return false;
        usr::io_mb();
        const uint32_t msg = ((static_cast<uint32_t>(pa) | kVcBusAlias) & ~0xFu) | (kMboxPropCh & 0xFu);
        for (uint32_t i = 0; i < 200000u; ++i) {
            if ((usr::mmio_le_r32(mmio_va + kMboxStatus) & kMboxFull) == 0u) break;
        }
        if (usr::mmio_le_r32(mmio_va + kMboxStatus) & kMboxFull) return false;
        usr::mmio_le_w32(mmio_va + kMboxWrite, msg);
        usr::io_mb();

        for (uint32_t tries = 0; tries < 400000u; ++tries) {
            if (usr::mmio_le_r32(mmio_va + kMboxStatus) & kMboxEmpty) continue;
            if (usr::mmio_le_r32(mmio_va + kMboxRead) == msg) {
                usr::io_mb();
                return buf[1] == 0x80000000u;
            }
        }
        return false;
    }

    uint32_t query_u32(uint32_t tag, uint32_t id) const {
        buf[0] = 8u * 4u;
        buf[1] = 0u;
        buf[2] = tag;
        buf[3] = 8u;
        buf[4] = 4u;
        buf[5] = id;
        buf[6] = 0u;
        buf[7] = 0u;
        return call() ? buf[6] : 0u;
    }

    uint32_t set_arm_clock_hz(uint32_t hz) const {
        buf[0] = 9u * 4u;
        buf[1] = 0u;
        buf[2] = kTagSetClockRate;
        buf[3] = 12u;
        buf[4] = 12u;
        buf[5] = kClockArm;
        buf[6] = hz;
        buf[7] = 0u; // skip_turbo = 0
        buf[8] = 0u;
        return call() ? buf[6] : 0u;
    }
};

struct Buf {
    char data[256]{};
    size_t len = 0;
    void s(const char* t) {
        while (t && *t && len + 1 < sizeof(data)) data[len++] = *t++;
    }
    void u(uint32_t v) {
        char tmp[16];
        size_t n = 0;
        do { tmp[n++] = static_cast<char>('0' + v % 10u); v /= 10u; } while (v && n < sizeof(tmp));
        while (n > 0 && len + 1 < sizeof(data)) data[len++] = tmp[--n];
    }
    void c(char ch) {
        if (len + 1 < sizeof(data)) data[len++] = ch;
    }
};

int32_t copy_reply(const Buf& b, const abi::IpcMsg& msg, char* shm_buf) {
    if (!shm_buf) return abi::kErrInval;
    if (msg.file_offset >= b.len) return 0;
    size_t avail = b.len - static_cast<size_t>(msg.file_offset);
    if (avail > msg.len) avail = msg.len;
    for (size_t i = 0; i < avail; ++i) shm_buf[i] = b.data[msg.file_offset + i];
    return static_cast<int32_t>(avail);
}

bool parse_freq_hz(const char* p, size_t n, uint32_t* out_hz) {
    size_t i = 0;
    while (i < n && (p[i] == ' ' || p[i] == '\t')) ++i;
    if (i >= n || p[i] < '0' || p[i] > '9') return false;
    uint64_t v = 0;
    while (i < n && p[i] >= '0' && p[i] <= '9') {
        v = v * 10u + static_cast<uint64_t>(p[i] - '0');
        if (v > 0xFFFFFFFFULL) return false;
        ++i;
    }
    if (i < n && (p[i] == 'M' || p[i] == 'm')) {
        v *= 1000000ULL;
        ++i;
    } else if (i < n && (p[i] == 'K' || p[i] == 'k')) {
        v *= 1000ULL;
        ++i;
    }
    if (v == 0 || v > 0xFFFFFFFFULL) return false;
    *out_hz = static_cast<uint32_t>(v);
    return true;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::init_heap(&ring);

    abi::PlatformDevInfo thermal_dev{};
    bool found = false;
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& dev) {
        if (dev.kind == abi::kPlatformBcmThermal && dev.mmio_va && dev.mmio_size >= 0x40u) {
            thermal_dev = dev;
            found = true;
            return false;
        }
        return true;
    }, abi::kPlatformBcmThermal);

    if (!found) usr::exit(ring, 0);

    uint64_t dma_pa = 0;
    uint64_t dma_va = 0;
    abi::Sqe dma = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, 4096u, 0, 140);
    dma.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    dma.aux[1] = reinterpret_cast<uintptr_t>(&dma_va);
    if (usr::ring_call(ring, dma) != 0 || !dma_pa || !dma_va || dma_pa >= 0x40000000ULL) {
        usr::exit(ring, 1);
    }

    BcmMbox mbox{};
    mbox.mmio_va = static_cast<uintptr_t>(thermal_dev.mmio_va);
    mbox.buf     = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(dma_va));
    mbox.pa      = dma_pa;

    static constexpr char kThermalPath[] = "/dev/thermal";
    static constexpr char kCpufreqPath[] = "/dev/cpufreq";
    const int32_t ep_thermal = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                                  reinterpret_cast<uintptr_t>(kThermalPath),
                                                                  sizeof(kThermalPath) - 1, 0, 20));
    const int32_t ep_cpufreq = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                                  reinterpret_cast<uintptr_t>(kCpufreqPath),
                                                                  sizeof(kCpufreqPath) - 1, 0, 21));
    if (ep_thermal < 0 || ep_cpufreq < 0) usr::exit(ring, 1);

    const uint32_t t0 = mbox.query_u32(kTagGetTemperature, 0u);
    const uint32_t f0 = mbox.query_u32(kTagGetClockRate, kClockArm);
    usr::KlogLine(ring).s("bcm-ctl: temp=").u(t0 / 1000u).s("C arm=").u(f0 / 1000000u).s("MHz");

    usr::ShmVaMap shm{};
    abi::IpcMsg msg{};
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv, abi::kIpcRecvAny,
                                                             reinterpret_cast<uintptr_t>(&msg), sizeof(msg), 0, 22));
        if (r <= 0) continue;

        const int32_t ep = static_cast<int32_t>(msg.reserved & 0xFFFFu);
        const auto op = static_cast<abi::OpCode>(msg.op);
        char* shm_base = (msg.shm_id && msg.shm_offset <= 4096u && msg.len <= 4096u - msg.shm_offset)
                             ? shm.map(ring, msg.shm_id) : nullptr;
        char* shm_buf = shm_base ? shm_base + msg.shm_offset : nullptr;
        int32_t status = abi::kErrNotImpl;

        if (op == abi::OpCode::kOpen || op == abi::OpCode::kClose || op == abi::OpCode::kStat) {
            status = 0;
        } else if (ep == ep_thermal && op == abi::OpCode::kRead) {
            const uint32_t cur = mbox.query_u32(kTagGetTemperature, 0u);
            const uint32_t hi  = mbox.query_u32(kTagGetMaxTemp, 0u);
            Buf b;
            b.s("temp_mc="); b.u(cur);
            b.s(" max_mc="); b.u(hi);
            b.s(" temp_c="); b.u(cur / 1000u); b.c('.'); b.u((cur % 1000u) / 100u); b.c('\n');
            status = copy_reply(b, msg, shm_buf);
        } else if (ep == ep_cpufreq && op == abi::OpCode::kRead) {
            const uint32_t cur = mbox.query_u32(kTagGetClockRate, kClockArm);
            const uint32_t lo  = mbox.query_u32(kTagGetMinClockRate, kClockArm);
            const uint32_t hi  = mbox.query_u32(kTagGetMaxClockRate, kClockArm);
            Buf b;
            b.s("cur_hz="); b.u(cur);
            b.s(" min_hz="); b.u(lo);
            b.s(" max_hz="); b.u(hi);
            b.c('\n');
            status = copy_reply(b, msg, shm_buf);
        } else if (ep == ep_cpufreq && op == abi::OpCode::kWrite) {
            const char* src = shm_buf ? shm_buf : (msg.shm_id || msg.len > sizeof(msg.data) ? nullptr : msg.data);
            uint32_t target_hz = 0;
            if (msg.client_uid != 0u) {
                status = abi::kErrPerm;
            } else if (!src || !parse_freq_hz(src, msg.len, &target_hz)) {
                status = abi::kErrInval;
            } else {
                const uint32_t lo = mbox.query_u32(kTagGetMinClockRate, kClockArm);
                const uint32_t hi = mbox.query_u32(kTagGetMaxClockRate, kClockArm);
                if (lo && target_hz < lo) target_hz = lo;
                if (hi && target_hz > hi) target_hz = hi;
                status = mbox.set_arm_clock_hz(target_hz) ? static_cast<int32_t>(msg.len) : abi::kErrIo;
            }
        }

        abi::Sqe rep = usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0, 0, 23);
        rep.aux[0] = static_cast<uint64_t>(static_cast<int64_t>(status));
        usr::ring_call(ring, rep);
    }
}
