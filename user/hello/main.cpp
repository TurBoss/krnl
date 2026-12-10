#include "abi/ring.hpp"
#include "abi/syscall.hpp"

namespace {

void ring_init(abi::IoRing& ring) {
    ring.sq_head = 0;
    ring.sq_tail = 0;
    ring.cq_head = 0;
    ring.cq_tail = 0;
    ring.capacity = abi::kRingCapacity;
    ring.mask = abi::kRingMask;
}

void ring_push(abi::IoRing& ring, const abi::Sqe& sqe) {
    const uint32_t tail = ring.sq_tail;
    ring.sq[tail & ring.mask] = sqe;
    abi::atomic_store_rel(&ring.sq_tail, tail + 1);
}

bool ring_pop_cqe(abi::IoRing& ring, abi::Cqe& out) {
    const uint32_t head = ring.cq_head;
    const uint32_t tail = abi::atomic_load_acq(&ring.cq_tail);
    if (head == tail) {
        return false;
    }
    out = ring.cq[head & ring.mask];
    abi::atomic_store_rel(&ring.cq_head, head + 1);
    return true;
}

size_t cstr_len(const char* s) {
    size_t n = 0;
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

abi::Sqe make_sqe(abi::OpCode op,
                  uint32_t handle,
                  uint64_t addr,
                  uint32_t len,
                  uint32_t op_flags,
                  uint64_t user_data) {
    abi::Sqe sqe;
    sqe.opcode = static_cast<uint8_t>(op);
    sqe.flags = 0;
    sqe.reserved = 0;
    sqe.handle = handle;
    sqe.offset = 0;
    sqe.addr = addr;
    sqe.len = len;
    sqe.op_flags = op_flags;
    sqe.user_data = user_data;
    sqe.aux[0] = 0;
    sqe.aux[1] = 0;
    sqe.aux[2] = 0;
    return sqe;
}

int32_t ring_call(abi::IoRing& ring, const abi::Sqe& sqe) {
    ring_push(ring, sqe);
    abi::sys_ring_enter(&ring, 0);
    abi::Cqe cqe;
    return ring_pop_cqe(ring, cqe) ? cqe.result : abi::kErrInval;
}

int32_t p9_open(abi::IoRing& ring, const char* path, uint32_t flags) {
    return ring_call(ring, make_sqe(abi::OpCode::kOpen, 0,
                                    reinterpret_cast<uintptr_t>(path),
                                    static_cast<uint32_t>(cstr_len(path)),
                                    flags, 1));
}

int32_t p9_read(abi::IoRing& ring, int32_t fd, void* buf, size_t len) {
    return ring_call(ring, make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd),
                                    reinterpret_cast<uintptr_t>(buf),
                                    static_cast<uint32_t>(len), 0, 2));
}

void queue_write(abi::IoRing& ring, int32_t fd, const char* msg, uint64_t tag) {
    ring_push(ring, make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                             reinterpret_cast<uintptr_t>(msg),
                             static_cast<uint32_t>(cstr_len(msg)), 0, tag));
}

void queue_close(abi::IoRing& ring, int32_t fd, uint64_t tag) {
    ring_push(ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd),
                             0, 0, 0, tag));
}

void queue_exit(abi::IoRing& ring, uint32_t code) {
    ring_push(ring, make_sqe(abi::OpCode::kExit, 0, 0, 0, code, 0));
}

size_t append_str(char* out, size_t pos, const char* s) {
    while (*s != '\0') {
        out[pos++] = *s++;
    }
    return pos;
}

size_t append_uint(char* out, size_t pos, uint64_t value) {
    char tmp[21];
    size_t n = 0;
    if (value == 0) {
        out[pos++] = '0';
        return pos;
    }
    while (value > 0) {
        uint32_t rem = 0;
        value = abi::divmod_u64_u32(value, 10, &rem);
        tmp[n++] = static_cast<char>('0' + rem);
    }
    for (size_t i = 0; i < n; ++i) {
        out[pos++] = tmp[n - 1 - i];
    }
    return pos;
}

// Task 0: User-space console server (cons-srv) serving /dev/cons via IPC.
void run_console_server(abi::IoRing& ring) {
    static constexpr char kPath[] = "/dev/cons";
    const int32_t ep = ring_call(ring, make_sqe(abi::OpCode::kServe, 0,
                                                reinterpret_cast<uintptr_t>(kPath),
                                                sizeof(kPath) - 1, 0, 100));
    static constexpr char kReady[] = "[cons-srv] serving /dev/cons in U-mode\n";
    ring_call(ring, make_sqe(abi::OpCode::kHwConsoleWrite, 0,
                             reinterpret_cast<uintptr_t>(kReady),
                             sizeof(kReady) - 1, 0, 101));

    abi::IpcMsg msg;
    for (;;) {
        const int32_t r = ring_call(ring, make_sqe(abi::OpCode::kIpcRecv,
                                                   static_cast<uint32_t>(ep),
                                                   reinterpret_cast<uintptr_t>(&msg),
                                                   sizeof(msg), 0, 102));
        if (r > 0) {
            // Batch hardware console write + IPC reply in one ring_enter.
            ring_push(ring, make_sqe(abi::OpCode::kHwConsoleWrite, 0,
                                     reinterpret_cast<uintptr_t>(msg.data),
                                     msg.len, 0, 103));
            ring_push(ring, make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                     0, 0, abi::kErrOk, 104));
            abi::sys_ring_enter(&ring, 0);
            abi::Cqe cqe;
            while (ring_pop_cqe(ring, cqe)) {
            }
        }
    }
}

// Task 1 & 2: Unprivileged user clients communicating with cons-srv via /dev/cons.
void run_client(abi::IoRing& ring, uintptr_t task_id) {
    // Verify capability enforcement: unprivileged client cannot call kHwConsoleWrite.
    static constexpr char kDenied[] = "denied";
    const int32_t cap_check = ring_call(ring, make_sqe(abi::OpCode::kHwConsoleWrite, 0,
                                                       reinterpret_cast<uintptr_t>(kDenied),
                                                       sizeof(kDenied) - 1, 0, 99));

    // Wait until cons-srv has registered /dev/cons.
    int32_t cons_fd = abi::kErrNoEnt;
    while (cons_fd < 0) {
        cons_fd = p9_open(ring, "/dev/cons", abi::kOpenWrite);
    }
    const int32_t ticks_fd = p9_open(ring, "/dev/ticks", abi::kOpenRead);

    char hello[96];
    size_t pos = 0;
    pos = append_str(hello, pos, "[user #");
    pos = append_uint(hello, pos, task_id);
    pos = append_str(hello, pos, "] Hello via cons-srv IPC! (direct_hw=");
    if (cap_check == abi::kErrPerm) {
        pos = append_str(hello, pos, "EPERM");
    } else {
        pos = append_str(hello, pos, "ERR");
    }
    pos = append_str(hello, pos, ")\n");
    hello[pos] = '\0';

    queue_write(ring, cons_fd, hello, 10);
    abi::sys_ring_enter(&ring, 0);
    abi::Cqe cqe;
    while (ring_pop_cqe(ring, cqe)) {
    }

    uint64_t ticks = 0;
    while (ticks < 4) {
        p9_read(ring, ticks_fd, &ticks, sizeof(ticks));
    }

    char done[80];
    pos = 0;
    pos = append_str(done, pos, "[user #");
    pos = append_uint(done, pos, task_id);
    pos = append_str(done, pos, "] Done at ticks=");
    pos = append_uint(done, pos, ticks);
    pos = append_str(done, pos, "\n");
    done[pos] = '\0';

    queue_write(ring, cons_fd, done, 20);
    queue_close(ring, ticks_fd, 21);
    queue_close(ring, cons_fd, 22);
    queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);

    for (;;) {
    }
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void user_main(uintptr_t task_id) {
    abi::IoRing ring;
    ring_init(ring);

    if (task_id == 0) {
        run_console_server(ring);
    } else {
        run_client(ring, task_id);
    }
}
