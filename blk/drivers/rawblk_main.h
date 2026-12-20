// Shared entry template for standalone isolated block driver servers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/pci_client.h"
#include "drivers/blk_drv.h"

namespace blk {

// Shared standalone isolated block driver server harness.
// Spawned dynamically by devmgr with ONLY kCapServer (no global kCapBlk);
// hardware MMIO/PIO, DMA, and IRQ are authorized solely via per-device PCI ownership.
using PciBlkProbeFn = BlkDev* (*)(abi::IoRing&, const abi::PciDevInfo&);

[[noreturn]] inline void run_rawblk_driver(PciBlkProbeFn probe_fn) {
    abi::IoRing ring;
    usr::ring_init(ring);

    uint32_t bdf = 0;
    if (!usr::pci_parse_arg(ring, bdf)) {
        usr::queue_exit(ring, 1);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    abi::PciDevInfo pinfo{};
    if (!usr::pci_map_retry(ring, bdf, pinfo)) {
        usr::queue_exit(ring, 2);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    BlkDev* dev = probe_fn(ring, pinfo);
    if (!dev) {
        usr::queue_exit(ring, 3);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    static constexpr char kPath[] = "/dev/rawblk0";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kPath),
                                                          sizeof(kPath) - 1, 0, 14));
    if (ep < 0) {
        usr::queue_exit(ring, 4);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    usr::ShmVaMap shm_cache{};
    abi::IpcMsg msg{};
    bool has_reply = false;
    uint32_t reply_req_id = 0;
    uint32_t reply_status = 0;

    for (;;) {
        const int32_t r = usr::ipc_reply_and_recv(ring, static_cast<uint32_t>(ep), &msg,
                                                  has_reply, reply_req_id, reply_status);
        has_reply = false;
        if (r <= 0) continue;

        int32_t rc = abi::kErrInval;
        const bool is_read = (msg.op == static_cast<uint32_t>(abi::OpCode::kRead));
        const bool is_write = (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite));
        if (msg.op == static_cast<uint32_t>(abi::OpCode::kClose)) {
            rc = abi::kErrOk;
        } else if ((is_read || is_write) && msg.shm_id != 0 && msg.len > 0 && msg.len <= 4096 &&
                   msg.shm_offset <= 4096u && msg.len <= 4096u - msg.shm_offset &&
                   (msg.file_offset & 511u) == 0) {
            const uint64_t lba = msg.file_offset >> 9;
            bool done = false;
            if (dev->io_direct_batch && shm_cache.map(ring, msg.shm_id)) { // the pin ends with the mapping
                uint64_t shm_pa = 0;
                abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, msg.shm_id, 0, msg.len, 1, 21);
                pin.offset = msg.shm_offset;
                pin.aux[0] = reinterpret_cast<uintptr_t>(&shm_pa);
                if (usr::ring_call(ring, pin) == 0 && shm_pa != 0) {
                    DirectReq req{is_write, lba, shm_pa, msg.len, msg.req_id};
                    blk_mb();
                    done = dev->io_direct_batch(dev, ring, &req, 1);
                    if (!done) shm_cache.entry(msg.shm_id)->owner = msg.client_id; // the disk may still write there
                    blk_mb();
                }
            }
            if (!done) {
                char* base = shm_cache.map(ring, msg.shm_id);
                if (base) {
                    char* target = base + msg.shm_offset;
                    blk_mb();
                    done = is_write ? dev->write_sector(dev, ring, lba, target, msg.len)
                                    : dev->read_sector(dev, ring, lba, target, msg.len);
                    blk_mb();
                }
            }
            rc = done ? static_cast<int32_t>(msg.len) : abi::kErrInval;
        }
        has_reply = true;
        reply_req_id = msg.req_id;
        reply_status = static_cast<uint32_t>(rc);
    }
}

} // namespace blk
