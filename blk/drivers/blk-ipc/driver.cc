// IPC proxy block driver delegating I/O to standalone block driver servers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/blk_drv.h"

namespace blk {
namespace {

constexpr uint32_t kIpcShmBytes = 65536u;   // 64 KiB bounce buffer for cached/unaligned transfers
constexpr uint32_t kIpcDirectMax = 262144u; // up to 256 KiB zero-copy client SHM passthrough

struct BlkIpcDev {
    BlkDev base;
    int32_t fd = -1;
    uint32_t shm_id = 0;
    uintptr_t shm_va = 0;
};

BlkIpcDev g_blk_ipc{};

bool ipc_io_direct_shm(BlkDev* self, abi::IoRing& ring, bool is_write, uint64_t sector,
                       uint32_t shm_id, uint32_t shm_offset, uint32_t byte_len) {
    auto* d = reinterpret_cast<BlkIpcDev*>(self);
    if (d->fd < 0 || shm_id == 0 || byte_len == 0 || byte_len > kIpcDirectMax) return false;
    abi::Sqe q = usr::make_sqe(is_write ? abi::OpCode::kWrite : abi::OpCode::kRead,
                               static_cast<uint32_t>(d->fd), 0, byte_len, 0, is_write ? 148u : 147u);
    q.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
    q.aux[0] = shm_id;
    q.offset = shm_offset;
    q.aux[1] = sector * (d->base.sector_size ? d->base.sector_size : 512u);
    return usr::call_service(ring, q) == static_cast<int32_t>(byte_len);
}

bool ipc_read_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) {
    auto* d = reinterpret_cast<BlkIpcDev*>(self);
    if (d->fd < 0 || d->shm_id == 0 || len == 0 || len > kIpcShmBytes) return false;
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(d->fd),
                                0, static_cast<uint32_t>(len), 0, 145);
    rd.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
    rd.aux[0] = d->shm_id;
    rd.offset = 0;
    rd.aux[1] = sector * (d->base.sector_size ? d->base.sector_size : 512u);
    if (usr::call_service(ring, rd) != static_cast<int32_t>(len)) return false;
    __builtin_memcpy(out_buf, reinterpret_cast<const char*>(d->shm_va), len);
    return true;
}

bool ipc_write_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) {
    auto* d = reinterpret_cast<BlkIpcDev*>(self);
    if (d->fd < 0 || d->shm_id == 0 || len == 0 || len > kIpcShmBytes) return false;
    __builtin_memcpy(reinterpret_cast<char*>(d->shm_va), in_buf, len);
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(d->fd),
                                0, static_cast<uint32_t>(len), 0, 146);
    wr.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
    wr.aux[0] = d->shm_id;
    wr.offset = 0;
    wr.aux[1] = sector * (d->base.sector_size ? d->base.sector_size : 512u);
    return usr::call_service(ring, wr) == static_cast<int32_t>(len);
}

bool ipc_sync(BlkDev* self, abi::IoRing& ring) {
    auto* d = reinterpret_cast<BlkIpcDev*>(self);
    if (d->fd < 0) return false;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(d->fd), 0, 0, 0, 149);
    q.flags = abi::kSqeFlagWaitReply;
    return usr::call_service(ring, q) >= 0;
}

} // namespace

BlkDev* probe_blk_ipc(abi::IoRing& ring) {
    const int32_t fd = usr::p9_open(ring, "/dev/rawblk0", abi::kOpenRead | abi::kOpenWrite);
    if (fd < 0) return nullptr;
    const int32_t sid = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kIpcShmBytes, 0, 142));
    if (sid <= 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 143));
        return nullptr;
    }
    const uintptr_t va = usr::shm_map(ring, static_cast<uint32_t>(sid), kIpcShmBytes);
    if (va == 0) {
        usr::shm_unmap(ring, static_cast<uint32_t>(sid));
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 143));
        return nullptr;
    }
    auto& d = g_blk_ipc;
    d = BlkIpcDev{};
    d.fd = fd;
    d.shm_id = static_cast<uint32_t>(sid);
    d.shm_va = va;
    d.base.name = "blk-ipc";
    d.base.max_copy_bytes = kIpcShmBytes;
    d.base.max_dma_bytes = kIpcShmBytes;
    d.base.read_sector = ipc_read_sector;
    d.base.write_sector = ipc_write_sector;
    d.base.io_direct_shm = ipc_io_direct_shm;
    d.base.sync = ipc_sync;
    return &d.base;
}

} // namespace blk
