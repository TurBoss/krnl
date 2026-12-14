// Standalone isolated Bochs VBE display driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/pci.h"
#include "abi/ring.h"
#include "common/ring_client.h"
#include "drivers/fb_drv.h"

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
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kExit, 0, 0, code, 0, 99));
    for (;;) {}
}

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
        q.aux[1] = 1u << 0; // Framebuffer BAR0 write-combining
        mrc = usr::ring_call(ring, q);
        if (mrc == 0 && pinfo.present) break;
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 11));
    }
    if (mrc != 0 || !pinfo.present) drv_exit(ring, 2);

    fb::FbDev* fdev = fb::probe_bochs_vbe_pci(ring, pinfo);
    if (!fdev) drv_exit(ring, 3);

    static constexpr char kDevPath[] = "/dev/vbe0";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kDevPath),
                                                          sizeof(kDevPath) - 1, 0, 11));
    if (ep < 0) drv_exit(ring, 4);

    char info[96]{};
    size_t p = 0;
    p = usr::append_str(info, p, "drv=bochs-vbe-drv ");
    p = usr::append_uint(info, p, fdev->width);
    info[p++] = 'x';
    p = usr::append_uint(info, p, fdev->height);
    info[p++] = 'x';
    p = usr::append_uint(info, p, fdev->bpp);
    p = usr::append_str(info, p, " pitch=");
    p = usr::append_uint(info, p, fdev->pitch);
    info[p++] = '\n';
    info[p] = '\0';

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
            size_t start = 0;
            const size_t n = usr::read_window(p, msg.file_offset, msg.len, &start);
            if (msg.shm_id != 0) {
                char* dst = shm_cache.map(ring, msg.shm_id);
                if (dst) {
                    for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = info[start + i];
                    if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                    status = static_cast<int32_t>(n);
                } else {
                    status = abi::kErrNoMem;
                }
            } else {
                reply_addr = reinterpret_cast<uintptr_t>(info + start);
                reply_len = static_cast<uint32_t>(n);
                status = static_cast<int32_t>(n);
            }
        }
        has_reply = true;
        reply_req_id = msg.req_id;
        reply_status = static_cast<uint32_t>(status);
    }
}
