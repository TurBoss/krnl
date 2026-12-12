// Standalone isolated xHCI HID driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/pci.h"
#include "abi/ring.h"
#include "common/ring_client.h"
#include "drivers/hid_drv.h"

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
    if (!parse_bdf_from_args(ring, bus, dev, fn)) {
        drv_exit(ring, 1);
    }

    // Wait briefly for devmgr to finish binding owner_pid, then query + map BAR0 via kDevMap(op=3).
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
    if (mrc != 0 || !pinfo.present) {
        drv_exit(ring, 2);
    }

    hid::HidDev* hdev = hid::probe_xhci_pci(ring, pinfo);
    if (!hdev) {
        drv_exit(ring, 3);
    }

    uint8_t kbd_slot = 0, mouse_slot = 0;
    hid::xhci_slot_info(hdev, &kbd_slot, &mouse_slot);

    static constexpr char kDevPath[] = "/dev/xhci0";
    static constexpr char kEvPath[]  = "/dev/xhci0/ev";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kDevPath),
                                                          sizeof(kDevPath) - 1, 0, 11));
    const int32_t ep_ev = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                             reinterpret_cast<uintptr_t>(kEvPath),
                                                             sizeof(kEvPath) - 1, 0, 12));
    if (ep < 0 || ep_ev < 0) {
        drv_exit(ring, 4);
    }

    char info[96]{};
    size_t p = 0;
    p = usr::append_str(info, p, "drv=xhci-drv kbd=");
    p = usr::append_uint(info, p, kbd_slot);
    p = usr::append_str(info, p, " mouse=");
    p = usr::append_uint(info, p, mouse_slot);
    p = usr::append_str(info, p, "\n");
    info[p] = '\0';

    struct EvQueue {
        abi::InputEvent buf[32]{};
        size_t count = 0;
    } evq{};
    auto push_ev = [](void* ctx, const abi::InputEvent& ev) {
        auto* q = static_cast<EvQueue*>(ctx);
        if (q->count < 32) q->buf[q->count++] = ev;
    };
    const hid::EventSink sink{push_ev, push_ev, &evq};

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

        const int32_t msg_ep = static_cast<int32_t>(msg.reserved);
        int32_t status = abi::kErrOk;
        if (msg.op == static_cast<uint32_t>(abi::OpCode::kOpen)) {
            status = 1;
        } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            if (msg_ep == ep_ev) {
                if (hdev->poll_hw) hdev->poll_hw(hdev, ring, sink);
                const size_t avail_bytes = evq.count * sizeof(abi::InputEvent);
                const size_t n = (msg.len < avail_bytes) ? (msg.len - (msg.len % sizeof(abi::InputEvent))) : avail_bytes;
                if (n > 0 && msg.shm_id != 0) {
                    char* dst = shm_cache.map(ring, msg.shm_id);
                    if (dst) {
                        const auto* src = reinterpret_cast<const char*>(evq.buf);
                        for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = src[i];
                        const size_t popped = n / sizeof(abi::InputEvent);
                        for (size_t i = popped; i < evq.count; ++i) evq.buf[i - popped] = evq.buf[i];
                        evq.count -= popped;
                        status = static_cast<int32_t>(n);
                    } else {
                        status = abi::kErrNoMem;
                    }
                } else {
                    status = 0;
                }
            } else if (msg.file_offset >= p) {
                status = 0;
            } else {
                const size_t avail = p - msg.file_offset;
                const size_t n = (msg.len < avail) ? msg.len : avail;
                if (msg.shm_id != 0) {
                    char* dst = shm_cache.map(ring, msg.shm_id);
                    if (dst) {
                        for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = info[msg.file_offset + i];
                        status = static_cast<int32_t>(n);
                    } else {
                        status = abi::kErrNoMem;
                    }
                } else {
                    reply_addr = reinterpret_cast<uintptr_t>(info + msg.file_offset);
                    reply_len = static_cast<uint32_t>(n);
                    status = static_cast<int32_t>(n);
                }
            }
        } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kClose)) {
            status = 0;
        } else {
            status = abi::kErrInval;
        }
        has_reply = true;
        reply_req_id = msg.req_id;
        reply_status = static_cast<uint32_t>(status);
    }
}
