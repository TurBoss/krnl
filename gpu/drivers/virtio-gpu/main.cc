// Standalone isolated VirtIO-GPU driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/pci.h"
#include "abi/ring.h"
#include "common/ring_client.h"

namespace {

bool parse_hex_u8(const char* s, uint8_t& out) {
    uint8_t v = 0;
    for (int i = 0; i < 2; ++i) {
        const char c = s[i];
        uint8_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint8_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint8_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint8_t>(10 + c - 'A');
        else return false;
        v = static_cast<uint8_t>((v << 4) | d);
    }
    out = v;
    return true;
}

bool parse_bdf_from_args(abi::IoRing& ring, uint8_t& bus, uint8_t& dev, uint8_t& fn) {
    const int32_t afd = usr::p9_open(ring, "/proc/args", abi::kOpenRead);
    if (afd < 0) return false;
    char buf[128]{};
    const int32_t n = usr::p9_read(ring, afd, buf, sizeof(buf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(afd), 0, 0, 0, 2));
    if (n <= 0) return false;
    buf[n] = '\0';
    for (int32_t i = 0; i + 6 < n; ++i) {
        if (buf[i + 2] == ':' && buf[i + 5] == '.') {
            if (parse_hex_u8(buf + i, bus) && parse_hex_u8(buf + i + 3, dev) &&
                buf[i + 6] >= '0' && buf[i + 6] <= '7') {
                fn = static_cast<uint8_t>(buf[i + 6] - '0');
                return true;
            }
        }
    }
    return false;
}

[[noreturn]] void drv_exit(abi::IoRing& ring, uint32_t code) {
    usr::queue_exit(ring, code);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}

inline uint8_t r8(uintptr_t a) { return *reinterpret_cast<volatile uint8_t*>(a); }
inline void w8(uintptr_t a, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(a) = v; }
inline void w32(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = abi::cpu_to_le32(v); }

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    alignas(4096) static abi::IoRing ring;
    usr::ring_init(ring);

    uint8_t bus = 0, dev = 0, fn = 0;
    if (!parse_bdf_from_args(ring, bus, dev, fn)) drv_exit(ring, 1);

    const uint32_t bdf = abi::pci_encode_bdf(bus, dev, fn);
    abi::PciDevInfo pinfo{};
    int32_t mrc = abi::kErrPerm;
    for (int tries = 0; tries < 80; ++tries) {
        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                   reinterpret_cast<uintptr_t>(&pinfo),
                                   sizeof(pinfo), 3, 10);
        q.aux[0] = bdf;
        mrc = usr::ring_call(ring, q);
        if (mrc == 0 && pinfo.present) break;
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 11));
    }
    if (mrc != 0 || !pinfo.present || !pinfo.virtio.valid || abi::pci_bar_va(pinfo, pinfo.virtio.bar_idx) == 0) drv_exit(ring, 2);

    const uintptr_t cfg = abi::pci_bar_va(pinfo, pinfo.virtio.bar_idx) + pinfo.virtio.common_off;
    w8(cfg + 0x14, 0);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    w8(cfg + 0x14, 1u | 2u);
    w32(cfg + 0x08, 0); w32(cfg + 0x0C, 0);
    w32(cfg + 0x08, 1); w32(cfg + 0x0C, 1u); // VIRTIO_F_VERSION_1
    w8(cfg + 0x14, 1u | 2u | 8u);
    if ((r8(cfg + 0x14) & 8u) == 0) drv_exit(ring, 3);
    w8(cfg + 0x14, 1u | 2u | 8u | 4u);

    static constexpr char kDevPath[] = "/dev/vgpu0";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kDevPath),
                                                          sizeof(kDevPath) - 1, 0, 11));
    if (ep < 0) drv_exit(ring, 4);

    static constexpr char kInfo[] = "drv=virtio-gpu-drv hw=1\n";
    usr::ShmCache shm_cache{};
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    shm_cache.init(0x0000001000160000ULL);
#else
    shm_cache.init(0x10160000U);
#endif

    abi::IpcMsg msg{};
    bool has_reply = false;
    uint32_t reply_req_id = 0;
    uint32_t reply_status = 0;
    uintptr_t reply_addr = 0;
    uint32_t reply_len = 0;
    for (;;) {
        const int32_t r = usr::ipc_reply_and_recv(ring, abi::kIpcRecvAny, &msg,
                                                  has_reply, reply_req_id, reply_status,
                                                  reply_addr, reply_len);
        has_reply = false;
        reply_addr = 0;
        reply_len = 0;
        if (r <= 0) continue;

        int32_t status = abi::kErrOk;
        if (msg.op == static_cast<uint32_t>(abi::OpCode::kOpen)) {
            status = 1;
        } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            const size_t ilen = sizeof(kInfo) - 1;
            size_t start = 0;
            const size_t n = usr::read_window(ilen, msg.file_offset, msg.len, &start);
            if (msg.shm_id != 0) {
                char* dst = shm_cache.map(ring, msg.shm_id);
                if (dst) {
                    for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = kInfo[start + i];
                    if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                    status = static_cast<int32_t>(n);
                } else {
                    status = abi::kErrNoMem;
                }
            } else {
                reply_addr = reinterpret_cast<uintptr_t>(kInfo + start);
                reply_len = static_cast<uint32_t>(n);
                status = static_cast<int32_t>(n);
            }
        }
        has_reply = true;
        reply_req_id = msg.req_id;
        reply_status = static_cast<uint32_t>(status);
    }
}
