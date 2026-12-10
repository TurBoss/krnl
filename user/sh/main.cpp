#include "../common/ring_client.hpp"

namespace {

uintptr_t sh_shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000080000ULL;
#else
    return 0x10080000U;
#endif
}

bool cmd_eq(const char* a, const char* b) {
    while (*a && *b) {
        if (*a++ != *b++) return false;
    }
    return *a == '\0' && *b == '\0';
}

size_t g_tx_off = 0;

void sh_print(abi::IoRing& ring, int32_t cons_fd, uint32_t shm_id, char* shm_buf, const char* s) {
    const size_t off = g_tx_off;
    g_tx_off = (g_tx_off + 256) & 2047; // Ring-slot non-overlapping 256 B chunks in 4 KiB SHM page
    size_t n = 0;
    while (s[n] != '\0' && n < 240) {
        shm_buf[off + n] = s[n];
        ++n;
    }
    abi::Sqe zc = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(cons_fd),
                                0, static_cast<uint32_t>(n), 0, 50);
    zc.flags = abi::kSqeFlagShm;
    zc.aux[0] = shm_id;
    zc.offset = off;
    usr::ring_call(ring, zc);
}

void cat_path(abi::IoRing& ring, int32_t cons_fd, uint32_t shm_id, char* shm_buf, const char* path) {
    int32_t fd = abi::kErrNoEnt;
    while (fd < 0) fd = usr::p9_open(ring, path, abi::kOpenRead);
    char* buf = shm_buf + 2560;
    buf[0] = '\0';
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), 0, 128, 0, 51);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = shm_id;
    rd.offset = 2560;
    usr::ring_call(ring, rd);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 52));

    char line[192];
    size_t pos = 0;
    pos = usr::append_str(line, pos, "[sh] ");
    pos = usr::append_str(line, pos, buf);
    pos = usr::append_str(line, pos, "\n");
    line[pos] = '\0';
    sh_print(ring, cons_fd, shm_id, shm_buf, line);
}

void write_path(abi::IoRing& ring, uint32_t shm_id, char* shm_buf, const char* path, const char* text) {
    int32_t fd = abi::kErrNoEnt;
    while (fd < 0) fd = usr::p9_open(ring, path, abi::kOpenWrite);
    char* buf = shm_buf + 3072;
    size_t n = 0;
    while (text[n] != '\0' && n < 200) {
        buf[n] = text[n];
        ++n;
    }
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                0, static_cast<uint32_t>(n), 0, 53);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = shm_id;
    wr.offset = 3072;
    usr::ring_call(ring, wr);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 54));
}

void run_cmd(abi::IoRing& ring, int32_t cons_fd, int32_t ticks_fd,
             uint32_t shm_id, char* shm_buf, const char* cmd) {
    char line[160];
    size_t pos = 0;
    pos = usr::append_str(line, pos, "[sh] $ ");
    pos = usr::append_str(line, pos, cmd);
    pos = usr::append_str(line, pos, "\n");
    line[pos] = '\0';
    sh_print(ring, cons_fd, shm_id, shm_buf, line);

    if (cmd_eq(cmd, "ls")) {
        cat_path(ring, cons_fd, shm_id, shm_buf, "/fs/ls");
    } else if (cmd_eq(cmd, "cat /etc/motd")) {
        cat_path(ring, cons_fd, shm_id, shm_buf, "/etc/motd");
    } else if (cmd_eq(cmd, "cat /etc/version")) {
        cat_path(ring, cons_fd, shm_id, shm_buf, "/etc/version");
    } else if (cmd_eq(cmd, "echo hello tmpfs > /tmp/note")) {
        write_path(ring, shm_id, shm_buf, "/tmp/note", "hello from Plan 9 tmpfs!");
    } else if (cmd_eq(cmd, "cat /tmp/note")) {
        cat_path(ring, cons_fd, shm_id, shm_buf, "/tmp/note");
    } else if (cmd_eq(cmd, "cat /net/mac")) {
        cat_path(ring, cons_fd, shm_id, shm_buf, "/net/mac");
    } else if (cmd_eq(cmd, "cat /net/arp")) {
        cat_path(ring, cons_fd, shm_id, shm_buf, "/net/arp");
    } else if (cmd_eq(cmd, "ticks")) {
        uint64_t t = 0;
        usr::p9_read(ring, ticks_fd, &t, sizeof(t));
        pos = 0;
        pos = usr::append_str(line, pos, "[sh] ticks=");
        pos = usr::append_uint(line, pos, t);
        pos = usr::append_str(line, pos, "\n");
        line[pos] = '\0';
        sh_print(ring, cons_fd, shm_id, shm_buf, line);
    }
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    int32_t cons_fd = abi::kErrNoEnt;
    while (cons_fd < 0) cons_fd = usr::p9_open(ring, "/dev/cons", abi::kOpenRead | abi::kOpenWrite);
    const int32_t ticks_fd = usr::p9_open(ring, "/dev/ticks", abi::kOpenRead);

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 0, 0, 10));
    const uintptr_t shm_va = sh_shm_va();
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id), shm_va, 4096, 0, 11));
    char* shm_buf = reinterpret_cast<char*>(shm_va);

    // Execute built-in Plan 9 shell session commands.
    run_cmd(ring, cons_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, "ls");
    run_cmd(ring, cons_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, "cat /etc/motd");
    run_cmd(ring, cons_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, "cat /etc/version");
    run_cmd(ring, cons_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, "echo hello tmpfs > /tmp/note");
    run_cmd(ring, cons_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, "cat /tmp/note");
    run_cmd(ring, cons_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, "cat /net/mac");
    run_cmd(ring, cons_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, "cat /net/arp");
    run_cmd(ring, cons_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, "ticks");
    sh_print(ring, cons_fd, static_cast<uint32_t>(shm_id), shm_buf, "[sh] exit 0\n");

    usr::queue_close(ring, ticks_fd, 60);
    usr::queue_close(ring, cons_fd, 61);
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
