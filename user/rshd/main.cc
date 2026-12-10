#include "../common/ring_client.h"

namespace {

uintptr_t rshd_shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x00000010000A0000ULL;
#else
    return 0x100A0000U;
#endif
}

bool starts_with(const char* s, const char* pfx) {
    while (*pfx) {
        if (*s++ != *pfx++) return false;
    }
    return true;
}

bool str_eq(const char* a, const char* b) {
    while (*a && *b) {
        if (*a++ != *b++) return false;
    }
    return *a == '\0' && *b == '\0';
}

int32_t parse_id(const char* s) {
    if (s[0] < '0' || s[0] > '9') return -1;
    int32_t v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        ++s;
    }
    return v;
}

void make_tcp_path(char* out, int32_t cid, const char* leaf) {
    size_t p = 0;
    p = usr::append_str(out, p, "/net/tcp/");
    p = usr::append_uint(out, p, static_cast<uint64_t>(cid));
    p = usr::append_str(out, p, "/");
    p = usr::append_str(out, p, leaf);
    out[p] = '\0';
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 0, 0, 1));
    const uintptr_t va = rshd_shm_va();
    if (shm_id <= 0 || usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id), va, 4096, 0, 2)) != 0) {
        usr::queue_exit(ring, 1);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }
    char* shm = reinterpret_cast<char*>(va);

    auto open_sync = [&](const char* p, uint32_t flags) -> int32_t {
        int32_t r = abi::kErrAgain;
        while (r == abi::kErrAgain) r = usr::p9_open(ring, p, flags);
        return r;
    };

    auto close_fd = [&](int32_t fd) {
        if (fd >= 0) usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 12));
    };

    auto shm_read = [&](int32_t fd, uint32_t off, uint32_t max_len) -> int32_t {
        shm[off] = '\0';
        abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), 0, max_len, 0, 10);
        rd.flags = abi::kSqeFlagShm;
        rd.aux[0] = static_cast<uint32_t>(shm_id);
        rd.offset = off;
        int32_t r = abi::kErrAgain;
        while (r == abi::kErrAgain) r = usr::ring_call(ring, rd);
        return r;
    };

    auto inline_write = [&](int32_t fd, const char* data, size_t len) {
        abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                    reinterpret_cast<uintptr_t>(data), static_cast<uint32_t>(len), 0, 11);
        while (usr::ring_call(ring, wr) == abi::kErrAgain) {}
    };

    auto sleep_ms = [&](uint32_t ms) {
        int32_t r = abi::kErrAgain;
        while (r == abi::kErrAgain) {
            r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, ms, 13));
        }
    };

    // Open & reset PTY pair 0 (/dev/pts/0/{ctl,master,slave}).
    const int32_t pty_ctl = open_sync("/dev/pts/0/ctl", abi::kOpenRead | abi::kOpenWrite);
    const int32_t pty_m   = open_sync("/dev/pts/0/master", abi::kOpenRead | abi::kOpenWrite);
    const int32_t pty_s   = open_sync("/dev/pts/0/slave", abi::kOpenRead | abi::kOpenWrite);
    if (pty_ctl < 0 || pty_m < 0 || pty_s < 0) {
        usr::queue_exit(ring, 2);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }
    inline_write(pty_ctl, "reset", 5);

    // Announce Plan 9 TCP listener on port 2323.
    const int32_t l_clone = open_sync("/net/tcp/clone", abi::kOpenRead);
    if (l_clone < 0) {
        usr::queue_exit(ring, 3);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }
    shm_read(l_clone, 0, 16);
    const int32_t listen_cid = parse_id(shm);
    if (listen_cid < 0) {
        usr::queue_exit(ring, 4);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    char ctl_path[32], listen_path[32];
    make_tcp_path(ctl_path, listen_cid, "ctl");
    make_tcp_path(listen_path, listen_cid, "listen");

    const int32_t l_ctl = open_sync(ctl_path, abi::kOpenWrite);
    if (l_ctl >= 0) {
        static constexpr char kAnn[] = "announce 2323";
        inline_write(l_ctl, kAnn, sizeof(kAnn) - 1);
        close_fd(l_ctl);
    }

    const int32_t l_fd = open_sync(listen_path, abi::kOpenRead);
    if (l_fd < 0) {
        usr::queue_exit(ring, 5);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    // Wait for 1 remote shell TCP client session.
    int32_t client_cid = -1;
    for (uint32_t tries = 0; tries < 200; ++tries) {
        shm_read(l_fd, 64, 16);
        client_cid = parse_id(shm + 64);
        if (client_cid >= 0) break;
        sleep_ms(10);
    }

    if (client_cid >= 0) {
        char data_path[32];
        make_tcp_path(data_path, client_cid, "data");
        const int32_t c_fd = open_sync(data_path, abi::kOpenRead | abi::kOpenWrite);
        if (c_fd >= 0) {
            bool running = true;
            for (uint32_t iter = 0; running && iter < 150; ++iter) {
                shm[256] = '\0';
                shm_read(c_fd, 256, 200);
                if (shm[256] == '\0') {
                    sleep_ms(10);
                    continue;
                }
                size_t rx_len = 0;
                while (rx_len < 200 && shm[256 + rx_len] != '\0') ++rx_len;

                // Feed TCP input through PTY master -> line discipline -> PTY slave!
                inline_write(pty_m, shm + 256, rx_len);

                // Read edited line(s) from PTY slave.
                shm[512] = '\0';
                shm_read(pty_s, 512, 200);
                if (shm[512] == '\0') continue;

                char cmd[128]{};
                size_t clen = 0;
                while (clen + 1 < sizeof(cmd) && shm[512 + clen] != '\0' &&
                       shm[512 + clen] != '\n' && shm[512 + clen] != '\r') {
                    cmd[clen] = shm[512 + clen];
                    ++clen;
                }
                cmd[clen] = '\0';

                char reply[128]{};
                size_t rlen = 0;
                if (str_eq(cmd, "quit") || str_eq(cmd, "exit")) {
                    rlen = usr::append_str(reply, 0, "bye\n");
                    running = false;
                } else if (str_eq(cmd, "uname")) {
                    rlen = usr::append_str(reply, 0, "krnl\n");
                } else if (starts_with(cmd, "echo ")) {
                    rlen = usr::append_str(reply, 0, cmd + 5);
                    reply[rlen++] = '\n';
                } else {
                    rlen = usr::append_str(reply, 0, "ok\n");
                }
                reply[rlen] = '\0';

                // Slave writes output -> PTY master reads it -> send over TCP!
                inline_write(pty_s, reply, rlen);
                shm[768] = '\0';
                shm_read(pty_m, 768, 200);
                size_t tx_len = 0;
                while (tx_len < 200 && shm[768 + tx_len] != '\0') ++tx_len;
                if (tx_len > 0) {
                    inline_write(c_fd, shm + 768, tx_len);
                }
            }
            close_fd(c_fd);
        }
    }

    close_fd(l_fd);
    close_fd(l_clone);
    close_fd(pty_s);
    close_fd(pty_m);
    close_fd(pty_ctl);
    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
