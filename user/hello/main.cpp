#include "../common/ring_client.hpp"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t task_id) {
    abi::IoRing ring;
    usr::ring_init(ring);

    // Verify capability enforcement: unprivileged client cannot call kHwConsoleWrite.
    static constexpr char kDenied[] = "denied";
    const int32_t cap_check = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kHwConsoleWrite, 0,
                                                                 reinterpret_cast<uintptr_t>(kDenied),
                                                                 sizeof(kDenied) - 1, 0, 99));

    int32_t cons_fd = abi::kErrNoEnt;
    while (cons_fd < 0) {
        cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);
    }
    const int32_t ticks_fd = usr::p9_open(ring, "/dev/ticks", abi::kOpenRead);

    char hello[96];
    size_t pos = 0;
    pos = usr::append_str(hello, pos, "[user #");
    pos = usr::append_uint(hello, pos, task_id);
    pos = usr::append_str(hello, pos, "] Hello via cons-srv IPC! (direct_hw=");
    pos = usr::append_str(hello, pos, (cap_check == abi::kErrPerm) ? "EPERM" : "ERR");
    pos = usr::append_str(hello, pos, ")\n");
    hello[pos] = '\0';

    usr::queue_write(ring, cons_fd, hello, 10);
    abi::sys_ring_enter(&ring, 0);
    abi::Cqe cqe;
    while (usr::ring_pop_cqe(ring, cqe)) {
    }

    uint64_t ticks = 0;
    while (ticks < 4) {
        usr::p9_read(ring, ticks_fd, &ticks, sizeof(ticks));
    }

    char done[80];
    pos = 0;
    pos = usr::append_str(done, pos, "[user #");
    pos = usr::append_uint(done, pos, task_id);
    pos = usr::append_str(done, pos, "] Done at ticks=");
    pos = usr::append_uint(done, pos, ticks);
    pos = usr::append_str(done, pos, "\n");
    done[pos] = '\0';

    usr::queue_write(ring, cons_fd, done, 20);
    usr::queue_close(ring, ticks_fd, 21);
    usr::queue_close(ring, cons_fd, 22);
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);

    for (;;) {
    }
}
