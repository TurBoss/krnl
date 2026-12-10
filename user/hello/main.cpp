#include "../common/ring_client.hpp"

namespace {

uintptr_t client_shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000080000ULL;
#else
    return 0x10080000U;
#endif
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t task_id) {
    abi::IoRing ring;
    usr::ring_init(ring);

    // Verify capability enforcement: unprivileged client cannot call kDevMap.
    abi::ConsoleDevInfo dev{};
    const int32_t cap_check = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                                                 reinterpret_cast<uintptr_t>(&dev),
                                                                 sizeof(dev), 0, 99));

    int32_t cons_fd = abi::kErrNoEnt;
    while (cons_fd < 0) {
        cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);
    }
    const int32_t ticks_fd = usr::p9_open(ring, "/dev/ticks", abi::kOpenRead);

    // Allocate & map a 4 KiB shared-memory page for zero-copy IPC writes to cons-srv.
    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 0, 0, 10));
    const uintptr_t shm_va = client_shm_va();
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id), shm_va, 4096, 0, 11));

    char* shm_buf = reinterpret_cast<char*>(shm_va);
    size_t pos = 0;
    pos = usr::append_str(shm_buf, pos, "[user #");
    pos = usr::append_uint(shm_buf, pos, task_id);
    pos = usr::append_str(shm_buf, pos, "] Hello via zero-copy SHM IPC! (dev_map=");
    pos = usr::append_str(shm_buf, pos, (cap_check == abi::kErrPerm) ? "EPERM" : "ERR");
    pos = usr::append_str(shm_buf, pos, ")\n");

    abi::Sqe zc = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cons_fd),
                                0, static_cast<uint32_t>(pos), 0, 12);
    zc.flags = abi::kSqeFlagShm;
    zc.aux[0] = static_cast<uint64_t>(shm_id);
    zc.offset = 0;
    usr::ring_push(ring, zc);
    abi::sys_ring_enter(&ring, 0);
    abi::Cqe cqe;
    while (usr::ring_pop_cqe(ring, cqe)) {
    }

    uint64_t ticks = 0;
    while (ticks < 4) {
        usr::p9_read(ring, ticks_fd, &ticks, sizeof(ticks));
    }

    // Open /disk0 (Plan 9 bind -> /dev/blk0 -> user-space VirtIO blk-srv) and read sector 0 zero-copy.
    int32_t blk_fd = abi::kErrNoEnt;
    while (blk_fd < 0) {
        blk_fd = usr::p9_open(ring, "/disk0", abi::kOpenRead);
    }
    char* disk_buf = shm_buf + 512;
    disk_buf[0] = '\0';
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(blk_fd),
                                0, 32, 0, 15);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = static_cast<uint64_t>(shm_id);
    rd.offset = 512;
    usr::ring_call(ring, rd);
    while (*reinterpret_cast<const volatile char*>(disk_buf) == '\0') {
        usr::p9_read(ring, ticks_fd, &ticks, sizeof(ticks));
    }
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(blk_fd), 0, 0, 0, 16));

    // Exercise cross-core multi-kernel Plan 9 service (/dev/remote -> Core 1) when available.
    uint32_t remote_val = 0;
    const int32_t remote_fd = usr::p9_open(ring, "/dev/remote", abi::kOpenRead);
    if (remote_fd >= 0) {
        usr::p9_read(ring, remote_fd, &remote_val, sizeof(remote_val));
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(remote_fd), 0, 0, 0, 19));
    }

    // Write final message at offset 256 in the same zero-copy shared page.
    size_t pos2 = 0;
    pos2 = usr::append_str(shm_buf + 256, pos2, "[user #");
    pos2 = usr::append_uint(shm_buf + 256, pos2, task_id);
    pos2 = usr::append_str(shm_buf + 256, pos2, "] Done at ticks=");
    pos2 = usr::append_uint(shm_buf + 256, pos2, ticks);
    pos2 = usr::append_str(shm_buf + 256, pos2, " disk0=");
    pos2 = usr::append_str(shm_buf + 256, pos2, disk_buf);
    if (remote_fd >= 0) {
        pos2 = usr::append_str(shm_buf + 256, pos2, " remote_core1=");
        pos2 = usr::append_uint(shm_buf + 256, pos2, remote_val);
    }
    pos2 = usr::append_str(shm_buf + 256, pos2, "\n");

    abi::Sqe zc2 = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cons_fd),
                                 0, static_cast<uint32_t>(pos2), 0, 20);
    zc2.flags = abi::kSqeFlagShm;
    zc2.aux[0] = static_cast<uint64_t>(shm_id);
    zc2.offset = 256;
    usr::ring_push(ring, zc2);
    usr::queue_close(ring, ticks_fd, 21);
    usr::queue_close(ring, cons_fd, 22);
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);

    for (;;) {
    }
}
