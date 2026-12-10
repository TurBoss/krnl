#include "../common/ring_client.h"

namespace {

uintptr_t httpd_shm_va() {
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
    const uintptr_t va = httpd_shm_va();
    if (shm_id <= 0 || usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id), va, 4096, 0, 2)) != 0) {
        usr::queue_exit(ring, 1);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }
    char* shm = reinterpret_cast<char*>(va);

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

    auto shm_write = [&](int32_t fd, uint32_t off, const char* data, size_t len) {
        for (size_t i = 0; i < len; ++i) shm[off + i] = data[i];
        abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(len), 0, 11);
        wr.flags = abi::kSqeFlagShm;
        wr.aux[0] = static_cast<uint32_t>(shm_id);
        wr.offset = off;
        while (usr::ring_call(ring, wr) == abi::kErrAgain) {}
    };

    auto open_sync = [&](const char* p, uint32_t flags) -> int32_t {
        int32_t r = abi::kErrAgain;
        while (r == abi::kErrAgain) r = usr::p9_open(ring, p, flags);
        return r;
    };

    auto close_fd = [&](int32_t fd) {
        if (fd >= 0) usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 12));
    };

    // Announce Plan 9 TCP listener on port 8081.
    const int32_t l_clone = open_sync("/net/tcp/clone", abi::kOpenRead);
    if (l_clone < 0) {
        usr::queue_exit(ring, 2);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }
    shm_read(l_clone, 0, 16);
    const int32_t lid = parse_id(shm);
    if (lid < 0) {
        close_fd(l_clone);
        usr::queue_exit(ring, 3);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    char path[48];
    make_tcp_path(path, lid, "ctl");
    const int32_t l_ctl = open_sync(path, abi::kOpenRead | abi::kOpenWrite);
    static constexpr char kAnn[] = "announce 8081";
    while (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(l_ctl),
                                              reinterpret_cast<uintptr_t>(kAnn), sizeof(kAnn) - 1, 0, 11)) == abi::kErrAgain) {}
    close_fd(l_ctl);

    make_tcp_path(path, lid, "listen");
    const int32_t l_lis = open_sync(path, abi::kOpenRead);

    bool running = true;
    while (running) {
        // Use OpCode::kPoll to check listener readiness before accepting.
        abi::PollFd pfd{l_lis, abi::kPollIn, 0};
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kPoll, 0, reinterpret_cast<uintptr_t>(&pfd), 1, 0, 15));

        shm_read(l_lis, 0, 16);
        const int32_t aid = parse_id(shm);
        if (aid < 0) {
            int32_t sl = abi::kErrAgain;
            while (sl == abi::kErrAgain) {
                sl = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 10, 16));
            }
            continue;
        }

        make_tcp_path(path, aid, "data");
        const int32_t a_data = open_sync(path, abi::kOpenRead | abi::kOpenWrite);
        if (a_data >= 0) {
            // Wait for HTTP request payload on accepted socket.
            for (uint32_t tries = 0; tries < 200; ++tries) {
                shm_read(a_data, 512, 256);
                if (shm[512] != '\0') break;
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 17));
            }

            // Parse "GET <url> HTTP/..."
            char url[64]{};
            size_t ulen = 0;
            const char* req = shm + 512;
            if (starts_with(req, "GET ")) {
                const char* p = req + 4;
                while (*p && *p != ' ' && *p != '\r' && *p != '\n' && ulen + 1 < sizeof(url)) {
                    url[ulen++] = *p++;
                }
            }
            url[ulen] = '\0';

            char body[256]{};
            size_t blen = 0;
            bool ok_200 = false;
            if (str_eq(url, "/quit")) {
                body[0] = 'b'; body[1] = 'y'; body[2] = 'e'; body[3] = '\0';
                blen = 3;
                ok_200 = true;
                running = false;
            } else if (ulen > 1) {
                const int32_t ffd = open_sync(url, abi::kOpenRead);
                if (ffd >= 0) {
                    const int32_t rn = shm_read(ffd, 1024, sizeof(body) - 1);
                    close_fd(ffd);
                    if (rn >= 0) {
                        for (size_t i = 0; i < sizeof(body) - 1 && shm[1024 + i] != '\0'; ++i) {
                            body[blen++] = shm[1024 + i];
                        }
                        body[blen] = '\0';
                        ok_200 = true;
                    }
                }
            }

            char resp[384];
            size_t rpos = 0;
            if (ok_200) {
                rpos = usr::append_str(resp, rpos, "HTTP/1.1 200 OK\r\nContent-Length: ");
                rpos = usr::append_uint(resp, rpos, blen);
                rpos = usr::append_str(resp, rpos, "\r\n\r\n");
                for (size_t i = 0; i < blen && rpos + 1 < sizeof(resp); ++i) resp[rpos++] = body[i];
            } else {
                rpos = usr::append_str(resp, rpos, "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n\r\nNot Found");
            }
            resp[rpos] = '\0';
            shm_write(a_data, 2048, resp, rpos);
            close_fd(a_data);
        }

        make_tcp_path(path, aid, "ctl");
        const int32_t a_ctl = open_sync(path, abi::kOpenWrite);
        static constexpr char kClose[] = "close";
        if (a_ctl >= 0) {
            while (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(a_ctl),
                                                      reinterpret_cast<uintptr_t>(kClose), sizeof(kClose) - 1, 0, 11)) == abi::kErrAgain) {}
            close_fd(a_ctl);
        }
    }

    close_fd(l_lis);
    make_tcp_path(path, lid, "ctl");
    const int32_t lc2 = open_sync(path, abi::kOpenWrite);
    if (lc2 >= 0) {
        static constexpr char kClose[] = "close";
        while (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(lc2),
                                                  reinterpret_cast<uintptr_t>(kClose), sizeof(kClose) - 1, 0, 11)) == abi::kErrAgain) {}
        close_fd(lc2);
    }
    close_fd(l_clone);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmUnmap, static_cast<uint32_t>(shm_id), va, 4096, 0, 30));

    usr::queue_exit(ring, 0);
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}
