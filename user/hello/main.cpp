#include "abi/ring.hpp"

namespace {

abi::IoRing g_ring;

inline intptr_t sys_ring_enter(abi::IoRing* ring, uintptr_t flags) {
    register uintptr_t a0 asm("a0") = reinterpret_cast<uintptr_t>(ring);
    register uintptr_t a1 asm("a1") = flags;
    register uintptr_t a7 asm("a7") = static_cast<uintptr_t>(abi::Syscall::kRingEnter);
    asm volatile("ecall"
                 : "+r"(a0)
                 : "r"(a1), "r"(a7)
                 : "memory");
    return static_cast<intptr_t>(a0);
}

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

// Plan 9-style synchronous wrappers built on top of the io_uring-style ring.
int32_t p9_open(const char* path, uint32_t flags) {
    ring_push(g_ring, make_sqe(abi::OpCode::kOpen, 0,
                               reinterpret_cast<uint64_t>(path),
                               static_cast<uint32_t>(cstr_len(path)),
                               flags, 1));
    sys_ring_enter(&g_ring, 0);

    abi::Cqe cqe;
    return ring_pop_cqe(g_ring, cqe) ? cqe.result : abi::kErrInval;
}

int32_t p9_read(int32_t fd, void* buf, size_t len) {
    ring_push(g_ring, make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd),
                               reinterpret_cast<uint64_t>(buf),
                               static_cast<uint32_t>(len), 0, 2));
    sys_ring_enter(&g_ring, 0);

    abi::Cqe cqe;
    return ring_pop_cqe(g_ring, cqe) ? cqe.result : abi::kErrInval;
}

void queue_write(int32_t fd, const char* msg, uint64_t tag) {
    ring_push(g_ring, make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                               reinterpret_cast<uint64_t>(msg),
                               static_cast<uint32_t>(cstr_len(msg)), 0, tag));
}

void queue_close(int32_t fd, uint64_t tag) {
    ring_push(g_ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd),
                               0, 0, 0, tag));
}

void queue_exit(uint32_t code) {
    ring_push(g_ring, make_sqe(abi::OpCode::kExit, 0, 0, 0, code, 0));
}

size_t format_uint(char* out, uint64_t value) {
    char tmp[21];
    size_t n = 0;
    if (value == 0) {
        out[0] = '0';
        return 1;
    }
    while (value > 0) {
        tmp[n++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    }
    for (size_t i = 0; i < n; ++i) {
        out[i] = tmp[n - 1 - i];
    }
    return n;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void user_main() {
    ring_init(g_ring);

    const int32_t cons_fd = p9_open("/dev/cons", abi::kOpenWrite);
    const int32_t ticks_fd = p9_open("/dev/ticks", abi::kOpenRead);

    // Batch 3 writes into the SQ and submit with a single ring_enter ecall.
    queue_write(cons_fd, "[user] Hello, world from U-mode!\n", 10);
    queue_write(cons_fd, "[user] Batched I/O via io_uring SQ/CQ + Plan 9 /dev/cons\n", 11);
    queue_write(cons_fd, "[user] Waiting for 3 timer ticks via /dev/ticks...\n", 12);
    sys_ring_enter(&g_ring, 0);

    abi::Cqe cqe{};
    while (ring_pop_cqe(g_ring, cqe)) {
    }

    // Wait for 3 timer interrupts to fire while running in U-mode.
    uint64_t ticks = 0;
    while (ticks < 3) {
        p9_read(ticks_fd, &ticks, sizeof(ticks));
    }

    char line[64];
    const char prefix[] = "[user] Observed timer ticks = ";
    size_t pos = 0;
    for (size_t i = 0; i < sizeof(prefix) - 1; ++i) {
        line[pos++] = prefix[i];
    }
    pos += format_uint(line + pos, ticks);
    line[pos++] = '\n';
    line[pos] = '\0';

    // Batch final write, close both fds, and exit in a single ring_enter.
    queue_write(cons_fd, line, 20);
    queue_close(ticks_fd, 21);
    queue_close(cons_fd, 22);
    queue_exit(0);
    sys_ring_enter(&g_ring, 0);

    for (;;) {
    }
}
